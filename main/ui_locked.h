#pragma once

#ifdef __cplusplus
extern "C" {
#endif

// ------------------------------------------------------------
// Locked (consumer) watch UI: wallpaper, clock, date, battery,
// real step tracking, scroll-down settings (Wi-Fi / time / power
// with only Sleep + Shutdown). The hidden unlock combo + PIN UI
// are part of this screen (lock_ctl + button_ctl provide input).
// ------------------------------------------------------------

// Build the locked UI. Marks the boot-crash failsafe; the flag is
// cleared at the end of a successful start.
void ui_locked_init(void);

// Flag the RTC "locked boot in progress" marker (call BEFORE the
// locked UI starts so a crash during boot escapes to unlocked).
void ui_locked_mark_boot_started(void);

#ifdef __cplusplus
}
#endif
