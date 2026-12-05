#include "board_init.h"
#include "board_config.h"

#include "driver/i2c_master.h"
#include "driver/gpio.h"
#include "esp_lcd_co5300.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_touch_cst9217.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <string.h>
#include <time.h>

static const char *TAG = "BOARD";

static i2c_master_bus_handle_t s_i2c_bus = NULL;
static i2c_master_dev_handle_t s_axp_dev = NULL;
static i2c_master_dev_handle_t s_xl9555_dev = NULL;
static i2c_master_dev_handle_t s_rtc_dev = NULL;

// ------------------------------------------------------------
// I2C helpers
// ------------------------------------------------------------
static esp_err_t i2c_write_reg(i2c_master_dev_handle_t dev, uint8_t reg, uint8_t val)
{
    uint8_t buf[2] = { reg, val };
    return i2c_master_transmit(dev, buf, sizeof(buf), 1000);
}

static esp_err_t i2c_read_reg(i2c_master_dev_handle_t dev, uint8_t reg, uint8_t *val)
{
    return i2c_master_transmit_receive(dev, &reg, 1, val, 1, 1000);
}

// ------------------------------------------------------------
// I2C bus scan (diagnostic)
// ------------------------------------------------------------
static void i2c_scan_bus(const char *label)
{
    ESP_LOGI(TAG, "I2C scan (%s):", label);
    int found = 0;
    for (uint8_t addr = 0x03; addr < 0x78; addr++) {
        if (i2c_master_probe(s_i2c_bus, addr, 50) == ESP_OK) {
            ESP_LOGI(TAG, "  found device at 0x%02X", addr);
            found++;
        }
    }
    if (found == 0) {
        ESP_LOGW(TAG, "  no devices found!");
    }
}

// ------------------------------------------------------------
// Power Management
// ------------------------------------------------------------
static void xl9555_enable_display_power(void)
{
    uint8_t cfg = 0, out = 0;
    i2c_read_reg(s_xl9555_dev, XL9555_CONFIG_PORT0, &cfg);
    i2c_read_reg(s_xl9555_dev, XL9555_OUTPUT_PORT0, &out);

    cfg &= ~(1 << 7); // P07 = output
    i2c_write_reg(s_xl9555_dev, XL9555_CONFIG_PORT0, cfg);

    out |= (1 << 7);  // P07 HIGH -> display rail on
    i2c_write_reg(s_xl9555_dev, XL9555_OUTPUT_PORT0, out);
    ESP_LOGI(TAG, "XL9555 P07 (display enable) set HIGH");
}

static void axp2101_enable_aldo2(void)
{
    // ALDO2 voltage = (3300 mV - 500) / 100 = 28 = 0x1C
    i2c_write_reg(s_axp_dev, AXP2101_ALDO2_VOLTAGE, 0x1C);
    uint8_t reg = 0;
    i2c_read_reg(s_axp_dev, AXP2101_LDO_ONOFF_CTRL0, &reg);
    reg |= (1 << 1); // enable ALDO2
    i2c_write_reg(s_axp_dev, AXP2101_LDO_ONOFF_CTRL0, reg);
    ESP_LOGI(TAG, "AXP2101 ALDO2 enabled (3.3 V)");
}

static void axp2101_enable_aldo3(void)
{
    // Per LilyGo's T-Watch-Ultra power table, ALDO3 is the SX1262 radio
    // rail. Most units power it up enabled by PMU default, but do not rely
    // on that: enable it explicitly at 3.3 V.
    i2c_write_reg(s_axp_dev, AXP2101_ALDO3_VOLTAGE, 0x1C);
    uint8_t reg = 0;
    i2c_read_reg(s_axp_dev, AXP2101_LDO_ONOFF_CTRL0, &reg);
    reg |= (1 << 2); // enable ALDO3
    i2c_write_reg(s_axp_dev, AXP2101_LDO_ONOFF_CTRL0, reg);
    ESP_LOGI(TAG, "AXP2101 ALDO3 enabled (3.3 V, SX1262 radio)");
}

// XL9555 P11 (Port 1, bit 3) selects the LoRa RF path, matching LilyGoLib's
// setRFSwitch(to_usb): HIGH = USB-C external antenna, LOW = built-in.
// The stock firmware never drove this pin, so the radio could transmit into
// a disconnected path. Flip LORA_RF_SW_USB_LEVEL if reception is dead with
// the external antenna plugged in.
#define LORA_RF_SW_XL9555_BIT   3   // P11
#define LORA_RF_SW_USB_LEVEL    1

