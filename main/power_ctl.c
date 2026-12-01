#include "power_ctl.h"
#include "board_config.h"
#include "board_init.h"
#include "network_ctl.h"
#include "ui_unlocked.h"

#include "driver/gpio.h"
#include "driver/rtc_io.h"
#include "esp_lcd_co5300.h"
#include "esp_log.h"
#include "esp_lvgl_port.h"
#include "esp_sleep.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <time.h>

static const char *TAG = "PWR";

#define BOARD_BRIGHTNESS 50

static esp_lcd_panel_handle_t s_panel;
static bool s_sleeping;
static uint8_t s_brightness_pct = BOARD_BRIGHTNESS;

esp_err_t power_ctl_init(esp_lcd_panel_handle_t panel)
{
    s_panel = panel;
    s_sleeping = false;
    s_brightness_pct = BOARD_BRIGHTNESS;
    return ESP_OK;
}

bool power_is_sleeping(void)
{
    return s_sleeping;
}

void power_set_brightness(uint8_t percent)
{
    if (percent > 100) {
        percent = 100;
    }
    s_brightness_pct = percent;
    // The CO5300 driver takes a percentage (0-100) and converts to its
    // hardware register itself. It used to be fed a pre-converted 0-255
    // value here, which the driver rejected for anything above ~39% on
    // the slider ("brightness percentage must be 0-100").
    if (s_panel != NULL && !s_sleeping) {
        esp_lcd_panel_co5300_set_brightness(s_panel, percent);
    }
}

uint8_t power_get_brightness(void)
{
    return s_brightness_pct;
}

// ------------------------------------------------------------
// Sleep (screen off + light sleep)
// ------------------------------------------------------------
esp_err_t power_screen_sleep(void)
{
    if (s_panel == NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    // Light sleep requires the RF stacks down.
    if (s_sleeping) {
        return ESP_OK;
    }
    network_wifi_stop();
    network_ble_stop();

    // Hold the LVGL port lock across the whole sleep/wake transition:
    // if the render task is mid-flush when the core sleeps, the QSPI
    // transaction never completes and the flush wait spins forever -
    // the "screen frozen after wake" symptom. The port lock is
    // recursive, so this is also safe from LVGL callbacks.
    lvgl_port_lock(0);

    esp_err_t err;

    // Backlight/current to 0: AMOLED goes fully dark.
    err = esp_lcd_panel_co5300_set_brightness(s_panel, 0);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "brightness 0 failed: %s", esp_err_to_name(err));
    }

    esp_sleep_wakeup_cause_t cause = ESP_SLEEP_WAKEUP_UNDEFINED;
    for (;;) {
        // The touch INT line must idle HIGH to be usable as a wake
        // source. A latched-low INT (touch during radio shutdown, missed
        // clear after long idle) is why the watch sometimes refuses to
        // wake on touch: clear it, and hardware-reset the CST9217 if it
        // still will not release the line.
        board_touch_prepare_sleep();

        // EXT1 wake sources: BOOT button (GPIO0, pressed = LOW). Add the
        // touch interrupt line (GPIO12, active LOW on touch) only if it
        // idles HIGH - a low INT would wake us instantly in a loop.
        uint64_t wake_mask = (1ULL << BOOT_BTN_GPIO);
        bool touch_wake = gpio_get_level(TOUCH_INT_GPIO) == 1;
        if (touch_wake) {
            wake_mask |= (1ULL << TOUCH_INT_GPIO);
        }
        err = esp_sleep_enable_ext1_wakeup(wake_mask, ESP_EXT1_WAKEUP_ANY_LOW);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "ext1 wakeup config failed: %s", esp_err_to_name(err));
            esp_lcd_panel_co5300_set_brightness(s_panel, BOARD_BRIGHTNESS);
            lvgl_port_unlock();
            return err;
        }

        ESP_LOGI(TAG, "Entering light sleep (wake: GPIO0%s)",
                 touch_wake ? " + touch" : "");
        ui_log_append("Power: sleeping");
        s_sleeping = true;

        err = esp_light_sleep_start();

        // --- Woken up (read cause/status BEFORE touching the config) ---
        s_sleeping = false;
        cause = esp_sleep_get_wakeup_cause();
        bool btn_wake = (cause == ESP_SLEEP_WAKEUP_EXT1) &&
                        (esp_sleep_get_ext1_wakeup_status() & (1ULL << BOOT_BTN_GPIO));

        esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_EXT1);
        esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_TIMER);

        // Button wake needs the ~1 s hold (same rule as shutdown): a
        // brief stray press in a pocket goes straight back to sleep.
        // Touch wake has no hold requirement.
        if (btn_wake) {
            int held_ms = 0;
            while (gpio_get_level(BOOT_BTN_GPIO) == 0 && held_ms < 1000) {
                vTaskDelay(pdMS_TO_TICKS(25));
                held_ms += 25;
            }
            if (held_ms < 1000) {
                ESP_LOGI(TAG, "Button tap (not held) - back to sleep");
                continue;
            }
        }
        break;
    }

    // Clear a touch INT latched by the wake press itself so the touch
    // and LVGL state start clean.
    board_touch_clear_pending();

    esp_lcd_panel_co5300_set_brightness(s_panel, s_brightness_pct);
    ESP_LOGI(TAG, "Woke from light sleep (cause %d)", (int)cause);
    ui_log_append("Power: awake");
    lvgl_port_unlock();
    return err;
}

