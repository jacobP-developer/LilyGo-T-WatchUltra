#include "step_ctl.h"

#include "board_init.h"
#include "board_config.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"
#include "nvs_flash.h"
#include <string.h>
#include <time.h>

#include "bhy2.h"
#include "bhy2_parse.h"

static const char *TAG = "STEPS";

// Firmware blob embedded by the bhy2 component (components/bhy2).
extern const uint8_t bhi_fw_start[] asm("_binary_BHI260AP_fw_start");
extern const uint8_t bhi_fw_end[] asm("_binary_BHI260AP_fw_end");

#define RW_LEN 240 // I2C chunk size for the Bosch driver

#define SAVE_PERIOD_US (15LL * 60 * 1000000)
#define POLL_PERIOD_MS 250

#define HIST_DAYS 7

// The "locked" partition is this mode's storage (steps, PIN).
#define LOCKED_PART "locked"

static i2c_master_dev_handle_t s_i2c;
static struct bhy2_dev s_dev;
static bool s_booted;
static volatile bool s_running;

static uint8_t s_fifo[2048];

// step bookkeeping (mirrors the reference port's scheme: the sensor's
// counter never resets, so keep the value at last zero and subtract)
static uint32_t s_day;        // YYYYMMDD the counter belongs to, 0 = unknown
static uint32_t s_base;       // steps earlier today (before sensor zero)
static uint32_t s_hist[HIST_DAYS];
static uint32_t s_sensor;
static uint32_t s_sensor_zero;
static uint32_t s_saved = UINT32_MAX;
static int64_t s_save_us;

// ------------------------------------------------------------------
// Bosch driver bus glue (esp-i2c-master)
// ------------------------------------------------------------------

static int8_t bus_read(uint8_t reg, uint8_t *d, uint32_t len, void *p)
{
    (void)p;
    return i2c_master_transmit_receive(s_i2c, &reg, 1, d, len, 200) == ESP_OK ? 0 : -1;
}

static int8_t bus_write(uint8_t reg, const uint8_t *d, uint32_t len, void *p)
{
    (void)p;
    i2c_master_transmit_multi_buffer_info_t b[2] = {
        { .write_buffer = &reg, .buffer_size = 1 },
        { .write_buffer = (uint8_t *)d, .buffer_size = len },
    };
    return i2c_master_multi_buffer_transmit(s_i2c, b, 2, 200) == ESP_OK ? 0 : -1;
}

static void bus_delay(uint32_t us, void *p)
{
    (void)p;
    if (us >= 1000) {
        vTaskDelay(pdMS_TO_TICKS((us + 999) / 1000));
    } else {
        esp_rom_delay_us(us);
    }
}

// ------------------------------------------------------------------
// Persistence (locked NVS partition)
// ------------------------------------------------------------------

static uint32_t today_key(void)
{
    time_t now = time(NULL);
    struct tm t;
    localtime_r(&now, &t);
    if (t.tm_year + 1900 < 2020) {
        return 0; // clock not valid yet
    }
    return (uint32_t)((t.tm_year + 1900) * 10000 + (t.tm_mon + 1) * 100 + t.tm_mday);
}

static void load(void)
{
    nvs_handle_t h;
    if (nvs_open_from_partition(LOCKED_PART, "steps", NVS_READONLY, &h) != ESP_OK) {
        return;
    }
    nvs_get_u32(h, "day", &s_day);
    nvs_get_u32(h, "today", &s_base);
    size_t n = sizeof s_hist;
    nvs_get_blob(h, "hist", s_hist, &n);
    nvs_close(h);
    s_saved = s_base;
}

static void save(void)
{
    uint32_t total = s_base + (s_sensor >= s_sensor_zero ? s_sensor - s_sensor_zero : 0);
    nvs_handle_t h;
    if (nvs_open_from_partition(LOCKED_PART, "steps", NVS_READWRITE, &h) != ESP_OK) {
        return;
    }
    nvs_set_u32(h, "day", s_day);
    nvs_set_u32(h, "today", total);
    nvs_set_blob(h, "hist", s_hist, sizeof s_hist);
    nvs_commit(h);
    nvs_close(h);
    s_saved = total;
    s_save_us = esp_timer_get_time();
}

