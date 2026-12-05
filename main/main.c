#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "driver/rtc_io.h"
#include "esp_log.h"
#include "esp_lvgl_port.h"
#include "esp_sleep.h"
#include "lvgl.h"

#include "board_init.h"
#include "board_config.h"
#include "button_ctl.h"
#include "hnd_export.h"
#include "lock_ctl.h"
#include "lora_ctl.h"
#include "nfc_ctl.h"
#include "opsec.h"
#include "power_ctl.h"
#include "sd_ctl.h"
#include "time_ctl.h"
#include "ui_locked.h"
#include "ui_unlocked.h"
#include "usb_ctl.h"

static const char *TAG = "MAIN";

// NOTE: a vtable-wrapper around the panel (to guard against LCD flush
// failures causing an LVGL hang) is NOT possible here: the CO5300 driver
// recovers its private panel struct from the handle via __containerof(),
// so any wrapper struct reads garbage past the public esp_lcd_panel_t and
// crashes (LoadProhibited in panel_co5300_swap_xy). Flush-failure
// robustness is instead handled by the memory fixes in network_ctl.c
// (full Wi-Fi deinit + capped driver buffers), which remove the
// internal-RAM exhaustion that made flushes fail in the first place.

// ------------------------------------------------------------
// Wake-from-shutdown gate.
// Soft shutdown is deep sleep with EXT1 wake on the BOOT button. A deep
// sleep wake reboots the chip, so a "hold to wake" rule has to be
// enforced here at the very start of boot: if the button is released
// before ~1 s, drop straight back into the shutdown deep sleep before
// anything (rails, display, radios) is powered up. A cold boot (power
// applied, reset button) has wakeup cause != EXT1 and skips this.
// ------------------------------------------------------------
static void __attribute__((noreturn)) return_to_shutdown_sleep(void)
{
    rtc_gpio_pullup_en(BOOT_BTN_GPIO);
    rtc_gpio_pulldown_dis(BOOT_BTN_GPIO);
    esp_sleep_pd_config(ESP_PD_DOMAIN_RTC_PERIPH, ESP_PD_OPTION_ON);
    esp_sleep_enable_ext1_wakeup(1ULL << BOOT_BTN_GPIO, ESP_EXT1_WAKEUP_ANY_LOW);
    esp_deep_sleep_start();
    while (1) {} // unreachable
}

static void shutdown_wake_gate(void)
{
    if (esp_sleep_get_wakeup_cause() != ESP_SLEEP_WAKEUP_EXT1) {
        return;
    }
    if (!(esp_sleep_get_ext1_wakeup_status() & (1ULL << BOOT_BTN_GPIO))) {
        return;
    }

    int held_ms = 0;
    while (gpio_get_level(BOOT_BTN_GPIO) == 0 && held_ms < 1000) {
        vTaskDelay(pdMS_TO_TICKS(25));
        held_ms += 25;
    }
    if (held_ms < 1000) {
        ESP_LOGI(TAG, "Button tap (not held) - returning to shutdown sleep");
        return_to_shutdown_sleep();
    }
    ESP_LOGI(TAG, "BOOT held - waking from shutdown");
}

