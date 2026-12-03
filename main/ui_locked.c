#include "ui_locked.h"

#include "board_init.h"
#include "board_config.h"
#include "button_ctl.h"
#include "esp_log.h"
#include "esp_lvgl_port.h"
#include "lvgl.h"
#include "lock_ctl.h"
#include "network_ctl.h"
#include "power_ctl.h"
#include "step_ctl.h"
#include "time_ctl.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "assets/wallpaper_locked.h"

static const char *TAG = "UI_LOCKED";

// Same rounded-glass safe area as the unlocked UI.
#define LS_SAFE_X 26
#define LS_SAFE_T 32
#define LS_SAFE_B 32
#define LS_W (LCD_H_RES - 2 * LS_SAFE_X)
#define LS_H (LCD_V_RES - LS_SAFE_T - LS_SAFE_B)

#define PIN_DIGITS 4

// Screen + wallpaper + navigation
static lv_obj_t *s_scr;          // full-screen container
static lv_obj_t *s_tv;           // tileview: home (top) / settings (bottom)
static lv_obj_t *s_tile_home;
static lv_obj_t *s_tile_set;

// Home widgets
static lv_obj_t *s_time_label;
static lv_obj_t *s_date_label;
static lv_obj_t *s_batt_label;
static lv_obj_t *s_steps_label;

// Settings widgets
static lv_obj_t *s_wifi_sw;
static lv_obj_t *s_wifi_status;
static lv_obj_t *s_tz_label;
static lv_obj_t *s_time_status;

// Hidden PIN UI
static lv_obj_t *s_pin_overlay;
static lv_obj_t *s_pin_msg;
static lv_obj_t *s_pin_dots[PIN_DIGITS];
static int s_pin_entered;
static int s_pin_len;
static bool s_pin_open;

// Service state
static lv_timer_t *s_tick;
static net_state_t s_net;
static bool s_net_valid;
static bool s_net_inited;
static bool s_started;
static lv_timer_t *s_oneshot;

// ------------------------------------------------------------------
// Refresh helpers
// ------------------------------------------------------------------

static void refresh_battery(void)
{
    if (!s_batt_label) {
        return;
    }
    board_battery_info_t info;
    esp_err_t err = board_battery_get(&info);
    if (err != ESP_OK || !info.valid) {
        lv_label_set_text(s_batt_label, LV_SYMBOL_BATTERY_EMPTY " --");
        return;
    }
    const char *sym = LV_SYMBOL_BATTERY_EMPTY;
    if (info.percent > 80) sym = LV_SYMBOL_BATTERY_FULL;
    else if (info.percent > 55) sym = LV_SYMBOL_BATTERY_3;
    else if (info.percent > 30) sym = LV_SYMBOL_BATTERY_2;
    else if (info.percent > 10) sym = LV_SYMBOL_BATTERY_1;
    char buf[24];
    snprintf(buf, sizeof(buf), "%s %u%%%s", sym, info.percent,
             info.charging ? "+" : "");
    lv_label_set_text(s_batt_label, buf);
}

static void refresh_steps(void)
{
    if (!s_steps_label) {
        return;
    }
    char buf[24];
    snprintf(buf, sizeof(buf), "%u steps", (unsigned)step_ctl_today());
    lv_label_set_text(s_steps_label, buf);
}

static void refresh_time(void)
{
    if (!s_time_label || !s_date_label) {
        return;
    }
    time_t now = time(NULL);
    struct tm tm_now;
    localtime_r(&now, &tm_now);
    char buf[32];
    strftime(buf, sizeof(buf), "%H:%M", &tm_now);
    lv_label_set_text(s_time_label, buf);
    strftime(buf, sizeof(buf), "%a %d %b", &tm_now);
    lv_label_set_text(s_date_label, buf);
}

