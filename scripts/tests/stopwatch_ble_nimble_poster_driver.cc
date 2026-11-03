#include "stopwatch_ble_nimble_poster.h"

#include <atomic>
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

// Test the actual adapter and HostPoster, with a task/NPL fake modeling the
// IDF queued bit, bounded put, callback serialization and early preemption.
// Every case is a separate process because production tasks live until reboot.
using namespace std::chrono_literals;
struct FakeTask {
    std::mutex mutex;
    std::condition_variable cv;
    unsigned notifications = 0;
};
thread_local FakeTask* current_task = nullptr;
thread_local bool on_host = false;
std::mutex mutex;
std::condition_variable cv;
ble_npl_eventq default_queue;
ble_npl_event* queued = nullptr;
bool hold_put_return = false;
bool put_entered = false;
bool hold_host_wake = false;
bool host_wake_entered = false;
unsigned put_count = 0;
unsigned initialized = 0;
std::vector<ble_npl_event*> history;
std::vector<int> executed;
bool hold_execute = false;
bool execute_entered = false;
bool fail_task_creation = false;
uint32_t task_stack_depth = 0;

TaskHandle_t xTaskCreateStatic(TaskFunction_t fn, const char*, uint32_t depth, void* arg,
                               UBaseType_t, StackType_t*, StaticTask_t*) {
    task_stack_depth = depth;
    if (fail_task_creation) {
        return nullptr;
    }
    auto* task = new FakeTask;
    std::thread([=] {
        current_task = task;
        fn(arg);
    }).detach();
    return task;
}
BaseType_t xTaskNotifyGive(TaskHandle_t task) {
    assert(task);
    {
        std::lock_guard<std::mutex> lock(task->mutex);
        ++task->notifications;
        task->cv.notify_all();
    }
    if (on_host) {
        std::unique_lock<std::mutex> lock(mutex);
        host_wake_entered = true;
        cv.notify_all();
        cv.wait(lock, [] { return !hold_host_wake; });
    }
    return 1;
}
uint32_t ulTaskNotifyTake(BaseType_t, uint32_t timeout) {
    assert(current_task && timeout == portMAX_DELAY);
    std::unique_lock<std::mutex> lock(current_task->mutex);
    current_task->cv.wait(lock, [] { return current_task->notifications != 0; });
    auto result = current_task->notifications;
    current_task->notifications = 0;
    return result;
}
void ble_npl_event_init(ble_npl_event* event, void (*fn)(ble_npl_event*), void* arg) {
    assert(!event->initialized);
    event->initialized = true;
    event->callback = fn;
    event->arg = arg;
    ++initialized;
}
void* ble_npl_event_get_arg(ble_npl_event* event) { return event->arg; }
ble_npl_eventq* nimble_port_get_dflt_eventq() { return &default_queue; }
void ble_npl_eventq_put(ble_npl_eventq* queue, ble_npl_event* event) {
    assert(queue == &default_queue && !on_host && current_task);
    std::unique_lock<std::mutex> lock(mutex);
    assert(event->initialized && !event->queued);
    event->queued = true;  // Real port sets queued before waiting for space.
    put_entered = true;
    cv.notify_all();
    cv.wait(lock, [] { return queued == nullptr; });
    queued = event;
    history.push_back(event);
    ++put_count;
    cv.notify_all();
    cv.wait(lock, [] { return !hold_put_return; });
}
ble_npl_event* Dequeue() {
    std::unique_lock<std::mutex> lock(mutex);
    cv.wait(lock, [] { return queued != nullptr; });
    auto* event = queued;
    queued = nullptr;
    assert(event->queued);
    event->queued = false;
    cv.notify_all();
    return event;
}
void Dispatch(ble_npl_event* event) {
    assert(!on_host);
    on_host = true;
    event->callback(event);
    on_host = false;
}
template <typename Predicate>
void Wait(Predicate predicate) {
    std::unique_lock<std::mutex> lock(mutex);
    assert(cv.wait_for(lock, 3s, predicate));
}
void Execute(void*, const int& value) {
    assert(on_host);
    std::unique_lock<std::mutex> lock(mutex);
    execute_entered = true;
    cv.notify_all();
    cv.wait(lock, [] { return !hold_execute; });
    executed.push_back(value);
    cv.notify_all();
}
using Component = stopwatch_ble::experimental::NimblePoster<int, 2, 4096>;
using Result = Component::SubmitResult;
Component* Create() {
    // Allocate one permanent-lifetime object per process and never delete it.
    auto* component = new Component(Execute, nullptr);
    assert(initialized == 2);
    assert(component->Start(1));
    assert(sizeof(StackType_t) == 1 && task_stack_depth == 4096);
    return component;
}
void TaskCreationFailure() {
    fail_task_creation = true;
    auto* component = new Component(Execute, nullptr);
    assert(initialized == 2);
    assert(!component->Start(1));
    assert(task_stack_depth == 4096);
    assert(component->TrySubmit(1) == Result::Stopped);
    assert(!component->Start(1));
    component->Stop();  // Safe after a task-create failure; no null notify.
    assert(component->TrySubmit(2) == Result::Stopped);
}
void WaitRetired(Component* component, Component::Sequence id) {
    auto deadline = std::chrono::steady_clock::now() + 3s;
    while (component->Observe().retired < id) {
        assert(std::chrono::steady_clock::now() < deadline);
        std::this_thread::yield();
    }
}
void ReleasePut() {
    std::lock_guard<std::mutex> lock(mutex);
    hold_put_return = false;
    cv.notify_all();
}
void CallbackBeforePutReturn() {
    auto* component = Create();
    {
        std::lock_guard<std::mutex> lock(mutex);
        hold_put_return = true;
    }
    Component::Sequence first = 0;
    Component::Sequence second = 0;
    assert(component->TrySubmit(1, first) == Result::Accepted && first == 1);
    Wait([] { return put_count == 1; });
    Dispatch(Dequeue());
    auto early = component->Observe();
    assert(early.accepted == first && early.callback_finished == first && early.put_returned == 0 &&
           early.retired == 0);
    assert(component->TrySubmit(2, second) == Result::Accepted && second == 2);
    {
        std::lock_guard<std::mutex> lock(mutex);
        assert(put_count == 1 && executed == std::vector<int>{1});
    }
    ReleasePut();
    Wait([] { return put_count == 2; });
    WaitRetired(component, first);
    assert(component->Observe().retired == first);
    Dispatch(Dequeue());
    WaitRetired(component, second);
    assert(component->Observe().retired == second);
    Wait([] { return executed.size() == 2; });
    assert((executed == std::vector<int>{1, 2}));
    component->Stop();
}
void ReturnBeforeCallbackAndWakeBoundary() {
    auto* component = Create();
    Component::Sequence id = 0;
    assert(component->TrySubmit(1, id) == Result::Accepted && id == 1);
    auto* event = Dequeue();
    {
        std::lock_guard<std::mutex> lock(mutex);
        hold_host_wake = true;
    }
    auto deadline = std::chrono::steady_clock::now() + 3s;
    while (component->Observe().put_returned != id) {
        assert(std::chrono::steady_clock::now() < deadline);
        std::this_thread::yield();
    }
    auto returned = component->Observe();
    assert(returned.put_returned == id && returned.callback_finished == 0 && returned.retired == 0);
    bool callback_returned = false;
    bool release_dispatcher = false;
    std::thread host([&] {
        Dispatch(event);
        std::unique_lock<std::mutex> lock(mutex);
        callback_returned = true;
        cv.notify_all();
        cv.wait(lock, [&] { return release_dispatcher; });
    });
    Wait([] { return host_wake_entered; });
    // The callback has published its old HostPoster completion, but its Wake
    // has not returned, so it has not performed its final shared access.
    assert(component->Observe().retired == 0);
    {
        std::lock_guard<std::mutex> lock(mutex);
        hold_host_wake = false;
        cv.notify_all();
    }
    Wait([&] { return callback_returned; });
    WaitRetired(component, id);
    assert(component->Observe().retired == id);
    // Retirement is observable while the serial dispatcher wrapper is still
    // active; it is not a dispatcher-return or event reclamation barrier.
    {
        std::lock_guard<std::mutex> lock(mutex);
        release_dispatcher = true;
        cv.notify_all();
    }
    host.join();
    component->Stop();
}
void FullAndStop() {
    auto* component = Create();
    ble_npl_event other{};
    other.queued = true;
    {
        std::lock_guard<std::mutex> lock(mutex);
        queued = &other;
    }
    Component::Sequence id = 99;
    assert(component->TrySubmit(1, id) == Result::Accepted && id == 1);
    Wait([] { return put_entered; });
    assert(component->TrySubmit(2, id) == Result::Accepted && id == 2);
    assert(component->TrySubmit(3, id) == Result::Accepted && id == 3);
    assert(component->TrySubmit(4, id) == Result::Full && id == 3);
    on_host = true;  // Stop from the serialized NimBLE host/reset callback.
    component->Stop();
    on_host = false;
    assert(!component->Start(1));  // Stop is permanent; no second poster task.
    assert(component->TrySubmit(5, id) == Result::Stopped && id == 3);
    auto stopped = component->Observe();
    assert(!stopped.accepting && stopped.accepted == 3 && stopped.retired == 0);
    assert(Dequeue() == &other);
    Wait([] { return put_count == 1; });
    Dispatch(Dequeue());
    WaitRetired(component, 1);
    stopped = component->Observe();
    assert(!stopped.accepting && stopped.accepted == 3 && stopped.retired == 1);
    // Callback is suppressed even though its put unblocked after Stop.
    {
        std::lock_guard<std::mutex> lock(mutex);
        assert(executed.empty() && put_count == 1);
    }
}
void ResetAfterClaim() {
    auto* component = Create();
    {
        std::lock_guard<std::mutex> lock(mutex);
        hold_execute = true;
    }
    assert(component->TrySubmit(1) == Result::Accepted);
    auto* event = Dequeue();
    std::thread host([&] { Dispatch(event); });
    Wait([] { return execute_entered; });
    assert(component->TrySubmit(2) == Result::Accepted);
    component->Stop();
    assert(component->TrySubmit(3) == Result::Stopped);
    {
        std::lock_guard<std::mutex> lock(mutex);
        hold_execute = false;
        cv.notify_all();
    }
    host.join();
    {
        std::lock_guard<std::mutex> lock(mutex);
        assert(executed == std::vector<int>{1});
    }
}
void LostCallback() {
    auto* component = Create();
    assert(component->TrySubmit(1) == Result::Accepted);
    Wait([] { return put_count == 1; });
    // The fake host never dequeues or invokes the event. The poster must not
    // reuse the event, while admission fills only the bounded mailbox.
    assert(component->TrySubmit(2) == Result::Accepted);
    assert(component->TrySubmit(3) == Result::Accepted);
    assert(component->TrySubmit(4) == Result::Full);
    auto before_stop = component->Observe();
    assert(before_stop.accepted == 3 && before_stop.retired == 0 && before_stop.accepting);
    component->Stop();  // The external host-loss monitor invokes this on reset.
    auto after_stop = component->Observe();
    assert(after_stop.accepted == 3 && after_stop.retired == 0 && !after_stop.accepting);
    assert(component->TrySubmit(5) == Result::Stopped);
    assert(!component->Start(1));
    std::lock_guard<std::mutex> lock(mutex);
    assert(put_count == 1 && queued == history[0] && executed.empty());
}
void LateCallbackAfterStop() {
    auto* component = Create();
    assert(component->TrySubmit(1) == Result::Accepted);
    Wait([] { return put_count == 1; });  // Put has queued the event.
    auto* event = Dequeue();              // Host is preempted before dispatch.
    component->Stop();
    assert(component->TrySubmit(2) == Result::Stopped);
    assert(component->Observe().retired == 0);
    Dispatch(event);  // Late callback after Stop must be suppressed.
    WaitRetired(component, 1);
    assert(component->Observe().retired == 1);
    std::lock_guard<std::mutex> lock(mutex);
    assert(executed.empty() && put_count == 1);
}
void PumpAndEventLifetime() {
    auto* component = Create();
    {
        std::lock_guard<std::mutex> lock(mutex);
        hold_host_wake = true;
    }
    assert(component->TrySubmit(1) == Result::Accepted);
    auto* first = Dequeue();
    std::thread host([&] { Dispatch(first); });
    Wait([] { return host_wake_entered; });
    assert(component->TrySubmit(2) == Result::Accepted);
    assert(component->TrySubmit(3) == Result::Accepted);
    Wait([] { return put_count == 2; });
    {
        std::lock_guard<std::mutex> lock(mutex);
        assert(history[0] != history[1]);
        assert(executed == std::vector<int>{1});
        hold_host_wake = false;
        cv.notify_all();
    }
    host.join();  // Serial dispatcher has completely returned from first.
    Dispatch(Dequeue());
    Wait([] { return put_count == 3; });
    {
        std::lock_guard<std::mutex> lock(mutex);
        assert(history[0] == history[2]);
    }
    Dispatch(Dequeue());
    Wait([] { return executed.size() == 3; });
    assert((executed == std::vector<int>{1, 2, 3}));
    component->Stop();
}
void SequenceExhaustion() {
    using Tiny = stopwatch_ble::experimental::NimblePoster<int, 2, 4096, uint8_t>;
    auto* component = new Tiny(Execute, nullptr);
    assert(component->Start(1));
    for (unsigned n = 1; n <= 255; ++n) {
        Tiny::Sequence id = 0;
        assert(component->TrySubmit(static_cast<int>(n), id) == Tiny::SubmitResult::Accepted);
        assert(id == n);
        Dispatch(Dequeue());
        auto deadline = std::chrono::steady_clock::now() + 3s;
        while (component->Observe().retired != n) {
            assert(std::chrono::steady_clock::now() < deadline);
            std::this_thread::yield();
        }
        auto observation = component->Observe();
        assert(observation.accepted == n && observation.retired == n);
    }
    Tiny::Sequence id = 42;
    assert(component->TrySubmit(256, id) == Tiny::SubmitResult::Exhausted && id == 42);
    auto observation = component->Observe();
    assert(observation.accepted == 255 && observation.retired == 255);
    component->Stop();
    assert(component->TrySubmit(257, id) == Tiny::SubmitResult::Stopped && id == 42);
}
int main(int argc, char** argv) {
    assert(argc == 2);
    if (!std::strcmp(argv[1], "early"))
        CallbackBeforePutReturn();
    else if (!std::strcmp(argv[1], "return-first"))
        ReturnBeforeCallbackAndWakeBoundary();
    else if (!std::strcmp(argv[1], "sequence-exhaustion"))
        SequenceExhaustion();
    else if (!std::strcmp(argv[1], "full-stop"))
        FullAndStop();
    else if (!std::strcmp(argv[1], "reset-claimed"))
        ResetAfterClaim();
    else if (!std::strcmp(argv[1], "create-failure"))
        TaskCreationFailure();
    else if (!std::strcmp(argv[1], "lost"))
        LostCallback();
    else if (!std::strcmp(argv[1], "late"))
        LateCallbackAfterStop();
    else if (!std::strcmp(argv[1], "pump"))
        PumpAndEventLifetime();
    else
        return 2;
    // Detached permanent task is intentionally not torn down. Avoid static
    // mutex destruction racing it as the test process exits.
    std::_Exit(0);
}