static void xl9555_select_lora_antenna(bool to_usb)
{
    uint8_t cfg = 0, out = 0;
    i2c_read_reg(s_xl9555_dev, XL9555_CONFIG_PORT1, &cfg);
    i2c_read_reg(s_xl9555_dev, XL9555_OUTPUT_PORT1, &out);

    cfg &= ~(1 << LORA_RF_SW_XL9555_BIT);   // P11 = output
    i2c_write_reg(s_xl9555_dev, XL9555_CONFIG_PORT1, cfg);

    if (to_usb) {
        out |= (1 << LORA_RF_SW_XL9555_BIT);
    } else {
        out &= ~(1 << LORA_RF_SW_XL9555_BIT);
    }
    i2c_write_reg(s_xl9555_dev, XL9555_OUTPUT_PORT1, out);
    ESP_LOGI(TAG, "XL9555 P11 (LoRa RF switch) -> %s antenna",
             to_usb ? "USB-C external" : "built-in");
}

// BHI260AP smart-sensor rail (ALDO4, 1.8 V). Off at boot: the sensor draws
// nothing while the rail is off. step_ctl turns it on when the step counter
// starts.
void board_sensor_rail(bool on)
{
    uint8_t reg = 0;
    if (on) {
        i2c_write_reg(s_axp_dev, AXP2101_ALDO4_VOLTAGE, 0x0D);  // (1800-500)/100
        i2c_read_reg(s_axp_dev, AXP2101_LDO_ONOFF_CTRL0, &reg);
        reg |= (1 << AXP2101_LDO4_BIT); // enable ALDO4
        i2c_write_reg(s_axp_dev, AXP2101_LDO_ONOFF_CTRL0, reg);
    } else {
        i2c_read_reg(s_axp_dev, AXP2101_LDO_ONOFF_CTRL0, &reg);
        reg &= ~(1 << AXP2101_LDO4_BIT);
        i2c_write_reg(s_axp_dev, AXP2101_LDO_ONOFF_CTRL0, reg);
    }
}

// GNSS rail (BLDO1, 3.3 V). The MIA-M10Q is dark until this is on - the
// firmware never enabled it, which is why the GPS page showed only "--".
void board_gnss_rail(bool on)
{
    uint8_t reg = 0;
    if (on) {
        i2c_write_reg(s_axp_dev, AXP2101_BLDO1_VOLTAGE, 0x1C);  // 3.3 V
        i2c_read_reg(s_axp_dev, AXP2101_LDO_ONOFF_CTRL0, &reg);
        reg |= (1 << AXP2101_BLDO1_BIT);
        i2c_write_reg(s_axp_dev, AXP2101_LDO_ONOFF_CTRL0, reg);
        ESP_LOGI(TAG, "AXP2101 BLDO1 enabled (3.3 V, GNSS)");
    } else {
        i2c_read_reg(s_axp_dev, AXP2101_LDO_ONOFF_CTRL0, &reg);
        reg &= ~(1 << AXP2101_BLDO1_BIT);
        i2c_write_reg(s_axp_dev, AXP2101_LDO_ONOFF_CTRL0, reg);
    }
}

// NFC rail (DLDO1, 3.3 V). Per armSeb's power notes the rail is "off until
// used"; most units boot with it on by PMU default, but never rely on that.
// IMPORTANT: keep it on whenever the shared SPI bus is active - an
// unpowered NFC chip pulls the bus down and the SX1262 stops answering.
void board_nfc_rail(bool on)
{
    uint8_t reg = 0;
    if (on) {
        i2c_write_reg(s_axp_dev, AXP2101_DLDO1_VOLTAGE, 0x1C);  // 3.3 V
        i2c_read_reg(s_axp_dev, AXP2101_LDO_ONOFF_CTRL0, &reg);
        reg |= (1 << AXP2101_DLDO1_BIT);
        i2c_write_reg(s_axp_dev, AXP2101_LDO_ONOFF_CTRL0, reg);
        ESP_LOGI(TAG, "AXP2101 DLDO1 enabled (3.3 V, NFC)");
    } else {
        i2c_read_reg(s_axp_dev, AXP2101_LDO_ONOFF_CTRL0, &reg);
        reg &= ~(1 << AXP2101_DLDO1_BIT);
        i2c_write_reg(s_axp_dev, AXP2101_LDO_ONOFF_CTRL0, reg);
    }
}

