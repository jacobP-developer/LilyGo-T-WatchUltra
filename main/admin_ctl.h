#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

// ------------------------------------------------------------
// Admin web console.
//
// The Admin UI page toggles a WPA2 softAP ("M4NT1S", password
// "M4NT1S-XXX" with 3 random capital letters, regenerated on every
// enable). Connected devices are pulled into the console by a captive
// portal: a DNS server on 192.168.4.1 answering every name, plus an
// HTTP redirect for the OS connectivity probes, so the login screen /
// browser opens the command UI at http://192.168.4.1/ automatically.
//
// The console serves a status JSON and command endpoints grouped in
// categories: Power states, Security, Radios, Display, Device.
// Destructive commands (cold shutdown, panic wipe, USB disable, lock)
// require a two-step click confirmation.
// ------------------------------------------------------------

// Create the worker (queue + task). Call once from ui_pages_init.
void admin_ctl_init(void);

// Post a start/stop toggle to the worker. Safe from the LVGL task.
void admin_ctl_toggle(void);

bool admin_ctl_is_active(void);
const char *admin_ctl_ssid(void);      // "M4NT1S"
const char *admin_ctl_password(void);  // "M4NT1S-XYZ", valid while active
int admin_ctl_station_count(void);     // connected clients, -1 when off

#ifdef __cplusplus
}
#endif
