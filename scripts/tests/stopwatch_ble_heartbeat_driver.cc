// Exercise the actual opt-in backend with a controlled fake NPL and scheduler.
// The monitor is stepped explicitly; this proves no real scheduling deadline.
#define CONFIG_STOPWATCH_BLE_HOST_OBSERVER_EXPERIMENTAL 1
#define STOPWATCH_BLE_EXTERNAL_NPL_FAKE 1
#ifndef STOPWATCH_BLE_TEST_NO_RESERVATION
#define STOPWATCH_BLE_TEST_RESERVED_NPL_EVENTS 1
#endif
#define DRAM_ATTR
#include "stopwatch_ble_integration_stubs.h"
#include "stopwatch_ble_remote.cc"

#include <cassert>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>

using namespace StopwatchBleRemote;
using namespace std::chrono_literals;
namespace runtime {
struct Task {
    std::mutex mutex;
    std::condition_variable cv;
    unsigned notifications = 0;
};
thread_local Task* task = nullptr;
std::mutex mutex;
std::condition_variable cv;
ble_npl_eventq queue;
ble_npl_event* queued = nullptr;
bool hold_put = false;
bool put_entered = false;
bool fail_poster = false;
bool fail_monitor = false;
unsigned initialized = 0;
unsigned deinits = 0;
void (*monitor_fn)(void*) = nullptr;
void* monitor_arg = nullptr;

template <typename F>
void wait(F predicate) {
    std::unique_lock<std::mutex> lock(mutex);
    assert(cv.wait_for(lock, 3s, predicate));
}
ble_npl_event* dequeue() {
    std::unique_lock<std::mutex> lock(mutex);
    assert(cv.wait_for(lock, 3s, [] { return queued != nullptr; }));
    auto* event = queued;
    queued = nullptr;
    event->queued = false;
    cv.notify_all();
    return event;
}
void dispatch(ble_npl_event* event) { event->callback(event); }
}  // namespace runtime

TaskHandle_t xTaskCreateStatic(void (*fn)(void*), const char* name, unsigned, void* arg, int,
                               StackType_t*, StaticTask_t*) {
    if (!std::strcmp(name, "ble_monitor")) {
        runtime::monitor_fn = fn;
        runtime::monitor_arg = arg;
        return runtime::fail_monitor ? nullptr : reinterpret_cast<TaskHandle_t>(3);
    }
    if (!std::strcmp(name, "ble_remote"))
        return reinterpret_cast<TaskHandle_t>(1);
    assert(!std::strcmp(name, "ble_poster"));
    if (runtime::fail_poster)
        return nullptr;
    auto* task = new runtime::Task;
    std::thread([=] {
        runtime::task = task;
        fn(arg);
    }).detach();
    return task;
}
int xTaskCreate(void (*)(void*), const char*, unsigned, void*, int, TaskHandle_t* out) {
    if (fake::host_task_failure)
        return 0;
    *out = reinterpret_cast<TaskHandle_t>(2);
    return pdPASS;
}
void xTaskNotifyGive(TaskHandle_t handle) {
    if (handle == reinterpret_cast<TaskHandle_t>(1))
        return;
    auto* task = static_cast<runtime::Task*>(handle);
    assert(task);
    std::lock_guard<std::mutex> lock(task->mutex);
    ++task->notifications;
    task->cv.notify_all();
}
uint32_t ulTaskNotifyTake(int, int timeout) {
    assert(runtime::task && timeout == -1);
    auto* task = runtime::task;
    std::unique_lock<std::mutex> lock(task->mutex);
    task->cv.wait(lock, [=] { return task->notifications != 0; });
    auto result = task->notifications;
    task->notifications = 0;
    return result;
}
void nimble_port_run() {}
void nimble_port_deinit() { ++runtime::deinits; }
void ble_npl_event_init(ble_npl_event* event, void (*callback)(ble_npl_event*), void* arg) {
    assert(fake::init_count == 1 && !event->initialized);
    event->initialized = true;
    event->callback = callback;
    event->arg = arg;
    ++runtime::initialized;
}
void* ble_npl_event_get_arg(ble_npl_event* event) { return event->arg; }
ble_npl_eventq* nimble_port_get_dflt_eventq() { return &runtime::queue; }
void ble_npl_eventq_put(ble_npl_eventq* queue, ble_npl_event* event) {
    assert(queue == &runtime::queue && runtime::task);
    std::unique_lock<std::mutex> lock(runtime::mutex);
    assert(!event->queued);
    event->queued = true;
    runtime::put_entered = true;
    runtime::cv.notify_all();
    runtime::cv.wait(lock, [] { return runtime::queued == nullptr; });
    runtime::queued = event;
    runtime::cv.notify_all();
    runtime::cv.wait(lock, [] { return !runtime::hold_put; });
}