// Day rollover: push the finished day into the history (as many slots as
// needed if the watch was off for a while) and restart from zero.
static void rollover(uint32_t today)
{
    if (s_day == today) {
        return;
    }
    if (s_day == 0) {
        s_day = today;
        return;
    }
    uint32_t total = s_base + (s_sensor >= s_sensor_zero ? s_sensor - s_sensor_zero : 0);
    struct tm a = { .tm_year = (int)(s_day / 10000) - 1900, .tm_mon = (int)(s_day / 100 % 100) - 1,
                    .tm_mday = (int)(s_day % 100), .tm_hour = 12 };
    struct tm b = { .tm_year = (int)(today / 10000) - 1900, .tm_mon = (int)(today / 100 % 100) - 1,
                    .tm_mday = (int)(today % 100), .tm_hour = 12 };
    long days = (long)((mktime(&b) - mktime(&a)) / 86400);
    if (days < 1) {
        days = 1;
    }
    for (int k = 0; k < days && k < HIST_DAYS; k++) {
        memmove(&s_hist[1], &s_hist[0], (HIST_DAYS - 1) * sizeof s_hist[0]);
        s_hist[0] = (k == 0) ? total : 0;
    }
    if (days >= HIST_DAYS + 1) {
        memset(s_hist, 0, sizeof s_hist);
    }
    s_sensor_zero = s_sensor;
    s_base = 0;
    s_day = today;
    save();
    ESP_LOGI(TAG, "new day %lu (yesterday %lu steps)",
             (unsigned long)today, (unsigned long)s_hist[0]);
}

// ------------------------------------------------------------------
// Sensor boot
// ------------------------------------------------------------------

static void on_steps(const struct bhy2_fifo_parse_data_info *info, void *ref)
{
    (void)ref;
    if (info->data_size >= 5) {
        s_sensor = BHY2_LE2U32(info->data_ptr);
    }
}

static bool boot(void)
{
    int64_t t0 = esp_timer_get_time();
    board_sensor_rail(true);
    vTaskDelay(pdMS_TO_TICKS(10));

    if (s_i2c == NULL &&
        board_i2c_add_device(BHI260AP_ADDR, &s_i2c) != ESP_OK) {
        ESP_LOGE(TAG, "BHI260AP I2C device add failed");
        return false;
    }

    int8_t r = bhy2_init(BHY2_I2C_INTERFACE, bus_read, bus_write, bus_delay,
                         RW_LEN, NULL, &s_dev);
    if (r == BHY2_OK) {
        r = bhy2_soft_reset(&s_dev);
    }
    uint8_t id = 0;
    if (r == BHY2_OK) {
        r = bhy2_get_product_id(&id, &s_dev);
    }
    if (r != BHY2_OK || id != BHY2_PRODUCT_ID) {
        ESP_LOGE(TAG, "BHI260AP id 0x%02x (err %d)", id, r);
        return false;
    }

    // No host IRQs: the step counter accumulates in the normal FIFO, read
    // on demand by the poll task.
    bhy2_set_host_interrupt_ctrl(BHY2_ICTL_DISABLE_STATUS_FIFO |
                                 BHY2_ICTL_DISABLE_DEBUG |
                                 BHY2_ICTL_DISABLE_FIFO_NW, &s_dev);
    bhy2_set_host_intf_ctrl(0, &s_dev);

    uint8_t st = 0;
    bhy2_get_boot_status(&st, &s_dev);
    if (!(st & BHY2_BST_HOST_INTERFACE_READY)) {
        ESP_LOGE(TAG, "host interface not ready");
        return false;
    }

    r = bhy2_upload_firmware_to_ram(bhi_fw_start,
                                    (uint32_t)(bhi_fw_end - bhi_fw_start), &s_dev);
    if (r == BHY2_OK) {
        r = bhy2_boot_from_ram(&s_dev);
    }
    uint16_t kv = 0;
    if (r == BHY2_OK) {
        r = bhy2_get_kernel_version(&kv, &s_dev);
    }
    if (r != BHY2_OK || kv == 0) {
        ESP_LOGE(TAG, "BHI260AP firmware did not start (err %d)", r);
        return false;
    }

    bhy2_update_virtual_sensor_list(&s_dev);

    // Ultra: die rotated 180 deg around Z (LilyGoLib orientation).
    struct bhy2_orient_matrix m = { .c = { -1, 0, 0, 0, -1, 0, 0, 0, 1 } };
    bhy2_set_orientation_matrix(BHY2_PHYS_SENSOR_ID_ACCELEROMETER, m, &s_dev);
    bhy2_set_orientation_matrix(BHY2_PHYS_SENSOR_ID_GYROSCOPE, m, &s_dev);

    bhy2_register_fifo_parse_callback(BHY2_SENSOR_ID_STC, on_steps, NULL, &s_dev);
    bhy2_get_and_process_fifo(s_fifo, sizeof s_fifo, &s_dev); // boot events
    s_sensor = s_sensor_zero = 0;
    ESP_LOGI(TAG, "BHI260AP ready in %d ms (kernel %u)",
             (int)((esp_timer_get_time() - t0) / 1000), kv);
    return true;
}

