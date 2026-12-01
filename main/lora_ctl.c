#include "lora_ctl.h"
#include "board_config.h"
#include "board_init.h"

#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_rom_sys.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include <string.h>
#include <stdio.h>

// ------------------------------------------------------------
// SX1262 LoRa driver. Command set per DS.SX1261-2.W.APP.
// All commands: NSS low, opcode, payload, NSS high; poll BUSY
// (high while busy) before/after every operation.
// ------------------------------------------------------------

static const char *TAG = "LORA";

// --- SX126x opcodes -----------------------------------------
#define SX_CMD_GET_STATUS            0xC0
#define SX_CMD_WRITE_REGISTER        0x0D
#define SX_CMD_READ_REGISTER         0x1D
#define SX_CMD_WRITE_BUFFER          0x0E
#define SX_CMD_READ_BUFFER           0x1E
#define SX_CMD_SET_STANDBY           0x80
#define SX_CMD_SET_RX                0x82
#define SX_CMD_SET_TX                0x83
#define SX_CMD_SET_SLEEP             0x84
#define SX_CMD_SET_PKT_TYPE          0x8A
#define SX_CMD_SET_RF_FREQUENCY      0x86
#define SX_CMD_SET_TX_PARAMS         0x8E
#define SX_CMD_SET_BUFFER_BASE       0x8F
#define SX_CMD_SET_MODULATION        0x8B
#define SX_CMD_SET_PKT_PARAMS        0x8C
#define SX_CMD_GET_RX_BUFFER_STATUS  0x13
#define SX_CMD_GET_PKT_STATUS        0x14
#define SX_CMD_SET_DIO_IRQ_PARAMS    0x08
#define SX_CMD_GET_IRQ_STATUS        0x12
#define SX_CMD_CLEAR_IRQ_STATUS      0x02
#define SX_CMD_SET_DIO2_RF_SWITCH    0x9D
// SetDIO3AsTCXOCtrl is opcode 0x97 (verified against the SX126x command
// table and the working T-Watch-Ultra driver in armSeb/Twatch-ultra).
// Opcode 0x91 does NOT exist - the chip silently ignores it, DIO3 never
// powers the TCXO, and every SetTx/SetRx then fails with cmdStatus 5.
#define SX_CMD_SET_DIO3_TCXO_CTRL    0x97
#define SX_CMD_CALIBRATE             0x89
#define SX_CMD_CALIBRATE_IMAGE       0x98
#define SX_CMD_SET_REGULATOR_MODE    0x96
// NOTE: there is no SetOcp COMMAND on the SX126x - the OCP trim lives in
// register 0x08E7. Opcode 0x0E is WriteBuffer (the old code accidentally
// wrote garbage into the FIFO instead of setting the current limit).
#define SX_REG_OCP                   0x08E7
#define SX_CMD_GET_PKT_TYPE          0x11
#define SX_CMD_GET_DEVICE_ERRORS     0x17
#define SX_CMD_CLEAR_DEVICE_ERRORS   0x07
// LoRa sync word registers (0x1424 = RadioLib private network = MeshCore).
#define SX_REG_SYNCWORD1             0x0740
#define SX_REG_SYNCWORD2             0x0741
// RX gain register: bit1 set = boosted gain (0x96 vs 0x94).
#define SX_REG_RX_GAIN               0x08AC
// TX clamp (errata 15.2): protect the PA from antenna mismatch.
#define SX_REG_TX_CLAMP              0x08D8
// Max LoRa payload on air (explicit header, CRC on).
#define SX_LORA_MAX_PKT              255

// --- IRQ bits (GetIrqStatus) --------------------------------
#define SX_IRQ_TX_DONE   (1u << 0)
#define SX_IRQ_RX_DONE   (1u << 1)
#define SX_IRQ_TIMEOUT   (1u << 9)
#define SX_IRQ_CRC_ERR   (1u << 6)
#define SX_IRQ_ALL       0x03FF

#define SX_STANDBY_RC    0x00
#define SX_PKT_LORA      0x01

// LoRa modem params: SF7, BW125 (0x04), CR 4/5 (0x01), LDRO off.
#define SX_SF            7
#define SX_BW            0x04
#define SX_CR            0x01

// Chat-mode defaults (restored when an exclusive claimant releases).
#define SX_CHAT_FREQ_HZ  ((uint32_t)LORA_FREQ_HZ_DEFAULT)
#define SX_CHAT_POWER_DBM 14
#define SX_CHAT_PREAMBLE 8

#define LORA_TASK_STACK  6144
#define LORA_TX_TIMEOUT_TICKS pdMS_TO_TICKS(3000)

typedef struct {
    uint8_t data[LORA_MAX_PAYLOAD];
    size_t  len;
    uint32_t freq_hz;
} lora_tx_req_t;

static spi_device_handle_t s_spi;
static lora_status_t s_status;
static char s_last_rx[LORA_MAX_PAYLOAD];
static QueueHandle_t s_tx_queue;
static volatile uint32_t s_freq_hz = (uint32_t)LORA_FREQ_HZ_DEFAULT;
static TaskHandle_t s_task;
static lora_rx_cb_t s_rx_cb;

// Exclusive-claim state: the mesh stack parks the worker and drives the
// chip directly through the lora_ll_* entry points below.
static volatile bool s_claimed = false;
static volatile bool s_parked = false;
static SemaphoreHandle_t s_resume_sem;

// Preamble length for packet params (chat: 8; MeshCore SF<=8: 32).
static uint8_t s_preamble = 8;
// Active raw-mode (ll_apply) modem params, used to compute the radio-side
// TX timeout in lora_ll_send: the SetTx timeout must exceed the packet's
// time-on-air or the chip aborts mid-packet (observed as ESP_ERR_TIMEOUT
// on every MeshCore advert at SF8/BW62.5/CR4/8, whose 109-byte packets
// need ~1.1 s against the old hardcoded 1.0 s timeout).
static uint8_t s_ll_sf = 7;
static uint32_t s_ll_bw = 125000;
static uint8_t s_ll_cr_denom = 5;
// One-shot mesh-mode TX self-test (see ll_radio_diag).
static bool s_ll_diag_done = false;
static void ll_radio_diag(int8_t power_dbm);
// Instantaneous RSSI of the most recent GetPacketStatus read.
static volatile int s_inst_rssi = -128;
// Last received packet metadata (raw mode).
static volatile int8_t s_ll_rssi = 0;
static volatile float s_ll_snr = 0.0f;

