#include "network/BLEProvisioner.h"

#if FASTBEE_ENABLE_BLE
#include <WiFi.h>
#include <atomic>
#include <mutex>
#include <esp_heap_caps.h>
#include <esp_random.h>
#include <esp_wifi.h>
#include <esp32-hal-bt-mem.h>
#include <nimble/nimble_port.h>
#include <host/ble_hs.h>
#include <host/ble_sm.h>
#include <services/gap/ble_svc_gap.h>
#include <services/gatt/ble_svc_gatt.h>
#include "core/RuntimeFeatureManager.h"
#include "network/BLEProvisionTypes.h"
#include "network/BleProvisionWindow.h"
#include "network/BleWifiPacket.h"
#include "network/NetworkManager.h"
#include "systems/ConfigTransaction.h"

#if !CONFIG_BT_NIMBLE_ENABLED || !CONFIG_BT_NIMBLE_SM_SC || !CONFIG_BT_NIMBLE_GATT_SERVER
#error "Secure provisioning requires the locked ESP-IDF NimBLE host"
#endif
#if CONFIG_BT_NIMBLE_LOG_LEVEL_DEBUG || CONFIG_BT_NIMBLE_SM_SC_DEBUG_KEYS
#error "Debug logging and debug keys must be disabled"
#endif