// SD card rail (ALDO1, 3.3 V). Only power a card that is actually inserted:
// an unpowered inserted card pulls the shared SPI bus down (see NFC rail
// note). An empty socket is harmless, so the rail goes off when no card is
// detected.
void board_sd_rail(bool on)
{
    uint8_t reg = 0;
    if (on) {
        i2c_write_reg(s_axp_dev, AXP2101_ALDO1_VOLTAGE, 0x1C);  // 3.3 V
        i2c_read_reg(s_axp_dev, AXP2101_LDO_ONOFF_CTRL0, &reg);
        reg |= (1 << 0); // ALDO1 enable bit
        i2c_write_reg(s_axp_dev, AXP2101_LDO_ONOFF_CTRL0, reg);
        ESP_LOGI(TAG, "AXP2101 ALDO1 enabled (3.3 V, SD card)");
    } else {
        i2c_read_reg(s_axp_dev, AXP2101_LDO_ONOFF_CTRL0, &reg);
        reg &= ~(1 << 0);
        i2c_write_reg(s_axp_dev, AXP2101_LDO_ONOFF_CTRL0, reg);
    }
}

// SD card insert detect: XL9555 input port `port` (0 or 1), active low.
esp_err_t board_xl9555_read_input(int port, uint8_t *val)
{
    if (s_xl9555_dev == NULL || val == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    uint8_t reg = port == 0 ? 0x00 : 0x01; // INPUT_PORT0/1
    return i2c_read_reg(s_xl9555_dev, reg, val);
}

// Add a device on the shared system I2C bus (used by step_ctl for the
// BHI260AP; 400 kHz like every other device on this bus).
esp_err_t board_i2c_add_device(uint8_t addr, i2c_master_dev_handle_t *out)
{
    if (s_i2c_bus == NULL || out == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    i2c_device_config_t dev_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = addr,
        .scl_speed_hz = 400000,
    };
    return i2c_master_bus_add_device(s_i2c_bus, &dev_cfg, out);
}

// ------------------------------------------------------------
// I2C bus recovery.
//
// If a previous boot was interrupted mid-transaction (watchdog abort,
// panic reboot), a slave can still be stuck holding SDA low, waiting
// for the missing clock edges. The wedged slave survives soft resets -
// the PMU rails stay up - so every subsequent I2C transaction fails
// until the sensor is power-cycled or a full power cycle drops the
// rails. Standard I2C bus-clear: up to 9 SCL pulses until SDA is
// released, then a STOP condition.
// ------------------------------------------------------------
static void i2c_bus_recover(void)
{
    gpio_config_t io = {
        .pin_bit_mask = (1ULL << BOARD_I2C_SDA) | (1ULL << BOARD_I2C_SCL),
        .mode = GPIO_MODE_OUTPUT_OD,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&io);
    gpio_set_level(BOARD_I2C_SCL, 1);
    gpio_set_level(BOARD_I2C_SDA, 1);
    // Let the (weak internal) pull-ups charge the bus capacitance before
    // sampling - a single early read reads low on a healthy bus and would
    // trigger a pointless recovery sequence on every boot.
    bool sda_low = true;
    for (int i = 0; i < 10; i++) {
        esp_rom_delay_us(100);
        if (gpio_get_level(BOARD_I2C_SDA) != 0) {
            sda_low = false;
            break;
        }
    }

    if (sda_low) {
        ESP_LOGW(TAG, "I2C SDA held low - running bus recovery");
        for (int i = 0; i < 9; i++) {
            gpio_set_level(BOARD_I2C_SCL, 0);
            esp_rom_delay_us(10);
            gpio_set_level(BOARD_I2C_SCL, 1);
            esp_rom_delay_us(10);
            if (gpio_get_level(BOARD_I2C_SDA) != 0) {
                break;
            }
        }
        // STOP: SDA low -> high while SCL is high.
        gpio_set_level(BOARD_I2C_SDA, 0);
        esp_rom_delay_us(10);
        gpio_set_level(BOARD_I2C_SCL, 1);
        esp_rom_delay_us(10);
        gpio_set_level(BOARD_I2C_SDA, 1);
        esp_rom_delay_us(20);
        ESP_LOGI(TAG, "I2C bus recovery done (SDA %s)",
                 gpio_get_level(BOARD_I2C_SDA) != 0 ? "released" : "STILL LOW");
    }
    // i2c_new_master_bus() reconfigures both pads for the peripheral.
}

esp_err_t board_power_init(void)
{
    i2c_bus_recover();

    i2c_master_bus_config_t bus_cfg = {
        .i2c_port = I2C_NUM_0,
        .sda_io_num = BOARD_I2C_SDA,
        .scl_io_num = BOARD_I2C_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    ESP_ERROR_CHECK(i2c_new_master_bus(&bus_cfg, &s_i2c_bus));

    i2c_scan_bus("before touch reset");

    i2c_device_config_t dev_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = AXP2101_ADDR,
        .scl_speed_hz = 400000,
    };
    ESP_ERROR_CHECK(i2c_master_bus_add_device(s_i2c_bus, &dev_cfg, &s_axp_dev));

    dev_cfg.device_address = XL9555_ADDR;
    ESP_ERROR_CHECK(i2c_master_bus_add_device(s_i2c_bus, &dev_cfg, &s_xl9555_dev));

    dev_cfg.device_address = PCF85063A_ADDR;
    ESP_ERROR_CHECK(i2c_master_bus_add_device(s_i2c_bus, &dev_cfg, &s_rtc_dev));

    axp2101_enable_aldo2();
    axp2101_enable_aldo3();
    xl9555_enable_display_power();
    xl9555_select_lora_antenna(true);   // external antenna on the USB-C port

    vTaskDelay(pdMS_TO_TICKS(50));
    return ESP_OK;
}

// ------------------------------------------------------------
// Display Initialization (CO5300 QSPI)
// ------------------------------------------------------------
// The component's default init sequence targets a 466x466 panel
// (0x2A: 0x0006-0x01DD, 0x2B: 0x0000-0x01D1). The T-Watch Ultra's
// 2.06" CO5300 AMOLED is 410x502 with its visible window at column
// 22, row 0. Use the vendor sequence from LilyGo's LilyGoLib
// (LilyGoWatchUltra.cpp, co5300_206_cmd) which matches this panel,
// otherwise the image is sheared/mangled.
static const co5300_lcd_init_cmd_t co5300_ultra_init_cmds[] = {
//  {cmd, { data }, data_size, delay_ms}
    {0xFE, (uint8_t []){0x00}, 1, 0},    // Normal command mode
    {0xC4, (uint8_t []){0x80}, 1, 0},
    {0x3A, (uint8_t []){0x55}, 1, 0},    // COLMOD: 16 bpp RGB565
    {0x35, (uint8_t []){0x00}, 0, 10},   // TE on
    {0x53, (uint8_t []){0x20}, 1, 10},   // Write display brightness control
    {0x63, (uint8_t []){0xFF}, 1, 10},
    {0x2A, (uint8_t []){0x00, 0x16, 0x01, 0xAF}, 4, 0}, // Column: 22..431 (410 px)
    {0x2B, (uint8_t []){0x00, 0x00, 0x01, 0xF5}, 4, 0}, // Row: 0..501 (502 px)
    {0x11, (uint8_t []){0x00}, 0, 120},  // Sleep out
    {0x29, (uint8_t []){0x00}, 0, 120},  // Display on
    {0x51, (uint8_t []){0x00}, 1, 0},    // Brightness 0 (set later)
};

esp_err_t board_display_init(esp_lcd_panel_handle_t *panel_handle, esp_lcd_panel_io_handle_t *io_handle)
{
    ESP_LOGI(TAG, "Initialise QSPI bus for display");

    // max_transfer_sz sets the flush chunk size: esp_lcd splits bigger
    // flushes into chunks of exactly this size, and (because the LVGL draw
    // buffers live in PSRAM, see below) bounces EVERY chunk through a
    // transient internal DMA buffer that is allocated and freed per chunk.
    // When internal RAM is fragmented (Wi-Fi init/stop cycles + MeshCore),
    // that allocation is the one that fails ("Failed to allocate priv TX
    // buffer"), the flush errors, esp_lvgl_port never signals flush-ready
    // (it only does so from the trans-done callback) and LVGL spins
    // forever in wait_for_flushing - frozen watch, task_wdt spam.
    // 4 -> 2 rows: with Wi-Fi up, the internal DMA pool got tight enough
    // that even a 3.3 KB bounce allocation failed once ("Failed to
    // allocate priv TX buffer" -> LVGL spun forever in wait_for_flushing,
    // frozen watch). 2 rows halves the contiguous DMA request to 1.6 KB,
    // which survives a far worse heap. Cost vs 4-row chunks: ~250
    // transactions per full-screen flush instead of ~125 - a few extra ms
    // at 80 MHz, invisible in practice.
    const spi_bus_config_t buscfg = CO5300_PANEL_BUS_QSPI_CONFIG(
        LCD_QSPI_PCLK, LCD_QSPI_D0, LCD_QSPI_D1, LCD_QSPI_D2, LCD_QSPI_D3,
        LCD_H_RES * 2 * sizeof(uint16_t)
    );
    ESP_ERROR_CHECK(spi_bus_initialize(LCD_HOST, &buscfg, SPI_DMA_CH_AUTO));

    esp_lcd_panel_io_spi_config_t io_config =
        CO5300_PANEL_IO_QSPI_CONFIG(LCD_QSPI_CS, NULL, NULL);
    // Drive the panel at 80 MHz like LilyGo's own driver (the component
    // macro defaults to 40 MHz, which halves the achievable frame rate).
    io_config.pclk_hz = 80 * 1000 * 1000;
    // LVGL draw buffers live in PSRAM, and esp_lcd must bounce every chunk
    // through an internal DMA buffer before sending (GDMA cannot read
    // PSRAM fast enough to sustain the 80 MHz QSPI clock: enabling
    // flags.psram_dma_direct instead causes continuous "DMA TX underflow").
    // The internal bounce buffer lives as long as its transaction is
    // queued, so keep only ONE transaction in flight (1 x chunk) -
    // anything more multiplies peak internal-RAM use and breaks under
    // Wi-Fi/BLE pressure.
    io_config.trans_queue_depth = 1;
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)LCD_HOST, &io_config, io_handle));

    co5300_vendor_config_t vendor_config = {
        .init_cmds = co5300_ultra_init_cmds,
        .init_cmds_size = sizeof(co5300_ultra_init_cmds) / sizeof(co5300_ultra_init_cmds[0]),
        .flags.use_qspi_interface = 1,
    };
    const esp_lcd_panel_dev_config_t panel_config = {
        .reset_gpio_num = LCD_RST,
        .rgb_ele_order  = LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = 16,
        .vendor_config  = &vendor_config,
    };
    ESP_ERROR_CHECK(esp_lcd_new_panel_co5300(*io_handle, &panel_config, panel_handle));

    ESP_ERROR_CHECK(esp_lcd_panel_reset(*panel_handle));
    ESP_ERROR_CHECK(esp_lcd_panel_init(*panel_handle));
    ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(*panel_handle, true));

    // Offset every draw into the panel's visible 410x502 window.
    // Without this, draws start at column 0 while the visible area
    // starts at column 22 -> shifted image with a sheared/garbage stripe.
    ESP_ERROR_CHECK(esp_lcd_panel_set_gap(*panel_handle, LCD_X_GAP, LCD_Y_GAP));

    // Set brightness through the panel API. It uses the QSPI opcode-packing
    // (0x02 << 24 | 0x51 << 8) required by this panel IO. A raw
    // esp_lcd_panel_io_tx_param(io, 0x51, ...) does NOT pack the opcode and
    // the panel ignores it - with LilyGo's init sequence (which ends with
    // 0x51 = 0x00) the screen then stays completely dark.
    ESP_ERROR_CHECK(esp_lcd_panel_co5300_set_brightness(*panel_handle, 50));

    ESP_LOGI(TAG, "CO5300 panel ready (%dx%d)", LCD_H_RES, LCD_V_RES);
    return ESP_OK;
}

