#include "nfc_ctl.h"
#include "board_config.h"
#include "board_init.h"
#include "sd_ctl.h"

#include "driver/spi_master.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#include "platform.h"
#include "rfal_nfc.h"
#include "rfal_t2t.h"

// ------------------------------------------------------------
// ST25R3916 poller driven by ST's RFAL. NFC operations run on the
// "nfc" worker task; RFAL's interrupt bookkeeping runs on the small
// "nfc_irq" task created by the platform layer.
// ------------------------------------------------------------

static const char *TAG = "NFC";

#define NFC_DUMP_MAX   512   // bytes of T2T data kept (128 pages)
#define NFC_DISCOVER_TIMEOUT_MS 4000

static TaskHandle_t s_task;
static volatile bool s_ready;
static nfc_card_t s_card;
static volatile int s_op;            // 0 none, 1 read, 2 write
static char s_err[64];

// Last T2T dump (pages 4..N, block-aligned from page 0). Block 0-3
// (UID, lock bytes, capability container) are never written back.
static uint8_t s_dump[NFC_DUMP_MAX];
static uint16_t s_dump_len;          // bytes, multiple of 4
static bool s_have_dump;
static bool s_dump_on_sd;

bool nfc_ctl_ready(void) { return s_ready; }

nfc_card_t nfc_ctl_get(void)
{
    return s_card;
}

static void set_err(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(s_err, sizeof(s_err), fmt, ap);
    va_end(ap);
}

// ------------------------------------------------------------
// Dump storage: SD card when mounted, RAM otherwise
// ------------------------------------------------------------

static void dump_save_to_sd(void)
{
    s_dump_on_sd = false;
    if (sd_ctl_state() != SD_STATE_MOUNTED || !s_have_dump) {
        return;
    }
    char path[96];
    char hex[3 * 11];
    for (int i = 0; i < s_card.uid_len && i < 10; i++) {
        snprintf(hex + i * 3, 4, "%02X", s_card.uid[i]);
    }
    hex[s_card.uid_len * 3] = '\0';

    snprintf(path, sizeof(path), "%s/nfc", sd_ctl_mount_point());
    mkdir(path, 0775); // already-exists is fine
    snprintf(path, sizeof(path), "%s/nfc/last_dump.bin", sd_ctl_mount_point());
    FILE *f = fopen(path, "wb");
    if (f == NULL) {
        ESP_LOGW(TAG, "cannot open %s", path);
        return;
    }
    fwrite(s_dump, 1, s_dump_len, f);
    fclose(f);
    s_dump_on_sd = true;
    ESP_LOGI(TAG, "dump (%u bytes) saved to %s", s_dump_len, path);
}

static bool dump_load_from_sd(void)
{
    if (sd_ctl_state() != SD_STATE_MOUNTED) {
        return false;
    }
    char path[96];
    snprintf(path, sizeof(path), "%s/nfc/last_dump.bin", sd_ctl_mount_point());
    FILE *f = fopen(path, "rb");
    if (f == NULL) {
        return false;
    }
    size_t n = fread(s_dump, 1, sizeof(s_dump), f);
    fclose(f);
    if (n == 0 || (n % 4) != 0) {
        return false;
    }
    s_dump_len = (uint16_t)n;
    s_have_dump = true;
    return true;
}

// ------------------------------------------------------------
// RFAL discovery + card processing
// ------------------------------------------------------------

static rfalNfcDevice *s_active_dev;
static rfalNfcDiscoverParam s_disc;

static bool discover_card(int timeout_ms)
{
    memset(&s_disc, 0, sizeof(s_disc));
    s_disc.compMode = RFAL_COMPLIANCE_MODE_NFC;
    s_disc.techs2Find = RFAL_NFC_POLL_TECH_A;
    s_disc.totalDuration = 300;
    s_disc.devLimit = 1;
    s_disc.maxBR = RFAL_BR_KEEP;
    s_disc.wakeupEnabled = false;
    s_disc.notifyCb = NULL;

    if (rfalNfcDiscover(&s_disc) != ERR_NONE) {
        set_err("discover failed");
        return false;
    }

    int waited = 0;
    for (;;) {
        rfalNfcWorker();
        rfalNfcState st = rfalNfcGetState();
        if (rfalNfcIsDevActivated(st) &&
            rfalNfcGetActiveDevice(&s_active_dev) == ERR_NONE &&
            s_active_dev != NULL) {
            return true;
        }
        if (st >= RFAL_NFC_STATE_DEACTIVATION) {
            break; // discovery ended without a card
        }
        vTaskDelay(pdMS_TO_TICKS(2));
        waited += 2;
        if (waited > timeout_ms) {
            break;
        }
    }
    return false;
}

