#pragma once
#include <cstdint>
#include <cstring>
// Host-only stand-in for the subset used by the preview GATT adapter.
#define CONFIG_BT_NIMBLE_ENABLED 1
#define CONFIG_BT_NIMBLE_SM_SC 1
#define CONFIG_BT_NIMBLE_GATT_SERVER 1
#define OS_MBUF_PKTLEN(b) ((b)->size)
enum {
    BLE_UUID_TYPE_128 = 128, BLE_GATT_CHR_F_WRITE = 8, BLE_GATT_CHR_F_WRITE_ENC = 512,
    BLE_GATT_CHR_F_WRITE_AUTHEN = 1024, BLE_GATT_SVC_TYPE_PRIMARY = 1,
    BLE_GATT_ACCESS_OP_WRITE_CHR = 2, BLE_ATT_ERR_WRITE_NOT_PERMITTED = 3,
    BLE_ATT_ERR_INSUFFICIENT_AUTHEN = 5, BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN = 13,
    BLE_ATT_ERR_READ_NOT_PERMITTED = 2, BLE_ATT_ERR_INSUFFICIENT_RES = 17,
    BLE_GATT_ACCESS_OP_READ_CHR = 1, BLE_GATT_CHR_F_READ = 2, BLE_GATT_CHR_F_READ_ENC = 32,
    BLE_GATT_CHR_F_READ_AUTHEN = 64, BLE_GATT_CHR_F_NOTIFY = 16,
    BLE_GATT_CHR_F_NOTIFY_INDICATE_ENC = 2048, BLE_GATT_CHR_F_NOTIFY_INDICATE_AUTHEN = 4096,
    BLE_GAP_EVENT_SUBSCRIBE = 1, BLE_GAP_EVENT_DISCONNECT = 2, BLE_GAP_EVENT_ENC_CHANGE = 3,
    BLE_ERR_REM_USER_CONN_TERM = 19
};
struct ble_uuid_t { uint8_t type; };
struct ble_uuid128_t { ble_uuid_t u; uint8_t value[16]; };
struct os_mbuf { uint8_t* data; unsigned size; };
struct ble_gatt_access_ctxt { uint8_t op; os_mbuf* om; };
struct ble_gatt_chr_def {
    const ble_uuid_t* uuid;
    int (*access_cb)(uint16_t, uint16_t, ble_gatt_access_ctxt*, void*);
    void* arg;
    uint16_t flags;
    uint8_t min_key_size;
    uint16_t* val_handle;
};
struct ble_gatt_svc_def { uint8_t type; const ble_uuid_t* uuid; const ble_gatt_chr_def* characteristics; };
struct ble_gap_conn_desc { struct { bool encrypted, authenticated, bonded; uint8_t key_size; } sec_state; };
struct ble_gap_event {
    int type;
    struct { struct { uint16_t conn_handle; } conn; } disconnect;
    struct { uint16_t conn_handle; int status; } enc_change;
    struct { uint16_t conn_handle, attr_handle; bool cur_notify; } subscribe;
};
namespace FakeGatt {
inline ble_gap_conn_desc peer{{true,true,false,16}};
inline const ble_gatt_chr_def* rx = nullptr;
inline bool failed = false;
inline uint8_t payload[14]{};
inline unsigned notices = 0, terminations = 0;
inline bool notifyFail = false;
}
inline int ble_gap_terminate(uint16_t id, uint8_t) { ++FakeGatt::terminations; return id != 7; }
inline int os_mbuf_append(os_mbuf* b, const void* data, unsigned size) {
    if (b->size < size) return -1;
    std::memcpy(b->data, data, size);
    return 0;
}
inline os_mbuf* ble_hs_mbuf_from_flat(const void* data, unsigned size) {
    static os_mbuf b{FakeGatt::payload, 14};
    return os_mbuf_append(&b, data, size) ? nullptr : &b;
}
inline int ble_gatts_notify_custom(uint16_t id, uint16_t attr, os_mbuf*) {
    ++FakeGatt::notices;
    return id != 7 || attr != 20 || FakeGatt::notifyFail;
}
inline int os_mbuf_copydata(const os_mbuf* m, int offset, int n, void* out) {
    std::memcpy(out, m->data + offset, n);
    return 0;
}
inline int ble_gap_conn_find(uint16_t id, ble_gap_conn_desc* peer) {
    *peer = FakeGatt::peer;
    return id != 7;
}
inline int ble_gatts_count_cfg(const ble_gatt_svc_def*) { return 0; }
inline int ble_gatts_add_svcs(const ble_gatt_svc_def* svc) {
    FakeGatt::rx = svc->characteristics;
    *FakeGatt::rx[1].val_handle = 20;
    return FakeGatt::failed;
}