// ------------------------------------------------------------
// Shared SPI bus (SPI3): SD card, SX1262 LoRa, ST25R3916 NFC all hang
// off MOSI 34 / MISO 33 / SCK 35 with their own chip selects. The LCD
// has its own QSPI bus (SPI2). Idempotent: first caller initialises,
// later callers add devices to the same handle.
// ------------------------------------------------------------
static bool s_spi_inited_flag;

esp_err_t board_spi_bus_init(void)
{
    static bool s_spi_inited;
    if (s_spi_inited) {
        return ESP_OK;
    }
    const spi_bus_config_t cfg = {
        .mosi_io_num = BOARD_SPI_MOSI,
        .miso_io_num = BOARD_SPI_MISO,
        .sclk_io_num = BOARD_SPI_SCK,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
    };
    esp_err_t err = spi_bus_initialize(BOARD_SPI_HOST, &cfg, SPI_DMA_CH_AUTO);
    if (err == ESP_OK || err == ESP_ERR_INVALID_STATE) {
        s_spi_inited = true;
        s_spi_inited_flag = true;
        return ESP_OK;
    }
    return err;
}

// Add a device to the shared bus (mode + clock per caller).
esp_err_t board_spi_add_device(uint8_t cs_gpio, uint8_t mode, int clock_hz,
                               spi_device_handle_t *handle)
{
    esp_err_t err = board_spi_bus_init();
    if (err != ESP_OK) {
        return err;
    }
    const spi_device_interface_config_t dev = {
        .clock_speed_hz = clock_hz,
        .mode = mode,
        .spics_io_num = cs_gpio,
        .queue_size = 2,
    };
    return spi_bus_add_device(BOARD_SPI_HOST, &dev, handle);
}

