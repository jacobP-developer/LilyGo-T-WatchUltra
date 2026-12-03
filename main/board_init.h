#pragma once

#include "esp_err.h"
#include "esp_lcd_types.h"
#include "esp_lcd_touch.h"
#include <time.h>

#ifdef __cplusplus
extern "C" {
#endif

// Battery state read from the AXP2101 E-gauge.
typedef struct {
    bool valid;            // I2C reads succeeded
    bool battery_present;  // STATUS1 bit3
    bool usb_connected;    // STATUS1 bit5 (VBUS good)
    bool charging;         // charge phase = pre/CC/CV (or trickle with VBUS)
    bool charge_done;      // charge phase = done
    uint8_t percent;       // 0..100, fuel gauge
} board_battery_info_t;

esp_err_t board_power_init(void);
esp_err_t board_display_init(esp_lcd_panel_handle_t *panel_handle, esp_lcd_panel_io_handle_t *io_handle);
esp_err_t board_touch_init(esp_lcd_touch_handle_t *touch_handle);
esp_err_t board_battery_get(board_battery_info_t *info);

// Add a device on the shared system I2C bus (PMU / RTC / touch / sensor).
#include "driver/i2c_master.h"
esp_err_t board_i2c_add_device(uint8_t addr, i2c_master_dev_handle_t *out);

// BHI260AP smart-sensor power rail (AXP2101 ALDO4, 1.8 V). Off at boot.
void board_sensor_rail(bool on);

// GNSS power rail (AXP2101 BLDO1, 3.3 V). The MIA-M10Q needs this enabled
// before it will emit NMEA. Off at boot.
void board_gnss_rail(bool on);

// NFC power rail (AXP2101 DLDO1, 3.3 V). Keep on while the shared SPI bus
// is in use; an unpowered NFC chip pulls the bus down (LoRa stops answering).
void board_nfc_rail(bool on);

// SD card power rail (AXP2101 ALDO1, 3.3 V). Power only when a card is
// detected; unpowered inserted cards pull the shared SPI bus down.
void board_sd_rail(bool on);

// Read an XL9555 input port (0 or 1); used for the SD card insert detect.
esp_err_t board_xl9555_read_input(int port, uint8_t *val);

// AXP2101 register access (PWR-button IRQ latch etc.).
esp_err_t board_axp_read_reg(uint8_t reg, uint8_t *val);
esp_err_t board_axp_write_reg(uint8_t reg, uint8_t val);

// Display 3.3 V rail (XL9555 P07). board_power_init() turns it on; soft
// shutdown turns it off to cut quiescent drain.
void board_display_rail(bool on);

// Touch INT housekeeping for sleep:
// - prepare_sleep: clear a latched INT (and hardware-reset the CST9217 if
//   the line is stuck low) so touch-wake works after long sleeps.
// - clear_pending: clear the INT latched by the wake press itself.
void board_touch_prepare_sleep(void);
void board_touch_clear_pending(void);

// Shared SPI3 bus (SD card / SX1262 / ST25R3916).
#include "driver/spi_master.h"
esp_err_t board_spi_bus_init(void);
esp_err_t board_spi_add_device(uint8_t cs_gpio, uint8_t mode,
                               int clock_hz, spi_device_handle_t *out_dev);

// Raw AXP2101 register access (power_ctl.c uses this for shutdown/sleep).
esp_err_t board_axp_write_reg(uint8_t reg, uint8_t val);
esp_err_t board_axp_read_reg(uint8_t reg, uint8_t *val);

// PCF85063A RTC. BCD-coded registers at 0x04..0x0A.
esp_err_t board_rtc_set_time(const struct tm *t);
esp_err_t board_rtc_get_time(struct tm *t);

#ifdef __cplusplus
}
#endif