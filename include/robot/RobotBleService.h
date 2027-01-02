#pragma once
#include "robot/RobotBleCandidate.h"

#if defined(FASTBEE_ROBOT_BLE_PREVIEW) && FASTBEE_ROBOT_BLE_PREVIEW
#if !FASTBEE_ENABLE_ROBOT_CONSOLE || FASTBEE_ROBOT_PROFILE != 6 || FASTBEE_ENABLE_BLE
#error "Isolated F4R2 preview only, never share the provisioning host"
#endif
#include <host/ble_hs.h>
#include <esp_timer.h>
#if !CONFIG_BT_NIMBLE_ENABLED || !CONFIG_BT_NIMBLE_SM_SC || !CONFIG_BT_NIMBLE_GATT_SERVER || \
    CONFIG_BT_NIMBLE_LOG_LEVEL_DEBUG || CONFIG_BT_NIMBLE_SM_SC_DEBUG_KEYS
#error "Require secure release NimBLE host"
#endif

namespace FastBee::Robot {

// Exclusive host queue only, from service registration until host shutdown.
// No provisioning, advertising, bonds, hardware permits or motion commands.
// The radio owner must end the session on GAP disconnect, poll at <=50 ms,
// and keep Link alive until cleanup succeeds.
class RobotBleService final {
    using Candidate = RobotBleCandidate;
    enum class State { Cold, Registered, Retiring };
    State state = State::Cold;
    Candidate preview;
    uint16_t handle = UINT16_MAX;
    uint16_t terminating = UINT16_MAX;
    ble_gatt_chr_def characteristics[3]{};
    ble_gatt_svc_def services[2]{};
    uint16_t statusHandle = 0;
    bool subscribed = false;
    Candidate::Action published = Candidate::Action::Idle;
    static uint32_t now() { return uint32_t(esp_timer_get_time() / 1000); }
    static bool secure(uint16_t id) {
        ble_gap_conn_desc peer{};
        return id != UINT16_MAX && !ble_gap_conn_find(id, &peer) && peer.sec_state.encrypted &&
               peer.sec_state.authenticated && !peer.sec_state.bonded && peer.sec_state.key_size == 16;
    }
    void snapshot(uint8_t (&p)[14], Candidate::Preview v) const {
        p[0] = 1;
        p[1] = static_cast<uint8_t>(v.action);
        for (unsigned i = 0; i < 4; ++i) {
            p[2+i] = uint8_t(preview.generation() >> (8*i));
            p[6+i] = uint8_t(preview.sequence() >> (8*i));
        }
        p[10] = uint8_t(v.x);
        p[11] = uint8_t(uint16_t(v.x) >> 8);
        p[12] = uint8_t(v.y);
        p[13] = uint8_t(uint16_t(v.y) >> 8);
    }
    bool notify(Candidate::Preview v) {
        if (!subscribed) return true;
        uint8_t p[14];
        snapshot(p, v);
        // NimBLE takes ownership on both success and failure. Never retry
        // a stale status or queue another packet outside the host.
        auto* body = ble_hs_mbuf_from_flat(p, sizeof(p));
        if (!body || ble_gatts_notify_custom(handle, statusHandle, body)) {
            disconnect(handle);
            return false;
        }
        published = v.action;
        return true;
    }
    static int read(uint16_t id, uint16_t, ble_gatt_access_ctxt* ctx, void* arg) {
        auto& svc = *static_cast<RobotBleService*>(arg);
        if (svc.state != State::Registered || id != svc.handle || !ctx || !ctx->om ||
            ctx->op != BLE_GATT_ACCESS_OP_READ_CHR) return BLE_ATT_ERR_READ_NOT_PERMITTED;
        auto v = svc.poll();
        if (svc.preview.state() != Candidate::State::Active) return BLE_ATT_ERR_INSUFFICIENT_AUTHEN;
        uint8_t p[14];
        svc.snapshot(p, v);
        return os_mbuf_append(ctx->om, p, sizeof(p)) ? BLE_ATT_ERR_INSUFFICIENT_RES : 0;
    }
    static int write(uint16_t id, uint16_t, ble_gatt_access_ctxt* ctx, void* arg) {
        auto& svc = *static_cast<RobotBleService*>(arg);
        const auto arrived = now();
        if (svc.state != State::Registered || id != svc.handle || !ctx ||
            ctx->op != BLE_GATT_ACCESS_OP_WRITE_CHR) return BLE_ATT_ERR_WRITE_NOT_PERMITTED;
        if (!secure(id)) {
            svc.disconnect(id);
            return BLE_ATT_ERR_INSUFFICIENT_AUTHEN;
        }
        uint8_t packet[14];
        if (!ctx->om || OS_MBUF_PKTLEN(ctx->om) != sizeof(packet) ||
            os_mbuf_copydata(ctx->om, 0, sizeof(packet), packet)) {
            svc.disconnect(id);
            return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
        }
        const bool ok = svc.preview.receive(packet, sizeof(packet), arrived, now());
        if (svc.preview.state() != Candidate::State::Active) {
            svc.subscribed = false;
            if (svc.preview.state() == Candidate::State::Idle) svc.handle = UINT16_MAX;
            return ok ? 0 : BLE_ATT_ERR_WRITE_NOT_PERMITTED;
        }
        if (!ok) return BLE_ATT_ERR_WRITE_NOT_PERMITTED;
        auto v = svc.preview.poll(now());
        return svc.preview.state() == Candidate::State::Active && svc.notify(v) ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
    }

