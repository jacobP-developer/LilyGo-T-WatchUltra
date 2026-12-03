#include "ui_meshcore.h"

#include "board_config.h"
#include "esp_log.h"
#include "esp_lvgl_port.h"
#include "lvgl.h"
#include "meshcore_link.h"
#include <time.h>

#include "ui_pages.h"

static const char *TAG = "UI_MESHCORE";

// ------------------------------------------------------------
// Layout metrics.
// The 2.06" panel's glass has rounded corners (~100 px radius; measured
// by armSeb/Twatch-ultra's geometry mire). Interactive content must stay
// inside a safe area or it gets cut off / untouchable near the edges -
// that is what clipped the old header toggle at the top-right.
// ------------------------------------------------------------
#define MC_SAFE_X     26                     // glass corner radius: keep off the sides
#define MC_SAFE_T     32                     // ... and off the top/bottom edges
#define MC_SAFE_B     32
#define MC_UI_W       (LCD_H_RES - 2 * MC_SAFE_X)          // 358 usable width
#define MC_SCR_H      (LCD_V_RES - MC_SAFE_T - MC_SAFE_B)  // 438 usable height
#define MC_HEADER_H   48
#define MC_STATUS_H   20
#define MC_VIEW_H     (MC_SCR_H - MC_HEADER_H - MC_STATUS_H)
#define MC_INPUT_H    56
#define MC_EDIT_H     110                    // input bar height while editing (full-screen editor)
#define MC_MAX_RENDER 40     // bubbles rendered (most recent N)

// ------------------------------------------------------------
// Screen state
// ------------------------------------------------------------

// Screen objects
static lv_obj_t *s_meshcore_scr = NULL;      // Full-screen container
static lv_obj_t *s_convo_list = NULL;         // Conversation list container
static lv_obj_t *s_chat_view = NULL;          // Chat view container
static lv_obj_t *s_header = NULL;             // Header with title + back button
static lv_obj_t *s_back_btn = NULL;           // Back button
static lv_obj_t *s_title_label = NULL;        // "MeshCore" or conversation name
static lv_obj_t *s_status_label = NULL;       // Radio status line (list view)

// Chat view objects
static lv_obj_t *s_chat_area = NULL;          // Scrollable message area
static lv_obj_t *s_input_bar = NULL;          // Input bar container
static lv_obj_t *s_textarea = NULL;           // Text input field
static lv_obj_t *s_send_btn = NULL;           // Send button
static lv_obj_t *s_kbd = NULL;                // On-screen keyboard
static lv_obj_t *s_kbd_btn = NULL;            // Keyboard toggle button

// Conversation state
static int s_current_convo_idx = -1;         // -1 = showing convo list, >=0 = showing chat
static uint32_t s_last_revision = 0;        // Last seen meshcore revision
static char s_status_cache[48] = "";        // last status text (avoid relabel churn)

// Keep-running toggle: when on, the mesh task keeps owning the radio after
// the screen closes (node stays discoverable/receiving). Default off.
static bool s_mesh_keep_running = false;

// Refresh timer
static lv_timer_t *s_refresh_timer = NULL;

// ------------------------------------------------------------
// Forward declarations
// ------------------------------------------------------------

static void back_btn_exit_cb(lv_event_t *e);
static void back_btn_list_cb(lv_event_t *e);
static void mesh_sw_cb(lv_event_t *e);
static void convo_row_cb(lv_event_t *e);
static void convo_row_cleanup_cb(lv_event_t *e);
static void send_btn_cb(lv_event_t *e);
static void textarea_enter_cb(lv_event_t *e);
static void textarea_click_cb(lv_event_t *e);
static void chat_area_click_cb(lv_event_t *e);
static void kbd_toggle_cb(lv_event_t *e);
static void kbd_ready_cb(lv_event_t *e);
static void refresh_timer_cb(lv_timer_t *timer);

static void ui_meshcore_create_convo_list(void);
static void ui_meshcore_create_chat(void);
static void ui_meshcore_show_convo_list(void);
static void ui_meshcore_show_chat(int convo_idx);
static void ui_meshcore_refresh_convo_list(void);
static void ui_meshcore_refresh_chat(void);
static void ui_meshcore_refresh_status(void);
static void ui_meshcore_send_message(void);
static void ui_meshcore_create_screen(void);
static void ui_meshcore_exit_async_cb(void *arg);
static void ui_meshcore_kbd_show(bool show);

// ------------------------------------------------------------
// Callback helper functions
// ------------------------------------------------------------

static void back_btn_exit_cb(lv_event_t *e)
{
    (void)e;
    ui_meshcore_exit();
}

static void back_btn_list_cb(lv_event_t *e)
{
    (void)e;
    if (s_current_convo_idx >= 0) {
        ui_meshcore_show_convo_list();
    } else {
        ui_meshcore_exit();
    }
}

static void mesh_sw_cb(lv_event_t *e)
{
    lv_obj_t *sw = lv_event_get_target(e);
    s_mesh_keep_running = lv_obj_has_state(sw, LV_STATE_CHECKED);
}