void lora_worker_task(void *arg); // defined below

bool lora_ctl_ready(void) { return s_status.ready; }
const char *lora_ctl_last_rx(void) { return s_last_rx; }

bool lora_ctl_get_status(lora_status_t *out)
{
    if (out == NULL) {
        return false;
    }
    *out = s_status;
    return s_status.ready;
}

// ------------------------------------------------------------
// Low-level SPI
// ------------------------------------------------------------

static void wait_busy(void)
{
    // Fast path: nearly all commands finish within microseconds, so spin
    // briefly for timing precision (the TCXO probe and the init logs rely
    // on it). Fall back to tick delays with a hard 100 ms deadline; never
    // depend on the tick rate for correctness.
    int64_t t0 = esp_timer_get_time();
    for (;;) {
        if (gpio_get_level(LORA_BUSY_GPIO) == 0) {
            return;
        }
        int64_t elapsed = esp_timer_get_time() - t0;
        if (elapsed > 100000) {
            ESP_LOGW(TAG, "BUSY stuck high %lld ms - command may not have executed",
                     (long long)(elapsed / 1000));
            return;
        }
        if (elapsed < 2000) {
            esp_rom_delay_us(25);
        } else {
            vTaskDelay(1);
        }
    }
}

static void sx_write(const uint8_t *data, size_t len)
{
    wait_busy();
    spi_transaction_t t = { 0 };
    t.length = len * 8;
    t.tx_buffer = data;
    esp_err_t err = spi_device_polling_transmit(s_spi, &t);
    if (err != ESP_OK) {
        static int s_suppress;
        if (s_suppress++ % 50 == 0) {
            ESP_LOGE(TAG, "SPI write failed: %s", esp_err_to_name(err));
        }
    }
    // ST reference-driver pattern: after NSS goes high the chip raises BUSY
    // while it processes the command; wait for completion before the next
    // NSS-low phase or the chip silently DROPS the following command. This
    // wait also costs the real processing time (e.g. ~5 ms for TCXO), so a
    // zero-ish wait here is evidence the command was never accepted.
    wait_busy();
}

// Opcode + payload + optional rx tail (read commands return data
// after one status byte).
static void sx_cmd_read(uint8_t op, const uint8_t *args, size_t args_len,
                        uint8_t *out, size_t out_len)
{
    wait_busy();
    size_t tx_len = 1 + args_len + 1 + out_len; // op, args, dummy, data
    uint8_t tx[64] = { 0 };
    uint8_t rx[sizeof(tx)] = { 0 };
    if (tx_len > sizeof(tx)) {
        return;
    }
    tx[0] = op;
    if (args_len) {
        memcpy(tx + 1, args, args_len);
    }
    spi_transaction_t t = { 0 };
    t.length = tx_len * 8;
    t.tx_buffer = tx;
    t.rxlength = tx_len * 8;
    t.rx_buffer = rx;
    spi_device_polling_transmit(s_spi, &t);
    if (out && out_len) {
        memcpy(out, rx + 1 + args_len + 1, out_len);
    }
}

static void sx_write_cmd(uint8_t op, const uint8_t *data, size_t len)
{
    uint8_t buf[16];
    if (len > sizeof(buf) - 1) {
        return;
    }
    buf[0] = op;
    memcpy(buf + 1, data, len);
    sx_write(buf, len + 1);
}

// WriteRegister: opcode, address MSB/LSB, value.
static void sx_write_reg(uint16_t addr, uint8_t val)
{
    uint8_t b[4] = {
        SX_CMD_WRITE_REGISTER, (uint8_t)(addr >> 8), (uint8_t)addr, val
    };
    sx_write(b, 4);
}

static void set_standby(void)
{
    uint8_t rc = SX_STANDBY_RC;
    sx_write_cmd(SX_CMD_SET_STANDBY, &rc, 1);
}

static void clear_irq(void)
{
    uint16_t all = SX_IRQ_ALL;
    uint8_t b[2] = { (uint8_t)(all >> 8), (uint8_t)all };
    sx_write_cmd(SX_CMD_CLEAR_IRQ_STATUS, b, 2);
}

static uint16_t get_irq(void)
{
    uint8_t st[2];
    sx_cmd_read(SX_CMD_GET_IRQ_STATUS, NULL, 0, st, 2);
    return ((uint16_t)st[0] << 8) | st[1];
}

// GetStatus (0xC0). MISO layout for SX126x read commands is
// [junk during opcode][status][data...]; sx_cmd_read starts copying at the
// data, so the status byte must be read from rx[1] here. Bits[6:4] of the
// status byte = chip mode, bits[3:1] = command status for the PREVIOUS
// command.
static uint8_t sx_get_status(void)
{
    wait_busy();
    uint8_t tx[3] = { SX_CMD_GET_STATUS, 0x00, 0x00 };
    uint8_t rx[3] = { 0 };
    spi_transaction_t t = { 0 };
    t.length = 24;
    t.tx_buffer = tx;
    t.rxlength = 24;
    t.rx_buffer = rx;
    spi_device_polling_transmit(s_spi, &t);
    wait_busy();
    return rx[1];
}

static const char *sx_chip_mode_name(uint8_t status)
{
    switch ((status >> 4) & 0x07) {
        case 2: return "STBY_RC";
        case 3: return "STBY_XOSC";
        case 4: return "FS";
        case 5: return "RX";
        case 6: return "TX";
        default: return "?";
    }
}

// Command status (bits[3:1]): 2=data available, 3=cmd timeout,
// 4=processing error, 5=FAILED TO EXECUTE, 6=TX/RX done.
static uint8_t sx_cmd_status(uint8_t status)
{
    return (status >> 1) & 0x07;
}

// GetDeviceErrors (0x17): OpError bits - bit2 PLL_CALIB_ERR, bit5
// XOSC_START_ERR (no 32 MHz clock), bit6 PLL_START_ERR, bit7 BROWNOUT.
static uint16_t sx_get_device_errors(void)
{
    uint8_t e[2] = { 0 };
    sx_cmd_read(SX_CMD_GET_DEVICE_ERRORS, NULL, 0, e, 2);
    return ((uint16_t)e[0] << 8) | e[1];
}

// GetDeviceErrors does NOT clear the register on read - only this command
// does. Clear before each readback that must reflect fresh state.
static void sx_clear_device_errors(void)
{
    uint8_t dummy[2] = { 0x00, 0x00 };
    sx_write_cmd(SX_CMD_CLEAR_DEVICE_ERRORS, dummy, 2);
}

