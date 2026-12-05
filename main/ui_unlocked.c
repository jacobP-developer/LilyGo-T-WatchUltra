#include "ui_unlocked.h"
#include "board_config.h"
#include "board_init.h"
#include "network_ctl.h"
#include "ui_pages.h"
#include "assets/wallpaper_unlocked.h"

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_lvgl_port.h"
#include "lvgl.h"
#include <time.h>
#include <stdio.h>
#include <stdarg.h>
#include <stdint.h>
#include <string.h>

static const char *UI_TAG = "UI";

// ------------------------------------------------------------
// Persistent UI objects
// ------------------------------------------------------------
static lv_obj_t *s_unlocked_tv;        // Tileview container
static lv_obj_t *s_home_time_label;
static lv_obj_t *s_home_date_label;
static lv_obj_t *s_home_status_label;  // Live battery / charge state
static lv_obj_t *s_page_cover;         // Full-screen fade cover for page swaps
static lv_obj_t *s_wifi_btn_label;     // Wi-Fi button state text
static lv_obj_t *s_ble_btn_label;      // BLE button state text

// Touch press tracking (shared by the button tap filter and the
// top-edge shade gesture; single-touch panel, one press at a time).
static lv_point_t s_press_pt;
static bool s_press_moved;

// ------------------------------------------------------------
// Logs page (CLI-style console) state
// ------------------------------------------------------------
static lv_obj_t *s_log_console;        // Scrollable container holding the log
static lv_obj_t *s_log_label;
static char *s_log_buf;                // Ring-ish text buffer (PSRAM)
#define LOG_BUF_SIZE 8192

// ------------------------------------------------------------
// Page navigation state
// ------------------------------------------------------------
#define UI_ANIM_TIME_MS 200

// Page index -> tileview (col,row). Pages 0-2 sit in the top row; the
// Logs console lives below the home page.
enum {
    PAGE_WIFI = 0,
    PAGE_HOME = 1,
    PAGE_NFC  = 2,
    PAGE_LOGS = 3,
    PAGE_COUNT = 4,
};
static const uint8_t s_page_col[PAGE_COUNT] = { 0, 1, 2, 1 };
static const uint8_t s_page_row[PAGE_COUNT] = { 0, 0, 0, 1 };

static uint32_t s_current_page = PAGE_HOME;
static bool s_transition_busy = false;

// ------------------------------------------------------------
// Grid button indices on the Wi-Fi & BLE page
// ------------------------------------------------------------
enum {
    GRID_BTN_WIFI = 0,   // real: Wi-Fi on/off + scan
    GRID_BTN_BLE   = 4,  // real: BLE on/off + advertising
    // the rest are visual placeholders for now
};

// ------------------------------------------------------------
// Snap-to-page transition with fade cover.
//
// The QSPI link cannot push a full 410x502 frame fast enough for a
// smooth continuous swipe, and a mid-render update is visible as a
// top-left -> bottom-right sweep. Instead of scrolling, a gesture now:
//   1. fades a black cover in over ~1-2 frames,
//   2. snaps to the target tile while the screen is fully covered,
//      and forces a full redraw so the new page renders completely
//      behind the opaque cover (a one-shot timer waits this out),
//   3. fades the cover out revealing the already-rendered page.
// The slow redraw is therefore never visible.
// ------------------------------------------------------------
#define COVER_REVEAL_DELAY_MS 120  // new page render completes behind cover

static void cover_set_opa_cb(void *var, int32_t v)
{
    lv_obj_t *cover = (lv_obj_t *)var;
    lv_obj_set_style_opa(cover, (lv_opa_t)v, 0);
}

static void cover_fade_out_ready_cb(lv_anim_t *a);

static void cover_reveal_timer_cb(lv_timer_t *t)
{
    (void)t; // one-shot: repeat count is set at creation
    // The new page has finished rendering behind the opaque cover: reveal it.
    lv_anim_t out;
    lv_anim_init(&out);
    lv_anim_set_var(&out, s_page_cover);
    lv_anim_set_exec_cb(&out, cover_set_opa_cb);
    lv_anim_set_values(&out, LV_OPA_COVER, LV_OPA_TRANSP);
    lv_anim_set_duration(&out, UI_ANIM_TIME_MS);
    lv_anim_set_path_cb(&out, lv_anim_path_ease_out);
    lv_anim_set_ready_cb(&out, cover_fade_out_ready_cb);
    lv_anim_start(&out);
}

static void cover_fade_in_ready_cb(lv_anim_t *a)
{
    (void)a;
    // Screen fully covered: swap the page instantly, then let it render
    // completely while it is still hidden before fading the cover away.
    lv_tileview_set_tile_by_index(s_unlocked_tv,
                                  s_page_col[s_current_page],
                                  s_page_row[s_current_page],
                                  LV_ANIM_OFF);
    lv_obj_invalidate(lv_screen_active());

    // Entering the Logs console: show the newest line at the bottom.
    if (s_current_page == PAGE_LOGS && s_log_console) {
        lv_obj_scroll_to_y(s_log_console, LV_COORD_MAX, LV_ANIM_OFF);
    }

    lv_timer_t *t = lv_timer_create(cover_reveal_timer_cb, COVER_REVEAL_DELAY_MS, NULL);
    lv_timer_set_repeat_count(t, 1);
}

