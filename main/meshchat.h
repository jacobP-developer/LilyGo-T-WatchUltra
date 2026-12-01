#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

// ------------------------------------------------------------
// MeshCore-style LoRa chat (networking layer).
//
// Packet layout (fits the MeshCore packet idea, plaintext variant):
//   byte 0   destination (0xFF = flood/broadcast)
//   byte 1   TTL (decremented by relays; this build sends 0x7F)
//   byte 2   type (0x02 ping, 0x03 pong, 0x04 text)
//   bytes3-6 source node id (4 printable chars, random per boot)
//   bytes7+  payload (NUL-terminated text)
//
// The radio layer is lora_ctl (SX1262, 868 MHz SF7 BW125). A future
// build can add relay/repeat of TTL>0 packets and the MeshCore
// AES-encrypted variants without touching the UI.
// ------------------------------------------------------------

#define MESHCHAT_MAX_TEXT   96
#define MESHCHAT_MAX_LINES  14

// Wire the layer to the radio. Call once after ui_pages_init()
// (it registers a radio RX callback). Safe to call from app_main.
void meshchat_init(void);

// This node's 4-char id (random per boot, like MeshCore node names).
const char *meshchat_name(void);

// Send a broadcast text message. Returns ESP_OK if queued to the radio.
esp_err_t meshchat_send_text(const char *text);

// Send a ping (the receiving side auto-replies with a pong that
// carries RSSI back).
esp_err_t meshchat_ping(void);

// Radio stats since boot.
uint32_t meshchat_tx_count(void);
uint32_t meshchat_rx_count(void);

// Snapshot of the chat ring buffer into `out` (NUL-separated lines,
// out_len bytes). Returns the number of bytes written. Safe from the
// LVGL task.
size_t meshchat_recent(char *out, size_t out_len);

#ifdef __cplusplus
}
#endif
