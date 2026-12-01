// ---------------------------------------------------------------------------
// MeshCore link layer: owns the mesh task and mirrors the MCLite stores into
// a pollable snapshot for the watch UI. See include/meshcore_link.h.
// ---------------------------------------------------------------------------

#include "meshcore_link.h"

#include <string>
#include <vector>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "esp_timer.h"

#include "MCLiteMesh.h"
#include "MeshManager.h"
#include "ContactStore.h"
#include "ChannelStore.h"
#include "config/ConfigManager.h"
#include "config/defaults.h"
#include "storage/MessageStore.h"
#include "storage/TelemetryCache.h"
#include "hal/Battery.h"
#include "hal/GPS.h"
#include "util/TimeHelper.h"

extern "C" {
#include "gps_ctl.h"
#include "lora_ctl.h"
}

static const char *TAG = "MCCORE";

using namespace mclite;

// ---------------------------------------------------------------------------
// State
// ---------------------------------------------------------------------------

static TaskHandle_t s_task;
static volatile bool s_running;
static volatile bool s_stop_req;
static volatile bool s_mesh_inited;
static volatile bool s_starting;        // start sequence running on its own task
static SemaphoreHandle_t s_lock;        // guards stores + revision
static QueueHandle_t s_send_queue;
static volatile uint32_t s_revision;

struct SendReq {
    int  convo_idx;
    char text[MCCORE_MAX_TEXT];
};

// Conversation index mapping (stable while running): contacts first, then
// channels, in store order. Recomputed on start.
struct ConvoMap {
    bool is_channel;
    size_t store_idx;      // ContactStore or ChannelStore index
    ConvoId id;
};
static std::vector<ConvoMap> s_convos;

// Blocking TX bridge used by CustomSX1262Wrapper::startSendRaw.
extern "C" esp_err_t meshcore_ll_send_blocking(const uint8_t *data, size_t len)
{
    esp_err_t err = lora_ll_send(data, len, 5000);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "ll_send failed (%s) len=%u", esp_err_to_name(err), (unsigned)len);
    }
    return err;
}

// ---------------------------------------------------------------------------
// Store mirroring
// ---------------------------------------------------------------------------

static void bump_revision()
{
    // Read-modify-write instead of ++ to avoid the -Wvolatile warning
    // (prefix increment on a volatile lvalue is deprecated in C++20).
    s_revision = s_revision + 1;
}

static void rebuild_convo_map()
{
    s_convos.clear();
    auto& contacts = ContactStore::instance();
    for (size_t i = 0; i < contacts.count(); i++) {
        const Contact* c = contacts.findByIndex(i);
        if (!c) continue;
        ConvoMap m;
        m.is_channel = false;
        m.store_idx = i;
        m.id.type = ConvoId::DM;
        m.id.id = c->shortId();
        s_convos.push_back(m);
    }
    auto& channels = ChannelStore::instance();
    for (size_t i = 0; i < channels.count(); i++) {
        const Channel* ch = &channels.all()[i];
        ConvoMap m;
        m.is_channel = true;
        m.store_idx = i;
        m.id.type = ConvoId::CHANNEL;
        m.id.id = ch->name;
        s_convos.push_back(m);
    }
}

static void ensure_conversations()
{
    auto& store = MessageStore::instance();
    auto& contacts = ContactStore::instance();
    for (size_t i = 0; i < contacts.count(); i++) {
        const Contact* c = contacts.findByIndex(i);
        if (!c) continue;
        ConvoId id{ConvoId::DM, c->shortId()};
        store.ensureConversation(id, c->name, false);
    }
    for (const auto& ch : ChannelStore::instance().all()) {
        ConvoId id{ConvoId::CHANNEL, ch.name};
        store.ensureConversation(id, ch.name, ch.isPrivate(), ch.readOnly);
    }
}

// ---------------------------------------------------------------------------
// Mesh callbacks (mesh task context; locks held)
// ---------------------------------------------------------------------------

