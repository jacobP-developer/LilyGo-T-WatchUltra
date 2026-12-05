#include "admin_ctl.h"

#include "board_init.h"
#include "ble_spam.h"
#include "esp_timer.h"
#include "hnd_export.h"
#include "lock_ctl.h"
#include "lora_ctl.h"
#include "network_ctl.h"
#include "opsec.h"
#include "power_ctl.h"
#include "step_ctl.h"
#include "ui_unlocked.h"
#include "usb_ctl.h"

#include "esp_http_server.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "lwip/sockets.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <time.h>

#define ADM_TAG "ADMIN"

#define AP_SSID       "M4NT1S"
#define AP_PASS       "M4NT1S-admin"
#define AP_IP         "192.168.4.1"
#define DNS_PORT      53
// Console root page scratch size (the rendered page is ~1.9 KB).
#define ROOT_PAGE_BUF_SIZE 2560

// ------------------------------------------------------------
// State
// ------------------------------------------------------------

typedef enum {
    ADM_CMD_START,
    ADM_CMD_STOP,
    ADM_CMD_ROTATE,
} adm_cmd_t;

static QueueHandle_t s_cmd_queue;
static volatile bool s_active;      // AP + servers up
static volatile bool s_worker_busy; // start/stop in progress
static const char s_password[] = AP_PASS; // hidden WPA2 network, fixed creds
static httpd_handle_t s_httpd;
static char *s_page_buf;   // PSRAM scratch for the console root page
static volatile bool s_dns_running;
static TaskHandle_t s_dns_task;
static bool s_autosleep_was_enabled; // restored on AP stop

bool admin_ctl_is_active(void) { return s_active; }
const char *admin_ctl_ssid(void) { return AP_SSID; }
const char *admin_ctl_password(void) { return s_active ? s_password : ""; }

int admin_ctl_station_count(void)
{
    if (!s_active) {
        return -1;
    }
    wifi_sta_list_t list;
    if (esp_wifi_ap_get_sta_list(&list) != ESP_OK) {
        return -1;
    }
    return (int)list.num;
}

// Captive-portal DNS: answer EVERY query with 192.168.4.1.
// Single-question queries only (all OS captive probes are).
//
// Blocking with a 1 s receive timeout (SO_RCVTIMEO, always available in
// the IDF lwIP port). Never use O_NONBLOCK here: it makes recvfrom
// return immediately and a retry loop without a yield spins the CPU at
// task priority and starves IDLE1, which the task watchdog treats as a
// lockup and reboots the watch (seen in the field).
// ------------------------------------------------------------

static void dns_responder_task(void *arg)
{
    (void)arg;
    int sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock < 0) {
        ESP_LOGE(ADM_TAG, "dns socket failed");
        s_dns_task = NULL;
        vTaskDelete(NULL);
        return;
    }
    struct sockaddr_in addr = {
        .sin_family = AF_INET,
        .sin_port = htons(DNS_PORT),
        .sin_addr.s_addr = htonl(INADDR_ANY),
    };
    if (bind(sock, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        ESP_LOGE(ADM_TAG, "dns bind failed");
        close(sock);
        s_dns_task = NULL;
        vTaskDelete(NULL);
        return;
    }

    struct timeval tv = { .tv_sec = 1, .tv_usec = 0 };
    if (setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv)) != 0) {
        // Should not happen (SO_RCVTIMEO is compiled into the IDF lwIP
        // port). If it ever did, recvfrom would block until a packet
        // arrives: the task still yields (no watchdog risk), and
        // captive-probe traffic guarantees the stop flag is seen soon.
        ESP_LOGW(ADM_TAG, "SO_RCVTIMEO unavailable - blocking mode");
    }

    uint8_t req[256], resp[272];
    while (s_dns_running) {
        struct sockaddr_in from;
        socklen_t fromlen = sizeof(from);
        int n = recvfrom(sock, req, sizeof(req), 0,
                         (struct sockaddr *)&from, &fromlen);
        if (n <= 0) {
            // Timeout (or transient error): yield so IDLE and the stop
            // request always get CPU time, then listen again.
            vTaskDelay(pdMS_TO_TICKS(20));
            continue;
        }
        if (n < 12 || (req[2] & 0x80)) {
            continue; // short, or already a response
        }
        // Echo header + question, set QR=1, RA=1, add one A record
        // (name pointer 0xC00C) with our AP IP.
        if (n > 200) {
            continue;
        }
        memcpy(resp, req, n);
        resp[2] = 0x81; // QR=1, RD=1 (copied from query anyway)
        resp[3] = 0x80; // RA=1, RCODE=0
        resp[6] = 0; resp[7] = 1; // ANCOUNT = 1
        int o = n;
        resp[o++] = 0xC0; resp[o++] = 0x0C;
        resp[o++] = 0; resp[o++] = 1;            // type A
        resp[o++] = 0; resp[o++] = 1;            // class IN
        resp[o++] = 0; resp[o++] = 0; resp[o++] = 0; resp[o++] = 10; // TTL
        resp[o++] = 0; resp[o++] = 4;            // rdlength
        resp[o++] = 192; resp[o++] = 168; resp[o++] = 4; resp[o++] = 1;
        sendto(sock, resp, o, 0, (struct sockaddr *)&from, fromlen);
    }
    close(sock);
    s_dns_task = NULL;
    vTaskDelete(NULL);
}