void app_main(void)
{
    ESP_LOGI(TAG, "Watch Ultra firmware starting");

    // 0a. Shutdown wake gate (before anything powers up).
    shutdown_wake_gate();

    // 0b. USB port control: if the Admin console disabled the USB data
    //     pins, re-detach them before any driver can put traffic on the
    //     bus (state persisted in NVS).
    usb_ctl_init();

    // 0. OpSec layer FIRST: fresh random base MAC (Wi-Fi + BT identity)
    //    on every reboot, before any radio stack can touch the efuse MAC.
    opsec_init();

    // 1. Power up AXP2101 (ALDO2) + XL9555 (display enable)
    ESP_ERROR_CHECK(board_power_init());

    // 1b. Restore system time from the PCF85063A (before any UI uses it)
    time_ctl_init();

    // 2. Initialise CO5300 AMOLED display over QSPI
    esp_lcd_panel_handle_t panel_handle = NULL;
    esp_lcd_panel_io_handle_t io_handle = NULL;
    ESP_ERROR_CHECK(board_display_init(&panel_handle, &io_handle));

    // 2b. Power management (sleep/shutdown tiers need the panel handle)
    ESP_ERROR_CHECK(power_ctl_init(panel_handle));

    // 3. Initialise CST9217 touch (non-fatal so display still works)
    esp_lcd_touch_handle_t touch_handle = NULL;
    esp_err_t touch_err = board_touch_init(&touch_handle);
    if (touch_err != ESP_OK) {
        ESP_LOGW(TAG, "Touch init failed (%s) - continuing without touch",
                 esp_err_to_name(touch_err));
        touch_handle = NULL;
    }

    // 4. Initialise LVGL port (handles the LVGL tick via esp_timer internally,
    //    so no manual lv_tick_set_cb() call is needed / wanted here)
    lvgl_port_cfg_t port_cfg = ESP_LVGL_PORT_INIT_CONFIG();
    port_cfg.task_priority = 6;  // default 4: rendering must beat background work
    port_cfg.task_stack = 10240; // default 7168: UI event paths log via printf/newlib;
                                 // 7 KB overflowed when MeshCore init ran in-task (TCB smash)
    // NOTE: task_affinity stays default (-1). Pinning to core 1 was tried and
    // coincided with input appearing dead; not worth the risk.
    ESP_ERROR_CHECK(lvgl_port_init(&port_cfg));

    // 5. Attach display to LVGL (the raw panel handle; power_ctl keeps the
    //    same one for brightness/sleep control).
    lvgl_port_display_cfg_t disp_cfg = {
        .io_handle = io_handle,
        .panel_handle = panel_handle,
        // Full-screen, double-buffered draw buffers (2 x 410x502 px in PSRAM,
        // ~0.8 MB total - the S3's PSRAM is DMA-capable so this works with
        // esp_lcd). A full-screen invalidation (page transitions, fades) is
        // then ONE render pass flushed back-to-back (~11 ms over the wire in
        // 32 KB chunks), instead of many small renders each with their own
        // visible top-to-bottom sweep. This is what removes the horizontal
        // banding during animations.
        .buffer_size = LCD_H_RES * LCD_V_RES,
        .double_buffer = true,
        .hres = LCD_H_RES,
        .vres = LCD_V_RES,
        .monochrome = false,
        .rotation = {
            .swap_xy = false,
            .mirror_x = false,
            .mirror_y = false,
        },
        // LVGL 9.6 renders natively into RGB565_SWAPPED, so no per-flush CPU
        // byte-swap is needed (the CO5300 expects big-endian RGB565 on the wire;
        // LilyGoLib LilyGoUltra::needSwapColors() returns true for this board).
        .color_format = LV_COLOR_FORMAT_RGB565_SWAPPED,
        .flags = {
            .buff_dma = true,
            .buff_spiram = true,
            .swap_bytes = false, // handled by the RGB565_SWAPPED color format
            // Full refresh: every redraw renders and flushes the WHOLE
            // screen. This is the universal fix for the "text goes italic
            // and slides out of its box" warping: partial redraws sent the
            // panel small misaligned windows and the CO5300 placed them a
            // few pixels off, which sheared glyphs and text blocks. With
            // full refresh the panel window is always the aligned
            // full-screen one, so no widget can ever render warped - any
            // future UI code inherits the fix. Cost: each redraw flushes
            // the full 410x502 frame (~15 ms of wire time at 80 MHz QSPI).
            .full_refresh = true,
        },
    };
    lv_display_t *disp = lvgl_port_add_disp(&disp_cfg);
    if (disp == NULL) {
        ESP_LOGE(TAG, "lvgl_port_add_disp failed");
        return;
    }

    // 6. Attach touch to LVGL (only if it initialised successfully)
    if (touch_handle != NULL) {
        lvgl_port_touch_cfg_t touch_cfg = {
            .disp = disp,
            .handle = touch_handle,
        };
        lvgl_port_add_touch(&touch_cfg);
        ESP_LOGI(TAG, "Touch attached to LVGL");
    }

    // 7. Build the UI. Boot policy: every boot starts the LOCKED consumer
    //    watch UI. The unlocked UI is only reachable by
    //      a) the PIN unlock flow (reboot with the RTC unlock request), or
    //      b) the crash failsafe: the locked UI died before it finished
    //         starting (lockui_fail latched, cleared only once its home
    //         screen is fully up).
    //    RTC memory survives esp_restart and deep sleep but not power-off,
    //    so every cold boot / shutdown wake lands in locked mode.
    lock_rtc_t *rtc = lock_ctl_rtc();
    ESP_LOGI(TAG, "lock RTC state: magic=0x%08x unlock_req=%u lockui_fail=%u",
             rtc->magic, (unsigned)rtc->unlock_req, (unsigned)rtc->lockui_fail);
    if (rtc->magic != LOCK_RTC_MAGIC) {
        rtc->magic = LOCK_RTC_MAGIC;
        rtc->unlock_req = 0;
        rtc->lockui_fail = 0;
    }
    bool boot_unlocked = false;
    if (rtc->unlock_req) {
        rtc->unlock_req = 0;
        boot_unlocked = true;
        ESP_LOGI(TAG, "Unlock request latched - booting unlocked UI");
    } else if (rtc->lockui_fail) {
        rtc->lockui_fail = 0;
        boot_unlocked = true;
        ESP_LOGW(TAG, "Locked UI failed to start last boot - failsafe: unlocked UI");
    }

    lvgl_port_lock(0);
    if (boot_unlocked) {
        ui_unlocked_init();
    } else {
        ui_locked_mark_boot_started();
        ui_locked_init();
    }
    lvgl_port_unlock();

    // Handshake relay: completed 4-way handshake captures land in the
    // Admin console's "Handshakes" page automatically.
    hnd_export_init();

    // 8. Side buttons: DOWN = BOOT (GPIO0), UP = AXP2101 PWR short press.
    //    The lock-mode combo detector (UP UP DOWN DOWN UP -> PIN UI) gets
    //    every press before the double-press "return home" logic.
    ESP_ERROR_CHECK(power_ctl_autosleep_start(disp));
    ESP_ERROR_CHECK(button_ctl_init());
    ESP_ERROR_CHECK(lock_ctl_init());

    // 9. LoRa (SX1262) + NFC (ST25R3916) - non-fatal, pages report absence
    if (lora_ctl_init() != ESP_OK) {
        ESP_LOGW(TAG, "LoRa init failed - LoRa page inactive");
    }
    if (nfc_ctl_init() != ESP_OK) {
        ESP_LOGW(TAG, "NFC init failed - NFC page inactive");
    }

    // 10. SD card detect/mount worker (XL9555 P12 -> ALDO1 rail -> FAT).
    sd_ctl_init();

    ESP_LOGI(TAG, "UI running (%s).", boot_unlocked ? "unlocked" : "locked");
}