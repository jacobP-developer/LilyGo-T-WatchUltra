#include "hnd_export.h"
#include "wifi_tools.h"
#include "ui_unlocked.h"

#include "esp_heap_caps.h"
#include <string.h>
#include <stdio.h>
#include <time.h>

// ------------------------------------------------------------
// Handshake relay store. A completed capture (M1+M2 or M2+M3) is
// snapshotted by the wifi_tools worker into a pcap buffer in PSRAM
// and kept in a small ring (oldest dropped first). The Admin web
// console lists the ring under "Handshakes" and serves each entry
// as a downloadable pcap. Replaces the old Telegram upload path:
// no internet, no TLS, no extra tasks - a capture relay is a few
// memcpys on the capture worker.
// ------------------------------------------------------------

// pcap size for two capped EAPOL frames:
// 24 (file hdr) + 2 * (16 record hdr + 8 radiotap + 264 frame).
#define HND_PCAP_CAP   640
#define HND_STORE_MAX  8

typedef struct {
    char    ssid[33];
    char    client[18];
    char    pair[8];
    time_t  ts;
    uint8_t *pcap;      // SPIRAM
    size_t  len;
} hnd_entry_t;

static hnd_entry_t s_store[HND_STORE_MAX];
static int s_count; // entries [0..s_count), index 0 = newest

int hnd_store_count(void) { return s_count; }

bool hnd_store_get(int idx, hnd_store_rec_t *rec)
{
    if (rec == NULL || idx < 0 || idx >= s_count) {
        return false;
    }
    hnd_entry_t *e = &s_store[idx];
    rec->ssid = e->ssid;
    rec->client = e->client;
    rec->pair = e->pair;
    rec->ts = e->ts;
    rec->pcap = e->pcap;
    rec->len = e->len;
    return true;
}

static void store_add(const char *ssid, const char *client, const char *pair)
{
    uint8_t *pcap = heap_caps_malloc(HND_PCAP_CAP, MALLOC_CAP_SPIRAM);
    if (pcap == NULL) {
        ui_log_append("Handshake: relay store out of memory");
        return;
    }
    size_t len = wifi_tools_hnd_pcap(pcap, HND_PCAP_CAP);
    if (len == 0) {
        heap_caps_free(pcap);
        return;
    }
    if (s_count >= HND_STORE_MAX) {
        // Drop the oldest entry (the tail of the ring).
        heap_caps_free(s_store[s_count - 1].pcap);
        s_count--;
    }
    hnd_entry_t *e = &s_store[0];
    memmove(&s_store[1], &s_store[0], sizeof(hnd_entry_t) * (size_t)s_count);
    snprintf(e->ssid, sizeof(e->ssid), "%.32s", ssid ? ssid : "");
    snprintf(e->client, sizeof(e->client), "%s", client ? client : "");
    snprintf(e->pair, sizeof(e->pair), "%s", pair ? pair : "");
    e->ts = time(NULL);
    e->pcap = pcap;
    e->len = len;
    s_count++;
    ui_log_append("Handshake: relayed to Admin console (%d stored)", s_count);
}

// Runs on the wifi_tools capture worker, right after the pair snapshot.
static void on_captured(const char *ssid, const char *client, const char *pair)
{
    store_add(ssid, client, pair);
}

void hnd_export_init(void)
{
    wifi_tools_hnd_set_capture_cb(on_captured);
}

esp_err_t hnd_export_send(void)
{
    if (wifi_tools_hnd_active()) {
        ui_log_append("Handshake: capture still running - let it finish first");
        return ESP_ERR_INVALID_STATE;
    }
    if (!wifi_tools_hnd_captured()) {
        ui_log_append("Handshake: no handshake captured yet");
        return ESP_ERR_INVALID_STATE;
    }
    char ssid[33];
    char client[18];
    wifi_tools_hnd_ssid(ssid);
    wifi_tools_hnd_client(client);
    store_add(ssid, client, wifi_tools_hnd_pair());
    return ESP_OK;
}
