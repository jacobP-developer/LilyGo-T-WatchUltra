#pragma once

// ------------------------------------------------------------
// MeshCore link layer — C interface between the watch firmware
// (LVGL UI in main/) and the MeshCore stack in components/meshcore.
//
// meshcore_start() claims the SX1262 exclusively (the custom
// LoRa chat path is frozen while it runs), spins up the mesh task
// running the MCLite MeshManager loop, and mirrors the message
// store into a polling-friendly snapshot for the UI.
//
// meshcore_stop() halts the mesh task and releases the radio back
// to the stock chat parameters.
// ------------------------------------------------------------

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define MCCORE_MAX_NAME     48
#define MCCORE_MAX_TEXT     200
#define MCCORE_MAX_CONVOS   56
#define MCCORE_MAX_MSGS     100   // mirrors messaging.max_history_per_chat

typedef struct {
    char     name[MCCORE_MAX_NAME];
    uint8_t  pubkey[32];       // DM: contact key; channel: zeroed
    bool     is_channel;
    bool     is_private;
    bool     read_only;
    bool     online;           // DMs: heard this session
    bool     has_unread;
    uint32_t last_activity;    // unix ts if sane, else 0
    char     preview[MCCORE_MAX_TEXT / 2];  // last message snippet
} meshcore_convo_info_t;

typedef struct {
    bool     from_self;
    char     sender[MCCORE_MAX_NAME];
    char     text[MCCORE_MAX_TEXT];
    uint32_t timestamp;    // unix ts (or millis-based fallback)
    uint8_t  status;       // 0=sending 1=sent 2=delivered 3=failed
    uint8_t  hops;
} meshcore_msg_t;

typedef struct {
    char     self_name[MCCORE_MAX_NAME];
    bool     radio_ready;
    bool     starting;         // start sequence still running
    uint32_t freq_hz;          // active mesh radio frequency (0 if unknown)
    uint8_t  self_pubkey[32];
} meshcore_state_t;

// Bring the mesh stack up. Idempotent while running.
esp_err_t meshcore_start(void);

// Halt the mesh task and release the radio. Messages kept in RAM.
esp_err_t meshcore_stop(void);

bool meshcore_running(void);
void meshcore_get_state(meshcore_state_t *out);

// Conversation list (contacts first, then channels).
int  meshcore_convo_count(void);
bool meshcore_convo_at(int idx, meshcore_convo_info_t *out);

// Open a conversation: marks it read, returns its message count.
int  meshcore_open_convo(int convo_idx);

int  meshcore_msg_count(int convo_idx);
bool meshcore_msg_at(int convo_idx, int msg_idx, meshcore_msg_t *out);

// Queue an outgoing message (DM or channel post by convo index).
// Returns 0 on accept; the packetId lands via status updates.
int  meshcore_send_to(int convo_idx, const char *text);

// Monotonic revision counter: bumps whenever the store changed.
// The UI polls this from an lv_timer and re-renders when it moves.
uint32_t meshcore_revision(void);

#ifdef __cplusplus
}
#endif
