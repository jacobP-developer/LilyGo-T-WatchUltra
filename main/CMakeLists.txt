idf_component_register(
    SRCS "main.c" "ui_unlocked.c" "ui_pages.c" "board_init.c" "network_ctl.c" "time_ctl.c" "power_ctl.c" "button_ctl.c" "gps_ctl.c" "wifi_tools.c" "hnd_export.c" "lora_ctl.c" "nfc_ctl.c" "ble_spam.c" "opsec.c" "meshchat.c" "ui_meshcore.c" "ui_locked.c" "lock_ctl.c" "step_ctl.c" "sd_ctl.c" "admin_ctl.c" "usb_ctl.c" "assets/wallpaper_locked.c" "assets/wallpaper_unlocked.c"
    INCLUDE_DIRS "."
    REQUIRES
        esp_lcd
        esp_lvgl_port
        driver
        esp_lcd_co5300
        esp_lcd_touch_cst9217
        esp_timer
        esp_wifi
        esp_event
        esp_netif
        esp_http_server
        mbedtls
        nvs_flash
        efuse
        bt
        esp_hw_support
        heap
        lwip
        meshcore
        bhy2
        fatfs
        sdmmc
        rfal
)

# The precompiled WiFi lib defines ieee80211_raw_frame_sanity_check()
# as a STRONG symbol in IDF 5.x and esp_wifi_80211_tx() uses it to
# reject deauth frames ("unsupport frame type: 0c0"). wifi_tools.c
# provides the standard overriding no-op; allow the (intentional)
# duplicate definition to win at link time.
idf_build_set_property(LINK_OPTIONS "-Wl,-z,muldefs" APPEND)