static void sx_log_device_errors(const char *when)
{
    uint16_t e = sx_get_device_errors();
    if (e) {
        ESP_LOGW(TAG, "%s: device errors 0x%04X%s%s%s%s", when, e,
                 (e & (1 << 2)) ? " PLL_CALIB" : "",
                 (e & (1 << 5)) ? " XOSC_START" : "",
                 (e & (1 << 6)) ? " PLL_START" : "",
                 (e & (1 << 7)) ? " BROWNOUT" : "");
    } else {
        ESP_LOGI(TAG, "%s: device errors 0x0000 (clean)", when);
    }
}

static uint8_t sx_read_reg(uint16_t addr)
{
    uint8_t args[2] = { (uint8_t)(addr >> 8), (uint8_t)addr };
    uint8_t v = 0;
    sx_cmd_read(SX_CMD_READ_REGISTER, args, 2, &v, 1);
    return v;
}

// Verify the command the chip just executed: cmdStatus 0x5 means the chip
// REJECTED it ("failed to execute" - BUSY race or RF engine cannot start,
// e.g. no 32 MHz clock because the TCXO command never took effect).
static void sx_check_cmd(const char *name)
{
    uint8_t st = sx_get_status();
    if (sx_cmd_status(st) == 0x5) {
        ESP_LOGE(TAG, "%s: chip FAILED to execute (mode %s, cmdStatus 5)",
                 name, sx_chip_mode_name(st));
    } else {
        ESP_LOGI(TAG, "%s: accepted (mode %s, cmdStatus %u)",
                 name, sx_chip_mode_name(st), sx_cmd_status(st));
    }
}

static void set_frequency(uint32_t hz)
{
    uint64_t val = ((uint64_t)hz << 25) / 32000000ULL;
    uint8_t b[4] = {
        (uint8_t)(val >> 24), (uint8_t)(val >> 16),
        (uint8_t)(val >> 8),  (uint8_t)val,
    };
    sx_write_cmd(SX_CMD_SET_RF_FREQUENCY, b, 4);
}

// Put radio into continuous RX on the current frequency.
static void enter_rx(void)
{
    uint8_t pp[6] = {
        0x00, s_preamble,       // preamble: MSB, LSB (16-bit value!)
        0x00,                   // explicit header
        SX_LORA_MAX_PKT,        // max payload (RX) - 255, MeshCore MTU
        0x01,                   // CRC on
        0x00,                   // standard IQ
    };
    sx_write_cmd(SX_CMD_SET_PKT_PARAMS, pp, 6);
    set_frequency(s_freq_hz);
    uint8_t to[3] = { 0xFF, 0xFF, 0xFF }; // continuous
    sx_write_cmd(SX_CMD_SET_RX, to, 3);
}

// Re-apply the chat-mode modem parameters (called after an exclusive
// claimant releases the radio).
static void apply_chat_params(void)
{
    s_freq_hz = SX_CHAT_FREQ_HZ;
    s_preamble = SX_CHAT_PREAMBLE;
    uint8_t mod[4] = { SX_SF, SX_BW, SX_CR, 0x00 };  // SF7 BW125 CR4/5, LDRO off
    sx_write_cmd(SX_CMD_SET_MODULATION, mod, 4);
    uint8_t tp[2] = { SX_CHAT_POWER_DBM, 0x04 };
    sx_write_cmd(SX_CMD_SET_TX_PARAMS, tp, 2);
}

// ------------------------------------------------------------
// Init
// ------------------------------------------------------------

static esp_err_t sx_reset(void)
{
    gpio_set_level(LORA_RST_GPIO, 0);
    vTaskDelay(pdMS_TO_TICKS(2));
    gpio_set_level(LORA_RST_GPIO, 1);
    vTaskDelay(pdMS_TO_TICKS(10));
    wait_busy();
    return ESP_OK;
}