static void convo_row_cleanup_cb(lv_event_t *e)
{
    lv_obj_t *target = lv_event_get_target(e);
    int *idx = (int *)lv_obj_get_user_data(target);
    if (idx) {
        free(idx);
    }
}

static void textarea_enter_cb(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_READY) {
        ui_meshcore_send_message();
    }
}

static void textarea_click_cb(lv_event_t *e)
{
    (void)e;
    if (s_kbd && lv_obj_is_hidden(s_kbd)) {
        ui_meshcore_kbd_show(true);
    }
}

static void chat_area_click_cb(lv_event_t *e)
{
    (void)e;
    if (s_kbd && !lv_obj_is_hidden(s_kbd)) {
        ui_meshcore_kbd_show(false);
    }
}

static void kbd_toggle_cb(lv_event_t *e)
{
    (void)e;
    if (s_kbd) {
        ui_meshcore_kbd_show(lv_obj_is_hidden(s_kbd));
    }
}

static void kbd_ready_cb(lv_event_t *e)
{
    (void)e;
    if (s_textarea) {
        lv_obj_add_state(s_textarea, LV_STATE_FOCUSED);
    }
}

// ------------------------------------------------------------
// Full-screen editing mode: hides the chat area, grows the input
// bar into a large multi-line editor at the top of the view and
// fills the rest with the keyboard. Much bigger keys and tap
// targets than the old bottom overlay.
// ------------------------------------------------------------

