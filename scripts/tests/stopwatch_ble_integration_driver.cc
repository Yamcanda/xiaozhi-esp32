// NON-SHIPPING test-only composition. This includes the real backend translation
// unit and the actual experimental NimBLE poster, but adds no backend hook.
// The owner below illustrates the missing integration; it is not firmware code.
#include "stopwatch_ble_integration_stubs.h"
#include "stopwatch_ble_nimble_poster.h"
#include "stopwatch_ble_remote.cc"

#include <atomic>
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <new>
#include <thread>

using namespace std::chrono_literals;

namespace runtime {
struct Task {
    std::mutex mutex;
    std::condition_variable cv;
    unsigned notifications = 0;
    unsigned wait_entries = 0;
};
thread_local Task* task = nullptr;
thread_local bool host = false;
std::mutex mutex;
std::condition_variable cv;
ble_npl_eventq queue;
ble_npl_event* queued = nullptr;
bool host_started = false;
bool blocked_put = false;
bool hold_put_return = false;
bool hold_host_wake = false;
bool host_wake_entered = false;
unsigned puts = 0;
unsigned initialized = 0;
unsigned deinits = 0;
Task* poster_task = nullptr;

void launch(void (*fn)(void*), void* arg, Task* t) {
    std::thread([=] {
        task = t;
        fn(arg);
    }).detach();
}
template <typename Predicate>
void wait(Predicate predicate) {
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
void dispatch(ble_npl_event* event) {
    assert(!host);
    host = true;
    event->callback(event);
    host = false;
}
}  // namespace runtime

TaskHandle_t xTaskCreateStatic(void (*fn)(void*), const char* name, unsigned, void* arg, int,
                               StackType_t*, StaticTask_t*) {
    auto* t = new runtime::Task;
    if (!std::strcmp(name, "ble_poster"))
        runtime::poster_task = t;
    runtime::launch(fn, arg, t);
    return t;
}
int xTaskCreate(void (*fn)(void*), const char*, unsigned, void* arg, int, TaskHandle_t* out) {
    auto* t = new runtime::Task;
    *out = t;
    runtime::launch(fn, arg, t);
    return pdPASS;
}
void xTaskNotifyGive(TaskHandle_t handle) {
    auto* t = static_cast<runtime::Task*>(handle);
    assert(t);
    {
        std::lock_guard<std::mutex> lock(t->mutex);
        ++t->notifications;
        t->cv.notify_all();
    }
    if (runtime::host) {
        std::unique_lock<std::mutex> lock(runtime::mutex);
        runtime::host_wake_entered = true;
        runtime::cv.notify_all();
        runtime::cv.wait(lock, [] { return !runtime::hold_host_wake; });
    }
}
uint32_t ulTaskNotifyTake(int, int timeout) {
    auto* t = runtime::task;
    assert(t);
    std::unique_lock<std::mutex> lock(t->mutex);
    if (timeout == -1) {
        ++t->wait_entries;
        t->cv.notify_all();
        t->cv.wait(lock, [=] { return t->notifications != 0; });
    } else {
        t->cv.wait_for(lock, std::chrono::milliseconds(timeout),
                       [=] { return t->notifications != 0; });
    }
    const unsigned result = t->notifications;
    t->notifications = 0;
    return result;
}
void nimble_port_run() {
    std::unique_lock<std::mutex> lock(runtime::mutex);
    runtime::host_started = true;
    runtime::cv.notify_all();
    // The test dispatches events explicitly. The actual backend host task still
    // calls nimble_port_run; this fake never returns, just like a running host.
    runtime::cv.wait(lock, [] { return false; });
}
void nimble_port_deinit() { ++runtime::deinits; }
void ble_npl_event_init(ble_npl_event* event, void (*callback)(ble_npl_event*), void* arg) {
    assert(fake::init_count == 1 && runtime::host_started);
    assert(!event->initialized);
    event->initialized = true;
    event->callback = callback;
    event->arg = arg;
    ++runtime::initialized;
}
void* ble_npl_event_get_arg(ble_npl_event* event) { return event->arg; }
ble_npl_eventq* nimble_port_get_dflt_eventq() { return &runtime::queue; }
void ble_npl_eventq_put(ble_npl_eventq* queue, ble_npl_event* event) {
    assert(queue == &runtime::queue && runtime::task && !runtime::host);
    std::unique_lock<std::mutex> lock(runtime::mutex);
    assert(event->initialized && !event->queued);
    event->queued = true;
    runtime::blocked_put = true;
    runtime::cv.notify_all();
    runtime::cv.wait(lock, [] { return runtime::queued == nullptr; });
    runtime::queued = event;
    ++runtime::puts;
    runtime::cv.notify_all();
    runtime::cv.wait(lock, [] { return !runtime::hold_put_return; });
}

namespace {
using Poster = stopwatch_ble::experimental::NimblePoster<unsigned, 2, 4096>;
using Result = Poster::SubmitResult;
// The test process never destroys these objects. This is not evidence of ESP
// internal-RAM placement; the host fake cannot check target memory capabilities.
alignas(Poster) unsigned char poster_storage[sizeof(Poster)];
std::atomic<unsigned> completed{0};
void heartbeat(void*, const unsigned& sequence) {
    assert(runtime::host);
    completed.store(sequence);
}

// Test owner runs on an independent caller, never the task blocked in NPL put.
// Polls use a manually supplied clock and manually launched thread; they prove
// no scheduling deadline. Stop/reset are manually composed, not backend hooks.
// An untimestamped retirement observed at or after the deadline is ambiguous,
// so a delayed poll conservatively fails closed even if retirement occurred
// earlier. This is an illustration, not a production watchdog.
struct TestOwner {
    Poster* poster = nullptr;
    Poster::Sequence pending = 0;
    unsigned next = 1;
    int64_t deadline = 0;
    bool terminal = false;
    void create() {
        poster = new (poster_storage) Poster(heartbeat, nullptr);
        assert(runtime::initialized == 2);
        assert(poster->Start(1));
    }
    bool submit(int64_t now) {
        if (terminal || pending != 0)
            return false;
        const unsigned sequence = next++;
        Poster::Sequence id = 0;
        if (poster->TrySubmit(sequence, id) != Result::Accepted)
            return false;
        pending = id;
        deadline = now + 100;
        return true;
    }
    // A retirement snapshot is not timestamped. Check the deadline first:
    // a delayed poll cannot prove when the watermark actually advanced.
    void poll(int64_t now) {
        if (terminal || !pending)
            return;
        if (now >= deadline)
            stop();
        else if (poster->Observe().retired >= pending)
            pending = 0;
    }
    void stop() {
        terminal = true;
        poster->Stop();
        StopwatchBleRemote::Stop();
    }
    void reset() {
        terminal = true;
        poster->Stop();
        StopwatchBleRemote::OnReset(1);
    }
};

void start_backend(TestOwner& owner) {
    assert(StopwatchBleRemote::Start());
    runtime::wait([] { return runtime::host_started; });
    // The simulated sync callback is invoked only after host startup.
    assert(ble_hs_cfg.sync_cb);
    ble_hs_cfg.sync_cb();
    owner.create();
    assert(runtime::deinits == 0);
}
void independent_poll(TestOwner& owner, int64_t now) {
    std::thread watchdog([&] { owner.poll(now); });
    watchdog.join();
}
void await_retired(Poster& poster, Poster::Sequence id) {
    const auto deadline = std::chrono::steady_clock::now() + 3s;
    while (poster.Observe().retired < id) {
        assert(std::chrono::steady_clock::now() < deadline);
        std::this_thread::yield();
    }
}
void install_foreign_event(ble_npl_event& event) {
    std::lock_guard<std::mutex> lock(runtime::mutex);
    event.queued = true;
    runtime::queued = &event;
}
unsigned poster_waits() {
    auto* task = runtime::poster_task;
    assert(task);
    std::lock_guard<std::mutex> lock(task->mutex);
    return task->wait_entries;
}
void wait_for_poster_wait_after(unsigned count) {
    auto* task = runtime::poster_task;
    std::unique_lock<std::mutex> lock(task->mutex);
    assert(task->cv.wait_for(lock, 3s, [=] { return task->wait_entries > count; }));
}
void assert_queue_empty_after_drain(unsigned prior_waits) {
    // Returning to the outer notification wait after release proves the poster
    // processed its completion and rechecked the closed mailbox in this fake.
    wait_for_poster_wait_after(prior_waits);
    std::lock_guard<std::mutex> lock(runtime::mutex);
    assert(runtime::queued == nullptr && runtime::puts == 1);
}
void blocked_stop(bool reset) {
    TestOwner owner;
    start_backend(owner);
    ble_npl_event foreign{};
    install_foreign_event(foreign);
    assert(owner.submit(0));
    runtime::wait([] { return runtime::blocked_put; });
    assert(owner.poster->TrySubmit(42) == Result::Accepted);
    assert(owner.poster->TrySubmit(43) == Result::Accepted);
    assert(owner.poster->TrySubmit(44) == Result::Full);
    if (reset)
        owner.reset();
    else
        owner.stop();
    assert(owner.terminal && owner.poster->TrySubmit(45) == Result::Stopped);
    if (reset) {
        assert(StopwatchBleRemote::GetState() == StopwatchBleRemote::State::Error);
        assert(StopwatchBleRemote::GetRecovery() == StopwatchBleRemote::Recovery::RestartRequired);
    } else {
        assert(!StopwatchBleRemote::s_page_active.load());
        assert(!StopwatchBleRemote::BeginPairing());
        assert(!StopwatchBleRemote::SendPptNext());
    }
    const unsigned waits = poster_waits();
    assert(runtime::dequeue() == &foreign);
    runtime::wait([] { return runtime::puts == 1; });
    runtime::dispatch(runtime::dequeue());
    assert_queue_empty_after_drain(waits);
    const auto progress = owner.poster->Observe();
    assert(progress.accepted == 3 && progress.retired == 1 && !progress.accepting);
    assert(completed.load() == 0);
    assert(runtime::deinits == 0);
}
void blocked_deadline() {
    TestOwner owner;
    start_backend(owner);
    ble_npl_event foreign{};
    install_foreign_event(foreign);
    assert(owner.submit(0));
    runtime::wait([] { return runtime::blocked_put; });
    independent_poll(owner, 99);
    assert(!owner.terminal);
    independent_poll(owner, 100);
    assert(owner.terminal && owner.poster->TrySubmit(9) == Result::Stopped);
    assert(!StopwatchBleRemote::s_page_active.load());
    const unsigned waits = poster_waits();
    assert(runtime::dequeue() == &foreign);
    runtime::wait([] { return runtime::puts == 1; });
    runtime::dispatch(runtime::dequeue());
    assert_queue_empty_after_drain(waits);
    assert(completed.load() == 0 && runtime::deinits == 0);
}
void early_callback_then_stalled_put() {
    TestOwner owner;
    start_backend(owner);
    {
        std::lock_guard<std::mutex> lock(runtime::mutex);
        runtime::hold_put_return = true;
    }
    assert(owner.submit(0));
    runtime::wait([] { return runtime::puts == 1; });
    runtime::dispatch(runtime::dequeue());
    assert(completed.load() == 1);
    const auto early = owner.poster->Observe();
    assert(early.callback_finished == 1 && early.put_returned == 0 && early.retired == 0);
    independent_poll(owner, 1);
    assert(!owner.terminal && owner.pending == 1);
    // No subsequent request: callback completion alone cannot conceal a put
    // which never returns. The conservative one-shot deadline still fires.
    independent_poll(owner, 99);
    assert(!owner.terminal);
    independent_poll(owner, 100);
    assert(owner.terminal && owner.poster->TrySubmit(3) == Result::Stopped);
    const unsigned waits = poster_waits();
    {
        std::lock_guard<std::mutex> lock(runtime::mutex);
        assert(runtime::puts == 1);
        runtime::hold_put_return = false;
        runtime::cv.notify_all();
    }
    assert_queue_empty_after_drain(waits);
    assert(completed.load() == 1 && runtime::deinits == 0);
}
void lost_callback() {
    TestOwner owner;
    start_backend(owner);
    assert(owner.submit(0));
    runtime::wait([] { return runtime::puts == 1; });
    auto* event = runtime::dequeue();  // dispatch is stalled after dequeue
    independent_poll(owner, 100);
    assert(owner.terminal && owner.poster->TrySubmit(9) == Result::Stopped);
    const unsigned waits = poster_waits();
    runtime::dispatch(event);
    assert_queue_empty_after_drain(waits);
    assert(completed.load() == 0 && runtime::deinits == 0);
}
void normal_retirement() {
    TestOwner owner;
    start_backend(owner);
    assert(owner.submit(0));
    runtime::dispatch(runtime::dequeue());
    await_retired(*owner.poster, owner.pending);
    independent_poll(owner, 99);
    assert(!owner.terminal && owner.pending == 0 && completed.load() == 1);
    assert(owner.submit(100));
    assert(owner.pending == 2);
    owner.stop();
}
void delayed_poll_after_early_retirement() {
    TestOwner owner;
    start_backend(owner);
    assert(owner.submit(0));
    runtime::dispatch(runtime::dequeue());
    await_retired(*owner.poster, owner.pending);
    // Simulated retirement precedes the deadline, but no timestamp is recorded.
    independent_poll(owner, 101);
    assert(owner.terminal && owner.pending == 1);
}
void delayed_final_callback_hook() {
    TestOwner owner;
    start_backend(owner);
    {
        std::lock_guard<std::mutex> lock(runtime::mutex);
        runtime::hold_host_wake = true;
    }
    assert(owner.submit(0));
    auto* event = runtime::dequeue();
    std::thread host([=] { runtime::dispatch(event); });
    runtime::wait([] { return runtime::host_wake_entered; });
    assert(completed.load() == 1);
    auto before = owner.poster->Observe();
    assert(before.callback_finished == 0 && before.retired == 0);
    independent_poll(owner, 99);
    assert(!owner.terminal && owner.pending == 1);
    independent_poll(owner, 100);
    assert(owner.terminal);
    {
        std::lock_guard<std::mutex> lock(runtime::mutex);
        runtime::hold_host_wake = false;
        runtime::cv.notify_all();
    }
    host.join();
    await_retired(*owner.poster, 1);
    assert(owner.poster->TrySubmit(2) == Result::Stopped);
}
void backend_stop_without_poster_hook() {
    TestOwner owner;
    start_backend(owner);
    assert(owner.submit(0));
    auto* event = runtime::dequeue();
    // The actual backend does not own the poster. Calling its Stop directly
    // gates its page, but does not suppress an unclaimed poster callback.
    StopwatchBleRemote::Stop();
    assert(!StopwatchBleRemote::s_page_active.load());
    runtime::dispatch(event);
    await_retired(*owner.poster, owner.pending);
    assert(completed.load() == 1 && owner.poster->Observe().accepting);
    owner.stop();
}
void callback_after_deadline_before_poll() {
    TestOwner owner;
    start_backend(owner);
    assert(owner.submit(0));
    runtime::wait([] { return runtime::puts == 1; });
    auto* event = runtime::dequeue();
    // The fake clock has passed the deadline, but no poll has yet run. The
    // real callback can execute because no hook has closed the poster gate.
    runtime::dispatch(event);
    assert(completed.load() == 1);
    await_retired(*owner.poster, owner.pending);
    independent_poll(owner, 101);
    assert(owner.terminal && owner.poster->TrySubmit(2) == Result::Stopped);
    assert(!StopwatchBleRemote::s_page_active.load());
}
}  // namespace

int main(int argc, char** argv) {
    assert(argc == 2);
    if (!std::strcmp(argv[1], "blocked-stop"))
        blocked_stop(false);
    else if (!std::strcmp(argv[1], "blocked-reset"))
        blocked_stop(true);
    else if (!std::strcmp(argv[1], "blocked-deadline"))
        blocked_deadline();
    else if (!std::strcmp(argv[1], "early-deadline"))
        early_callback_then_stalled_put();
    else if (!std::strcmp(argv[1], "lost-callback"))
        lost_callback();
    else if (!std::strcmp(argv[1], "callback-after-deadline"))
        callback_after_deadline_before_poll();
    else if (!std::strcmp(argv[1], "normal-retirement"))
        normal_retirement();
    else if (!std::strcmp(argv[1], "delayed-poll"))
        delayed_poll_after_early_retirement();
    else if (!std::strcmp(argv[1], "delayed-final-hook"))
        delayed_final_callback_hook();
    else if (!std::strcmp(argv[1], "backend-stop-gap"))
        backend_stop_without_poster_hook();
    else
        return 2;
    // Permanent fake tasks are intentionally not torn down or destructed.
    std::_Exit(0);
}