static void refresh_wifi_status(void)
{
    if (!s_wifi_status) {
        return;
    }
    const char *s;
    if (!s_net_valid || !s_net.wifi_active) {
        s = "off";
    } else if (s_net.wifi_connected) {
        s = "connected";
    } else if (s_net.wifi_connecting) {
        s = "connecting...";
    } else if (s_net.wifi_scanning) {
        s = "scanning...";
    } else if (s_net.wifi_connect_failed) {
        s = "failed - tap to retry";
    } else {
        s = "on";
    }
    lv_label_set_text(s_wifi_status, s);
}

static void refresh_tz(void)
{
    if (!s_tz_label) {
        return;
    }
    lv_label_set_text(s_tz_label, time_ctl_tz_label(time_ctl_get_timezone()));
}

static void refresh_time_status(void)
{
    if (!s_time_status) {
        return;
    }
    lv_label_set_text(s_time_status, time_ctl_is_synced() ? "NTP synced"
                                                          : "not synced");
}

static void tick_cb(lv_timer_t *t)
{
    (void)t;
    refresh_time();
    refresh_battery();
    refresh_steps();
    refresh_wifi_status();
    refresh_time_status();
}

// ------------------------------------------------------------------
// Settings callbacks
// ------------------------------------------------------------------

static void net_evt_cb(const net_state_t *st, void *ctx)
{
    (void)ctx;
    s_net = *st;
    s_net_valid = true;
}

static void wifi_sw_cb(lv_event_t *e)
{
    (void)e;
    network_wifi_toggle();
}

static void tz_prev_cb(lv_event_t *e)
{
    (void)e;
    int n = time_ctl_tz_count();
    time_ctl_set_timezone((time_ctl_get_timezone() + n - 1) % n);
    refresh_tz();
    refresh_time();
}

static void tz_next_cb(lv_event_t *e)
{
    (void)e;
    int n = time_ctl_tz_count();
    time_ctl_set_timezone((time_ctl_get_timezone() + 1) % n);
    refresh_tz();
    refresh_time();
}

static void time_sync_cb(lv_event_t *e)
{
    (void)e;
    time_ctl_resync();
    refresh_time_status();
}

static void pwr_sleep_cb(lv_event_t *e)
{
    (void)e;
    power_screen_sleep();
}

static void pwr_shutdown_cb(lv_event_t *e)
{
    (void)e;
    power_shutdown(true);
}

// ------------------------------------------------------------------
// Hidden PIN UI
// ------------------------------------------------------------------

static void pin_close(void)
{
    if (s_pin_overlay) {
        lv_obj_del(s_pin_overlay);
        s_pin_overlay = NULL;
    }
    s_pin_open = false;
    s_pin_entered = 0;
    s_pin_len = 0;
    s_pin_msg = NULL;
    for (int i = 0; i < PIN_DIGITS; i++) {
        s_pin_dots[i] = NULL;
    }
    if (s_oneshot) {
        lv_timer_del(s_oneshot);
        s_oneshot = NULL;
    }
}

static void pin_refresh_dots(void)
{
    for (int i = 0; i < PIN_DIGITS; i++) {
        if (s_pin_dots[i]) {
            lv_obj_set_style_bg_color(s_pin_dots[i],
                                      i < s_pin_len ? lv_color_white()
                                                    : lv_color_make(60, 60, 60), 0);
        }
    }
}

static void pin_oneshot_cb(lv_timer_t *t)
{
    intptr_t action = (intptr_t)lv_timer_get_user_data(t);
    lv_timer_del(t);
    s_oneshot = NULL;
    if (action == 1) {
        lock_ctl_unlock_and_reboot(); // never returns
    } else {
        pin_close(); // wrong PIN: exit the UI only (one attempt)
    }
}