// ------------------------------------------------------------
// HTTP: small HTML helpers
// ------------------------------------------------------------

#define HTML_HEAD "<!DOCTYPE html><html><head><meta charset='utf-8'>" \
    "<meta name='viewport' content='width=device-width,initial-scale=1'>" \
    "<title>M4NT1S Admin</title><style>" \
    "body{background:#000;color:#ddd;font-family:sans-serif;margin:0;padding:16px}" \
    "h1{font-size:1.2em;color:#fff}h2{font-size:1em;color:#9cf;margin:18px 0 6px}" \
    "button{display:block;width:100%%;margin:6px 0;padding:16px;font-size:1.05em;" \
    "border:0;border-radius:10px;background:#333;color:#fff}" \
    "button.warn{background:#8a2222}button.go{background:#1f7a33}" \
    "small{color:#888}code{color:#fc0}" \
    "</style></head><body>"

static esp_err_t send_html(httpd_req_t *req, const char *body)
{
    httpd_resp_set_type(req, "text/html");
    return httpd_resp_send(req, body, HTTPD_RESP_USE_STRLEN);
}

static esp_err_t send_json(httpd_req_t *req, const char *json)
{
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_send(req, json, HTTPD_RESP_USE_STRLEN);
}

static void drain_body(httpd_req_t *req)
{
    char tmp[64];
    int rem = req->content_len;
    while (rem > 0) {
        int r = httpd_req_recv(req, tmp, rem > (int)sizeof(tmp) ? (int)sizeof(tmp) : rem);
        if (r <= 0) {
            break;
        }
        rem -= r;
    }
}

static bool query_has_confirm(httpd_req_t *req)
{
    char query[32] = { 0 };
    char val[8] = { 0 };
    if (httpd_req_get_url_query_str(req, query, sizeof(query)) != ESP_OK) {
        return false;
    }
    return httpd_query_key_value(query, "confirm", val, sizeof(val)) == ESP_OK
           && strcmp(val, "1") == 0;
}

// Two-step confirmation page: the first click renders this, the button
// on it re-posts the same endpoint with ?confirm=1.
static esp_err_t confirm_page(httpd_req_t *req, const char *title,
                              const char *msg, const char *action,
                              const char *btn)
{
    drain_body(req);
    char body[1024];
    snprintf(body, sizeof(body),
             HTML_HEAD
             "<h1>%s</h1><p>%s</p>"
             "<form method='POST' action='%s?confirm=1'>"
             "<button class='warn'>%s</button></form>"
             "<form method='GET' action='/'><button>Cancel</button></form>"
             "</body></html>",
             title, msg, action, btn);
    return send_html(req, body);
}

