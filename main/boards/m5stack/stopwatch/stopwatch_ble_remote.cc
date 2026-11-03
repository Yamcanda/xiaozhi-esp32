#include "stopwatch_ble_remote.h"

#include "sdkconfig.h"

// Deliberately not a Kconfig option yet. This opt-in experiment monitors host
// progress using a permanent poster and independent task. HID output remains off.
#ifndef CONFIG_STOPWATCH_BLE_HOST_OBSERVER_EXPERIMENTAL
#define CONFIG_STOPWATCH_BLE_HOST_OBSERVER_EXPERIMENTAL 0
#endif

#if CONFIG_STOPWATCH_BLE_REMOTE

#include <atomic>
#include <cstdint>
#include <cstring>

#if CONFIG_STOPWATCH_BLE_HOST_OBSERVER_EXPERIMENTAL
#include <limits>
#include <new>
#include "esp_attr.h"
#include "stopwatch_ble_hid_fsm.h"
#include "stopwatch_ble_nimble_poster.h"
#endif

#include "esp_idf_version.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "host/ble_att.h"
#include "host/ble_gap.h"
#include "host/ble_gatt.h"
#include "host/ble_hs.h"
#include "host/ble_sm.h"
#include "host/ble_store.h"
#include "host/ble_uuid.h"
#include "host/util/util.h"
#include "nimble/hci_common.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "nvs.h"
#include "os/os_mbuf.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"

#if !CONFIG_BT_NIMBLE_SECURITY_ENABLE || !CONFIG_BT_NIMBLE_NVS_PERSIST
#error "Stopwatch BLE remote requires NimBLE security and persistent bonding"
#endif
#if CONFIG_BT_NIMBLE_SM_LVL != 2
#error "Stopwatch BLE remote requires NimBLE security level 2"
#endif
#if CONFIG_BT_NIMBLE_HANDLE_REPEAT_PAIRING_DELETION
#error "Automatic repeat-pairing bond deletion must be disabled"
#endif

extern "C" void ble_store_config_init(void);