static void add_incoming(const ConvoId& id, const String& display,
                         bool is_private, const Message& msg)
{
    auto& store = MessageStore::instance();
    Conversation* convo = store.getConversation(id);
    if (!convo) {
        store.ensureConversation(id, display, is_private);
        convo = store.getConversation(id);
        if (!convo) return;
    }
    store.addMessage(id, display, is_private, msg);
    bump_revision();
}

static void setup_mesh_callbacks()
{
    auto& mesh = MeshManager::instance();

    mesh.onMessage([](const String& senderName, const uint8_t* senderKey,
                      const String& text, uint32_t timestamp, uint8_t hops) {
        Contact* contact = ContactStore::instance().findByPublicKey(senderKey);
        if (!contact) return;
        ConvoId id{ConvoId::DM, contact->shortId()};
        Message msg;
        msg.fromSelf = false;
        msg.text = text;
        msg.timestamp = timestamp;
        msg.senderName = senderName;
        msg.status = MessageStatus::DELIVERED;
        msg.hops = hops;
        add_incoming(id, contact->name, false, msg);
        ContactStore::instance().updateLastSeen(senderKey);
    });

    mesh.onGroupMessage([](uint8_t channelIdx, const String& senderName,
                           const String& text, uint32_t timestamp, uint8_t hops) {
        Channel* ch = ChannelStore::instance().findByIndex(channelIdx);
        if (!ch) return;
        ConvoId id{ConvoId::CHANNEL, ch->name};
        Message msg;
        msg.fromSelf = false;
        msg.text = text;
        msg.timestamp = timestamp;
        msg.senderName = senderName;
        msg.status = MessageStatus::DELIVERED;
        msg.hops = hops;
        add_incoming(id, ch->name, ch->isPrivate(), msg);
    });

    mesh.onAck([](uint32_t packetId) {
        MessageStore::instance().updateStatus(packetId, MessageStatus::DELIVERED);
        bump_revision();
    });

    mesh.onFail([](uint32_t packetId) {
        MessageStore::instance().updateStatus(packetId, MessageStatus::FAILED);
        bump_revision();
    });

    mesh.onAdvert([](const uint8_t* senderKey) {
        ContactStore::instance().updateLastSeen(senderKey);
    });

    mesh.onTelemetry([](const uint8_t* pubKey, const TelemetryData& data) {
        TelemetryCache::instance().store(pubKey, data);
        ContactStore::instance().updateLastSeen(pubKey);
    });

    mesh.onRoomMessage([](size_t roomIdx, const String& roomName,
                          const uint8_t* senderPrefix,
                          const String& text, uint32_t timestamp, uint8_t hops) {
        // Rooms are configured but no room-server UI in v1: surface as a
        // channel-style conversation named after the room.
        (void)roomIdx; (void)senderPrefix;
        char idbuf[24];
        snprintf(idbuf, sizeof(idbuf), "room%u", (unsigned)roomIdx);
        ConvoId id{ConvoId::ROOM, String(idbuf)};
        Message msg;
        msg.fromSelf = false;
        msg.text = text;
        msg.timestamp = timestamp;
        msg.senderName = roomName;
        msg.status = MessageStatus::DELIVERED;
        msg.hops = hops;
        add_incoming(id, roomName, false, msg);
    });
}

// ---------------------------------------------------------------------------
// Mesh task
// ---------------------------------------------------------------------------

static void process_send_queue()
{
    SendReq req;
    while (xQueueReceive(s_send_queue, &req, 0) == pdTRUE) {
        if (req.convo_idx < 0 || (size_t)req.convo_idx >= s_convos.size()) continue;
        const ConvoMap& m = s_convos[req.convo_idx];

        auto& store = MessageStore::instance();
        const auto& cfg = ConfigManager::instance().config();
        uint32_t ts = TimeHelper::instance().bestEpoch();

        Message msg;
        msg.fromSelf = true;
        msg.text = req.text;
        msg.timestamp = ts;
        msg.senderName = cfg.deviceName;
        msg.status = MessageStatus::SENDING;

        if (m.is_channel) {
            const auto& all = ChannelStore::instance().all();
            if (m.store_idx >= all.size()) continue;
            const Channel* ch = &all[m.store_idx];
            uint32_t id = MeshManager::instance().sendGroupMessage(ch->index, req.text, &ts);
            if (id == 0) {
                msg.status = MessageStatus::FAILED;
            } else {
                msg.packetId = id;
                msg.status = MessageStatus::SENT;
            }
            store.addMessage(m.id, ch->name, ch->isPrivate(), msg);
        } else {
            Contact* c = ContactStore::instance().findByIndex(m.store_idx);
            if (!c) continue;
            uint32_t id = MeshManager::instance().sendMessage(m.store_idx, req.text, &ts);
            if (id == 0) {
                msg.status = MessageStatus::FAILED;
            } else {
                msg.packetId = id;
                msg.status = MessageStatus::SENDING;
            }
            store.addMessage(m.id, c->name, false, msg);
        }
        bump_revision();
    }
}

