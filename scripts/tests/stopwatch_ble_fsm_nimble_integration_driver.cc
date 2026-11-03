#include "stopwatch_ble_hid_fsm.h"
#include "stopwatch_ble_nimble_poster.h"

#include <cassert>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <thread>
#include <vector>

// NON-SHIPPING composition test: this harness is not the stopwatch backend.
// Fake serialized host events, time, and ordered Notify results provide no
// controller, radio, delivery, physical-link, or shutdown barrier guarantee.
using namespace stopwatch_ble;
using namespace std::chrono_literals;

struct FakeTask {
    std::mutex mutex;
    std::condition_variable cv;
    unsigned notifications = 0;
};
thread_local FakeTask* current_task = nullptr;
thread_local bool on_host = false;
std::mutex queue_mutex;
std::condition_variable queue_cv;
ble_npl_eventq queue;
ble_npl_event* queued = nullptr;
bool put_entered = false;

TaskHandle_t xTaskCreateStatic(TaskFunction_t fn, const char*, uint32_t, void* arg, UBaseType_t,
                               StackType_t*, StaticTask_t*) {
    auto* task = new FakeTask;
    std::thread([=] {
        current_task = task;
        fn(arg);
    }).detach();
    return task;
}
BaseType_t xTaskNotifyGive(TaskHandle_t task) {
    std::lock_guard<std::mutex> lock(task->mutex);
    ++task->notifications;
    task->cv.notify_all();
    return 1;
}
uint32_t ulTaskNotifyTake(BaseType_t, uint32_t timeout) {
    assert(current_task && timeout == portMAX_DELAY);
    std::unique_lock<std::mutex> lock(current_task->mutex);
    current_task->cv.wait(lock, [] { return current_task->notifications != 0; });
    const auto result = current_task->notifications;
    current_task->notifications = 0;
    return result;
}
void ble_npl_event_init(ble_npl_event* event, void (*callback)(ble_npl_event*), void* arg) {
    assert(!event->initialized);
    event->initialized = true;
    event->callback = callback;
    event->arg = arg;
}
void* ble_npl_event_get_arg(ble_npl_event* event) { return event->arg; }
ble_npl_eventq* nimble_port_get_dflt_eventq() { return &queue; }
void ble_npl_eventq_put(ble_npl_eventq* q, ble_npl_event* event) {
    assert(q == &queue && current_task && !on_host);
    std::unique_lock<std::mutex> lock(queue_mutex);
    assert(event->initialized && !event->queued);
    event->queued = true;  // NPL marks the event before a bounded queue put waits.
    put_entered = true;
    queue_cv.notify_all();
    queue_cv.wait(lock, [] { return queued == nullptr; });
    queued = event;
    queue_cv.notify_all();
}
template <typename Predicate>
void WaitQueue(Predicate predicate) {
    std::unique_lock<std::mutex> lock(queue_mutex);
    assert(queue_cv.wait_for(lock, 3s, predicate));
}
ble_npl_event* Dequeue() {
    std::unique_lock<std::mutex> lock(queue_mutex);
    assert(queue_cv.wait_for(lock, 3s, [] { return queued != nullptr; }));
    auto* event = queued;
    queued = nullptr;
    assert(event->queued);
    event->queued = false;
    queue_cv.notify_all();
    return event;
}
void Dispatch(ble_npl_event* event) {
    assert(!on_host && event->callback);
    on_host = true;
    event->callback(event);
    on_host = false;
}