namespace StopwatchBleRemote {
namespace {
constexpr char kTag[] = "StopwatchBleRemote";
constexpr char kDeviceName[] = "Stopwatch Remote";
constexpr uint16_t kNoConnection = BLE_HS_CONN_HANDLE_NONE;
constexpr unsigned kQueueSize = 16;
constexpr unsigned kKeyboard = 1;
constexpr unsigned kConsumer = 2;
constexpr unsigned kTouch = 4;
constexpr int64_t kSubscribeLogIntervalUs = 1000000LL;
constexpr int64_t kTouchRejectLogIntervalUs = 5000000LL;
constexpr int64_t kPairingWindowUs = 60 * 1000000LL;
constexpr int64_t kStopWaitUs = 5 * 1000000LL;
constexpr int64_t kCleanupRetryUs = 1000000LL;
// An initiate error may race an already-completing host pairing callback.
constexpr int64_t kSecurityEventWaitUs = 1000000LL;
// A controller connection can consume the last slot before CONNECT is delivered.
// Retry only advertising-start ENOMEM, for a bounded period, without changing policy.
constexpr int64_t kAdvResourceRetryUs = 200000LL;
constexpr unsigned kMaxAdvResourceAttempts = 6;
constexpr unsigned kMaxBonds = CONFIG_BT_NIMBLE_MAX_BONDS;
// IDF 6.1's private NimBLE store layout. This is not an SDK storage contract.
constexpr char kRecoveryNamespace[] = "sw_ble_reset";
constexpr char kRecoveryKey[] = "intent";
constexpr char kNimbleNamespace[] = "nimble_bond";
constexpr uint8_t kResetPending = 1;
constexpr uint8_t kResetComplete = 2;
static_assert(kMaxBonds > 0, "At least one NimBLE bond slot is required");

// IDs 1 and 2 are keyboard and Consumer input. ID 3 is a single-contact
// absolute touchscreen: tip bit, 7 padding bits, contact ID, X and Y (LE16).
// Contact ID zero is valid, and stays constant from down through the final up.
// GATT notifications and reads omit the report ID (the Report Reference has it).
constexpr uint8_t kReportMap[] = {
    0x05, 0x01, 0x09, 0x06, 0xa1, 0x01, 0x85, 0x01, 0x05, 0x07, 0x19, 0xe0, 0x29, 0xe7, 0x15,
    0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x08, 0x81, 0x02, 0x95, 0x01, 0x75, 0x08, 0x81, 0x03,
    0x95, 0x06, 0x75, 0x08, 0x15, 0x00, 0x25, 0x65, 0x19, 0x00, 0x29, 0x65, 0x81, 0x00, 0xc0,
    0x05, 0x0c, 0x09, 0x01, 0xa1, 0x01, 0x85, 0x02, 0x15, 0x00, 0x26, 0xff, 0x03, 0x19, 0x00,
    0x2a, 0xff, 0x03, 0x75, 0x10, 0x95, 0x01, 0x81, 0x00, 0xc0, 0x05, 0x0d, 0x09, 0x04, 0xa1,
    0x01, 0x85, 0x03, 0x09, 0x22, 0xa1, 0x02, 0x09, 0x42, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01,
    0x95, 0x01, 0x81, 0x02, 0x75, 0x07, 0x95, 0x01, 0x81, 0x03, 0x09, 0x51, 0x15, 0x00, 0x25,
    0x01, 0x75, 0x08, 0x95, 0x01, 0x81, 0x02, 0x05, 0x01, 0x09, 0x30, 0x09, 0x31, 0x16, 0x00,
    0x00, 0x26, 0xff, 0x7f, 0x75, 0x10, 0x95, 0x02, 0x81, 0x02, 0xc0, 0xc0,
};
constexpr uint8_t kHidInfo[] = {0x11, 0x01, 0x00, 0x02};  // HID 1.11, normally connectable
constexpr uint8_t kKeyboardReference[] = {1, 1};
constexpr uint8_t kConsumerReference[] = {2, 1};
constexpr uint8_t kTouchReference[] = {3, 1};
constexpr uint8_t kPnpId[] = {0x02, 0xc0, 0x16, 0xdf, 0x05, 0x00, 0x01};

const ble_uuid16_t kHidUuid = BLE_UUID16_INIT(0x1812);
const ble_uuid16_t kHidInfoUuid = BLE_UUID16_INIT(0x2a4a);
const ble_uuid16_t kReportMapUuid = BLE_UUID16_INIT(0x2a4b);
const ble_uuid16_t kControlUuid = BLE_UUID16_INIT(0x2a4c);
const ble_uuid16_t kReportUuid = BLE_UUID16_INIT(0x2a4d);
const ble_uuid16_t kReportRefUuid = BLE_UUID16_INIT(0x2908);
const ble_uuid16_t kDisUuid = BLE_UUID16_INIT(0x180a);
const ble_uuid16_t kPnpUuid = BLE_UUID16_INIT(0x2a50);

uint16_t s_keyboard_handle;
uint16_t s_consumer_handle;
uint16_t s_touch_handle;
std::atomic<State> s_state{State::Stopped};
std::atomic<ClearBondsResult> s_clear_result{ClearBondsResult::Idle};
std::atomic<uint16_t> s_connection{kNoConnection};
std::atomic<uint32_t> s_epoch{0};
std::atomic<uint32_t> s_link_epoch{0};
// Invalidates an already committed touch if its secure/listening state is lost,
// even if that state recovers before the next frame. Page/Stop do not change it.
std::atomic<uint32_t> s_touch_safety_epoch{0};
// A rejected or potentially stuck-key link stays blocked until its disconnect.
// Link identity changes and the latch are serialized by s_queue_lock.
std::atomic<bool> s_link_blocked{false};
std::atomic<unsigned> s_subscribed{0};
std::atomic<bool> s_encrypted{false};
std::atomic<bool> s_synced{false};
std::atomic<bool> s_suspended{false};
std::atomic<bool> s_worker_enabled{false};
std::atomic<bool> s_unavailable{false};
std::atomic<bool> s_storage_failed{false};
std::atomic<bool> s_storage_dirty{false};
std::atomic<bool> s_repeat_pairing_rejected{false};
// Without a controller/host connection barrier, do not restart after Stop or
// a host reset. Continue best-effort cleanup once the host is synchronized.
std::atomic<bool> s_shutdown_unverified{false};
// Page permission is distinct from the initialized BLE lifecycle. Generation
// prevents work accepted on one visit from running on a subsequent visit.
std::atomic<bool> s_page_active{false};
std::atomic<uint32_t> s_page_generation{0};
std::atomic<uint32_t> s_pair_deadline_ms{0};
// Worker-owned; remembers the policy actually installed in the controller.
bool s_advertising_pair_mode = false;
ble_store_write_fn* s_store_write = nullptr;
std::atomic<bool> s_initializing{false};
std::atomic<TaskHandle_t> s_worker{nullptr};
uint8_t s_address_type;

// Queue and requested page state are protected together. Two slots are held
// back from key traffic; Start always leaves one slot for its matching Stop.
enum class Kind : uint8_t { Start, Stop, Pair, Key, Disconnect, Clear };
struct Command {
    Kind kind;
    uint16_t code;
    uint8_t report;
    uint16_t conn;
    uint32_t epoch;
    uint32_t page_generation;
    uint32_t key_generation;
};
portMUX_TYPE s_queue_lock = portMUX_INITIALIZER_UNLOCKED;
uint32_t s_key_generation = 0;  // Protected by s_queue_lock.
Command s_queue[kQueueSize];
unsigned s_queue_read = 0;
unsigned s_queue_count = 0;
bool s_requested = false;
// Only the worker sends reports. This reservation is the linearization point
// for a press, serialized with Deactivate, Stop, and link replacement.
bool s_press_in_flight = false;
StaticTask_t s_worker_tcb;
StackType_t s_worker_stack[4096 / sizeof(StackType_t)];

#if CONFIG_STOPWATCH_BLE_HOST_OBSERVER_EXPERIMENTAL
// GAP and store callbacks can be synchronous on a NimBLE caller task as well as
// on the host. Serialize this inert observer separately; the adapter does not
// call NimBLE or other external functions. It is not an authoritative gate.
struct ObserverClock {
    uint64_t NowMs() const { return static_cast<uint64_t>(esp_timer_get_time() / 1000); }
};
struct ObserverAdapter {
    stopwatch_ble::HidNotifyResult Notify(stopwatch_ble::HidLink, stopwatch_ble::HidReport,
                                          uint16_t, bool) {
        return stopwatch_ble::HidNotifyResult::Unknown;
    }
    void Disconnect(stopwatch_ble::HidLink) {}
};
ObserverClock s_observer_clock;
ObserverAdapter s_observer_adapter;
stopwatch_ble::HidPressRelease<ObserverAdapter, ObserverClock> s_observer(s_observer_adapter,
                                                                          s_observer_clock);
stopwatch_ble::HidLink s_observer_link{};
uint64_t s_observer_epoch = 0;
bool s_observer_connected = false;
portMUX_TYPE s_observer_lock = portMUX_INITIALIZER_UNLOCKED;

void ObserverConnected(uint16_t conn) {
    portENTER_CRITICAL(&s_observer_lock);
    if (!s_observer.Terminal()) {
        if (s_observer_connected || s_observer_epoch == std::numeric_limits<uint64_t>::max()) {
            s_observer.HostLost();
            s_observer_connected = false;
        } else {
            s_observer_link = {conn, ++s_observer_epoch};
            s_observer_connected = s_observer.Connected(s_observer_link);
        }
    }
    portEXIT_CRITICAL(&s_observer_lock);
}

void ObserverDisconnected(uint16_t conn) {
    portENTER_CRITICAL(&s_observer_lock);
    if (s_observer_connected && s_observer_link.handle == conn) {
        s_observer.Disconnected(s_observer_link);
        s_observer_connected = false;
    }
    portEXIT_CRITICAL(&s_observer_lock);
}

void ObserverReady() {
    portENTER_CRITICAL(&s_observer_lock);
    if (s_observer_connected) {
        const bool ready = s_connection.load() == s_observer_link.handle &&
                           s_worker_enabled.load() && !s_shutdown_unverified.load() &&
                           s_state.load() != State::Error && !s_link_blocked.load() &&
                           s_encrypted.load() && !s_storage_failed.load() && !s_suspended.load();
        s_observer.SetReady(s_observer_link, ready ? static_cast<uint8_t>(s_subscribed.load()) : 0);
    }
    portEXIT_CRITICAL(&s_observer_lock);
}

void ObserverHostLost() {
    portENTER_CRITICAL(&s_observer_lock);
    s_observer.HostLost();
    s_observer_connected = false;
    portEXIT_CRITICAL(&s_observer_lock);
}
#endif

void WakeWorker() {
    TaskHandle_t task = s_worker.load();
    if (task != nullptr) {
        xTaskNotifyGive(task);
    }
}

// Diagnostic clocks are independent of authorization. Never log inside a
// critical section or from the UI's recurring readiness poll.
portMUX_TYPE s_diagnostic_lock = portMUX_INITIALIZER_UNLOCKED;
int64_t s_subscribe_log_at[3] = {-1, -1, -1};
int64_t s_touch_reject_log_at = -1;
bool DiagnosticDue(int64_t& last, int64_t interval) {
    bool due = false;
    portENTER_CRITICAL(&s_diagnostic_lock);
    const int64_t now = esp_timer_get_time();
    // A backward clock is suppressed until it catches up, not credited as a
    // new interval. Sampling under the lock prevents reordered callers.
    if (now >= 0 && (last < 0 || (now >= last && now - last >= interval))) {
        last = now;
        due = true;
    }
    portEXIT_CRITICAL(&s_diagnostic_lock);
    return due;
}

void LogSubscription(unsigned bit, bool enabled, uint8_t reason, unsigned mask) {
    const unsigned index = bit == kKeyboard ? 0 : bit == kConsumer ? 1 : 2;
    if (!DiagnosticDue(s_subscribe_log_at[index], kSubscribeLogIntervalUs))
        return;
    const char* category = bit == kKeyboard ? "keyboard" : bit == kConsumer ? "consumer" : "touch";
    const char* why = reason == BLE_GAP_SUBSCRIBE_REASON_WRITE     ? "WRITE"
                      : reason == BLE_GAP_SUBSCRIBE_REASON_TERM    ? "TERM"
                      : reason == BLE_GAP_SUBSCRIBE_REASON_RESTORE ? "RESTORE"
                                                                   : "OTHER";
    ESP_LOGI(kTag, "SUBSCRIBE report=%s notify=%u reason=%s mask=%u", category,
             static_cast<unsigned>(enabled), why, mask);
}

void LogTouchSnapshot(bool accepted) {
    if (!DiagnosticDue(s_touch_reject_log_at, kTouchRejectLogIntervalUs))
        return;
    bool requested;
    unsigned queued;
    portENTER_CRITICAL(&s_queue_lock);
    requested = s_requested;
    queued = s_queue_count;
    portEXIT_CRITICAL(&s_queue_lock);
    // Atomics and queue state are an approximate snapshot, not an authorization
    // decision: they may change before or during this diagnostic.
    ESP_LOGI(kTag,
             "Touch action snapshot accepted=%u observer=%u page=%u requested=%u worker=%u sync=%u "
             "shutdown=%u blocked=%u state=%u encrypted=%u storage_failed=%u suspended=%u "
             "mask=%u queued=%u",
             static_cast<unsigned>(accepted),
             static_cast<unsigned>(CONFIG_STOPWATCH_BLE_HOST_OBSERVER_EXPERIMENTAL != 0),
             static_cast<unsigned>(s_page_active.load()), static_cast<unsigned>(requested),
             static_cast<unsigned>(s_worker_enabled.load()), static_cast<unsigned>(s_synced.load()),
             static_cast<unsigned>(s_shutdown_unverified.load()),
             static_cast<unsigned>(s_link_blocked.load()), static_cast<unsigned>(GetState()),
             static_cast<unsigned>(s_encrypted.load()),
             static_cast<unsigned>(s_storage_failed.load()),
             static_cast<unsigned>(s_suspended.load()), s_subscribed.load(), queued);
}

#if CONFIG_STOPWATCH_BLE_HOST_OBSERVER_EXPERIMENTAL
// The poster, its two NPL events, task, stack and context have boot lifetime.
// Placement construction occurs only after nimble_port_init and GATT setup.
// DRAM_ATTR keeps the embedded TCB, stack, mailbox and locks out of PSRAM.
struct HeartbeatCommand {
    uint8_t unused = 0;
};
using HeartbeatPoster = stopwatch_ble::experimental::NimblePoster<HeartbeatCommand, 1, 4096>;
[[maybe_unused]] alignas(HeartbeatPoster) DRAM_ATTR
    unsigned char s_poster_storage[sizeof(HeartbeatPoster)];
[[maybe_unused]] DRAM_ATTR StaticTask_t s_monitor_tcb;
[[maybe_unused]] DRAM_ATTR StackType_t s_monitor_stack[3072 / sizeof(StackType_t)];
HeartbeatPoster* s_heartbeat_poster = nullptr;  // Published under s_queue_lock, never destroyed.
bool s_heartbeat_terminal = false;              // Protected by s_queue_lock; never cleared.

constexpr int64_t kHeartbeatIntervalUs = 1000000;
constexpr int64_t kHeartbeatDeadlineUs = 5000000;
constexpr int64_t kHeartbeatPollMs = 100;

struct HeartbeatMonitor {
    int64_t last_time = 0;
    int64_t deadline_origin = 0;
    int64_t next_submit = 0;
    HeartbeatPoster::Sequence pending = 0;
};
DRAM_ATTR HeartbeatMonitor s_heartbeat_monitor;

// The execution itself intentionally has no side effects and never enters
// NimBLE. Retirement requires both its completion and the NPL put's return.
[[maybe_unused]] void ExecuteHeartbeat(void*, const HeartbeatCommand&) {}

// No application lock is held while stopping the poster; it never calls NPL.
// A callback already claimed can complete, so this is not a host/radio barrier.
void HeartbeatTerminal(bool error) {
    portENTER_CRITICAL(&s_queue_lock);
    s_heartbeat_terminal = true;
    s_shutdown_unverified.store(true);
    s_worker_enabled.store(false);
    s_page_active.store(false);
    s_pair_deadline_ms.store(0);
    ++s_page_generation;
    ++s_epoch;
    if (error)
        s_state.store(State::Error);
    HeartbeatPoster* poster = s_heartbeat_poster;
    portEXIT_CRITICAL(&s_queue_lock);
    if (poster != nullptr)
        poster->Stop();
    WakeWorker();
}

bool HeartbeatIsTerminal() {
    portENTER_CRITICAL(&s_queue_lock);
    bool terminal = s_heartbeat_terminal;
    portEXIT_CRITICAL(&s_queue_lock);
    return terminal;
}

// Only the independent monitor task calls this function. Check deadlines before
// observing retirement: if scheduling is late, the completion time is unknown
// and we conservatively fail closed rather than crediting a late observation.
void HeartbeatPoll(HeartbeatPoster& poster, HeartbeatMonitor& monitor, int64_t now) {
    if (HeartbeatIsTerminal())
        return;
    if (now < monitor.last_time || now < 0 ||
        (monitor.pending == 0 && now - monitor.last_time >= kHeartbeatDeadlineUs)) {
        HeartbeatTerminal(true);
        return;
    }
    monitor.last_time = now;
    if ((!s_synced.load() || monitor.pending != 0) &&
        now - monitor.deadline_origin >= kHeartbeatDeadlineUs) {
        HeartbeatTerminal(true);
        return;
    }
    if (!s_synced.load())
        return;
    if (monitor.pending != 0) {
        const auto observation = poster.Observe();
        if (!observation.accepting) {
            HeartbeatTerminal(true);
            return;
        }
        if (observation.retired < monitor.pending)
            return;
        monitor.pending = 0;
        monitor.next_submit = now;
    }
    // next_submit is the time of the last observed retirement. Avoid addition
    // overflow, and measure a new deadline from before admission.
    if (now - monitor.next_submit < kHeartbeatIntervalUs)
        return;
    HeartbeatPoster::Sequence id = 0;
    if (poster.TrySubmit(HeartbeatCommand{}, id) != HeartbeatPoster::SubmitResult::Accepted) {
        HeartbeatTerminal(true);
        return;
    }
    monitor.pending = id;
    monitor.deadline_origin = now;
}

[[maybe_unused]] void HeartbeatTask(void* arg) {
    auto& poster = *static_cast<HeartbeatPoster*>(arg);
    for (;;) {
        HeartbeatPoll(poster, s_heartbeat_monitor, esp_timer_get_time());
        // Remain alive even after terminal failure; resources are never torn down.
        vTaskDelay(pdMS_TO_TICKS(kHeartbeatPollMs) ? pdMS_TO_TICKS(kHeartbeatPollMs) : 1);
    }
}

// Called once by the initialization owner after successful NimBLE init. Once
// construction starts, all NPL resources are permanent, including on failure.
bool StartHeartbeat() {
#if !defined(STOPWATCH_BLE_TEST_RESERVED_NPL_EVENTS) || defined(ESP_PLATFORM)
    // IDF 6.1's ble_npl_event_init allocates and asserts on failure, with no
    // supported reservation/injection interface exposed by NimblePoster. An
    // opt-in firmware build must fail closed rather than risk an allocation
    // assert. The fake-only switch below is forbidden on an ESP target.
    ESP_LOGE(kTag, "Heartbeat unavailable: NPL event capacity is not reserved");
    HeartbeatTerminal(true);
    return false;
#else
    if (HeartbeatIsTerminal())
        return false;
    auto* poster = new (s_poster_storage) HeartbeatPoster(&ExecuteHeartbeat, nullptr);
    const bool started = poster->Start(4);
    portENTER_CRITICAL(&s_queue_lock);
    if (started)
        s_heartbeat_poster = poster;
    const bool terminal = s_heartbeat_terminal;
    portEXIT_CRITICAL(&s_queue_lock);
    if (!started || terminal) {
        if (started)
            poster->Stop();
        HeartbeatTerminal(true);
        return false;
    }
    const int64_t now = esp_timer_get_time();
    if (now < 0) {
        HeartbeatTerminal(true);
        return false;
    }
    s_heartbeat_monitor = {now, now, now - kHeartbeatIntervalUs, 0};
    TaskHandle_t monitor = xTaskCreateStatic(HeartbeatTask, "ble_monitor", sizeof(s_monitor_stack),
                                             poster, 5, s_monitor_stack, &s_monitor_tcb);
    if (monitor == nullptr || HeartbeatIsTerminal()) {
        HeartbeatTerminal(true);
        return false;
    }
    return true;
#endif
}
#endif

// Called under s_queue_lock whenever link identity changes.
void AdvanceLinkEpoch() { ++s_link_epoch; }

// Called without the queue lock. Only the same link may be marked unsafe.
void BlockLink(uint16_t conn, uint32_t link_epoch) {
    portENTER_CRITICAL(&s_queue_lock);
    if (conn != kNoConnection && conn == s_connection.load() && link_epoch == s_link_epoch.load()) {
        s_link_blocked.store(true);
        ++s_epoch;
    }
    portEXIT_CRITICAL(&s_queue_lock);
    WakeWorker();
}

bool Pop(Command& command) {
    bool found = false;
    portENTER_CRITICAL(&s_queue_lock);
    if (s_queue_count != 0) {
        command = s_queue[s_queue_read];
        s_queue_read = (s_queue_read + 1) % kQueueSize;
        --s_queue_count;
        found = true;
    }
    portEXIT_CRITICAL(&s_queue_lock);
    return found;
}

bool Push(Kind kind, uint16_t code = 0, uint8_t report = 0, uint16_t conn = kNoConnection,
          uint32_t epoch = 0, uint32_t page_generation = 0, uint32_t key_generation = 0) {
    bool ok = false;
    portENTER_CRITICAL(&s_queue_lock);
#if CONFIG_STOPWATCH_BLE_HOST_OBSERVER_EXPERIMENTAL
    if (kind == Kind::Start && s_heartbeat_terminal) {
        portEXIT_CRITICAL(&s_queue_lock);
        return false;
    }
#endif
    if (kind == Kind::Start && s_requested && s_state.load() != State::Error) {
        if (!s_page_active.load()) {
            ++s_page_generation;
            s_page_active.store(true);
        }
        ok = true;
    } else if (kind == Kind::Stop && !s_requested) {
        s_page_active.store(false);
        s_pair_deadline_ms.store(0);
        ++s_page_generation;
        ++s_epoch;
        ok = true;
    } else if (kind == Kind::Start && s_requested && s_state.load() == State::Error &&
               s_queue_count >= kQueueSize - 2) {
        // Repeated retries must not consume the slot reserved for Stop.
        ok = false;
    } else if ((kind == Kind::Start && s_queue_count < kQueueSize - 1) ||
               (kind == Kind::Stop && s_queue_count < kQueueSize) ||
               (kind != Kind::Start && kind != Kind::Stop && s_requested && s_page_active.load() &&
                page_generation == s_page_generation.load() &&
                (kind != Kind::Key || key_generation == s_key_generation) &&
                s_queue_count < kQueueSize - 2)) {
        if (kind == Kind::Start) {
            s_requested = true;
            if (!s_page_active.load()) {
                ++s_page_generation;
                s_page_active.store(true);
            }
        } else if (kind == Kind::Stop) {
            s_requested = false;
            s_page_active.store(false);
            s_pair_deadline_ms.store(0);
            ++s_page_generation;
            ++s_epoch;
        }
        s_queue[(s_queue_read + s_queue_count) % kQueueSize] = {
            kind, code, report, conn, epoch, page_generation, key_generation};
        ++s_queue_count;
        ok = true;
    }
    portEXIT_CRITICAL(&s_queue_lock);
    if (ok)
        WakeWorker();
    return ok;
}

void UpdateState() {
    State previous = s_state.load();
    while (previous != State::Error) {
        State next = previous;
        if (!s_worker_enabled.load()) {
            next = State::Stopped;
        } else if (s_connection.load() != kNoConnection) {
            // A link exists, but input requires encryption and a CCCD.
            next = !s_link_blocked.load() && s_encrypted.load() && s_subscribed.load() != 0 &&
                           !s_suspended.load()
                       ? State::Connected
                       : State::Connecting;
        }
        // A callback must not overwrite an error published by the worker or
        // another callback between the state check and its update.
        if (s_state.compare_exchange_weak(previous, next))
            return;
    }
}

int Append(struct ble_gatt_access_ctxt* context, const void* bytes, size_t length) {
    return os_mbuf_append(context->om, bytes, length) == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
}

int Access(uint16_t, uint16_t, struct ble_gatt_access_ctxt* context, void* arg) {
    const uintptr_t which = reinterpret_cast<uintptr_t>(arg);
    if (context->op == BLE_GATT_ACCESS_OP_WRITE_CHR && which == 4) {
        uint8_t value = 0xff;
        if (OS_MBUF_PKTLEN(context->om) != 1 || os_mbuf_copydata(context->om, 0, 1, &value) != 0 ||
            value > 1) {
            return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
        }
        portENTER_CRITICAL(&s_queue_lock);
        if (value == 0) {
            ++s_epoch;
            ++s_touch_safety_epoch;
        }
        s_suspended.store(value == 0);
        portEXIT_CRITICAL(&s_queue_lock);
#if CONFIG_STOPWATCH_BLE_HOST_OBSERVER_EXPERIMENTAL
        ObserverReady();
#endif
        UpdateState();
        return 0;
    }
    if (context->op != BLE_GATT_ACCESS_OP_READ_CHR && context->op != BLE_GATT_ACCESS_OP_READ_DSC) {
        return BLE_ATT_ERR_UNLIKELY;
    }
    switch (which) {
        case 1:
            return Append(context, kHidInfo, sizeof(kHidInfo));
        case 2:
            return Append(context, kReportMap, sizeof(kReportMap));
        case 3:
            return Append(context, kPnpId, sizeof(kPnpId));
        case 5: {
            const uint8_t empty[8] = {};
            return Append(context, empty, sizeof(empty));
        }
        case 6: {
            const uint8_t empty[2] = {};
            return Append(context, empty, sizeof(empty));
        }
        case 7:
            return Append(context, kKeyboardReference, sizeof(kKeyboardReference));
        case 8:
            return Append(context, kConsumerReference, sizeof(kConsumerReference));
        case 9: {
            const uint8_t empty[6] = {};
            return Append(context, empty, sizeof(empty));
        }
        case 10:
            return Append(context, kTouchReference, sizeof(kTouchReference));
        default:
            return BLE_ATT_ERR_UNLIKELY;
    }
}

// Initialized at runtime to avoid C++ designated-initializer ordering and to
// keep the definitions valid for the lifetime of the GATT server.
ble_gatt_dsc_def s_keyboard_desc[2] = {};
ble_gatt_dsc_def s_consumer_desc[2] = {};
ble_gatt_dsc_def s_touch_desc[2] = {};
ble_gatt_chr_def s_hid_chars[5] = {};
ble_gatt_chr_def s_dis_chars[2] = {};
ble_gatt_svc_def s_services[3] = {};

int InitGatt() {
    constexpr auto read = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_READ_ENC;
    s_keyboard_desc[0].uuid = &kReportRefUuid.u;
    s_keyboard_desc[0].att_flags = BLE_ATT_F_READ | BLE_ATT_F_READ_ENC;
    s_keyboard_desc[0].access_cb = Access;
    s_keyboard_desc[0].arg = reinterpret_cast<void*>(7);
    s_consumer_desc[0] = s_keyboard_desc[0];
    s_consumer_desc[0].arg = reinterpret_cast<void*>(8);
    s_touch_desc[0] = s_keyboard_desc[0];
    s_touch_desc[0].arg = reinterpret_cast<void*>(10);
    auto setup = [](ble_gatt_chr_def& chr, const ble_uuid16_t& uuid, uintptr_t arg,
                    uint16_t flags) {
        chr.uuid = &uuid.u;
        chr.access_cb = Access;
        chr.arg = reinterpret_cast<void*>(arg);
        chr.flags = flags;
    };
    setup(s_hid_chars[0], kHidInfoUuid, 1, read);
    setup(s_hid_chars[1], kReportMapUuid, 2, read);
    setup(s_hid_chars[2], kControlUuid, 4, BLE_GATT_CHR_F_WRITE_NO_RSP | BLE_GATT_CHR_F_WRITE_ENC);
    setup(s_hid_chars[3], kReportUuid, 5, read | BLE_GATT_CHR_F_NOTIFY);
    s_hid_chars[3].descriptors = s_keyboard_desc;
    s_hid_chars[3].val_handle = &s_keyboard_handle;
    // Each Report characteristic has its own CCCD and Report Reference.
    static ble_gatt_chr_def hid_chars[7];
    std::memcpy(hid_chars, s_hid_chars, sizeof(s_hid_chars));
    setup(hid_chars[4], kReportUuid, 6, read | BLE_GATT_CHR_F_NOTIFY);
    hid_chars[4].descriptors = s_consumer_desc;
    hid_chars[4].val_handle = &s_consumer_handle;
    setup(hid_chars[5], kReportUuid, 9, read | BLE_GATT_CHR_F_NOTIFY);
    hid_chars[5].descriptors = s_touch_desc;
    hid_chars[5].val_handle = &s_touch_handle;
    setup(s_dis_chars[0], kPnpUuid, 3, BLE_GATT_CHR_F_READ);
    s_services[0].type = BLE_GATT_SVC_TYPE_PRIMARY;
    s_services[0].uuid = &kHidUuid.u;
    s_services[0].characteristics = hid_chars;
    s_services[1].type = BLE_GATT_SVC_TYPE_PRIMARY;
    s_services[1].uuid = &kDisUuid.u;
    s_services[1].characteristics = s_dis_chars;
    ble_svc_gap_init();
    ble_svc_gatt_init();
    int rc = ble_svc_gap_device_name_set(kDeviceName);
    if (rc == 0)
        rc = ble_svc_gap_device_appearance_set(0x03c1);
    if (rc == 0)
        rc = ble_gatts_count_cfg(s_services);
    if (rc == 0)
        rc = ble_gatts_add_svcs(s_services);
    return rc;
}

bool PairingOpenAt(uint32_t now) {
    const uint32_t deadline = s_pair_deadline_ms.load();
    return s_page_active.load() && deadline != 0 && static_cast<int32_t>(deadline - now) > 0;
}

bool PairingOpen() { return PairingOpenAt(static_cast<uint32_t>(esp_timer_get_time() / 1000)); }

bool BondExists(const ble_addr_t& addr) {
    ble_store_key_sec key{};
    ble_store_value_sec value{};
    key.peer_addr = addr;
    if (key.peer_addr.type == BLE_ADDR_PUBLIC_ID)
        key.peer_addr.type = BLE_ADDR_PUBLIC;
    if (key.peer_addr.type == BLE_ADDR_RANDOM_ID)
        key.peer_addr.type = BLE_ADDR_RANDOM;
    return ble_store_read_our_sec(&key, &value) == 0;
}

int StoreStatus(ble_store_status_event*, void*) {
    // Reject a full store; never evict another peer or permit an unsafe write.
    return BLE_HS_ESTORE_CAP;
}

int StoreWrite(int type, const union ble_store_value* value) {
    const int rc = s_store_write(type, value);
    if (rc != 0 && (type == BLE_STORE_OBJ_TYPE_OUR_SEC || type == BLE_STORE_OBJ_TYPE_PEER_SEC)) {
        // IDF's SM otherwise ignores ble_store_write_* failures. Never report
        // a bond as usable after a failed persistent write in this boot.
        portENTER_CRITICAL(&s_queue_lock);
        s_storage_failed.store(true);
        s_storage_dirty.store(true);
        s_encrypted.store(false);
        ++s_epoch;
        portEXIT_CRITICAL(&s_queue_lock);
#if CONFIG_STOPWATCH_BLE_HOST_OBSERVER_EXPERIMENTAL
        ObserverReady();
#endif
    }
    return rc;
}

int GapEvent(struct ble_gap_event* event, void*) {
    switch (event->type) {
        case BLE_GAP_EVENT_CONNECT:
            ESP_LOGI(kTag, "CONNECT status=%d", event->connect.status);
            if (event->connect.status == 0) {
                ble_gap_conn_desc desc{};
                const bool known = ble_gap_conn_find(event->connect.conn_handle, &desc) == 0 &&
                                   BondExists(desc.peer_id_addr);
                const uint32_t now_ms = static_cast<uint32_t>(esp_timer_get_time() / 1000);
                portENTER_CRITICAL(&s_queue_lock);
                const bool reject = !s_worker_enabled.load() || s_shutdown_unverified.load() ||
                                    s_state.load() == State::Error ||
                                    (!PairingOpenAt(now_ms) && !known) || s_storage_dirty.load();
                s_subscribed.store(0);
                s_encrypted.store(false);
                s_storage_failed.store(false);
                s_suspended.store(false);
                s_link_blocked.store(reject);
                s_connection.store(event->connect.conn_handle);
                ++s_epoch;
                AdvanceLinkEpoch();
                portEXIT_CRITICAL(&s_queue_lock);
#if CONFIG_STOPWATCH_BLE_HOST_OBSERVER_EXPERIMENTAL
                ObserverConnected(event->connect.conn_handle);
                ObserverReady();
#endif
                // The worker retries even when this first termination fails.
                if (reject)
                    ble_gap_terminate(event->connect.conn_handle, BLE_ERR_REM_USER_CONN_TERM);
            }
            WakeWorker();
            break;
        case BLE_GAP_EVENT_DISCONNECT:
            ESP_LOGI(kTag, "DISCONNECT reason=%d", event->disconnect.reason);
#if CONFIG_STOPWATCH_BLE_HOST_OBSERVER_EXPERIMENTAL
            ObserverDisconnected(event->disconnect.conn.conn_handle);
#endif
            portENTER_CRITICAL(&s_queue_lock);
            if (s_connection.load() == event->disconnect.conn.conn_handle) {
                s_connection.store(kNoConnection);
                s_link_blocked.store(false);
                s_encrypted.store(false);
                s_subscribed.store(0);
                ++s_epoch;
                AdvanceLinkEpoch();
            }
            portEXIT_CRITICAL(&s_queue_lock);
            WakeWorker();
            break;
        case BLE_GAP_EVENT_ENC_CHANGE: {
            ESP_LOGI(kTag, "ENC_CHANGE status=%d", event->enc_change.status);
            ble_gap_conn_desc desc{};
            const uint16_t conn = event->enc_change.conn_handle;
            const uint32_t link = s_link_epoch.load();
            if (conn == s_connection.load()) {
                const bool secure = event->enc_change.status == 0 &&
                                    ble_gap_conn_find(conn, &desc) == 0 &&
                                    desc.sec_state.encrypted && desc.sec_state.bonded;
                portENTER_CRITICAL(&s_queue_lock);
                const bool current = conn == s_connection.load() && link == s_link_epoch.load();
                const bool storage_failed = s_storage_failed.load();
                if (current) {
                    s_encrypted.store(secure && !storage_failed);
                    if (secure && !storage_failed) {
                        s_pair_deadline_ms.store(0);
                        s_repeat_pairing_rejected.store(false);
                    } else {
                        if (storage_failed)
                            s_state.store(State::Error);
                        s_link_blocked.store(true);
                        ++s_epoch;
                    }
                }
                portEXIT_CRITICAL(&s_queue_lock);
                if (current && (!secure || storage_failed)) {
                    if (storage_failed)
                        ESP_LOGE(kTag, "Bond persistence failed; refusing connection");
                    ESP_LOGW(kTag, "Pairing/encryption failed; disconnecting");
                    ble_gap_terminate(conn, BLE_ERR_REM_USER_CONN_TERM);
                }
                if (current)
                    WakeWorker();
            }
            break;
        }
#ifdef BLE_GAP_EVENT_PARING_COMPLETE
        case BLE_GAP_EVENT_PARING_COMPLETE:
            ESP_LOGI(kTag, "PAIRING_COMPLETE sm_reason=%d", event->pairing_complete.status);
            break;
#endif
        case BLE_GAP_EVENT_SUBSCRIBE: {
            const unsigned bit = event->subscribe.attr_handle == s_keyboard_handle   ? kKeyboard
                                 : event->subscribe.attr_handle == s_consumer_handle ? kConsumer
                                 : event->subscribe.attr_handle == s_touch_handle    ? kTouch
                                                                                     : 0;
            unsigned mask = 0;
            bool current = false;
            portENTER_CRITICAL(&s_queue_lock);
            if (bit != 0 && event->subscribe.conn_handle == s_connection.load()) {
                current = true;
                if (event->subscribe.cur_notify)
                    s_subscribed.fetch_or(bit);
                else {
                    s_subscribed.fetch_and(~bit);
                    ++s_epoch;
                    if (bit == kTouch)
                        ++s_touch_safety_epoch;
                }
                mask = s_subscribed.load();
            }
            portEXIT_CRITICAL(&s_queue_lock);
            if (current)
                LogSubscription(bit, event->subscribe.cur_notify, event->subscribe.reason, mask);
            break;
        }
        case BLE_GAP_EVENT_REPEAT_PAIRING:
            // A peer is asking to replace an existing bond. Its identity is not
            // authenticated by Just Works, so this is only a diagnostic hint.
            s_repeat_pairing_rejected.store(true);
            ESP_LOGW(kTag, "Repeat pairing rejected; existing bonds were not cleared");
            return BLE_GAP_REPEAT_PAIRING_IGNORE;
        case BLE_GAP_EVENT_ADV_COMPLETE:
            WakeWorker();
            break;
        default:
            break;
    }
#if CONFIG_STOPWATCH_BLE_HOST_OBSERVER_EXPERIMENTAL
    ObserverReady();
#endif
    UpdateState();
    return 0;
}

void OnSync() {
    int rc = ble_hs_util_ensure_addr(0);
    if (rc == 0)
        rc = ble_hs_id_infer_auto(0, &s_address_type);
    if (rc != 0) {
        ESP_LOGE(kTag, "Address setup failed: %d", rc);
        // No new sync callback is guaranteed on retry, so this boot cannot
        // recover address setup by simply restarting the worker.
        portENTER_CRITICAL(&s_queue_lock);
        s_unavailable.store(true);
        s_worker_enabled.store(false);
        s_state.store(State::Error);
        portEXIT_CRITICAL(&s_queue_lock);
#if CONFIG_STOPWATCH_BLE_HOST_OBSERVER_EXPERIMENTAL
        HeartbeatTerminal(true);
#endif
        return;
    }
    s_synced.store(true);
    WakeWorker();
}

void OnReset(int reason) {
    ESP_LOGE(kTag, "NimBLE reset: %d", reason);
#if CONFIG_STOPWATCH_BLE_HOST_OBSERVER_EXPERIMENTAL
    ObserverHostLost();
    HeartbeatTerminal(true);
#endif
    // Publish the latch before Error. Start checks both around its retry path;
    // callbacks must never turn a terminal error back into a usable state.
    portENTER_CRITICAL(&s_queue_lock);
    s_synced.store(false);
    s_shutdown_unverified.store(true);
    s_worker_enabled.store(false);
    s_pair_deadline_ms.store(0);
    s_connection.store(kNoConnection);
    s_link_blocked.store(false);
    s_encrypted.store(false);
    s_subscribed.store(0);
    ++s_epoch;
    AdvanceLinkEpoch();
    // A reset may race the first Start or arrive during shutdown. Latch it in
    // all cases; a later sync callback does not make the lifecycle safe again.
    s_state.store(State::Error);
    portEXIT_CRITICAL(&s_queue_lock);
    WakeWorker();
}

void HostTask(void*) {
    nimble_port_run();
#if CONFIG_STOPWATCH_BLE_HOST_OBSERVER_EXPERIMENTAL
    // A returning host loop is terminal even if no reset callback was delivered.
    HeartbeatTerminal(true);
#endif
    vTaskDelete(nullptr);
}

// Called on the BLE worker, before controller/host initialization on this boot.
// Intent survives interrupted erasure; a later boot retries before starting BLE.
bool RecoverBeforeBle() {
    nvs_handle_t recovery;
    esp_err_t err = nvs_open(kRecoveryNamespace, NVS_READONLY, &recovery);
    if (err == ESP_ERR_NVS_NOT_FOUND)
        return true;
    if (err != ESP_OK)
        return false;
    uint8_t intent = 0;
    err = nvs_get_u8(recovery, kRecoveryKey, &intent);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        nvs_close(recovery);
        return true;
    }
    if (err != ESP_OK || (intent != kResetPending && intent != kResetComplete)) {
        nvs_close(recovery);
        return false;
    }
    nvs_close(recovery);
    err = nvs_open(kRecoveryNamespace, NVS_READWRITE, &recovery);
    if (err != ESP_OK)
        return false;
    if (intent == kResetComplete) {
        // A completion marker is only proof that a prior attempt reached its
        // final phase. Recheck the private namespace before crediting it.
#if ESP_IDF_VERSION_MAJOR != 6 || ESP_IDF_VERSION_MINOR != 1
        nvs_close(recovery);
        return false;
#else
        nvs_iterator_t iterator = nullptr;
        err = nvs_entry_find(NVS_DEFAULT_PART_NAME, kNimbleNamespace, NVS_TYPE_ANY, &iterator);
        if (err == ESP_OK) {
            nvs_release_iterator(iterator);
            nvs_close(recovery);
            return false;
        }
        if (err != ESP_ERR_NVS_NOT_FOUND) {
            nvs_close(recovery);
            return false;
        }
        err = nvs_erase_key(recovery, kRecoveryKey);
        if (err == ESP_OK)
            err = nvs_commit(recovery);
        nvs_close(recovery);
        if (err != ESP_OK)
            return false;
        s_clear_result.store(ClearBondsResult::Succeeded);
        return true;
#endif
    }
#if ESP_IDF_VERSION_MAJOR != 6 || ESP_IDF_VERSION_MINOR != 1
    ESP_LOGE(kTag, "Unsupported IDF store layout; pending reset retained");
    nvs_close(recovery);
    return false;
#else
    nvs_handle_t bonds;
    err = nvs_open(kNimbleNamespace, NVS_READONLY, &bonds);
    if (err == ESP_OK) {
        nvs_close(bonds);
        err = nvs_open(kNimbleNamespace, NVS_READWRITE, &bonds);
        if (err == ESP_OK) {
            err = nvs_erase_all(bonds);
            if (err == ESP_OK)
                err = nvs_commit(bonds);
            nvs_close(bonds);
        }
    } else if (err == ESP_ERR_NVS_NOT_FOUND) {
        err = ESP_OK;
    }
    if (err == ESP_OK) {
        // Verify the namespace using public NVS iteration before marking complete.
        nvs_iterator_t iterator = nullptr;
        err = nvs_entry_find(NVS_DEFAULT_PART_NAME, kNimbleNamespace, NVS_TYPE_ANY, &iterator);
        if (err == ESP_ERR_NVS_NOT_FOUND) {
            err = ESP_OK;
        } else if (err == ESP_OK) {
            nvs_release_iterator(iterator);
            err = ESP_FAIL;
        }
    }
    if (err == ESP_OK)
        err = nvs_set_u8(recovery, kRecoveryKey, kResetComplete);
    if (err == ESP_OK)
        err = nvs_commit(recovery);
    if (err == ESP_OK)
        err = nvs_erase_key(recovery, kRecoveryKey);
    if (err == ESP_OK)
        err = nvs_commit(recovery);
    nvs_close(recovery);
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "BLE recovery failed: %s; BLE disabled", esp_err_to_name(err));
        return false;
    }
    s_clear_result.store(ClearBondsResult::Succeeded);
    return true;
