#pragma once
// Minimal deterministic NimBLE/FreeRTOS model for the real stopwatch backend.
// These declarations model only APIs used by that backend, not the ESP-IDF ABI.
#include <algorithm>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#define CONFIG_STOPWATCH_BLE_REMOTE 1
#define CONFIG_BT_NIMBLE_SECURITY_ENABLE 1
#define CONFIG_BT_NIMBLE_NVS_PERSIST 1
#define CONFIG_BT_NIMBLE_SM_LVL 2
#define CONFIG_BT_NIMBLE_HANDLE_REPEAT_PAIRING_DELETION 0
#define CONFIG_BT_NIMBLE_MAX_BONDS 4
#define CONFIG_BT_NIMBLE_HOST_TASK_STACK_SIZE 4096
namespace fake {
inline std::vector<std::string> logs;
}
inline void fake_log(const char*, const char* format, ...) {
    char buffer[256];
    va_list args;
    va_start(args, format);
    std::vsnprintf(buffer, sizeof(buffer), format, args);
    va_end(args);
    fake::logs.emplace_back(buffer);
}
#define ESP_LOGE(...) fake_log(__VA_ARGS__)
#define ESP_LOGW(...) fake_log(__VA_ARGS__)
#define ESP_LOGI(...) fake_log(__VA_ARGS__)
using esp_err_t = int;
constexpr int ESP_OK = 0;
inline const char* esp_err_to_name(int) { return "error"; }
#define ESP_IDF_VERSION_MAJOR 6
#define ESP_IDF_VERSION_MINOR 1
#define NVS_DEFAULT_PART_NAME "nvs"
constexpr int ESP_FAIL = -1, ESP_ERR_NVS_NOT_FOUND = 100;
constexpr int NVS_READONLY = 0, NVS_READWRITE = 1, NVS_TYPE_ANY = 0;
using nvs_handle_t = int;
using nvs_iterator_t = void*;
namespace fake {
inline std::map<std::string, std::map<std::string, uint8_t>> nvs;
inline std::string nvs_failure;
inline int nvs_recovery_commit_count = 0;
inline int nvs_fail_recovery_commit_number = 0;
inline bool nvs_recovery_writable = false;
inline bool nvs_bonds_writable = false;
inline std::vector<std::string> nvs_ops;
inline const char* nvs_namespace(nvs_handle_t h) { return h == 1 ? "sw_ble_reset" : "nimble_bond"; }
}  // namespace fake
inline int nvs_open(const char* name, int mode, nvs_handle_t* h) {
    fake::nvs_ops.push_back(std::string("open:") + name);
    if (fake::nvs_failure == "open")
        return ESP_FAIL;
    if (mode == NVS_READONLY && !fake::nvs.count(name))
        return ESP_ERR_NVS_NOT_FOUND;
    if (mode == NVS_READWRITE)
        fake::nvs[name];
    *h = std::strcmp(name, "sw_ble_reset") == 0 ? 1 : 2;
    (*h == 1 ? fake::nvs_recovery_writable : fake::nvs_bonds_writable) = mode == NVS_READWRITE;
    return ESP_OK;
}
inline bool nvs_writable(nvs_handle_t h) {
    return h == 1 ? fake::nvs_recovery_writable : fake::nvs_bonds_writable;
}
inline void nvs_close(nvs_handle_t) {}
inline int nvs_get_u8(nvs_handle_t h, const char* key, uint8_t* value) {
    if (fake::nvs_failure == "get")
        return ESP_FAIL;
    auto& ns = fake::nvs[fake::nvs_namespace(h)];
    if (!ns.count(key))
        return ESP_ERR_NVS_NOT_FOUND;
    *value = ns[key];
    return ESP_OK;
}
inline int nvs_set_u8(nvs_handle_t h, const char* key, uint8_t value) {
    if (!nvs_writable(h) || fake::nvs_failure == "set")
        return ESP_FAIL;
    fake::nvs[fake::nvs_namespace(h)][key] = value;
    return ESP_OK;
}
inline int nvs_commit(nvs_handle_t h) {
    fake::nvs_ops.push_back(std::string("commit:") + fake::nvs_namespace(h));
    if (h == 1 && ++fake::nvs_recovery_commit_count == fake::nvs_fail_recovery_commit_number)
        return ESP_FAIL;
    return fake::nvs_failure == std::string("commit:") + fake::nvs_namespace(h) ? ESP_FAIL : ESP_OK;
}
inline int nvs_erase_key(nvs_handle_t h, const char* key) {
    if (!nvs_writable(h) || fake::nvs_failure == "erase-key")
        return ESP_FAIL;
    auto& ns = fake::nvs[fake::nvs_namespace(h)];
    return ns.erase(key) ? ESP_OK : ESP_ERR_NVS_NOT_FOUND;
}
inline int nvs_erase_all(nvs_handle_t h) {
    fake::nvs_ops.push_back(std::string("erase:") + fake::nvs_namespace(h));
    if (!nvs_writable(h) || fake::nvs_failure == "erase")
        return ESP_FAIL;
    fake::nvs[fake::nvs_namespace(h)].clear();
    return ESP_OK;
}
inline int nvs_entry_find(const char*, const char* name, int, nvs_iterator_t* iter) {
    if (fake::nvs_failure == "iterate")
        return ESP_FAIL;
    if (fake::nvs[name].empty())
        return ESP_ERR_NVS_NOT_FOUND;
    *iter = reinterpret_cast<void*>(1);
    return ESP_OK;
}
inline void nvs_release_iterator(nvs_iterator_t) {}

