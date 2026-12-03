#include "gps_ctl.h"
#include "board_config.h"
#include "board_init.h"
#include "time_ctl.h"

#include "driver/uart.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <string.h>
#include <stdlib.h>

static const char *TAG = "GPS";

#define GPS_UART_NUM    GPS_UART_PORT
#define GPS_UART_BAUD   9600
#define GPS_BUF_SIZE    1024
#define GPS_LINE_MAX    96

static TaskHandle_t s_task;
static gps_info_t s_info;

bool gps_ctl_running(void)
{
    return s_task != NULL;
}

gps_info_t gps_ctl_get(void)
{
    return s_info;
}

// ------------------------------------------------------------
// NMEA parsing
// ------------------------------------------------------------

// lat: "ddmm.mmmm" (3 digits for lon via lat_len), hemi: 'N'/'S'/'E'/'W'
static double nmea_coord(const char *val, const char *hemi, int deg_digits)
{
    if (val[0] == '\0' || hemi[0] == '\0') {
        return 0.0;
    }
    double raw = atof(val);
    int deg = (int)(raw / 100.0);
    double minutes = raw - deg * 100.0;
    double out = deg + minutes / 60.0;
    if (hemi[0] == 'S' || hemi[0] == 'W') {
        out = -out;
    }
    (void)deg_digits;
    return out;
}

// Split a sentence into comma-separated fields in place.
#define NMEA_MAX_FIELDS 20
static int nmea_split(char *line, char *fields[], int max_fields)
{
    int n = 0;
    char *p = line;
    fields[n++] = p;
    while (*p && n < max_fields) {
        if (*p == ',' || *p == '*') {
            *p = '\0';
            fields[n++] = p + 1;
        }
        p++;
    }
    return n;
}

static void nmea_parse(char *line)
{
    // Talker id is 2 chars: $GPGGA, $GNGGA, $GPRMC, ...
    if (strlen(line) < 10 || line[0] != '$') {
        return;
    }
    char *fields[NMEA_MAX_FIELDS];
    int n = nmea_split(line, fields, NMEA_MAX_FIELDS);
    const char *type = line + 3; // "GGA", "RMC", ...

    s_info.sentences++;

    if (strncmp(type, "GGA", 3) == 0 && n >= 10) {
        // $GxGGA,time,lat,N/S,lon,E/W,fix,sats,hdop,alt,M,...
        if (fields[1][0] && strlen(fields[1]) >= 6) {
            s_info.utc_hour = (fields[1][0] - '0') * 10 + (fields[1][1] - '0');
            s_info.utc_min  = (fields[1][2] - '0') * 10 + (fields[1][3] - '0');
            s_info.utc_sec  = (fields[1][4] - '0') * 10 + (fields[1][5] - '0');
        }
        int fix = atoi(fields[6]);
        s_info.has_fix = fix > 0;
        s_info.satellites = atoi(fields[7]);
        s_info.lat = nmea_coord(fields[2], fields[3], 2);
        s_info.lon = nmea_coord(fields[4], fields[5], 3);
        if (fields[9][0]) {
            s_info.altitude_m = strtof(fields[9], NULL);
        }
        s_info.seen_receiver = true;
        // Every fresh fix refreshes the auto-selected timezone (England
        // -> GMT/BST etc.). time_ctl deduplicates, so calling this on
        // each GGA sentence is cheap.
        if (s_info.has_fix && (s_info.lat != 0.0 || s_info.lon != 0.0)) {
            time_ctl_auto_timezone(s_info.lat, s_info.lon);
        }
    } else if (strncmp(type, "RMC", 3) == 0 && n >= 8) {
        // $GxRMC,time,status,lat,N/S,lon,E/W,speed(knots),...
        if (fields[7][0]) {
            s_info.speed_kmh = strtof(fields[7], NULL) * 1.852f;
        }
        s_info.seen_receiver = true;
    }
}

// ------------------------------------------------------------
// Reader task
// ------------------------------------------------------------
static void gps_reader_task(void *arg)
{
    (void)arg;
    uint8_t byte;
    char line[GPS_LINE_MAX];
    size_t len = 0;

    ESP_LOGI(TAG, "Reader running on UART%d (TX %d / RX %d, %d baud)",
             GPS_UART_NUM, GPS_UART_TX_PIN, GPS_UART_RX_PIN, GPS_UART_BAUD);

    for (;;) {
        int r = uart_read_bytes(GPS_UART_NUM, &byte, 1, pdMS_TO_TICKS(500));
        if (r <= 0) {
            continue;
        }
        if (byte == '\r') {
            continue;
        }
        if (byte == '\n') {
            line[len] = '\0';
            if (len > 0) {
                nmea_parse(line);
            }
            len = 0;
            continue;
        }
        if (len + 1 < sizeof(line)) {
            line[len++] = (char)byte;
        } else {
            len = 0; // overrun: discard the line
        }
    }
}

esp_err_t gps_ctl_init(void)
{
    if (s_task != NULL) {
        return ESP_OK;
    }

    // Power the receiver first: BLDO1 is off at boot, and without it the
    // MIA-M10Q emits nothing (the page used to show only "--").
    board_gnss_rail(true);
    vTaskDelay(pdMS_TO_TICKS(10)); // let the rail and receiver settle

    uart_config_t cfg = {
        .baud_rate = GPS_UART_BAUD,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    esp_err_t err = uart_param_config(GPS_UART_NUM, &cfg);
    if (err != ESP_OK) {
        return err;
    }
    err = uart_set_pin(GPS_UART_NUM, GPS_UART_TX_PIN, GPS_UART_RX_PIN,
                       UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
    if (err != ESP_OK) {
        return err;
    }
    err = uart_driver_install(GPS_UART_NUM, GPS_BUF_SIZE, 0, 0, NULL, 0);
    if (err != ESP_OK) {
        return err;
    }

    if (xTaskCreate(gps_reader_task, "gps_read", 4096, NULL, 4, &s_task) != pdPASS) {
        uart_driver_delete(GPS_UART_NUM);
        s_task = NULL;
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}
