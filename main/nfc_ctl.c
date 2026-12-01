#include "nfc_ctl.h"
#include "board_config.h"
#include "board_init.h"

#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <string.h>
#include <stdio.h>

// ------------------------------------------------------------
// ST25R3916 reader, ISO14443A @ 106 kbps, UID (anti-collision)
// read on demand. SPI framing: write = reg, read = reg|0x40
// (data returned on the next byte), direct command = cmd|0xC0,
// FIFO load = 0x80, FIFO read = 0x9F.
// ------------------------------------------------------------

static const char *TAG = "NFC";

// --- Registers ----------------------------------------------
#define R_OP_CONTROL        0x02 // en=0x80 tx_en=0x08 rx_en=0x40 en_fd_c1/c0=0x02/0x01
#define R_MODE_DEF          0x03 // mode 0x08 = ISO14443A
#define R_BIT_RATE          0x04 // 0x00 = 106 kbps
#define R_ISO14443A_SETTINGS 0x05 // bit0 antcl
#define R_AUX_DEF           0x0A
#define R_IRQ_MAIN          0x1A // l_osc=0x80 l_rxs=0x20 l_rxe=0x10 l_txe=0x08
#define R_IRQ_TIMER_NFC     0x1B // l_dct=0x80 l_cac=0x04 l_cat=0x02
#define R_FIFO_STATUS1      0x1E
#define R_FIFO_STATUS2      0x1F // bits[5:0]: bytes in FIFO
#define R_NUM_TX_BYTES1     0x22
#define R_NUM_TX_BYTES2     0x23
#define R_AUX_DISPLAY       0x31 // osc_ok=0x10
#define R_IC_IDENTITY       0x3F

// --- Direct commands ----------------------------------------
#define C_SET_DEFAULT           0xC1
#define C_STOP                  0xC2
#define C_TX_WITH_CRC           0xC4
#define C_TX_REQA               0xC6
#define C_NFC_INITIAL_FIELD_ON  0xC8
#define C_ADJUST_REGULATORS     0xD6
#define C_RESET_RX_GAIN         0xD5
#define C_CLEAR_FIFO            0xDB
#define C_RC_CAL                0xEA

#define IRQ_L_OSC 0x80
#define IRQ_L_RXS 0x20
#define IRQ_L_RXE 0x10
#define IRQ_L_TXE 0x08
#define IRQ_L_DCT 0x80
#define IRQ_L_CAC 0x04
#define IRQ_L_CAT 0x02

static spi_device_handle_t s_spi;
static bool s_ready;
static nfc_card_t s_card;
static TaskHandle_t s_task;
static volatile bool s_read_req;

bool nfc_ctl_ready(void) { return s_ready; }

nfc_card_t nfc_ctl_get(void)
{
    return s_card;
}

// ------------------------------------------------------------
// SPI primitives
// ------------------------------------------------------------

static void reg_write(uint8_t reg, uint8_t val)
{
    uint8_t tx[2] = { reg, val };
    spi_transaction_t t = { 0 };
    t.length = 16;
    t.tx_buffer = tx;
    spi_device_polling_transmit(s_spi, &t);
}

static uint8_t reg_read(uint8_t reg)
{
    uint8_t tx[2] = { (uint8_t)(reg | 0x40), 0x00 };
    uint8_t rx[2] = { 0, 0 };
    spi_transaction_t t = { 0 };
    t.length = 16;
    t.tx_buffer = tx;
    t.rxlength = 16;
    t.rx_buffer = rx;
    spi_device_polling_transmit(s_spi, &t);
    return rx[1];
}

static void direct_cmd(uint8_t cmd)
{
    uint8_t b = (uint8_t)(cmd | 0xC0);
    spi_transaction_t t = { 0 };
    t.length = 8;
    t.tx_buffer = &b;
    spi_device_polling_transmit(s_spi, &t);
}

static void fifo_load(const uint8_t *data, size_t len)
{
    uint8_t tx[16];
    if (len > sizeof(tx) - 1) {
        return;
    }
    tx[0] = 0x80; // FIFO load
    memcpy(tx + 1, data, len);
    spi_transaction_t t = { 0 };
    t.length = (len + 1) * 8;
    t.tx_buffer = tx;
    spi_device_polling_transmit(s_spi, &t);
}