// Try to identify and read a Type 2 tag (NTAG21x, MIFARE Ultralight).
// Returns bytes read into s_dump (0 if the card is not readable T2T).
static uint16_t t2t_read_dump(void)
{
    uint8_t blk[16];
    uint16_t rcv;
    uint16_t got = 0;

    // Page 0-2: UID etc. Page 3: capability container. CC byte 2 gives
    // the total memory size in units of 8 bytes.
    if (rfalT2TPollerRead(3, blk, sizeof(blk), &rcv) != ERR_NONE || rcv < 16) {
        return 0; // not T2T readable (MIFARE Classic, desfire, phone...)
    }
    uint16_t mem_bytes = (uint16_t)blk[2] * 8;
    if (mem_bytes < 16 || mem_bytes > 512) {
        mem_bytes = 144; // sane default (NTAG213-class)
    }
    uint16_t total_pages = mem_bytes / 4;

    // Dump data pages (4..) in 16-byte (4 page) chunks.
    for (uint8_t page = 4; page + 3 < total_pages && got < NFC_DUMP_MAX; page += 4) {
        if (rfalT2TPollerRead(page, blk, sizeof(blk), &rcv) != ERR_NONE || rcv < 16) {
            break; // lock/config pages hit or read failure: keep what we have
        }
        memcpy(s_dump + got, blk, 16);
        got += 16;
    }
    return got;
}

static void type_from_sak(uint8_t sak, uint16_t dump_len, char *out, size_t len)
{
    if (dump_len > 0) {
        // Size-based NTAG/Ultralight identification.
        if (dump_len >= 200) {
            snprintf(out, len, "NTAG215/T2T");
        } else if (dump_len >= 128) {
            snprintf(out, len, "NTAG213/T2T");
        } else {
            snprintf(out, len, "T2T tag");
        }
        return;
    }
    switch (sak & 0x7F) {
    case 0x08: snprintf(out, len, "MIFARE Classic"); break;
    case 0x00: snprintf(out, len, "MIFARE Ultralight"); break;
    case 0x20: snprintf(out, len, "Desfire/phone"); break;
    default:   snprintf(out, len, "ISO14443A"); break;
    }
}

static void process_card(void)
{
    if (s_active_dev->type != RFAL_NFC_LISTEN_TYPE_NFCA) {
        set_err("unsupported technology");
        return;
    }
    const rfalNfcaListenDevice *nfca = &s_active_dev->dev.nfca;

    memset(&s_card, 0, sizeof(s_card));
    s_card.uid_len = nfca->nfcId1Len;
    memcpy(s_card.uid, nfca->nfcId1, nfca->nfcId1Len);
    // SENS_RES/ATQA arrives big-endian over the air; show it MSB first.
    s_card.atqa = ((uint16_t)nfca->sensRes.anticollisionInfo << 8)
                | nfca->sensRes.platformInfo;
    s_card.sak = nfca->selRes.sak;

    s_have_dump = false;
    s_card.dump_len = t2t_read_dump();
    if (s_card.dump_len > 0) {
        memcpy(s_card.type, "T2T", sizeof("T2T"));
        type_from_sak(s_card.sak, s_card.dump_len, s_card.type, sizeof(s_card.type));
        s_have_dump = true;
        dump_save_to_sd();
    } else {
        type_from_sak(s_card.sak, 0, s_card.type, sizeof(s_card.type));
        s_dump_on_sd = false;
    }

    s_card.valid = true;
    char hex[3 * 11] = { 0 };
    for (int i = 0; i < s_card.uid_len && i < 10; i++) {
        snprintf(hex + i * 3, 4, "%02X ", s_card.uid[i]);
    }
    ESP_LOGI(TAG, "UID (%d): %s ATQA 0x%04X SAK 0x%02X %s dump %u",
             s_card.uid_len, hex, s_card.atqa, s_card.sak,
             s_card.type, s_card.dump_len);
    set_err("");
}