#endif
}

bool InitBle() {
    if (s_unavailable.load())
        return false;
    if (!RecoverBeforeBle()) {
        s_clear_result.store(ClearBondsResult::Failed);
        s_unavailable.store(true);
        return false;
    }
#if CONFIG_STOPWATCH_BLE_HOST_OBSERVER_EXPERIMENTAL && \
    (!defined(STOPWATCH_BLE_TEST_RESERVED_NPL_EVENTS) || defined(ESP_PLATFORM))
    // Fail before starting the controller: without guaranteed NPL event
    // capacity, the poster constructor can assert rather than report failure.
    ESP_LOGE(kTag, "Heartbeat unavailable: NPL event capacity is not reserved");
    s_unavailable.store(true);
    HeartbeatTerminal(true);
    return false;
#endif
    esp_err_t err = nimble_port_init();
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "nimble_port_init: %s", esp_err_to_name(err));
        return false;
    }
    // Just Works: encrypted and bonded, but no MITM authentication.
    ble_hs_cfg.sync_cb = OnSync;
    ble_hs_cfg.reset_cb = OnReset;
    ble_hs_cfg.sm_io_cap = BLE_HS_IO_NO_INPUT_OUTPUT;
    ble_hs_cfg.sm_bonding = 1;
    ble_hs_cfg.sm_mitm = 0;
    ble_hs_cfg.sm_sc = 1;
    ble_hs_cfg.sm_our_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_hs_cfg.sm_their_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    // Do not use ble_store_util_status_rr: it evicts old bonds when full.
    ble_store_config_init();
    s_store_write = ble_hs_cfg.store_write_cb;
    if (s_store_write == nullptr) {
        ESP_LOGE(kTag, "No persistent NimBLE store");
        s_unavailable.store(true);
        nimble_port_deinit();
        return false;
    }
    ble_hs_cfg.store_write_cb = StoreWrite;
    ble_hs_cfg.store_status_cb = StoreStatus;
    int rc = InitGatt();
    if (rc != 0) {
        ESP_LOGE(kTag, "GATT setup failed: %d", rc);
        // GATT registration can be partially installed. Avoid trying to rebuild
        // an inconsistent database in this boot.
        s_unavailable.store(true);
        nimble_port_deinit();
        return false;
    }