using TaskHandle_t = void*;
using StackType_t = uint32_t;
struct StaticTask_t {};
namespace fake {
inline bool host_task_failure = false;
}
using portMUX_TYPE = std::mutex;
namespace fake {
inline std::function<void()> before_lock;
inline std::function<void()> after_unlock;
}  // namespace fake
#define portMUX_INITIALIZER_UNLOCKED \
    {                                \
    }
#define portENTER_CRITICAL(x)              \
    do {                                   \
        auto callback = fake::before_lock; \
        if (callback)                      \
            callback();                    \
        (x)->lock();                       \
    } while (0)
#define portEXIT_CRITICAL(x)                \
    do {                                    \
        (x)->unlock();                      \
        auto callback = fake::after_unlock; \
        if (callback)                       \
            callback();                     \
    } while (0)
#define pdMS_TO_TICKS(x) (x)
#define pdPASS 1
#define pdTRUE 1
#define configMAX_PRIORITIES 25
inline TaskHandle_t xTaskCreateStatic(void (*)(void*), const char*, unsigned, void*, int,
                                      StackType_t*, StaticTask_t*) {
    return reinterpret_cast<void*>(1);
}
inline int xTaskCreate(void (*)(void*), const char*, unsigned, void*, int, TaskHandle_t* task) {
    if (fake::host_task_failure)
        return 0;
    *task = reinterpret_cast<void*>(2);
    return pdPASS;
}
#if CONFIG_STOPWATCH_BLE_HOST_OBSERVER_EXPERIMENTAL && !defined(STOPWATCH_BLE_EXTERNAL_NPL_FAKE)
#ifndef DRAM_ATTR
#define DRAM_ATTR
#endif
using UBaseType_t = unsigned;
constexpr int portMAX_DELAY = -1;
struct ble_npl_event {
    void (*callback)(ble_npl_event*) = nullptr;
    void* arg = nullptr;
};
struct ble_npl_eventq {};
inline void ble_npl_event_init(ble_npl_event* event, void (*callback)(ble_npl_event*), void* arg) {
    event->callback = callback;
    event->arg = arg;
}
inline void* ble_npl_event_get_arg(ble_npl_event* event) { return event->arg; }
inline ble_npl_eventq* nimble_port_get_dflt_eventq() {
    static ble_npl_eventq queue;
    return &queue;
}
inline void ble_npl_eventq_put(ble_npl_eventq*, ble_npl_event*) {}
#endif
inline void xTaskNotifyGive(TaskHandle_t) {}
inline void vTaskDelete(void*) {}

constexpr uint16_t BLE_HS_CONN_HANDLE_NONE = 0xffff;
constexpr int BLE_ATT_ERR_INSUFFICIENT_RES = 17, BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN = 13,
              BLE_ATT_ERR_UNLIKELY = 14;
constexpr int BLE_GATT_ACCESS_OP_WRITE_CHR = 1, BLE_GATT_ACCESS_OP_READ_CHR = 2,
              BLE_GATT_ACCESS_OP_READ_DSC = 3;
constexpr int BLE_GATT_CHR_F_READ = 1, BLE_GATT_CHR_F_READ_ENC = 2, BLE_GATT_CHR_F_WRITE_NO_RSP = 4,
              BLE_GATT_CHR_F_WRITE_ENC = 8, BLE_GATT_CHR_F_NOTIFY = 16;