// Fire-and-forget action: flush the response first, give the TCP stack
// a moment, then run the command (which often kills the radio / device).
static esp_err_t ack_then_run(httpd_req_t *req, const char *msg,
                              void (*fn)(void), int delay_ms)
{
    drain_body(req);
    char body[1024];
    snprintf(body, sizeof(body), HTML_HEAD "<h1>Admin</h1><p>%s</p>"
             "<form method='GET' action='/'><button>&lt; Back</button></form>"
             "</body></html>", msg);
    esp_err_t err = send_html(req, body);
    if (delay_ms > 0) {
        vTaskDelay(pdMS_TO_TICKS(delay_ms));
    }
    if (fn) {
        fn();
    }
    return err;
}

// ------------------------------------------------------------
// Status JSON
// ------------------------------------------------------------

static void status_json(char *out, size_t len)
{
    board_battery_info_t batt = { 0 };
    board_battery_get(&batt);
    lora_status_t lora = { 0 };
    bool lora_ok = lora_ctl_get_status(&lora);
    snprintf(out, len,
             "{\"ap\":%d,\"ssid\":\"%s\",\"stations\":%d,"
             "\"batt\":%d,\"charging\":%d,\"usb_pwr\":%d,"
             "\"mac\":\"%s\",\"wifi\":%d,\"ble\":%d,\"lora\":%d,"
             "\"usb\":%d,\"steps\":%lu,\"up\":%lld,\"bright\":%d}",
             s_active ? 1 : 0, AP_SSID, admin_ctl_station_count(),
             batt.valid ? (int)batt.percent : -1, batt.charging ? 1 : 0,
             batt.usb_connected ? 1 : 0,
             opsec_mac_string(),
             network_wifi_is_active() ? 1 : 0,
             network_ble_is_active() ? 1 : 0,
             (lora_ok && lora.ready) ? 1 : 0,
             usb_ctl_is_disabled() ? 1 : 0,
             (unsigned long)step_ctl_today(),
             (long long)(esp_timer_get_time() / 1000000LL),
             (int)power_get_brightness());
}

static esp_err_t h_status(httpd_req_t *req)
{

    char json[384];
    status_json(json, sizeof(json));
    return send_json(req, json);
}

// ------------------------------------------------------------
// Command endpoints
// ------------------------------------------------------------

static void run_soft_shutdown(void) { power_shutdown(true); }
static void run_cold_shutdown(void) { power_shutdown(false); }
static void run_panic_wipe(void) { opsec_panic_wipe(); }
static void run_usb_disable(void) { usb_ctl_disable(); }
static void run_usb_enable(void) { usb_ctl_enable(); }
static void run_usb_toggle(void) { usb_ctl_toggle(); }
static void run_wifi_off(void) { network_wifi_stop(); }
static void run_ble_off(void) { network_ble_stop(); }
static void run_blespam_stop(void)
{
    if (ble_spam_is_running()) {
        ble_spam_stop();
        ble_spam_release_radio();
    }
}
static void run_lock_device(void)
{
    lock_rtc_t *rtc = lock_ctl_rtc();
    rtc->unlock_req = 0; // next boot starts the locked watch UI
    esp_restart();
}
static void run_screen_off(void) { power_set_brightness(0); }
static void run_screen_on(void) { power_set_brightness(60); }

static esp_err_t h_rotate_mac(httpd_req_t *req)
{

    drain_body(req);
    char body[1024];
    snprintf(body, sizeof(body), HTML_HEAD "<h1>Admin</h1><p>%s</p>"
             "<form method='GET' action='/'><button>&lt; Back</button></form>"
             "</body></html>",
             "MAC rotated. All radios dropped - the Admin AP is coming "
             "back up with the same password; reconnect and reload.");
    esp_err_t err = send_html(req, body);
    // Let the response drain, then hand the whole rotation to the admin
    // worker: the radio must never be torn down from the httpd task, and
    // the HTTP server must be stopped before the driver is released
    // (httpd_stop from inside an httpd handler would deadlock).
    vTaskDelay(pdMS_TO_TICKS(800));
    if (s_cmd_queue) {
        int cmd = ADM_CMD_ROTATE;
        xQueueSend(s_cmd_queue, &cmd, 0);
    }
    return err;
}