esp_err_t lora_ctl_init(void)
{
    if (s_status.ready) {
        return ESP_OK;
    }

    // GPIOs
    gpio_config_t out_cfg = {
        .pin_bit_mask = (1ULL << LORA_NSS_GPIO) | (1ULL << LORA_RST_GPIO),
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&out_cfg);
    gpio_config_t in_cfg = {
        .pin_bit_mask = (1ULL << LORA_BUSY_GPIO),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&in_cfg);
    gpio_set_level(LORA_NSS_GPIO, 1);
    gpio_set_level(LORA_RST_GPIO, 1);

    esp_err_t err = board_spi_add_device(LORA_NSS_GPIO, 0, 4000000, &s_spi);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "SPI device add failed: %s", esp_err_to_name(err));
        return err;
    }

    sx_reset();

    // Sanity check: GetStatus must respond and report STBY_RC. The chip can
    // miss the first command after reset - retry a few times before giving up.
    uint8_t st = 0;
    for (int i = 0; i < 3; i++) {
        set_standby();
        st = sx_get_status();
        if (((st >> 4) & 0x07) == 2) break;   // STBY_RC
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    if (st == 0x00 || st == 0xFF || ((st >> 4) & 0x07) != 2) {
        ESP_LOGW(TAG, "no valid response from SX1262 (status 0x%02X) - radio absent?", st);
        return ESP_ERR_NOT_FOUND;
    }
    ESP_LOGI(TAG, "post-reset status 0x%02X (mode %s)", st, sx_chip_mode_name(st));

    // Standard bring-up (SX1262 rev >= 2). Order matters: TCXO control
    // must be set BEFORE calibrate - the calibration runs against the
    // TCXO reference. Without DIO3 TCXO power the chip answers SPI but
    // rejects every SetTx/SetRx with cmdStatus=5 "failed to execute"
    // (the RF engine has no 32 MHz clock).
    set_standby();                                   // STANDBY_RC

    // LilyGO powers the module's 32 MHz TCXO from DIO3. LilyGO's own SX1262
    // examples and the LoRa-Pager firmware set 3.0 V explicitly; RadioLib's
    // 1.6 V default under-volts the TCXO on this module family, so the clock
    // never starts (XOSC_START_ERR) and every SetTx/SetRx is rejected with
    // cmdStatus 5 while SPI reads still work. Probe candidate voltages and
    // VERIFY each one functionally: a full Calibrate (which includes the
    // XOSC calibration) followed by a GetDeviceErrors readback. BUSY-hold
    // length is NOT a usable signal here - the chip releases BUSY early on
    // the SetDIO3AsTCXOCtrl command itself; its timeout applies later, at
    // the next transition into STBY_XOSC.
    static const struct { uint8_t code; const char *name; } tcxo_candidates[] = {
        { 0x02, "1.8 V" },   // value proven on the T-Watch-Ultra (armSeb/Twatch-ultra)
        { 0x06, "3.0 V" },   // LilyGO family default (examples, LoRa Pager)
        { 0x00, "1.6 V" },   // RadioLib default
    };
    bool tcxo_ok = false;
    for (size_t i = 0; i < sizeof(tcxo_candidates) / sizeof(tcxo_candidates[0]); i++) {
        sx_clear_device_errors();
        set_standby();
        uint8_t tcxo[4] = {
            tcxo_candidates[i].code,
            0x00, 0x01, 0x40,        // 320 * 15.625 us = 5 ms ramp timeout
        };
        sx_write_cmd(SX_CMD_SET_DIO3_TCXO_CTRL, tcxo, 4);
        vTaskDelay(pdMS_TO_TICKS(6));   // let the TCXO start and settle
        uint8_t cal = 0x7F;             // calibrate all, incl. XOSC against the TCXO
        sx_write_cmd(SX_CMD_CALIBRATE, &cal, 1);
        uint16_t errs = sx_get_device_errors();
        if ((errs & (1 << 5)) == 0) {
            ESP_LOGI(TAG, "TCXO clock OK at %s (device errors 0x%04X)",
                     tcxo_candidates[i].name, errs);
            tcxo_ok = true;
            break;
        }
        ESP_LOGW(TAG, "TCXO %s failed (device errors 0x%04X, XOSC_START) - trying next voltage",
                 tcxo_candidates[i].name, errs);
    }
    if (!tcxo_ok) {
        ESP_LOGE(TAG, "no TCXO voltage produced a 32 MHz clock - radio cannot run RF ops");
    }
    sx_clear_device_errors();           // start config from a clean error state

    uint8_t img[2] = { 0xD7, 0xDB }; // 863-870 MHz band
    sx_write_cmd(SX_CMD_CALIBRATE_IMAGE, img, 2);
    sx_log_device_errors("after image calibrate");

    uint8_t pkt = SX_PKT_LORA;
    sx_write_cmd(SX_CMD_SET_PKT_TYPE, &pkt, 1);
    // DC-DC regulator (0x01). This matches RadioLib's and LilyGO's vendor
    // default (begin(useRegulatorLDO=false)) - the module carries the
    // DCC_SW inductors. LDO mode (0x00) also works but draws more current.
    uint8_t reg = 0x01;
    sx_write_cmd(SX_CMD_SET_REGULATOR_MODE, &reg, 1);
    uint8_t dio2 = 0x01;
    sx_write_cmd(SX_CMD_SET_DIO2_RF_SWITCH, &dio2, 1);
    // OCP: raise the current limit via the OCP register (0x38 = 140 mA)
    // like RadioLib does - the default trim is enough at 14 dBm, but set
    // it explicitly through the correct path.
    sx_write_reg(SX_REG_OCP, 0x38);

    // Errata 15.2: clamp the PA against antenna mismatch (external antenna
    // unplugged / badly matched), as the reference T-Watch-Ultra driver does.
    sx_write_reg(SX_REG_TX_CLAMP, sx_read_reg(SX_REG_TX_CLAMP) | 0x1E);

    // LoRa sync word: MeshCore peers use RadioLib's private-network
    // sync word 0x1424 (registers 0x0740/0x0741). The chip's reset
    // default happens to be the same value, but set it explicitly so
    // interop does not depend on the chip's power-on state.
    sx_write_reg(SX_REG_SYNCWORD1, 0x14);
    sx_write_reg(SX_REG_SYNCWORD2, 0x24);

    // RX boosted gain (RadioLib/MeshCore option; improves link budget).
    sx_write_reg(SX_REG_RX_GAIN, sx_read_reg(SX_REG_RX_GAIN) | 0x02);

    uint8_t bb[2] = { 0x00, 0x00 };
    sx_write_cmd(SX_CMD_SET_BUFFER_BASE, bb, 2);

    // Tx power 14 dBm, ramp 200 us.
    uint8_t tp[2] = { 14, 0x04 };
    sx_write_cmd(SX_CMD_SET_TX_PARAMS, tp, 2);

    // LDRO: required for SF>=11 at low BW only - off here.
    uint8_t mod_full[4] = { SX_SF, SX_BW, SX_CR, 0x00 };
    sx_write_cmd(SX_CMD_SET_MODULATION, mod_full, 4);

    // Verify the critical configuration command was accepted. Note: a
    // GetPacketType readback right after reset returns the DEFAULT value
    // (0x01 = LoRa) and proves nothing on its own.
    sx_check_cmd("SetModulationParams");
    uint8_t pt_check = 0;
    sx_cmd_read(SX_CMD_GET_PKT_TYPE, NULL, 0, &pt_check, 1);
    ESP_LOGI(TAG, "packet type readback 0x%02X (0x01 = LoRa)", pt_check);

    // Map TX_DONE / RX_DONE / RX timeout / CRC error onto DIO1 (the IRQ
    // register is polled, but mapping keeps the wired DIO1 usable).
    uint16_t irq_mask = SX_IRQ_TX_DONE | SX_IRQ_RX_DONE |
                        SX_IRQ_TIMEOUT | SX_IRQ_CRC_ERR;
    uint8_t irqp[8] = {
        (uint8_t)(irq_mask >> 8), (uint8_t)irq_mask,
        (uint8_t)(irq_mask >> 8), (uint8_t)irq_mask,
    };
    sx_write_cmd(SX_CMD_SET_DIO_IRQ_PARAMS, irqp, 8);

    set_standby();
    clear_irq();
    enter_rx();

    // Proof of life: after SetRx(continuous) the chip must report RX mode.
    uint8_t st_rx = sx_get_status();
    if (((st_rx >> 4) & 0x07) == 5) {
        ESP_LOGI(TAG, "receiver armed: chip in RX mode (status 0x%02X)", st_rx);
    } else {
        ESP_LOGE(TAG, "SetRx did not engage - chip in %s mode (status 0x%02X, "
                 "cmdStatus %u). If SetTx fails the same way, the RF engine "
                 "has no clock: check TCXO lines above.",
                 sx_chip_mode_name(st_rx), st_rx, sx_cmd_status(st_rx));
    }

    s_status.ready = true;
    s_status.freq_hz = s_freq_hz;

    s_tx_queue = xQueueCreate(4, sizeof(lora_tx_req_t));
    if (s_tx_queue == NULL) {
        return ESP_ERR_NO_MEM;
    }
    if (s_resume_sem == NULL) {
        s_resume_sem = xSemaphoreCreateBinary();
        if (s_resume_sem == NULL) {
            return ESP_ERR_NO_MEM;
        }
    }
    if (xTaskCreate(lora_worker_task, "lora", LORA_TASK_STACK, NULL, 5, &s_task) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }

    ESP_LOGI(TAG, "SX1262 ready (868.1 MHz SF7 BW125, status 0x%02X)", st);
    return ESP_OK;
}// ------------------------------------------------------------
// Worker: drains the TX queue, returns to RX between packets.
// ------------------------------------------------------------