constexpr int BLE_ATT_F_READ = 1, BLE_ATT_F_READ_ENC = 2, BLE_GATT_SVC_TYPE_PRIMARY = 1;
constexpr int BLE_ADDR_PUBLIC = 0, BLE_ADDR_RANDOM = 1, BLE_ADDR_PUBLIC_ID = 2,
              BLE_ADDR_RANDOM_ID = 3;
constexpr int BLE_HS_ESTORE_CAP = 31, BLE_HS_EALREADY = 32, BLE_HS_ENOTCONN = 33,
              BLE_HS_ENOMEM = 34;
constexpr int BLE_ERR_REM_USER_CONN_TERM = 19, BLE_GAP_REPEAT_PAIRING_IGNORE = 1;
#define BLE_GAP_EVENT_PARING_COMPLETE 27
constexpr int BLE_GAP_EVENT_CONNECT = 1, BLE_GAP_EVENT_DISCONNECT = 2, BLE_GAP_EVENT_ENC_CHANGE = 3,
              BLE_GAP_EVENT_SUBSCRIBE = 4, BLE_GAP_EVENT_REPEAT_PAIRING = 5,
              BLE_GAP_EVENT_ADV_COMPLETE = 6;
constexpr int BLE_GAP_SUBSCRIBE_REASON_WRITE = 1, BLE_GAP_SUBSCRIBE_REASON_TERM = 2,
              BLE_GAP_SUBSCRIBE_REASON_RESTORE = 3;
constexpr int BLE_HS_IO_NO_INPUT_OUTPUT = 3, BLE_SM_PAIR_KEY_DIST_ENC = 1,
              BLE_SM_PAIR_KEY_DIST_ID = 2;
constexpr int BLE_HS_ADV_F_DISC_GEN = 2, BLE_HS_ADV_F_BREDR_UNSUP = 4;
constexpr int BLE_GAP_CONN_MODE_UND = 1, BLE_GAP_DISC_MODE_GEN = 2, BLE_GAP_DISC_MODE_NON = 0;
constexpr int BLE_HCI_ADV_FILT_NONE = 0, BLE_HCI_ADV_FILT_CONN = 1, BLE_HS_FOREVER = -1;
#define BLE_GAP_ADV_ITVL_MS(x) (x)

struct ble_uuid_t {
    uint16_t value;
};
struct ble_uuid16_t {
    ble_uuid_t u;
};
#define BLE_UUID16_INIT(x) \
    {                      \
        {                  \
            x              \
        }                  \
    }