#if CONFIG_STOPWATCH_BLE_HOST_OBSERVER_EXPERIMENTAL
    // From this point onward NPL must remain alive even if any later step fails.
    if (!StartHeartbeat()) {
        s_unavailable.store(true);
        return false;
    }
#endif
    TaskHandle_t host_task = nullptr;
    if (xTaskCreate(HostTask, "ble_hid_host", CONFIG_BT_NIMBLE_HOST_TASK_STACK_SIZE, nullptr,
                    configMAX_PRIORITIES - 4, &host_task) != pdPASS) {
        ESP_LOGE(kTag, "Cannot create NimBLE host task");
        s_unavailable.store(true);
#if CONFIG_STOPWATCH_BLE_HOST_OBSERVER_EXPERIMENTAL
        HeartbeatTerminal(true);
#else
        nimble_port_deinit();
#endif
        return false;
    }
    return true;
}

enum class AdvertiseResult { Done, ResourceBusy, Failed };

AdvertiseResult Advertise() {
    if (!s_synced.load() || !s_worker_enabled.load() || s_shutdown_unverified.load() ||
        s_state.load() == State::Error || s_connection.load() != kNoConnection)
        return AdvertiseResult::Failed;
    if (ble_gap_adv_active()) {
        // A failed stop can leave the old policy installed across Retry. Never
        // report it as the desired policy without first reconciling the modes.
        const bool pairing = PairingOpen();
        if (s_advertising_pair_mode != pairing) {
            const int rc = ble_gap_adv_stop();
            if (rc != 0 && rc != BLE_HS_EALREADY) {
                s_state.store(State::Error);
                return AdvertiseResult::Failed;
            }
        } else {
            State previous = s_state.load();
            do {
                if (previous == State::Error || s_shutdown_unverified.load() ||
                    !s_worker_enabled.load() || !s_synced.load())
                    return AdvertiseResult::Failed;
            } while (!s_state.compare_exchange_weak(previous, State::Advertising));
            UpdateState();
            return AdvertiseResult::Done;
        }
    }
    const bool pairing = PairingOpen();
    ble_hs_adv_fields fields{};
    fields.flags = (pairing ? BLE_HS_ADV_F_DISC_GEN : 0) | BLE_HS_ADV_F_BREDR_UNSUP;
    fields.appearance = 0x03c1;
    fields.appearance_is_present = 1;
    fields.uuids16 = &kHidUuid;
    fields.num_uuids16 = 1;
    fields.uuids16_is_complete = 1;
    fields.name = reinterpret_cast<const uint8_t*>(kDeviceName);
    fields.name_len = sizeof(kDeviceName) - 1;
    fields.name_is_complete = 1;
    // Do not overwrite an error reported concurrently by a host callback.
    State previous = s_state.load();
    do {
        if (previous == State::Error)
            return AdvertiseResult::Failed;
    } while (!s_state.compare_exchange_weak(previous, State::Advertising));
    ble_addr_t peers[kMaxBonds];
    int count = 0;
    int rc = 0;
    if (!pairing) {
        rc = ble_store_util_bonded_peers(peers, &count, kMaxBonds);
        if (rc == 0)
            rc = ble_gap_wl_set(peers, count);
    }
    if (rc == 0)
        rc = ble_gap_adv_set_fields(&fields);
    ble_gap_adv_params params{};
    params.conn_mode = BLE_GAP_CONN_MODE_UND;
    params.disc_mode = pairing ? BLE_GAP_DISC_MODE_GEN : BLE_GAP_DISC_MODE_NON;
    params.filter_policy = pairing ? BLE_HCI_ADV_FILT_NONE : BLE_HCI_ADV_FILT_CONN;
    params.itvl_min = BLE_GAP_ADV_ITVL_MS(30);
    params.itvl_max = BLE_GAP_ADV_ITVL_MS(50);
    if (rc == 0 && (!s_synced.load() || !s_worker_enabled.load() || s_shutdown_unverified.load() ||
                    s_state.load() == State::Error || s_connection.load() != kNoConnection))
        return AdvertiseResult::Failed;
    bool start_attempted = false;
    if (rc == 0) {
        // Recheck policy immediately before starting: pairing may have expired
        // or the page may have been closed while fields/whitelist were set.
        // This is a snapshot, not a controller/host synchronization barrier.
        if (pairing != PairingOpen())
            return AdvertiseResult::Failed;
        start_attempted = true;
        rc = ble_gap_adv_start(s_address_type, nullptr, BLE_HS_FOREVER, &params, GapEvent, nullptr);
    }
    // Reset can happen after the check or inside adv_start. Stop best-effort;
    // this does not establish controller quiescence or exclude a brief advert.
    if (s_shutdown_unverified.load()) {
        if (rc == 0) {
            const int stop_rc = ble_gap_adv_stop();
            if (stop_rc != 0 && stop_rc != BLE_HS_EALREADY)
                ESP_LOGE(kTag, "Stop advertising after reset failed: %d", stop_rc);
        }
        return AdvertiseResult::Failed;
    }
    if (start_attempted && rc == BLE_HS_ENOMEM)
        return AdvertiseResult::ResourceBusy;
    if (rc != 0) {
        ESP_LOGE(kTag, "Advertising failed: %d", rc);
        s_state.store(State::Error);
        return AdvertiseResult::Failed;
    }
    s_advertising_pair_mode = pairing;
    UpdateState();
    return AdvertiseResult::Done;
}