// ------------------------------------------------------------
// Shutdown tiers (AXP2101)
// ------------------------------------------------------------
void power_shutdown(bool keep_battery)
{
    if (!keep_battery) {
        ESP_LOGW(TAG, "PMU cold shutdown (battery cut)");

        // Open the BATFET: battery physically disconnected from the PMU.
        // Only reconnecting power (USB) brings the PMU back.
        board_axp_write_reg(AXP2101_BATFET_CTRL, 0x00);
        // PWR_OFF: all power channels off, VRTC (always-on) domain remains.
        board_axp_write_reg(AXP2101_COMMON_CONFIG, 0x01);

        // Should never get here - power is cut within milliseconds.
        vTaskDelay(pdMS_TO_TICKS(1000));
        esp_deep_sleep_start();
    }

    // Soft shutdown: deep-sleep standby. The PMU stays up (RTC keeps
    // time, fuel gauge alive) but the ESP32 core powers down and the
    // display/touch rail goes off - the watch looks completely dead.
    // Holding the BOOT button wakes EXT1 and the firmware cold-boots
    // through the normal boot path. (This replaces the old PMU PWR_OFF,
    // which on this board never woke from the power button and needed
    // USB power to come back.)
    ESP_LOGW(TAG, "Soft shutdown (wake: hold BOOT button ~1 s)");

    network_wifi_stop();
    network_ble_stop();

    if (s_panel != NULL) {
        esp_lcd_panel_disp_on_off(s_panel, false);
        esp_lcd_panel_co5300_set_brightness(s_panel, 0);
    }
    // Cut the display/touch rail and ALDO2 to minimise drain; the boot
    // path (board_power_init) re-enables both.
    board_display_rail(false);
    uint8_t ldo = 0;
    if (board_axp_read_reg(AXP2101_LDO_ONOFF_CTRL0, &ldo) == ESP_OK) {
        ldo &= ~(1 << 1); // ALDO2 off
        board_axp_write_reg(AXP2101_LDO_ONOFF_CTRL0, ldo);
    }

    // Keep the BOOT button pull-up alive in deep sleep so the RTC pad
    // sees HIGH until the button is pressed (ANY_LOW wake).
    rtc_gpio_pullup_en(BOOT_BTN_GPIO);
    rtc_gpio_pulldown_dis(BOOT_BTN_GPIO);
    esp_sleep_pd_config(ESP_PD_DOMAIN_RTC_PERIPH, ESP_PD_OPTION_ON);
    esp_sleep_enable_ext1_wakeup(1ULL << BOOT_BTN_GPIO, ESP_EXT1_WAKEUP_ANY_LOW);

    // Never returns; wake reboots the chip through the normal boot path.
    esp_deep_sleep_start();
}
