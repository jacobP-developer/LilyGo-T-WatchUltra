#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

// NFC service (ST25R3916 via ST's RFAL). Reads ISO14443A cards (UID +
// ATQA/SAK, plus a full data dump for NTAG/Type 2 cards) and can write a
// previously saved Type 2 dump back to a blank T2T card. Dumps are stored
// on the SD card when one is mounted (see sd_ctl.h).

typedef struct {
    bool valid;         // a card was read this session
    bool in_progress;   // read/write operation running
    bool writing;       // current operation is a write
    uint8_t uid[10];
    uint8_t uid_len;
    uint16_t atqa;
    uint8_t sak;
    char type[24];      // "NTAG213", "MIFARE Classic", "ISO14443A"...
    uint16_t dump_len;  // data bytes read (0 = UID-only card)
    bool dumped_to_sd;  // last dump saved on the SD card
    bool write_ok;      // result of the last write attempt
} nfc_card_t;

bool nfc_ctl_ready(void);

nfc_card_t nfc_ctl_get(void);

esp_err_t nfc_ctl_init(void);

// Start an on-demand card read (runs on the NFC worker task).
esp_err_t nfc_ctl_read_async(void);

// Write the last saved Type 2 dump back to a presented T2T card.
// Requires a successful read first. Runs on the NFC worker task.
esp_err_t nfc_ctl_write_async(void);

// Latest worker error/status line ("" when everything is fine).
const char *nfc_ctl_last_error(void);

#ifdef __cplusplus
}
#endif