bool Terminate() {
    const uint16_t conn = s_connection.load();
    if (conn == kNoConnection)
        return true;
    int rc = ble_gap_terminate(conn, BLE_ERR_REM_USER_CONN_TERM);
    if (rc != 0 && rc != BLE_HS_EALREADY && rc != BLE_HS_ENOTCONN) {
        ESP_LOGE(kTag, "Disconnect failed: %d", rc);
        return false;
    }
    return true;
}

bool TerminateMatching(uint16_t conn, uint32_t link) {
    portENTER_CRITICAL(&s_queue_lock);
    const bool current = conn != kNoConnection && conn == s_connection.load() &&
                         link == s_link_epoch.load() && s_link_blocked.load();
    portEXIT_CRITICAL(&s_queue_lock);
    if (!current)
        return true;
    // This check cannot prevent controller-side handle reuse before the SDK call.
    int rc = ble_gap_terminate(conn, BLE_ERR_REM_USER_CONN_TERM);
    if (rc != 0 && rc != BLE_HS_EALREADY && rc != BLE_HS_ENOTCONN) {
        ESP_LOGE(kTag, "Disconnect failed: %d", rc);
        return false;
    }
    return true;
}

bool SecureAndSubscribed(uint16_t conn, unsigned report) {
    ble_gap_conn_desc desc{};
    return s_state.load() != State::Error && !s_link_blocked.load() && conn != kNoConnection &&
           conn == s_connection.load() && s_encrypted.load() && !s_storage_failed.load() &&
           !s_suspended.load() && (s_subscribed.load() & report) != 0 &&
           ble_gap_conn_find(conn, &desc) == 0 && desc.sec_state.encrypted && desc.sec_state.bonded;
}