namespace {
void poll(int64_t now) { HeartbeatPoll(*s_heartbeat_poster, s_heartbeat_monitor, now); }
void init() {
    s_worker.store(reinterpret_cast<TaskHandle_t>(1));
    s_worker_enabled.store(true);
    assert(InitBle());
    assert(runtime::initialized == 2 && runtime::deinits == 0);
    assert(runtime::monitor_fn && runtime::monitor_arg == s_heartbeat_poster);
    OnSync();
    assert(s_synced && !HeartbeatIsTerminal());
}
void await_retired(uint64_t id) {
    const auto deadline = std::chrono::steady_clock::now() + 3s;
    while (s_heartbeat_poster->Observe().retired < id) {
        assert(std::chrono::steady_clock::now() < deadline);
        std::this_thread::yield();
    }
}
void assert_terminal() {
    assert(HeartbeatIsTerminal() && GetRecovery() == Recovery::RestartRequired);
    assert(!s_heartbeat_poster->Observe().accepting);
    assert(!SendPptNext() && !SendVolumeUp() && fake::notifications.empty());
    OnSync();
    assert(HeartbeatIsTerminal() && !s_heartbeat_poster->Observe().accepting);
    assert(!Activate());
}
void success() {
    init();
    const auto now = fake::now_us;
    poll(now);
    assert(s_heartbeat_monitor.pending == 1);
    runtime::dispatch(runtime::dequeue());
    await_retired(1);
    poll(now + 100000);
    assert(!HeartbeatIsTerminal() && s_heartbeat_monitor.pending == 0);
    Deactivate();
    assert(!HeartbeatIsTerminal());
    poll(now + 1100000);
    assert(s_heartbeat_monitor.pending == 2);
    runtime::dispatch(runtime::dequeue());
    await_retired(2);
    poll(now + 1200000);
    assert(!HeartbeatIsTerminal());
    Stop();
    assert_terminal();
}
void blocked_put() {
    init();
    ble_npl_event foreign{};
    {
        std::lock_guard<std::mutex> lock(runtime::mutex);
        foreign.queued = true;
        runtime::queued = &foreign;
    }
    const auto now = fake::now_us;
    poll(now);
    runtime::wait([] { return runtime::put_entered; });
    assert(s_heartbeat_poster->Observe().retired == 0);
    Deactivate();
    poll(now + kHeartbeatDeadlineUs);
    assert_terminal();
    assert(runtime::dequeue() == &foreign);
    runtime::dispatch(runtime::dequeue());
    await_retired(1);
    assert_terminal();
}
void early_callback() {
    init();
    {
        std::lock_guard<std::mutex> lock(runtime::mutex);
        runtime::hold_put = true;
    }
    const auto now = fake::now_us;
    poll(now);
    runtime::dispatch(runtime::dequeue());
    auto obs = s_heartbeat_poster->Observe();
    assert(obs.callback_finished == 1 && obs.put_returned == 0 && obs.retired == 0);
    poll(now + kHeartbeatDeadlineUs);
    assert_terminal();
    {
        std::lock_guard<std::mutex> lock(runtime::mutex);
        runtime::hold_put = false;
        runtime::cv.notify_all();
    }
    await_retired(1);
    assert_terminal();
}
void lost_host() {
    init();
    const auto now = fake::now_us;
    poll(now);
    runtime::wait([] { return runtime::queued != nullptr; });
    poll(now + kHeartbeatDeadlineUs - 1);
    assert(!HeartbeatIsTerminal());
    poll(now + kHeartbeatDeadlineUs);
    assert(GetState() == State::Error);
    assert_terminal();
    runtime::dispatch(runtime::dequeue());
    await_retired(1);
    assert_terminal();
}
void reset() {
    init();
    poll(fake::now_us);
    runtime::wait([] { return runtime::queued != nullptr; });
    OnReset(7);
    assert_terminal();
    runtime::dispatch(runtime::dequeue());
    await_retired(1);
    assert_terminal();
}
void stop_during_start() {
    s_worker.store(reinterpret_cast<TaskHandle_t>(1));
    Stop();
    assert(!InitBle());
    assert(runtime::initialized == 0 && runtime::deinits == 0);
    assert(GetRecovery() == Recovery::RestartRequired);
}
void failure(const char* which) {
    runtime::fail_poster = !std::strcmp(which, "poster-failure");
    runtime::fail_monitor = !std::strcmp(which, "monitor-failure");
    fake::host_task_failure = !std::strcmp(which, "host-failure");
    s_worker.store(reinterpret_cast<TaskHandle_t>(1));
    assert(!InitBle());
    assert(runtime::initialized == 2 && runtime::deinits == 0);
    assert(HeartbeatIsTerminal() && GetRecovery() == Recovery::RestartRequired);
    if (!runtime::fail_poster)
        assert(!s_heartbeat_poster->Observe().accepting);
}
void unreserved() {
    s_worker.store(reinterpret_cast<TaskHandle_t>(1));
    assert(!InitBle());
    assert(runtime::initialized == 0 && runtime::deinits == 0 && fake::init_count == 0);
    assert(!runtime::monitor_fn && !s_heartbeat_poster);
    assert(!ble_hs_cfg.sync_cb && !ble_hs_cfg.reset_cb);
    assert(HeartbeatIsTerminal() && GetRecovery() == Recovery::RestartRequired);
    assert(!SendPptNext() && !Activate());
}
void unsynced() {
    s_worker.store(reinterpret_cast<TaskHandle_t>(1));
    assert(InitBle());
    auto now = fake::now_us;
    poll(now + kHeartbeatDeadlineUs);
    assert_terminal();
}
}  // namespace
int main(int argc, char** argv) {
    assert(argc == 2);
    if (!std::strcmp(argv[1], "success"))
        success();
    else if (!std::strcmp(argv[1], "blocked"))
        blocked_put();
    else if (!std::strcmp(argv[1], "early"))
        early_callback();
    else if (!std::strcmp(argv[1], "lost"))
        lost_host();
    else if (!std::strcmp(argv[1], "reset"))
        reset();
    else if (!std::strcmp(argv[1], "stop-start"))
        stop_during_start();
    else if (!std::strcmp(argv[1], "unreserved"))
        unreserved();
    else if (!std::strcmp(argv[1], "unsynced"))
        unsynced();
    else
        failure(argv[1]);
    std::_Exit(0);  // Permanent fake task and static mutexes intentionally survive.
}
