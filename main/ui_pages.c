#include "ui_pages.h"
#include "admin_ctl.h"
#include "ble_spam.h"
#include "board_config.h"
#include "board_init.h"
#include "gps_ctl.h"
#include "lora_ctl.h"
#include "meshchat.h"
#include "nfc_ctl.h"
#include "network_ctl.h"
#include "opsec.h"
#include "power_ctl.h"
#include "sd_ctl.h"
#include "time_ctl.h"
#include "ui_meshcore.h"
#include "ui_unlocked.h"
#include "usb_ctl.h"
#include "wifi_tools.h"
#include "hnd_export.h"

#include "esp_log.h"
#include "esp_lvgl_port.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lvgl.h"

static const char *TAG = "UIPAGES";

#define STR_(x) #x
#define EXPAND_STR(x) STR_(x)

// ------------------------------------------------------------
// Shared object refs
// ------------------------------------------------------------
static lv_obj_t *s_scr;             // parent screen
static lv_obj_t *s_shade;
static bool s_shade_open;
static bool s_shade_animating;

static lv_obj_t *s_wifi_page;
static lv_obj_t *s_time_page;
static lv_obj_t *s_power_page;
static lv_obj_t *s_analyzer_page;
static lv_obj_t *s_gps_page;
static lv_obj_t *s_lora_page;
static lv_obj_t *s_nfc_page;
static lv_obj_t *s_deauth_page;       // entry: "Select by channel" / "Select by BSSID"
static lv_obj_t *s_deauth_ch_page;    // channel-mode target selection
static lv_obj_t *s_deauth_bssid_page; // BSSID-mode target selection
static lv_obj_t *s_hnd_page;          // handshake capture target selection
static lv_obj_t *s_beacon_page;
static lv_obj_t *s_beacon_ssid_page;
static lv_obj_t *s_beacon_count_page;
static lv_obj_t *s_blespam_page;
static lv_obj_t *s_mesh_page;

// Wi-Fi page
static lv_obj_t *s_wifi_list;
static lv_obj_t *s_wifi_status;
static int s_wifi_list_ap_count = -1;

// Password modal
static lv_obj_t *s_wifi_modal;
static lv_obj_t *s_wifi_kb;
static lv_obj_t *s_wifi_pwd_ta;
static char s_modal_ssid[33];

// Time page
static lv_obj_t *s_time_clock_label;
static lv_obj_t *s_time_status;
static lv_obj_t *s_time_dd;
static bool s_time_polling;
static int  s_time_poll_count;

// Power page
static lv_obj_t *s_pwr_batt_label;
static lv_obj_t *s_pwr_cold_btn_label;
static bool s_pwr_cold_armed;
static int  s_pwr_cold_timeout;
static lv_obj_t *s_pwr_opsec_label;
static lv_obj_t *s_pwr_wipe_btn_label;
static bool s_pwr_wipe_armed;
static int  s_pwr_wipe_timeout;

// Analyzer page
static lv_obj_t *s_ana_status;
static lv_obj_t *s_ana_list;
static int s_ana_ap_count = -1;

// Admin page (web console toggle)
static lv_obj_t *s_admin_page;
static lv_obj_t *s_adm_toggle;
static lv_obj_t *s_adm_toggle_lbl;
static lv_obj_t *s_adm_info;
static lv_obj_t *s_adm_usb_toggle;
static lv_obj_t *s_adm_usb_toggle_lbl;

// GPS page
static lv_obj_t *s_gps_status;
static lv_obj_t *s_gps_fix;
static lv_obj_t *s_gps_sats;
static lv_obj_t *s_gps_lat;
static lv_obj_t *s_gps_lon;
static lv_obj_t *s_gps_alt;
static lv_obj_t *s_gps_speed;
static lv_obj_t *s_gps_time;

// Shade brightness slider
static lv_obj_t *s_bri_slider;
// Shade auto-sleep (inactivity timeout) switch
static lv_obj_t *s_aslp_switch;