void lora_worker_task(void *arg)
{
    (void)arg;
    lora_tx_req_t req;

    for (;;) {
        // Exclusive claim: park until released. On resume, re-apply the
        // chat-mode modem parameters (the claimant may have left the chip
        // on a different SF/BW/frequency) and go back to RX.
        if (s_claimed) {
            s_parked = true;
            xSemaphoreTake(s_resume_sem, portMAX_DELAY);
            s_parked = false;

            if (!s_claimed) {
                set_standby();
                apply_chat_params();
                enter_rx();
            }
            continue;
        }

        if (xQueueReceive(s_tx_queue, &req, pdMS_TO_TICKS(50)) == pdTRUE) {
            size_t len = req.len;
            if (len > LORA_MAX_PAYLOAD - 1) {
                len = LORA_MAX_PAYLOAD - 1;
            }
            s_freq_hz = req.freq_hz ? req.freq_hz : s_freq_hz;

            // Stop RX, load buffer, transmit.
            set_standby();
            clear_irq();

            uint8_t bb[2] = { 0x00, 0x00 };
            sx_write_cmd(SX_CMD_SET_BUFFER_BASE, bb, 2);
            uint8_t wb[1 + LORA_MAX_PAYLOAD];
            wb[0] = SX_CMD_WRITE_BUFFER;
            wb[1] = 0x00; // offset
            memcpy(wb + 2, req.data, len);
            sx_write(wb, len + 2);

            uint8_t pp[6] = {
                0x00, s_preamble,              // preamble: MSB, LSB
                0x00,                          // explicit header
                (uint8_t)len,                  // payload length
                0x01,                          // CRC on
                0x00,                          // standard IQ
            };
            sx_write_cmd(SX_CMD_SET_PKT_PARAMS, pp, 6);
            set_frequency(s_freq_hz);
            s_status.freq_hz = s_freq_hz;

            // TX timeout: ~1 s in 15.625 us units.
            uint32_t tt = 64000;
            uint8_t tb[3] = { (uint8_t)(tt >> 16), (uint8_t)(tt >> 8), (uint8_t)tt };
            sx_write_cmd(SX_CMD_SET_TX, tb, 3);

            // Wait for TX_DONE. Poll longer than the radio-side TX
            // timeout (64000 * 15.625 us = 1 s) so the TIMEOUT flag is
            // observable instead of racing it.
            bool ok = false;
            uint16_t irq = 0;
            uint8_t mid_status = 0;
            for (int i = 0; i < 150; i++) {
                irq = get_irq();
                if (i == 10) {
                    // ~100 ms after SetTx: chip mode tells us whether TX
                    // actually started - "TX" = transmitting, "STBY_RC" =
                    // SetTx was rejected / never left standby, "RX" =
                    // SetRx still running (SetStandby never took effect).
                    sx_cmd_read(SX_CMD_GET_STATUS, NULL, 0, &mid_status, 1);
                }
                if (irq & (SX_IRQ_TX_DONE | SX_IRQ_TIMEOUT)) {
                    break;
                }
                vTaskDelay(pdMS_TO_TICKS(10));
            }
            ok = (irq & SX_IRQ_TX_DONE) != 0;
            s_status.tx_count++;
            s_status.last_tx_ok = ok;
            if (!ok) {
                // Dump chip state BEFORE clearing the IRQ flags - the
                // old code cleared first, so the logged IRQ register was
                // always 0x0000 and told us nothing.
                uint8_t st = 0;
                uint8_t pt = 0;
                sx_cmd_read(SX_CMD_GET_STATUS, NULL, 0, &st, 1);
                sx_cmd_read(SX_CMD_GET_PKT_TYPE, NULL, 0, &pt, 1);
                ESP_LOGW(TAG, "TX failed (irq 0x%04X, mode %s, cmd %u, "
                         "pktType 0x%02X, status@100ms mode %s cmd %u)",
                         irq, sx_chip_mode_name(st), sx_cmd_status(st), pt,
                         sx_chip_mode_name(mid_status), sx_cmd_status(mid_status));
                if (sx_cmd_status(st) == 0x5) {
                    ESP_LOGW(TAG, "TX: chip rejected SetTx - RF engine not "
                             "starting (clock/TCXO), see init diagnostics");
                }
            }
            clear_irq();
            set_standby();
            enter_rx();
        } else {
            // Idle: check for a received packet.
            uint16_t irq = get_irq();
            if (irq & (SX_IRQ_RX_DONE | SX_IRQ_CRC_ERR)) {
                uint8_t bs[2];
                sx_cmd_read(SX_CMD_GET_RX_BUFFER_STATUS, NULL, 0, bs, 2);
                uint8_t plen = bs[0];
                uint8_t poff = bs[1];
                if (plen > 0) {
                    // ReadBuffer: opcode, offset, dummy, data...
                    wait_busy();
                    uint8_t tx[3 + LORA_MAX_PAYLOAD] = { 0 };
                    uint8_t rx[sizeof(tx)] = { 0 };
                    tx[0] = SX_CMD_READ_BUFFER;
                    tx[1] = poff;
                    spi_transaction_t t = { 0 };
                    t.length = (3 + plen) * 8;
                    t.tx_buffer = tx;
                    t.rxlength = t.length;
                    t.rx_buffer = rx;
                    spi_device_polling_transmit(s_spi, &t);
                    memcpy(s_last_rx, rx + 3, plen);
                    s_last_rx[plen] = '\0';

                    uint8_t ps[3];
                    sx_cmd_read(SX_CMD_GET_PKT_STATUS, NULL, 0, ps, 3);
                    s_status.last_rssi = -(int8_t)ps[0] / 2;
                    int8_t snr_raw = (int8_t)ps[1];
                    s_status.last_snr = snr_raw / 4.0f;
                    s_status.rx_count++;
                    ESP_LOGI(TAG, "RX %u bytes rssi %d snr %.1f: %s",
                             plen, s_status.last_rssi,
                             (double)s_status.last_snr, s_last_rx);
                    if (s_rx_cb) {
                        s_rx_cb((const uint8_t *)s_last_rx, plen,
                                s_status.last_rssi, s_status.last_snr);
                    }
                }
                clear_irq();
                enter_rx();
            }
        }
    }
}