static size_t fifo_read(uint8_t *out, size_t max)
{
    uint8_t n = reg_read(R_FIFO_STATUS2) & 0x3F;
    if (n > max) {
        n = max;
    }
    if (n == 0) {
        return 0;
    }
    uint8_t tx[16] = { 0 };
    uint8_t rx[sizeof(tx)] = { 0 };
    tx[0] = 0x9F; // FIFO read
    spi_transaction_t t = { 0 };
    t.length = (n + 1) * 8;
    t.tx_buffer = tx;
    t.rxlength = t.length;
    t.rx_buffer = rx;
    spi_device_polling_transmit(s_spi, &t);
    memcpy(out, rx + 1, n);
    return n;
}

// Wait for interrupt bits (poll IRQ_MAIN / IRQ_TIMER_NFC).
static bool wait_irq(uint8_t reg, uint8_t mask, int timeout_ms)
{
    for (int i = 0; i < timeout_ms; i++) {
        if (reg_read(reg) & mask) {
            return true;
        }
        vTaskDelay(1);
    }
    return false;
}

static void irq_clear(uint8_t reg, uint8_t mask)
{
    reg_write(reg, mask); // writing 1s clears the bits
}

// ------------------------------------------------------------
// Card read sequence (ISO14443A, 106 kbps)
// ------------------------------------------------------------

static esp_err_t field_on(void)
{
    // Oscillator on.
    reg_write(R_OP_CONTROL, 0x83); // en | en_fd_c1 | en_fd_c0
    if (!wait_irq(R_IRQ_MAIN, IRQ_L_OSC, 10)) {
        return ESP_ERR_TIMEOUT;
    }
    irq_clear(R_IRQ_MAIN, IRQ_L_OSC);
    if (!(reg_read(R_AUX_DISPLAY) & 0x10)) {
        return ESP_ERR_INVALID_STATE; // osc not OK
    }
    // Trim the regulators to the antenna load, then reset RX.
    direct_cmd(C_ADJUST_REGULATORS);
    if (!wait_irq(R_IRQ_TIMER_NFC, IRQ_L_DCT, 20)) {
        return ESP_ERR_TIMEOUT;
    }
    irq_clear(R_IRQ_TIMER_NFC, IRQ_L_DCT);
    direct_cmd(C_STOP);
    direct_cmd(C_RESET_RX_GAIN);

    // Collision avoidance field-on.
    irq_clear(R_IRQ_TIMER_NFC, IRQ_L_CAC | IRQ_L_CAT);
    direct_cmd(C_NFC_INITIAL_FIELD_ON);
    if (!wait_irq(R_IRQ_TIMER_NFC, IRQ_L_CAC | IRQ_L_CAT, 20)) {
        return ESP_ERR_TIMEOUT;
    }
    bool collision = (reg_read(R_IRQ_TIMER_NFC) & IRQ_L_CAC) != 0;
    irq_clear(R_IRQ_TIMER_NFC, IRQ_L_CAC | IRQ_L_CAT);
    return collision ? ESP_ERR_INVALID_STATE : ESP_OK;
}

static void field_off(void)
{
    direct_cmd(C_STOP);
    reg_write(R_OP_CONTROL, 0x00);
}

// Transceive a buffer with CRC; returns bytes received.
static size_t transceive(const uint8_t *tx, size_t tx_len,
                         uint8_t *rx, size_t rx_max)
{
    direct_cmd(C_CLEAR_FIFO);
    fifo_load(tx, tx_len);
    reg_write(R_NUM_TX_BYTES1, 0x00);
    reg_write(R_NUM_TX_BYTES2, (uint8_t)tx_len);
    irq_clear(R_IRQ_MAIN, IRQ_L_TXE | IRQ_L_RXS | IRQ_L_RXE);

    direct_cmd(C_TX_WITH_CRC);
    if (!wait_irq(R_IRQ_MAIN, IRQ_L_TXE, 10)) {
        return 0;
    }
    irq_clear(R_IRQ_MAIN, IRQ_L_TXE);
    if (!wait_irq(R_IRQ_MAIN, IRQ_L_RXE, 15)) {
        return 0;
    }
    size_t n = fifo_read(rx, rx_max);
    irq_clear(R_IRQ_MAIN, IRQ_L_RXE | IRQ_L_RXS);
    return n;
}