// ------------------------------------------------------------
// Small helpers
// ------------------------------------------------------------
static void page_show(lv_obj_t *page)
{
    ui_shade_close();
    // Only one sub-page on screen at a time: hide the others so a Back
    // press never reveals a stale page underneath.
    lv_obj_t *pages[] = { s_wifi_page, s_time_page, s_power_page,
                          s_analyzer_page, s_gps_page,
                          s_lora_page, s_nfc_page, s_deauth_page,
                          s_deauth_ch_page, s_deauth_bssid_page,
                          s_hnd_page,
                          s_beacon_page,
                          s_beacon_ssid_page, s_beacon_count_page, s_blespam_page,
                          s_mesh_page, s_admin_page };
    for (size_t i = 0; i < sizeof(pages) / sizeof(pages[0]); i++) {
        if (pages[i] && pages[i] != page) {
            lv_obj_add_flag(pages[i], LV_OBJ_FLAG_HIDDEN);
        }
    }
    lv_obj_remove_flag(page, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(page);
}

static void admin_page_refresh(void);

void ui_pages_open_analyzer(void)
{
    if (s_analyzer_page) {
        page_show(s_analyzer_page);
    }
}

void ui_pages_open_gps(void)
{
    if (s_gps_page) {
        page_show(s_gps_page);
    }
}

void ui_pages_open_lora(void)
{
    if (s_lora_page) {
        page_show(s_lora_page);
    }
}

void ui_pages_open_nfc(void)
{
    if (s_nfc_page) {
        page_show(s_nfc_page);
    }
}

void ui_pages_open_deauth(void)
{
    if (s_deauth_page) {
        page_show(s_deauth_page);
    }
}

void ui_pages_open_handshake(void)
{
    if (s_hnd_page) {
        page_show(s_hnd_page);
    }
}

void ui_pages_open_beacon(void)
{
    if (s_beacon_page) {
        page_show(s_beacon_page);
    }
}

void ui_pages_open_ble_spam(void)
{
    if (s_blespam_page) {
        page_show(s_blespam_page);
    }
}

void ui_pages_open_meshchat(void)
{
    if (s_mesh_page) {
        page_show(s_mesh_page);
    }
}

void ui_pages_open_admin(void)
{
    if (s_admin_page) {
        page_show(s_admin_page);
        admin_page_refresh();
    }
}

static void back_btn_cb(lv_event_t *e)
{
    lv_obj_t *page = (lv_obj_t *)lv_event_get_user_data(e);
    if (page) {
        lv_obj_add_flag(page, LV_OBJ_FLAG_HIDDEN);
    }
}

// Back that returns to a parent page (two-level flows like Deauth ->
// mode selection) instead of straight to the home screen.
static void back_to_page_cb(lv_event_t *e)
{
    lv_obj_t *target = (lv_obj_t *)lv_event_get_user_data(e);
    if (target) {
        page_show(target);
    }
}

// Generic full-screen sub-page with a title and a Back button. With
// back_target set, Back returns to that page; otherwise it hides the
// page (returning to whatever is underneath, normally the home screen).
static lv_obj_t *create_sub_page2(const char *title, lv_obj_t *back_target)
{
    lv_obj_t *page = lv_obj_create(s_scr);
    lv_obj_set_size(page, LCD_H_RES, LCD_V_RES);
    lv_obj_set_pos(page, 0, 0);
    lv_obj_set_style_bg_color(page, lv_color_black(), 0);
    lv_obj_set_style_border_width(page, 0, 0);
    lv_obj_set_style_pad_all(page, 16, 0);
    lv_obj_remove_flag(page, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_flex_flow(page, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(page, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(page, 8, 0);
    lv_obj_add_flag(page, LV_OBJ_FLAG_HIDDEN);

    // Title row: Back button + title
    lv_obj_t *head = lv_obj_create(page);
    lv_obj_set_size(head, LCD_H_RES - 32, 44);
    lv_obj_set_style_bg_opa(head, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(head, 0, 0);
    lv_obj_set_style_pad_all(head, 0, 0);
    lv_obj_remove_flag(head, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_flex_flow(head, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(head, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(head, 12, 0);

    lv_obj_t *back = lv_button_create(head);
    lv_obj_set_size(back, 80, 36);
    lv_obj_set_style_bg_color(back, lv_color_make(60, 60, 60), 0);
    lv_obj_set_style_radius(back, 10, 0);
    lv_obj_add_event_cb(back, back_target ? back_to_page_cb : back_btn_cb,
                        LV_EVENT_CLICKED, back_target ? back_target : page);
    lv_obj_t *back_lbl = lv_label_create(back);
    lv_obj_set_style_text_font(back_lbl, &lv_font_montserrat_14, 0);
    lv_label_set_text(back_lbl, "< Back");
    lv_obj_center(back_lbl);

    lv_obj_t *lbl = lv_label_create(head);
    lv_obj_set_style_text_font(lbl, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(lbl, lv_color_white(), 0);
    lv_label_set_text(lbl, title);

    return page;
}

// Same sub-page, but Back just hides it (original behaviour).
static lv_obj_t *create_sub_page(const char *title)
{
    return create_sub_page2(title, NULL);
}

// ------------------------------------------------------------
// Shade (pull-down quick settings)
// ------------------------------------------------------------
static void shade_anim_cb(void *var, int32_t v)
{
    (void)var;
    if (s_shade) {
        lv_obj_set_y(s_shade, v);
    }
}

static void shade_open_ready_cb(lv_anim_t *a)
{
    (void)a;
    s_shade_animating = false;
}

static void shade_close_ready_cb(lv_anim_t *a)
{
    (void)a;
    s_shade_animating = false;
    if (s_shade) {
        lv_obj_add_flag(s_shade, LV_OBJ_FLAG_HIDDEN);
    }
}

static void shade_slide(int32_t from_y, int32_t to_y, lv_anim_ready_cb_t ready)
{
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, s_shade);
    lv_anim_set_exec_cb(&a, shade_anim_cb);
    lv_anim_set_values(&a, from_y, to_y);
    lv_anim_set_duration(&a, 250);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_set_ready_cb(&a, ready);
    lv_anim_start(&a);
}

void ui_shade_open(void)
{
    if (s_shade == NULL || s_shade_open || s_shade_animating) {
        return;
    }
    s_shade_open = true;
    s_shade_animating = true;
    lv_obj_remove_flag(s_shade, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_shade);
    shade_slide(-LCD_V_RES, 0, shade_open_ready_cb);
}

void ui_shade_close(void)
{
    if (s_shade == NULL || !s_shade_open || s_shade_animating) {
        return;
    }
    s_shade_open = false;
    s_shade_animating = true;
    shade_slide(0, -LCD_V_RES, shade_close_ready_cb);
}

bool ui_shade_is_open(void)
{
    return s_shade_open;
}

// Swipe up anywhere on the shade dismisses it.
static void shade_gesture_cb(lv_event_t *e)
{
    (void)e;
    lv_dir_t dir = lv_indev_get_gesture_dir(lv_indev_active());
    if (dir == LV_DIR_TOP) {
        ui_shade_close();
    }
}

static void shade_btn_cb(lv_event_t *e)
{
    int which = (int)(intptr_t)lv_event_get_user_data(e);
    ui_shade_close();
    switch (which) {
    case 0: page_show(s_wifi_page); break;
    case 1: page_show(s_time_page); break;
    case 2: page_show(s_power_page); break;
    case 3: page_show(s_analyzer_page); break;
    case 4: page_show(s_gps_page); break;
    case 5: // Sleep shortcut: close overlays, then screen off + light sleep.
        ui_pages_close_overlays();
        power_screen_sleep();
        break;
    default: break;
    }
}

static lv_obj_t *create_shade_button(const char *icon, const char *label, int which,
                                     lv_obj_t *parent, int x, int y)
{
    lv_obj_t *btn = lv_button_create(parent);
    lv_obj_set_size(btn, 110, 110);
    lv_obj_set_pos(btn, x, y);
    lv_obj_set_style_bg_color(btn, lv_color_make(50, 50, 50), 0);
    lv_obj_set_style_bg_color(btn, lv_color_make(80, 80, 80), LV_STATE_PRESSED);
    lv_obj_set_style_radius(btn, 20, 0);
    lv_obj_add_event_cb(btn, shade_btn_cb, LV_EVENT_CLICKED, (void *)(intptr_t)which);

    lv_obj_t *ic = lv_label_create(btn);
    lv_obj_set_style_text_font(ic, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(ic, lv_color_white(), 0);
    lv_label_set_text(ic, icon);
    lv_obj_align(ic, LV_ALIGN_CENTER, 0, -15);

    lv_obj_t *lbl = lv_label_create(btn);
    lv_obj_set_style_text_font(lbl, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(lbl, lv_color_make(190, 190, 190), 0);
    lv_label_set_text(lbl, label);
    lv_obj_align(lbl, LV_ALIGN_CENTER, 0, 20);

    return btn;
}

static void bri_slider_cb(lv_event_t *e)
{
    (void)e;
    power_set_brightness((uint8_t)lv_slider_get_value(s_bri_slider));
}

static void aslp_switch_cb(lv_event_t *e)
{
    (void)e;
    power_ctl_autosleep_set_enabled(
        lv_obj_has_state(s_aslp_switch, LV_STATE_CHECKED));
}

static void create_shade(void)
{
    s_shade = lv_obj_create(s_scr);
    lv_obj_set_size(s_shade, LCD_H_RES, LCD_V_RES);
    lv_obj_set_pos(s_shade, 0, -LCD_V_RES);
    lv_obj_set_style_bg_color(s_shade, lv_color_black(), 0);
    // Semi-transparent black: dims the page behind the shade.
    lv_obj_set_style_bg_opa(s_shade, LV_OPA_80, 0);
    lv_obj_set_style_border_width(s_shade, 0, 0);
    lv_obj_set_style_pad_all(s_shade, 16, 0);
    lv_obj_remove_flag(s_shade, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_shade, LV_OBJ_FLAG_HIDDEN);

    lv_obj_t *title = lv_label_create(s_shade);
    lv_obj_set_style_text_font(title, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(title, lv_color_white(), 0);
    lv_label_set_text(title, "Quick Settings");
    lv_obj_align(title, LV_ALIGN_TOP_LEFT, 0, 10);

    lv_obj_t *close = lv_button_create(s_shade);
    lv_obj_set_size(close, 56, 36);
    lv_obj_set_style_bg_color(close, lv_color_make(60, 60, 60), 0);
    lv_obj_set_style_radius(close, 10, 0);
    lv_obj_align(close, LV_ALIGN_TOP_RIGHT, 0, 6);
    lv_obj_add_event_cb(close, (lv_event_cb_t)ui_shade_close, LV_EVENT_CLICKED, NULL);
    lv_obj_t *close_lbl = lv_label_create(close);
    lv_obj_set_style_text_font(close_lbl, &lv_font_montserrat_16, 0);
    lv_label_set_text(close_lbl, "X");
    lv_obj_center(close_lbl);

    // Two rows of three launcher buttons, centered.
    int x0 = 16;
    int x1 = (LCD_H_RES - 110) / 2;
    int x2 = LCD_H_RES - 110 - 16;
    create_shade_button("WF",  "Wi-Fi",    0, s_shade, x0, 60);
    create_shade_button("CLK", "Time",     1, s_shade, x1, 60);
    create_shade_button("PWR", "Power",    2, s_shade, x2, 60);
    create_shade_button("ANT", "Analyzer", 3, s_shade, x0, 180);
    create_shade_button("GPS", "GPS",      4, s_shade, x1, 180);
    create_shade_button("SLP", "Sleep",    5, s_shade, x2, 180);

    // Brightness slider (CO5300 internal brightness register).
    lv_obj_t *bri_lbl = lv_label_create(s_shade);
    lv_obj_set_style_text_font(bri_lbl, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(bri_lbl, lv_color_make(160, 160, 160), 0);
    lv_label_set_text(bri_lbl, "Brightness");
    lv_obj_align(bri_lbl, LV_ALIGN_TOP_LEFT, 16, 312);

    s_bri_slider = lv_slider_create(s_shade);
    lv_obj_set_size(s_bri_slider, LCD_H_RES - 32, 12);
    lv_obj_align(s_bri_slider, LV_ALIGN_TOP_MID, 0, 340);
    lv_slider_set_range(s_bri_slider, 1, 100);
    lv_slider_set_value(s_bri_slider, power_get_brightness(), LV_ANIM_OFF);
    lv_obj_add_event_cb(s_bri_slider, bri_slider_cb, LV_EVENT_VALUE_CHANGED, NULL);

    // Auto-sleep (15 s inactivity timeout) on/off, e.g. while reading the
    // Logs console. Persisted in NVS by power_ctl.
    lv_obj_t *as_lbl = lv_label_create(s_shade);
    lv_obj_set_style_text_font(as_lbl, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(as_lbl, lv_color_make(160, 160, 160), 0);
    lv_label_set_text(as_lbl, "Auto-sleep (15 s inactivity)");
    lv_obj_align(as_lbl, LV_ALIGN_TOP_LEFT, 16, 376);

    s_aslp_switch = lv_switch_create(s_shade);
    lv_obj_set_size(s_aslp_switch, 52, 28);
    lv_obj_align(s_aslp_switch, LV_ALIGN_TOP_RIGHT, -16, 370);
    if (power_ctl_autosleep_is_enabled()) {
        lv_obj_add_state(s_aslp_switch, LV_STATE_CHECKED);
    }
    lv_obj_add_event_cb(s_aslp_switch, aslp_switch_cb, LV_EVENT_VALUE_CHANGED, NULL);

    lv_obj_t *hint = lv_label_create(s_shade);
    lv_obj_set_style_text_font(hint, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(hint, lv_color_make(120, 120, 120), 0);
    lv_label_set_text(hint, "Swipe up to close");
    lv_obj_align(hint, LV_ALIGN_BOTTOM_MID, 0, -20);

    lv_obj_add_event_cb(s_shade, shade_gesture_cb, LV_EVENT_GESTURE, NULL);
}

void ui_pages_close_overlays(void)
{
    ui_shade_close();
    if (s_wifi_page) lv_obj_add_flag(s_wifi_page, LV_OBJ_FLAG_HIDDEN);
    if (s_time_page) lv_obj_add_flag(s_time_page, LV_OBJ_FLAG_HIDDEN);
    if (s_power_page) lv_obj_add_flag(s_power_page, LV_OBJ_FLAG_HIDDEN);
    if (s_analyzer_page) lv_obj_add_flag(s_analyzer_page, LV_OBJ_FLAG_HIDDEN);
    if (s_gps_page) lv_obj_add_flag(s_gps_page, LV_OBJ_FLAG_HIDDEN);
    if (s_lora_page) lv_obj_add_flag(s_lora_page, LV_OBJ_FLAG_HIDDEN);
    if (s_nfc_page) lv_obj_add_flag(s_nfc_page, LV_OBJ_FLAG_HIDDEN);
    if (s_deauth_page) lv_obj_add_flag(s_deauth_page, LV_OBJ_FLAG_HIDDEN);
    if (s_deauth_ch_page) lv_obj_add_flag(s_deauth_ch_page, LV_OBJ_FLAG_HIDDEN);
    if (s_deauth_bssid_page) lv_obj_add_flag(s_deauth_bssid_page, LV_OBJ_FLAG_HIDDEN);
    if (s_hnd_page) lv_obj_add_flag(s_hnd_page, LV_OBJ_FLAG_HIDDEN);
    if (s_beacon_page) lv_obj_add_flag(s_beacon_page, LV_OBJ_FLAG_HIDDEN);
    if (s_beacon_ssid_page) lv_obj_add_flag(s_beacon_ssid_page, LV_OBJ_FLAG_HIDDEN);
    if (s_beacon_count_page) lv_obj_add_flag(s_beacon_count_page, LV_OBJ_FLAG_HIDDEN);
    if (s_blespam_page) lv_obj_add_flag(s_blespam_page, LV_OBJ_FLAG_HIDDEN);
    if (s_mesh_page) lv_obj_add_flag(s_mesh_page, LV_OBJ_FLAG_HIDDEN);
    if (s_admin_page) lv_obj_add_flag(s_admin_page, LV_OBJ_FLAG_HIDDEN);
    // Call ui_meshcore_exit if the MeshCore screen is open
    if (ui_meshcore_is_open()) {
        ui_meshcore_exit();
    }
}

// ------------------------------------------------------------
// Wi-Fi setup page
// ------------------------------------------------------------
static void wifi_row_cb(lv_event_t *e);
static void analyzer_rebuild_list(void);

static void wifi_scan_btn_cb(lv_event_t *e)
{
    (void)e;
    // Toggle: off -> start Wi-Fi + auto-scan; on -> stop.
    network_wifi_toggle();
}

static void wifi_rebuild_list(void)
{
    if (s_wifi_list == NULL) {
        return;
    }
    lv_obj_clean(s_wifi_list);

    wifi_ap_record_t aps[NETWORK_MAX_APS];
    int n = network_wifi_get_aps(aps, NETWORK_MAX_APS);
    if (n == 0) {
        lv_obj_t *lbl = lv_label_create(s_wifi_list);
        lv_obj_set_style_text_font(lbl, &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(lbl, lv_color_make(130, 130, 130), 0);
        lv_label_set_text(lbl, "No networks. Tap Scan.");
        return;
    }
    for (int i = 0; i < n; i++) {
        char ssid[33];
        memcpy(ssid, aps[i].ssid, 32);
        ssid[32] = '\0';
        if (!ssid[0]) {
            snprintf(ssid, sizeof(ssid), "(hidden)");
        }
        bool open = aps[i].authmode == WIFI_AUTH_OPEN;

        lv_obj_t *row = lv_button_create(s_wifi_list);
        lv_obj_set_size(row, LCD_H_RES - 64, 44);
        lv_obj_set_style_bg_color(row, lv_color_make(35, 35, 35), 0);
        lv_obj_set_style_bg_color(row, lv_color_make(65, 65, 65), LV_STATE_PRESSED);
        lv_obj_set_style_radius(row, 8, 0);
        // Store the record index; the modal reads the SSID from it.
        lv_obj_add_event_cb(row, wifi_row_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);

        lv_obj_t *lbl = lv_label_create(row);
        lv_obj_set_style_text_font(lbl, &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(lbl, lv_color_white(), 0);
        lv_label_set_text_fmt(lbl, "%s%s", ssid, open ? "" : " *");
        lv_obj_align(lbl, LV_ALIGN_LEFT_MID, 8, 0);

        lv_obj_t *rssi = lv_label_create(row);
        lv_obj_set_style_text_font(rssi, &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(rssi, lv_color_make(150, 150, 150), 0);
        lv_label_set_text_fmt(rssi, "%d dBm", aps[i].rssi);
        lv_obj_align(rssi, LV_ALIGN_RIGHT_MID, -8, 0);
    }
}

// ------------------------------------------------------------
// Password modal (SSID -> keyboard -> WPA2 connect)
// ------------------------------------------------------------

// ------------------------------------------------------------
// Password modal callbacks (objects created in create_wifi_page)
// ------------------------------------------------------------
static void modal_close(void)
{
    if (s_wifi_modal) {
        lv_obj_add_flag(s_wifi_modal, LV_OBJ_FLAG_HIDDEN);
    }
}

static void modal_cancel_cb(lv_event_t *e)
{
    (void)e;
    modal_close();
}

static void modal_connect_cb(lv_event_t *e)
{
    (void)e;
    const char *pwd = lv_textarea_get_text(s_wifi_pwd_ta);
    network_wifi_connect(s_modal_ssid, pwd ? pwd : "");
    modal_close();
}

static void pwd_ta_clicked_cb(lv_event_t *e)
{
    (void)e;
    lv_keyboard_set_textarea(s_wifi_kb, s_wifi_pwd_ta);
}

static void wifi_row_cb(lv_event_t *e)
{
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    wifi_ap_record_t aps[NETWORK_MAX_APS];
    int n = network_wifi_get_aps(aps, NETWORK_MAX_APS);
    if (idx < 0 || idx >= n) {
        return;
    }
    memcpy(s_modal_ssid, aps[idx].ssid, 32);
    s_modal_ssid[32] = '\0';
    if (!s_modal_ssid[0]) {
        snprintf(s_modal_ssid, sizeof(s_modal_ssid), "(hidden)");
    }

    lv_obj_remove_flag(s_wifi_modal, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_wifi_modal);
    lv_textarea_set_text(s_wifi_pwd_ta, "");
    lv_keyboard_set_textarea(s_wifi_kb, s_wifi_pwd_ta);
}

static void create_wifi_page(void)
{
    s_wifi_page = create_sub_page("Wi-Fi Setup");

    s_wifi_status = lv_label_create(s_wifi_page);
    lv_obj_set_style_text_font(s_wifi_status, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_wifi_status, lv_color_make(160, 160, 160), 0);
    lv_label_set_text(s_wifi_status, "Wi-Fi off");

    lv_obj_t *scan = lv_button_create(s_wifi_page);
    lv_obj_set_size(scan, 160, 40);
    lv_obj_set_style_bg_color(scan, lv_color_make(60, 60, 60), 0);
    lv_obj_add_event_cb(scan, wifi_scan_btn_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *scan_lbl = lv_label_create(scan);
    lv_obj_set_style_text_font(scan_lbl, &lv_font_montserrat_14, 0);
    lv_label_set_text(scan_lbl, "Scan networks");
    lv_obj_center(scan_lbl);

    s_wifi_list = lv_obj_create(s_wifi_page);
    lv_obj_set_size(s_wifi_list, LCD_H_RES - 32, LCD_V_RES - 200);
    lv_obj_set_style_bg_color(s_wifi_list, lv_color_black(), 0);
    lv_obj_set_style_border_width(s_wifi_list, 0, 0);
    lv_obj_set_style_pad_all(s_wifi_list, 8, 0);
    lv_obj_set_scroll_dir(s_wifi_list, LV_DIR_VER);
    lv_obj_set_flex_flow(s_wifi_list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(s_wifi_list, 6, 0);

    // Password modal (hidden): dim + SSID + textarea + keyboard + buttons
    s_wifi_modal = lv_obj_create(s_scr);
    lv_obj_set_size(s_wifi_modal, LCD_H_RES, LCD_V_RES);
    lv_obj_set_style_bg_color(s_wifi_modal, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(s_wifi_modal, LV_OPA_90, 0);
    lv_obj_set_style_border_width(s_wifi_modal, 0, 0);
    lv_obj_remove_flag(s_wifi_modal, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_wifi_modal, LV_OBJ_FLAG_HIDDEN);

    lv_obj_t *mlabel = lv_label_create(s_wifi_modal);
    lv_obj_set_style_text_font(mlabel, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(mlabel, lv_color_white(), 0);
    lv_label_set_text(mlabel, "Password:");
    lv_obj_align(mlabel, LV_ALIGN_TOP_LEFT, 16, 16);

    lv_obj_t *mlabel2 = lv_label_create(s_wifi_modal);
    lv_obj_set_style_text_font(mlabel2, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(mlabel2, lv_color_make(150, 150, 150), 0);
    lv_label_set_text(mlabel2, s_modal_ssid);
    lv_obj_align(mlabel2, LV_ALIGN_TOP_LEFT, 16, 40);

    s_wifi_pwd_ta = lv_textarea_create(s_wifi_modal);
    lv_obj_set_size(s_wifi_pwd_ta, LCD_H_RES - 32, 44);
    lv_obj_align(s_wifi_pwd_ta, LV_ALIGN_TOP_MID, 0, 66);
    lv_textarea_set_one_line(s_wifi_pwd_ta, true);
    lv_textarea_set_password_mode(s_wifi_pwd_ta, false);
    lv_obj_add_event_cb(s_wifi_pwd_ta, pwd_ta_clicked_cb, LV_EVENT_CLICKED, NULL);

    s_wifi_kb = lv_keyboard_create(s_wifi_modal);
    lv_obj_set_size(s_wifi_kb, LCD_H_RES, 200);
    lv_obj_align(s_wifi_kb, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_keyboard_set_textarea(s_wifi_kb, s_wifi_pwd_ta);

    lv_obj_t *mconn = lv_button_create(s_wifi_modal);
    lv_obj_set_size(mconn, 150, 40);
    lv_obj_align(mconn, LV_ALIGN_TOP_RIGHT, -16, 16);
    lv_obj_set_style_bg_color(mconn, lv_color_make(0, 100, 0), 0);
    lv_obj_add_event_cb(mconn, modal_connect_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *mconn_lbl = lv_label_create(mconn);
    lv_label_set_text(mconn_lbl, "Connect");
    lv_obj_center(mconn_lbl);

    lv_obj_t *mcancel = lv_button_create(s_wifi_modal);
    lv_obj_set_size(mcancel, 90, 40);
    lv_obj_align(mcancel, LV_ALIGN_TOP_MID, 90, 16);
    lv_obj_set_style_bg_color(mcancel, lv_color_make(90, 60, 60), 0);
    lv_obj_add_event_cb(mcancel, modal_cancel_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *mcancel_lbl = lv_label_create(mcancel);
    lv_label_set_text(mcancel_lbl, "Cancel");
    lv_obj_center(mcancel_lbl);
}

void ui_pages_net_state(const net_state_t *st)
{
    if (lvgl_port_lock(1000)) {
        if (s_wifi_status) {
            if (!st->wifi_active) {
                lv_label_set_text(s_wifi_status, "Wi-Fi off");
            } else if (st->wifi_connecting) {
                lv_label_set_text_fmt(s_wifi_status, "Connecting to %s...", s_modal_ssid);
            } else if (st->wifi_connected) {
                lv_label_set_text_fmt(s_wifi_status, "Connected (%s)", st->wifi_ip);
            } else if (st->wifi_connect_failed) {
                lv_label_set_text(s_wifi_status, "Connect failed - wrong password?");
            } else if (st->wifi_scanning) {
                lv_label_set_text(s_wifi_status, "Scanning...");
            } else {
                lv_label_set_text_fmt(s_wifi_status, "%d networks found", st->wifi_ap_count);
            }
        }
        // Rebuild the lists once per completed scan.
        if (s_wifi_list_ap_count != st->wifi_ap_count && !st->wifi_scanning) {
            s_wifi_list_ap_count = st->wifi_ap_count;
            wifi_rebuild_list();
        }
        if (s_ana_ap_count != st->wifi_ap_count && !st->wifi_scanning) {
            s_ana_ap_count = st->wifi_ap_count;
            if (s_ana_status) {
                if (!st->wifi_active) {
                    lv_label_set_text(s_ana_status, "Wi-Fi off - Rescan to start");
                } else {
                    lv_label_set_text_fmt(s_ana_status, "%d networks found",
                                          st->wifi_ap_count);
                }
            }
            analyzer_rebuild_list();
        }
        lvgl_port_unlock();
    }
}

// ------------------------------------------------------------
// Time & timezone page
// ------------------------------------------------------------
static void time_resync_cb(lv_event_t *e)
{
    (void)e;
    esp_err_t err = time_ctl_resync();
    if (err != ESP_OK) {
        if (s_time_status) {
            lv_label_set_text(s_time_status, "No Wi-Fi - connect first (Wi-Fi page)");
        }
        ui_log_append("Time: resync needs Wi-Fi");
        return;
    }
    if (s_time_status) {
        lv_label_set_text(s_time_status, "Syncing via SNTP...");
    }
    s_time_polling = true;
    s_time_poll_count = 0;
}

static void time_dd_cb(lv_event_t *e)
{
    lv_obj_t *dd = lv_event_get_target(e);
    time_ctl_set_timezone(lv_dropdown_get_selected(dd));
}

static void time_refresh(void)
{
    if (s_time_clock_label) {
        time_t now = time(NULL);
        struct tm lt;
        localtime_r(&now, &lt);
        char buf[24];
        strftime(buf, sizeof(buf), "%H:%M:%S", &lt);
        lv_label_set_text(s_time_clock_label, buf);
    }
    if (s_time_polling) {
        if (time_ctl_is_synced()) {
            s_time_polling = false;
            if (s_time_status) {
                lv_label_set_text(s_time_status, "Synced (RTC updated)");
            }
        } else if (++s_time_poll_count > 20) { // ~10 s timeout
            s_time_polling = false;
            if (s_time_status) {
                lv_label_set_text(s_time_status, "Sync timed out");
            }
        }
    }
}

static void create_time_page(void)
{
    s_time_page = create_sub_page("Time & Timezone");

    s_time_clock_label = lv_label_create(s_time_page);
    lv_obj_set_style_text_font(s_time_clock_label, &lv_font_montserrat_48, 0);
    lv_obj_set_style_text_color(s_time_clock_label, lv_color_white(), 0);
    lv_label_set_text(s_time_clock_label, "--:--:--");

    lv_obj_t *dd_label = lv_label_create(s_time_page);
    lv_obj_set_style_text_font(dd_label, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(dd_label, lv_color_make(150, 150, 150), 0);
    lv_label_set_text(dd_label, "Timezone:");

    s_time_dd = lv_dropdown_create(s_time_page);
    lv_obj_set_size(s_time_dd, LCD_H_RES - 64, 44);
    for (int i = 0; i < time_ctl_tz_count(); i++) {
        lv_dropdown_add_option(s_time_dd, time_ctl_tz_label(i), i);
    }
    lv_dropdown_set_selected(s_time_dd, time_ctl_get_timezone());
    lv_obj_add_event_cb(s_time_dd, time_dd_cb, LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_set_style_text_font(s_time_dd, &lv_font_montserrat_14, 0);

    lv_obj_t *sync = lv_button_create(s_time_page);
    lv_obj_set_size(sync, 260, 44);
    lv_obj_set_style_bg_color(sync, lv_color_make(0, 90, 0), 0);
    lv_obj_add_event_cb(sync, time_resync_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *sync_lbl = lv_label_create(sync);
    lv_obj_set_style_text_font(sync_lbl, &lv_font_montserrat_14, 0);
    lv_label_set_text(sync_lbl, "Resync via Wi-Fi (SNTP)");
    lv_obj_center(sync_lbl);

    s_time_status = lv_label_create(s_time_page);
    lv_obj_set_style_text_font(s_time_status, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_time_status, lv_color_make(160, 160, 160), 0);
    lv_label_set_text(s_time_status, "");
}

// ------------------------------------------------------------
// Power page
// ------------------------------------------------------------
static void pwr_sleep_cb(lv_event_t *e)
{
    (void)e;
    ui_pages_close_overlays();
    power_screen_sleep();
}

static void pwr_shutdown_cb(lv_event_t *e)
{
    (void)e;
    power_shutdown(true);
}

static void pwr_cold_cb(lv_event_t *e)
{
    (void)e;
    if (!s_pwr_cold_armed) {
        s_pwr_cold_armed = true;
        s_pwr_cold_timeout = 10; // ~5 s at 500 ms tick
        if (s_pwr_cold_btn_label) {
            lv_label_set_text(s_pwr_cold_btn_label, "Tap again to confirm");
        }
        return;
    }
    s_pwr_cold_armed = false;
    power_shutdown(false);
}

// --- OpSec (Power page) ------------------------------------
static void pwr_rotate_mac_cb(lv_event_t *e)
{
    (void)e;
    opsec_rotate_now();
}

static void pwr_wipe_cb(lv_event_t *e)
{
    (void)e;
    if (!s_pwr_wipe_armed) {
        s_pwr_wipe_armed = true;
        s_pwr_wipe_timeout = 10; // ~5 s at 500 ms tick
        if (s_pwr_wipe_btn_label) {
            lv_label_set_text(s_pwr_wipe_btn_label, "Tap again to CONFIRM wipe");
        }
        return;
    }
    opsec_panic_wipe(); // erases NVS + reboots (does not return)
}

static void power_refresh(void)
{
    if (s_pwr_cold_armed && --s_pwr_cold_timeout <= 0) {
        s_pwr_cold_armed = false;
        if (s_pwr_cold_btn_label) {
            lv_label_set_text(s_pwr_cold_btn_label, "Cold shutdown (battery cut)");
        }
    }
    if (s_pwr_batt_label) {
        board_battery_info_t b = { 0 };
        if (board_battery_get(&b) == ESP_OK && b.valid) {
            lv_label_set_text_fmt(s_pwr_batt_label, "Battery %u%%%s%s",
                                  b.percent,
                                  b.charging ? "  -  Charging" : "",
                                  b.usb_connected ? "  (USB)" : "");
        } else {
            lv_label_set_text(s_pwr_batt_label, "Battery: --");
        }
    }
    if (s_pwr_opsec_label) {
        lv_label_set_text_fmt(s_pwr_opsec_label, "Identity %s%s",
                              opsec_mac_string(),
                              opsec_rolling_mac_enabled()
                                  ? " (rolling: ON)"
                                  : " (rolling: OFF)");
    }
    if (s_pwr_wipe_armed && --s_pwr_wipe_timeout <= 0) {
        s_pwr_wipe_armed = false;
        if (s_pwr_wipe_btn_label) {
            lv_label_set_text(s_pwr_wipe_btn_label, "Panic wipe (erase NVS)");
        }
    }
}

static void create_power_page(void)
{
    s_power_page = create_sub_page("Power");

    s_pwr_batt_label = lv_label_create(s_power_page);
    lv_obj_set_style_text_font(s_pwr_batt_label, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_pwr_batt_label, lv_color_white(), 0);
    lv_label_set_text(s_pwr_batt_label, "Battery: --");

    struct {
        const char *text;
        const char *sub;
        lv_event_cb_t cb;
        uint32_t color;
    } rows[] = {
        { "Sleep (screen off)",     "Wake: touch, or hold BOOT",   pwr_sleep_cb,    0x203040 },
        { "Shutdown (RTC keeps)",   "Wake: hold BOOT button ~1 s", pwr_shutdown_cb, 0x403020 },
        { "Cold shutdown (cut)",    "Wake: reconnect USB power",   pwr_cold_cb,     0x402020 },
    };
    for (int i = 0; i < 3; i++) {
        lv_obj_t *btn = lv_button_create(s_power_page);
        lv_obj_set_size(btn, LCD_H_RES - 64, 64);
        lv_obj_set_style_bg_color(btn, lv_color_hex(rows[i].color), 0);
        lv_obj_set_style_radius(btn, 12, 0);
        lv_obj_add_event_cb(btn, rows[i].cb, LV_EVENT_CLICKED, NULL);

        lv_obj_t *lbl = lv_label_create(btn);
        lv_obj_set_style_text_font(lbl, &lv_font_montserrat_16, 0);
        lv_obj_set_style_text_color(lbl, lv_color_white(), 0);
        lv_label_set_text(lbl, rows[i].text);
        lv_obj_align(lbl, LV_ALIGN_CENTER, 0, -12);

        lv_obj_t *sub = lv_label_create(btn);
        lv_obj_set_style_text_font(sub, &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(sub, lv_color_make(160, 160, 160), 0);
        lv_label_set_text(sub, rows[i].sub);
        lv_obj_align(sub, LV_ALIGN_CENTER, 0, 14);

        if (i == 2) {
            s_pwr_cold_btn_label = lbl;
        }
    }

    // --- OpSec / privacy section -------------------------------
    s_pwr_opsec_label = lv_label_create(s_power_page);
    lv_obj_set_style_text_font(s_pwr_opsec_label, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_pwr_opsec_label, lv_color_make(120, 200, 120), 0);
    lv_label_set_text(s_pwr_opsec_label, "Identity -- (rolling: --)");

    lv_obj_t *rot = lv_button_create(s_power_page);
    lv_obj_set_size(rot, LCD_H_RES - 64, 48);
    lv_obj_set_style_bg_color(rot, lv_color_make(25, 45, 60), 0);
    lv_obj_set_style_radius(rot, 12, 0);
    lv_obj_add_event_cb(rot, pwr_rotate_mac_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *rot_lbl = lv_label_create(rot);
    lv_obj_set_style_text_font(rot_lbl, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(rot_lbl, lv_color_white(), 0);
    lv_label_set_text(rot_lbl, "Rotate identity now");
    lv_obj_center(rot_lbl);

    lv_obj_t *wipe = lv_button_create(s_power_page);
    lv_obj_set_size(wipe, LCD_H_RES - 64, 48);
    lv_obj_set_style_bg_color(wipe, lv_color_make(90, 25, 25), 0);
    lv_obj_set_style_radius(wipe, 12, 0);
    lv_obj_add_event_cb(wipe, pwr_wipe_cb, LV_EVENT_CLICKED, NULL);
    s_pwr_wipe_btn_label = lv_label_create(wipe);
    lv_obj_set_style_text_font(s_pwr_wipe_btn_label, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_pwr_wipe_btn_label, lv_color_white(), 0);
    lv_label_set_text(s_pwr_wipe_btn_label, "Panic wipe (erase NVS)");
    lv_obj_center(s_pwr_wipe_btn_label);
}

// ------------------------------------------------------------
// Wi-Fi Analyzer page (passive scan analysis: channel usage + signal)
// ------------------------------------------------------------
static void ana_rescan_cb(lv_event_t *e)
{
    (void)e;
    network_wifi_scan_request();
}

static void analyzer_rebuild_list(void)
{
    if (s_ana_list == NULL) {
        return;
    }
    lv_obj_clean(s_ana_list);

    wifi_ap_record_t aps[NETWORK_MAX_APS];
    int n = network_wifi_get_aps(aps, NETWORK_MAX_APS);

    // Per-channel histogram (2.4 GHz channels 1..13): AP count + best RSSI.
    int count[14] = { 0 };
    int best[14] = { 0 };
    for (int i = 0; i < n; i++) {
        int ch = aps[i].primary;
        if (ch < 1 || ch > 13) {
            continue;
        }
        if (count[ch] == 0 || aps[i].rssi > best[ch]) {
            best[ch] = aps[i].rssi;
        }
        count[ch]++;
    }

    // Rows for channels that have APs, busiest first (insertion sort over
    // at most 13 entries).
    int order[14];
    int m = 0;
    for (int ch = 1; ch <= 13; ch++) {
        if (count[ch] > 0) {
            order[m++] = ch;
        }
    }
    for (int i = 1; i < m; i++) {
        int c = order[i];
        int j = i - 1;
        while (j >= 0 && count[order[j]] < count[c]) {
            order[j + 1] = order[j];
            j--;
        }
        order[j + 1] = c;
    }

    if (n == 0) {
        lv_obj_t *lbl = lv_label_create(s_ana_list);
        lv_obj_set_style_text_font(lbl, &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(lbl, lv_color_make(130, 130, 130), 0);
        lv_label_set_text(lbl, "No scan data. Tap Rescan.");
        return;
    }

    for (int i = 0; i < m; i++) {
        int ch = order[i];
        lv_obj_t *row = lv_obj_create(s_ana_list);
        lv_obj_set_size(row, LCD_H_RES - 64, 40);
        lv_obj_set_style_bg_color(row, lv_color_make(25, 25, 25), 0);
        lv_obj_set_style_border_width(row, 0, 0);
        lv_obj_set_style_radius(row, 8, 0);
        lv_obj_set_style_pad_all(row, 6, 0);
        lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);

        lv_obj_t *ch_lbl = lv_label_create(row);
        lv_obj_set_style_text_font(ch_lbl, &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(ch_lbl, lv_color_white(), 0);
        lv_label_set_text_fmt(ch_lbl, "ch %-2d", ch);
        lv_obj_align(ch_lbl, LV_ALIGN_LEFT_MID, 0, 0);

        lv_obj_t *bar = lv_obj_create(row);
        lv_obj_set_size(bar, 8 + count[ch] * 14, 14);
        lv_obj_align(bar, LV_ALIGN_LEFT_MID, 60, 0);
        lv_obj_set_style_bg_color(bar, lv_color_make(60, 130, 200), 0);
        lv_obj_set_style_border_width(bar, 0, 0);
        lv_obj_set_style_radius(bar, 3, 0);
        lv_obj_remove_flag(bar, LV_OBJ_FLAG_SCROLLABLE);

        lv_obj_t *info = lv_label_create(row);
        lv_obj_set_style_text_font(info, &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(info, lv_color_make(150, 150, 150), 0);
        lv_label_set_text_fmt(info, "%d AP%s  best %d dBm",
                              count[ch], count[ch] == 1 ? "" : "s", best[ch]);
        lv_obj_align(info, LV_ALIGN_RIGHT_MID, 0, 0);
    }
}

static void create_analyzer_page(void)
{
    s_analyzer_page = create_sub_page("Wi-Fi Analyzer");

    lv_obj_t *head = lv_obj_create(s_analyzer_page);
    lv_obj_set_size(head, LCD_H_RES - 32, 40);
    lv_obj_set_style_bg_opa(head, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(head, 0, 0);
    lv_obj_set_style_pad_all(head, 0, 0);
    lv_obj_remove_flag(head, LV_OBJ_FLAG_SCROLLABLE);

    s_ana_status = lv_label_create(head);
    lv_obj_set_style_text_font(s_ana_status, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_ana_status, lv_color_make(160, 160, 160), 0);
    lv_label_set_text(s_ana_status, "Passive scan - no data");
    lv_obj_align(s_ana_status, LV_ALIGN_LEFT_MID, 0, 0);

    lv_obj_t *rescan = lv_button_create(head);
    lv_obj_set_size(rescan, 100, 34);
    lv_obj_align(rescan, LV_ALIGN_RIGHT_MID, 0, 0);
    lv_obj_set_style_bg_color(rescan, lv_color_make(60, 60, 60), 0);
    lv_obj_add_event_cb(rescan, ana_rescan_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *rescan_lbl = lv_label_create(rescan);
    lv_obj_set_style_text_font(rescan_lbl, &lv_font_montserrat_14, 0);
    lv_label_set_text(rescan_lbl, "Rescan");
    lv_obj_center(rescan_lbl);

    s_ana_list = lv_obj_create(s_analyzer_page);
    lv_obj_set_size(s_ana_list, LCD_H_RES - 32, LCD_V_RES - 210);
    lv_obj_set_style_bg_color(s_ana_list, lv_color_black(), 0);
    lv_obj_set_style_border_width(s_ana_list, 0, 0);
    lv_obj_set_style_pad_all(s_ana_list, 8, 0);
    lv_obj_set_scroll_dir(s_ana_list, LV_DIR_VER);
    lv_obj_set_flex_flow(s_ana_list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(s_ana_list, 6, 0);
}

// ------------------------------------------------------------
// GPS page (external NMEA receiver on UART1)
// ------------------------------------------------------------
static void gps_refresh(void)
{
    gps_info_t g = gps_ctl_get();
    char buf[40];

    if (!g.seen_receiver) {
        if (s_gps_status) {
            lv_label_set_text(s_gps_status,
                              "No NMEA data on UART" EXPAND_STR(GPS_UART_TX_PIN)
                              "/" EXPAND_STR(GPS_UART_RX_PIN)
                              " (on-board MIA-M10Q). Waiting...");
        }
        return;
    }
    if (s_gps_status) {
        lv_label_set_text(s_gps_status, g.has_fix ? "Fix acquired" : "Searching for fix...");
    }

    if (s_gps_fix) {
        lv_label_set_text(s_gps_fix, g.has_fix ? "YES" : "no");
    }
    if (s_gps_sats) {
        lv_label_set_text_fmt(s_gps_sats, "%d", g.satellites);
    }
    if (s_gps_lat) {
        snprintf(buf, sizeof(buf), "%.6f", g.lat);
        lv_label_set_text(s_gps_lat, buf);
    }
    if (s_gps_lon) {
        snprintf(buf, sizeof(buf), "%.6f", g.lon);
        lv_label_set_text(s_gps_lon, buf);
    }
    if (s_gps_alt) {
        snprintf(buf, sizeof(buf), "%.1f m", (double)g.altitude_m);
        lv_label_set_text(s_gps_alt, buf);
    }
    if (s_gps_speed) {
        snprintf(buf, sizeof(buf), "%.1f km/h", (double)g.speed_kmh);
        lv_label_set_text(s_gps_speed, buf);
    }
    if (s_gps_time) {
        snprintf(buf, sizeof(buf), "%02d:%02d:%02d UTC",
                 g.utc_hour, g.utc_min, g.utc_sec);
        lv_label_set_text(s_gps_time, buf);
    }
}

// One "key: value" row of the GPS page.
static lv_obj_t *gps_row(lv_obj_t *parent, const char *key, lv_obj_t **value_out)
{
    lv_obj_t *row = lv_obj_create(parent);
    lv_obj_set_size(row, LCD_H_RES - 64, 38);
    lv_obj_set_style_bg_color(row, lv_color_make(25, 25, 25), 0);
    lv_obj_set_style_border_width(row, 0, 0);
    lv_obj_set_style_pad_all(row, 6, 0);
    lv_obj_set_style_radius(row, 8, 0);
    lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *k = lv_label_create(row);
    lv_obj_set_style_text_font(k, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(k, lv_color_make(150, 150, 150), 0);
    lv_label_set_text(k, key);
    lv_obj_align(k, LV_ALIGN_LEFT_MID, 0, 0);

    lv_obj_t *v = lv_label_create(row);
    lv_obj_set_style_text_font(v, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(v, lv_color_white(), 0);
    lv_label_set_text(v, "--");
    lv_obj_align(v, LV_ALIGN_RIGHT_MID, 0, 0);
    *value_out = v;
    return row;
}

static void create_gps_page(void)
{
    s_gps_page = create_sub_page("GPS");

    s_gps_status = lv_label_create(s_gps_page);
    lv_obj_set_style_text_font(s_gps_status, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_gps_status, lv_color_make(160, 160, 160), 0);
    lv_label_set_text(s_gps_status, "Waiting for NMEA data...");

    gps_row(s_gps_page, "Fix",        &s_gps_fix);
    gps_row(s_gps_page, "Satellites", &s_gps_sats);
    gps_row(s_gps_page, "Latitude",   &s_gps_lat);
    gps_row(s_gps_page, "Longitude",  &s_gps_lon);
    gps_row(s_gps_page, "Altitude",   &s_gps_alt);
    gps_row(s_gps_page, "Speed",      &s_gps_speed);
    gps_row(s_gps_page, "Time",       &s_gps_time);
}

// ------------------------------------------------------------
// LoRa page (SX1262, 868 MHz)
// ------------------------------------------------------------
static lv_obj_t *s_lora_status;
static lv_obj_t *s_lora_stats;
static lv_obj_t *s_lora_rx;

static void lora_send_cb(lv_event_t *e)
{
    (void)e;
    static uint32_t seq;
    char msg[48];
    snprintf(msg, sizeof(msg), "Watch-Ultra hello #%lu", (unsigned long)++seq);
    esp_err_t err = lora_ctl_send(msg);
    if (s_lora_status) {
        lv_label_set_text(s_lora_status, err == ESP_OK ? "TX queued..."
                                                       : "Radio not ready");
    }
}

static void lora_refresh(void)
{
    lora_status_t st;
    if (s_lora_status) {
        lv_label_set_text(s_lora_status, lora_ctl_ready()
                                             ? "SX1262 ready - 868.1 MHz SF7 BW125"
                                             : "SX1262 not detected");
    }
    if (s_lora_stats && lora_ctl_get_status(&st)) {
        lv_label_set_text_fmt(s_lora_stats,
                              "TX %lu  RX %lu  RSSI %d dBm  SNR %.1f dB",
                              (unsigned long)st.tx_count,
                              (unsigned long)st.rx_count,
                              st.last_rssi, (double)st.last_snr);
    }
    if (s_lora_rx) {
        const char *rx = lora_ctl_last_rx();
        lv_label_set_text(s_lora_rx, rx[0] ? rx : "(no packets yet)");
    }
}

static void create_lora_page(void)
{
    s_lora_page = create_sub_page("LoRa 868 MHz");

    s_lora_status = lv_label_create(s_lora_page);
    lv_obj_set_style_text_font(s_lora_status, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_lora_status, lv_color_make(160, 160, 160), 0);
    lv_label_set_text(s_lora_status, "Initialising...");

    lv_obj_t *send = lv_button_create(s_lora_page);
    lv_obj_set_size(send, 220, 44);
    lv_obj_set_style_bg_color(send, lv_color_make(0, 90, 0), 0);
    lv_obj_add_event_cb(send, lora_send_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *send_lbl = lv_label_create(send);
    lv_obj_set_style_text_font(send_lbl, &lv_font_montserrat_14, 0);
    lv_label_set_text(send_lbl, "Send test frame");
    lv_obj_center(send_lbl);

    s_lora_stats = lv_label_create(s_lora_page);
    lv_obj_set_style_text_font(s_lora_stats, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_lora_stats, lv_color_white(), 0);
    lv_label_set_text(s_lora_stats, "TX 0  RX 0");

    lv_obj_t *rx_title = lv_label_create(s_lora_page);
    lv_obj_set_style_text_font(rx_title, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(rx_title, lv_color_make(150, 150, 150), 0);
    lv_label_set_text(rx_title, "Last received:");

    s_lora_rx = lv_label_create(s_lora_page);
    lv_obj_set_width(s_lora_rx, LCD_H_RES - 64);
    lv_label_set_long_mode(s_lora_rx, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(s_lora_rx, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_lora_rx, lv_color_make(120, 220, 120), 0);
    lv_label_set_text(s_lora_rx, "(no packets yet)");
}

// ------------------------------------------------------------
// NFC page (ST25R3916, ISO14443A UID read)
// ------------------------------------------------------------
static lv_obj_t *s_nfc_status;
static lv_obj_t *s_nfc_uid;
static lv_obj_t *s_nfc_info;
static lv_obj_t *s_nfc_sd;       // SD card / storage line
static lv_obj_t *s_nfc_nosd;     // centered "No SD card" notice

static void nfc_read_cb(lv_event_t *e)
{
    (void)e;
    if (nfc_ctl_read_async() == ESP_OK && s_nfc_status) {
        lv_label_set_text(s_nfc_status, "Reading... hold card near back");
    } else if (s_nfc_status) {
        lv_label_set_text(s_nfc_status, "NFC chip not detected");
    }
}

static void nfc_write_cb(lv_event_t *e)
{
    (void)e;
    if (nfc_ctl_write_async() == ESP_OK && s_nfc_status) {
        lv_label_set_text(s_nfc_status, "Writing... hold blank NTAG near back");
    } else if (s_nfc_status) {
        lv_label_set_text(s_nfc_status, "NFC chip not detected");
    }
}

static void nfc_refresh(void)
{
    // SD storage state (dump persistence) - updates live with the slot.
    if (s_nfc_sd) {
        switch (sd_ctl_state()) {
        case SD_STATE_MOUNTED:
            lv_label_set_text(s_nfc_sd, "Storage: SD card mounted");
            break;
        case SD_STATE_ERROR:
            lv_label_set_text(s_nfc_sd, "Storage: SD card error (FAT32 only)");
            break;
        default:
            lv_label_set_text(s_nfc_sd, "Storage: none - dumps kept in RAM");
            break;
        }
    }
    if (s_nfc_nosd) {
        if (sd_ctl_state() == SD_STATE_NO_CARD) {
            lv_label_set_text(s_nfc_nosd, "No SD card in");
        } else {
            lv_label_set_text(s_nfc_nosd, "");
        }
    }

    nfc_card_t c = nfc_ctl_get();
    if (c.in_progress) {
        if (s_nfc_status) {
            lv_label_set_text(s_nfc_status, c.writing ? "Writing..." : "Reading...");
        }
        return;
    }
    if (s_nfc_status) {
        const char *err = nfc_ctl_last_error();
        if (err[0] != '\0') {
            lv_label_set_text(s_nfc_status, err);
        } else {
            lv_label_set_text(s_nfc_status, nfc_ctl_ready()
                                                ? "Idle - tap Read, hold a card"
                                                : "ST25R3916 not detected");
        }
    }
    if (s_nfc_uid) {
        if (c.valid) {
            char hex[3 * 11] = { 0 };
            for (int i = 0; i < c.uid_len; i++) {
                snprintf(hex + i * 3, 4, "%02X ", c.uid[i]);
            }
            lv_label_set_text(s_nfc_uid, hex);
        } else {
            lv_label_set_text(s_nfc_uid, "--");
        }
    }
    if (s_nfc_info) {
        if (c.valid) {
            lv_label_set_text_fmt(s_nfc_info,
                                  "%s   ATQA 0x%04X   SAK 0x%02X   %d-byte UID%s",
                                  c.type, c.atqa, c.sak, c.uid_len,
                                  c.dump_len > 0
                                      ? (c.dumped_to_sd ? "   dump saved"
                                                        : "   dump (RAM)")
                                      : "");
        } else {
            lv_label_set_text(s_nfc_info, "");
        }
    }
}

static void create_nfc_page(void)
{
    s_nfc_page = create_sub_page("NFC");

    s_nfc_status = lv_label_create(s_nfc_page);
    lv_obj_set_style_text_font(s_nfc_status, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_nfc_status, lv_color_make(160, 160, 160), 0);
    lv_label_set_text(s_nfc_status, "Idle");

    // Row: Read + Write buttons.
    lv_obj_t *row = lv_obj_create(s_nfc_page);
    lv_obj_set_size(row, LCD_H_RES - 64, 52);
    lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(row, 0, 0);
    lv_obj_set_style_pad_all(row, 0, 0);
    lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);

    lv_obj_t *read = lv_button_create(row);
    lv_obj_set_size(read, 180, 44);
    lv_obj_set_style_bg_color(read, lv_color_make(0, 90, 0), 0);
    lv_obj_add_event_cb(read, nfc_read_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *read_lbl = lv_label_create(read);
    lv_obj_set_style_text_font(read_lbl, &lv_font_montserrat_14, 0);
    lv_label_set_text(read_lbl, "Read card UID");
    lv_obj_center(read_lbl);

    lv_obj_t *write = lv_button_create(row);
    lv_obj_set_size(write, 180, 44);
    lv_obj_set_style_bg_color(write, lv_color_make(30, 60, 120), 0);
    lv_obj_add_event_cb(write, nfc_write_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *write_lbl = lv_label_create(write);
    lv_obj_set_style_text_font(write_lbl, &lv_font_montserrat_14, 0);
    lv_label_set_text(write_lbl, "Write last dump");
    lv_obj_center(write_lbl);

    lv_obj_t *uid_title = lv_label_create(s_nfc_page);
    lv_obj_set_style_text_font(uid_title, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(uid_title, lv_color_make(150, 150, 150), 0);
    lv_label_set_text(uid_title, "UID:");

    s_nfc_uid = lv_label_create(s_nfc_page);
    lv_obj_set_style_text_font(s_nfc_uid, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(s_nfc_uid, lv_color_make(120, 220, 120), 0);
    lv_label_set_text(s_nfc_uid, "--");

    s_nfc_info = lv_label_create(s_nfc_page);
    lv_obj_set_width(s_nfc_info, LCD_H_RES - 64);
    lv_label_set_long_mode(s_nfc_info, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(s_nfc_info, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_nfc_info, lv_color_make(160, 160, 160), 0);
    lv_label_set_text(s_nfc_info, "");

    s_nfc_sd = lv_label_create(s_nfc_page);
    lv_obj_set_style_text_font(s_nfc_sd, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_nfc_sd, lv_color_make(150, 150, 150), 0);
    lv_label_set_text(s_nfc_sd, "Storage: --");

    // Centered notice when the SD slot is empty (user-visible storage state).
    s_nfc_nosd = lv_label_create(s_nfc_page);
    lv_obj_set_style_text_font(s_nfc_nosd, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(s_nfc_nosd, lv_color_make(220, 140, 60), 0);
    lv_label_set_text(s_nfc_nosd, "");
    lv_obj_align(s_nfc_nosd, LV_ALIGN_CENTER, 0, 60);
}

// ------------------------------------------------------------
// Deauth page (authorized use on your own APs only)
// ------------------------------------------------------------
static lv_obj_t *s_deauth_status;
static lv_obj_t *s_deauth_list;
static lv_obj_t *s_deauth_target;
static lv_obj_t *s_deauth_btn_lbl;
static uint8_t s_deauth_bssid[6];
static uint8_t s_deauth_ch;
static char s_deauth_ssid[33];
static bool s_deauth_sel_valid;
static int s_deauth_ap_count_shown = -1;

// Entry page ("Select by channel" / "Select by BSSID")
static lv_obj_t *s_deauth_entry_status;
// BSSID-mode page
static lv_obj_t *s_deauth_b_status;
static lv_obj_t *s_deauth_b_btn_lbl;
static lv_obj_t *s_deauth_b_list;
static int s_deauth_b_ap_count_shown = -1;
// Short description of the running BSSID-mode target, for the status line.
static char s_deauth_b_desc[96];

// Shared status refresh for all three deauth pages (entry, channel
// mode, BSSID mode): the running state is one global (mode 1 or 4 in
// wifi_tools), so every open page shows the same frames-sent counter.
static void deauth_update_status(void)
{
    if (s_deauth_btn_lbl) {
        lv_label_set_text(s_deauth_btn_lbl,
                          wifi_tools_deauth_active() ? "Stop" : "Start deauth");
    }
    if (s_deauth_status) {
        if (wifi_tools_deauth_active()) {
            lv_label_set_text_fmt(s_deauth_status,
                                  "Active - %lu frames sent (own AP only!)",
                                  (unsigned long)wifi_tools_frames_sent());
        } else {
            lv_label_set_text(s_deauth_status, "Inactive");
        }
    }
    if (s_deauth_entry_status) {
        if (wifi_tools_deauth_active()) {
            lv_label_set_text_fmt(s_deauth_entry_status,
                                  "Running - %lu frames sent",
                                  (unsigned long)wifi_tools_frames_sent());
        } else {
            lv_label_set_text(s_deauth_entry_status,
                              "Inactive - authorized networks only");
        }
    }
    if (s_deauth_b_status) {
        if (wifi_tools_deauth_active()) {
            lv_label_set_text_fmt(s_deauth_b_status, "%s - %lu frames",
                                  s_deauth_b_desc,
                                  (unsigned long)wifi_tools_frames_sent());
        } else {
            lv_label_set_text(s_deauth_b_status, "Tap an AP to start");
        }
    }
    if (s_deauth_b_btn_lbl) {
        lv_label_set_text(s_deauth_b_btn_lbl,
                          wifi_tools_deauth_active() ? "Stop" : "Stopped");
    }
}

static void deauth_startstop_cb(lv_event_t *e)
{
    (void)e;
    if (wifi_tools_deauth_active()) {
        wifi_tools_deauth_stop();
        ui_log_append("Deauth: stopped");
    } else {
        if (!s_deauth_sel_valid) {
            ui_log_append("Deauth: pick a target from the list first");
            return;
        }
        esp_err_t err = wifi_tools_deauth_start(s_deauth_bssid, s_deauth_ch);
        if (err == ESP_OK) {
            ui_log_append("Deauth: running on %s (ch %u)",
                          s_deauth_ssid, s_deauth_ch);
        } else if (err == ESP_ERR_INVALID_STATE) {
            ui_log_append("Deauth: Wi-Fi is off - turn it on first");
        } else {
            ui_log_append("Deauth: start failed (%s)", esp_err_to_name(err));
        }
    }
    deauth_update_status();
}

static void deauth_row_cb(lv_event_t *e)
{
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    wifi_ap_record_t aps[NETWORK_MAX_APS];
    int n = network_wifi_get_aps(aps, NETWORK_MAX_APS);
    if (idx < 0 || idx >= n) {
        return;
    }
    memcpy(s_deauth_bssid, aps[idx].bssid, 6);
    s_deauth_ch = aps[idx].primary;
    memcpy(s_deauth_ssid, aps[idx].ssid, 32);
    s_deauth_ssid[32] = '\0';
    if (!s_deauth_ssid[0]) {
        snprintf(s_deauth_ssid, sizeof(s_deauth_ssid), "(hidden)");
    }
    s_deauth_sel_valid = true;
    if (s_deauth_target) {
        lv_label_set_text_fmt(s_deauth_target, "Target: %s  ch %d  %02X:%02X:%02X:%02X:%02X:%02X",
                              s_deauth_ssid, s_deauth_ch,
                              s_deauth_bssid[0], s_deauth_bssid[1], s_deauth_bssid[2],
                              s_deauth_bssid[3], s_deauth_bssid[4], s_deauth_bssid[5]);
    }
}

static void deauth_rebuild_list(void)
{
    if (s_deauth_list == NULL) {
        return;
    }
    lv_obj_clean(s_deauth_list);
    wifi_ap_record_t aps[NETWORK_MAX_APS];
    int n = network_wifi_get_aps(aps, NETWORK_MAX_APS);
    if (n == 0) {
        lv_obj_t *lbl = lv_label_create(s_deauth_list);
        lv_obj_set_style_text_font(lbl, &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(lbl, lv_color_make(130, 130, 130), 0);
        lv_label_set_text(lbl, "No scan data. Scan on the Wi-Fi page first.");
        return;
    }
    for (int i = 0; i < n; i++) {
        char ssid[33];
        memcpy(ssid, aps[i].ssid, 32);
        ssid[32] = '\0';
        if (!ssid[0]) {
            snprintf(ssid, sizeof(ssid), "(hidden)");
        }
        lv_obj_t *row = lv_button_create(s_deauth_list);
        lv_obj_set_size(row, LCD_H_RES - 64, 40);
        lv_obj_set_style_bg_color(row, lv_color_make(35, 35, 35), 0);
        lv_obj_set_style_radius(row, 8, 0);
        lv_obj_add_event_cb(row, deauth_row_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
        lv_obj_t *lbl = lv_label_create(row);
        lv_obj_set_style_text_font(lbl, &lv_font_montserrat_14, 0);
        lv_label_set_text_fmt(lbl, "%s  ch %d", ssid, aps[i].primary);
        lv_obj_align(lbl, LV_ALIGN_LEFT_MID, 8, 0);
    }
}

static void deauth_refresh(void)
{
    wifi_ap_record_t aps[NETWORK_MAX_APS];
    int n = network_wifi_get_aps(aps, NETWORK_MAX_APS);
    if (n != s_deauth_ap_count_shown) {
        s_deauth_ap_count_shown = n;
        deauth_rebuild_list();
    }
    deauth_update_status();
}

// ------------------------------------------------------------
// BSSID-mode deauth: target one AP by BSSID, bursts rotate across
// every channel it was seen on.
// ------------------------------------------------------------

static void deauth_bssid_stop_cb(lv_event_t *e)
{
    (void)e;
    if (wifi_tools_deauth_active()) {
        wifi_tools_deauth_stop();
        ui_log_append("Deauth: stopped");
    }
    deauth_update_status();
}

static void deauth_bssid_row_cb(lv_event_t *e)
{
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    wifi_ap_record_t aps[NETWORK_MAX_APS];
    int n = network_wifi_get_aps(aps, NETWORK_MAX_APS);
    if (idx < 0 || idx >= n) {
        return;
    }

    uint8_t bssid[6];
    memcpy(bssid, aps[idx].bssid, 6);

    // Every channel this BSSID was seen on in the last scan, deduped.
    // A router heard on several channels (multi-band virtual BSSIDs,
    // channel-switching APs) gets its deauths spread over all of them.
    uint8_t chans[13];
    int nch = 0;
    for (int i = 0; i < n && nch < 13; i++) {
        if (memcmp(aps[i].bssid, bssid, 6) != 0) {
            continue;
        }
        uint8_t ch = aps[i].primary;
        bool have = false;
        for (int j = 0; j < nch; j++) {
            if (chans[j] == ch) {
                have = true;
                break;
            }
        }
        if (!have && ch >= 1 && ch <= 13) {
            chans[nch++] = ch;
        }
    }
    if (nch == 0) {
        return;
    }

    char ssid[33];
    memcpy(ssid, aps[idx].ssid, 32);
    ssid[32] = '\0';
    if (!ssid[0]) {
        snprintf(ssid, sizeof(ssid), "(hidden)");
    }

    esp_err_t err = wifi_tools_deauth_start_multichannel(bssid, chans, nch);
    if (err == ESP_OK) {
        char chlist[64];
        int off = 0;
        for (int i = 0; i < nch; i++) {
            off += snprintf(chlist + off, sizeof(chlist) - off, "%s%u",
                            i ? "," : "", chans[i]);
        }
        snprintf(s_deauth_b_desc, sizeof(s_deauth_b_desc),
                 "%.16s (ch %s)", ssid, chlist);
        ui_log_append("Deauth: %s rotating ch %s", ssid, chlist);
    } else if (err == ESP_ERR_INVALID_STATE) {
        ui_log_append("Deauth: Wi-Fi is off - turn it on first");
    } else {
        ui_log_append("Deauth: start failed (%s)", esp_err_to_name(err));
    }
    deauth_update_status();
}

static void deauth_bssid_rebuild_list(void)
{
    if (s_deauth_b_list == NULL) {
        return;
    }
    lv_obj_clean(s_deauth_b_list);
    wifi_ap_record_t aps[NETWORK_MAX_APS];
    int n = network_wifi_get_aps(aps, NETWORK_MAX_APS);
    if (n == 0) {
        lv_obj_t *lbl = lv_label_create(s_deauth_b_list);
        lv_obj_set_style_text_font(lbl, &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(lbl, lv_color_make(130, 130, 130), 0);
        lv_label_set_text(lbl, "No scan data. Scan on the Wi-Fi page first.");
        return;
    }
    // One row per unique BSSID: the same BSSID can appear in several
    // scan records (one per channel it was heard on).
    for (int i = 0; i < n; i++) {
        bool dup = false;
        for (int j = 0; j < i; j++) {
            if (memcmp(aps[j].bssid, aps[i].bssid, 6) == 0) {
                dup = true;
                break;
            }
        }
        if (dup) {
            continue;
        }
        char ssid[33];
        memcpy(ssid, aps[i].ssid, 32);
        ssid[32] = '\0';
        if (!ssid[0]) {
            snprintf(ssid, sizeof(ssid), "(hidden)");
        }
        lv_obj_t *row = lv_button_create(s_deauth_b_list);
        lv_obj_set_size(row, LCD_H_RES - 64, 40);
        lv_obj_set_style_bg_color(row, lv_color_make(35, 35, 35), 0);
        lv_obj_set_style_radius(row, 8, 0);
        lv_obj_add_event_cb(row, deauth_bssid_row_cb, LV_EVENT_CLICKED,
                            (void *)(intptr_t)i);
        lv_obj_t *lbl = lv_label_create(row);
        lv_obj_set_style_text_font(lbl, &lv_font_montserrat_14, 0);
        lv_label_set_text_fmt(lbl, "%.16s  %02X:%02X:%02X:%02X:%02X:%02X",
                              ssid,
                              aps[i].bssid[0], aps[i].bssid[1],
                              aps[i].bssid[2], aps[i].bssid[3],
                              aps[i].bssid[4], aps[i].bssid[5]);
        lv_obj_align(lbl, LV_ALIGN_LEFT_MID, 8, 0);
    }
}

static void deauth_bssid_refresh(void)
{
    wifi_ap_record_t aps[NETWORK_MAX_APS];
    int n = network_wifi_get_aps(aps, NETWORK_MAX_APS);
    if (n != s_deauth_b_ap_count_shown) {
        s_deauth_b_ap_count_shown = n;
        deauth_bssid_rebuild_list();
    }
    deauth_update_status();
}

// ------------------------------------------------------------
// Deauth entry page: choose targeting mode. The channel-mode page is
// the original deauth page; BSSID mode is the new multi-channel one.
// ------------------------------------------------------------

static void deauth_open_channel_cb(lv_event_t *e)
{
    (void)e;
    page_show(s_deauth_ch_page);
}

static void deauth_open_bssid_cb(lv_event_t *e)
{
    (void)e;
    page_show(s_deauth_bssid_page);
}

static void create_deauth_pages(void)
{
    // Entry page: pick the targeting mode.
    s_deauth_page = create_sub_page("Deauth");

    s_deauth_entry_status = lv_label_create(s_deauth_page);
    lv_obj_set_style_text_font(s_deauth_entry_status, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_deauth_entry_status, lv_color_make(160, 160, 160), 0);
    lv_label_set_text(s_deauth_entry_status, "Inactive - authorized networks only");

    lv_obj_t *by_ch = lv_button_create(s_deauth_page);
    lv_obj_set_size(by_ch, LCD_H_RES - 64, 72);
    lv_obj_set_style_bg_color(by_ch, lv_color_make(60, 60, 60), 0);
    lv_obj_set_style_bg_color(by_ch, lv_color_make(90, 90, 90), LV_STATE_PRESSED);
    lv_obj_set_style_radius(by_ch, 12, 0);
    lv_obj_add_event_cb(by_ch, deauth_open_channel_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *by_ch_l = lv_label_create(by_ch);
    lv_obj_set_style_text_font(by_ch_l, &lv_font_montserrat_16, 0);
    lv_label_set_text(by_ch_l, "Select by channel");
    lv_obj_center(by_ch_l);

    lv_obj_t *by_bssid = lv_button_create(s_deauth_page);
    lv_obj_set_size(by_bssid, LCD_H_RES - 64, 72);
    lv_obj_set_style_bg_color(by_bssid, lv_color_make(60, 60, 60), 0);
    lv_obj_set_style_bg_color(by_bssid, lv_color_make(90, 90, 90), LV_STATE_PRESSED);
    lv_obj_set_style_radius(by_bssid, 12, 0);
    lv_obj_add_event_cb(by_bssid, deauth_open_bssid_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *by_bssid_l = lv_label_create(by_bssid);
    lv_obj_set_style_text_font(by_bssid_l, &lv_font_montserrat_16, 0);
    lv_label_set_text(by_bssid_l, "Select by BSSID");
    lv_obj_center(by_bssid_l);

    lv_obj_t *hint = lv_label_create(s_deauth_page);
    lv_obj_set_style_text_font(hint, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(hint, lv_color_make(120, 120, 120), 0);
    lv_label_set_text(hint,
                      "Channel: pin one channel.\n"
                      "BSSID: rotate all seen channels.");
    lv_obj_set_style_text_align(hint, LV_TEXT_ALIGN_CENTER, 0);

    // Channel-mode page (the original deauth page).
    s_deauth_ch_page = create_sub_page2("By channel", s_deauth_page);

    s_deauth_status = lv_label_create(s_deauth_ch_page);
    lv_obj_set_style_text_font(s_deauth_status, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_deauth_status, lv_color_make(160, 160, 160), 0);
    lv_label_set_text(s_deauth_status, "Inactive - authorized networks only");

    s_deauth_target = lv_label_create(s_deauth_ch_page);
    lv_obj_set_width(s_deauth_target, LCD_H_RES - 64);
    lv_label_set_long_mode(s_deauth_target, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_font(s_deauth_target, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_deauth_target, lv_color_make(240, 180, 80), 0);
    lv_label_set_text(s_deauth_target, "Target: none - tap an AP below");

    lv_obj_t *start = lv_button_create(s_deauth_ch_page);
    lv_obj_set_size(start, 220, 44);
    lv_obj_set_style_bg_color(start, lv_color_make(120, 40, 40), 0);
    lv_obj_add_event_cb(start, deauth_startstop_cb, LV_EVENT_CLICKED, NULL);
    s_deauth_btn_lbl = lv_label_create(start);
    lv_obj_set_style_text_font(s_deauth_btn_lbl, &lv_font_montserrat_14, 0);
    lv_label_set_text(s_deauth_btn_lbl, "Start deauth");
    lv_obj_center(s_deauth_btn_lbl);

    s_deauth_list = lv_obj_create(s_deauth_ch_page);
    lv_obj_set_size(s_deauth_list, LCD_H_RES - 32, LCD_V_RES - 280);
    lv_obj_set_style_bg_color(s_deauth_list, lv_color_black(), 0);
    lv_obj_set_style_border_width(s_deauth_list, 0, 0);
    lv_obj_set_style_pad_all(s_deauth_list, 8, 0);
    lv_obj_set_scroll_dir(s_deauth_list, LV_DIR_VER);
    lv_obj_set_flex_flow(s_deauth_list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(s_deauth_list, 6, 0);

    // BSSID-mode page.
    s_deauth_bssid_page = create_sub_page2("By BSSID", s_deauth_page);

    s_deauth_b_status = lv_label_create(s_deauth_bssid_page);
    lv_obj_set_style_text_font(s_deauth_b_status, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_deauth_b_status, lv_color_make(160, 160, 160), 0);
    lv_label_set_text(s_deauth_b_status, "Tap an AP to start");

    lv_obj_t *stop = lv_button_create(s_deauth_bssid_page);
    lv_obj_set_size(stop, 220, 44);
    lv_obj_set_style_bg_color(stop, lv_color_make(120, 40, 40), 0);
    lv_obj_add_event_cb(stop, deauth_bssid_stop_cb, LV_EVENT_CLICKED, NULL);
    s_deauth_b_btn_lbl = lv_label_create(stop);
    lv_obj_set_style_text_font(s_deauth_b_btn_lbl, &lv_font_montserrat_14, 0);
    lv_label_set_text(s_deauth_b_btn_lbl, "Stopped");
    lv_obj_center(s_deauth_b_btn_lbl);

    s_deauth_b_list = lv_obj_create(s_deauth_bssid_page);
    lv_obj_set_size(s_deauth_b_list, LCD_H_RES - 32, LCD_V_RES - 280);
    lv_obj_set_style_bg_color(s_deauth_b_list, lv_color_black(), 0);
    lv_obj_set_style_border_width(s_deauth_b_list, 0, 0);
    lv_obj_set_style_pad_all(s_deauth_b_list, 8, 0);
    lv_obj_set_scroll_dir(s_deauth_b_list, LV_DIR_VER);
    lv_obj_set_flex_flow(s_deauth_b_list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(s_deauth_b_list, 6, 0);
}

// ------------------------------------------------------------
// Handshake capture page: same target list as deauth BSSID mode.
// Tapping an AP starts deauth bursts + EAPOL sniffing; the run
// self-stops when any client completes a 4-way handshake.
// ------------------------------------------------------------
static lv_obj_t *s_hnd_status;
static lv_obj_t *s_hnd_btn_lbl;
static lv_obj_t *s_hnd_export_lbl;
static lv_obj_t *s_hnd_list;
static int s_hnd_ap_count_shown = -1;
static char s_hnd_desc[96];

static void hnd_update_status(void)
{
    if (s_hnd_btn_lbl) {
        lv_label_set_text(s_hnd_btn_lbl,
                          wifi_tools_hnd_active() ? "Stop" : "Stopped");
    }
    if (s_hnd_export_lbl) {
        lv_label_set_text(s_hnd_export_lbl,
                          hnd_export_active() ? "Stop send"
                                              : "Send to Telegram");
    }
    if (s_hnd_status == NULL) {
        return;
    }
    if (hnd_export_active()) {
        lv_label_set_text(s_hnd_status, "Sending handshake to Telegram...");
        return;
    }
    if (wifi_tools_hnd_captured()) {
        char mac[18];
        wifi_tools_hnd_client(mac);
        lv_label_set_text_fmt(s_hnd_status,
                              "Captured from client %s - ready to send",
                              mac);
    } else if (wifi_tools_hnd_active()) {
        lv_label_set_text_fmt(s_hnd_status,
                              "%s - clients seen: %d - %lu frames",
                              s_hnd_desc,
                              wifi_tools_hnd_clients(),
                              (unsigned long)wifi_tools_frames_sent());
    } else {
        lv_label_set_text(s_hnd_status,
                          "Tap an AP to capture (own AP only!)");
    }
}

static void hnd_export_cb(lv_event_t *e)
{
    (void)e;
    if (hnd_export_active()) {
        hnd_export_stop();
    } else {
        hnd_export_start();
    }
    hnd_update_status();
}

static void hnd_stop_cb(lv_event_t *e)
{
    (void)e;
    if (wifi_tools_hnd_active()) {
        wifi_tools_hnd_stop();
        ui_log_append("Handshake: stopped");
    }
    hnd_update_status();
}

static void hnd_row_cb(lv_event_t *e)
{
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    wifi_ap_record_t aps[NETWORK_MAX_APS];
    int n = network_wifi_get_aps(aps, NETWORK_MAX_APS);
    if (idx < 0 || idx >= n) {
        return;
    }

    uint8_t bssid[6];
    memcpy(bssid, aps[idx].bssid, 6);

    // Every channel this BSSID was seen on in the last scan, deduped -
    // same logic as deauth BSSID mode, so a multi-channel AP is covered.
    uint8_t chans[13];
    int nch = 0;
    for (int i = 0; i < n && nch < 13; i++) {
        if (memcmp(aps[i].bssid, bssid, 6) != 0) {
            continue;
        }
        uint8_t ch = aps[i].primary;
        bool have = false;
        for (int j = 0; j < nch; j++) {
            if (chans[j] == ch) {
                have = true;
                break;
            }
        }
        if (!have && ch >= 1 && ch <= 13) {
            chans[nch++] = ch;
        }
    }
    if (nch == 0) {
        return;
    }

    char ssid[33];
    memcpy(ssid, aps[idx].ssid, 32);
    ssid[32] = '\0';
    if (!ssid[0]) {
        snprintf(ssid, sizeof(ssid), "(hidden)");
    }

    esp_err_t err = wifi_tools_hnd_start(bssid, chans, nch, ssid);
    if (err == ESP_OK) {
        char chlist[64];
        int off = 0;
        for (int i = 0; i < nch; i++) {
            off += snprintf(chlist + off, sizeof(chlist) - off, "%s%u",
                            i ? "," : "", chans[i]);
        }
        snprintf(s_hnd_desc, sizeof(s_hnd_desc), "%.16s (ch %s)", ssid, chlist);
        ui_log_append("Handshake: listening on %s (ch %s) - deauth bursts on",
                      ssid, chlist);
    } else if (err == ESP_ERR_INVALID_STATE) {
        ui_log_append("Handshake: Wi-Fi is off - turn it on first");
    } else {
        ui_log_append("Handshake: start failed (%s)", esp_err_to_name(err));
    }
    hnd_update_status();
}

static void hnd_rebuild_list(void)
{
    if (s_hnd_list == NULL) {
        return;
    }
    lv_obj_clean(s_hnd_list);
    wifi_ap_record_t aps[NETWORK_MAX_APS];
    int n = network_wifi_get_aps(aps, NETWORK_MAX_APS);
    if (n == 0) {
        lv_obj_t *lbl = lv_label_create(s_hnd_list);
        lv_obj_set_style_text_font(lbl, &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(lbl, lv_color_make(130, 130, 130), 0);
        lv_label_set_text(lbl, "No scan data. Scan on the Wi-Fi page first.");
        return;
    }
    // One row per unique BSSID (a BSSID can appear once per channel).
    for (int i = 0; i < n; i++) {
        bool dup = false;
        for (int j = 0; j < i; j++) {
            if (memcmp(aps[j].bssid, aps[i].bssid, 6) == 0) {
                dup = true;
                break;
            }
        }
        if (dup) {
            continue;
        }
        char ssid[33];
        memcpy(ssid, aps[i].ssid, 32);
        ssid[32] = '\0';
        if (!ssid[0]) {
            snprintf(ssid, sizeof(ssid), "(hidden)");
        }
        lv_obj_t *row = lv_button_create(s_hnd_list);
        lv_obj_set_size(row, LCD_H_RES - 64, 40);
        lv_obj_set_style_bg_color(row, lv_color_make(35, 35, 35), 0);
        lv_obj_set_style_radius(row, 8, 0);
        lv_obj_add_event_cb(row, hnd_row_cb, LV_EVENT_CLICKED,
                            (void *)(intptr_t)i);
        lv_obj_t *lbl = lv_label_create(row);
        lv_obj_set_style_text_font(lbl, &lv_font_montserrat_14, 0);
        lv_label_set_text_fmt(lbl, "%.16s  %02X:%02X:%02X:%02X:%02X:%02X",
                              ssid,
                              aps[i].bssid[0], aps[i].bssid[1],
                              aps[i].bssid[2], aps[i].bssid[3],
                              aps[i].bssid[4], aps[i].bssid[5]);
        lv_obj_align(lbl, LV_ALIGN_LEFT_MID, 8, 0);
    }
}

static void hnd_refresh(void)
{
    wifi_ap_record_t aps[NETWORK_MAX_APS];
    int n = network_wifi_get_aps(aps, NETWORK_MAX_APS);
    if (n != s_hnd_ap_count_shown) {
        s_hnd_ap_count_shown = n;
        hnd_rebuild_list();
    }
    hnd_update_status();
}

static void create_hnd_page(void)
{
    s_hnd_page = create_sub_page("Handshake");

    s_hnd_status = lv_label_create(s_hnd_page);
    lv_obj_set_style_text_font(s_hnd_status, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_hnd_status, lv_color_make(160, 160, 160), 0);
    lv_label_set_text(s_hnd_status, "Tap an AP to capture (own AP only!)");

    lv_obj_t *stop = lv_button_create(s_hnd_page);
    lv_obj_set_size(stop, 220, 44);
    lv_obj_set_style_bg_color(stop, lv_color_make(120, 40, 40), 0);
    lv_obj_add_event_cb(stop, hnd_stop_cb, LV_EVENT_CLICKED, NULL);
    s_hnd_btn_lbl = lv_label_create(stop);
    lv_obj_set_style_text_font(s_hnd_btn_lbl, &lv_font_montserrat_14, 0);
    lv_label_set_text(s_hnd_btn_lbl, "Stopped");
    lv_obj_center(s_hnd_btn_lbl);

    lv_obj_t *exp = lv_button_create(s_hnd_page);
    lv_obj_set_size(exp, 220, 44);
    lv_obj_set_style_bg_color(exp, lv_color_make(40, 110, 50), 0);
    lv_obj_add_event_cb(exp, hnd_export_cb, LV_EVENT_CLICKED, NULL);
    s_hnd_export_lbl = lv_label_create(exp);
    lv_obj_set_style_text_font(s_hnd_export_lbl, &lv_font_montserrat_14, 0);
    lv_label_set_text(s_hnd_export_lbl, "Send to Telegram");
    lv_obj_center(s_hnd_export_lbl);

    s_hnd_list = lv_obj_create(s_hnd_page);
    lv_obj_set_size(s_hnd_list, LCD_H_RES - 32, LCD_V_RES - 340);
    lv_obj_set_style_bg_color(s_hnd_list, lv_color_black(), 0);
    lv_obj_set_style_border_width(s_hnd_list, 0, 0);
    lv_obj_set_style_pad_all(s_hnd_list, 8, 0);
    lv_obj_set_scroll_dir(s_hnd_list, LV_DIR_VER);
    lv_obj_set_flex_flow(s_hnd_list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(s_hnd_list, 6, 0);
}

// ------------------------------------------------------------
// Beacon page: mode options -> SSID list -> copy-count selection
// ------------------------------------------------------------
static lv_obj_t *s_beacon_status;
static lv_obj_t *s_beacon_ssid_list;
static lv_obj_t *s_beacon_count_title;
static bool s_beacon_pending_generic;
static char s_beacon_pending_ssid[33];
static uint8_t s_beacon_pending_ch;
static int s_beacon_ap_count_shown = -1;

static void beacon_open_count(bool generic)
{
    s_beacon_pending_generic = generic;
    if (s_beacon_count_title) {
        if (generic) {
            lv_label_set_text(s_beacon_count_title,
                              "Copies per SSID (generic set)");
        } else {
            lv_label_set_text_fmt(s_beacon_count_title,
                                  "Copies of \"%s\"", s_beacon_pending_ssid);
        }
    }
    page_show(s_beacon_count_page);
}

static void beacon_ssid_row_cb(lv_event_t *e)
{
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    wifi_ap_record_t aps[NETWORK_MAX_APS];
    int n = network_wifi_get_aps(aps, NETWORK_MAX_APS);
    if (idx < 0 || idx >= n) {
        return;
    }
    memcpy(s_beacon_pending_ssid, aps[idx].ssid, 32);
    s_beacon_pending_ssid[32] = '\0';
    if (!s_beacon_pending_ssid[0]) {
        snprintf(s_beacon_pending_ssid, sizeof(s_beacon_pending_ssid), "(hidden)");
    }
    s_beacon_pending_ch = aps[idx].primary;
    beacon_open_count(false);
}

static void beacon_generic_cb(lv_event_t *e)
{
    (void)e;
    beacon_open_count(true);
}

static void beacon_ssid_mode_cb(lv_event_t *e)
{
    (void)e;
    // Fresh list; kick off a scan when there is no data yet so the
    // page is never just "no scan data" on first visit.
    wifi_ap_record_t aps[NETWORK_MAX_APS];
    if (network_wifi_get_aps(aps, NETWORK_MAX_APS) == 0) {
        network_wifi_scan_request();
    }
    page_show(s_beacon_ssid_page);
}

static void beacon_stop_cb(lv_event_t *e)
{
    (void)e;
    wifi_tools_beacon_stop();
    ui_log_append("Beacon: stopped");
}

static void rescan_ssid_cb(lv_event_t *e)
{
    (void)e;
    network_wifi_scan_request();
}

static void beacon_count_cb(lv_event_t *e)
{
    uint8_t copies = (uint8_t)(intptr_t)lv_event_get_user_data(e);
    esp_err_t err;
    if (s_beacon_pending_generic) {
        err = wifi_tools_beacon_start_generic(copies);
    } else {
        err = wifi_tools_beacon_start_ssid(s_beacon_pending_ssid,
                                           s_beacon_pending_ch, copies);
    }
    if (err == ESP_OK) {
        ui_log_append("Beacon: started (%u x per SSID)", copies);
        page_show(s_beacon_page);
    } else {
        // Surface the failure where the user is looking - the Logs page
        // entry alone left the count page looking frozen.
        ui_log_append("Beacon: start failed (%s)", esp_err_to_name(err));
        if (s_beacon_count_title) {
            if (err == ESP_ERR_INVALID_STATE) {
                lv_label_set_text(s_beacon_count_title,
                                  "Wi-Fi is off - turn it on, then retry");
            } else {
                lv_label_set_text_fmt(s_beacon_count_title,
                                      "Start failed (%s)", esp_err_to_name(err));
            }
        }
    }
}

static void beacon_rebuild_ssid_list(void)
{
    if (s_beacon_ssid_list == NULL) {
        return;
    }
    lv_obj_clean(s_beacon_ssid_list);
    wifi_ap_record_t aps[NETWORK_MAX_APS];
    int n = network_wifi_get_aps(aps, NETWORK_MAX_APS);
    if (n == 0) {
        lv_obj_t *lbl = lv_label_create(s_beacon_ssid_list);
        lv_obj_set_style_text_font(lbl, &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(lbl, lv_color_make(130, 130, 130), 0);
        lv_label_set_text(lbl, "Scanning... (Wi-Fi must be on)");
        return;
    }
    for (int i = 0; i < n; i++) {
        char ssid[33];
        memcpy(ssid, aps[i].ssid, 32);
        ssid[32] = '\0';
        if (!ssid[0]) {
            snprintf(ssid, sizeof(ssid), "(hidden)");
        }
        lv_obj_t *row = lv_button_create(s_beacon_ssid_list);
        lv_obj_set_size(row, LCD_H_RES - 64, 40);
        lv_obj_set_style_bg_color(row, lv_color_make(35, 35, 35), 0);
        lv_obj_set_style_radius(row, 8, 0);
        lv_obj_add_event_cb(row, beacon_ssid_row_cb, LV_EVENT_CLICKED,
                            (void *)(intptr_t)i);
        lv_obj_t *lbl = lv_label_create(row);
        lv_obj_set_style_text_font(lbl, &lv_font_montserrat_14, 0);
        lv_label_set_text_fmt(lbl, "%s  ch %d", ssid, aps[i].primary);
        lv_obj_align(lbl, LV_ALIGN_LEFT_MID, 8, 0);
    }
}

static void beacon_refresh(void)
{
    if (s_beacon_status == NULL) {
        return;
    }
    if (wifi_tools_beacon_active()) {
        lv_label_set_text_fmt(s_beacon_status, "Active - %lu beacons sent",
                              (unsigned long)wifi_tools_frames_sent());
    } else {
        lv_label_set_text(s_beacon_status, "Pick a mode:");
    }
    // Keep the SSID list current while it is on screen.
    if (s_beacon_ssid_page && !lv_obj_has_flag(s_beacon_ssid_page, LV_OBJ_FLAG_HIDDEN)) {
        wifi_ap_record_t aps[NETWORK_MAX_APS];
        int n = network_wifi_get_aps(aps, NETWORK_MAX_APS);
        if (n != s_beacon_ap_count_shown) {
            s_beacon_ap_count_shown = n;
            beacon_rebuild_ssid_list();
        }
    }
}

static void create_beacon_pages(void)
{
    // 1) Mode options page.
    s_beacon_page = create_sub_page("Beacon");

    s_beacon_status = lv_label_create(s_beacon_page);
    lv_obj_set_width(s_beacon_status, LCD_H_RES - 64);
    lv_label_set_long_mode(s_beacon_status, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(s_beacon_status, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_beacon_status, lv_color_make(160, 160, 160), 0);
    lv_label_set_text(s_beacon_status, "Pick a mode:");

    lv_obj_t *gen = lv_button_create(s_beacon_page);
    lv_obj_set_size(gen, LCD_H_RES - 64, 56);
    lv_obj_set_style_bg_color(gen, lv_color_make(60, 60, 60), 0);
    lv_obj_set_style_radius(gen, 12, 0);
    lv_obj_add_event_cb(gen, beacon_generic_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *gen_lbl = lv_label_create(gen);
    lv_obj_set_style_text_font(gen_lbl, &lv_font_montserrat_16, 0);
    lv_label_set_text(gen_lbl, "Generic");
    lv_obj_align(gen_lbl, LV_ALIGN_LEFT_MID, 12, 0);
    lv_obj_t *gen_sub = lv_label_create(gen);
    lv_obj_set_style_text_font(gen_sub, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(gen_sub, lv_color_make(160, 160, 160), 0);
    lv_label_set_text(gen_sub, "Predefined SSIDs");
    lv_obj_align(gen_sub, LV_ALIGN_RIGHT_MID, -12, 0);

    lv_obj_t *ssid = lv_button_create(s_beacon_page);
    lv_obj_set_size(ssid, LCD_H_RES - 64, 56);
    lv_obj_set_style_bg_color(ssid, lv_color_make(60, 60, 60), 0);
    lv_obj_set_style_radius(ssid, 12, 0);
    lv_obj_add_event_cb(ssid, beacon_ssid_mode_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *ssid_lbl = lv_label_create(ssid);
    lv_obj_set_style_text_font(ssid_lbl, &lv_font_montserrat_16, 0);
    lv_label_set_text(ssid_lbl, "SSID");
    lv_obj_align(ssid_lbl, LV_ALIGN_LEFT_MID, 12, 0);
    lv_obj_t *ssid_sub = lv_label_create(ssid);
    lv_obj_set_style_text_font(ssid_sub, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(ssid_sub, lv_color_make(160, 160, 160), 0);
    lv_label_set_text(ssid_sub, "Clone a scanned AP");
    lv_obj_align(ssid_sub, LV_ALIGN_RIGHT_MID, -12, 0);

    lv_obj_t *stop = lv_button_create(s_beacon_page);
    lv_obj_set_size(stop, 140, 42);
    lv_obj_set_style_bg_color(stop, lv_color_make(120, 40, 40), 0);
    lv_obj_add_event_cb(stop, beacon_stop_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *stop_lbl = lv_label_create(stop);
    lv_obj_set_style_text_font(stop_lbl, &lv_font_montserrat_14, 0);
    lv_label_set_text(stop_lbl, "Stop");
    lv_obj_center(stop_lbl);

    // 2) SSID list page.
    s_beacon_ssid_page = create_sub_page("Beacon - SSID");
    s_beacon_ssid_list = lv_obj_create(s_beacon_ssid_page);
    lv_obj_set_size(s_beacon_ssid_list, LCD_H_RES - 32, LCD_V_RES - 180);
    lv_obj_set_style_bg_color(s_beacon_ssid_list, lv_color_black(), 0);
    lv_obj_set_style_border_width(s_beacon_ssid_list, 0, 0);
    lv_obj_set_style_pad_all(s_beacon_ssid_list, 8, 0);
    lv_obj_set_scroll_dir(s_beacon_ssid_list, LV_DIR_VER);
    lv_obj_set_flex_flow(s_beacon_ssid_list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(s_beacon_ssid_list, 6, 0);

    // Manual re-scan: an empty or stale list is always recoverable, and a
    // fresh scan also runs when Wi-Fi was just turned on from here.
    lv_obj_t *rescan = lv_button_create(s_beacon_ssid_page);
    lv_obj_set_size(rescan, 160, 44);
    lv_obj_align(rescan, LV_ALIGN_BOTTOM_MID, 0, -8);
    lv_obj_set_style_bg_color(rescan, lv_color_make(40, 70, 40), 0);
    lv_obj_set_style_radius(rescan, 10, 0);
    lv_obj_add_event_cb(rescan, rescan_ssid_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *rescan_lbl = lv_label_create(rescan);
    lv_obj_set_style_text_font(rescan_lbl, &lv_font_montserrat_16, 0);
    lv_label_set_text(rescan_lbl, "Rescan");
    lv_obj_center(rescan_lbl);

    // 3) Copy-count page (1 / 5 / 32 / 64).
    s_beacon_count_page = create_sub_page("Beacon - Copies");
    s_beacon_count_title = lv_label_create(s_beacon_count_page);
    lv_obj_set_width(s_beacon_count_title, LCD_H_RES - 64);
    lv_label_set_long_mode(s_beacon_count_title, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_font(s_beacon_count_title, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_beacon_count_title, lv_color_make(160, 160, 160), 0);
    lv_label_set_text(s_beacon_count_title, "Copies per SSID");

    static const uint8_t counts[] = { 1, 5, 32, 64 };
    for (int i = 0; i < 4; i++) {
        lv_obj_t *btn = lv_button_create(s_beacon_count_page);
        lv_obj_set_size(btn, 160, 52);
        lv_obj_set_style_bg_color(btn, lv_color_make(60, 60, 60), 0);
        lv_obj_set_style_radius(btn, 12, 0);
        lv_obj_add_event_cb(btn, beacon_count_cb, LV_EVENT_CLICKED,
                            (void *)(intptr_t)counts[i]);
        lv_obj_t *lbl = lv_label_create(btn);
        lv_obj_set_style_text_font(lbl, &lv_font_montserrat_16, 0);
        lv_label_set_text_fmt(lbl, "%ux", counts[i]);
        lv_obj_center(lbl);
    }
}

// ------------------------------------------------------------
// BLE spam page (advertising payload sets from the C5 firmware)
// ------------------------------------------------------------
static lv_obj_t *s_blespam_status;
static lv_obj_t *s_blespam_type_lbl[BLE_SPAM_COUNT];
static int s_blespam_active_type = -1;

static void blespam_type_cb(lv_event_t *e)
{
    int type = (int)(intptr_t)lv_event_get_user_data(e);
    if (ble_spam_is_running()) {
        ble_spam_stop();
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    esp_err_t err = ble_spam_start((ble_spam_type_t)type);
    if (err == ESP_OK) {
        s_blespam_active_type = type;
    } else {
        ui_log_append("BLE spam: start failed (%s)", esp_err_to_name(err));
    }
}

static void blespam_stop_cb(lv_event_t *e)
{
    (void)e;
    ble_spam_stop();
    s_blespam_active_type = -1;
}

static void blespam_refresh(void)
{
    if (s_blespam_status == NULL) {
        return;
    }
    if (ble_spam_is_running() && s_blespam_active_type >= 0) {
        lv_label_set_text_fmt(s_blespam_status, "Running: %s",
                              ble_spam_type_name((ble_spam_type_t)s_blespam_active_type));
    } else if (ble_spam_is_resident()) {
        int err = ble_spam_last_error();
        if (err != 0) {
            lv_label_set_text_fmt(s_blespam_status, "Idle (stack resident) - last error %d", err);
        } else {
            lv_label_set_text(s_blespam_status, "Idle (stack resident) - pick a payload");
        }
    } else {
        lv_label_set_text(s_blespam_status, "Idle - first start takes a few seconds");
    }
    // Green text marks the payload set that is transmitting.
    for (int i = 0; i < BLE_SPAM_COUNT; i++) {
        if (s_blespam_type_lbl[i]) {
            lv_obj_set_style_text_color(s_blespam_type_lbl[i],
                                        (ble_spam_is_running() && i == s_blespam_active_type)
                                            ? lv_color_make(120, 220, 120)
                                            : lv_color_white(), 0);
        }
    }
}

static void create_blespam_page(void)
{
    s_blespam_page = create_sub_page("BLE Spam");

    s_blespam_status = lv_label_create(s_blespam_page);
    lv_obj_set_width(s_blespam_status, LCD_H_RES - 64);
    lv_label_set_long_mode(s_blespam_status, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(s_blespam_status, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_blespam_status, lv_color_make(160, 160, 160), 0);
    lv_label_set_text(s_blespam_status, "Idle - first start takes a few seconds");

    for (int i = 0; i < BLE_SPAM_COUNT; i++) {
        lv_obj_t *btn = lv_button_create(s_blespam_page);
        lv_obj_set_size(btn, 220, 42);
        lv_obj_set_style_bg_color(btn, lv_color_make(60, 60, 60), 0);
        lv_obj_set_style_radius(btn, 10, 0);
        lv_obj_add_event_cb(btn, blespam_type_cb, LV_EVENT_CLICKED,
                            (void *)(intptr_t)i);
        lv_obj_t *lbl = lv_label_create(btn);
        lv_obj_set_style_text_font(lbl, &lv_font_montserrat_14, 0);
        lv_label_set_text(lbl, ble_spam_type_name((ble_spam_type_t)i));
        lv_obj_center(lbl);
        s_blespam_type_lbl[i] = lbl;
    }

    lv_obj_t *stop = lv_button_create(s_blespam_page);
    lv_obj_set_size(stop, 140, 42);
    lv_obj_set_style_bg_color(stop, lv_color_make(120, 40, 40), 0);
    lv_obj_add_event_cb(stop, blespam_stop_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *stop_lbl = lv_label_create(stop);
    lv_obj_set_style_text_font(stop_lbl, &lv_font_montserrat_14, 0);
    lv_label_set_text(stop_lbl, "Stop");
    lv_obj_center(stop_lbl);
}

// ------------------------------------------------------------
// MeshCore chat page (LoRa broadcast text + ping/pong)
// ------------------------------------------------------------
static lv_obj_t *s_mesh_status;
static lv_obj_t *s_mesh_chat_label;
static lv_obj_t *s_mesh_chat_scroll;
static lv_obj_t *s_mesh_ta;
static char s_mesh_cache[MESHCHAT_MAX_LINES * (MESHCHAT_MAX_TEXT + 24)];

static void mesh_send_cb(lv_event_t *e)
{
    (void)e;
    const char *txt = lv_textarea_get_text(s_mesh_ta);
    if (txt == NULL || txt[0] == '\0') {
        return;
    }
    esp_err_t err = meshchat_send_text(txt);
    if (err == ESP_OK) {
        lv_textarea_set_text(s_mesh_ta, "");
    } else {
        ui_log_append("Mesh: send failed (%s)", esp_err_to_name(err));
    }
}

static void mesh_ping_cb(lv_event_t *e)
{
    (void)e;
    esp_err_t err = meshchat_ping();
    if (err != ESP_OK) {
        ui_log_append("Mesh: ping failed (%s)", esp_err_to_name(err));
    }
}

static void mesh_refresh(void)
{
    if (s_mesh_status) {
        lv_label_set_text_fmt(s_mesh_status, "id %s   TX %lu   RX %lu%s",
                              meshchat_name(),
                              (unsigned long)meshchat_tx_count(),
                              (unsigned long)meshchat_rx_count(),
                              lora_ctl_ready() ? "" : "   (radio offline)");
    }
    if (s_mesh_chat_label) {
        char buf[sizeof(s_mesh_cache)];
        size_t n = meshchat_recent(buf, sizeof(buf));
        buf[n] = '\0';
        // Only touch the label when the content changed (the ring buffer
        // is rewritten every refresh tick otherwise).
        if (strcmp(buf, s_mesh_cache) != 0) {
            snprintf(s_mesh_cache, sizeof(s_mesh_cache), "%s", buf);
            lv_label_set_text(s_mesh_chat_label, s_mesh_cache);
            if (s_mesh_chat_scroll) {
                lv_obj_scroll_to_y(s_mesh_chat_scroll, LV_COORD_MAX, LV_ANIM_OFF);
            }
        }
    }
}

static void create_mesh_page(void)
{
    s_mesh_page = create_sub_page("MeshCore Chat");

    s_mesh_status = lv_label_create(s_mesh_page);
    lv_obj_set_style_text_font(s_mesh_status, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_mesh_status, lv_color_make(120, 200, 120), 0);
    lv_label_set_text(s_mesh_status, "mesh chat");

    // Chat transcript (scrollable, newest at the bottom).
    s_mesh_chat_scroll = lv_obj_create(s_mesh_page);
    lv_obj_set_width(s_mesh_chat_scroll, LCD_H_RES - 32);
    lv_obj_set_flex_grow(s_mesh_chat_scroll, 1);
    lv_obj_set_style_bg_color(s_mesh_chat_scroll, lv_color_black(), 0);
    lv_obj_set_style_border_width(s_mesh_chat_scroll, 0, 0);
    lv_obj_set_style_pad_all(s_mesh_chat_scroll, 8, 0);
    lv_obj_set_scroll_dir(s_mesh_chat_scroll, LV_DIR_VER);

    s_mesh_chat_label = lv_label_create(s_mesh_chat_scroll);
    lv_obj_set_width(s_mesh_chat_label, LV_PCT(100));
    lv_label_set_long_mode(s_mesh_chat_label, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(s_mesh_chat_label, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_mesh_chat_label, lv_color_make(180, 220, 180), 0);
    lv_label_set_text(s_mesh_chat_label, "");

    // Input row: textarea + Send + Ping.
    lv_obj_t *row = lv_obj_create(s_mesh_page);
    lv_obj_set_size(row, LCD_H_RES - 32, 44);
    lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(row, 0, 0);
    lv_obj_set_style_pad_all(row, 0, 0);
    lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(row, 8, 0);

    s_mesh_ta = lv_textarea_create(row);
    lv_obj_set_size(s_mesh_ta, LCD_H_RES - 32 - 2 * 70 - 24, 44);
    lv_textarea_set_one_line(s_mesh_ta, true);
    lv_textarea_set_max_length(s_mesh_ta, MESHCHAT_MAX_TEXT);

    lv_obj_t *send = lv_button_create(row);
    lv_obj_set_size(send, 66, 40);
    lv_obj_set_style_bg_color(send, lv_color_make(0, 90, 0), 0);
    lv_obj_add_event_cb(send, mesh_send_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *send_lbl = lv_label_create(send);
    lv_obj_set_style_text_font(send_lbl, &lv_font_montserrat_14, 0);
    lv_label_set_text(send_lbl, "Send");
    lv_obj_center(send_lbl);

    lv_obj_t *ping = lv_button_create(row);
    lv_obj_set_size(ping, 66, 40);
    lv_obj_set_style_bg_color(ping, lv_color_make(30, 60, 90), 0);
    lv_obj_add_event_cb(ping, mesh_ping_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *ping_lbl = lv_label_create(ping);
    lv_obj_set_style_text_font(ping_lbl, &lv_font_montserrat_14, 0);
    lv_label_set_text(ping_lbl, "Ping");
    lv_obj_center(ping_lbl);

    // Keyboard pinned to the bottom of the page.
    lv_obj_t *kb = lv_keyboard_create(s_mesh_page);
    lv_obj_set_size(kb, LCD_H_RES - 32, 180);
    lv_keyboard_set_textarea(kb, s_mesh_ta);
}

// ------------------------------------------------------------
// Admin page (web console toggle)
// ------------------------------------------------------------

static void admin_toggle_cb(lv_event_t *e)
{
    (void)e;
    admin_ctl_toggle();
    // Optimistic label; admin_page_refresh() corrects it within 500 ms.
    lv_label_set_text(s_adm_toggle_lbl, admin_ctl_is_active()
                      ? "STOPPING..." : "STARTING...");
}

// USB port toggle on the Admin page: green while the port is live
// (default), red while the data pins are detached. The detached state
// persists across reboots and cold boots (NVS).
static void usb_toggle_cb(lv_event_t *e)
{
    (void)e;
    usb_ctl_toggle();
    admin_page_refresh();
}

static void admin_page_refresh(void)
{
    if (s_admin_page == NULL || s_adm_toggle == NULL) {
        return;
    }
    bool active = admin_ctl_is_active();
    lv_obj_set_style_bg_color(s_adm_toggle, lv_color_make(active ? 30 : 45, active ? 120 : 45, active ? 60 : 70), 0);
    lv_label_set_text(s_adm_toggle_lbl, active
                      ? "ADMIN AP: ON\nTAP TO STOP"
                      : "ADMIN AP: OFF\nTAP TO START");

    if (s_adm_usb_toggle && s_adm_usb_toggle_lbl) {
        bool usb_off = usb_ctl_is_disabled();
        lv_obj_set_style_bg_color(s_adm_usb_toggle,
                                  usb_off ? lv_color_make(150, 30, 30)
                                          : lv_color_make(20, 120, 45), 0);
        lv_label_set_text(s_adm_usb_toggle_lbl, usb_off
                          ? "USB PORT: DISABLED\nTAP TO RESTORE"
                          : "USB PORT: ACTIVE\nTAP TO HIDE");
    }

    if (s_adm_info) {
        if (active) {
            lv_obj_set_style_text_color(s_adm_info, lv_color_make(120, 220, 120), 0);
            lv_label_set_text_fmt(s_adm_info,
                                  "SSID: %s\nPass: %s\nIP: 192.168.4.1  Clients: %d\n"
                                  "Connect a device - the console opens itself",
                                  admin_ctl_ssid(), admin_ctl_password(),
                                  admin_ctl_station_count());
        } else {
            lv_obj_set_style_text_color(s_adm_info, lv_color_make(130, 130, 130), 0);
            lv_label_set_text(s_adm_info,
                              "AP off. Enabling opens a WPA2 hotspot with a\n"
                              "fresh M4NT1S-XXX password each time.");
        }
    }
}

static void create_admin_page(void)
{
    s_admin_page = create_sub_page("Admin");
    admin_ctl_init();

    // The big toggle: full content width, ~1/3 of the screen height.
    s_adm_toggle = lv_button_create(s_admin_page);
    lv_obj_set_size(s_adm_toggle, LCD_H_RES - 32, 150);
    lv_obj_set_style_bg_color(s_adm_toggle, lv_color_make(45, 45, 70), 0);
    lv_obj_set_style_bg_color(s_adm_toggle, lv_color_make(70, 70, 100), LV_STATE_PRESSED);
    lv_obj_set_style_radius(s_adm_toggle, 24, 0);
    lv_obj_add_event_cb(s_adm_toggle, admin_toggle_cb, LV_EVENT_CLICKED, NULL);

    s_adm_toggle_lbl = lv_label_create(s_adm_toggle);
    lv_obj_set_style_text_font(s_adm_toggle_lbl, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(s_adm_toggle_lbl, lv_color_white(), 0);
    lv_label_set_text(s_adm_toggle_lbl, "ADMIN AP: OFF\nTAP TO START");
    lv_obj_set_style_text_align(s_adm_toggle_lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_center(s_adm_toggle_lbl);

    // Connection details, refreshed by the 500 ms page timer.
    s_adm_info = lv_label_create(s_admin_page);
    lv_obj_set_style_text_font(s_adm_info, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_adm_info, lv_color_make(130, 130, 130), 0);
    lv_label_set_text(s_adm_info, "AP off.");
    lv_obj_set_style_text_align(s_adm_info, LV_TEXT_ALIGN_CENTER, 0);

    // USB port toggle: green while live, red while detached. Disabling
    // here also survives reboots and cold boots (NVS); restore is this
    // button, the web console toggle, or a panic wipe.
    s_adm_usb_toggle = lv_button_create(s_admin_page);
    lv_obj_set_size(s_adm_usb_toggle, LCD_H_RES - 32, 70);
    lv_obj_set_style_bg_color(s_adm_usb_toggle, lv_color_make(20, 120, 45), 0);
    lv_obj_set_style_radius(s_adm_usb_toggle, 18, 0);
    lv_obj_add_event_cb(s_adm_usb_toggle, usb_toggle_cb, LV_EVENT_CLICKED, NULL);

    s_adm_usb_toggle_lbl = lv_label_create(s_adm_usb_toggle);
    lv_obj_set_style_text_font(s_adm_usb_toggle_lbl, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_adm_usb_toggle_lbl, lv_color_white(), 0);
    lv_label_set_text(s_adm_usb_toggle_lbl, "USB PORT: ACTIVE\nTAP TO HIDE");
    lv_obj_set_style_text_align(s_adm_usb_toggle_lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_center(s_adm_usb_toggle_lbl);
}

// ------------------------------------------------------------
// 500 ms refresh timer (clock + power labels)
// ------------------------------------------------------------
static void pages_timer_cb(lv_timer_t *t)
{
    (void)t;
    if (s_time_page && !lv_obj_has_flag(s_time_page, LV_OBJ_FLAG_HIDDEN)) {
        time_refresh();
    }
    if (s_power_page && !lv_obj_has_flag(s_power_page, LV_OBJ_FLAG_HIDDEN)) {
        power_refresh();
    }
    if (s_gps_page && !lv_obj_has_flag(s_gps_page, LV_OBJ_FLAG_HIDDEN)) {
        gps_refresh();
    }
    if (s_lora_page && !lv_obj_has_flag(s_lora_page, LV_OBJ_FLAG_HIDDEN)) {
        lora_refresh();
    }
    if (s_nfc_page && !lv_obj_has_flag(s_nfc_page, LV_OBJ_FLAG_HIDDEN)) {
        nfc_refresh();
    }
    if ((s_deauth_page && !lv_obj_has_flag(s_deauth_page, LV_OBJ_FLAG_HIDDEN)) ||
        (s_deauth_ch_page && !lv_obj_has_flag(s_deauth_ch_page, LV_OBJ_FLAG_HIDDEN))) {
        deauth_refresh();
    }
    if (s_deauth_bssid_page && !lv_obj_has_flag(s_deauth_bssid_page, LV_OBJ_FLAG_HIDDEN)) {
        deauth_bssid_refresh();
    }
    if (s_hnd_page && !lv_obj_has_flag(s_hnd_page, LV_OBJ_FLAG_HIDDEN)) {
        hnd_refresh();
    }
    // Keep the beacon pages current while any of them is on screen. The
    // SSID list lives on its own sub-page (page_show hides the mode page
    // then), so checking only s_beacon_page left the list stuck on
    // "Scanning..." forever.
    if ((s_beacon_page && !lv_obj_has_flag(s_beacon_page, LV_OBJ_FLAG_HIDDEN)) ||
        (s_beacon_ssid_page && !lv_obj_has_flag(s_beacon_ssid_page, LV_OBJ_FLAG_HIDDEN))) {
        beacon_refresh();
    }
    if (s_blespam_page && !lv_obj_has_flag(s_blespam_page, LV_OBJ_FLAG_HIDDEN)) {
        blespam_refresh();
    }
    if (s_mesh_page && !lv_obj_has_flag(s_mesh_page, LV_OBJ_FLAG_HIDDEN)) {
        mesh_refresh();
    }
    if (s_admin_page && !lv_obj_has_flag(s_admin_page, LV_OBJ_FLAG_HIDDEN)) {
        admin_page_refresh();
    }
}

// ------------------------------------------------------------
// Init
// ------------------------------------------------------------
void ui_pages_init(lv_obj_t *parent_scr)
{
    s_scr = parent_scr;
    s_shade_open = false;
    s_shade_animating = false;

    create_shade();
    create_wifi_page();
    create_time_page();
    create_power_page();
    create_analyzer_page();
    create_gps_page();
    create_lora_page();
    create_nfc_page();
    create_deauth_pages();
    create_hnd_page();
    create_beacon_pages();
    create_blespam_page();
    create_mesh_page();
    create_admin_page();

    // MeshCore-style chat layer: random node id + radio RX callback.
    meshchat_init();

    // GPS receiver front-end: start the UART reader even though no
    // on-board GNSS exists - the page shows live data as soon as an
    // external receiver is wired up.
    if (gps_ctl_init() != ESP_OK) {
        ESP_LOGW(TAG, "GPS UART init failed - GPS page inactive");
    }

    lv_timer_create(pages_timer_cb, 500, NULL);
    ESP_LOGI(TAG, "Sub-pages ready (Wi-Fi/Time/Power/Analyzer/GPS/LoRa/NFC/Deauth/Beacon/BLESpam)");
}
