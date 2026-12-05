#include "usb_ctl.h"

#include "driver/gpio.h"
#include "driver/usb_serial_jtag.h"
#include "esp_efuse.h"
#include "esp_efuse_table.h"
#include "esp_log.h"
#include "hal/usb_serial_jtag_ll.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "soc/io_mux_reg.h"
#include "soc/gpio_periph.h"

#define USB_TAG "USBCTL"

// ESP32-S3 native USB: GPIO19 = D-, GPIO20 = D+.
//
// How the pad attach actually works on the S3: the USB PHY owns the pads
// through the USB_SERIAL_JTAG.conf0.usb_pad_enable gate (an analog path,
// NOT an IO_MUX function - the IDF USB PHY driver never touches IO_MUX).
// The device-side 1.5k D+ pull-up lives behind that gate. An IO_MUX
// pull-down on the pads (what the detach uses) overpowers the pull-up
// and the host sees the device vanish.
//
// CRITICAL: the USJ registers AND the IO_MUX pad config survive soft
// restarts (esp_restart) - IDF deliberately avoids resetting the USJ
// module at boot (see esp_system/port/soc/esp32s3/clk.c: "should not
// reset USJ registers ... otherwise usb pad will be enabled again").
// So a detach leaks into every subsequent soft-rebooted boot even when
// the NVS flag is clear, and only a USJ module reset, a power-on reset,
// or an explicit re-attach brings the port back. usb_ctl_reattach()
// below does exactly that and runs on every boot where the flag is
// clear, plus on every enable.

#define USB_DN_GPIO GPIO_NUM_19
#define USB_DP_GPIO GPIO_NUM_20

#define USB_NVS_NAMESPACE "usbctl"
#define USB_NVS_KEY "disabled"

static bool s_disabled;
static bool s_driver_installed; // IDF USJ driver present before disable

static void pins_detach(void)
{
    // GPIO function + input + pull-down: the 45k pulldown swamps the
    // PHY's 1.5k D+ pull-up, so the line idles at SE0 - the host reads
    // the port as nothing connected. USB-C charging is unaffected (that
    // path is the AXP2101 VBUS input, not the data pins).
    gpio_config_t io = {
        .pin_bit_mask = (1ULL << USB_DN_GPIO) | (1ULL << USB_DP_GPIO),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_ENABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&io); // also routes the pads through the GPIO matrix
}

// Bring the USB port back to its power-on state from ANY prior state
// (fresh boot, soft-rebooted stale detach, or a runtime disable).
static void usb_ctl_reattach(void)
{
    // Required by the RCC-atomic hal macros below (see clk.c usage).
    int __DECLARE_RCC_ATOMIC_ENV __attribute__((unused));
    // 1) Pulse the USJ module reset. This clears a latched
    //    disconnect/stale conf0 no matter what a previous session left
    //    behind; the reset default leaves the pad gate ENABLED (that is
    //    exactly why esp_system avoids resetting the module at boot).
    usb_serial_jtag_ll_enable_bus_clock(true);
    usb_serial_jtag_ll_reset_register();
    // 2) PHY gate explicitly on - its D+ pull-up reappearing is what
    //    makes the host (re-)enumerate.
    usb_serial_jtag_ll_phy_enable_pad(true);
    // 3) Pads back to the power-on default: whole IO_MUX word to 0
    //    (default function, no pulls, no sleep overrides). Deliberately
    //    NOT a runtime-captured word: a capture taken after a previous
    //    session's detach would just re-apply the detach.
    WRITE_PERI_REG(PERIPHS_IO_MUX_GPIO19_U, 0);
    WRITE_PERI_REG(PERIPHS_IO_MUX_GPIO20_U, 0);
}

static void persist(bool disabled)
{
    nvs_handle_t h;
    if (nvs_open(USB_NVS_NAMESPACE, NVS_READWRITE, &h) != ESP_OK) {
        return;
    }
    nvs_set_u8(h, USB_NVS_KEY, disabled ? 1 : 0);
    nvs_commit(h);
    nvs_close(h);
}