struct ble_addr_t {
    uint8_t type = 0;
    uint8_t val[6] = {};
};
struct ble_store_key_sec {
    ble_addr_t peer_addr;
};
struct ble_store_value_sec {
    int dummy;
};
union ble_store_value {
    int dummy;
};
struct ble_store_status_event {};
using ble_store_write_fn = int(int, const union ble_store_value*);
constexpr int BLE_STORE_OBJ_TYPE_OUR_SEC = 1, BLE_STORE_OBJ_TYPE_PEER_SEC = 2;
struct os_mbuf {
    std::vector<uint8_t> bytes;
};
#define OS_MBUF_PKTLEN(m) ((m)->bytes.size())
inline int os_mbuf_append(os_mbuf* m, const void* data, size_t size) {
    auto* p = static_cast<const uint8_t*>(data);
    m->bytes.insert(m->bytes.end(), p, p + size);
    return 0;
}
inline int os_mbuf_copydata(os_mbuf* m, int off, int len, void* out) {
    if (off < 0 || len < 0 || static_cast<size_t>(off + len) > m->bytes.size())
        return -1;
    std::memcpy(out, m->bytes.data() + off, len);
    return 0;
}
struct ble_gatt_access_ctxt {
    int op;
    os_mbuf* om;
};
using access_fn = int(uint16_t, uint16_t, ble_gatt_access_ctxt*, void*);
struct ble_gatt_dsc_def {
    const ble_uuid_t* uuid;
    int att_flags;
    access_fn* access_cb;
    void* arg;
};
struct ble_gatt_chr_def {
    const ble_uuid_t* uuid;
    access_fn* access_cb;
    void* arg;
    uint16_t flags;
    ble_gatt_dsc_def* descriptors;
    uint16_t* val_handle;
};
struct ble_gatt_svc_def {
    int type;
    const ble_uuid_t* uuid;
    ble_gatt_chr_def* characteristics;
};
struct ble_gap_conn_desc {
    uint16_t conn_handle = 0;
    ble_addr_t peer_id_addr;
    struct {
        bool encrypted = false;
        bool bonded = false;
    } sec_state;
};
struct ble_gap_event {
    int type = 0;
    struct {
        int status = 0;
        uint16_t conn_handle = 0;
    } connect;
    struct {
        int reason = 0;
        ble_gap_conn_desc conn;
    } disconnect;
    struct {
        int status = 0;
        uint16_t conn_handle = 0;
    } enc_change;
    struct {
        int status = 0;
        uint16_t conn_handle = 0;
    } pairing_complete;
    struct {
        uint16_t conn_handle = 0, attr_handle = 0;
        bool cur_notify = false;
        uint8_t reason = BLE_GAP_SUBSCRIBE_REASON_WRITE;
    } subscribe;
};
struct ble_hs_adv_fields {
    int flags = 0, appearance = 0, appearance_is_present = 0;
    const ble_uuid16_t* uuids16 = nullptr;
    int num_uuids16 = 0, uuids16_is_complete = 0;
    const uint8_t* name = nullptr;
    int name_len = 0, name_is_complete = 0;
};
struct ble_gap_adv_params {
    int conn_mode = 0, disc_mode = 0, filter_policy = 0, itvl_min = 0, itvl_max = 0;
};
struct HostConfig {
    void (*sync_cb)() = nullptr;
    void (*reset_cb)(int) = nullptr;
    int sm_io_cap = 0, sm_bonding = 0, sm_mitm = 0, sm_sc = 0, sm_our_key_dist = 0,
        sm_their_key_dist = 0;
    ble_store_write_fn* store_write_cb = nullptr;
    int (*store_status_cb)(ble_store_status_event*, void*) = nullptr;
};
inline HostConfig ble_hs_cfg;
namespace fake {
inline int64_t now_us = 1000000;
inline bool advertising = false, connected = false;
inline ble_gap_conn_desc desc;
inline std::vector<ble_addr_t> bonds, whitelist;
inline ble_gap_adv_params adv_params;
inline ble_hs_adv_fields adv_fields;
inline int init_rc = 0, write_rc = 0, adv_stop_rc = 0, adv_start_rc = 0, notify_rc = 0,
           terminate_rc = 0, security_rc = 0, addr_rc = 0, gatt_rc = 0, init_count = 0,
           adv_start_count = 0, adv_stop_count = 0, wl_set_rc = 0, adv_fields_rc = 0;
inline bool missing_store = false, adv_single_slot_model = false;
inline std::vector<uint16_t> terminated, security_requests;
struct ResolvedLink {
    uint16_t conn;
    bool has_recipient;
    ble_addr_t recipient;
};
inline std::vector<ResolvedLink> terminated_links, security_request_links;
struct Notification {
    uint16_t conn, handle;
    std::vector<uint8_t> bytes;
    // Resolve the handle at notification time, after before_notify may replace it.
    bool has_recipient;
    ble_addr_t recipient;
};
inline std::vector<Notification> notifications;
inline std::function<void()> idle;
inline std::function<void()> delay;
inline std::vector<int> delay_ticks;
inline std::function<void()> before_notify;
inline std::function<void()> before_conn_find;
inline std::function<void()> before_terminate, before_security;
inline std::function<void()> before_adv_stop, before_wl_set, before_adv_fields, before_adv_start;
inline int store_write(int, const union ble_store_value*) { return write_rc; }
inline bool same_addr(const ble_addr_t& a, const ble_addr_t& b) {
    return a.type == b.type && std::memcmp(a.val, b.val, sizeof(a.val)) == 0;
}
}  // namespace fake
inline int64_t esp_timer_get_time() { return fake::now_us; }
inline uint32_t ulTaskNotifyTake(int, int) {
    fake::idle();
    return 0;
}
inline void vTaskDelay(int ticks) {
    fake::delay_ticks.push_back(ticks);
    auto callback = fake::delay;
    if (callback)
        callback();
}
inline int nimble_port_init() {
    ++fake::init_count;
    return fake::init_rc;
}
inline void nimble_port_deinit() {}
inline void nimble_port_run() {}
extern "C" inline void ble_store_config_init() {
    ble_hs_cfg.store_write_cb = fake::missing_store ? nullptr : fake::store_write;
}
inline int ble_svc_gap_device_name_set(const char*) { return 0; }
inline int ble_svc_gap_device_appearance_set(int) { return 0; }
inline void ble_svc_gap_init() {}
inline void ble_svc_gatt_init() {}
inline int ble_gatts_count_cfg(ble_gatt_svc_def*) { return fake::gatt_rc; }
inline int ble_gatts_add_svcs(ble_gatt_svc_def* svcs) {
    uint16_t handle = 10;
    for (auto* svc = svcs; svc->uuid; ++svc)
        for (auto* chr = svc->characteristics; chr->uuid; ++chr)
            if (chr->val_handle)
                *chr->val_handle = handle++;
    return 0;
}
inline int ble_store_read_our_sec(const ble_store_key_sec* key, ble_store_value_sec*) {
    for (const auto& a : fake::bonds)
        if (fake::same_addr(a, key->peer_addr))
            return 0;
    return 1;
}
inline int ble_store_util_bonded_peers(ble_addr_t* out, int* count, int max) {
    *count = static_cast<int>(std::min(fake::bonds.size(), static_cast<size_t>(max)));
    std::copy_n(fake::bonds.begin(), *count, out);
    return 0;
}
inline int ble_gap_wl_set(ble_addr_t* peers, int count) {
    auto callback = fake::before_wl_set;
    if (callback)
        callback();
    fake::whitelist.assign(peers, peers + count);
    return fake::wl_set_rc;
}
inline int ble_gap_conn_find(uint16_t conn, ble_gap_conn_desc* out) {
    auto callback = fake::before_conn_find;
    if (callback)
        callback();
    if (!fake::connected || fake::desc.conn_handle != conn)
        return 1;
    *out = fake::desc;
    return 0;
}
inline int ble_gap_terminate(uint16_t conn, int) {
    auto callback = fake::before_terminate;
    if (callback)
        callback();
    fake::terminated.push_back(conn);
    const bool found = fake::connected && fake::desc.conn_handle == conn;
    fake::terminated_links.push_back({conn, found, found ? fake::desc.peer_id_addr : ble_addr_t{}});
    return fake::terminate_rc;
}
inline bool ble_gap_adv_active() { return fake::advertising; }
inline int ble_gap_adv_stop() {
    ++fake::adv_stop_count;
    auto callback = fake::before_adv_stop;
    if (callback)
        callback();
    if (!fake::adv_stop_rc)
        fake::advertising = false;
    return fake::adv_stop_rc;
}
inline int ble_gap_adv_set_fields(const ble_hs_adv_fields* fields) {
    auto callback = fake::before_adv_fields;
    if (callback)
        callback();
    fake::adv_fields = *fields;
    return fake::adv_fields_rc;
}
inline int ble_gap_adv_start(uint8_t, const ble_addr_t*, int, const ble_gap_adv_params* params,
                             int (*)(ble_gap_event*, void*), void*) {
    ++fake::adv_start_count;
    auto callback = fake::before_adv_start;
    if (callback)
        callback();
    fake::adv_params = *params;
    if (fake::adv_single_slot_model && fake::connected)
        return BLE_HS_ENOMEM;
    if (!fake::adv_start_rc)
        fake::advertising = true;
    return fake::adv_start_rc;
}
inline int ble_gap_security_initiate(uint16_t conn) {
    auto callback = fake::before_security;
    if (callback)
        callback();
    fake::security_requests.push_back(conn);
    const bool found = fake::connected && fake::desc.conn_handle == conn;
    fake::security_request_links.push_back(
        {conn, found, found ? fake::desc.peer_id_addr : ble_addr_t{}});
    return fake::security_rc;
}
inline int ble_hs_util_ensure_addr(int) { return fake::addr_rc; }
inline int ble_hs_id_infer_auto(int, uint8_t* type) {
    *type = 0;
    return 0;
}
inline os_mbuf* ble_hs_mbuf_from_flat(const void* bytes, size_t size) {
    auto* m = new os_mbuf;
    os_mbuf_append(m, bytes, size);
    return m;
}
inline int ble_gatts_notify_custom(uint16_t conn, uint16_t handle, os_mbuf* m) {
    auto callback = fake::before_notify;
    if (callback)
        callback();
    const bool has_recipient = fake::connected && fake::desc.conn_handle == conn;
    fake::notifications.push_back({conn, handle, m->bytes, has_recipient,
                                   has_recipient ? fake::desc.peer_id_addr : ble_addr_t{}});
    delete m;
    return fake::notify_rc;
}