static esp_err_t h_shutdown(httpd_req_t *req)
{

    return ack_then_run(req, "Soft shutdown initiated. Hold BOOT ~1 s to wake.",
                        run_soft_shutdown, 400);
}

static esp_err_t h_cold_shutdown(httpd_req_t *req)
{

    if (!query_has_confirm(req)) {
        return confirm_page(req, "COLD SHUTDOWN",
                            "The battery will be DISCONNECTED (BATFET open). "
                            "The watch is unrecoverable until USB power is "
                            "reconnected. Are you sure?",
                            "/api/power/cold-shutdown",
                            "CONFIRM - POWER OFF NOW");
    }
    return ack_then_run(req, "Cold shutdown: battery disconnected.",
                        run_cold_shutdown, 600);
}

static esp_err_t h_panic_wipe(httpd_req_t *req)
{

    if (!query_has_confirm(req)) {
        return confirm_page(req, "PANIC WIPE",
                            "The ENTIRE NVS partition will be erased "
                            "(Wi-Fi credentials, settings, stored keys) and "
                            "the watch reboots. There is no undo.",
                            "/api/security/panic-wipe",
                            "CONFIRM - ERASE EVERYTHING");
    }
    return ack_then_run(req, "Panic wipe: NVS erased, rebooting...",
                        run_panic_wipe, 600);
}

static esp_err_t h_usb_disable(httpd_req_t *req)
{

    if (!query_has_confirm(req)) {
        return confirm_page(req, "DISABLE USB",
                            "The USB data pins will be detached - the watch "
                            "becomes invisible to any USB host (data only; "
                            "charging still works). The serial console dies. "
                            "State persists across reboots; reversible here "
                            "via 'Enable USB' or by erasing NVS.",
                            "/api/security/usb-disable",
                            "CONFIRM - DISABLE USB");
    }
    return ack_then_run(req, "USB data pins detached (charging unaffected).",
                        run_usb_disable, 800);
}

static esp_err_t h_usb_enable(httpd_req_t *req)
{

    return ack_then_run(req, "USB data pins restored.",
                        run_usb_enable, 300);
}

// One state-aware toggle: green while the port is live, red while
// detached. Disabling persists across reboots AND cold boots (NVS);
// only the toggle here, the watch Admin page, or a panic wipe (NVS
// erase) brings it back.
static esp_err_t h_usb_toggle(httpd_req_t *req)
{

    return ack_then_run(req,
                        usb_ctl_is_disabled()
                            ? "USB data pins restored."
                            : "USB data pins detached - the state persists "
                              "across reboots and cold boots.",
                        run_usb_toggle, 500);
}

static esp_err_t h_wifi_off(httpd_req_t *req)
{

    return ack_then_run(req,
                        "Wi-Fi stopped. NOTE: the Admin AP was on the same "
                        "radio and is now down - reconnect by toggling the "
                        "Admin switch on the watch.",
                        run_wifi_off, 600);
}

static esp_err_t h_ble_off(httpd_req_t *req)
{

    return ack_then_run(req, "BLE stopped.", run_ble_off, 300);
}

static esp_err_t h_blespam(httpd_req_t *req)
{

    return ack_then_run(req, "BLE spam stopped.", run_blespam_stop, 300);
}

static esp_err_t h_lock(httpd_req_t *req)
{

    if (!query_has_confirm(req)) {
        return confirm_page(req, "LOCK DEVICE",
                            "The watch reboots into the LOCKED watch UI "
                            "(unlock requires the button combo + PIN).",
                            "/api/device/lock",
                            "CONFIRM - LOCK & REBOOT");
    }
    return ack_then_run(req, "Locking: rebooting into locked UI...",
                        run_lock_device, 600);
}

static esp_err_t h_screen_off(httpd_req_t *req)
{

    return ack_then_run(req, "Screen off (wake: tap the watch or press a "
                             "button to restore).", run_screen_off, 200);
}

