#include "lock_ctl.h"

#include "board_config.h"
#include "board_init.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "power_ctl.h"

static const char *TAG = "LOCK";

// ------------------------------------------------------------------
// RTC lock state (survives esp_restart + deep sleep, lost on power-off)
// ------------------------------------------------------------------

// RTC NOINIT memory: retained across esp_restart and deep sleep, NOT
// re-initialized by the bootloader on soft resets (RTC_DATA_ATTR/.rtc.data
// is re-loaded from the flash image on every non-deep-sleep boot, and
// .rtc.bss is zeroed - neither can carry a flag across esp_restart).
// Garbage after power-off is handled by the magic check in main.c.
static RTC_NOINIT_ATTR lock_rtc_t s_rtc;

lock_rtc_t *lock_ctl_rtc(void)
{
    return &s_rtc;
}

// ------------------------------------------------------------------
// Button combo: UP UP DOWN DOWN UP, 500 ms between presses
// ------------------------------------------------------------------

#define BTN_UP   0
#define BTN_DOWN 1

#define COMBO_LEN 5
#define COMBO_WINDOW_US (500 * 1000)

static const uint8_t s_seq[COMBO_LEN] = {
    BTN_UP, BTN_UP, BTN_DOWN, BTN_DOWN, BTN_UP
};

static volatile bool s_locked_mode;
static int s_progress;
static int64_t s_last_us;
static void (*s_combo_cb)(void);

static bool combo_feed(int btn, int64_t now_us)
{
    // Expire a stale sequence.
    if (s_progress > 0 && now_us - s_last_us > COMBO_WINDOW_US) {
        s_progress = 0;
    }

    // DOWN presses are only consumed once "UP UP" has been seen — a plain
    // DOWN DOWN (double-press "return home") must still work normally.
    if (btn == BTN_DOWN && s_progress < 2) {
        return false;
    }

    if (btn != s_seq[s_progress]) {
        // Mismatch: restart the sequence if this press could begin one.
        ESP_LOGI(TAG, "combo step %d: wrong button, restart", s_progress);
        s_progress = (btn == s_seq[0]) ? 1 : 0;
        s_last_us = now_us;
        return true; // UP presses are always consumed by the detector
    }

    s_progress++;
    s_last_us = now_us;
    ESP_LOGI(TAG, "combo %d/%d", s_progress, COMBO_LEN);
    if (s_progress == COMBO_LEN) {
        s_progress = 0;
        ESP_LOGI(TAG, "unlock combo entered");
        if (s_combo_cb) {
            s_combo_cb();
        }
        return true;
    }
    return true;
}

bool lock_ctl_feed_down(int64_t now_us)
{
    if (!s_locked_mode) {
        return false;
    }
    return combo_feed(BTN_DOWN, now_us);
}

void lock_ctl_feed_up(void)
{
    if (!s_locked_mode) {
        return;
    }
    combo_feed(BTN_UP, esp_timer_get_time());
}

void lock_ctl_set_locked_mode(bool locked)
{
    s_locked_mode = locked;
    if (!locked) {
        s_progress = 0; // never carry a half-sequence across mode switches
    }
}

void lock_ctl_set_combo_cb(void (*cb)(void))
{
    s_combo_cb = cb;
}

// ------------------------------------------------------------------
// UP button: AXP2101 PWR key short-press polling
// ------------------------------------------------------------------

static void pwr_btn_task(void *arg)
{
    // Enable the PEK_SHORT IRQ (bit 11 -> INTEN2 bit3). Latched status is
    // polled here; nothing else in this firmware uses PMU IRQs.
    uint8_t en = 0;
    if (board_axp_read_reg(AXP2101_INTEN2, &en) == ESP_OK) {
        en |= AXP2101_IRQ_PEK_SHORT;
        board_axp_write_reg(AXP2101_INTEN2, en);
    } else {
        ESP_LOGE(TAG, "AXP2101 unreachable - UP button disabled");
    }

    for (;;) {
        uint8_t st = 0;
        if (board_axp_read_reg(AXP2101_INTSTS2, &st) == ESP_OK && st) {
            ESP_LOGI(TAG, "INTSTS2=0x%02x", st);
            if (st & AXP2101_IRQ_PEK_SHORT) {
                board_axp_write_reg(AXP2101_INTSTS2, AXP2101_IRQ_PEK_SHORT); // 1 = clear
                ESP_LOGI(TAG, "UP press (PWR short)");
                power_ctl_note_activity(); // UP button is not an LVGL indev
                lock_ctl_feed_up();
            }
            // Clear any other latched bits so they don't retrigger.
            st &= (uint8_t)~AXP2101_IRQ_PEK_SHORT;
            if (st) {
                board_axp_write_reg(AXP2101_INTSTS2, st);
            }
        }
        vTaskDelay(pdMS_TO_TICKS(30));
    }
}

// ------------------------------------------------------------------
// Storage
// ------------------------------------------------------------------

esp_err_t locked_nvs_init(void)
{
    esp_err_t err = nvs_flash_init_partition("locked");
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase_partition("locked"));
        err = nvs_flash_init_partition("locked");
    }
    return err;
}

esp_err_t lock_ctl_verify_pin(uint32_t pin, bool *ok)
{
    if (ok == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    *ok = false;
    esp_err_t err = locked_nvs_init();
    if (err != ESP_OK) {
        return err;
    }
    uint32_t stored = LOCK_DEFAULT_PIN;
    nvs_handle_t h;
    if (nvs_open_from_partition("locked", "lock", NVS_READWRITE, &h) == ESP_OK) {
        nvs_get_u32(h, "pin", &stored); // default stays if absent
        nvs_close(h);
    }
    *ok = (pin == stored);
    return ESP_OK;
}

void lock_ctl_unlock_and_reboot(void)
{
    ESP_LOGI(TAG, "PIN accepted - rebooting into unlocked UI");
    s_rtc.unlock_req = 1;
    s_rtc.lockui_fail = 0;
    esp_restart();
}

// ------------------------------------------------------------------

esp_err_t lock_ctl_init(void)
{
    if (xTaskCreate(pwr_btn_task, "pwrbtn", 3072, NULL, 5, NULL) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGI(TAG, "UP button (AXP2101 PWR) polling + combo detector ready");
    return ESP_OK;
}
