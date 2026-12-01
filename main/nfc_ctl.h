#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

// ------------------------------------------------------------
// ST25R3916 NFC front-end (LilyGo T-Watch-Ultra): ISO14443A UID
// read (MIFARE Classic/Ultralight, NTAG, phone HCE...).
// SPI3 shared bus, CS 4, IRQ 5 (polled here, pin not required).
// ------------------------------------------------------------

typedef struct {
    bool     in_progress;  // a read is currently running
    bool     valid;        // last read succeeded
    uint16_t atqa;         // answer-to-request (type info)
    uint8_t  sak;          // select acknowledge
    uint8_t  uid[10];      // 4 or 7 bytes
    uint8_t  uid_len;
} nfc_card_t;

// Bring the chip up over SPI (SET_DEFAULT + oscillator check).
esp_err_t nfc_ctl_init(void);

bool nfc_ctl_ready(void);

// Trigger one card read in the worker task (non-blocking).
esp_err_t nfc_ctl_read_async(void);

// Copy of the current card state for the UI.
nfc_card_t nfc_ctl_get(void);

#ifdef __cplusplus
}
#endif