// ------------------------------------------------------------
// Touch Initialization (CST9217 I2C)
// ------------------------------------------------------------
static esp_lcd_touch_handle_t s_touch = NULL; // set by board_touch_init()

// Hardware reset via XL9555 P08 (Port 1, bit 0). CST9217 reset is ACTIVE
// LOW: hold LOW ~20 ms, then release HIGH. (Matches LilyGoLib
// LilyGoUltra::initTouch().)
static void touch_hw_reset(void)
{
    uint8_t cfg = 0, out = 0;
    i2c_read_reg(s_xl9555_dev, XL9555_CONFIG_PORT1, &cfg);
    i2c_read_reg(s_xl9555_dev, XL9555_OUTPUT_PORT1, &out);

    cfg &= ~(1 << TOUCH_RST_XL9555_BIT); // Set as output
    i2c_write_reg(s_xl9555_dev, XL9555_CONFIG_PORT1, cfg);

    // Assert reset LOW
    out &= ~(1 << TOUCH_RST_XL9555_BIT);
    i2c_write_reg(s_xl9555_dev, XL9555_OUTPUT_PORT1, out);
    vTaskDelay(pdMS_TO_TICKS(20));

    // Release reset HIGH (chip starts running)
    out |= (1 << TOUCH_RST_XL9555_BIT);
    i2c_write_reg(s_xl9555_dev, XL9555_OUTPUT_PORT1, out);
    vTaskDelay(pdMS_TO_TICKS(100));
}

