#pragma once

#include <stdbool.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

// ------------------------------------------------------------
// USB port control (ESP32-S3 USB D-/D+ on GPIO19/20).
//
// "Disable" detaches the USB data pins from the USB-Serial-JTAG
// peripheral (routed to plain GPIO inputs with pull-downs), so a host
// sees neither a device nor a pull-up: the port is electrically dead
// for data. USB-C charging is unaffected (that path is the AXP2101
// VBUS input, not the data pins).
//
// The state persists in NVS and is re-applied at boot (usb_ctl_init),
// so the watch stays invisible over USB across reboots AND cold boots
// (NVS lives in flash; only a panic wipe erases it back to enabled).
// Re-enable from the watch Admin page (USB port toggle) or the Admin
// web console (/api/security/usb-toggle), or by erasing NVS. A
// permanent, hardware-level option is burning the ESP32-S3 USB-JTAG
// eFuse - deliberately NOT done here (irreversible and kills JTAG).
// BROM download mode (hold BOOT during reset) always overrides the
// runtime detach: the ROM re-initialises the pads itself.
// ------------------------------------------------------------

// Apply the persisted NVS state. Call once early in app_main, before
// anything that could put traffic on the USB pins.
void usb_ctl_init(void);

// Detach the data pins (and keep them detached across reboots).
esp_err_t usb_ctl_disable(void);

// Restore the boot-time pin configuration and clear the NVS flag.
esp_err_t usb_ctl_enable(void);

// Flip the port state (disable when live, enable when detached).
void usb_ctl_toggle(void);

// True while the data pins are detached.
bool usb_ctl_is_disabled(void);

#ifdef __cplusplus
}
#endif