static void do_read(void)
{
    memset(&s_card, 0, sizeof(s_card));
    s_card.in_progress = true;

    // ISO14443A @ 106 kbps.
    reg_write(R_MODE_DEF, 0x08);
    reg_write(R_BIT_RATE, 0x00);
    reg_write(R_ISO14443A_SETTINGS, 0x01);

    esp_err_t err = field_on();
    if (err != ESP_OK) {
        field_off();
        s_card.in_progress = false;
        ESP_LOGI(TAG, "field-on failed (%s) - no card / busy air",
                 esp_err_to_name(err));
        return;
    }

    // REQA (7-bit frame, dedicated direct command).
    direct_cmd(C_TX_REQA);
    bool got = wait_irq(R_IRQ_MAIN, IRQ_L_TXE, 10);
    if (got) {
        irq_clear(R_IRQ_MAIN, IRQ_L_TXE);
        got = wait_irq(R_IRQ_MAIN, IRQ_L_RXE, 15);
    }
    uint8_t atqa[4];
    uint8_t atqa_len = got ? fifo_read(atqa, sizeof(atqa)) : 0;
    irq_clear(R_IRQ_MAIN, IRQ_L_RXE | IRQ_L_RXS);

    if (atqa_len < 2) {
        field_off();
        s_card.in_progress = false;
        return; // no card in the field
    }
    s_card.atqa = ((uint16_t)atqa[0] << 8) | atqa[1];

    // Anti-collision, up to two cascade levels (4 / 7 byte UIDs).
    uint8_t uid[10];
    uint8_t uid_len = 0;
    uint8_t sak = 0;
    uint8_t rx[8];
    uint8_t sel = 0x93;

    // Level 1: SEL + NVB 0x20 -> UID CL1 + BCC.
    uint8_t req[2] = { sel, 0x20 };
    size_t n = transceive(req, 2, rx, sizeof(rx));
    if (n == 5) {
        if (rx[0] == 0x88) {
            // Cascade tag: UID is 7 bytes, continue at level 2.
            memcpy(uid, rx + 1, 3);
            sel = 0x95;
            uint8_t req2[2] = { sel, 0x20 };
            n = transceive(req2, 2, rx, sizeof(rx));
            if (n != 5) {
                field_off();
                s_card.in_progress = false;
                return;
            }
            memcpy(uid + 3, rx, 4);
            uid_len = 7;
        } else {
            memcpy(uid, rx, 4);
            uid_len = 4;
        }
        // Select: SEL + NVB 0x70 + UID + BCC -> SAK.
        uint8_t bcc = (uint8_t)(rx[0] ^ rx[1] ^ rx[2] ^ rx[3]);
        uint8_t sc[7] = { sel, 0x70, rx[0], rx[1], rx[2], rx[3], bcc };
        n = transceive(sc, 7, rx, sizeof(rx));
        if (n >= 3) {
            sak = rx[0];
        }
    }

    field_off();

    if (uid_len > 0) {
        memcpy(s_card.uid, uid, uid_len);
        s_card.uid_len = uid_len;
        s_card.sak = sak;
        s_card.valid = true;
        char hex[3 * 11];
        for (int i = 0; i < uid_len; i++) {
            snprintf(hex + i * 3, 4, "%02X ", uid[i]);
        }
        ESP_LOGI(TAG, "UID (%d): %s ATQA 0x%04X SAK 0x%02X",
                 uid_len, hex, s_card.atqa, sak);
    }
    s_card.in_progress = false;
}

// ------------------------------------------------------------
// Worker + init
// ------------------------------------------------------------

static void nfc_task(void *arg)
{
    (void)arg;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        if (s_read_req) {
            s_read_req = false;
            do_read();
        }
    }
}

esp_err_t nfc_ctl_read_async(void)
{
    if (!s_ready) {
        return ESP_ERR_INVALID_STATE;
    }
    s_read_req = true;
    xTaskNotifyGive(s_task);
    return ESP_OK;
}

esp_err_t nfc_ctl_init(void)
{
    if (s_ready) {
        return ESP_OK;
    }
    esp_err_t err = board_spi_add_device(NFC_CS_GPIO, 1, 4000000, &s_spi);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "SPI device add failed: %s", esp_err_to_name(err));
        return err;
    }

    direct_cmd(C_SET_DEFAULT);
    vTaskDelay(pdMS_TO_TICKS(2));
    uint8_t id = reg_read(R_IC_IDENTITY);
    if (id == 0x00 || id == 0xFF) {
        ESP_LOGW(TAG, "no response from ST25R3916 (IC identity 0x%02X)", id);
        return ESP_ERR_NOT_FOUND;
    }
    ESP_LOGI(TAG, "ST25R3916 detected (IC identity 0x%02X)", id);

    if (xTaskCreate(nfc_task, "nfc", 4096, NULL, 5, &s_task) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    s_ready = true;
    return ESP_OK;
}
