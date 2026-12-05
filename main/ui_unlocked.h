#pragma once

#include <stdarg.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

void ui_unlocked_init(void);

// Force the UI back to the home page and close any overlay (shade,
// sub-pages). Thread-safe: call with the LVGL lock held (the BOOT-button
// worker task takes it before calling).
void ui_home(void);

// Append a line to the on-device "Logs" page (CLI-style console).
// Thread-safe: acquires the LVGL lock (recursive), so it may be called
// from the Wi-Fi event task, the NimBLE host task, or inside the LVGL
// task itself.
void ui_log_append(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

// Full text of the Logs console (the page below home). Empty string when
// the buffer was never allocated. Read-only - do not modify or free.
const char *ui_log_get(void);

#ifdef __cplusplus
}
#endif