int Notify(uint16_t conn, uint16_t handle, const uint8_t* data, size_t size) {
    os_mbuf* buffer = ble_hs_mbuf_from_flat(data, size);
    if (buffer == nullptr)
        return BLE_HS_ENOMEM;
    return ble_gatts_notify_custom(conn, handle, buffer);
}

// One queue item owns an entire contact. Once committed, finish the bounded
// trajectory and release on the original secure, subscribed link, even if the
// page/mode/Stop changes; otherwise a truncated swipe could become a tap.
// Like SendKey, these checks are not a host/controller handle-reuse barrier.
void SendTouchCommitted(const Command& command, uint32_t link, uint32_t touch_safety_epoch) {
    const uint16_t conn = command.conn;
    constexpr uint16_t center = 16384;  // Center of 0..32767.
    constexpr uint16_t top = 11468;     // Approximately 65% height from the bottom.
    constexpr uint16_t bottom = 18022;  // Approximately 45% height from the bottom.
    const bool tap = command.code == 1;
    const uint16_t start = tap ? center : (command.code == 0 ? bottom : top);
    const uint16_t end = tap ? center : (command.code == 0 ? top : bottom);
    const uint16_t x = center;
    uint16_t y = start;
    auto current = [&] { return conn == s_connection.load() && link == s_link_epoch.load(); };
    auto safe = [&] {
        return touch_safety_epoch == s_touch_safety_epoch.load() &&
               SecureAndSubscribed(conn, kTouch) &&
               touch_safety_epoch == s_touch_safety_epoch.load();
    };
    auto frame = [&](bool down) {
        const uint8_t bytes[] = {static_cast<uint8_t>(down ? 1 : 0),
                                 0,
                                 static_cast<uint8_t>(x),
                                 static_cast<uint8_t>(x >> 8),
                                 static_cast<uint8_t>(y),
                                 static_cast<uint8_t>(y >> 8)};
        return Notify(conn, s_touch_handle, bytes, sizeof(bytes));
    };
    // A failed notify does not prove that the host saw nothing. Attempt an up
    // when possible, then block the link even if that up succeeds.
    if (!current())
        return;
    if (!safe()) {
        BlockLink(conn, link);
        return;
    }
    constexpr unsigned kSwipeSteps = 10;
    int rc = frame(true);
    bool failed = rc != 0;
    for (unsigned i = 1; i <= (tap ? 1U : kSwipeSteps) && !failed; ++i) {
        const auto delay_ticks = pdMS_TO_TICKS(tap ? 30 : 10);
        vTaskDelay(delay_ticks ? delay_ticks : 1);
        if (!current())
            return;
        if (!safe()) {
            BlockLink(conn, link);
            return;
        }
        if (tap)
            break;
        y = static_cast<uint16_t>(static_cast<int>(start) +
                                  (static_cast<int>(end) - static_cast<int>(start)) *
                                      static_cast<int>(i) / static_cast<int>(kSwipeSteps));
        if (!current())
            return;
        rc = frame(true);
        failed = rc != 0;
    }
    for (unsigned attempt = 0; attempt < 3; ++attempt) {
        if (!current())
            return;
        if (!safe()) {
            BlockLink(conn, link);
            return;
        }
        if (!current())
            return;
        rc = frame(false);
        if (rc == 0) {
            // The host may have stopped listening and resumed inside Notify.
            // BlockLink checks link identity under lock, so a replacement is not
            // blocked. This post-check still cannot make Notify a radio barrier.
            if (failed || touch_safety_epoch != s_touch_safety_epoch.load())
                BlockLink(conn, link);
            return;
        }
        if (attempt != 2)
            vTaskDelay(pdMS_TO_TICKS(20) ? pdMS_TO_TICKS(20) : 1);
    }
    ESP_LOGE(kTag, "HID touch release failed: %d; disconnecting", rc);
    BlockLink(conn, link);
}

void SendKey(const Command& command) {
    const uint16_t conn = command.conn;
    const uint32_t connection_epoch = s_link_epoch.load();
    if (!SecureAndSubscribed(conn, command.report))
        return;
    // Atomically commit this action against page exit and host-visible link changes.
    // A committed notification may physically execute after Deactivate returns.
    // The link can still change between this check and Notify; see the API warning.
    bool committed = false;
    uint32_t touch_safety_epoch = 0;
    portENTER_CRITICAL(&s_queue_lock);
    if (!s_press_in_flight && !s_shutdown_unverified.load() && s_requested &&
        s_page_active.load() && command.page_generation == s_page_generation.load() &&
        command.key_generation == s_key_generation && command.epoch == s_epoch.load() &&
        conn == s_connection.load() && connection_epoch == s_link_epoch.load() &&
        !s_link_blocked.load()) {
        s_press_in_flight = true;
        touch_safety_epoch = s_touch_safety_epoch.load();
        committed = true;
    }
    portEXIT_CRITICAL(&s_queue_lock);
    if (!committed)
        return;
    struct PressGuard {
        ~PressGuard() {
            portENTER_CRITICAL(&s_queue_lock);
            s_press_in_flight = false;
            portEXIT_CRITICAL(&s_queue_lock);
        }
    } guard;
    if (command.report == kTouch) {
        SendTouchCommitted(command, connection_epoch, touch_safety_epoch);
        return;
    }
    uint8_t bytes[8] = {};
    size_t size;
    uint16_t handle;
    if (command.report == kKeyboard) {
        bytes[2] = static_cast<uint8_t>(command.code);
        size = 8;
        handle = s_keyboard_handle;
    } else {
        bytes[0] = static_cast<uint8_t>(command.code);
        bytes[1] = static_cast<uint8_t>(command.code >> 8);
        size = 2;
        handle = s_consumer_handle;
    }
    int rc = Notify(conn, handle, bytes, size);
    if (rc != 0) {
        ESP_LOGW(kTag, "HID press failed: %d", rc);
        return;
    }
    vTaskDelay(pdMS_TO_TICKS(50) ? pdMS_TO_TICKS(50) : 1);
    std::memset(bytes, 0, sizeof(bytes));
    // Retry release on resource pressure; checks do not close the Notify race.
    for (int attempt = 0; attempt < 3; ++attempt) {
        if (connection_epoch != s_link_epoch.load() || conn != s_connection.load())
            return;
        if (!SecureAndSubscribed(conn, command.report)) {
            // The host stopped listening or suspended between press and release.
            // Disconnect so an outstanding key cannot persist on this link.
            BlockLink(conn, connection_epoch);
            return;
        }
        if (connection_epoch != s_link_epoch.load() || conn != s_connection.load())
            return;
        rc = Notify(conn, handle, bytes, size);
        if (rc == 0)
            return;
        vTaskDelay(pdMS_TO_TICKS(20) ? pdMS_TO_TICKS(20) : 1);
    }
    ESP_LOGE(kTag, "HID release failed: %d; disconnecting to clear host key state", rc);
    BlockLink(conn, connection_epoch);
}