static esp_err_t h_screen_on(httpd_req_t *req)
{

    return ack_then_run(req, "Screen on.", run_screen_on, 200);
}

// ------------------------------------------------------------
// Logs relay (GET only - pure reads, no side effects).
// ------------------------------------------------------------

// The watch's Logs console (the page below home) rendered as a web
// page. Streamed line by line: the console buffer is up to 8 KB and
// must not be copied onto the server stack or into one big response
// buffer.
static esp_err_t h_logs(httpd_req_t *req)
{

    httpd_resp_set_type(req, "text/html");
    static const char head[] = HTML_HEAD
        "<h1>Watch Logs</h1>"
        "<pre style='white-space:pre-wrap;color:#9f9;font-size:0.85em'>";
    httpd_resp_send_chunk(req, head, sizeof(head) - 1);

    const char *log = ui_log_get();
    if (log[0] == '\0') {
        httpd_resp_send_chunk(req, "(log empty)", 11);
    }
    char line[200];
    const char *p = log;
    while (*p) {
        const char *nl = strchr(p, '\n');
        size_t n = nl ? (size_t)(nl - p) : strlen(p);
        if (n > sizeof(line) - 8) {
            n = sizeof(line) - 8; // console lines are <= 159 chars anyway
        }
        int o = 0;
        for (size_t i = 0; i < n; i++) {
            char c = p[i];
            if (c == '<') {
                o += snprintf(line + o, sizeof(line) - o, "&lt;");
            } else if (c == '>') {
                o += snprintf(line + o, sizeof(line) - o, "&gt;");
            } else if (c == '&') {
                o += snprintf(line + o, sizeof(line) - o, "&amp;");
            } else {
                line[o++] = c;
            }
        }
        line[o] = '\0';
        httpd_resp_send_chunk(req, line, (size_t)o);
        httpd_resp_send_chunk(req, "\n", 1);
        p += nl ? (size_t)(nl - p) + 1 : n;
    }
    static const char tail[] = "</pre>"
        "<form method='GET' action='/'><button>&lt; Back</button></form>"
        "</body></html>";
    httpd_resp_send_chunk(req, tail, sizeof(tail) - 1);
    httpd_resp_send_chunk(req, NULL, 0);
    return ESP_OK;
}

// Captured 4-way handshakes - the store hnd_export feeds on every
// completed capture, separate from the Watch Logs text.
static esp_err_t h_handshakes(httpd_req_t *req)
{

    char body[2048];
    size_t off = (size_t)snprintf(body, sizeof(body), HTML_HEAD
                                  "<h1>Handshakes</h1>");
    int n = hnd_store_count();
    if (n == 0) {
        off += (size_t)snprintf(body + off, sizeof(body) - off,
            "<p>No handshakes stored yet. Every completed capture on the "
            "watch lands here automatically.</p>");
    }
    for (int i = 0; i < n && off < sizeof(body) - 256; i++) {
        hnd_store_rec_t rec;
        if (!hnd_store_get(i, &rec)) {
            break;
        }
        char tstr[24] = "clock not set";
        if (rec.ts > 0) {
            struct tm tm;
            localtime_r(&rec.ts, &tm);
            strftime(tstr, sizeof(tstr), "%d %b %H:%M:%S", &tm);
        }
        off += (size_t)snprintf(body + off, sizeof(body) - off,
            "<p style='margin:12px 0'>#%d <b>%.20s</b><br>"
            "client %s - %s - %u B - %s"
            "<form method='GET' action='/api/hnd/pcap'>"
            "<input type='hidden' name='i' value='%d'>"
            "<button>Download pcap</button></form></p>",
            i + 1, rec.ssid[0] ? rec.ssid : "(hidden)", rec.client,
            rec.pair, (unsigned)rec.len, tstr, i);
    }
    off += (size_t)snprintf(body + off, sizeof(body) - off,
        "<form method='GET' action='/'><button>&lt; Back</button></form>"
        "</body></html>");
    return send_html(req, body);
}