static void cover_fade_out_ready_cb(lv_anim_t *a)
{
    (void)a;
    lv_obj_add_flag(s_page_cover, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_style_opa(s_page_cover, LV_OPA_TRANSP, 0);
    s_transition_busy = false;
}

static void start_page_transition(int target_page)
{
    if (s_transition_busy || target_page == (int)s_current_page ||
        target_page < 0 || target_page >= PAGE_COUNT) {
        return;
    }
    ESP_LOGD(UI_TAG, "Transition to page %d", target_page);
    s_transition_busy = true;
    s_current_page = (uint32_t)target_page;

    lv_obj_remove_flag(s_page_cover, LV_OBJ_FLAG_HIDDEN);

    lv_anim_t in;
    lv_anim_init(&in);
    lv_anim_set_var(&in, s_page_cover);
    lv_anim_set_exec_cb(&in, cover_set_opa_cb);
    lv_anim_set_values(&in, LV_OPA_TRANSP, LV_OPA_COVER);
    lv_anim_set_duration(&in, 60); // ~1-2 frames: cover the screen immediately
    lv_anim_set_path_cb(&in, lv_anim_path_ease_in);
    lv_anim_set_ready_cb(&in, cover_fade_in_ready_cb);
    lv_anim_start(&in);
}

// Press-start tracking for the top-edge shade gesture: PRESSED fires on
// whichever object was hit, so every layer (pages, tileview, screen) gets
// the tracker; grid buttons record the same statics in button_tap_check.
static void press_tracker_cb(lv_event_t *e)
{
    (void)e;
    if (lv_event_get_code(e) == LV_EVENT_PRESSED) {
        lv_indev_get_point(lv_indev_active(), &s_press_pt);
        s_press_moved = false;
    }
}

static void gesture_cb(lv_event_t *e)
{
    (void)e;
    lv_dir_t dir = lv_indev_get_gesture_dir(lv_indev_active());
    ESP_LOGD(UI_TAG, "Gesture dir=%d", (int)dir);

    // Android-style: downward swipe from the top edge of the home page
    // pulls down the quick-settings shade.
    if (dir == LV_DIR_BOTTOM && s_current_page == PAGE_HOME && s_press_pt.y < 80) {
        ui_shade_open();
        return;
    }

    int target = -1;
    switch (dir) {
    case LV_DIR_LEFT:
        target = (int)s_current_page + 1;
        break;
    case LV_DIR_RIGHT:
        target = (int)s_current_page - 1;
        break;
    case LV_DIR_TOP:
    case LV_DIR_BOTTOM:
        // Remaining vertical swipes: home <-> Logs console. Accept both
        // directions so it works whichever way the panel reports swipes.
        if (s_current_page == PAGE_HOME) {
            target = PAGE_LOGS;
        } else if (s_current_page == PAGE_LOGS) {
            target = PAGE_HOME;
        }
        break;
    default:
        break;
    }
    // The Logs console is the right/bottom edge page: any further swipe
    // away from it just returns to the home page.
    if (s_current_page == PAGE_LOGS &&
        (dir == LV_DIR_LEFT || dir == LV_DIR_RIGHT)) {
        target = PAGE_HOME;
    }
    if (target >= 0) {
        start_page_transition(target);
    }
}

// ------------------------------------------------------------
// Global "go home": close overlays, then snap to the home page.
// Called from the BOOT-button double-press worker (LVGL lock held).
// ------------------------------------------------------------
void ui_home(void)
{
    ui_pages_close_overlays();
    if (s_current_page != PAGE_HOME) {
        start_page_transition(PAGE_HOME);
    }
}

// ------------------------------------------------------------
// 1 Hz clock + status update
// ------------------------------------------------------------
static void unlocked_clock_timer_cb(lv_timer_t *t)
{
    (void)t;
    time_t now = time(NULL);
    struct tm tm_now;
    localtime_r(&now, &tm_now);

    char time_buf[16];
    char date_buf[32];

    strftime(time_buf, sizeof(time_buf), "%H:%M", &tm_now);
    strftime(date_buf, sizeof(date_buf), "%a %d %b", &tm_now);

    if (s_home_time_label) lv_label_set_text(s_home_time_label, time_buf);
    if (s_home_date_label) lv_label_set_text(s_home_date_label, date_buf);

    // Live battery / charge state from the AXP2101 fuel gauge
    if (s_home_status_label) {
        board_battery_info_t batt = {0};
        char buf[48];
        esp_err_t err = board_battery_get(&batt);
        if (err != ESP_OK || !batt.valid) {
            snprintf(buf, sizeof(buf), "Battery: --");
        } else if (!batt.battery_present) {
            snprintf(buf, sizeof(buf), "No battery%s", batt.usb_connected ? "  -  USB" : "");
        } else {
            const char *state = batt.charging ? "  -  Charging"
                              : batt.charge_done ? "  -  Full"
                              : batt.usb_connected ? "  -  USB" : "";
            snprintf(buf, sizeof(buf), "Battery %u%%%s", batt.percent, state);
        }
        lv_label_set_text(s_home_status_label, buf);
    }
}

// ------------------------------------------------------------
// Button click handling: Wi-Fi / BLE drive the real network
// stacks (network_ctl.c); the rest are logged placeholders.
//
// Swipe disambiguation: pages are not scrollable, so LVGL reports BOTH a
// CLICKED on the pressed button and a GESTURE on the page when the finger
// moves far and releases. A single touch is active at a time, so tracking
// the press origin lets us reject any "click" that travelled: only a
// stationary press-and-release counts as a button tap.
// ------------------------------------------------------------
#define BTN_PRESS_SLOP_PX 30  // movement beyond this = swipe, not a tap

// Returns true only for a clean tap (press -> release without travel).
static bool button_tap_check(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);

    if (code == LV_EVENT_PRESSED) {
        lv_indev_get_point(lv_indev_active(), &s_press_pt);
        s_press_moved = false;
        return false;
    }
    if (code == LV_EVENT_PRESSING) {
        lv_point_t p;
        lv_indev_get_point(lv_indev_active(), &p);
        int dx = p.x - s_press_pt.x;
        int dy = p.y - s_press_pt.y;
        if (dx * dx + dy * dy > BTN_PRESS_SLOP_PX * BTN_PRESS_SLOP_PX) {
            s_press_moved = true;
        }
        return false;
    }
    if (code != LV_EVENT_CLICKED) {
        return false;
    }
    if (s_press_moved) {
        ESP_LOGD(UI_TAG, "Swipe over button - click ignored");
        return false;
    }
    // Fast-flick guard: a swipe can complete press -> release inside one
    // indev period, so no PRESSING event ever fires and s_press_moved is
    // still false. Recompute the distance at click time; if the finger
    // travelled beyond the slop, treat it as a swipe.
    lv_point_t now;
    lv_indev_get_point(lv_indev_active(), &now);
    int dx = now.x - s_press_pt.x;
    int dy = now.y - s_press_pt.y;
    if (dx * dx + dy * dy > BTN_PRESS_SLOP_PX * BTN_PRESS_SLOP_PX) {
        ESP_LOGD(UI_TAG, "Fast flick over button - click ignored");
        return false;
    }
    return true;
}