esp_err_t board_touch_init(esp_lcd_touch_handle_t *touch_handle)
{
    ESP_LOGI(TAG, "Initialise CST9217 touch");

    // 1. Hardware reset via the IO expander.
    touch_hw_reset();

    i2c_scan_bus("after touch reset");

    // 2. Create I2C IO handle for touch.
    //    Must use the driver's own macro: 8-bit register address with the
    //    control phase disabled. The previous config (lcd_cmd_bits = 16
    //    with control phase enabled) produced malformed I2C transactions
    //    that the CST9217 never answered.
    esp_lcd_panel_io_handle_t touch_io_handle = NULL;
    esp_lcd_panel_io_i2c_config_t touch_io_config = ESP_LCD_TOUCH_IO_I2C_CST9217_CONFIG();
    touch_io_config.dev_addr = TOUCH_I2C_ADDR; // T-Watch Ultra: 0x1A (default 0x5A)
    touch_io_config.scl_speed_hz = 400000;
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_i2c(s_i2c_bus, &touch_io_config, &touch_io_handle));

    // 3. Initialize CST9217 driver with INTERRUPT-DRIVEN mode
    const esp_lcd_touch_config_t touch_cfg = {
        .x_max = LCD_H_RES,
        .y_max = LCD_V_RES,
        .rst_gpio_num = -1,          // Controlled via XL9555, not direct GPIO
        .int_gpio_num = TOUCH_INT_GPIO, // Enable interrupt on GPIO 12
        .levels = {
            .reset = 0,
            .interrupt = 0,
        },
        .flags = {
            .swap_xy = 0,
            .mirror_x = 0,
            .mirror_y = 0,
        },
    };
    ESP_ERROR_CHECK(esp_lcd_touch_new_i2c_cst9217(touch_io_handle, &touch_cfg, touch_handle));
    s_touch = *touch_handle;

    // 4. Sanity-check that the chip actually responds before trusting it to LVGL.
    //    NOTE: the driver returns ESP_ERR_INVALID_RESPONSE when the read
    //    succeeds but the ACK byte (0xAB) is not set yet - that is normal
    //    right after boot when no finger is on the panel, so treat it as
    //    success. Only real I2C-level failures disable touch.
    esp_err_t probe_err = esp_lcd_touch_read_data(*touch_handle);
    if (probe_err != ESP_OK && probe_err != ESP_ERR_INVALID_RESPONSE) {
        ESP_LOGE(TAG, "CST9217 not reachable over I2C (%s) - disabling touch",
                 esp_err_to_name(probe_err));
        return probe_err;
    }

    ESP_LOGI(TAG, "CST9217 touch ready (interrupt mode)");
    return ESP_OK;
}

