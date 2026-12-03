#include "button_ctl.h"
#include "board_config.h"
#include "power_ctl.h"
#include "ui_unlocked.h"

#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_lvgl_port.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "BTN";

#define DEBOUNCE_US       (30 * 1000)  // ignore edges < 30 ms apart (bounce)
#define DOUBLE_PRESS_US   (500 * 1000) // second press window

// Press/home callbacks (see button_ctl.h). Defaults keep the original
// unlocked behaviour: double-press BOOT -> ui_home().
static button_press_cb_t s_press_cb;
static button_home_cb_t s_home_cb;

static TaskHandle_t s_task;
static volatile int64_t s_last_edge_us;
static int64_t s_first_press_us;

static void IRAM_ATTR boot_btn_isr(void *arg)
{
    int64_t now = esp_timer_get_time();
    if (now - s_last_edge_us < DEBOUNCE_US) {
        s_last_edge_us = now;
        return; // bounce
    }
    s_last_edge_us = now;

    // Notify on every real press; press semantics (double-press, combo
    // capture) are decided in the worker task, never in the ISR.
    vTaskNotifyGiveFromISR(s_task, NULL);
    portYIELD_FROM_ISR();
}

// Worker: performs the decision + LVGL work outside of interrupt context.
static void button_task(void *arg)
{
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        int64_t now = esp_timer_get_time();

        // A BOOT press is real user activity for the auto-sleep monitor
        // (button presses never reach the LVGL indev).
        power_ctl_note_activity();

        // First chance for the lock-mode combo detector to consume the
        // press (UP UP DOWN DOWN UP). While the combo is mid-sequence the
        // DOWN DOWN must NOT trigger the double-press "return home".
        if (s_press_cb && s_press_cb(now)) {
            s_first_press_us = 0;
            continue;
        }

        if (s_first_press_us != 0 && now - s_first_press_us <= DOUBLE_PRESS_US) {
            s_first_press_us = 0;
            if (s_home_cb) {
                s_home_cb();
            }
        } else {
            s_first_press_us = now;
        }
    }
}

void button_ctl_set_press_cb(button_press_cb_t cb)
{
    s_press_cb = cb;
}

void button_ctl_set_home_cb(button_home_cb_t cb)
{
    // NULL restores the unlocked default.
    s_home_cb = cb ? cb : default_home_cb;
}

void default_home_cb(void)
{
    if (lvgl_port_lock(0)) {
        ui_home();
        lvgl_port_unlock();
    }
}

esp_err_t button_ctl_init(void)
{
    gpio_config_t io = {
        .pin_bit_mask = (1ULL << BOOT_BTN_GPIO),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_NEGEDGE, // button pulls to GND when pressed
    };
    esp_err_t err = gpio_config(&io);
    if (err != ESP_OK) {
        return err;
    }

    if (s_task == NULL &&
        xTaskCreate(button_task, "btn_task", 3072, NULL, 5, &s_task) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    if (s_home_cb == NULL) {
        s_home_cb = default_home_cb;
    }

    // The esp_lcd_touch component usually installs the GPIO ISR service
    // for the touch interrupt first. Adding our handler directly avoids
    // re-installing the service (which logs a noisy "already installed"
    // error); only if the service really is missing do we install it.
    err = gpio_isr_handler_add(BOOT_BTN_GPIO, boot_btn_isr, NULL);
    if (err == ESP_ERR_INVALID_STATE) {
        err = gpio_install_isr_service(ESP_INTR_FLAG_IRAM);
        if (err == ESP_OK || err == ESP_ERR_INVALID_STATE) {
            err = gpio_isr_handler_add(BOOT_BTN_GPIO, boot_btn_isr, NULL);
        }
    }
    if (err != ESP_OK) {
        return err;
    }
    ESP_LOGI(TAG, "BOOT button ready (DOWN; double-press -> home)");
    return ESP_OK;
}