static bool t2t_write_dump(void)
{
    if (!s_have_dump || s_dump_len == 0) {
        set_err("no dump - read a T2T card first");
        return false;
    }

    // The write target must be a readable T2T card; read its CC first to
    // get the size so we never write past the end.
    uint8_t blk[16];
    uint16_t rcv;
    if (rfalT2TPollerRead(3, blk, sizeof(blk), &rcv) != ERR_NONE || rcv < 16) {
        set_err("target is not T2T (NTAG)");
        return false;
    }
    uint16_t mem_bytes = (uint16_t)blk[2] * 8;
    if (mem_bytes < 16 || mem_bytes > 512) {
        mem_bytes = 144;
    }
    uint16_t total_pages = mem_bytes / 4;
    uint16_t want_pages = 4 + s_dump_len / 4;
    if (want_pages > total_pages) {
        set_err("target too small (%u pages)", total_pages);
        return false;
    }

    // Write from page 4; pages 0-3 (UID/lock/CC) stay untouched.
    const uint8_t *p = s_dump;
    for (uint8_t page = 4; page < want_pages; page++, p += 4) {
        if (rfalT2TPollerWrite(page, p) != ERR_NONE) {
            set_err("write failed at page %u", page);
            return false;
        }
        vTaskDelay(pdMS_TO_TICKS(2));
    }
    return true;
}

// ------------------------------------------------------------
// Worker task
// ------------------------------------------------------------

static void nfc_task(void *arg)
{
    (void)arg;
    for (;;) {
        int op = s_op;
        s_card.in_progress = op != 0;
        s_card.writing = op == 2;

        if (op == 1) {
            s_op = 0;
            if (discover_card(NFC_DISCOVER_TIMEOUT_MS)) {
                process_card();
            } else {
                set_err("no card in field");
                ESP_LOGI(TAG, "no card found");
            }
            rfalNfcDeactivate(false);
            s_card.in_progress = false;
        } else if (op == 2) {
            s_op = 0;
            // If nothing is loaded, try the SD copy of the last dump.
            if (!s_have_dump) {
                dump_load_from_sd();
            }
            if (discover_card(NFC_DISCOVER_TIMEOUT_MS)) {
                s_card.write_ok = t2t_write_dump();
                if (s_card.write_ok) {
                    set_err("");
                    ESP_LOGI(TAG, "dump written to card");
                }
            } else {
                set_err("no card in field");
            }
            rfalNfcDeactivate(false);
            s_card.in_progress = false;
        } else {
            // Keep the RFAL state machine alive between operations.
            rfalNfcWorker();
            vTaskDelay(pdMS_TO_TICKS(20));
        }
    }
}

// ------------------------------------------------------------
// Public API
// ------------------------------------------------------------

esp_err_t nfc_ctl_read_async(void)
{
    if (!s_ready) {
        return ESP_ERR_INVALID_STATE;
    }
    if (s_op != 0 || s_card.in_progress) {
        return ESP_ERR_INVALID_STATE;
    }
    s_op = 1;
    return ESP_OK;
}

esp_err_t nfc_ctl_write_async(void)
{
    if (!s_ready) {
        return ESP_ERR_INVALID_STATE;
    }
    if (s_op != 0 || s_card.in_progress) {
        return ESP_ERR_INVALID_STATE;
    }
    s_op = 2;
    return ESP_OK;
}

const char *nfc_ctl_last_error(void)
{
    return s_err;
}

esp_err_t nfc_ctl_init(void)
{
    if (s_ready) {
        return ESP_OK;
    }

    // Rail first: an unpowered NFC chip pulls the shared SPI bus down
    // (the SX1262 would stop answering).
    board_nfc_rail(true);
    vTaskDelay(pdMS_TO_TICKS(10));

    spi_device_handle_t spi;
    esp_err_t err = board_spi_add_device(NFC_CS_GPIO, 1, 4000000, &spi);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "SPI device add failed: %s", esp_err_to_name(err));
        return err;
    }
    pltf_spi_set_device(spi);
    pltf_irq_start();

    if (rfalNfcInitialize() != ERR_NONE) {
        ESP_LOGE(TAG, "RFAL init failed");
        return ESP_FAIL;
    }
    ESP_LOGI(TAG, "RFAL ready (ST25R3916, NFC-A poller)");

    if (xTaskCreate(nfc_task, "nfc", 4096, NULL, 5, &s_task) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    s_ready = true;
    return ESP_OK;
}
