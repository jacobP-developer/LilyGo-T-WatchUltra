#include "sd_ctl.h"
#include "board_config.h"
#include "board_init.h"

#include "driver/gpio.h"
#include "driver/sdspi_host.h"
#include "esp_log.h"
#include "esp_vfs_fat.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdmmc_cmd.h"
#include <string.h>

// ------------------------------------------------------------
// Card presence -> ALDO1 rail -> SDSPI mount on the shared SPI3 bus.
//
// Rail discipline (armSeb port, verified on this board): an inserted but
// UNPOWERED card pulls the shared SPI bus down through its clamp diodes,
// killing the SX1262. So while a card is detected the rail stays on and
// CS is held high; with no card the rail is cut (an empty socket is
// harmless) and CS is floated.
// ------------------------------------------------------------

static const char *TAG = "SD";

#define SD_MOUNT_POINT  "/sdcard"
#define SD_POLL_MS      500
// Debounce: the mechanical socket contacts bounce for ~10-100 ms.
#define SD_DEBOUNCE     3

static TaskHandle_t s_task;
static volatile sd_state_t s_state = SD_STATE_NO_CARD;
static sdmmc_card_t *s_card;
static bool s_cs_owned; // CS pin currently driven by us

bool sd_ctl_present(void)
{
    return s_state != SD_STATE_NO_CARD;
}

sd_state_t sd_ctl_state(void)
{
    return s_state;
}

const char *sd_ctl_mount_point(void)
{
    return SD_MOUNT_POINT;
}

// XL9555 P12, active low when a card is inserted.
static esp_err_t card_detect(bool *present)
{
    uint8_t in1 = 0;
    esp_err_t err = board_xl9555_read_input(1, &in1);
    if (err != ESP_OK) {
        return err;
    }
    *present = ((in1 >> SD_DET_XL9555_BIT) & 1) == 0;
    return ESP_OK;
}

static void cs_hold_high(void)
{
    if (s_cs_owned) {
        return;
    }
    gpio_config_t io = {
        .pin_bit_mask = 1ULL << SD_CS_GPIO,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
    };
    gpio_config(&io);
    gpio_set_level(SD_CS_GPIO, 1);
    s_cs_owned = true;
}

static void cs_float(void)
{
    if (!s_cs_owned) {
        return;
    }
    gpio_reset_pin(SD_CS_GPIO);
    gpio_pullup_en(SD_CS_GPIO);
    s_cs_owned = false;
}

static void card_mount(void)
{
    cs_hold_high();
    board_sd_rail(true);
    vTaskDelay(pdMS_TO_TICKS(50)); // rail + card startup

    sdmmc_host_t host = SDSPI_HOST_DEFAULT();
    host.slot = BOARD_SPI_HOST;
    host.max_freq_khz = SD_SPI_CLOCK_HZ / 1000;

    sdspi_device_config_t slot = SDSPI_DEVICE_CONFIG_DEFAULT();
    slot.gpio_cs = SD_CS_GPIO;
    slot.host_id = BOARD_SPI_HOST;

    esp_vfs_fat_mount_config_t mnt = {
        // Never reformat a user's card silently; surface the error instead.
        .format_if_mount_failed = false,
        .max_files = 4,
        .allocation_unit_size = 0,
    };

    esp_err_t err = esp_vfs_fat_sdspi_mount(SD_MOUNT_POINT, &host, &slot,
                                            &mnt, &s_card);
    if (err != ESP_OK) {
        s_card = NULL;
        s_state = SD_STATE_ERROR;
        ESP_LOGE(TAG, "mount failed: %s (card stays powered, bus kept safe)",
                 esp_err_to_name(err));
        return;
    }

    uint64_t total = 0, free_ = 0;
    esp_vfs_fat_info(SD_MOUNT_POINT, &total, &free_);
    ESP_LOGI(TAG, "mounted %s (%.0f MB total, %.0f MB free)",
             SD_MOUNT_POINT, total / (1024.0 * 1024.0),
             free_ / (1024.0 * 1024.0));
    s_state = SD_STATE_MOUNTED;
}

static void card_unmount(void)
{
    if (s_state == SD_STATE_MOUNTED && s_card) {
        esp_err_t err = esp_vfs_fat_sdcard_unmount(SD_MOUNT_POINT, s_card);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "unmount failed: %s", esp_err_to_name(err));
        }
    }
    s_card = NULL;
    board_sd_rail(false);
    cs_float();
    s_state = SD_STATE_NO_CARD;
}

static void sd_task(void *arg)
{
    (void)arg;
    // Debounced edge machine: SD_DEBOUNCE consecutive identical reads
    // trigger an insert/remove transition.
    bool last = false;
    int same_count = 0;

    for (;;) {
        bool present = false;
        if (card_detect(&present) != ESP_OK) {
            // I2C hiccup: keep the current state, retry next tick.
            vTaskDelay(pdMS_TO_TICKS(SD_POLL_MS));
            continue;
        }

        if (present == last) {
            same_count++;
        } else {
            last = present;
            same_count = 1;
        }
        if (same_count >= SD_DEBOUNCE) {
            if (present && s_state == SD_STATE_NO_CARD) {
                ESP_LOGI(TAG, "card inserted");
                card_mount();
            } else if (!present && s_state != SD_STATE_NO_CARD) {
                ESP_LOGI(TAG, "card removed");
                card_unmount();
            }
        }

        vTaskDelay(pdMS_TO_TICKS(SD_POLL_MS));
    }
}

void sd_ctl_init(void)
{
    if (s_task) {
        return;
    }
    if (xTaskCreate(sd_task, "sd_ctl", 4096, NULL, 4, &s_task) != pdPASS) {
        ESP_LOGE(TAG, "worker task create failed");
        return;
    }
    ESP_LOGI(TAG, "detect worker ready (XL9555 P12, rail ALDO1, SPI3 CS %d)",
             SD_CS_GPIO);
}