static esp_err_t h_hnd_pcap(httpd_req_t *req)
{

    char query[16] = { 0 };
    char val[8] = { 0 };
    int idx = 0;
    if (httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK &&
        httpd_query_key_value(query, "i", val, sizeof(val)) == ESP_OK) {
        idx = atoi(val);
    }
    hnd_store_rec_t rec;
    if (!hnd_store_get(idx, &rec) || rec.len == 0 || rec.pcap == NULL) {
        httpd_resp_set_status(req, "404 Not Found");
        return httpd_resp_send(req, "no such handshake",
                               HTTPD_RESP_USE_STRLEN);
    }
    httpd_resp_set_type(req, "application/octet-stream");
    char disp[48];
    snprintf(disp, sizeof(disp), "attachment; filename=handshake-%d.pcap", idx);
    httpd_resp_set_hdr(req, "Content-Disposition", disp);
    return httpd_resp_send(req, (const char *)rec.pcap, (ssize_t)rec.len);
}

// Captive portal: any unmatched GET (OS connectivity probes, random
// hostnames) redirects to the console root.
static esp_err_t h_redirect(httpd_req_t *req)
{
    httpd_resp_set_status(req, "302 Found");
    httpd_resp_set_hdr(req, "Location", "http://" AP_IP "/");
    httpd_resp_send(req, NULL, 0);
    return ESP_OK;
}

// Console root page.
static esp_err_t h_root(httpd_req_t *req)
{

    char batt_line[96];
    board_battery_info_t batt = { 0 };
    board_battery_get(&batt);
    if (batt.valid) {
        snprintf(batt_line, sizeof(batt_line),
                 "Battery %d%%%s | MAC %s", (int)batt.percent,
                 batt.charging ? " (charging)" : "", opsec_mac_string());
    } else {
        snprintf(batt_line, sizeof(batt_line), "Battery n/a | MAC %s",
                 opsec_mac_string());
    }

    // ~1.9 KB rendered page, built in a PSRAM scratch buffer allocated in
    // servers_start(). On the httpd stack it forced an 8 KB server stack -
    // internal RAM that the Wi-Fi driver and the LCD flush bounce path
    // compete for.
    char *body = s_page_buf;
    if (body == NULL) {
        return send_html(req, HTML_HEAD
                         "<h1>M4NT1S Admin</h1><p>Out of memory.</p>"
                         "</body></html>");
    }
    snprintf(body, ROOT_PAGE_BUF_SIZE,
        HTML_HEAD
        "<h1>M4NT1S Admin</h1><small>%s</small>"
        "<h2>Power states</h2>"
        "<form method='POST' action='/api/power/shutdown'>"
        "<button>Shutdown</button></form>"
        "<form method='POST' action='/api/power/cold-shutdown'>"
        "<button class='warn'>Cold shutdown (cut battery)</button></form>"
        "<h2>Security</h2>"
        "<form method='POST' action='/api/security/rotate-mac'>"
        "<button>Rotate MAC (AP restarts)</button></form>"
        "<form method='POST' action='/api/security/usb-toggle'>"
        "<button class='%s'>%s</button></form>"
        "<form method='POST' action='/api/security/panic-wipe'>"
        "<button class='warn'>PANIC WIPE (erase NVS)</button></form>"
        "<h2>Logs</h2>"
        "<form method='GET' action='/logs'>"
        "<button>Watch Logs</button></form>"
        "<form method='GET' action='/handshakes'>"
        "<button>Handshakes</button></form>"
        "<h2>Radios</h2>"
        "<form method='POST' action='/api/radios/wifi-off'>"
        "<button>Wi-Fi off (stops Admin AP)</button></form>"
        "<form method='POST' action='/api/radios/ble-off'>"
        "<button>BLE off</button></form>"
        "<form method='POST' action='/api/radios/ble-spam-stop'>"
        "<button>Stop BLE spam</button></form>"
        "<h2>Display</h2>"
        "<form method='POST' action='/api/display/screen-off'>"
        "<button>Screen off</button></form>"
        "<form method='POST' action='/api/display/screen-on'>"
        "<button>Screen on</button></form>"
        "<h2>Device</h2>"
        "<form method='POST' action='/api/device/lock'>"
        "<button class='warn'>Lock (reboot to locked UI)</button></form>"
        "<p><small>Console at " AP_IP " - destructive actions ask twice."
        "</small></p></body></html>",
        batt_line,
        usb_ctl_is_disabled() ? "go" : "warn",
        usb_ctl_is_disabled()
            ? "USB: DISABLED - tap to enable"
            : "USB: ACTIVE - tap to disable");
    return send_html(req, body);
}

