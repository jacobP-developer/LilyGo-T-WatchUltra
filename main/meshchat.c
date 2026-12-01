#include "meshchat.h"

#include "lora_ctl.h"
#include "esp_log.h"
#include "esp_random.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

// ------------------------------------------------------------
// MeshCore-style LoRa chat: broadcast text + ping/pong over the
// SX1262 radio layer (lora_ctl). Radio RX arrives on the LoRa worker
// task; the UI polls a mutex-protected ring buffer, so no LVGL
// locking happens from the radio context.
// ------------------------------------------------------------

static const char *TAG = "MESHCHAT";

// Packet types (MeshCore packet-type convention)
#define MC_PKT_PING 0x02
#define MC_PKT_PONG 0x03
#define MC_PKT_TXT  0x04

#define MC_TTL_FLOOD 0x7F

static char s_name[5];                 // 4-char node id
static char s_lines[MESHCHAT_MAX_LINES][MESHCHAT_MAX_TEXT + 24];
static int  s_head;
static int  s_count;
static SemaphoreHandle_t s_mu;
static uint32_t s_tx_count, s_rx_count;

// ------------------------------------------------------------
// Ring buffer (any task, mutex-protected)
// ------------------------------------------------------------

static void chat_add_line(const char *fmt, ...)
{
    char buf[sizeof(s_lines[0])];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);

    if (s_mu == NULL || xSemaphoreTake(s_mu, pdMS_TO_TICKS(200)) != pdTRUE) {
        return;
    }
    snprintf(s_lines[s_head], sizeof(s_lines[0]), "%s", buf);
    s_head = (s_head + 1) % MESHCHAT_MAX_LINES;
    if (s_count < MESHCHAT_MAX_LINES) {
        s_count++;
    }
    xSemaphoreGive(s_mu);
}

size_t meshchat_recent(char *out, size_t out_len)
{
    if (out == NULL || out_len == 0) {
        return 0;
    }
    out[0] = '\0';
    size_t used = 0;
    if (s_mu == NULL || xSemaphoreTake(s_mu, pdMS_TO_TICKS(200)) != pdTRUE) {
        return 0;
    }
    for (int i = 0; i < s_count; i++) {
        int idx = (s_head - s_count + i + MESHCHAT_MAX_LINES * 2) % MESHCHAT_MAX_LINES;
        int n = snprintf(out + used, out_len - used, "%s\n", s_lines[idx]);
        if (n < 0 || (size_t)n >= out_len - used) {
            break;
        }
        used += (size_t)n;
    }
    xSemaphoreGive(s_mu);
    return used;
}

// ------------------------------------------------------------
// Radio glue
// ------------------------------------------------------------

static esp_err_t mc_send(uint8_t type, const char *dest_name_ignored,
                         const uint8_t *payload, size_t len)
{
    (void)dest_name_ignored;
    uint8_t pkt[8 + MESHCHAT_MAX_TEXT];
    pkt[0] = 0xFF;                 // broadcast destination (flood)
    pkt[1] = MC_TTL_FLOOD;
    pkt[2] = type;
    memcpy(pkt + 3, s_name, 4);    // source node id
    if (len > MESHCHAT_MAX_TEXT) {
        len = MESHCHAT_MAX_TEXT;
    }
    if (len) {
        memcpy(pkt + 7, payload, len);
    }
    esp_err_t err = lora_ctl_send_raw(pkt, 7 + len);
    if (err == ESP_OK) {
        s_tx_count++;
    }
    return err;
}

// Runs on the LoRa worker task.
static void mc_on_rx(const uint8_t *data, size_t len, int8_t rssi, float snr)
{
    if (len < 7) {
        return;
    }
    uint8_t type = data[2];
    char src[5];
    memcpy(src, data + 3, 4);
    src[4] = '\0';
    if (memcmp(src, s_name, 4) == 0) {
        return; // our own echo
    }

    const char *text = (const char *)(data + 7);
    size_t text_len = len - 7;

    switch (type) {
    case MC_PKT_TXT: {
        char msg[MESHCHAT_MAX_TEXT + 1];
        size_t n = text_len < MESHCHAT_MAX_TEXT ? text_len : MESHCHAT_MAX_TEXT;
        memcpy(msg, text, n);
        msg[n] = '\0';
        chat_add_line("%s: %s", src, msg);
        s_rx_count++;
        ESP_LOGI(TAG, "TXT from %s: %s (%d dBm)", src, msg, rssi);
        break;
    }
    case MC_PKT_PING:
        // Auto-reply with a pong (echo the ping payload so the sender
        // can match it; empty ping payload is fine too).
        chat_add_line("%s ping (%d dBm)", src, rssi);
        s_rx_count++;
        mc_send(MC_PKT_PONG, src, (const uint8_t *)text, text_len);
        break;
    case MC_PKT_PONG: {
        char msg[24] = { 0 };
        size_t n = text_len < sizeof(msg) - 1 ? text_len : sizeof(msg) - 1;
        memcpy(msg, text, n);
        chat_add_line("pong %s <- %s (%d dBm, %.0f dB)", src, msg, rssi, (double)snr);
        s_rx_count++;
        break;
    }
    default:
        break;
    }
}

// ------------------------------------------------------------
// Public API
// ------------------------------------------------------------

void meshchat_init(void)
{
    // Random 4-char alphanumeric node id, per boot (MeshCore names).
    static const char alphabet[] = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";
    uint32_t r = esp_random();
    for (int i = 0; i < 4; i++) {
        s_name[i] = alphabet[(r >> (i * 5)) & 31];
    }
    s_name[4] = '\0';

    if (s_mu == NULL) {
        s_mu = xSemaphoreCreateMutex();
    }
    lora_ctl_set_rx_cb(mc_on_rx);
    chat_add_line("Mesh chat ready - id %s", s_name);
    ESP_LOGI(TAG, "ready (id %s, 868.1 MHz SF7 BW125)", s_name);
}

const char *meshchat_name(void)
{
    return s_name;
}

esp_err_t meshchat_send_text(const char *text)
{
    if (text == NULL || text[0] == '\0') {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t err = mc_send(MC_PKT_TXT, NULL, (const uint8_t *)text,
                            strlen(text));
    if (err == ESP_OK) {
        chat_add_line("%s: %s", s_name, text);
    }
    return err;
}

esp_err_t meshchat_ping(void)
{
    const char *t = "ping";
    esp_err_t err = mc_send(MC_PKT_PING, NULL, (const uint8_t *)t, strlen(t));
    if (err == ESP_OK) {
        chat_add_line("%s: ping sent...", s_name);
    }
    return err;
}

uint32_t meshchat_tx_count(void) { return s_tx_count; }
uint32_t meshchat_rx_count(void) { return s_rx_count; }
