#pragma once

#ifdef __cplusplus
extern "C" {
#endif

#include "lvgl.h"
#include "network_ctl.h"

// ------------------------------------------------------------
// Pull-down quick-settings shade + feature sub-pages
// (Wi-Fi setup, Time & timezone, Power management).
//
// Created by ui_pages_init() on the active screen, layered ABOVE the
// main tileview and BELOW the page-transition cover.
// ------------------------------------------------------------

void ui_pages_init(lv_obj_t *parent_scr);

// Shade
void ui_shade_open(void);
void ui_shade_close(void);
bool ui_shade_is_open(void);

// Hide the shade and any open sub-page (used by ui_home()).
void ui_pages_close_overlays(void);

// Open a feature sub-page (used by the app-grid buttons).
void ui_pages_open_analyzer(void);
void ui_pages_open_gps(void);
void ui_pages_open_lora(void);
void ui_pages_open_nfc(void);
void ui_pages_open_deauth(void);
void ui_pages_open_handshake(void);
void ui_pages_open_beacon(void);
void ui_pages_open_ble_spam(void);
void ui_pages_open_meshchat(void);
void ui_pages_open_meshcore(void);
void ui_pages_open_admin(void);

// Net state hook: call from the net_state_cb so the Wi-Fi page can
// refresh its list/status. Takes the LVGL lock itself.
void ui_pages_net_state(const net_state_t *st);

#ifdef __cplusplus
}
#endif