namespace {
using Window = FastBee::BleProvisionWindow;
using State = Window::State;
constexpr uint32_t internal8 = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
bool headroom(size_t total, size_t contiguous) {
    return heap_caps_get_free_size(internal8) >= total &&
           heap_caps_get_largest_free_block(internal8) >= contiguous;
}
bool allowed(const WiFiConfig& cfg) {
    if (cfg.mode != NetworkMode::NETWORK_AP || cfg.networkType != NetworkType::NET_WIFI ||
        !cfg.staSSID.isEmpty() || !cfg.staPassword.isEmpty() || !cfg.networks.empty() ||
        cfg.apPassword.length() < 12 || WiFi.getMode() != WIFI_MODE_AP ||
        WiFi.status() == WL_CONNECTED) return false;
    wifi_config_t live{};
    const bool match = esp_wifi_get_config(WIFI_IF_AP, &live) == ESP_OK &&
        (live.ap.authmode == WIFI_AUTH_WPA2_PSK || live.ap.authmode == WIFI_AUTH_WPA3_PSK ||
         live.ap.authmode == WIFI_AUTH_WPA2_WPA3_PSK) &&
        strnlen(reinterpret_cast<const char*>(live.ap.password), sizeof(live.ap.password)) ==
            cfg.apPassword.length() &&
        !memcmp(live.ap.password, cfg.apPassword.c_str(), cfg.apPassword.length());
    volatile uint8_t* clear = live.ap.password;
    for (size_t i = 0; i < sizeof(live.ap.password); ++i) clear[i] = 0;
    return match;
}

// Single controller. No SDK callback holds a pointer into a Web request, a
// manager or a task stack. Only update() owns network changes and notification.
portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
class Guard {
public:
    Guard() { portENTER_CRITICAL(&mux); }
    ~Guard() { portEXIT_CRITICAL(&mux); }
    Guard(const Guard&) = delete;
};
Window window;
uint32_t passkey;
uint32_t generation, drainingSince;
char advertised[18];
bool subscribed, notified, retiring, cleanupPending, passkeyIssued;
std::atomic<bool> hostDone{false};
std::atomic<bool> sending{false};
uint16_t txHandle;
ble_gatt_chr_def chars[3]{};
ble_gatt_svc_def services[2]{};
// Nordic UART, in NimBLE's little-endian representation.
constexpr ble_uuid128_t uuid(uint8_t last) {
    return {{BLE_UUID_TYPE_128}, {0x9e,0xca,0xdc,0x24,0x0e,0xe5,0xa9,0xe0,
                                  0x93,0xf3,0xa3,0xb5,last,0x00,0x40,0x6e}};
}
constexpr auto serviceId = uuid(1), rxId = uuid(2), txId = uuid(3);
void closeWindow() {
    Guard g;
    passkey = 0;
    window.close();
}
int writePacket(uint16_t id, uint16_t, ble_gatt_access_ctxt* ctx, void*) {
    if (ctx->op != BLE_GATT_ACCESS_OP_WRITE_CHR) return BLE_ATT_ERR_WRITE_NOT_PERMITTED;
    ble_gap_conn_desc peer{};
    if (ble_gap_conn_find(id, &peer) || !peer.sec_state.encrypted ||
        !peer.sec_state.authenticated || peer.sec_state.bonded || peer.sec_state.key_size != 16)
        return BLE_ATT_ERR_INSUFFICIENT_AUTHEN;
    uint8_t data[Window::limit];
    const size_t n = OS_MBUF_PKTLEN(ctx->om);
    if (!n || n > sizeof(data) || os_mbuf_copydata(ctx->om, 0, n, data))
        return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
    bool ok;
    {
        Guard g;
        ok = subscribed && passkeyIssued && window.receive(id, true, data, n, millis());
    }
    volatile uint8_t* wipe = data;
    for (size_t i = 0; i < n; ++i) wipe[i] = 0;
    return ok ? 0 : BLE_ATT_ERR_WRITE_NOT_PERMITTED;
}
int gap(ble_gap_event* event, void*) {
    switch (event->type) {
        case BLE_GAP_EVENT_CONNECT: {
            if (event->connect.status) { closeWindow(); break; }
            const uint16_t id = event->connect.conn_handle;
            bool accept;
            { Guard g; accept = window.connect(id, millis()); }
            if (!accept || ble_gap_security_initiate(id)) {
                ble_gap_terminate(id, BLE_ERR_REM_USER_CONN_TERM);
                if (accept) closeWindow();
            }
            break;
        }
        case BLE_GAP_EVENT_PASSKEY_ACTION: {
            const auto& req = event->passkey;
            ble_sm_io io{};
            {
                Guard g;
                if (req.params.action != BLE_SM_IOACT_DISP || window.peer != req.conn_handle ||
                    !passkey || window.state != State::Connected || window.expired(millis())) {
                    window.close();
                    return 0;
                }
                io.action = BLE_SM_IOACT_DISP;
                io.passkey = passkey;
                passkey = 0;
                passkeyIssued = true;
            }
            if (ble_sm_inject_io(req.conn_handle, &io)) closeWindow();
            break;
        }
        case BLE_GAP_EVENT_ENC_CHANGE:
            if (event->enc_change.status) closeWindow();
            break;
        case BLE_GAP_EVENT_REPEAT_PAIRING:
            closeWindow();
            return BLE_GAP_REPEAT_PAIRING_IGNORE;
        case BLE_GAP_EVENT_SUBSCRIBE: {
            Guard g;
            if (window.peer == event->subscribe.conn_handle && event->subscribe.attr_handle == txHandle)
                subscribed = event->subscribe.cur_notify;
            break;
        }
        case BLE_GAP_EVENT_DISCONNECT: {
            Guard g;
            window.disconnect(event->disconnect.conn.conn_handle);
            break;
        }
        case BLE_GAP_EVENT_ADV_COMPLETE:
            closeWindow();
            break;
    }
    return 0;
}
void syncHost() {
    char name[sizeof(advertised)];
    {
        Guard g;
        if (window.state != State::Starting || window.expired(millis())) { window.close(); return; }
        memcpy(name, advertised, sizeof(name));
    }
    ble_addr_t address{};
    ble_hs_adv_fields adv{}, scan{};
    adv.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
    adv.name = reinterpret_cast<uint8_t*>(name);
    adv.name_len = strlen(name);
    adv.name_is_complete = 1;
    auto service = serviceId;
    scan.uuids128 = &service;
    scan.num_uuids128 = 1;
    scan.uuids128_is_complete = 1;
    ble_gap_adv_params params{};
    params.conn_mode = BLE_GAP_CONN_MODE_UND;
    params.disc_mode = BLE_GAP_DISC_MODE_GEN;
    if (!headroom(48 * 1024, 20 * 1024) || ble_hs_id_gen_rnd(0, &address) ||
        ble_hs_id_set_rnd(address.val) || ble_svc_gap_device_name_set(name) ||
        ble_gap_adv_set_fields(&adv) || ble_gap_adv_rsp_set_fields(&scan)) {
        closeWindow();
        return;
    }
    {
        Guard g;
        if (window.state != State::Starting) return;
        window.state = State::Advertising;
    }
    if (ble_gap_adv_start(BLE_OWN_ADDR_RANDOM, nullptr, Window::windowMs, &params, gap, nullptr))
        closeWindow();
}
void runHost(void*) {
    nimble_port_run();
    hostDone = true;
    vTaskDelete(nullptr);
}
bool configureHost() {
    // No bond store or registration of persistent CCCDs.
    ble_hs_cfg.sync_cb = syncHost;
    ble_hs_cfg.reset_cb = [](int) { closeWindow(); };
    ble_hs_cfg.sm_io_cap = BLE_SM_IO_CAP_DISP_ONLY;
    ble_hs_cfg.sm_bonding = 0;
    ble_hs_cfg.sm_mitm = 1;
    ble_hs_cfg.sm_sc = 1;
    ble_hs_cfg.sm_sc_only = 1;
    ble_hs_cfg.sm_our_key_dist = ble_hs_cfg.sm_their_key_dist = 0;
    ble_svc_gap_init();
    ble_svc_gatt_init();
    chars[0].uuid = &rxId.u;
    chars[0].access_cb = writePacket;
    chars[0].flags = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_NO_RSP |
                     BLE_GATT_CHR_F_WRITE_ENC | BLE_GATT_CHR_F_WRITE_AUTHEN;
    chars[0].min_key_size = 16;
    chars[1].uuid = &txId.u;
    chars[1].access_cb = writePacket;
    chars[1].flags = BLE_GATT_CHR_F_NOTIFY | BLE_GATT_CHR_F_NOTIFY_INDICATE_ENC |
                     BLE_GATT_CHR_F_NOTIFY_INDICATE_AUTHEN;
    chars[1].min_key_size = 16;
    chars[1].val_handle = &txHandle;
    services[0].type = BLE_GATT_SVC_TYPE_PRIMARY;
    services[0].uuid = &serviceId.u;
    services[0].characteristics = chars;
    hostDone = false;
    return !ble_gatts_count_cfg(services) && !ble_gatts_add_svcs(services) &&
        xTaskCreatePinnedToCore(runHost, "bleHost", CONFIG_BT_NIMBLE_HOST_TASK_STACK_SIZE,
            nullptr, configMAX_PRIORITIES - 4, nullptr, CONFIG_BT_NIMBLE_PINNED_TO_CORE) == pdPASS;
}

// The SDK may block stopping its host. Never wait in a Web callback or the
// framework loop. Retain the closed slot on any unconfirmed cleanup.
void radioWorker(void*) {
    const bool attempt = headroom(92 * 1024, 32 * 1024);
    const bool initialized = attempt && nimble_port_init() == ESP_OK;
    bool clean = !attempt || initialized;
    if (initialized && headroom(56 * 1024, 24 * 1024) && configureHost()) {
        const uint32_t began = millis();
        for (;;) {
            bool done;
            {
                Guard g;
                const auto now = millis();
                if ((window.state <= State::Received && window.expired(now)) ||
                    (window.state == State::Starting && now - began >= 8000) ||
                    now - began >= Window::windowMs + Window::joinMs + 2000 || hostDone)
                    window.close();
                done = window.state == State::Closing;
            }
            if (done) break;
            vTaskDelay(pdMS_TO_TICKS(50));
        }
        { Guard g; drainingSince = millis(); }
        const auto until = millis();
        while (sending && millis() - until < 1000) vTaskDelay(1);
        clean = !sending && (hostDone || nimble_port_stop() == 0);
        const auto stopped = millis();
        while (clean && !hostDone && millis() - stopped < 1500) vTaskDelay(1);
        clean = clean && hostDone;
    }
    if (initialized && clean) clean = nimble_port_deinit() == ESP_OK;
    {
        Guard g;
        passkey = 0;
        advertised[0] = 0;
        window.close();
        cleanupPending = !clean;
        if (clean) window.released();
    }
    vTaskDelete(nullptr);
}
} // namespace