constexpr HidLink kLink{7, 1};
constexpr HidLink kNext{7, 2};  // Deliberately reuse the physical handle.
struct Clock {
    uint64_t now = 0;
    uint64_t NowMs() const {
        assert(on_host);
        return now;
    }
};
struct Adapter;
using Machine = HidPressRelease<Adapter, Clock>;
struct Notification {
    HidLink link;
    HidReport report;
    uint16_t code;
    bool pressed;
    uint64_t at;
};
struct Adapter {
    Clock* clock = nullptr;
    Machine* machine = nullptr;
    Machine::Token token{};
    std::deque<HidNotifyResult> results;
    std::vector<Notification> notifications;
    std::vector<HidLink> disconnects;
    bool replace_during_press = false;
    bool reentered_busy = false;
    HidNotifyResult Notify(HidLink link, HidReport report, uint16_t code, bool pressed) {
        assert(on_host);
        notifications.push_back({link, report, code, pressed, clock->now});
        if (pressed && replace_during_press) {
            replace_during_press = false;
            reentered_busy = machine->Submit(token, report, code) == Machine::SubmitResult::Busy;
            machine->Poll();  // Suppressed during adapter reentry.
            machine->Disconnected(link);
            assert(machine->Connected(kNext));
            machine->SetReady(kNext, 3);
        }
        auto result = HidNotifyResult::Accepted;
        if (!results.empty()) {
            result = results.front();
            results.pop_front();
        }
        return result;
    }
    void Disconnect(HidLink link) {
        assert(on_host);
        disconnects.push_back(link);
    }
};
enum class Kind { Init, Capture, Submit, Poll, Deactivate, Activate, Disconnect, Connect, Stop };
struct Command {
    Kind kind = Kind::Init;
    uint64_t now = 0;
    HidLink link{};
    Machine::Token token{};
};
using Poster = experimental::NimblePoster<Command, 2, 4096>;
struct Fixture {
    Clock clock;
    Adapter adapter;
    Machine fsm{adapter, clock};
    Poster poster{Execute, this};
    Machine::Token token{};
    Machine::SubmitResult result = Machine::SubmitResult::Rejected;
    unsigned executions = 0;

    Fixture() {
        adapter.clock = &clock;
        adapter.machine = &fsm;
        assert(poster.Start(1));
    }
    static void Execute(void* context, const Command& command) {
        assert(on_host);
        auto& f = *static_cast<Fixture*>(context);
        ++f.executions;
        assert(command.now >= f.clock.now);
        f.clock.now = command.now;
        switch (command.kind) {
            case Kind::Init:
                assert(f.fsm.Activate() && f.fsm.Connected(kLink));
                f.fsm.SetReady(kLink, 3);
                break;
            case Kind::Capture:
                assert(f.fsm.Capture(f.token));
                break;
            case Kind::Submit:
                f.result = f.fsm.Submit(command.token, HidReport::Keyboard, 0x4f);
                break;
            case Kind::Poll:
                f.fsm.Poll();
                break;
            case Kind::Deactivate:
                f.fsm.Deactivate();
                break;
            case Kind::Activate:
                assert(f.fsm.Activate());
                break;
            case Kind::Disconnect:
                f.fsm.Disconnected(command.link);
                break;
            case Kind::Connect:
                assert(f.fsm.Connected(command.link));
                f.fsm.SetReady(command.link, 3);
                break;
            case Kind::Stop:
                f.fsm.Stop();
                f.fsm.Poll();  // Stop's disconnect request remains a host operation.
                break;
        }
    }
    void WaitRetired(Poster::Sequence id) {
        const auto deadline = std::chrono::steady_clock::now() + 3s;
        while (poster.Observe().retired < id) {
            assert(std::chrono::steady_clock::now() < deadline);
            std::this_thread::yield();
        }
    }
    Poster::Sequence Enqueue(Command command) {
        Poster::Sequence id = 0;
        assert(poster.TrySubmit(command, id) == Poster::SubmitResult::Accepted);
        return id;
    }
    void Run(Command command) {
        const auto id = Enqueue(command);
        Dispatch(Dequeue());
        WaitRetired(id);  // Not a dispatcher-return or controller barrier.
    }
    void Init() {
        Run({Kind::Init});
        Run({Kind::Capture});
    }
    void Submit(uint64_t now, Machine::Token captured) {
        Command command{Kind::Submit, now};
        command.token = captured;
        Run(command);
    }
};