static void pin_digit_cb(lv_event_t *e)
{
    lv_obj_t *btn = lv_event_get_target(e);
    int digit = (int)(intptr_t)lv_obj_get_user_data(btn);
    if (!s_pin_open || s_pin_len >= PIN_DIGITS) {
        return;
    }
    s_pin_entered = s_pin_entered * 10 + digit;
    s_pin_len++;
    pin_refresh_dots();

    if (s_pin_len < PIN_DIGITS) {
        return;
    }

    bool ok = false;
    if (lock_ctl_verify_pin((uint32_t)s_pin_entered, &ok) == ESP_OK && ok) {
        if (s_pin_msg) {
            lv_label_set_text(s_pin_msg, "Unlocking...");
            lv_obj_set_style_text_color(s_pin_msg, lv_color_make(120, 220, 120), 0);
        }
        s_oneshot = lv_timer_create(pin_oneshot_cb, 600, (void *)(intptr_t)1);
    } else {
        if (s_pin_msg) {
            lv_label_set_text(s_pin_msg, "Wrong PIN");
            lv_obj_set_style_text_color(s_pin_msg, lv_color_make(220, 90, 90), 0);
        }
        s_oneshot = lv_timer_create(pin_oneshot_cb, 1100, (void *)(intptr_t)2);
    }
}