BLEProvisioner::BLEProvisioner(FBNetworkManager* netMgr) : network(netMgr) { owner_.ready(); }
BLEProvisioner::~BLEProvisioner() {
    owner_.retiring();
    shutdown();
}

bool BLEProvisioner::begin(bool manual, uint32_t& code) {
    code = 0;
    if (!manual || !network || !headroom(104 * 1024, 36 * 1024)) return false;
    std::unique_lock<std::recursive_mutex> config(FastBee::ConfigTransaction::mutex(), std::try_to_lock);
    if (!config || !FastBee::RuntimeFeatureManager::instance().shouldEnable("ble") ||
        !allowed(network->getConfig())) return false;
    uint32_t random;
    do { random = esp_random(); } while (random >= 4294800000u || random % 900000 == 23456);
    char name[sizeof(advertised)]{};
    snprintf(name, sizeof(name), "FBDevice-%04X", static_cast<unsigned>(esp_random() & 0xffff));
    {
        Guard g;
        if (retiring || cleanupPending || !window.open(millis())) return false;
        if (!++generation) ++generation;
        drainingSince = 0;
        memcpy(advertised, name, sizeof(name));
        passkey = code = 100000 + random % 900000;
        subscribed = notified = passkeyIssued = false;
    }
    if (xTaskCreate(radioWorker, "bleWindow", 6144, nullptr, 2, nullptr) != pdPASS) {
        Guard g;
        passkey = code = 0;
        advertised[0] = 0;
        window.released();
        return false;
    }
    return true;
}