static void sensor_task(void *arg)
{
    // Boot the sensor in this task: firmware upload is ~100 KB of I2C and
    // would stall the LVGL task for seconds.
    //
    // A failed boot can leave the BHI260AP wedged and holding SDA low,
    // which then breaks every device on the shared bus - including the
    // touch controller, whose next failed read aborts the system (the
    // LVGL port ESP_ERROR_CHECKs its touch polls). Power-cycle the 1.8 V
    // rail between attempts: the rail dropping resets the sensor and
    // releases the bus. (board_power_init also bus-clears SDA at boot for
    // the case where the PREVIOUS boot was killed mid-transaction.)
    for (int attempt = 1; attempt <= 3 && s_running; attempt++) {
        s_booted = boot();
        if (s_booted) {
            break;
        }
        ESP_LOGW(TAG, "sensor boot failed (attempt %d/3) - power-cycling rail",
                 attempt);
        board_sensor_rail(false);
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    if (s_booted) {
        bhy2_set_virt_sensor_cfg(BHY2_SENSOR_ID_STC, 1.0f, 0, &s_dev);
        ESP_LOGI(TAG, "step counter running");
    } else {
        board_sensor_rail(false);
    }

    while (s_running) {
        if (s_booted) {
            bhy2_get_and_process_fifo(s_fifo, sizeof s_fifo, &s_dev);
            uint32_t today = today_key();
            if (today) {
                rollover(today);
            }
            if (esp_timer_get_time() - s_save_us >= SAVE_PERIOD_US) {
                uint32_t total = s_base +
                    (s_sensor >= s_sensor_zero ? s_sensor - s_sensor_zero : 0);
                if (total != s_saved) {
                    save();
                } else {
                    s_save_us = esp_timer_get_time();
                }
            }
        }
        vTaskDelay(pdMS_TO_TICKS(POLL_PERIOD_MS));
    }
    vTaskDelete(NULL);
}

// ------------------------------------------------------------------

esp_err_t step_ctl_init(void)
{
    load();
    s_save_us = esp_timer_get_time();

    esp_err_t err = nvs_flash_init_partition(LOCKED_PART);
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase_partition(LOCKED_PART));
        err = nvs_flash_init_partition(LOCKED_PART);
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "locked NVS init failed (%s)", esp_err_to_name(err));
        return err;
    }

    s_running = true;
    if (xTaskCreate(sensor_task, "steps", 4096, NULL, 4, NULL) != pdPASS) {
        s_running = false;
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

bool step_ctl_ready(void)
{
    return s_booted;
}

uint32_t step_ctl_today(void)
{
    uint32_t today = today_key();
    if (today && s_day != today) {
        rollover(today); // cheap: counter only advances via the poll task
    }
    return s_base + (s_sensor >= s_sensor_zero ? s_sensor - s_sensor_zero : 0);
}