    RobotBleService() = default;
public:
    static RobotBleService& instance() {
        static RobotBleService service;
        return service;
    }
    bool cold() const { return state == State::Cold; }
    bool active() const { return state == State::Registered && preview.state() == Candidate::State::Active; }
    // After nimble_port_init and before host run. A partially registered
    // service consumes host resources until the owner tears down that host.
    bool install() {
        if (state != State::Cold) return false;
        static constexpr ble_uuid128_t serviceId = {{BLE_UUID_TYPE_128},
            {0x51,0x91,0x31,0x92,0x22,0x38,0x8c,0xac,0x01,0x4b,0xe3,0xd2,0x01,0x22,0x47,0x88}};
        static constexpr ble_uuid128_t writeId = {{BLE_UUID_TYPE_128},
            {0x51,0x91,0x31,0x92,0x22,0x38,0x8c,0xac,0x01,0x4b,0xe3,0xd2,0x02,0x22,0x47,0x88}};
        static constexpr ble_uuid128_t statusId = {{BLE_UUID_TYPE_128},
            {0x51,0x91,0x31,0x92,0x22,0x38,0x8c,0xac,0x01,0x4b,0xe3,0xd2,0x03,0x22,0x47,0x88}};
        auto& c = characteristics[0];
        c.uuid = &writeId.u;
        c.flags = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_ENC | BLE_GATT_CHR_F_WRITE_AUTHEN;
        c.min_key_size = 16;
        c.access_cb = write;
        c.arg = this;
        auto& tx = characteristics[1];
        tx.uuid = &statusId.u;
        tx.flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_READ_ENC | BLE_GATT_CHR_F_READ_AUTHEN |
                   BLE_GATT_CHR_F_NOTIFY | BLE_GATT_CHR_F_NOTIFY_INDICATE_ENC |
                   BLE_GATT_CHR_F_NOTIFY_INDICATE_AUTHEN;
        tx.min_key_size = 16;
        tx.access_cb = read;
        tx.arg = this;
        tx.val_handle = &statusHandle;
        services[0].type = BLE_GATT_SVC_TYPE_PRIMARY;
        services[0].uuid = &serviceId.u;
        services[0].characteristics = characteristics;
        state = State::Retiring;
        if (ble_gatts_count_cfg(services) || ble_gatts_add_svcs(services)) return false;
        state = State::Registered;
        return true;
    }
    // Caller supplies the trusted, handle-bound observations for this GAP session.
    bool attach(uint16_t id, Candidate::Link& link) {
        if (state != State::Registered || terminating != UINT16_MAX || !secure(id) ||
            !preview.attach(link, now())) return false;
        handle = id;
        subscribed = false;
        published = Candidate::Action::Idle;
        return true;
    }
    bool disconnect(uint16_t id) {
        if (id != handle) return false;
        subscribed = false;
        if (!preview.close()) return false;
        handle = UINT16_MAX;
        return true;
    }
    // Relay these events on the host queue. The host owner retains control
    // of pairing, advertising and controller shutdown.
    bool gap(const ble_gap_event& e) {
        if (e.type == BLE_GAP_EVENT_DISCONNECT) {
            const auto id = e.disconnect.conn.conn_handle;
            const bool pending = terminating == id;
            if (pending) terminating = UINT16_MAX;
            return id == handle ? disconnect(id) : pending;
        }
        if (e.type == BLE_GAP_EVENT_ENC_CHANGE && e.enc_change.conn_handle == handle)
            return (!e.enc_change.status && secure(handle)) || disconnect(handle);
        if (e.type != BLE_GAP_EVENT_SUBSCRIBE || e.subscribe.conn_handle != handle ||
            !statusHandle || e.subscribe.attr_handle != statusHandle || state != State::Registered) return false;
        if (!e.subscribe.cur_notify) return disconnect(handle);
        auto v = poll();
        if (preview.state() != Candidate::State::Active) return false;
        subscribed = true;
        return notify(v);
    }
    bool stopGap() {
        if (terminating != UINT16_MAX) return false;
        if (handle == UINT16_MAX) return true;
        const auto id = handle;
        const bool released = disconnect(id);
        terminating = id;
        if (ble_gap_terminate(id, BLE_ERR_REM_USER_CONN_TERM)) {
            // Unknown physical outcome. Block re-entry until the disconnect
            // event or a confirmed shutdown of the exclusive host.
            state = State::Retiring;
            return false;
        }
        return released;
    }
    Candidate::Preview poll() {
        if (state != State::Registered || handle == UINT16_MAX) return {};
        if (!secure(handle)) {
            disconnect(handle);
            return {};
        }
        auto result = preview.poll(now());
        if (preview.state() != Candidate::State::Active) {
            subscribed = false;
            if (preview.state() == Candidate::State::Idle) handle = UINT16_MAX;
        } else if (subscribed && published != result.action && !notify(result)) return {};
        return result;
    }
    bool retire() {
        if (state == State::Cold) return true;
        state = State::Retiring;
        return disconnect(handle);
    }
    // Call ONLY after the exclusive owner has drained callbacks and destroyed
    // the actual host. Keep the monotonic preview generation across restarts.
    bool hostStopped() {
        if (state != State::Retiring || preview.state() != Candidate::State::Idle) return false;
        statusHandle = 0;
        terminating = UINT16_MAX;
        state = State::Cold;
        return true;
    }
};

// Single owner, serialized by the host queue. The host owns radio policy,
// secure pairing and callback draining. Epochs disambiguate reused GAP IDs.
class RobotBleSession final {
public:
    struct Host {
        virtual bool initialize(uint32_t epoch) = 0;
        virtual bool run(uint32_t epoch) = 0;
        // Idempotent. Report true only once the last callback has drained.
        virtual bool shutdown(uint32_t epoch) = 0;
        virtual ~Host() = default;
    };
private:
    RobotBleService& service = RobotBleService::instance();
    Host* host = nullptr;
    uint32_t serial = 0, started = 0, last = 0;
    bool running = false, bound = false, installed = false;
    RobotBleSession() = default;
    bool timely(uint32_t epoch) {
        if (!running || serial != epoch) return false;
        const auto now = uint32_t(esp_timer_get_time() / 1000);
        if (now - last > 50 || now - started >= 30000) {
            stop();
            return false;
        }
        return true;
    }
public:
    RobotBleSession(const RobotBleSession&) = delete;
    RobotBleSession& operator=(const RobotBleSession&) = delete;
    static RobotBleSession& instance() {
        static RobotBleSession session;
        return session;
    }
    bool pending() const { return host && !running; }
    uint32_t start(Host& owner) {
        if (host || serial == UINT32_MAX || !service.cold()) return 0;
        host = &owner;
        ++serial;
        if (owner.initialize(serial)) {
            installed = true;
            if (service.install() && owner.run(serial)) {
                started = last = uint32_t(esp_timer_get_time() / 1000);
                running = true;
                return serial;
            }
        }
        stop();
        return 0;
    }
    bool attach(uint32_t epoch, uint16_t handle, RobotBleCandidate::Link& link) {
        if (!timely(epoch) || bound) return false;
        bound = service.attach(handle, link);
        if (!bound) stop();
        return bound;
    }
    bool gap(uint32_t epoch, const ble_gap_event& event) {
        if (!timely(epoch) || !bound) return false;
        const bool consumed = service.gap(event);
        if (!service.active()) stop();
        return consumed;
    }
    RobotBleCandidate::Preview poll(uint32_t epoch) {
        if (!timely(epoch)) return {};
        last = uint32_t(esp_timer_get_time() / 1000);
        if (!bound) return {};
        auto result = service.poll();
        if (service.active()) return result;
        stop();
        return {};
    }
    bool stop() {
        if (!host) return true;
        running = bound = false;
        if (installed && !service.retire()) return false;
        if (!host->shutdown(serial)) return false;
        if (installed && !service.hostStopped()) return false;
        installed = false;
        host = nullptr;
        return true;
    }
};
} // namespace FastBee::Robot
#endif