static void ui_meshcore_kbd_show(bool show)
{
    if (!s_kbd || !s_input_bar || !s_chat_area || !s_chat_view) return;

    if (show) {
        int kbd_h = MC_VIEW_H - MC_EDIT_H;   // keyboard fills everything below the editor
        lv_obj_add_flag(s_chat_area, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_size(s_input_bar, MC_UI_W, MC_EDIT_H);
        lv_obj_set_pos(s_input_bar, 0, 0);
        lv_obj_set_height(s_textarea, MC_EDIT_H - 14);
        lv_textarea_set_one_line(s_textarea, false);
        lv_obj_clear_flag(s_kbd, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(s_kbd);
        lv_obj_set_pos(s_kbd, 0, MC_HEADER_H + MC_STATUS_H + MC_EDIT_H);
        lv_obj_set_size(s_kbd, MC_UI_W, kbd_h);
        lv_obj_scroll_to_y(s_chat_area, LV_COORD_MAX, LV_ANIM_OFF);
    } else {
        lv_obj_add_flag(s_kbd, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(s_chat_area, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_size(s_input_bar, MC_UI_W, MC_INPUT_H);
        lv_obj_set_pos(s_input_bar, 0, MC_VIEW_H - MC_INPUT_H);
        lv_obj_set_height(s_textarea, MC_INPUT_H - 14);
        lv_textarea_set_one_line(s_textarea, true);
    }
}

// ------------------------------------------------------------
// Create conversation list view
// ------------------------------------------------------------

static void ui_meshcore_create_convo_list(void)
{
    // Clear existing list if any
    if (s_convo_list) {
        lv_obj_del(s_convo_list);
        s_convo_list = NULL;
    }

    s_convo_list = lv_obj_create(s_meshcore_scr);
    lv_obj_set_size(s_convo_list, MC_UI_W, MC_VIEW_H);
    lv_obj_set_pos(s_convo_list, 0, MC_HEADER_H + MC_STATUS_H);
    lv_obj_set_style_bg_color(s_convo_list, lv_color_black(), 0);
    lv_obj_set_style_border_width(s_convo_list, 0, 0);
    lv_obj_set_style_pad_all(s_convo_list, 4, 0);
    lv_obj_set_flex_flow(s_convo_list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_scroll_dir(s_convo_list, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(s_convo_list, LV_SCROLLBAR_MODE_AUTO);
    lv_obj_set_style_pad_row(s_convo_list, 4, 0);

    ui_meshcore_refresh_convo_list();
}

// ------------------------------------------------------------
// Refresh conversation list
// ------------------------------------------------------------

static void ui_meshcore_refresh_convo_list(void)
{
    if (!s_convo_list) return;

    // Clear existing rows
    lv_obj_t *child;
    while ((child = lv_obj_get_child(s_convo_list, 0)) != NULL) {
        lv_obj_del(child);
    }

    // Update header title
    if (s_title_label) {
        lv_label_set_text(s_title_label, "MeshCore");
    }

    // Keep-running toggle row: mesh stays on the radio after leaving the
    // screen. Lives in the list (not the header) — full-width tap target,
    // far from the glass's rounded corners.
    lv_obj_t *mesh_row = lv_obj_create(s_convo_list);
    lv_obj_set_size(mesh_row, LV_PCT(100), 52);
    lv_obj_set_style_bg_color(mesh_row, lv_color_make(20, 20, 20), 0);
    lv_obj_set_style_bg_opa(mesh_row, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(mesh_row, 0, 0);
    lv_obj_set_style_radius(mesh_row, 8, 0);
    lv_obj_set_style_pad_hor(mesh_row, 12, 0);
    lv_obj_clear_flag(mesh_row, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_flex_flow(mesh_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(mesh_row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_t *mesh_lbl = lv_label_create(mesh_row);
    lv_obj_set_style_text_font(mesh_lbl, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(mesh_lbl, lv_color_white(), 0);
    lv_label_set_text(mesh_lbl, "Keep radio on");
    lv_obj_set_flex_grow(mesh_lbl, 1);
    lv_obj_t *mesh_sw = lv_switch_create(mesh_row);
    lv_obj_set_size(mesh_sw, 52, 28);
    if (s_mesh_keep_running) {
        lv_obj_add_state(mesh_sw, LV_STATE_CHECKED);
    }
    lv_obj_add_event_cb(mesh_sw, mesh_sw_cb, LV_EVENT_VALUE_CHANGED, NULL);

    int count = meshcore_convo_count();
    if (count == 0) {
        // Empty state
        lv_obj_t *empty = lv_label_create(s_convo_list);
        lv_obj_set_style_text_font(empty, &lv_font_montserrat_20, 0);
        lv_obj_set_style_text_color(empty, lv_color_make(120, 120, 120), 0);
        lv_label_set_text(empty, "No conversations");
        lv_obj_set_style_text_align(empty, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_align(empty, LV_ALIGN_CENTER, 0, 0);
        return;
    }

    // Create rows for each conversation
    for (int i = 0; i < count; i++) {
        meshcore_convo_info_t convo;
        if (!meshcore_convo_at(i, &convo)) continue;

        lv_obj_t *row = lv_obj_create(s_convo_list);
        lv_obj_set_size(row, LV_PCT(100), 60);
        lv_obj_set_style_bg_color(row, lv_color_make(20, 20, 20), 0);
        lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(row, 0, 0);
        lv_obj_set_style_radius(row, 8, 0);
        lv_obj_set_style_pad_all(row, 8, 0);
        lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_flex_flow(row, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_style_pad_row(row, 2, 0);
        lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);

        // Highlight on press
        lv_obj_set_style_bg_color(row, lv_color_make(40, 40, 60), LV_STATE_PRESSED);

        // Store index in user data
        int *idx = malloc(sizeof(int));
        *idx = i;
        lv_obj_set_user_data(row, idx);
        lv_obj_add_event_cb(row, convo_row_cb, LV_EVENT_CLICKED, NULL);
        lv_obj_add_event_cb(row, convo_row_cleanup_cb, LV_EVENT_DELETE, NULL);

        // Top line: icon + unread dot + name + timestamp
        lv_obj_t *top = lv_obj_create(row);
        lv_obj_set_size(top, LV_PCT(100), LV_SIZE_CONTENT);
        lv_obj_set_style_bg_opa(top, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(top, 0, 0);
        lv_obj_set_style_pad_all(top, 0, 0);
        lv_obj_clear_flag(top, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_flex_flow(top, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(top, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

        // Icon (DM or channel)
        lv_obj_t *icon = lv_label_create(top);
        lv_obj_set_style_text_font(icon, &lv_font_montserrat_20, 0);
        if (convo.is_channel) {
            lv_label_set_text(icon, "#");
            lv_obj_set_style_text_color(icon, lv_color_make(100, 200, 100), 0);
        } else {
            lv_label_set_text(icon, "@");
            lv_obj_set_style_text_color(icon, lv_color_make(100, 150, 255), 0);
        }

        // Unread indicator
        if (convo.has_unread) {
            lv_obj_t *dot = lv_obj_create(top);
            lv_obj_set_size(dot, 12, 12);
            lv_obj_set_style_bg_color(dot, lv_color_make(255, 100, 100), 0);
            lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
            lv_obj_set_style_pad_all(dot, 0, 0);
            lv_obj_set_style_border_width(dot, 0, 0);
        }

        // Name
        lv_obj_t *name = lv_label_create(top);
        lv_obj_set_style_text_font(name, &lv_font_montserrat_16, 0);
        lv_obj_set_style_text_color(name, lv_color_white(), 0);
        lv_obj_set_flex_grow(name, 1);
        lv_label_set_text(name, convo.name);
        lv_label_set_long_mode(name, LV_LABEL_LONG_DOT);

        // Timestamp (if available)
        if (convo.last_activity > 0) {
            // Format as relative time (simplified)
            time_t now = time(NULL);
            time_t diff = now - convo.last_activity;
            char time_buf[20];
            if (diff < 60) {
                snprintf(time_buf, sizeof(time_buf), "%ds", (int)diff);
            } else if (diff < 3600) {
                snprintf(time_buf, sizeof(time_buf), "%dm", (int)(diff / 60));
            } else if (diff < 86400) {
                snprintf(time_buf, sizeof(time_buf), "%dh", (int)(diff / 3600));
            } else {
                snprintf(time_buf, sizeof(time_buf), "%dd", (int)(diff / 86400));
            }
            lv_obj_t *time_label = lv_label_create(top);
            lv_obj_set_style_text_font(time_label, &lv_font_montserrat_14, 0);
            lv_obj_set_style_text_color(time_label, lv_color_make(120, 120, 120), 0);
            lv_label_set_text(time_label, time_buf);
        }

        // Bottom line: preview
        if (convo.preview[0] != '\0') {
            lv_obj_t *preview = lv_label_create(row);
            lv_obj_set_style_text_font(preview, &lv_font_montserrat_14, 0);
            lv_obj_set_style_text_color(preview, lv_color_make(150, 150, 150), 0);
            lv_label_set_text(preview, convo.preview);
            lv_label_set_long_mode(preview, LV_LABEL_LONG_DOT);
            lv_obj_set_width(preview, LV_PCT(100));
        }
    }
}

// ------------------------------------------------------------
// Radio status line (list view): frequency + radio state.
// ------------------------------------------------------------

static void ui_meshcore_refresh_status(void)
{
    if (!s_status_label) return;

    meshcore_state_t st;
    meshcore_get_state(&st);
    char buf[48];
    if (st.radio_ready) {
        snprintf(buf, sizeof(buf), "%lu.%03lu MHz - radio ready",
                 (unsigned long)(st.freq_hz / 1000000u),
                 (unsigned long)((st.freq_hz / 1000u) % 1000u));
    } else if (st.starting) {
        snprintf(buf, sizeof(buf), "radio starting...");
    } else {
        snprintf(buf, sizeof(buf), "radio down - reopen to retry");
    }
    if (strcmp(buf, s_status_cache) != 0) {
        snprintf(s_status_cache, sizeof(s_status_cache), "%s", buf);
        lv_label_set_text(s_status_label, buf);
    }
}

// ------------------------------------------------------------
// Conversation row click callback
// ------------------------------------------------------------

static void convo_row_cb(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) {
        return;
    }
    lv_obj_t *row = lv_event_get_target(e);
    int *idx_ptr = (int *)lv_obj_get_user_data(row);
    if (idx_ptr) {
        int idx = *idx_ptr;
        ui_meshcore_show_chat(idx);
    }
}

// ------------------------------------------------------------
// Send button callback
// ------------------------------------------------------------

static void send_btn_cb(lv_event_t *e)
{
    (void)e;
    ui_meshcore_send_message();
}

// ------------------------------------------------------------
// Create chat view
// ------------------------------------------------------------

static void ui_meshcore_create_chat(void)
{
    // Clear existing chat if any
    if (s_chat_view) {
        lv_obj_del(s_chat_view);
        s_chat_view = NULL;
    }

    s_chat_view = lv_obj_create(s_meshcore_scr);
    lv_obj_set_size(s_chat_view, MC_UI_W, MC_VIEW_H);
    lv_obj_set_pos(s_chat_view, 0, MC_HEADER_H + MC_STATUS_H);
    lv_obj_set_style_bg_color(s_chat_view, lv_color_black(), 0);
    lv_obj_set_style_border_width(s_chat_view, 0, 0);
    lv_obj_set_style_pad_all(s_chat_view, 0, 0);
    lv_obj_clear_flag(s_chat_view, LV_OBJ_FLAG_SCROLLABLE);

    // Chat area (scrollable)
    s_chat_area = lv_obj_create(s_chat_view);
    lv_obj_set_size(s_chat_area, MC_UI_W, MC_VIEW_H - MC_INPUT_H);
    lv_obj_set_pos(s_chat_area, 0, 0);
    lv_obj_set_style_bg_color(s_chat_area, lv_color_black(), 0);
    lv_obj_set_style_border_width(s_chat_area, 0, 0);
    lv_obj_set_style_pad_all(s_chat_area, 8, 0);
    lv_obj_set_flex_flow(s_chat_area, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_scroll_dir(s_chat_area, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(s_chat_area, LV_SCROLLBAR_MODE_AUTO);
    lv_obj_set_style_pad_row(s_chat_area, 4, 0);
    lv_obj_add_event_cb(s_chat_area, chat_area_click_cb, LV_EVENT_CLICKED, NULL);

    // Input bar
    s_input_bar = lv_obj_create(s_chat_view);
    lv_obj_set_size(s_input_bar, MC_UI_W, MC_INPUT_H);
    lv_obj_set_pos(s_input_bar, 0, MC_VIEW_H - MC_INPUT_H);
    lv_obj_set_style_bg_color(s_input_bar, lv_color_make(20, 20, 20), 0);
    lv_obj_set_style_border_width(s_input_bar, 0, 0);
    lv_obj_set_style_pad_all(s_input_bar, 4, 0);
    lv_obj_clear_flag(s_input_bar, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_flex_flow(s_input_bar, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(s_input_bar, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(s_input_bar, 4, 0);
    // The bar itself also opens the editor: the textarea's tappable area is
    // narrow and sits near the (rounded) bottom edge of the glass.
    lv_obj_add_event_cb(s_input_bar, textarea_click_cb, LV_EVENT_CLICKED, NULL);

    // Textarea
    s_textarea = lv_textarea_create(s_input_bar);
    lv_obj_set_flex_grow(s_textarea, 1);
    lv_obj_set_height(s_textarea, MC_INPUT_H - 14);
    lv_textarea_set_one_line(s_textarea, true);
    lv_textarea_set_max_length(s_textarea, MCCORE_MAX_TEXT);
    lv_textarea_set_placeholder_text(s_textarea, "Type a message...");
    lv_obj_set_style_text_font(s_textarea, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_textarea, lv_color_white(), 0);
    lv_obj_set_style_bg_color(s_textarea, lv_color_make(30, 30, 30), 0);
    lv_obj_set_style_border_color(s_textarea, lv_color_make(100, 150, 255), LV_STATE_FOCUSED);
    lv_obj_set_style_border_width(s_textarea, 1, LV_STATE_FOCUSED);
    lv_obj_add_event_cb(s_textarea, textarea_enter_cb, LV_EVENT_READY, NULL);
    lv_obj_add_event_cb(s_textarea, textarea_click_cb, LV_EVENT_CLICKED, NULL);

    // Explicit keyboard toggle: a guaranteed-large tap target that opens or
    // closes the editor (tap-to-focus alone proved unreliable on this panel).
    s_kbd_btn = lv_button_create(s_input_bar);
    lv_obj_set_size(s_kbd_btn, 56, MC_INPUT_H - 14);
    lv_obj_set_style_bg_color(s_kbd_btn, lv_color_make(60, 60, 60), 0);
    lv_obj_set_style_bg_color(s_kbd_btn, lv_color_make(90, 90, 90), LV_STATE_PRESSED);
    lv_obj_set_style_radius(s_kbd_btn, 6, 0);
    lv_obj_set_style_border_width(s_kbd_btn, 0, 0);
    lv_obj_add_event_cb(s_kbd_btn, kbd_toggle_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *kbd_label = lv_label_create(s_kbd_btn);
    lv_obj_set_style_text_font(kbd_label, &lv_font_montserrat_20, 0);
    lv_label_set_text(kbd_label, LV_SYMBOL_KEYBOARD);
    lv_obj_center(kbd_label);

    // Send button
    s_send_btn = lv_button_create(s_input_bar);
    lv_obj_set_size(s_send_btn, 70, MC_INPUT_H - 14);
    lv_obj_set_style_bg_color(s_send_btn, lv_color_make(100, 150, 255), 0);
    lv_obj_set_style_bg_color(s_send_btn, lv_color_make(150, 200, 255), LV_STATE_PRESSED);
    lv_obj_set_style_radius(s_send_btn, 6, 0);
    lv_obj_set_style_border_width(s_send_btn, 0, 0);
    lv_obj_add_event_cb(s_send_btn, send_btn_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *send_label = lv_label_create(s_send_btn);
    lv_obj_set_style_text_font(send_label, &lv_font_montserrat_16, 0);
    lv_label_set_text(send_label, "Send");
    lv_obj_center(send_label);

    // Keyboard — full-screen editor overlay (see ui_meshcore_kbd_show),
    // hidden by default. Sized once here; show/hide only toggles visibility.
    s_kbd = lv_keyboard_create(s_meshcore_scr);
    lv_obj_set_size(s_kbd, MC_UI_W, MC_VIEW_H - MC_EDIT_H);
    lv_obj_add_flag(s_kbd, LV_OBJ_FLAG_HIDDEN);
    lv_keyboard_set_textarea(s_kbd, s_textarea);
    lv_keyboard_set_popovers(s_kbd, false);
    lv_obj_set_style_text_font(s_kbd, &lv_font_montserrat_20, LV_PART_ITEMS);
    lv_obj_add_event_cb(s_kbd, kbd_ready_cb, LV_EVENT_READY, NULL);

    ui_meshcore_refresh_chat();
}

// ------------------------------------------------------------
// Refresh chat messages
// ------------------------------------------------------------

static void ui_meshcore_refresh_chat(void)
{
    if (!s_chat_area || s_current_convo_idx < 0) return;

    // Clear existing messages
    lv_obj_t *child;
    while ((child = lv_obj_get_child(s_chat_area, 0)) != NULL) {
        lv_obj_del(child);
    }

    // Get conversation info
    meshcore_convo_info_t convo;
    if (!meshcore_convo_at(s_current_convo_idx, &convo)) {
        return;
    }

    // Update header title
    if (s_title_label) {
        lv_label_set_text(s_title_label, convo.name);
    }

    // Open the conversation (marks as read)
    int msg_count = meshcore_open_convo(s_current_convo_idx);

    if (msg_count == 0) {
        // No messages
        lv_obj_t *empty = lv_label_create(s_chat_area);
        lv_obj_set_style_text_font(empty, &lv_font_montserrat_16, 0);
        lv_obj_set_style_text_color(empty, lv_color_make(120, 120, 120), 0);
        lv_label_set_text(empty, "No messages yet");
        lv_obj_set_style_text_align(empty, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_align(empty, LV_ALIGN_CENTER, 0, 0);
        return;
    }

    // Render only the most recent MC_MAX_RENDER messages — a full history
    // (100 bubbles) makes rebuilds on every incoming packet visibly laggy.
    int first = msg_count > MC_MAX_RENDER ? msg_count - MC_MAX_RENDER : 0;
    if (first > 0) {
        lv_obj_t *more = lv_label_create(s_chat_area);
        lv_obj_set_style_text_font(more, &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(more, lv_color_make(120, 120, 120), 0);
        lv_label_set_text_fmt(more, "... %d older", first);
    }

    for (int i = first; i < msg_count; i++) {
        meshcore_msg_t msg;
        if (!meshcore_msg_at(s_current_convo_idx, i, &msg)) continue;

        // Row wrapper: full-width, aligns the bubble right for self / left
        // for others (flex children can't be aligned individually).
        lv_obj_t *line = lv_obj_create(s_chat_area);
        lv_obj_set_size(line, LV_PCT(100), LV_SIZE_CONTENT);
        lv_obj_set_style_bg_opa(line, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(line, 0, 0);
        lv_obj_set_style_pad_all(line, 0, 0);
        lv_obj_clear_flag(line, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_flex_flow(line, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(line,
                              msg.from_self ? LV_FLEX_ALIGN_END : LV_FLEX_ALIGN_START,
                              LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

        lv_obj_t *bubble = lv_obj_create(line);
        lv_obj_set_width(bubble, LV_PCT(85));
        lv_obj_set_style_pad_all(bubble, 8, 0);
        lv_obj_set_style_pad_row(bubble, 4, 0);
        lv_obj_set_flex_flow(bubble, LV_FLEX_FLOW_COLUMN);

        if (msg.from_self) {
            // Sent message - blue background
            lv_obj_set_style_bg_color(bubble, lv_color_make(50, 100, 200), 0);
            lv_obj_set_style_bg_opa(bubble, LV_OPA_80, 0);
            lv_obj_set_style_radius(bubble, 12, 0);
        } else {
            // Received message - dark grey background
            lv_obj_set_style_bg_color(bubble, lv_color_make(60, 60, 60), 0);
            lv_obj_set_style_bg_opa(bubble, LV_OPA_80, 0);
            lv_obj_set_style_radius(bubble, 12, 0);

            // Sender name (for DMs)
            lv_obj_t *sender = lv_label_create(bubble);
            lv_obj_set_style_text_font(sender, &lv_font_montserrat_14, 0);
            lv_obj_set_style_text_color(sender, lv_color_make(150, 200, 255), 0);
            lv_label_set_text(sender, msg.sender);
            lv_label_set_long_mode(sender, LV_LABEL_LONG_DOT);
        }

        // Message text
        lv_obj_t *text = lv_label_create(bubble);
        lv_obj_set_style_text_font(text, &lv_font_montserrat_16, 0);
        lv_obj_set_style_text_color(text, lv_color_white(), 0);
        lv_label_set_text(text, msg.text);
        lv_label_set_long_mode(text, LV_LABEL_LONG_WRAP);
        lv_obj_set_width(text, LV_PCT(100));

        // Metadata (time, hops)
        lv_obj_t *meta = lv_obj_create(bubble);
        lv_obj_set_size(meta, LV_PCT(100), LV_SIZE_CONTENT);
        lv_obj_set_style_bg_opa(meta, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(meta, 0, 0);
        lv_obj_set_style_pad_all(meta, 0, 0);
        lv_obj_set_flex_flow(meta, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(meta, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

        char meta_buf[64];
        if (msg.timestamp > 0) {
            time_t t = msg.timestamp;
            struct tm tm_buf;
            localtime_r(&t, &tm_buf);
            strftime(meta_buf, sizeof(meta_buf), "%H:%M", &tm_buf);
        } else {
            snprintf(meta_buf, sizeof(meta_buf), "%u hops", msg.hops);
        }
        lv_obj_t *meta_label = lv_label_create(meta);
        lv_obj_set_style_text_font(meta_label, &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(meta_label, lv_color_make(120, 120, 120), 0);
        lv_label_set_text(meta_label, meta_buf);
    }

    // Scroll to bottom
    lv_obj_scroll_to_y(s_chat_area, LV_COORD_MAX, LV_ANIM_OFF);
}

// ------------------------------------------------------------
// Send message
// ------------------------------------------------------------

static void ui_meshcore_send_message(void)
{
    if (!s_textarea || s_current_convo_idx < 0) return;

    const char *text = lv_textarea_get_text(s_textarea);
    if (text == NULL || text[0] == '\0') return;

    // Send via meshcore
    int result = meshcore_send_to(s_current_convo_idx, text);
    if (result == 0) {
        ESP_LOGI(TAG, "Message queued for convo %d", s_current_convo_idx);
        lv_textarea_set_text(s_textarea, "");
        ui_meshcore_kbd_show(false);
        ui_meshcore_refresh_chat();
    } else {
        ESP_LOGW(TAG, "Failed to queue message: %d", result);
    }
}

// ------------------------------------------------------------
// Show convo list / chat view
// ------------------------------------------------------------

static void ui_meshcore_show_convo_list(void)
{
    // Hide chat view if visible
    if (s_chat_view) {
        lv_obj_add_flag(s_chat_view, LV_OBJ_FLAG_HIDDEN);
    }
    if (s_kbd) {
        lv_obj_add_flag(s_kbd, LV_OBJ_FLAG_HIDDEN);
    }

    // Show convo list
    if (!s_convo_list) {
        ui_meshcore_create_convo_list();
    }
    lv_obj_clear_flag(s_convo_list, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_convo_list);

    // Update back button behavior - use exit callback
    if (s_back_btn) {
        lv_obj_remove_event_cb(s_back_btn, back_btn_list_cb);
        lv_obj_add_event_cb(s_back_btn, back_btn_exit_cb, LV_EVENT_CLICKED, NULL);
    }

    // Update header
    if (s_title_label) {
        lv_label_set_text(s_title_label, "MeshCore");
    }

    // Refresh list
    ui_meshcore_refresh_convo_list();
}

static void ui_meshcore_show_chat(int convo_idx)
{
    s_current_convo_idx = convo_idx;

    // Hide convo list
    if (s_convo_list) {
        lv_obj_add_flag(s_convo_list, LV_OBJ_FLAG_HIDDEN);
    }

    // Show chat view
    if (!s_chat_view) {
        ui_meshcore_create_chat();
    }
    lv_obj_clear_flag(s_chat_view, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_chat_view);

    // Update back button behavior
    if (s_back_btn) {
        lv_obj_remove_event_cb(s_back_btn, back_btn_exit_cb);
        lv_obj_add_event_cb(s_back_btn, back_btn_list_cb, LV_EVENT_CLICKED, NULL);
    }

    // Refresh chat
    ui_meshcore_refresh_chat();
}

// ------------------------------------------------------------
// Refresh timer callback
// ------------------------------------------------------------

static void refresh_timer_cb(lv_timer_t *timer)
{
    (void)timer;

    // Status line refreshes regardless of revision (shows start progress)
    ui_meshcore_refresh_status();

    uint32_t revision = meshcore_revision();
    if (revision != s_last_revision) {
        s_last_revision = revision;
        ESP_LOGD(TAG, "Revision changed: %u", (unsigned)revision);

        if (!lvgl_port_lock(200)) {
            return;
        }

        if (s_current_convo_idx >= 0) {
            ui_meshcore_refresh_chat();
        } else {
            ui_meshcore_refresh_convo_list();
        }

        lvgl_port_unlock();
    }
}

// ------------------------------------------------------------
// Async exit callback
// ------------------------------------------------------------

static void ui_meshcore_exit_async_cb(void *arg)
{
    (void)arg;
    // This runs in the LVGL task context via lv_async_call
    esp_err_t err = meshcore_stop();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to stop meshcore: %d", err);
    } else {
        ESP_LOGI(TAG, "MeshCore stopped");
    }
}

// ------------------------------------------------------------
// Create main screen
// ------------------------------------------------------------

static void ui_meshcore_create_screen(void)
{
    // Take LVGL lock
    if (!lvgl_port_lock(0)) {
        ESP_LOGE(TAG, "Failed to acquire LVGL lock");
        return;
    }

    lv_obj_t *scr = lv_screen_active();

    // Create full-screen container, inset into the glass's rounded-corner
    // safe area (see MC_SAFE_* above). Absolute layout — no flex on this
    // container (the keyboard overlay and aligned children need fixed
    // positions).
    s_meshcore_scr = lv_obj_create(scr);
    lv_obj_set_size(s_meshcore_scr, MC_UI_W, MC_SCR_H);
    lv_obj_set_pos(s_meshcore_scr, MC_SAFE_X, MC_SAFE_T);
    lv_obj_set_style_bg_color(s_meshcore_scr, lv_color_black(), 0);
    lv_obj_set_style_border_width(s_meshcore_scr, 0, 0);
    lv_obj_clear_flag(s_meshcore_scr, LV_OBJ_FLAG_SCROLLABLE);

    // Header
    s_header = lv_obj_create(s_meshcore_scr);
    lv_obj_set_size(s_header, MC_UI_W, MC_HEADER_H);
    lv_obj_set_pos(s_header, 0, 0);
    lv_obj_set_style_bg_color(s_header, lv_color_make(20, 20, 20), 0);
    lv_obj_set_style_border_width(s_header, 0, 0);
    lv_obj_set_style_pad_all(s_header, 4, 0);
    lv_obj_clear_flag(s_header, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_flex_flow(s_header, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(s_header, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(s_header, 6, 0);

    // Back button
    s_back_btn = lv_button_create(s_header);
    lv_obj_set_size(s_back_btn, 56, MC_HEADER_H - 12);
    lv_obj_set_style_bg_color(s_back_btn, lv_color_make(20, 20, 20), 0);
    lv_obj_set_style_bg_color(s_back_btn, lv_color_make(40, 40, 40), LV_STATE_PRESSED);
    lv_obj_set_style_border_width(s_back_btn, 0, 0);
    lv_obj_add_event_cb(s_back_btn, back_btn_exit_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *back_label = lv_label_create(s_back_btn);
    lv_obj_set_style_text_font(back_label, &lv_font_montserrat_20, 0);
    lv_label_set_text(back_label, LV_SYMBOL_LEFT);
    lv_obj_center(back_label);

    // Title
    s_title_label = lv_label_create(s_header);
    lv_obj_set_style_text_font(s_title_label, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(s_title_label, lv_color_white(), 0);
    lv_label_set_text(s_title_label, "MeshCore");
    lv_obj_set_flex_grow(s_title_label, 1);
    lv_obj_set_style_text_align(s_title_label, LV_TEXT_ALIGN_CENTER, 0);

    // (The "keep radio running" toggle lives in the conversation list now:
    // at the header's top-right corner it was cut off by the panel's
    // rounded glass and nearly impossible to tap.)

    // Status bar (radio state line)
    s_status_label = lv_label_create(s_meshcore_scr);
    lv_obj_set_size(s_status_label, MC_UI_W, MC_STATUS_H);
    lv_obj_set_pos(s_status_label, 0, MC_HEADER_H);
    lv_obj_set_style_text_font(s_status_label, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_status_label, lv_color_make(140, 140, 140), 0);
    lv_obj_set_style_pad_left(s_status_label, 8, 0);
    lv_label_set_text(s_status_label, "");

    // Start meshcore if not running. This only spawns the start task and
    // returns immediately — the heavy init (NVS, JSON, radio claim) runs on
    // its own task so the UI never blocks.
    esp_err_t err = meshcore_start();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to start meshcore: %d", err);
    }

    // Create conversation list
    ui_meshcore_create_convo_list();

    // Start refresh timer
    s_refresh_timer = lv_timer_create(refresh_timer_cb, 500, NULL);
    lv_timer_set_repeat_count(s_refresh_timer, -1); // Infinite repeat

    // Release LVGL lock
    lvgl_port_unlock();
}

// ------------------------------------------------------------
// Public API: Check if meshcore screen is open
// ------------------------------------------------------------

bool ui_meshcore_is_open(void)
{
    return s_meshcore_scr != NULL && !lv_obj_is_hidden(s_meshcore_scr);
}

// ------------------------------------------------------------
// Public API: Exit MeshCore screen
// ------------------------------------------------------------

void ui_meshcore_exit(void)
{
    if (!s_meshcore_scr) return;

    // Hide screen first
    lv_obj_add_flag(s_meshcore_scr, LV_OBJ_FLAG_HIDDEN);

    // Stop refresh timer
    if (s_refresh_timer) {
        lv_timer_del(s_refresh_timer);
        s_refresh_timer = NULL;
    }

    // Clean up objects
    if (s_convo_list) {
        lv_obj_del(s_convo_list);
        s_convo_list = NULL;
    }
    if (s_chat_view) {
        lv_obj_del(s_chat_view);
        s_chat_view = NULL;
    }
    if (s_header) {
        lv_obj_del(s_header);
        s_header = NULL;
    }

    s_back_btn = NULL;
    s_title_label = NULL;
    s_status_label = NULL;
    s_status_cache[0] = '\0';
    s_chat_area = NULL;
    s_input_bar = NULL;
    s_textarea = NULL;
    s_send_btn = NULL;
    s_kbd_btn = NULL;
    s_kbd = NULL;
    s_current_convo_idx = -1;
    s_last_revision = 0;

    // Delete screen
    lv_obj_del(s_meshcore_scr);
    s_meshcore_scr = NULL;

    // Stop meshcore in async manner to avoid blocking LVGL task — unless the
    // keep-running toggle is on, in which case the mesh task stays alive and
    // keeps the radio (node continues receiving; reopening the screen
    // re-attaches to it because meshcore_start() is idempotent).
    if (!s_mesh_keep_running) {
        lv_async_call(ui_meshcore_exit_async_cb, NULL);
    }
}

// ------------------------------------------------------------
// Public API: Open meshcore screen
// ------------------------------------------------------------

void ui_pages_open_meshcore(void)
{
    // If already open, just bring to front
    if (s_meshcore_scr) {
        lv_obj_clear_flag(s_meshcore_scr, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(s_meshcore_scr);
        return;
    }

    ui_meshcore_create_screen();
}