void DelayedReleaseAndDeactivate() {
    auto* f = new Fixture;  // Permanent task and NPL objects outlive this process.
    f->adapter.results = {HidNotifyResult::Accepted, HidNotifyResult::Rejected,
                          HidNotifyResult::Unknown, HidNotifyResult::Accepted};
    f->Init();
    const auto old = f->token;
    f->Submit(0, old);
    assert(f->result == Machine::SubmitResult::Submitted);
    f->Run({Kind::Poll, 49});
    assert(f->adapter.notifications.size() == 1);
    f->Run({Kind::Deactivate, 49});
    f->Run({Kind::Activate, 49});
    f->Run({Kind::Poll, 50});
    f->Run({Kind::Poll, 69});
    assert(f->adapter.notifications.size() == 2);
    f->Run({Kind::Poll, 70});
    f->Run({Kind::Poll, 89});
    assert(f->adapter.notifications.size() == 3);
    f->Run({Kind::Poll, 90});
    const auto& n = f->adapter.notifications;
    assert(n.size() == 4 && n[0].pressed && n[0].code == 0x4f && n[0].at == 0);
    for (size_t i = 1; i < n.size(); ++i) {
        assert(n[i].link == kLink && n[i].report == HidReport::Keyboard && !n[i].pressed &&
               n[i].code == 0);
    }
    assert(n[1].at == 50 && n[2].at == 70 && n[3].at == 90);
    assert(!f->fsm.Pending() && !f->fsm.Blocked() && f->adapter.disconnects.empty());
    f->Submit(90, old);
    assert(f->result == Machine::SubmitResult::Rejected && n.size() == 4);
    f->poster.Stop();
}

void RetriesBlockAndStop() {
    auto* f = new Fixture;
    f->adapter.results = {HidNotifyResult::Accepted, HidNotifyResult::Rejected,
                          HidNotifyResult::Unknown, HidNotifyResult::Rejected};
    f->Init();
    f->Submit(0, f->token);
    assert(f->result == Machine::SubmitResult::Submitted);
    f->Run({Kind::Poll, 50});
    f->Run({Kind::Poll, 70});
    f->Run({Kind::Poll, 90});
    assert(f->fsm.Blocked() && f->adapter.notifications.size() == 4);
    f->Run({Kind::Poll, 90});
    assert(f->adapter.disconnects.size() == 1 && f->adapter.disconnects[0] == kLink);
    f->Run({Kind::Poll, 1089});
    assert(f->adapter.disconnects.size() == 1);
    f->Run({Kind::Poll, 1090});
    assert(f->adapter.disconnects.size() == 2);
    f->Run({Kind::Stop, 1090});
    assert(f->fsm.Terminal() && f->fsm.Blocked());
    f->poster.Stop();
    assert(f->poster.TrySubmit({Kind::Poll, 1200}) == Poster::SubmitResult::Stopped);
    assert(f->adapter.notifications.size() == 4);
}

void StopWhilePressed() {
    auto* f = new Fixture;
    f->Init();
    f->Submit(0, f->token);
    assert(f->result == Machine::SubmitResult::Submitted);
    f->Run({Kind::Stop, 10});
    assert(f->fsm.Terminal() && f->fsm.Blocked());
    assert(f->adapter.notifications.size() == 1 && f->adapter.disconnects.size() == 1);
    f->Run({Kind::Poll, 50});
    assert(f->adapter.notifications.size() == 1 && f->adapter.disconnects.size() == 1);
    f->poster.Stop();
}

void ReentryAndReplacement() {
    auto* f = new Fixture;
    f->Init();
    const auto old = f->token;
    f->adapter.token = old;
    f->adapter.replace_during_press = true;
    Command old_press{Kind::Submit};
    old_press.token = old;
    const auto first = f->Enqueue(old_press);
    const auto stale = f->Enqueue(old_press);  // Captured before the host replaces the link.
    Dispatch(Dequeue());
    f->WaitRetired(first);
    assert(f->adapter.reentered_busy && f->result == Machine::SubmitResult::Invalidated);
    assert(!f->fsm.Pending() && !f->fsm.Blocked());
    Dispatch(Dequeue());
    f->WaitRetired(stale);
    assert(f->result == Machine::SubmitResult::Rejected && f->adapter.notifications.size() == 1);
    f->Run({Kind::Disconnect, 0, kLink});  // Stale disconnect cannot clear new link.
    f->Run({Kind::Capture});
    f->Submit(0, f->token);
    assert(f->result == Machine::SubmitResult::Submitted);
    f->Run({Kind::Poll, 50});
    const auto& n = f->adapter.notifications;
    assert(n.size() == 3 && n[0].link == kLink && n[1].link == kNext && n[1].pressed &&
           n[2].link == kNext && !n[2].pressed);
    f->poster.Stop();
}

