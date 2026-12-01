#include "time_ctl.h"
#include "board_init.h"
#include "network_ctl.h"
#include "ui_unlocked.h"

#include "esp_log.h"
#include "esp_sntp.h"
#include "nvs.h"
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

static const char *TAG = "TIME";

static bool s_sntp_started;
static bool s_synced;

// ------------------------------------------------------------
// Timezone table (POSIX TZ strings; sign is inverted vs. UTC offsets)
// ------------------------------------------------------------
typedef struct {
    const char *label;
    const char *tz;
    float  base_off;  // standard-time UTC offset in hours (for auto-select)
    int    dst_hemi;  // +1 DST rule for northern hemisphere, -1 southern, 0 none
} tz_entry_t;

static const tz_entry_t s_timezones[] = {
    { "UTC",                    "UTC0",                              0.0f,  0 },
    { "London (GMT/BST)",       "GMT0BST,M3.5.0/1,M10.5.0",          0.0f,  1 },
    { "Berlin (CET/CEST)",      "CET-1CEST,M3.5.0,M10.5.0/3",        1.0f,  1 },
    { "Athens/Helsinki (+2/+3)","EET-2EEST,M3.5.0/3,M10.5.0/4",      2.0f,  1 },
    { "US Eastern (EST/EDT)",   "EST5EDT,M3.2.0,M11.1.0",           -5.0f,  1 },
    { "US Central (CST/CDT)",   "CST6CDT,M3.2.0,M11.1.0",           -6.0f,  1 },
    { "US Pacific (PST/PDT)",   "PST8PDT,M3.2.0,M11.1.0",           -8.0f,  1 },
    { "India (+5:30)",          "IST-5:30",                          5.5f,  0 },
    { "China (+8)",             "CST-8",                             8.0f,  0 },
    { "Japan (+9)",             "JST-9",                             9.0f,  0 },
    { "Sydney (AEST/AEDT)",     "AEST-10AEDT,M10.1.0,M4.1.0/3",     10.0f, -1 },
    { "NZ (NZST/NZDT)",         "NZST-12NZDT,M9.5.0,M4.1.0/3",      12.0f, -1 },
    // Appended last so NVS-persisted indices of the older entries stay valid.
    { "Gulf (+4)",              "UTC-4",                             4.0f,  0 },
};
#define TZ_COUNT (sizeof(s_timezones) / sizeof(s_timezones[0]))
#define TZ_NVS_NAMESPACE "timecfg"

int time_ctl_tz_count(void) { return (int)TZ_COUNT; }
const char *time_ctl_tz_label(int i)
{
    if (i < 0 || i >= (int)TZ_COUNT) {
        return "";
    }
    return s_timezones[i].label;
}

void time_ctl_set_timezone(int i)
{
    if (i < 0 || i >= (int)TZ_COUNT) {
        return;
    }
    setenv("TZ", s_timezones[i].tz, 1);
    tzset();
    ui_log_append("Timezone: %s", s_timezones[i].label);

    nvs_handle_t h;
    if (nvs_open(TZ_NVS_NAMESPACE, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, "tz", (uint8_t)i);
        nvs_commit(h);
        nvs_close(h);
    }
}

int time_ctl_get_timezone(void)
{
    nvs_handle_t h;
    uint8_t idx = 0;
    if (nvs_open(TZ_NVS_NAMESPACE, NVS_READONLY, &h) == ESP_OK) {
        nvs_get_u8(h, "tz", &idx);
        nvs_close(h);
    }
    if (idx >= TZ_COUNT) {
        idx = 0;
    }
    setenv("TZ", s_timezones[idx].tz, 1);
    tzset();
    return idx;
}

// ------------------------------------------------------------
// Auto timezone from the GPS position
// ------------------------------------------------------------
// Coarse by design (a full tz database does not fit here): the table
// entry whose base UTC offset is nearest to longitude/15 h wins, with a
// tie-break preferring a DST rule for the correct hemisphere. England
// (~0 E) therefore lands on London GMT/BST, not plain UTC.
#define TZ_AUTO_NVS_NS  "gpscfg"
#define TZ_AUTO_NVS_KEY "fix"

static int tz_index_for_location(float lat, float lon)
{
    float h = lon / 15.0f;
    if (h > 12.0f)  h = 12.0f;
    if (h < -12.0f) h = -12.0f;

    int best = 0;
    float best_score = 1e9f;
    for (int i = 0; i < (int)TZ_COUNT; i++) {
        float score = fabsf(s_timezones[i].base_off - h);
        if (s_timezones[i].dst_hemi != 0 &&
            ((lat >= 0 && s_timezones[i].dst_hemi > 0) ||
             (lat <  0 && s_timezones[i].dst_hemi < 0))) {
            score -= 0.5f; // prefer the DST zone of the right hemisphere
        }
        if (score < best_score) {
            best_score = score;
            best = i;
        }
    }
    return best;
}