void BLEProvisioner::stop() { closeWindow(); }
bool BLEProvisioner::validWindow(uint32_t cycle) {
    if (!FastBee::RuntimeFeatureManager::instance().shouldEnable("ble")) return false;
    Guard g;
    return cycle && generation == cycle && window.peer != Window::none &&
        ((window.state == State::Applying && !window.expired(millis())) ||
         (window.state == State::Joining && millis() - window.since < Window::joinMs));
}
bool BLEProvisioner::claimCommit(uint32_t cycle) {
    if (!FastBee::RuntimeFeatureManager::instance().shouldEnable("ble")) return false;
    Guard g;
    return cycle && generation == cycle && window.claimCommit(millis());
}
void BLEProvisioner::committed(uint32_t cycle, bool saved) {
    Guard g;
    if (generation == cycle) window.committed(saved);
}
bool BLEProvisioner::shutdown() {
    Guard g;
    retiring = true;
    passkey = 0;
    window.close();
    return window.state == State::Idle && !window.committing;
}

bool BLEProvisioner::apply(char* packet, size_t count) {
    if (!FastBee::BleWifiPacket::valid(packet, count)) return false;
    JsonDocument doc;
    if (deserializeJson(doc, packet, count)) return false;
    const auto ssid = doc["ssid"].as<JsonString>();
    const auto password = doc["password"].as<JsonString>();
    if (!ssid || !ssid.size() || ssid.size() > 32 || !strcmp(ssid.c_str(), "null") ||
        password.size() > 63 || (password.size() && password.size() < 8)) return false;
    std::unique_lock<std::recursive_mutex> config(FastBee::ConfigTransaction::mutex(), std::try_to_lock);
    if (!config || !FastBee::RuntimeFeatureManager::instance().shouldEnable("ble")) return false;
    if (!allowed(network->getConfig())) return false;
    const String name(ssid.c_str()), secret(password ? password.c_str() : "");
    if (name.length() != ssid.size() || secret.length() != password.size()) return false;
    uint32_t cycle;
    {
        Guard g;
        if (window.state != State::Applying || window.expired(millis())) return false;
        cycle = generation;
    }
    config.unlock();
    String reason;
    return network->beginWifiProvisioning(name, secret, reason, &trial, cycle);
}

void BLEProvisioner::update() {
    State state;
    {
        Guard g;
        state = window.state;
    }
    if (state == State::Idle || state == State::Closing) return;
    if (!FastBee::RuntimeFeatureManager::instance().shouldEnable("ble") ||
        !headroom(40 * 1024, 16 * 1024)) { stop(); return; }
    if (state == State::Received) {
        char packet[Window::limit + 1];
        size_t count;
        { Guard g; count = window.take(packet, millis()); }
        if (!count) return;
        const bool ok = apply(packet, count);
        volatile char* wipe = packet;
        for (size_t i = 0; i < count; ++i) wipe[i] = 0;
        Guard g;
        window.submitted(ok, millis());
        return;
    }
    if (state == State::Joining) {
        using Trial = FBNetworkManager::WifiProvisioningState;
        Trial outcome;
        String error;
        if (!network->readWifiProvisioningTrial(trial, outcome, error)) return;
        Guard g;
        window.observe(outcome == Trial::CONNECTED, millis(), outcome == Trial::FAILED || outcome == Trial::IDLE);
        return;
    }
    if (state != State::Result) return;
    bool success;
    uint16_t peer;
    {
        Guard g;
        if (window.state != State::Result) return;
        peer = window.peer;
        if (millis() - window.since >= 500 || peer == Window::none) {
            window.close();
            return;
        }
        if (notified || !subscribed) return;
        notified = true;
        sending = true;
        success = window.joined;
    }
    const char* reply = buildBleProvisionResult(success);
    if (auto* body = ble_hs_mbuf_from_flat(reply, strlen(reply)))
        ble_gatts_notify_custom(peer, txHandle, body);
    sending = false;
}

void BLEProvisioner::fillStatusJson(JsonObject& data) const {
    State state;
    bool connected, saved, joined, pending, committing;
    char name[sizeof(advertised)];
    {
        Guard g;
        state = window.state;
        connected = window.peer != Window::none;
        saved = window.persisted;
        committing = window.committing;
        joined = window.joined;
        pending = cleanupPending || (drainingSince && millis() - drainingSince >= 3000);
        memcpy(name, advertised, sizeof(name));
    }
    const char* label = "idle";
    switch (state) {
        case State::Idle: break;
        case State::Starting: label = "starting"; break;
        case State::Advertising: label = "advertising"; break;
        case State::Joining: label = "joining"; break;
        case State::Result: label = joined ? "provisioned" : "failed"; break;
        case State::Closing: label = pending ? "cleanup_pending" : "closing"; break;
        default: label = "connected"; break;
    }
    data["supported"] = true;
    data["running"] = state != State::Idle || committing;
    data["state"] = committing ? "committing" : label;
    data["connected"] = connected;
    data["persisted"] = saved;
    data["provisioned"] = joined;
    data["manual"] = state != State::Idle;
    data["advName"] = String(name);
}
#endif