static void meshcore_task(void *arg)
{
    (void)arg;
    ESP_LOGI(TAG, "mesh task running");

    Battery::instance().init();
    GPS::instance().init();

    // RX heartbeat: every 30 s log the instantaneous channel RSSI. A sane
    // noise floor (~-105..-125 dBm) proves the receiver is genuinely
    // listening; silence in the log alongside a sane floor means there is
    // simply no compatible MeshCore traffic on air (or the peer is on a
    // different frequency/preset), not a dead radio.
    int64_t last_heartbeat_us = 0;

    while (!s_stop_req) {
        MeshManager::instance().update();
        Battery::instance().update();
        GPS::instance().update();

        int64_t now_us = esp_timer_get_time();
        if (now_us - last_heartbeat_us > 30000000LL) {
            last_heartbeat_us = now_us;
            if (lora_ctl_is_claimed()) {
                ESP_LOGI(TAG, "RX listening, channel RSSI %d dBm",
                         lora_ll_current_rssi());
            }
        }

        if (uxQueueMessagesWaiting(s_send_queue) > 0 &&
            xSemaphoreTake(s_lock, pdMS_TO_TICKS(100)) == pdTRUE) {
            process_send_queue();
            xSemaphoreGive(s_lock);
        }

        vTaskDelay(pdMS_TO_TICKS(5));
    }

    ESP_LOGI(TAG, "mesh task stopping, releasing radio");
    lora_ctl_release_exclusive();
    s_running = false;
    s_task = NULL;
    vTaskDelete(NULL);
}

// ---------------------------------------------------------------------------
// Lifecycle
// ---------------------------------------------------------------------------

// Actual start sequence. Runs on its own task (mcstart) — NOT in the LVGL
// task: it does NVS I/O, ArduinoJson parsing, mbedtls keygen and can block up
// to 3 s on the radio claim, which overflowed the LVGL port task stack (7 KB)
// and froze the UI while the claim waited.
static esp_err_t meshcore_start_impl(void)
{
    if (s_running) return ESP_OK;
    if (!s_lock) {
        s_lock = xSemaphoreCreateMutex();
        if (!s_lock) return ESP_ERR_NO_MEM;
    }
    if (!s_send_queue) {
        s_send_queue = xQueueCreate(4, sizeof(SendReq));
        if (!s_send_queue) return ESP_ERR_NO_MEM;
    }

    if (!s_mesh_inited) {
        // First start of this boot: load config (NVS-backed), claim the
        // radio, bring up the mesh.
        auto& cfgMgr = ConfigManager::instance();
        ConfigManager::LoadResult lr = cfgMgr.load();
        if (lr == ConfigManager::LOAD_NO_FILE || lr == ConfigManager::LOAD_ERROR) {
            cfgMgr.generate();
        }
        if (cfgMgr.config().deviceName.isEmpty()) {
            cfgMgr.config().deviceName = "WatchUltra";
        }

        if (!MeshManager::instance().init()) {
            ESP_LOGE(TAG, "mesh init failed");
            lora_ctl_release_exclusive();
            return ESP_ERR_INVALID_STATE;
        }
        setup_mesh_callbacks();

        if (xSemaphoreTake(s_lock, pdMS_TO_TICKS(1000)) == pdTRUE) {
            ensure_conversations();
            rebuild_convo_map();
            xSemaphoreGive(s_lock);
        }
        s_mesh_inited = true;
    } else {
        // Subsequent starts: re-claim the radio with the current config.
        if (!MeshManager::instance().reinitRadio()) {
            ESP_LOGE(TAG, "radio re-init failed");
            lora_ctl_release_exclusive();
            return ESP_ERR_INVALID_STATE;
        }
    }

    if (s_stop_req) {
        // Stop was requested while the start sequence was running: unwind
        // without bringing the mesh task up.
        lora_ctl_release_exclusive();
        return ESP_OK;
    }
    s_stop_req = false;
    s_running = true;
    if (xTaskCreatePinnedToCore(meshcore_task, "meshcore", 16384, NULL,
                                4, &s_task, 1) != pdPASS) {
        s_running = false;
        lora_ctl_release_exclusive();
        return ESP_ERR_NO_MEM;
    }

    ESP_LOGI(TAG, "MeshCore started");
    return ESP_OK;
}