void ClearInWorker(const Command& cmd) {
    // Commit authorization before touching NVS; leaving the page first cancels it.
    portENTER_CRITICAL(&s_queue_lock);
    const bool authorized = s_page_active.load() && s_requested && !s_shutdown_unverified.load() &&
                            !s_unavailable.load() && !s_storage_dirty.load() &&
                            cmd.page_generation == s_page_generation.load();
    if (authorized) {
        s_pair_deadline_ms.store(0);
        s_worker_enabled.store(false);
        s_shutdown_unverified.store(true);
        ++s_epoch;
    }
    portEXIT_CRITICAL(&s_queue_lock);
    if (!authorized) {
        s_clear_result.store(ClearBondsResult::Failed);
        return;
    }
#if ESP_IDF_VERSION_MAJOR != 6 || ESP_IDF_VERSION_MINOR != 1
    s_clear_result.store(ClearBondsResult::Failed);
#else
    nvs_handle_t recovery;
    esp_err_t err = nvs_open(kRecoveryNamespace, NVS_READWRITE, &recovery);
    if (err == ESP_OK) {
        err = nvs_set_u8(recovery, kRecoveryKey, kResetPending);
        if (err == ESP_OK)
            err = nvs_commit(recovery);
        nvs_close(recovery);
    }
    // A failed write may be partly persisted. Do not retry or resume BLE in this boot.
    s_clear_result.store(err == ESP_OK ? ClearBondsResult::RestartRequired
                                       : ClearBondsResult::Failed);
#endif
    s_state.store(State::Error);
}

void Worker(void*) {
    bool initialized = false;
    bool stop_pending = false;
    int64_t stop_deadline = 0;
    int64_t next_cleanup = 0;
    int64_t next_blocked_cleanup = 0;
    uint32_t security_epoch = 0;
    uint32_t blocked_cleanup_epoch = 0;
    bool security_failure_pending = false;
    uint16_t failed_security_conn = kNoConnection;
    uint32_t failed_security_link = 0;
    int64_t security_failure_deadline = 0;
    unsigned adv_resource_attempts = 0;
    int64_t next_adv_resource_retry = 0;
    for (;;) {
        Command cmd{};
        while (!stop_pending && Pop(cmd)) {
            switch (cmd.kind) {
                case Kind::Start: {
                    // An explicit Retry starts a fresh bounded advertising attempt.
                    if (s_state.load() == State::Error) {
                        adv_resource_attempts = 0;
                        next_adv_resource_retry = 0;
                    }
                    if (s_shutdown_unverified.load()) {
                        s_state.store(State::Error);
                        break;
                    }
                    // Serialize error recovery with OnReset so a queued Start
                    // cannot overwrite the terminal reset error.
                    portENTER_CRITICAL(&s_queue_lock);
                    const bool terminal = s_shutdown_unverified.load() || s_unavailable.load() ||
                                          s_storage_dirty.load();
                    if (!terminal && s_state.load() == State::Error)
                        s_state.store(State::Stopped);
                    if (!terminal)
                        s_worker_enabled.store(true);
                    else
                        s_worker_enabled.store(false);
                    portEXIT_CRITICAL(&s_queue_lock);
                    if (terminal) {
                        s_state.store(State::Error);
                        break;
                    }
                    if (!initialized)
                        initialized = InitBle();
                    if (!initialized || s_storage_dirty.load() || s_shutdown_unverified.load() ||
                        s_unavailable.load()) {
                        if (s_storage_dirty.load() || s_shutdown_unverified.load() ||
                            s_unavailable.load())
                            s_worker_enabled.store(false);
                        s_state.store(State::Error);
                    }
                    break;
                }
                case Kind::Stop:
                    s_pair_deadline_ms.store(0);
                    s_worker_enabled.store(false);
                    if (initialized)
                        s_shutdown_unverified.store(true);
                    stop_pending = initialized;
                    stop_deadline = esp_timer_get_time() + kStopWaitUs;
                    next_cleanup = 0;
                    UpdateState();
                    break;
                case Kind::Pair:
                    if (initialized && s_synced.load() && s_worker_enabled.load() &&
                        s_state.load() != State::Error && s_page_active.load() &&
                        cmd.page_generation == s_page_generation.load() &&
                        !s_storage_dirty.load() && !s_shutdown_unverified.load() &&
                        s_connection.load() == kNoConnection) {
                        if (ble_gap_adv_active()) {
                            const int rc = ble_gap_adv_stop();
                            if (rc != 0 && rc != BLE_HS_EALREADY) {
                                s_state.store(State::Error);
                                break;
                            }
                        }
                        uint32_t pair_deadline =
                            static_cast<uint32_t>((esp_timer_get_time() + kPairingWindowUs) / 1000);
                        // Zero denotes a closed window. Round this single wrap
                        // boundary up by 1 ms instead of closing it immediately.
                        if (pair_deadline == 0)
                            pair_deadline = 1;
                        portENTER_CRITICAL(&s_queue_lock);
                        if (s_page_active.load() && s_worker_enabled.load() && s_synced.load() &&
                            !s_shutdown_unverified.load() && s_state.load() != State::Error &&
                            !s_storage_dirty.load() && s_connection.load() == kNoConnection &&
                            cmd.page_generation == s_page_generation.load()) {
                            s_pair_deadline_ms.store(pair_deadline);
                        }
                        portEXIT_CRITICAL(&s_queue_lock);
                    }
                    break;
                case Kind::Key:
                    if (initialized && s_worker_enabled.load() && !s_shutdown_unverified.load())
                        SendKey(cmd);
                    break;
                case Kind::Disconnect:
                    if (initialized && s_worker_enabled.load() && cmd.epoch == s_epoch.load() &&
                        cmd.conn == s_connection.load())
                        Terminate();
                    break;
                case Kind::Clear:
                    ClearInWorker(cmd);
                    break;
            }
            if (stop_pending)
                break;
        }
        if (initialized && stop_pending) {
            if (s_synced.load() && !ble_gap_adv_active() && s_connection.load() == kNoConnection) {
                stop_pending = false;
                UpdateState();
                // Only application-visible activity has stopped. A controller
                // connection with a delayed CONNECT callback may still exist.
                continue;
            }
            if (esp_timer_get_time() >= stop_deadline) {
                // Do not let a missing sync/disconnect callback block queued
                // commands forever. This is not proof of radio quiescence.
                ESP_LOGE(kTag, "Stop did not complete; BLE remains unavailable");
                s_state.store(State::Error);
                stop_pending = false;
                continue;
            }
        }
        if (initialized && s_synced.load() && s_shutdown_unverified.load() &&
            esp_timer_get_time() >= next_cleanup) {
            // Continue best-effort cleanup even after the deadline or a queued
            // Start. Never treat these host-visible checks as a restart barrier.
            next_cleanup = esp_timer_get_time() + kCleanupRetryUs;
            if (ble_gap_adv_active()) {
                const int rc = ble_gap_adv_stop();
                if (rc != 0 && rc != BLE_HS_EALREADY) {
                    ESP_LOGE(kTag, "Stop advertising failed: %d", rc);
                    s_state.store(State::Error);
                }
            }
            if (!Terminate())
                s_state.store(State::Error);
        }
        if (security_failure_pending) {
            const bool expired = esp_timer_get_time() >= security_failure_deadline;
            bool block = false;
            portENTER_CRITICAL(&s_queue_lock);
            // Preserve the original deadline across a retryable Error; otherwise
            // Retry can retain security_epoch but lose the failed-link cleanup.
            if (failed_security_conn != s_connection.load() ||
                failed_security_link != s_link_epoch.load() || s_encrypted.load() ||
                s_link_blocked.load() || !s_worker_enabled.load() || s_shutdown_unverified.load() ||
                !s_synced.load()) {
                security_failure_pending = false;
            } else if (expired && s_state.load() != State::Error) {
                security_failure_pending = false;
                s_link_blocked.store(true);
                ++s_epoch;
                block = true;
            }
            portEXIT_CRITICAL(&s_queue_lock);
            if (block) {
                blocked_cleanup_epoch = failed_security_link;
                next_blocked_cleanup = esp_timer_get_time() + kCleanupRetryUs;
                TerminateMatching(failed_security_conn, failed_security_link);
            }
        }
        if (initialized && s_synced.load() && !stop_pending && !s_shutdown_unverified.load()) {
            const uint32_t deadline = s_pair_deadline_ms.load();
            if (deadline != 0 && !PairingOpen())
                s_pair_deadline_ms.store(0);
            // Revoke open advertising after expiry, deactivation, or successful
            // pairing. CONNECT also checks PairingOpen while the worker catches up.
            if (ble_gap_adv_active() && s_advertising_pair_mode && !PairingOpen()) {
                const int rc = ble_gap_adv_stop();
                if (rc != 0 && rc != BLE_HS_EALREADY)
                    s_state.store(State::Error);
            }
            const uint16_t conn = s_connection.load();
            if (conn != kNoConnection) {
                adv_resource_attempts = 0;
                next_adv_resource_retry = 0;
            }
            if (!s_worker_enabled.load()) {
                if (conn != kNoConnection)
                    Terminate();
            } else if (conn == kNoConnection) {
                if (s_state.load() != State::Error &&
                    (adv_resource_attempts == 0 ||
                     esp_timer_get_time() >= next_adv_resource_retry)) {
                    const auto result = Advertise();
                    if (result == AdvertiseResult::Done) {
                        adv_resource_attempts = 0;
                        next_adv_resource_retry = 0;
                    } else if (result == AdvertiseResult::ResourceBusy) {
                        // A callback may have delivered CONNECT during adv_start.
                        // Do not overwrite its state or reset/error latches.
                        bool exhausted = false;
                        const int64_t retry_at = esp_timer_get_time() + kAdvResourceRetryUs;
                        portENTER_CRITICAL(&s_queue_lock);
                        if (s_connection.load() != kNoConnection) {
                            adv_resource_attempts = 0;
                            next_adv_resource_retry = 0;
                        } else if (s_synced.load() && s_worker_enabled.load() &&
                                   !s_shutdown_unverified.load() &&
                                   s_state.load() != State::Error) {
                            if (++adv_resource_attempts >= kMaxAdvResourceAttempts) {
                                s_state.store(State::Error);
                                exhausted = true;
                            } else {
                                next_adv_resource_retry = retry_at;
                            }
                        }
                        portEXIT_CRITICAL(&s_queue_lock);
                        if (exhausted)
                            ESP_LOGE(kTag, "Advertising resource retry exhausted: %d",
                                     BLE_HS_ENOMEM);
                    }
                }
            } else if (s_link_blocked.load()) {
                // Continue until the matching DISCONNECT, even after a successful
                // terminate request, EALREADY, ENOTCONN, or a transient failure.
                const uint32_t link = s_link_epoch.load();
                if (blocked_cleanup_epoch != link) {
                    blocked_cleanup_epoch = link;
                    next_blocked_cleanup = 0;
                }
                if (esp_timer_get_time() >= next_blocked_cleanup) {
                    next_blocked_cleanup = esp_timer_get_time() + kCleanupRetryUs;
                    TerminateMatching(conn, link);
                }
            } else if (s_state.load() != State::Error) {
                // Snapshot connection identity and the published encryption
                // state under the same lock used by CONNECT/DISCONNECT and
                // ENC_CHANGE. The host may already have completed pairing.
                portENTER_CRITICAL(&s_queue_lock);
                const uint32_t link = s_link_epoch.load();
                const bool pending = conn == s_connection.load() && security_epoch != link &&
                                     !s_link_blocked.load() && s_worker_enabled.load() &&
                                     !s_shutdown_unverified.load() &&
                                     s_state.load() != State::Error;
                const bool encrypted = s_encrypted.load();
                if (pending)
                    security_epoch = link;
                portEXIT_CRITICAL(&s_queue_lock);
                // This snapshot avoids a redundant request when encryption was
                // already observed; it is not a barrier against a concurrent
                // ENC_CHANGE or link/handle replacement before the NimBLE call.
                if (pending && !encrypted) {
                    int rc = ble_gap_security_initiate(conn);
                    ESP_LOGI(kTag, "security initiate rc=%d", rc);
                    if (rc != 0 && rc != BLE_HS_EALREADY) {
                        ESP_LOGW(kTag, "Security request failed: %d", rc);
                        // Do not credit the host's descriptor alone: persistence
                        // and ENC_CHANGE may still be pending. Give the existing
                        // callback a bounded opportunity to publish the result;
                        // input remains disabled while s_encrypted is false.
                        security_failure_pending = true;
                        failed_security_conn = conn;
                        failed_security_link = link;
                        security_failure_deadline = esp_timer_get_time() + kSecurityEventWaitUs;
                    }
                }
            }
        }
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(200));
    }
}