static const httpd_uri_t s_uris[] = {
    { "/",      HTTP_GET,  h_root,          NULL },
    { "/api/status", HTTP_GET, h_status,    NULL },
    { "/api/power/shutdown",    HTTP_POST, h_shutdown,    NULL },
    { "/api/power/cold-shutdown", HTTP_POST, h_cold_shutdown, NULL },
    { "/api/security/rotate-mac", HTTP_POST, h_rotate_mac,  NULL },
    { "/api/security/panic-wipe", HTTP_POST, h_panic_wipe,  NULL },
    { "/api/security/usb-disable", HTTP_POST, h_usb_disable, NULL },
    { "/api/security/usb-enable",  HTTP_POST, h_usb_enable,  NULL },
    { "/api/security/usb-toggle",  HTTP_POST, h_usb_toggle,  NULL },
    { "/api/radios/wifi-off",     HTTP_POST, h_wifi_off,    NULL },
    { "/api/radios/ble-off",      HTTP_POST, h_ble_off,     NULL },
    { "/api/radios/ble-spam-stop", HTTP_POST, h_blespam,    NULL },
    { "/api/device/lock",         HTTP_POST, h_lock,        NULL },
    { "/api/display/screen-off",  HTTP_POST, h_screen_off,  NULL },
    { "/api/display/screen-on",   HTTP_POST, h_screen_on,   NULL },
    { "/logs",         HTTP_GET,  h_logs,          NULL },
    { "/handshakes",   HTTP_GET,  h_handshakes,    NULL },
    { "/api/hnd/pcap", HTTP_GET,  h_hnd_pcap,      NULL },
    // Registered LAST so the exact endpoints above win.
    { "/*",     HTTP_GET,  h_redirect,      NULL },
};

// ------------------------------------------------------------
// Start / stop (worker context)
// ------------------------------------------------------------

// Captive DNS + HTTP server. The AP must already be up.
static void servers_start(void)
{
    // Captive-portal DNS. 2 KB stack: socket calls and 272 B of buffers.
    s_dns_running = true;
    if (xTaskCreate(dns_responder_task, "adm_dns", 2048, NULL, 5, &s_dns_task)
        != pdPASS) {
        s_dns_running = false;
    }

    // 5 KB stack: the confirm/ack page builders snprintf into ~1 KB stack
    // buffers, which overflowed the 4 KB default and crashed the server
    // task with LoadProhibited on the first console page load. The big
    // root-page buffer lives in PSRAM (s_page_buf).
    // Wildcard matching is what makes the captive portal work: the
    // default matcher is exact-string, so the OS connectivity probes
    // (/generate_204, /hotspot-detect.html, ...) would 404 instead of
    // being redirected by the "/*" handler.
    // max_open_sockets 5: captive-probe storms open several sessions at
    // once; each open socket pins lwIP buffers in internal RAM.
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.stack_size = 5120;
    cfg.max_open_sockets = 5;
    cfg.max_uri_handlers = 20;
    cfg.lru_purge_enable = true;
    cfg.uri_match_fn = httpd_uri_match_wildcard;
    s_page_buf = heap_caps_malloc(ROOT_PAGE_BUF_SIZE, MALLOC_CAP_SPIRAM);
    esp_err_t err = httpd_start(&s_httpd, &cfg);
    if (err == ESP_OK) {
        for (size_t i = 0; i < sizeof(s_uris) / sizeof(s_uris[0]); i++) {
            if (httpd_register_uri_handler(s_httpd, &s_uris[i]) != ESP_OK) {
                ESP_LOGE(ADM_TAG, "register %s failed", s_uris[i].uri);
            }
        }
        s_active = true;
        ui_log_append("Admin: hidden AP up - %s / %s", AP_SSID, s_password);
    } else {
        ESP_LOGE(ADM_TAG, "httpd_start failed: %s", esp_err_to_name(err));
        ui_log_append("Admin: HTTP start failed");
        s_dns_running = false;
        if (s_page_buf) {
            heap_caps_free(s_page_buf);
            s_page_buf = NULL;
        }
    }
}