static void app_button_cb(lv_event_t *e)
{
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    if (!button_tap_check(e)) {
        return;
    }

    switch (idx) {
    case GRID_BTN_WIFI:
        network_wifi_toggle();
        break;
    case GRID_BTN_BLE:
        network_ble_toggle();
        break;
    case 1:   // "Deauth" (Wi-Fi & BLE page)
        ui_pages_open_deauth();
        break;
    case 3:   // "Beacon" (Wi-Fi & BLE page)
        ui_pages_open_beacon();
        break;
    case 5:   // "BLE Spam" (Wi-Fi & BLE page)
        ui_pages_open_ble_spam();
        break;
    case 6:   // "Admin" (web console toggle page)
        ui_pages_open_admin();
        break;
    case 7:   // "Handshake" (Wi-Fi & BLE page)
        ui_pages_open_handshake();
        break;
    case 8:   // "Settings" (Wi-Fi & BLE page) -> quick-settings shade
    case 108: // "Settings" (NFC & LoRa page)
        ui_shade_open();
        break;
    case 100: // "NFC Read" (NFC & LoRa page)
    case 101: // "NFC Write" (NFC & LoRa page) - full NFC page has both
        ui_pages_open_nfc();
        break;
    case 103: // "LoRa Msg" (NFC & LoRa page)
    case 104: // "Channels" -> same LoRa page (fixed 868.1 MHz for now)
        ui_pages_open_lora();
        break;
    case 105: // "MeshCore" chat (NFC & LoRa page, right of LoRa Msg)
        ui_pages_open_meshcore();
        break;
    case 106: // "GPS" (NFC & LoRa page)
        ui_pages_open_gps();
        break;
    default:
        ESP_LOGI(UI_TAG, "Grid button %d pressed (no function bound)", idx);
        break;
    }
}

// Called from the Wi-Fi event task / NimBLE host task: take the LVGL lock
// before touching any label. Bounded wait: this runs on the net worker,
// which serialises all Wi-Fi event processing - an unbounded wait here
// would wedge the whole network layer whenever the LVGL task is briefly
// busy (e.g. mid-render). A skipped refresh is refreshed by the next
// state change instead.
static void net_state_cb(const net_state_t *st, void *ctx)
{
    (void)ctx;
    if (lvgl_port_lock(200)) {
        if (s_wifi_btn_label) {
            if (!st->wifi_active) {
                lv_label_set_text(s_wifi_btn_label, "Wi-Fi: Off");
            } else if (st->wifi_connected) {
                lv_label_set_text(s_wifi_btn_label, "Wi-Fi: Conn");
            } else if (st->wifi_connecting) {
                lv_label_set_text(s_wifi_btn_label, "Wi-Fi: Conn..");
            } else if (st->wifi_scanning) {
                lv_label_set_text(s_wifi_btn_label, "Wi-Fi: Scan");
            } else {
                char buf[24];
                snprintf(buf, sizeof(buf), "Wi-Fi: %d APs", st->wifi_ap_count);
                lv_label_set_text(s_wifi_btn_label, buf);
            }
        }
        if (s_ble_btn_label) {
            lv_label_set_text(s_ble_btn_label, st->ble_active ? "BLE: On" : "BLE: Off");
        }
        // Wi-Fi setup page list/status (takes the lock recursively).
        ui_pages_net_state(st);
        lvgl_port_unlock();
    }
}