// ------------------------------------------------------------
// Touch + display helpers for the power states (power_ctl.c)
// ------------------------------------------------------------
// The CST9217 INT line (GPIO12) idles HIGH and pulses LOW on touch. The
// driver clears it by reading the touch data over I2C. Before arming the
// INT as a light-sleep wake source it MUST be high: a latched-low INT
// either blocks touch-wake entirely ("does not wake on touch") or would
// wake the core immediately in a loop.
void board_touch_prepare_sleep(void)
{
    if (s_touch == NULL) {
        return;
    }
    // Reading the touch data deasserts the INT.
    esp_err_t err = esp_lcd_touch_read_data(s_touch);
    if (err != ESP_OK && err != ESP_ERR_INVALID_RESPONSE) {
        ESP_LOGW(TAG, "touch read before sleep: %s", esp_err_to_name(err));
    }
    if (gpio_get_level(TOUCH_INT_GPIO) == 0) {
        // Line stuck low (missed clear, touch during the shutdown of the
        // radio stacks...): hardware-reset the controller, which restores
        // the idle-high INT, then read once more to settle it.
        ESP_LOGW(TAG, "Touch INT stuck low - resetting CST9217");
        touch_hw_reset();
        esp_lcd_touch_read_data(s_touch);
    }
}

// Clear a touch INT latched while asleep (e.g. by the wake press itself)
// so the touch/LVGL state starts clean after wake.
void board_touch_clear_pending(void)
{
    if (s_touch != NULL) {
        esp_err_t err = esp_lcd_touch_read_data(s_touch);
        (void)err;
    }
}

// XL9555 P07 gates the display 3.3 V rail. OFF is used by soft shutdown
// to cut quiescent drain; board_power_init() turns it back on at boot.
void board_display_rail(bool on)
{
    uint8_t cfg = 0, out = 0;
    if (i2c_read_reg(s_xl9555_dev, XL9555_CONFIG_PORT0, &cfg) != ESP_OK ||
        i2c_read_reg(s_xl9555_dev, XL9555_OUTPUT_PORT0, &out) != ESP_OK) {
        ESP_LOGW(TAG, "display rail: XL9555 read failed");
        return;
    }
    cfg &= ~(1 << 7); // P07 = output
    i2c_write_reg(s_xl9555_dev, XL9555_CONFIG_PORT0, cfg);

    if (on) {
        out |= (1 << 7);
    } else {
        out &= ~(1 << 7);
    }
    i2c_write_reg(s_xl9555_dev, XL9555_OUTPUT_PORT0, out);
    ESP_LOGI(TAG, "XL9555 P07 (display enable) set %s", on ? "HIGH" : "LOW");
}