esp_err_t lora_ctl_send(const char *msg)
{
    if (s_claimed) {
        return ESP_ERR_INVALID_STATE;   // radio owned by the mesh stack
    }
    if (!s_status.ready || s_tx_queue == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    lora_tx_req_t req = { 0 };
    req.len = snprintf((char *)req.data, sizeof(req.data), "%s", msg ? msg : "");
    req.freq_hz = 0; // keep current
    return xQueueSend(s_tx_queue, &req, 0) == pdTRUE ? ESP_OK : ESP_ERR_NO_MEM;
}

esp_err_t lora_ctl_send_raw(const uint8_t *data, size_t len)
{
    if (s_claimed) {
        return ESP_ERR_INVALID_STATE;   // radio owned by the mesh stack
    }
    if (!s_status.ready || s_tx_queue == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    if (data == NULL || len == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    if (len > LORA_MAX_PAYLOAD - 1) {
        len = LORA_MAX_PAYLOAD - 1;
    }
    lora_tx_req_t req = { 0 };
    memcpy(req.data, data, len);
    req.len = len;
    req.freq_hz = 0;
    return xQueueSend(s_tx_queue, &req, 0) == pdTRUE ? ESP_OK : ESP_ERR_NO_MEM;
}

void lora_ctl_set_rx_cb(lora_rx_cb_t cb)
{
    s_rx_cb = cb;
}

esp_err_t lora_ctl_set_frequency(uint32_t hz)
{
    if (hz < 150000000 || hz > 960000000) {
        return ESP_ERR_INVALID_ARG;
    }
    s_freq_hz = hz;
    return ESP_OK;
}

// ------------------------------------------------------------
// Exclusive raw access (MeshCore stack)
// ------------------------------------------------------------

bool lora_ctl_is_claimed(void)
{
    return s_claimed;
}

esp_err_t lora_ctl_claim_exclusive(uint32_t timeout_ms)
{
    if (!s_status.ready || s_resume_sem == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    if (s_claimed) {
        return ESP_OK;   // idempotent
    }
    s_claimed = true;
    // The worker parks at the top of its loop; if it is mid-TX we wait for
    // it to finish first (up to the caller's timeout).
    int waited = 0;
    while (!s_parked && waited < (int)timeout_ms) {
        vTaskDelay(pdMS_TO_TICKS(10));
        waited += 10;
    }
    if (!s_parked) {
        s_claimed = false;
        return ESP_ERR_TIMEOUT;
    }
    set_standby();
    return ESP_OK;
}

esp_err_t lora_ctl_release_exclusive(void)
{
    if (!s_claimed) {
        return ESP_OK;
    }
    s_claimed = false;
    // The parked worker re-applies chat parameters and returns to RX.
    xSemaphoreGive(s_resume_sem);
    return ESP_OK;
}

// SX126x LoRa BW register code from bandwidth in Hz.
static uint8_t bw_code(uint32_t bw_hz)
{
    uint32_t khz = (bw_hz + 500) / 1000;   // round to nearest kHz
    if (khz >= 7   && khz <= 9)    return 0x00;  // 7.81 kHz
    if (khz >= 10  && khz <= 11)   return 0x08;  // 10.42 kHz
    if (khz >= 15  && khz <= 16)   return 0x01;  // 15.63 kHz
    if (khz >= 20  && khz <= 21)   return 0x09;  // 20.83 kHz
    if (khz >= 31  && khz <= 32)   return 0x02;  // 31.25 kHz
    if (khz >= 41  && khz <= 42)   return 0x0A;  // 41.67 kHz
    if (khz >= 61  && khz <= 64)   return 0x03;  // 62.5 kHz
    if (khz >= 123 && khz <= 127)  return 0x04;  // 125 kHz
    if (khz >= 248 && khz <= 252)  return 0x05;  // 250 kHz
    if (khz >= 498 && khz <= 502)  return 0x06;  // 500 kHz
    return 0xFF;
}

esp_err_t lora_ll_apply(const lora_radio_params_t *p)
{
    if (!s_claimed || p == NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    uint32_t freq = p->freq_hz ? p->freq_hz : s_freq_hz;
    uint8_t sf = p->sf ? p->sf : SX_SF;
    uint32_t bw = p->bw_hz ? p->bw_hz : 125000;
    uint8_t cr = p->cr_denom ? (uint8_t)(p->cr_denom - 4) : SX_CR;
    uint8_t pre = p->preamble ? p->preamble : SX_CHAT_PREAMBLE;
    int8_t power = (p->tx_power_dbm == -128) ? SX_CHAT_POWER_DBM : p->tx_power_dbm;

    if (sf < 5 || sf > 12 || cr > 4) {
        return ESP_ERR_INVALID_ARG;
    }
    uint8_t bw_c = bw_code(bw);
    if (bw_c == 0xFF) {
        return ESP_ERR_INVALID_ARG;
    }

    // LDRO: required when the symbol duration exceeds 16 ms
    // (sym_us = 2^sf * 1e6 / bw_hz).
    uint64_t sym_us = (1ULL << sf) * 1000000ULL / bw;
    uint8_t ldro = (sym_us > 16000) ? 0x01 : 0x00;

    set_standby();
    uint8_t mod[4] = { sf, bw_c, cr, ldro };
    sx_write_cmd(SX_CMD_SET_MODULATION, mod, 4);

    s_preamble = pre;
    s_ll_sf = sf;
    s_ll_bw = bw;
    s_ll_cr_denom = cr + 4;
    s_freq_hz = freq;
    s_status.freq_hz = freq;

    uint8_t tp[2] = { (uint8_t)power, 0x04 };  // ramp 200 us
    sx_write_cmd(SX_CMD_SET_TX_PARAMS, tp, 2);

    // Packet params are applied by enter_rx()/send paths; apply RX params
    // here too so lora_ll_recv() works right away.
    uint8_t pp[6] = {
        pre, 0x00, 0x00, SX_LORA_MAX_PKT, 0x01, 0x00,
    };
    sx_write_cmd(SX_CMD_SET_PKT_PARAMS, pp, 6);
    set_frequency(freq);
    uint8_t to[3] = { 0xFF, 0xFF, 0xFF };
    sx_write_cmd(SX_CMD_SET_RX, to, 3);

    // Catch a rejected SetRx here rather than discovering a dead receiver
    // through silence on air: cmdStatus 5 or a chip mode that is not RX
    // means the command did not engage.
    uint8_t st = sx_get_status();
    if (sx_cmd_status(st) == 0x5 || ((st >> 4) & 0x07) != 5) {
        ESP_LOGW(TAG, "ll_apply SetRx not engaged (mode %s, cmdStatus %u)",
                 sx_chip_mode_name(st), sx_cmd_status(st));
    }

    // One-shot mesh-mode TX self-test. Runs once per boot, on the first
    // ll_apply that programs real (non-default) mesh parameters, while the
    // radio is still exclusively claimed and before the mesh stack sends
    // its first packet. Logs enough chip state to discriminate between
    // state loss (packet type readback), power-related rejection (22 vs
    // 14 dBm) and length/airtime issues (16 B vs 109 B).
    if (!s_ll_diag_done && p->sf != 0) {
        s_ll_diag_done = true;
        ll_radio_diag(power);
    }
    return ESP_OK;
}

// Transmit one throwaway test frame and dump fresh chip state ~10 ms after
// SetTx: chip mode "TX" = transmission in progress, "STBY_RC" = SetTx was
// rejected. Test frames are CRC-valid but protocol-invalid; MeshCore peers
// drop them.
static uint16_t ll_tx_test(const uint8_t *data, size_t len, uint32_t poll_ms)
{
    set_standby();
    clear_irq();

    uint8_t bb[2] = { 0x00, 0x00 };
    sx_write_cmd(SX_CMD_SET_BUFFER_BASE, bb, 2);
    uint8_t wb[1 + LORA_MAX_PAYLOAD];
    wb[0] = SX_CMD_WRITE_BUFFER;
    wb[1] = 0x00;
    memcpy(wb + 2, data, len);
    sx_write(wb, len + 2);

    uint8_t pp[6] = { 0x00, s_preamble, 0x00, (uint8_t)len, 0x01, 0x00 };
    sx_write_cmd(SX_CMD_SET_PKT_PARAMS, pp, 6);
    set_frequency(s_freq_hz);

    uint32_t tt = 192000;   // 3 s radio-side timeout, in 15.625 us units
    uint8_t tb[3] = { (uint8_t)(tt >> 16), (uint8_t)(tt >> 8), (uint8_t)tt };
    sx_write_cmd(SX_CMD_SET_TX, tb, 3);

    vTaskDelay(pdMS_TO_TICKS(10));
    uint8_t st_mid = 0;
    sx_cmd_read(SX_CMD_GET_STATUS, NULL, 0, &st_mid, 1);

    uint16_t irq = 0;
    int polls = (int)(poll_ms / 10) + 1;
    for (int i = 0; i < polls; i++) {
        irq = get_irq();
        if (irq & (SX_IRQ_TX_DONE | SX_IRQ_TIMEOUT)) break;
        vTaskDelay(pdMS_TO_TICKS(10));
    }

    uint8_t st_end = 0;
    sx_cmd_read(SX_CMD_GET_STATUS, NULL, 0, &st_end, 1);
    ESP_LOGI(TAG, "MCDIAG tx len=%u: mid mode=%s cmd=%u | end mode=%s cmd=%u "
             "(raw mid 0x%02X end 0x%02X) irq 0x%04X",
             (unsigned)len,
             sx_chip_mode_name(st_mid), sx_cmd_status(st_mid),
             sx_chip_mode_name(st_end), sx_cmd_status(st_end),
             st_mid, st_end, irq);
    if (sx_cmd_status(st_end) == 0x5) {
        ESP_LOGE(TAG, "MCDIAG: SetTx REJECTED by chip (cmdStatus 5, mode %s). "
                 "RF engine not starting: TCXO/clock problem - see device "
                 "errors and TCXO log lines above.", sx_chip_mode_name(st_end));
        sx_log_device_errors("MCDIAG tx reject");
    }

    clear_irq();
    set_standby();
    enter_rx();
    return irq;
}

static void ll_radio_diag(int8_t power_dbm)
{
    static const uint8_t short_pkt[16] = { 0 };
    static uint8_t long_pkt[109] = { 0 };

    uint8_t pt = 0;
    sx_cmd_read(SX_CMD_GET_PKT_TYPE, NULL, 0, &pt, 1);
    ESP_LOGI(TAG, "MCDIAG: begin (freq %lu Hz, sf %u, bw %lu, pre %u, pwr %d dBm)",
             (unsigned long)s_freq_hz, s_ll_sf, (unsigned long)s_ll_bw,
             s_preamble, power_dbm);
    ESP_LOGI(TAG, "MCDIAG: packet type readback 0x%02X (expect 0x01 = LoRa)", pt);
    if (pt != SX_PKT_LORA) {
        ESP_LOGE(TAG, "MCDIAG: chip lost its packet type - state was reset");
    }
    sx_log_device_errors("MCDIAG begin");

    // 1: short frame at the configured (mesh) power.
    uint8_t tp[2] = { (uint8_t)power_dbm, 0x04 };
    sx_write_cmd(SX_CMD_SET_TX_PARAMS, tp, 2);
    uint16_t irq1 = ll_tx_test(short_pkt, sizeof(short_pkt), 2000);

    // 2: advert-sized frame at the configured power.
    uint16_t irq2 = ll_tx_test(long_pkt, sizeof(long_pkt), 3000);

    // 3: short frame at chat power - discriminates a power/brownout issue.
    uint8_t tp14[2] = { SX_CHAT_POWER_DBM, 0x04 };
    sx_write_cmd(SX_CMD_SET_TX_PARAMS, tp14, 2);
    uint16_t irq3 = ll_tx_test(short_pkt, sizeof(short_pkt), 2000);

    // Restore the configured power.
    sx_write_cmd(SX_CMD_SET_TX_PARAMS, tp, 2);

    ESP_LOGI(TAG, "MCDIAG: summary irq 16B@%ddBm=0x%04X 109B@%ddBm=0x%04X 16B@%ddBm=0x%04X",
             power_dbm, irq1, power_dbm, irq2, SX_CHAT_POWER_DBM, irq3);
}

int lora_ll_recv(uint8_t *buf, size_t sz)
{
    if (!s_claimed || buf == NULL || sz == 0) {
        return -1;
    }
    uint16_t irq = get_irq();
    if (!(irq & (SX_IRQ_RX_DONE | SX_IRQ_TIMEOUT))) {
        return 0;
    }
    int len = 0;
    if (irq & SX_IRQ_RX_DONE) {
        uint8_t bs[2];
        sx_cmd_read(SX_CMD_GET_RX_BUFFER_STATUS, NULL, 0, bs, 2);
        uint8_t plen = bs[0];
        uint8_t poff = bs[1];
        if (plen > 0 && !(irq & SX_IRQ_CRC_ERR)) {
            if (plen > sz) plen = (uint8_t)sz;
            wait_busy();
            uint8_t tx[3 + LORA_MAX_PAYLOAD] = { 0 };
            uint8_t rx[sizeof(tx)] = { 0 };
            tx[0] = SX_CMD_READ_BUFFER;
            tx[1] = poff;
            spi_transaction_t t = { 0 };
            t.length = (3 + plen) * 8;
            t.tx_buffer = tx;
            t.rxlength = t.length;
            t.rx_buffer = rx;
            spi_device_polling_transmit(s_spi, &t);
            memcpy(buf, rx + 3, plen);
            len = plen;

            uint8_t ps[3];
            sx_cmd_read(SX_CMD_GET_PKT_STATUS, NULL, 0, ps, 3);
            s_inst_rssi = -(int)ps[0] / 2;
            s_ll_rssi = -(int8_t)ps[0] / 2;
            s_ll_snr = (int8_t)ps[1] / 4.0f;
        }
    }
    clear_irq();
    enter_rx();   // re-arm continuous RX
    return len;
}

esp_err_t lora_ll_send(const uint8_t *data, size_t len, uint32_t timeout_ms)
{
    if (!s_claimed || data == NULL || len == 0) {
        return ESP_ERR_INVALID_STATE;
    }
    if (len > LORA_MAX_PAYLOAD - 1) {
        len = LORA_MAX_PAYLOAD - 1;
    }

    set_standby();
    clear_irq();

    uint8_t bb[2] = { 0x00, 0x00 };
    sx_write_cmd(SX_CMD_SET_BUFFER_BASE, bb, 2);
    uint8_t wb[1 + LORA_MAX_PAYLOAD];
    wb[0] = SX_CMD_WRITE_BUFFER;
    wb[1] = 0x00;
    memcpy(wb + 2, data, len);
    sx_write(wb, len + 2);

    uint8_t pp[6] = {
        0x00, s_preamble, 0x00, (uint8_t)len, 0x01, 0x00,
    };
    sx_write_cmd(SX_CMD_SET_PKT_PARAMS, pp, 6);
    set_frequency(s_freq_hz);

    // Radio-side TX timeout: must exceed this packet's time-on-air or the
    // SX1262 aborts the transmission part-way and raises IRQ_TIMEOUT instead
    // of TX_DONE. Compute it from the active modem params (see lora_ll_apply);
    // cap at 4.0 s (the mesh caller polls for 5 s). 15.625 us per unit.
    uint64_t sym_us = (1ULL << s_ll_sf) * 1000000ULL / s_ll_bw;
    uint8_t de = (sym_us > 16000) ? 1 : 0;
    int64_t numer = 8LL * len - 4LL * s_ll_sf + 28 + 16 - 20LL * 0;
    int64_t denom = 4LL * (s_ll_sf - 2LL * de);
    int payload_syms = 8;
    if (numer > 0 && denom > 0) {
        payload_syms += (int)((numer + denom - 1) / denom) * s_ll_cr_denom;
    }
    uint64_t air_us = ((uint64_t)s_preamble * 4 + 17) * sym_us / 4
                    + (uint64_t)payload_syms * sym_us;
    uint64_t tt64 = air_us * 5 / 4 / 15;   // 1.25x margin, in 15.625 us units
    if (tt64 < 64000) tt64 = 64000;        // at least the old 1 s
    if (tt64 > 256000) tt64 = 256000;      // cap at 4.0 s
    uint32_t tt = (uint32_t)tt64;
    uint8_t tb[3] = { (uint8_t)(tt >> 16), (uint8_t)(tt >> 8), (uint8_t)tt };
    sx_write_cmd(SX_CMD_SET_TX, tb, 3);

    uint16_t irq = 0;
    int polls = (int)(timeout_ms / 10) + 1;
    for (int i = 0; i < polls; i++) {
        irq = get_irq();
        if (irq & (SX_IRQ_TX_DONE | SX_IRQ_TIMEOUT)) {
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }

    if (!(irq & SX_IRQ_TX_DONE)) {
        // Dump chip state BEFORE clearing the flags: mode TX + cmd 6 =
        // transmitted, mode STBY + cmd 5 = SetTx rejected by the chip.
        uint8_t st = 0;
        sx_cmd_read(SX_CMD_GET_STATUS, NULL, 0, &st, 1);
        ESP_LOGW(TAG, "ll TX failed (irq 0x%04X, mode %s, cmd %u, len %u, "
                 "sf %u bw %lu pre %u)",
                 irq, sx_chip_mode_name(st), sx_cmd_status(st),
                 (unsigned)len, s_ll_sf,
                 (unsigned long)s_ll_bw, s_preamble);
    }
    clear_irq();
    set_standby();
    enter_rx();

    return (irq & SX_IRQ_TX_DONE) ? ESP_OK : ESP_ERR_TIMEOUT;
}

int8_t lora_ll_last_rssi(void)
{
    return s_ll_rssi;
}

float lora_ll_last_snr(void)
{
    return s_ll_snr;
}

int lora_ll_current_rssi(void)
{
    // Instantaneous RSSI from GetPacketStatus while in RX.
    uint8_t ps[3];
    sx_cmd_read(SX_CMD_GET_PKT_STATUS, NULL, 0, ps, 3);
    s_inst_rssi = -(int)ps[0] / 2;
    return s_inst_rssi;
}
