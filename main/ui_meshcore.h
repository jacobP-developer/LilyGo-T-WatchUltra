#pragma once

#ifdef __cplusplus
extern "C" {
#endif

#include "lvgl.h"

// Open the MeshCore UI screen
void ui_pages_open_meshcore(void);

// Check if MeshCore screen is currently open
bool ui_meshcore_is_open(void);

// Exit MeshCore screen (called from ui_home / close_overlays)
void ui_meshcore_exit(void);

#ifdef __cplusplus
}
#endif