void BlockedHostDelaysRelease() {
    auto* f = new Fixture;
    f->Init();
    f->Submit(0, f->token);
    assert(f->result == Machine::SubmitResult::Submitted);
    ble_npl_event foreign{};
    foreign.queued = true;
    {
        std::lock_guard<std::mutex> lock(queue_mutex);
        assert(!queued);
        queued = &foreign;
        put_entered = false;
    }
    // Time is advanced when the host finally executes Poll, not when admitted.
    const auto delayed_poll = f->Enqueue({Kind::Poll, 150});
    WaitQueue([] { return put_entered; });
    assert(f->poster.Observe().retired < delayed_poll && f->adapter.notifications.size() == 1);
    assert(Dequeue() == &foreign);
    Dispatch(Dequeue());
    f->WaitRetired(delayed_poll);
    const auto& n = f->adapter.notifications;
    assert(n.size() == 2 && n[0].pressed && !n[1].pressed && n[1].at == 150);
    f->poster.Stop();
}

void BlockedHostAndReset() {
    auto* f = new Fixture;
    f->Init();
    ble_npl_event foreign{};
    foreign.queued = true;
    {
        std::lock_guard<std::mutex> lock(queue_mutex);
        assert(!queued);
        queued = &foreign;
        put_entered = false;
    }
    const auto before = f->executions;
    Command press{Kind::Submit};
    press.token = f->token;
    const auto blocked = f->Enqueue(press);
    WaitQueue([] { return put_entered; });
    const auto dropped = f->Enqueue({Kind::Deactivate});
    const auto dropped2 = f->Enqueue({Kind::Poll, 50});
    assert(f->poster.TrySubmit({Kind::Poll, 90}) == Poster::SubmitResult::Full);
    auto state = f->poster.Observe();
    assert(state.accepted == dropped2 && state.retired < blocked);
    // An independently delivered serialized host-reset event, not a poster
    // command, makes host loss terminal and closes admission without waiting.
    on_host = true;
    f->fsm.HostLost();
    f->poster.Stop();
    on_host = false;
    assert(f->fsm.Terminal() && !f->poster.Observe().accepting);
    assert(f->poster.TrySubmit(press) == Poster::SubmitResult::Stopped);
    assert(Dequeue() == &foreign);
    Dispatch(Dequeue());  // The formerly blocked event is suppressed after Stop.
    f->WaitRetired(blocked);
    state = f->poster.Observe();
    assert(state.retired == blocked && state.accepted == dropped2 && dropped == blocked + 1);
    assert(f->executions == before && f->adapter.notifications.empty());
    assert(f->adapter.disconnects.empty());  // HostLost cannot perform host operations.
}

int main(int argc, char** argv) {
    assert(argc == 2);
    if (!std::strcmp(argv[1], "release"))
        DelayedReleaseAndDeactivate();
    else if (!std::strcmp(argv[1], "retry-stop"))
        RetriesBlockAndStop();
    else if (!std::strcmp(argv[1], "stop-pressed"))
        StopWhilePressed();
    else if (!std::strcmp(argv[1], "reentry-replacement"))
        ReentryAndReplacement();
    else if (!std::strcmp(argv[1], "blocked-release"))
        BlockedHostDelaysRelease();
    else if (!std::strcmp(argv[1], "blocked-reset"))
        BlockedHostAndReset();
    else
        return 2;
    // The real poster is permanent; don't race static teardown with its task.
    std::_Exit(0);
}
