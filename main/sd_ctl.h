#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

// SD card service: watches the XL9555 insert-detect pin, powers the card
// rail (ALDO1) only while a card is present, and mounts/unmounts the FAT
// filesystem on the shared SPI bus. NFC dumps (and anything else) go under
// sd_ctl_mount_point().

typedef enum {
    SD_STATE_NO_CARD = 0,   // no card detected
    SD_STATE_MOUNTED,       // card present, FAT mounted at /sdcard
    SD_STATE_ERROR,         // card present but mount failed (bad FS?)
} sd_state_t;

// Starts the detect/mount worker. Safe to call once.
void sd_ctl_init(void);

sd_state_t sd_ctl_state(void);

// True while a card is physically detected (even if mount failed).
bool sd_ctl_present(void);

// Mount point (always "/sdcard"); only usable when sd_ctl_state() is
// SD_STATE_MOUNTED.
const char *sd_ctl_mount_point(void);

#ifdef __cplusplus
}
#endif