bool EnsureWorker() {
    if (s_worker.load() != nullptr)
        return true;
    bool expected = false;
    if (!s_initializing.compare_exchange_strong(expected, true))
        return false;
    TaskHandle_t task = xTaskCreateStatic(Worker, "ble_remote", sizeof(s_worker_stack), nullptr, 4,
                                          s_worker_stack, &s_worker_tcb);
    s_worker.store(task);
    s_initializing.store(false);
    return task != nullptr;
}

bool Key(uint8_t report, uint16_t code) {
#if CONFIG_STOPWATCH_BLE_HOST_OBSERVER_EXPERIMENTAL
    // Do not fall back to the worker's old check/notify path in observer mode.
    (void)report;
    (void)code;
    if (report == kTouch)
        LogTouchSnapshot(false);
    return false;
#else
    portENTER_CRITICAL(&s_queue_lock);
    const uint32_t key_generation = s_key_generation;
    portEXIT_CRITICAL(&s_queue_lock);
    const uint32_t page_generation = s_page_generation.load();
    const uint32_t epoch = s_epoch.load();
    const uint16_t conn = s_connection.load();
    const bool accepted =
        s_page_active.load() && !s_shutdown_unverified.load() && !s_link_blocked.load() &&
        s_state.load() != State::Error && GetState() == State::Connected && s_encrypted.load() &&
        !s_storage_failed.load() && !s_suspended.load() && (s_subscribed.load() & report) != 0 &&
        epoch == s_epoch.load() &&
        Push(Kind::Key, code, report, conn, epoch, page_generation, key_generation);
    if (report == kTouch)
        LogTouchSnapshot(accepted);
    return accepted;
#endif
}
}  // namespace

bool Activate() {
    if (!EnsureWorker())
        return false;
    return Push(Kind::Start);
}
bool Start() { return Activate(); }
void Deactivate() {
    portENTER_CRITICAL(&s_queue_lock);
    s_page_active.store(false);
    s_pair_deadline_ms.store(0);
    ++s_page_generation;
    ++s_epoch;
    portEXIT_CRITICAL(&s_queue_lock);
    WakeWorker();
}
bool BeginPairing() {
    const uint32_t generation = s_page_generation.load();
    return s_page_active.load() && GetState() == State::Advertising &&
           s_connection.load() == kNoConnection &&
           Push(Kind::Pair, 0, 0, kNoConnection, 0, generation);
}
bool IsPairing() { return PairingOpen(); }
bool RepeatPairingRejected() { return s_repeat_pairing_rejected.load(); }
void Stop() {
#if CONFIG_STOPWATCH_BLE_HOST_OBSERVER_EXPERIMENTAL
    // Close immediately, not when the worker eventually consumes its command.
    HeartbeatTerminal(false);
#endif
    if (s_worker.load() != nullptr)
        Push(Kind::Stop);
}
State GetState() {
    const State state = s_state.load();
    if (!s_worker_enabled.load() || state == State::Error)
        return state;
    if (s_connection.load() == kNoConnection) {
        return state == State::Connected || state == State::Connecting ? State::Advertising : state;
    }
    return !s_link_blocked.load() && s_encrypted.load() && s_subscribed.load() != 0 &&
                   !s_suspended.load()
               ? State::Connected
               : State::Connecting;
}
Recovery GetRecovery() {
    // These latches only transition to true during a boot. A snapshot is not a
    // reservation against a later reset; worker recovery rechecks under the lock.
    portENTER_CRITICAL(&s_queue_lock);
    const bool terminal =
        s_shutdown_unverified.load() || s_unavailable.load() || s_storage_dirty.load();
    portEXIT_CRITICAL(&s_queue_lock);
    return terminal ? Recovery::RestartRequired : Recovery::Retry;
}
bool HasConnection() { return s_connection.load() != kNoConnection; }
bool SendPptPrevious() { return Key(kKeyboard, 0x50); }  // Left arrow
bool SendPptNext() { return Key(kKeyboard, 0x4f); }      // Right arrow
bool IsSwipeReady() {
#if CONFIG_STOPWATCH_BLE_HOST_OBSERVER_EXPERIMENTAL
    return false;
#else
    return s_page_active.load() && s_worker_enabled.load() && s_synced.load() &&
           !s_shutdown_unverified.load() && !s_link_blocked.load() &&
           GetState() == State::Connected && s_encrypted.load() && !s_storage_failed.load() &&
           !s_suspended.load() && (s_subscribed.load() & kTouch) != 0;
#endif
}
bool SendSwipeUp() { return Key(kTouch, 0); }
bool SendSwipePause() { return Key(kTouch, 1); }
bool SendSwipeDown() { return Key(kTouch, 2); }
bool SendMediaPrevious() { return Key(kConsumer, 0x00b6); }
bool SendMediaNext() { return Key(kConsumer, 0x00b5); }
bool SendMediaPlayPause() { return Key(kConsumer, 0x00cd); }
bool SendVolumeUp() { return Key(kConsumer, 0x00e9); }
bool SendVolumeDown() { return Key(kConsumer, 0x00ea); }
void CancelPendingKeys() {
    portENTER_CRITICAL(&s_queue_lock);
    ++s_key_generation;
    unsigned kept = 0;
    for (unsigned i = 0; i < s_queue_count; ++i) {
        const Command command = s_queue[(s_queue_read + i) % kQueueSize];
        if (command.kind != Kind::Key)
            s_queue[(s_queue_read + kept++) % kQueueSize] = command;
    }
    s_queue_count = kept;
    portEXIT_CRITICAL(&s_queue_lock);
}
bool Disconnect() {
    const uint32_t epoch = s_epoch.load();
    const uint16_t conn = s_connection.load();
    return conn != kNoConnection && epoch == s_epoch.load() &&
           Push(Kind::Disconnect, 0, 0, conn, epoch, s_page_generation.load());
}
bool ClearBondsSupported() {
#if ESP_IDF_VERSION_MAJOR == 6 && ESP_IDF_VERSION_MINOR == 1
    return true;
#else
    return false;
#endif
}
bool ClearBonds() {
    if (!ClearBondsSupported() || s_shutdown_unverified.load() || s_unavailable.load() ||
        s_storage_dirty.load())
        return false;
    ClearBondsResult previous = s_clear_result.load();
    do {
        if (previous == ClearBondsResult::Pending)
            return false;
    } while (!s_clear_result.compare_exchange_weak(previous, ClearBondsResult::Pending));
    if (Push(Kind::Clear, 0, 0, kNoConnection, 0, s_page_generation.load()))
        return true;
    s_clear_result.store(previous);
    return false;
}
ClearBondsResult GetClearBondsResult() { return s_clear_result.load(); }

}  // namespace StopwatchBleRemote

#else

namespace StopwatchBleRemote {
bool Activate() { return false; }
void Deactivate() {}
bool Start() { return false; }
bool BeginPairing() { return false; }
bool IsPairing() { return false; }
bool RepeatPairingRejected() { return false; }
void Stop() {}
State GetState() { return State::Stopped; }
Recovery GetRecovery() { return Recovery::RestartRequired; }
bool HasConnection() { return false; }
bool SendPptPrevious() { return false; }
bool SendPptNext() { return false; }
bool IsSwipeReady() { return false; }
bool SendSwipeUp() { return false; }
bool SendSwipePause() { return false; }
bool SendSwipeDown() { return false; }
bool SendMediaPrevious() { return false; }
bool SendMediaNext() { return false; }
bool SendMediaPlayPause() { return false; }
bool SendVolumeUp() { return false; }
bool SendVolumeDown() { return false; }
void CancelPendingKeys() {}
bool Disconnect() { return false; }
bool ClearBondsSupported() { return false; }
bool ClearBonds() { return false; }
ClearBondsResult GetClearBondsResult() { return ClearBondsResult::Idle; }
}  // namespace StopwatchBleRemote

#endif