// Starter-task wrapper. Runs the (potentially seconds-long) init off the
// caller (the LVGL task) and self-deletes.
static void meshcore_start_task(void *arg)
{
    (void)arg;
    esp_err_t err = meshcore_start_impl();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "mesh start failed (%s)", esp_err_to_name(err));
    }
    s_starting = false;
    vTaskDelete(NULL);
}

esp_err_t meshcore_start(void)
{
    if (s_running || s_starting) return ESP_OK;   // idempotent / already starting

    s_starting = true;
    if (xTaskCreatePinnedToCore(meshcore_start_task, "mcstart", 8192, NULL,
                                4, NULL, 1) != pdPASS) {
        s_starting = false;
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

esp_err_t meshcore_stop(void)
{
    s_stop_req = true;
    if (!s_running && !s_starting) {
        lora_ctl_release_exclusive();
        return ESP_OK;
    }
    int waited = 0;
    while ((s_running || s_starting) && waited < 3000) {
        vTaskDelay(pdMS_TO_TICKS(20));
        waited += 20;
    }
    if (s_running || s_starting) {
        ESP_LOGW(TAG, "mesh task did not stop in time");
        return ESP_ERR_TIMEOUT;
    }
    bump_revision();
    ESP_LOGI(TAG, "MeshCore stopped");
    return ESP_OK;
}

bool meshcore_running(void)
{
    return s_running;
}

void meshcore_get_state(meshcore_state_t *out)
{
    if (!out) return;
    memset(out, 0, sizeof(*out));
    if (!s_mesh_inited) return;
    if (xSemaphoreTake(s_lock, pdMS_TO_TICKS(100)) != pdTRUE) return;
    const auto& cfg = ConfigManager::instance().config();
    snprintf(out->self_name, sizeof(out->self_name), "%s", cfg.deviceName.c_str());
    out->radio_ready = MeshManager::instance().isRadioReady();
    out->starting = s_starting;
    MeshManager* mm = &MeshManager::instance();
    out->freq_hz = (uint32_t)(cfg.radio.frequency * 1000000.0f + 0.5f);
    if (mm->mesh() && mm->mesh()->selfPubKey()) {
        memcpy(out->self_pubkey, mm->mesh()->selfPubKey(), 32);
    }
    xSemaphoreGive(s_lock);
}

// ---------------------------------------------------------------------------
// UI snapshot API
// ---------------------------------------------------------------------------

static uint32_t conv_last_activity(const Conversation* convo)
{
    if (convo->lastActivity == 0) return 0;
    // lastActivity is a monotonic-ish counter unless set from timestamps;
    // report the last message's timestamp instead.
    const Message* last = convo->lastMessage();
    return last ? last->timestamp : 0;
}

int meshcore_convo_count(void)
{
    if (!s_running && !s_mesh_inited) return 0;
    if (xSemaphoreTake(s_lock, pdMS_TO_TICKS(200)) != pdTRUE) return 0;
    int n = (int)s_convos.size();
    xSemaphoreGive(s_lock);
    return n;
}

bool meshcore_convo_at(int idx, meshcore_convo_info_t *out)
{
    if (!out) return false;
    if (xSemaphoreTake(s_lock, pdMS_TO_TICKS(200)) != pdTRUE) return false;
    bool ok = false;
    if (idx >= 0 && (size_t)idx < s_convos.size()) {
        const ConvoMap& m = s_convos[idx];
        memset(out, 0, sizeof(*out));
        out->is_channel = m.is_channel;
        if (m.is_channel) {
            const auto& all = ChannelStore::instance().all();
            if (m.store_idx < all.size()) {
                const Channel* ch = &all[m.store_idx];
                snprintf(out->name, sizeof(out->name), "%s", ch->name.c_str());
                out->is_private = ch->isPrivate();
                out->read_only = ch->readOnly;
            }
        } else {
            Contact* c = ContactStore::instance().findByIndex(m.store_idx);
            if (c) {
                snprintf(out->name, sizeof(out->name), "%s", c->name.c_str());
                memcpy(out->pubkey, c->publicKey, 32);
                out->online = c->online &&
                    (millis() - c->lastSeen) < 300000u;
            }
        }
        Conversation* convo = MessageStore::instance().getConversation(m.id);
        if (convo) {
            out->has_unread = convo->hasUnread;
            out->last_activity = conv_last_activity(convo);
            const Message* last = convo->lastMessage();
            if (last) {
                snprintf(out->preview, sizeof(out->preview), "%s",
                         last->text.c_str());
            }
        }
        ok = true;
    }
    xSemaphoreGive(s_lock);
    return ok;
}

int meshcore_open_convo(int convo_idx)
{
    if (xSemaphoreTake(s_lock, pdMS_TO_TICKS(200)) != pdTRUE) return -1;
    int n = -1;
    if (convo_idx >= 0 && (size_t)convo_idx < s_convos.size()) {
        Conversation* convo = MessageStore::instance().getConversation(s_convos[convo_idx].id);
        if (convo) {
            MessageStore::instance().markRead(s_convos[convo_idx].id);
            n = (int)convo->messages.size();
        } else {
            n = 0;
        }
    }
    xSemaphoreGive(s_lock);
    return n;
}

int meshcore_msg_count(int convo_idx)
{
    if (xSemaphoreTake(s_lock, pdMS_TO_TICKS(200)) != pdTRUE) return -1;
    int n = -1;
    if (convo_idx >= 0 && (size_t)convo_idx < s_convos.size()) {
        Conversation* convo = MessageStore::instance().getConversation(s_convos[convo_idx].id);
        n = convo ? (int)convo->messages.size() : 0;
    }
    xSemaphoreGive(s_lock);
    return n;
}

bool meshcore_msg_at(int convo_idx, int msg_idx, meshcore_msg_t *out)
{
    if (!out) return false;
    if (xSemaphoreTake(s_lock, pdMS_TO_TICKS(200)) != pdTRUE) return false;
    bool ok = false;
    if (convo_idx >= 0 && (size_t)convo_idx < s_convos.size()) {
        Conversation* convo = MessageStore::instance().getConversation(s_convos[convo_idx].id);
        if (convo && msg_idx >= 0 && (size_t)msg_idx < convo->messages.size()) {
            const Message& m = convo->messages[msg_idx];
            memset(out, 0, sizeof(*out));
            out->from_self = m.fromSelf;
            snprintf(out->sender, sizeof(out->sender), "%s", m.senderName.c_str());
            snprintf(out->text, sizeof(out->text), "%s", m.text.c_str());
            out->timestamp = m.timestamp;
            out->status = (uint8_t)m.status;
            out->hops = m.hops;
            ok = true;
        }
    }
    xSemaphoreGive(s_lock);
    return ok;
}

int meshcore_send_to(int convo_idx, const char *text)
{
    if (!s_running || !text || !text[0]) return -1;
    if (convo_idx < 0) return -1;
    SendReq req;
    req.convo_idx = convo_idx;
    snprintf(req.text, sizeof(req.text), "%s", text);
    if (xQueueSend(s_send_queue, &req, 0) != pdTRUE) return -1;
    return 0;
}

uint32_t meshcore_revision(void)
{
    return s_revision;
}