// Servers only - the AP stays up. NEVER call from the httpd task:
// httpd_stop joins the server task and would deadlock.
static void servers_stop(void)
{
    if (s_httpd) {
        httpd_stop(s_httpd);
        s_httpd = NULL;
    }
    if (s_dns_running) {
        s_dns_running = false;
        // the responder exits on its 1 s recv timeout
    }
    s_active = false;
    if (s_page_buf) {
        heap_caps_free(s_page_buf);
        s_page_buf = NULL;
    }
}

static void ap_start(void)
{
    if (s_active) {
        return;
    }

    // The auto-sleep monitor light-sleeps the whole chip and drops all
    // radios - keep the console session alive while the AP is up, and
    // restore the user's setting on stop.
    s_autosleep_was_enabled = power_ctl_autosleep_is_enabled();
    power_ctl_autosleep_set_enabled(false);

    esp_err_t err = network_ap_start(AP_SSID, s_password);
    if (err != ESP_OK) {
        power_ctl_autosleep_set_enabled(s_autosleep_was_enabled);
        ui_log_append("Admin: AP start failed (%s)", esp_err_to_name(err));
        return;
    }

    servers_start();
}

static void ap_stop(void)
{
    if (!s_active && s_httpd == NULL) {
        return;
    }
    servers_stop();
    network_ap_stop();
    power_ctl_autosleep_set_enabled(s_autosleep_was_enabled);
    ui_log_append("Admin: AP down");
}

static void admin_worker_task(void *arg)
{
    (void)arg;
    int cmd;
    for (;;) {
        if (xQueueReceive(s_cmd_queue, &cmd, portMAX_DELAY) == pdTRUE) {
            s_worker_busy = true;
            if (cmd == ADM_CMD_START) {
                ap_start();
            } else if (cmd == ADM_CMD_STOP) {
                ap_stop();
            } else if (cmd == ADM_CMD_ROTATE) {
                // The HTTP server must be fully stopped before the Wi-Fi
                // driver is released: it keeps sockets on the AP netif,
                // and a live server across a driver de-init crashed lwIP
                // (pbuf_free on a dangling pbuf, seen in the field).
                // The AP comes back up with the SAME password so the
                // operator can reconnect without re-pairing.
                servers_stop();
                opsec_rotate_now();
                vTaskDelay(pdMS_TO_TICKS(200));
                if (network_ap_start(AP_SSID, s_password) == ESP_OK) {
                    servers_start();
                } else {
                    power_ctl_autosleep_set_enabled(s_autosleep_was_enabled);
                    ui_log_append("Admin: AP restart after rotate FAILED");
                }
            }
            s_worker_busy = false;
        }
    }
}

void admin_ctl_init(void)
{
    if (s_cmd_queue) {
        return;
    }
    s_cmd_queue = xQueueCreate(2, sizeof(int));
    if (s_cmd_queue == NULL) {
        return;
    }
    if (xTaskCreate(admin_worker_task, "admin_ctl", 4096, NULL, 5, NULL)
        != pdPASS) {
        vQueueDelete(s_cmd_queue);
        s_cmd_queue = NULL;
    }
}

void admin_ctl_toggle(void)
{
    if (s_cmd_queue == NULL || s_worker_busy) {
        return;
    }
    int cmd = s_active ? ADM_CMD_STOP : ADM_CMD_START;
    xQueueSend(s_cmd_queue, &cmd, 0);
}