static void pin_open(void)
{
    if (s_pin_open) {
        return;
    }
    s_pin_open = true;
    s_pin_entered = 0;
    s_pin_len = 0;

    // Black full-screen overlay above everything (covers the wallpaper too).
    s_pin_overlay = lv_obj_create(s_scr);
    lv_obj_set_size(s_pin_overlay, LCD_H_RES, LCD_V_RES);
    lv_obj_set_pos(s_pin_overlay, 0, 0);
    lv_obj_set_style_bg_color(s_pin_overlay, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(s_pin_overlay, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_pin_overlay, 0, 0);
    lv_obj_set_style_radius(s_pin_overlay, 0, 0);
    // Zero the theme card padding: the keypad grid is positioned with
    // absolute coordinates computed for the full 410-px width, and the
    // default padding inset the whole hidden UI (right + down).
    lv_obj_set_style_pad_all(s_pin_overlay, 0, 0);
    lv_obj_clear_flag(s_pin_overlay, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_move_foreground(s_pin_overlay);

    lv_obj_t *title = lv_label_create(s_pin_overlay);
    lv_obj_set_style_text_font(title, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(title, lv_color_white(), 0);
    lv_label_set_text(title, "Enter PIN");
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, LS_SAFE_T + 18);

    // Entered-digit dots (drawn, not glyphs - the built-in fonts have no
    // reliable bullet glyph). Four 16-px dots with 8-px gaps: span 88 px,
    // so start at -44 to centre the row on the screen's mid-line.
    for (int i = 0; i < PIN_DIGITS; i++) {
        lv_obj_t *dot = lv_obj_create(s_pin_overlay);
        lv_obj_remove_style_all(dot);
        lv_obj_set_size(dot, 16, 16);
        lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(dot, lv_color_make(60, 60, 60), 0);
        lv_obj_align(dot, LV_ALIGN_TOP_MID, -44 + i * 24, LS_SAFE_T + 58);
        s_pin_dots[i] = dot;
    }

    s_pin_msg = lv_label_create(s_pin_overlay);
    lv_obj_set_style_text_font(s_pin_msg, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_pin_msg, lv_color_make(140, 140, 140), 0);
    lv_label_set_text(s_pin_msg, "");
    lv_obj_align(s_pin_msg, LV_ALIGN_TOP_MID, 0, LS_SAFE_T + 88);

    // 3x3 grid (1-9) with 0 at the bottom middle.
    static const char *keys[12] = {
        "1", "2", "3", "4", "5", "6", "7", "8", "9", "", "0", ""
    };
    int gx0 = (LCD_H_RES - (3 * 96 + 2 * 10)) / 2;
    int gy0 = LS_SAFE_T + 116;
    for (int i = 0; i < 12; i++) {
        if (keys[i][0] == '\0') {
            continue;
        }
        lv_obj_t *btn = lv_button_create(s_pin_overlay);
        lv_obj_set_size(btn, 96, 56);
        lv_obj_set_pos(btn, gx0 + (i % 3) * 106, gy0 + (i / 3) * 64);
        lv_obj_set_style_bg_color(btn, lv_color_make(28, 28, 28), 0);
        lv_obj_set_style_bg_color(btn, lv_color_make(70, 70, 70), LV_STATE_PRESSED);
        lv_obj_set_style_radius(btn, 10, 0);
        lv_obj_set_style_border_width(btn, 0, 0);
        lv_obj_set_user_data(btn, (void *)(intptr_t)atoi(keys[i]));
        lv_obj_add_event_cb(btn, pin_digit_cb, LV_EVENT_CLICKED, NULL);
        lv_obj_t *lbl = lv_label_create(btn);
        lv_obj_set_style_text_font(lbl, &lv_font_montserrat_20, 0);
        lv_obj_set_style_text_color(lbl, lv_color_white(), 0);
        lv_label_set_text(lbl, keys[i]);
        lv_obj_center(lbl);
    }
}

// Button-combo entry point (fires in a worker task context).
static void combo_cb(void)
{
    if (lvgl_port_lock(0)) {
        pin_open();
        lvgl_port_unlock();
    }
}

// Double-press DOWN while locked: exit the PIN UI / return to the home tile.
static void locked_home_cb(void)
{
    if (lvgl_port_lock(0)) {
        if (s_pin_open) {
            pin_close();
        } else if (s_tv) {
            lv_tileview_set_tile_by_index(s_tv, 0, 0, LV_ANIM_ON);
        }
        lvgl_port_unlock();
    }
}

// ------------------------------------------------------------------
// Settings tile construction
// ------------------------------------------------------------------

static lv_obj_t *settings_row(lv_obj_t *parent)
{
    lv_obj_t *row = lv_obj_create(parent);
    lv_obj_set_size(row, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_style_bg_color(row, lv_color_make(16, 16, 16), 0);
    lv_obj_set_style_bg_opa(row, LV_OPA_80, 0);
    lv_obj_set_style_border_width(row, 0, 0);
    lv_obj_set_style_radius(row, 10, 0);
    lv_obj_set_style_pad_all(row, 10, 0);
    lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);
    return row;
}

static void build_settings_tile(void)
{
    lv_obj_set_flex_flow(s_tile_set, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(s_tile_set, 10, 0);
    lv_obj_set_style_pad_all(s_tile_set, 8, 0);

    // --- Wi-Fi row -------------------------------------------------
    lv_obj_t *wifi_row = settings_row(s_tile_set);
    lv_obj_set_flex_flow(wifi_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(wifi_row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_t *wl = lv_label_create(wifi_row);
    lv_obj_set_style_text_font(wl, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(wl, lv_color_white(), 0);
    lv_label_set_text(wl, LV_SYMBOL_WIFI " Wi-Fi");
    lv_obj_set_flex_grow(wl, 1);
    s_wifi_sw = lv_switch_create(wifi_row);
    lv_obj_set_size(s_wifi_sw, 52, 28);
    lv_obj_add_event_cb(s_wifi_sw, wifi_sw_cb, LV_EVENT_VALUE_CHANGED, NULL);
    s_wifi_status = lv_label_create(wifi_row);
    lv_obj_set_style_text_font(s_wifi_status, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_wifi_status, lv_color_make(150, 150, 150), 0);
    lv_label_set_text(s_wifi_status, "off");

    // --- Time row ---------------------------------------------------
    lv_obj_t *time_row = settings_row(s_tile_set);
    lv_obj_set_flex_flow(time_row, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(time_row, 6, 0);
    lv_obj_t *tz_line = lv_obj_create(time_row);
    lv_obj_remove_style_all(tz_line);
    lv_obj_set_size(tz_line, LV_PCT(100), 36);
    lv_obj_set_flex_flow(tz_line, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(tz_line, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_t *tl = lv_label_create(tz_line);
    lv_obj_set_style_text_font(tl, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(tl, lv_color_white(), 0);
    lv_label_set_text(tl, "Timezone");
    lv_obj_set_flex_grow(tl, 1);
    lv_obj_t *minus = lv_button_create(tz_line);
    lv_obj_set_size(minus, 44, 36);
    lv_obj_set_style_bg_color(minus, lv_color_make(40, 40, 40), 0);
    lv_obj_add_event_cb(minus, tz_prev_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *mlbl = lv_label_create(minus);
    lv_obj_set_style_text_font(mlbl, &lv_font_montserrat_16, 0);
    lv_label_set_text(mlbl, "-");
    lv_obj_center(mlbl);
    s_tz_label = lv_label_create(tz_line);
    lv_obj_set_style_text_font(s_tz_label, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_tz_label, lv_color_make(180, 180, 180), 0);
    lv_label_set_text(s_tz_label, "...");
    lv_obj_set_width(s_tz_label, 110);
    lv_obj_set_style_text_align(s_tz_label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_t *plus = lv_button_create(tz_line);
    lv_obj_set_size(plus, 44, 36);
    lv_obj_set_style_bg_color(plus, lv_color_make(40, 40, 40), 0);
    lv_obj_add_event_cb(plus, tz_next_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *plbl = lv_label_create(plus);
    lv_obj_set_style_text_font(plbl, &lv_font_montserrat_16, 0);
    lv_label_set_text(plbl, "+");
    lv_obj_center(plbl);

    lv_obj_t *sync_line = lv_obj_create(time_row);
    lv_obj_remove_style_all(sync_line);
    lv_obj_set_size(sync_line, LV_PCT(100), 40);
    lv_obj_set_flex_flow(sync_line, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(sync_line, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_t *sync_btn = lv_button_create(sync_line);
    lv_obj_set_size(sync_btn, 110, 40);
    lv_obj_set_style_bg_color(sync_btn, lv_color_make(25, 45, 60), 0);
    lv_obj_add_event_cb(sync_btn, time_sync_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *slbl = lv_label_create(sync_btn);
    lv_obj_set_style_text_font(slbl, &lv_font_montserrat_14, 0);
    lv_label_set_text(slbl, "Sync time");
    lv_obj_center(slbl);
    s_time_status = lv_label_create(sync_line);
    lv_obj_set_style_text_font(s_time_status, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_time_status, lv_color_make(150, 150, 150), 0);
    lv_label_set_text(s_time_status, "not synced");

    // --- Power row: only Sleep and Shutdown in locked mode ----------
    lv_obj_t *pwr_row = settings_row(s_tile_set);
    lv_obj_set_flex_flow(pwr_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(pwr_row, 10, 0);
    lv_obj_t *sleep_btn = lv_button_create(pwr_row);
    lv_obj_set_flex_grow(sleep_btn, 1);
    lv_obj_set_height(sleep_btn, 56);
    lv_obj_set_style_bg_color(sleep_btn, lv_color_hex(0x203040), 0);
    lv_obj_set_style_radius(sleep_btn, 12, 0);
    lv_obj_add_event_cb(sleep_btn, pwr_sleep_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *sleep_lbl = lv_label_create(sleep_btn);
    lv_obj_set_style_text_font(sleep_lbl, &lv_font_montserrat_16, 0);
    lv_label_set_text(sleep_lbl, LV_SYMBOL_PAUSE " Sleep");
    lv_obj_center(sleep_lbl);

    lv_obj_t *off_btn = lv_button_create(pwr_row);
    lv_obj_set_flex_grow(off_btn, 1);
    lv_obj_set_height(off_btn, 56);
    lv_obj_set_style_bg_color(off_btn, lv_color_hex(0x403020), 0);
    lv_obj_set_style_radius(off_btn, 12, 0);
    lv_obj_add_event_cb(off_btn, pwr_shutdown_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *off_lbl = lv_label_create(off_btn);
    lv_obj_set_style_text_font(off_lbl, &lv_font_montserrat_16, 0);
    lv_label_set_text(off_lbl, LV_SYMBOL_POWER " Shutdown");
    lv_obj_center(off_lbl);
}

// TEMPORARY wallpaper-check splash teardown.
static void splash_done_cb(lv_timer_t *t)
{
    lv_obj_t *splash = (lv_obj_t *)lv_timer_get_user_data(t);
    lv_timer_del(t);
    s_oneshot = NULL;
    if (splash) {
        lv_obj_del(splash);
    }
    ESP_LOGI(TAG, "wallpaper check splash removed - rings/waves should now be visible");
}

// ------------------------------------------------------------------
// Init
// ------------------------------------------------------------------

void ui_locked_init(void)
{
    if (s_started) {
        return;
    }
    s_started = true;

    lv_obj_t *act = lv_screen_active();

    s_scr = lv_obj_create(act);
    lv_obj_set_size(s_scr, LCD_H_RES, LCD_V_RES);
    lv_obj_set_pos(s_scr, 0, 0);
    lv_obj_set_style_bg_color(s_scr, lv_color_black(), 0);
    lv_obj_set_style_border_width(s_scr, 0, 0);
    // The default theme styles plain lv_obj containers with a "card" style
    // that includes large padding. Left in place, every child aligned
    // inside this container (wallpaper, safe area, PIN overlay) is inset
    // by that padding - the whole locked UI sits off-centre (shifted right
    // and up relative to the wallpaper's centred clock rings).
    lv_obj_set_style_pad_all(s_scr, 0, 0);
    lv_obj_clear_flag(s_scr, LV_OBJ_FLAG_SCROLLABLE);

    // Temporary wallpaper (generated from testingWallpaper.svg), behind
    // everything. Rendered straight from flash, no conversion.
    lv_obj_t *wall = lv_image_create(s_scr);
    lv_image_set_src(wall, &wallpaper_locked);
    lv_obj_set_pos(wall, 0, 0);
    lv_obj_set_size(wall, LCD_H_RES, LCD_V_RES);

    // Safe-area container (rounded glass corners) with the tileview.
    lv_obj_t *safe = lv_obj_create(s_scr);
    lv_obj_set_size(safe, LS_W, LS_H);
    lv_obj_set_pos(safe, LS_SAFE_X, LS_SAFE_T);
    lv_obj_set_style_bg_opa(safe, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(safe, 0, 0);
    // Zero the theme card padding too: the tileview and its clock labels
    // centre against this container's content area.
    lv_obj_set_style_pad_all(safe, 0, 0);
    lv_obj_clear_flag(safe, LV_OBJ_FLAG_SCROLLABLE);

    s_tv = lv_tileview_create(safe);
    lv_obj_set_size(s_tv, LS_W, LS_H);
    lv_obj_set_style_bg_opa(s_tv, LV_OPA_TRANSP, 0);
    lv_obj_set_scrollbar_mode(s_tv, LV_SCROLLBAR_MODE_OFF);

    s_tile_home = lv_tileview_add_tile(s_tv, 0, 0, LV_DIR_BOTTOM);
    s_tile_set = lv_tileview_add_tile(s_tv, 0, 1, LV_DIR_TOP);
    lv_obj_set_style_bg_opa(s_tile_home, LV_OPA_TRANSP, 0);
    lv_obj_set_style_bg_opa(s_tile_set, LV_OPA_TRANSP, 0);

    // Home tile: clock, date, battery + steps. Clock and date are centred
    // on the wallpaper's clock rings (screen centre, 205/251): same
    // treatment as the unlocked home page (CENTER with a small vertical
    // offset for each line).
    s_time_label = lv_label_create(s_tile_home);
    lv_obj_set_style_text_font(s_time_label, &lv_font_montserrat_48, 0);
    lv_obj_set_style_text_color(s_time_label, lv_color_white(), 0);
    lv_label_set_text(s_time_label, "--:--");
    lv_obj_align(s_time_label, LV_ALIGN_CENTER, 0, -30);

    s_date_label = lv_label_create(s_tile_home);
    lv_obj_set_style_text_font(s_date_label, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(s_date_label, lv_color_make(190, 190, 190), 0);
    lv_label_set_text(s_date_label, "--");
    lv_obj_align(s_date_label, LV_ALIGN_CENTER, 0, 30);

    s_batt_label = lv_label_create(s_tile_home);
    lv_obj_set_style_text_font(s_batt_label, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_batt_label, lv_color_white(), 0);
    lv_label_set_text(s_batt_label, LV_SYMBOL_BATTERY_EMPTY " --");
    lv_obj_align(s_batt_label, LV_ALIGN_BOTTOM_LEFT, 8, -52);

    s_steps_label = lv_label_create(s_tile_home);
    lv_obj_set_style_text_font(s_steps_label, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_steps_label, lv_color_make(120, 200, 120), 0);
    lv_label_set_text(s_steps_label, "0 steps");
    lv_obj_align(s_steps_label, LV_ALIGN_BOTTOM_LEFT, 8, -20);

    build_settings_tile();

    // Networking (guarded: the unlocked UI inits it on its own boot path).
    if (!s_net_inited) {
        s_net_inited = true;
        if (network_init(net_evt_cb, NULL) != ESP_OK) {
            ESP_LOGW(TAG, "network init failed - Wi-Fi row inactive");
        }
    }

    // Real step tracking (background task boots the BHI260AP).
    if (step_ctl_init() != ESP_OK) {
        ESP_LOGW(TAG, "step tracking unavailable");
    }

    // Services: lock mode + buttons.
    lock_ctl_set_locked_mode(true);
    lock_ctl_set_combo_cb(combo_cb);
    button_ctl_set_home_cb(locked_home_cb);
    button_ctl_set_press_cb(lock_ctl_feed_down);

    s_tick = lv_timer_create(tick_cb, 1000, NULL);
    tick_cb(NULL); // fill immediately

    // TEMPORARY wallpaper-check splash: a bright panel over the wallpaper
    // for ~1.2 s at boot. When it clears, the faint rings/waves of the
    // wallpaper should be visible behind the clock if the image renders.
    // Remove once the wallpaper pipeline is confirmed on hardware.
    lv_obj_t *splash = lv_obj_create(s_scr);
    lv_obj_set_size(splash, LCD_H_RES, LCD_V_RES);
    lv_obj_set_pos(splash, 0, 0);
    lv_obj_set_style_bg_color(splash, lv_color_make(255, 255, 255), 0);
    lv_obj_set_style_bg_opa(splash, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(splash, 0, 0);
    lv_obj_set_style_radius(splash, 0, 0);
    lv_obj_clear_flag(splash, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_move_foreground(splash);
    lv_obj_t *sl = lv_label_create(splash);
    lv_obj_set_style_text_font(sl, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(sl, lv_color_black(), 0);
    lv_label_set_text(sl, "wallpaper check...");
    lv_obj_center(sl);
    s_oneshot = lv_timer_create(splash_done_cb, 1200, splash);
    ESP_LOGI(TAG, "wallpaper check splash shown (1.2 s)");

    // The locked home screen is fully up: clear the boot-crash failsafe so
    // a later runtime crash reboots back into LOCKED mode.
    lock_ctl_rtc()->lockui_fail = 0;
    lock_ctl_rtc()->unlock_req = 0;

    ESP_LOGI(TAG, "Locked UI running (combo: UP UP DOWN DOWN UP, PIN required)");
}

void ui_locked_mark_boot_started(void)
{
    lock_ctl_rtc()->lockui_fail = 1;
}