void usb_ctl_init(void)
{
    static bool s_inited;
    if (s_inited) {
        return;
    }
    s_inited = true;

    // NVS must be up before the flag is read: this runs before
    // opsec_init()'s nvs_flash_init(), and with NVS uninitialised the
    // read silently failed and every boot re-enabled USB no matter what
    // was persisted.
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        nvs_flash_init();
    }

    nvs_handle_t h;
    uint8_t disabled = 0;
    if (nvs_open(USB_NVS_NAMESPACE, NVS_READONLY, &h) == ESP_OK) {
        nvs_get_u8(h, USB_NVS_KEY, &disabled);
        nvs_close(h);
    }
    if (disabled) {
        // Detach BOTH layers: the PHY-to-pad gate (that is where the D+
        // pull-up lives) and the pad routing itself.
        int __DECLARE_RCC_ATOMIC_ENV __attribute__((unused));
        usb_serial_jtag_ll_enable_bus_clock(true);
        usb_serial_jtag_ll_phy_enable_pad(false);
        pins_detach();
        s_disabled = true;
        ESP_LOGW(USB_TAG, "USB data pins detached (persisted state)");
    } else {
        // Self-heal: USJ + pad state survives soft restarts, so a prior
        // session's disable (or a crashed enable) leaks into this boot
        // even though the flag is clear. Re-attach unconditionally; on a
        // healthy boot this is a no-op with the port already up.
        usb_ctl_reattach();
    }

    // Informational only - nothing here writes eFuses. The detach is
    // runtime state: every chip reset re-initialises the pads from
    // scratch, so holding BOOT during a reset (or after a cold shutdown,
    // while applying USB power) still reaches the ROM download mode over
    // USB. Only these eFuses could block that, and none are burned.
    ESP_LOGI(USB_TAG, "BROM download: %s (USB-SJ dl %s, USB-OTG dl %s, USB-JTAG %s)",
             esp_efuse_read_field_bit(ESP_EFUSE_DIS_DOWNLOAD_MODE) ? "BLOCKED" : "available",
             esp_efuse_read_field_bit(ESP_EFUSE_DIS_USB_SERIAL_JTAG_DOWNLOAD_MODE) ? "dis" : "ok",
             esp_efuse_read_field_bit(ESP_EFUSE_DIS_USB_OTG_DOWNLOAD_MODE) ? "dis" : "ok",
             esp_efuse_read_field_bit(ESP_EFUSE_DIS_USB_JTAG) ? "dis" : "ok");
}

esp_err_t usb_ctl_disable(void)
{
    if (s_disabled) {
        return ESP_OK;
    }
    // If the IDF USJ driver is up, stop it so nothing pushes traffic
    // onto the detached pins; usb_ctl_enable() re-installs it. The ROM
    // console (not driver-based) needs no extra handling.
    s_driver_installed = usb_serial_jtag_is_driver_installed();
    if (s_driver_installed) {
        usb_serial_jtag_driver_uninstall();
    }
    // Gate the PHY off first: its D+ pull-up disappearing is what makes
    // the host see the device vanish. Then detach the pads as well so
    // nothing can reach the lines.
    int __DECLARE_RCC_ATOMIC_ENV __attribute__((unused));
    usb_serial_jtag_ll_enable_bus_clock(true);
    usb_serial_jtag_ll_phy_enable_pad(false);
    pins_detach();
    persist(true);
    s_disabled = true;
    ESP_LOGW(USB_TAG, "USB disabled: data pins detached, flag persisted");
    return ESP_OK;
}

esp_err_t usb_ctl_enable(void)
{
    if (!s_disabled) {
        return ESP_OK;
    }
    // Full re-attach including the USJ module reset: without the reset
    // the controller keeps its latched disconnect and never re-enumerates
    // even with the pads electrically restored (seen in the field).
    usb_ctl_reattach();
    if (s_driver_installed) {
        usb_serial_jtag_driver_config_t cfg = USB_SERIAL_JTAG_DRIVER_CONFIG_DEFAULT();
        if (usb_serial_jtag_driver_install(&cfg) == ESP_OK) {
            s_driver_installed = false;
        }
    }
    persist(false);
    s_disabled = false;
    ESP_LOGI(USB_TAG, "USB restored (module reset + pads re-attached)");
    return ESP_OK;
}

void usb_ctl_toggle(void)
{
    if (usb_ctl_is_disabled()) {
        usb_ctl_enable();
    } else {
        usb_ctl_disable();
    }
}

bool usb_ctl_is_disabled(void)
{
    return s_disabled;
}