// ------------------------------------------------------------
// Battery / power state (AXP2101)
// ------------------------------------------------------------
// Register facts verified against the AXP2101 datasheet (V1.0/V1.4) and
// cross-checked with XPowersLib (LilyGo's PMU library) and Zephyr's
// charger_axp2101.c driver:
//   0xA4 BAT_PERCENT_DATA : 8-bit fuel-gauge percentage (read-only)
//   0x00 STATUS1          : bit3 = battery present, bit5 = VBUS good
//   0x01 STATUS2          : bits[2:0] charge phase:
//                           0 trickle, 1 pre-charge, 2 CC, 3 CV,
//                           4 charge done, 5 not charging
esp_err_t board_battery_get(board_battery_info_t *info)
{
    if (info == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(info, 0, sizeof(*info));

    uint8_t status1 = 0, status2 = 0, percent = 0;
    esp_err_t err = i2c_read_reg(s_axp_dev, AXP2101_STATUS1, &status1);
    if (err != ESP_OK) {
        return err;
    }
    err = i2c_read_reg(s_axp_dev, AXP2101_STATUS2, &status2);
    if (err != ESP_OK) {
        return err;
    }
    err = i2c_read_reg(s_axp_dev, AXP2101_BAT_PERCENT_DATA, &percent);
    if (err != ESP_OK) {
        return err;
    }

    info->valid = true;
    info->battery_present = (status1 & (1 << 3)) != 0;
    info->usb_connected = (status1 & (1 << 5)) != 0;

    uint8_t phase = status2 & 0x07;
    info->charge_done = (phase == 4);
    // Trickle (0) counts as charging only when USB power is present,
    // otherwise 0 is the idle/standby value.
    info->charging = (phase >= 1 && phase <= 3) || (phase == 0 && info->usb_connected);
    info->percent = percent > 100 ? 100 : percent;

    return ESP_OK;
}

// ------------------------------------------------------------
// Public AXP2101 raw access (power_ctl.c)
// ------------------------------------------------------------
esp_err_t board_axp_write_reg(uint8_t reg, uint8_t val)
{
    return i2c_write_reg(s_axp_dev, reg, val);
}

esp_err_t board_axp_read_reg(uint8_t reg, uint8_t *val)
{
    return i2c_read_reg(s_axp_dev, reg, val);
}

// ------------------------------------------------------------
// PCF85063A RTC (0x51). Registers 0x04..0x0A, BCD-coded.
// Seconds register bit7 is the oscillator-stop flag: it reads 1 after
// the RTC lost power; clear it on every write so it doesn't stick.
// ------------------------------------------------------------
static uint8_t bcd_to_bin(uint8_t b) { return (uint8_t)((b & 0x0F) + ((b >> 4) * 10)); }
static uint8_t bin_to_bcd(uint8_t v) { return (uint8_t)(((v / 10) << 4) | (v % 10)); }

esp_err_t board_rtc_get_time(struct tm *t)
{
    if (t == NULL || s_rtc_dev == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    uint8_t buf[7];
    uint8_t reg = PCF85063A_REG_SECONDS;
    esp_err_t err = i2c_master_transmit_receive(s_rtc_dev, &reg, 1, buf, sizeof(buf), 1000);
    if (err != ESP_OK) {
        return err;
    }

    memset(t, 0, sizeof(*t));
    t->tm_sec  = bcd_to_bin(buf[0] & 0x7F);
    t->tm_min  = bcd_to_bin(buf[1] & 0x7F);
    t->tm_hour = bcd_to_bin(buf[2] & 0x3F);
    t->tm_mday = bcd_to_bin(buf[3] & 0x3F);
    t->tm_wday = buf[4] & 0x07;
    t->tm_mon  = bcd_to_bin(buf[5] & 0x1F) - 1;   // 0-11
    t->tm_year = bcd_to_bin(buf[6]) + 100;        // 2000-based -> tm_year base 1900

    if (t->tm_mon < 0 || t->tm_mon > 11 || t->tm_mday == 0 || t->tm_mday > 31 ||
        t->tm_hour > 23 || t->tm_min > 59 || t->tm_sec > 59) {
        return ESP_ERR_INVALID_RESPONSE; // RTC never set or garbage
    }
    return ESP_OK;
}

esp_err_t board_rtc_set_time(const struct tm *t)
{
    if (t == NULL || s_rtc_dev == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    struct tm tm_local = *t;
    time_t epoch = mktime(&tm_local);   // normalise (fills wday/yday)
    if (epoch < 0) {
        return ESP_ERR_INVALID_ARG;
    }

    uint8_t buf[8];
    buf[0] = PCF85063A_REG_SECONDS;                       // auto-increment burst write
    buf[1] = bin_to_bcd(tm_local.tm_sec) & 0x7F;          // clears oscillator-stop flag
    buf[2] = bin_to_bcd(tm_local.tm_min);
    buf[3] = bin_to_bcd(tm_local.tm_hour);
    buf[4] = bin_to_bcd(tm_local.tm_mday);
    buf[5] = bin_to_bcd(tm_local.tm_wday);
    buf[6] = bin_to_bcd(tm_local.tm_mon + 1);
    buf[7] = bin_to_bcd((tm_local.tm_year + 1900) % 100);
    return i2c_master_transmit(s_rtc_dev, buf, sizeof(buf), 1000);
}