void time_ctl_auto_timezone(float lat, float lon)
{
    // 0,0 is an unfixed receiver's placeholder - not a position.
    if (lat == 0.0f && lon == 0.0f) {
        return;
    }

    // Remember the fix so every later boot can auto-select the timezone
    // immediately, before the receiver has its first fix.
    nvs_handle_t h;
    if (nvs_open(TZ_AUTO_NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        char fix[40];
        snprintf(fix, sizeof(fix), "%.4f,%.4f", lat, lon);
        nvs_set_str(h, TZ_AUTO_NVS_KEY, fix);
        nvs_commit(h);
        nvs_close(h);
    }

    static int s_applied = -2; // never matches a real index
    int idx = tz_index_for_location(lat, lon);
    if (idx == s_applied) {
        return; // already applied from this position
    }
    s_applied = idx;
    if (idx == time_ctl_get_timezone()) {
        return; // nothing to change
    }
    ESP_LOGI(TAG, "GPS %.2f,%.2f -> auto timezone: %s",
             lat, lon, s_timezones[idx].label);
    ui_log_append("Timezone auto: %s", s_timezones[idx].label);
    time_ctl_set_timezone(idx);
}

// ------------------------------------------------------------
// SNTP
// ------------------------------------------------------------
static void sntp_sync_cb(struct timeval *tv)
{
    (void)tv;
    s_synced = true;

    time_t now = time(NULL);
    struct tm utc;
    gmtime_r(&now, &utc);
    esp_err_t err = board_rtc_set_time(&utc);
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "SNTP sync: %lld s, written to PCF85063A", (long long)now);
        ui_log_append("Time: SNTP sync OK, RTC updated");
    } else {
        ESP_LOGW(TAG, "SNTP sync ok but RTC write failed: %s", esp_err_to_name(err));
        ui_log_append("Time: SNTP OK, RTC write failed");
    }
    esp_sntp_stop();
    s_sntp_started = false;
}

esp_err_t time_ctl_resync(void)
{
    if (!network_wifi_is_connected()) {
        ui_log_append("Time: no Wi-Fi - connect first");
        return ESP_ERR_INVALID_STATE;
    }
    if (s_sntp_started) {
        return ESP_OK;
    }
    ui_log_append("Time: SNTP resync started");
    esp_sntp_setoperatingmode(SNTP_OPMODE_POLL);
    esp_sntp_setservername(0, "pool.ntp.org");
    esp_sntp_setservername(1, "time.google.com");
    esp_sntp_set_time_sync_notification_cb(sntp_sync_cb);
    esp_sntp_init();
    s_sntp_started = true;
    return ESP_OK;
}

bool time_ctl_is_synced(void)
{
    return s_synced;
}

// ------------------------------------------------------------
// Boot: restore system time from the RTC
// ------------------------------------------------------------
// Days from 1970-01-01 (Howard Hinnant's civil-date algorithm) - the
// toolchain's newlib does not declare timegm().
static long days_from_civil(int y, int m, int d)
{
    y -= m <= 2;
    long era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400);
    unsigned doy = (153u * (unsigned)(m + (m > 2 ? -3 : 9)) + 2u) / 5u + (unsigned)d - 1u;
    unsigned doe = yoe * 365u + yoe / 4u - yoe / 100u + doy;
    return era * 146097L + (long)doe - 719468L;
}

void time_ctl_init(void)
{
    time_ctl_get_timezone(); // apply the persisted TZ

    // Auto-select from the last known GPS fix (recorded on a previous
    // boot) BEFORE the persisted manual default takes effect - the user
    // asked for the timezone to follow the GPS on every boot. The choice
    // is refreshed again as soon as the receiver gets a live fix.
    nvs_handle_t h;
    if (nvs_open(TZ_AUTO_NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        char fix[40] = { 0 };
        size_t len = sizeof(fix);
        if (nvs_get_str(h, TZ_AUTO_NVS_KEY, fix, &len) == ESP_OK) {
            float lat = 0.0f, lon = 0.0f;
            if (sscanf(fix, "%f,%f", &lat, &lon) == 2 &&
                (lat != 0.0f || lon != 0.0f)) {
                int idx = tz_index_for_location(lat, lon);
                ESP_LOGI(TAG, "Timezone from last GPS fix (%.2f,%.2f): %s",
                         lat, lon, s_timezones[idx].label);
                time_ctl_set_timezone(idx);
            }
        }
        nvs_close(h);
    }

    struct tm rtc;
    esp_err_t err = board_rtc_get_time(&rtc);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "RTC read failed (%s) - time defaults to epoch",
                 esp_err_to_name(err));
        return;
    }
    // The RTC stores civil UTC time; convert directly (no TZ involvement).
    long days = days_from_civil(rtc.tm_year + 1900, rtc.tm_mon + 1, rtc.tm_mday);
    time_t epoch = (time_t)(days * 86400L + rtc.tm_hour * 3600L +
                            rtc.tm_min * 60L + rtc.tm_sec);
    struct timeval tv = { .tv_sec = epoch, .tv_usec = 0 };
    settimeofday(&tv, NULL);
    ESP_LOGI(TAG, "System time restored from RTC");
}