// ------------------------------------------------------------
// Helper: Create a single app button for the 3x3 grid.
// Colour code: functional buttons are the normal dark grey; buttons
// without a bound function get a slight red tone so it is obvious at
// a glance what the watch can actually do.
// ------------------------------------------------------------
static lv_obj_t *create_app_button(lv_obj_t *parent, const char *icon_text, const char *label_text,
                                   int index, bool functional)
{
    lv_obj_t *btn = lv_button_create(parent);
    lv_obj_set_size(btn, 110, 110);
    if (functional) {
        lv_obj_set_style_bg_color(btn, lv_color_make(30, 30, 30), 0);
        lv_obj_set_style_bg_color(btn, lv_color_make(60, 60, 60), LV_STATE_PRESSED);
    } else {
        lv_obj_set_style_bg_color(btn, lv_color_make(78, 30, 30), 0);
        lv_obj_set_style_bg_color(btn, lv_color_make(110, 45, 45), LV_STATE_PRESSED);
    }
    lv_obj_set_style_radius(btn, 20, 0);
    lv_obj_set_style_border_width(btn, 0, 0);
    // Let swipe gestures that start on a button bubble up to the page.
    // app_button_cb filters its own clicks (LV_EVENT_ALL) so a swipe that
    // starts on a button triggers the page change, not the button action.
    lv_obj_add_flag(btn, LV_OBJ_FLAG_EVENT_BUBBLE);
    lv_obj_add_event_cb(btn, app_button_cb, LV_EVENT_ALL, (void *)(intptr_t)index);

    lv_obj_t *icon = lv_label_create(btn);
    lv_obj_set_style_text_font(icon, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(icon, lv_color_white(), 0);
    lv_label_set_text(icon, icon_text);
    lv_obj_align(icon, LV_ALIGN_CENTER, 0, -15);

    lv_obj_t *lbl = lv_label_create(btn);
    lv_obj_set_style_text_font(lbl, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(lbl, lv_color_make(180, 180, 180), 0);
    lv_label_set_text(lbl, label_text);
    // Fixed width with ellipsis: state text (e.g. "Wi-Fi: 12 APs") varies
    // in length and must never resize the button or spill outside it.
    lv_obj_set_width(lbl, 102);
    lv_label_set_long_mode(lbl, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_align(lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(lbl, LV_ALIGN_CENTER, 0, 20);

    return btn;
}

// ------------------------------------------------------------
// Page 1: Home (Center)
// ------------------------------------------------------------
static lv_obj_t *create_home_page(lv_obj_t *parent)
{
    lv_obj_t *page = lv_obj_create(parent);
    lv_obj_set_size(page, LCD_H_RES, LCD_V_RES);
    lv_obj_set_style_bg_color(page, lv_color_black(), 0);
    lv_obj_set_style_border_width(page, 0, 0);
    lv_obj_set_style_pad_all(page, 0, 0);
    lv_obj_remove_flag(page, LV_OBJ_FLAG_SCROLLABLE);

    // M4NT1S logo wallpaper behind the clock/status labels.
    lv_obj_t *wall = lv_image_create(page);
    lv_image_set_src(wall, &wallpaper_unlocked);
    lv_obj_set_pos(wall, 0, 0);
    lv_obj_set_size(wall, LCD_H_RES, LCD_V_RES);
    lv_obj_center(wall);
    lv_obj_move_background(wall);

    // Shared translucent backdrop so the text stays readable over the
    // logo wallpaper.
    lv_obj_t *time_lbl = lv_label_create(page);
    s_home_time_label = time_lbl;
    lv_obj_set_style_bg_color(time_lbl, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(time_lbl, LV_OPA_60, 0);
    lv_obj_set_style_radius(time_lbl, 12, 0);
    lv_obj_set_style_pad_hor(time_lbl, 14, 0);
    lv_obj_set_style_pad_ver(time_lbl, 6, 0);
    lv_obj_set_style_text_font(time_lbl, &lv_font_montserrat_48, 0);
    lv_obj_set_style_text_color(time_lbl, lv_color_white(), 0);
    lv_label_set_text(time_lbl, "12:34");
    // Fixed-size bounding box, centered text. The built-in Montserrat fonts are
    // proportional, so without a fixed width the label resizes every minute and
    // LVGL's relayout between the old/new text areas produces mangled,
    // slanted-looking glyphs. A fixed box + CLIP + centered text keeps the
    // render stable regardless of which digits are shown ("1" vs "8").
    lv_obj_set_width(s_home_time_label, 320);
    lv_obj_set_height(s_home_time_label, 72);
    lv_label_set_long_mode(s_home_time_label, LV_LABEL_LONG_CLIP);
    lv_obj_set_style_text_align(s_home_time_label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(s_home_time_label, LV_ALIGN_CENTER, 0, -30);

    s_home_date_label = lv_label_create(page);
    lv_obj_set_style_bg_color(s_home_date_label, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(s_home_date_label, LV_OPA_60, 0);
    lv_obj_set_style_radius(s_home_date_label, 12, 0);
    lv_obj_set_style_pad_hor(s_home_date_label, 14, 0);
    lv_obj_set_style_pad_ver(s_home_date_label, 4, 0);
    lv_obj_set_style_text_font(s_home_date_label, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(s_home_date_label, lv_color_white(), 0);
    lv_label_set_text(s_home_date_label, "Mon 01 Jan");
    lv_obj_set_width(s_home_date_label, 320);
    lv_label_set_long_mode(s_home_date_label, LV_LABEL_LONG_CLIP);
    lv_obj_set_style_text_align(s_home_date_label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(s_home_date_label, LV_ALIGN_CENTER, 0, 30);

    // Live status line: real battery % + charge state from the AXP2101,
    // refreshed every second by the clock timer.
    // Fixed-size bounding box + CLIP + centered text (same treatment as the
    // clock label): the string length changes with charge state ("Battery
    // 87% - Charging" vs "Battery 100%"), and without a fixed box LVGL's
    // relayout between old/new text areas mangles the proportional glyphs.
    s_home_status_label = lv_label_create(page);
    lv_obj_set_style_bg_color(s_home_status_label, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(s_home_status_label, LV_OPA_60, 0);
    lv_obj_set_style_radius(s_home_status_label, 12, 0);
    lv_obj_set_style_pad_hor(s_home_status_label, 14, 0);
    lv_obj_set_style_pad_ver(s_home_status_label, 4, 0);
    lv_obj_set_style_text_font(s_home_status_label, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_home_status_label, lv_color_make(220, 220, 220), 0);
    lv_label_set_text(s_home_status_label, "Battery: --");
    lv_obj_set_width(s_home_status_label, 320);
    lv_obj_set_height(s_home_status_label, 28);
    lv_label_set_long_mode(s_home_status_label, LV_LABEL_LONG_CLIP);
    lv_obj_set_style_text_align(s_home_status_label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(s_home_status_label, LV_ALIGN_BOTTOM_MID, 0, -30);

    return page;
}

// ------------------------------------------------------------
// Page 2: Left (Wi-Fi & BLE) - 3x3 Grid
// ------------------------------------------------------------
static lv_obj_t *create_wifi_ble_page(lv_obj_t *parent)
{
    lv_obj_t *page = lv_obj_create(parent);
    lv_obj_set_size(page, LCD_H_RES, LCD_V_RES);
    lv_obj_set_style_bg_color(page, lv_color_black(), 0);
    lv_obj_set_style_border_width(page, 0, 0);
    lv_obj_set_style_pad_all(page, 20, 0);
    lv_obj_remove_flag(page, LV_OBJ_FLAG_SCROLLABLE);
    // Flex column: title first, then the grid grows to fill the remaining
    // height. The previous fixed geometry (420 px grid anchored to the
    // bottom + a title offset from the padded top) made the grid's top
    // edge overlap the title, hiding its lower half behind the buttons.
    lv_obj_set_flex_flow(page, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(page, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(page, 8, 0);

    lv_obj_t *title = lv_label_create(page);
    lv_obj_set_style_text_font(title, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(title, lv_color_white(), 0);
    lv_label_set_text(title, "Wi-Fi & BLE");

    lv_obj_t *grid = lv_obj_create(page);
    lv_obj_set_width(grid, LCD_H_RES - 40);
    lv_obj_set_flex_grow(grid, 1);
    lv_obj_set_style_bg_color(grid, lv_color_black(), 0);
    lv_obj_set_style_border_width(grid, 0, 0);
    lv_obj_remove_flag(grid, LV_OBJ_FLAG_SCROLLABLE);

    static lv_coord_t col_dsc[] = { LV_GRID_FR(1), LV_GRID_FR(1), LV_GRID_FR(1), LV_GRID_TEMPLATE_LAST };
    static lv_coord_t row_dsc[] = { LV_GRID_FR(1), LV_GRID_FR(1), LV_GRID_FR(1), LV_GRID_TEMPLATE_LAST };
    lv_obj_set_grid_dsc_array(grid, col_dsc, row_dsc);
    lv_obj_set_style_pad_row(grid, 10, 0);
    lv_obj_set_style_pad_column(grid, 10, 0);
    // Bubble gestures started on the grid/buttons up to the page handler
    lv_obj_add_flag(grid, LV_OBJ_FLAG_EVENT_BUBBLE);

    const char *icons[] = { "WF", "DEA", "EVI", "BCN", "BLE", "BSP", "ADM", "HND", "CFG" };
    const char *labels[] = { "Wi-Fi: Off", "Deauth", "Evil Twin", "Beacon", "BLE: Off", "BLE Spam", "Admin", "Handshake", "Settings" };
    // Functional: Wi-Fi, Deauth, Beacon, BLE, BLE Spam, Admin,
    // Handshake, Settings. The red-tinted buttons are placeholders (see
    // create_app_button).
    bool func[] = { true, true, false, true, true, true, true, true, true };

    for (int i = 0; i < 9; i++) {
        lv_obj_t *btn = create_app_button(grid, icons[i], labels[i], i, func[i]);
        lv_obj_set_grid_cell(btn, LV_GRID_ALIGN_CENTER, i % 3, 1, LV_GRID_ALIGN_CENTER, i / 3, 1);
        // Keep the state labels of the two live buttons for net_state_cb
        if (i == GRID_BTN_WIFI) s_wifi_btn_label = lv_obj_get_child(btn, 1);
        if (i == GRID_BTN_BLE)  s_ble_btn_label  = lv_obj_get_child(btn, 1);
    }

    return page;
}

// ------------------------------------------------------------
// Page 3: Right (NFC & LoRa) - 3x3 Grid
// ------------------------------------------------------------
static lv_obj_t *create_nfc_lora_page(lv_obj_t *parent)
{
    lv_obj_t *page = lv_obj_create(parent);
    lv_obj_set_size(page, LCD_H_RES, LCD_V_RES);
    lv_obj_set_style_bg_color(page, lv_color_black(), 0);
    lv_obj_set_style_border_width(page, 0, 0);
    lv_obj_set_style_pad_all(page, 20, 0);
    lv_obj_remove_flag(page, LV_OBJ_FLAG_SCROLLABLE);
    // Same flex column layout as the Wi-Fi & BLE page (title first, grid
    // grows to fill the rest) so the title is never covered by the grid.
    lv_obj_set_flex_flow(page, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(page, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(page, 8, 0);

    lv_obj_t *title = lv_label_create(page);
    lv_obj_set_style_text_font(title, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(title, lv_color_white(), 0);
    lv_label_set_text(title, "NFC & LoRa");

    lv_obj_t *grid = lv_obj_create(page);
    lv_obj_set_width(grid, LCD_H_RES - 40);
    lv_obj_set_flex_grow(grid, 1);
    lv_obj_set_style_bg_color(grid, lv_color_black(), 0);
    lv_obj_set_style_border_width(grid, 0, 0);
    lv_obj_remove_flag(grid, LV_OBJ_FLAG_SCROLLABLE);

    static lv_coord_t col_dsc[] = { LV_GRID_FR(1), LV_GRID_FR(1), LV_GRID_FR(1), LV_GRID_TEMPLATE_LAST };
    static lv_coord_t row_dsc[] = { LV_GRID_FR(1), LV_GRID_FR(1), LV_GRID_FR(1), LV_GRID_TEMPLATE_LAST };
    lv_obj_set_grid_dsc_array(grid, col_dsc, row_dsc);
    lv_obj_set_style_pad_row(grid, 10, 0);
    lv_obj_set_style_pad_column(grid, 10, 0);
    // Bubble gestures started on the grid/buttons up to the page handler
    lv_obj_add_flag(grid, LV_OBJ_FLAG_EVENT_BUBBLE);

    // "MeshCore" (MeshCore-style LoRa chat) now lives in the middle-right
    // slot - on the right of the "LoRa Msg" box - as a functional button;
    // the red Repeater placeholder moved to its old slot.
    const char *icons[] = { "RD", "WR", "CL", "MSG", "CHN", "MESH", "GPS", "RPT", "CFG" };
    const char *labels[] = { "NFC Read", "NFC Write", "Clone", "LoRa Msg", "Channels", "MeshCore", "GPS", "Repeater", "Settings" };
    // Functional: NFC Read, NFC Write (write lives on the NFC page),
    // LoRa Msg, Channels (LoRa page), MeshCore chat, GPS and Settings.
    // The red-tinted buttons are placeholders (see create_app_button).
    bool func[] = { true, true, false, true, true, true, true, false, true };

    for (int i = 0; i < 9; i++) {
        lv_obj_t *btn = create_app_button(grid, icons[i], labels[i], 100 + i, func[i]);
        lv_obj_set_grid_cell(btn, LV_GRID_ALIGN_CENTER, i % 3, 1, LV_GRID_ALIGN_CENTER, i / 3, 1);
    }

    return page;
}

// ------------------------------------------------------------
// Logs page (CLI-style console)
// ------------------------------------------------------------
const char *ui_log_get(void)
{
    return s_log_buf ? s_log_buf : "";
}

static void logs_clear_cb(lv_event_t *e)
{
    // Same swipe guard as the grid buttons: a scroll starting on Clear
    // must not wipe the log.
    if (!button_tap_check(e)) {
        return;
    }
    if (s_log_buf) {
        s_log_buf[0] = '\0';
    }
    if (s_log_label) {
        lv_label_set_text(s_log_label, "");
    }
    if (s_log_console) {
        lv_obj_scroll_to_y(s_log_console, 0, LV_ANIM_OFF);
    }
    ESP_LOGI(UI_TAG, "Logs cleared");
}

void ui_log_append(const char *fmt, ...)
{
    if (!s_log_buf) {
        return;
    }

    char line[160];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    if (n < 0) {
        return;
    }

    // The LVGL port lock is recursive, so this is safe both from the LVGL
    // task (button callbacks) and from Wi-Fi/NimBLE host tasks.
    if (!lvgl_port_lock(1000)) {
        return;
    }

    size_t len = strlen(s_log_buf);
    size_t need = strlen(line) + 1; // + '\n'
    if (len + need + 1 > LOG_BUF_SIZE) {
        // Drop the oldest half (to the first newline after the midpoint)
        // to make room for the new line.
        const char *src = s_log_buf + len / 2;
        const char *nl = strchr(src, '\n');
        if (nl) {
            src = nl + 1;
        }
        size_t shift = (size_t)(src - s_log_buf);
        memmove(s_log_buf, src, len - shift + 1);
        len = strlen(s_log_buf);
    }
    snprintf(s_log_buf + len, LOG_BUF_SIZE - len, "%s\n", line);

    if (s_log_label) {
        lv_label_set_text(s_log_label, s_log_buf);
        if (s_log_console) {
            lv_obj_scroll_to_y(s_log_console, LV_COORD_MAX, LV_ANIM_OFF);
        }
    }
    lvgl_port_unlock();
}

static lv_obj_t *create_logs_page(lv_obj_t *parent)
{
    lv_obj_t *page = lv_obj_create(parent);
    lv_obj_set_size(page, LCD_H_RES, LCD_V_RES);
    lv_obj_set_style_bg_color(page, lv_color_black(), 0);
    lv_obj_set_style_border_width(page, 0, 0);
    lv_obj_set_style_pad_all(page, 20, 0);
    lv_obj_remove_flag(page, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_flex_flow(page, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(page, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(page, 8, 0);

    // Header row: "Logs" title + Clear button
    lv_obj_t *head = lv_obj_create(page);
    lv_obj_set_size(head, LCD_H_RES - 40, 44);
    lv_obj_set_style_bg_opa(head, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(head, 0, 0);
    lv_obj_set_style_pad_all(head, 0, 0);
    lv_obj_remove_flag(head, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_flex_flow(head, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(head, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    lv_obj_t *title = lv_label_create(head);
    lv_obj_set_style_text_font(title, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(title, lv_color_white(), 0);
    lv_label_set_text(title, "Logs");

    lv_obj_t *clear_btn = lv_button_create(head);
    lv_obj_set_size(clear_btn, 96, 36);
    lv_obj_set_style_bg_color(clear_btn, lv_color_make(60, 60, 60), 0);
    lv_obj_set_style_bg_color(clear_btn, lv_color_make(90, 90, 90), LV_STATE_PRESSED);
    lv_obj_set_style_radius(clear_btn, 10, 0);
    lv_obj_add_event_cb(clear_btn, logs_clear_cb, LV_EVENT_ALL, NULL);
    lv_obj_t *clear_lbl = lv_label_create(clear_btn);
    lv_obj_set_style_text_font(clear_lbl, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(clear_lbl, lv_color_white(), 0);
    lv_label_set_text(clear_lbl, "Clear");
    lv_obj_center(clear_lbl);

    // Console: scrollable monospace-ish text area. Vertical scrolling only
    // (a long line wraps instead of pushing content off the right edge).
    s_log_console = lv_obj_create(page);
    lv_obj_set_width(s_log_console, LCD_H_RES - 40);
    lv_obj_set_flex_grow(s_log_console, 1);
    lv_obj_set_style_bg_color(s_log_console, lv_color_black(), 0);
    lv_obj_set_style_border_width(s_log_console, 0, 0);
    lv_obj_set_style_pad_all(s_log_console, 8, 0);
    lv_obj_set_scroll_dir(s_log_console, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(s_log_console, LV_SCROLLBAR_MODE_AUTO);

    s_log_label = lv_label_create(s_log_console);
    lv_obj_set_style_text_font(s_log_label, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_log_label, lv_color_make(170, 170, 170), 0);
    lv_label_set_text(s_log_label, s_log_buf ? s_log_buf : "");
    // Full content width of the console: lines wrap within the console
    // instead of overflowing past the screen edge.
    lv_obj_set_width(s_log_label, LV_PCT(100));
    lv_label_set_long_mode(s_log_label, LV_LABEL_LONG_WRAP);
    lv_obj_align(s_log_label, LV_ALIGN_TOP_LEFT, 0, 0);

    return page;
}

// ------------------------------------------------------------
// Public Entry: Initialize Unlocked UI
// ------------------------------------------------------------
void ui_unlocked_init(void)
{
    lv_obj_t *scr = lv_screen_active();
    lv_obj_set_style_bg_color(scr, lv_color_black(), 0);

    // 0a. Logs page text buffer (PSRAM). Must exist before the network
    //     stack is initialised so ui_log_append() has somewhere to write.
    s_log_buf = heap_caps_malloc(LOG_BUF_SIZE, MALLOC_CAP_SPIRAM);
    if (s_log_buf) {
        memset(s_log_buf, 0, LOG_BUF_SIZE);
    } else {
        ESP_LOGW(UI_TAG, "Logs buffer allocation failed (logs disabled)");
    }

    // 0b. Network stack: register the UI as the state listener (no radio
    //    work here; the stacks start when their buttons are tapped).
    network_init(net_state_cb, NULL);

    // 1. Create Tileview as a static page container.
    //    Continuous scrolling is DISABLED (see below): a full 410x502 frame
    //    cannot stream over the QSPI link smoothly enough for a live swipe.
    //    Navigation happens via snap-to-page transitions instead (gesture_cb).
    s_unlocked_tv = lv_tileview_create(scr);
    lv_obj_set_size(s_unlocked_tv, LCD_H_RES, LCD_V_RES);
    lv_obj_set_style_bg_color(s_unlocked_tv, lv_color_black(), 0);
    lv_obj_remove_flag(s_unlocked_tv, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scrollbar_mode(s_unlocked_tv, LV_SCROLLBAR_MODE_OFF);

    // 2. Add pages. Pages 0-2 sit in the top row; the Logs console is the
    //    tile directly below the home page (swipe up / down to reach it).
    lv_obj_t *tile_left  = lv_tileview_add_tile(s_unlocked_tv, 0, 0, LV_DIR_RIGHT);
    lv_obj_t *tile_home  = lv_tileview_add_tile(s_unlocked_tv, 1, 0, (lv_dir_t)(LV_DIR_LEFT | LV_DIR_RIGHT));
    lv_obj_t *tile_right = lv_tileview_add_tile(s_unlocked_tv, 2, 0, LV_DIR_LEFT);
    lv_obj_t *tile_logs  = lv_tileview_add_tile(s_unlocked_tv, 1, 1, (lv_dir_t)(LV_DIR_TOP | LV_DIR_BOTTOM));

    lv_obj_t *page_left  = create_wifi_ble_page(tile_left);
    lv_obj_t *page_home  = create_home_page(tile_home);
    lv_obj_t *page_right = create_nfc_lora_page(tile_right);
    lv_obj_t *page_logs  = create_logs_page(tile_logs);

    lv_tileview_set_tile_by_index(s_unlocked_tv, 1, 0, LV_ANIM_OFF);

    // Gestures on any page (including on grid buttons, which bubble) drive
    // the snap-to-page transition. Registered on every layer (pages, tileview,
    // screen) so the gesture is caught no matter which object the indev
    // reports as the press target. PRESSED trackers feed the shared press
    // origin used by the top-edge shade trigger.
    lv_obj_add_event_cb(page_left, gesture_cb, LV_EVENT_GESTURE, NULL);
    lv_obj_add_event_cb(page_home, gesture_cb, LV_EVENT_GESTURE, NULL);
    lv_obj_add_event_cb(page_right, gesture_cb, LV_EVENT_GESTURE, NULL);
    lv_obj_add_event_cb(page_logs, gesture_cb, LV_EVENT_GESTURE, NULL);
    lv_obj_add_event_cb(s_unlocked_tv, gesture_cb, LV_EVENT_GESTURE, NULL);
    lv_obj_add_event_cb(scr, gesture_cb, LV_EVENT_GESTURE, NULL);
    lv_obj_add_event_cb(page_left, press_tracker_cb, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(page_home, press_tracker_cb, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(page_right, press_tracker_cb, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(page_logs, press_tracker_cb, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(s_unlocked_tv, press_tracker_cb, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(scr, press_tracker_cb, LV_EVENT_PRESSED, NULL);

    // 3. Quick-settings shade + feature sub-pages (Wi-Fi, Time, Power).
    //    Created before the cover so the cover stays on top.
    ui_pages_init(scr);

    // 4. Full-screen fade cover used to hide page-swap rendering.
    //    Created last so it sits on top of everything, and hidden by default.
    s_page_cover = lv_obj_create(scr);
    lv_obj_set_size(s_page_cover, LCD_H_RES, LCD_V_RES);
    lv_obj_set_pos(s_page_cover, 0, 0);
    lv_obj_set_style_bg_color(s_page_cover, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(s_page_cover, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_page_cover, 0, 0);
    lv_obj_set_style_radius(s_page_cover, 0, 0);
    lv_obj_set_style_opa(s_page_cover, LV_OPA_TRANSP, 0);
    lv_obj_remove_flag(s_page_cover, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_page_cover, LV_OBJ_FLAG_HIDDEN);

    // 5. Start the clock timer
    lv_timer_create(unlocked_clock_timer_cb, 1000, NULL);
    unlocked_clock_timer_cb(NULL);
}