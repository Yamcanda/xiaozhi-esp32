#include "stopwatch_ble_host_poster.h"

#include <atomic>
#include <cassert>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

// Deterministic fake of the relevant NPL contract, not an NPL ABI replacement.
// Dispatch is driven by a single host thread. Put has a one-item bounded queue,
// and can additionally be held after enqueue, as on a preempted producer.
// This fake does not model NPL's queued flag or event deinitialization/teardown.
struct FakeAdapter {
    struct Event {
        void (*callback)(Event*) = nullptr;
        void* arg = nullptr;
    };
    std::mutex mutex;
    std::condition_variable cv;
    Event* queued = nullptr;
    bool hold_return = false;
    bool in_put = false;
    unsigned admitted = 0;
    std::vector<Event*> history;
    inline static thread_local bool on_host = false;
    std::atomic<bool> dispatching{false};

    void Init(Event* event, void (*callback)(Event*), void* arg) {
        event->callback = callback;
        event->arg = arg;
    }
    static void* Arg(Event* event) { return event->arg; }
    void Put(Event* event) {
        std::unique_lock<std::mutex> lock(mutex);
        assert(!on_host);
        in_put = true;
        cv.notify_all();
        cv.wait(lock, [&] { return queued == nullptr; });
        queued = event;
        history.push_back(event);
        ++admitted;
        cv.notify_all();
        cv.wait(lock, [&] { return !hold_return; });
        in_put = false;
        cv.notify_all();
    }
    Event* Dequeue() {
        std::unique_lock<std::mutex> lock(mutex);
        cv.wait(lock, [&] { return queued != nullptr; });
        Event* result = queued;
        queued = nullptr;
        cv.notify_all();
        return result;
    }
    void WaitPut() {
        std::unique_lock<std::mutex> lock(mutex);
        cv.wait(lock, [&] { return in_put; });
    }
    void WaitAdmission(unsigned count) {
        std::unique_lock<std::mutex> lock(mutex);
        cv.wait(lock, [&] { return admitted >= count; });
    }
    void HoldReturn(bool hold) {
        std::lock_guard<std::mutex> lock(mutex);
        hold_return = hold;
        cv.notify_all();
    }
};

struct TestLock {
    std::mutex mutex;
    void Lock() { mutex.lock(); }
    void Unlock() { mutex.unlock(); }
};

struct Command {
    int sequence = 0;
    int check = 0;
};
struct Context {
    std::mutex mutex;
    std::condition_variable cv;
    std::vector<int> executed;
    std::vector<uint64_t> finished;
    unsigned wakes = 0;
    bool hold_execute = false;
    bool entered_execute = false;
    bool hold_first_wake = false;
    bool first_wake_entered = false;
    static void Execute(void* arg, const Command& command) {
        auto& self = *static_cast<Context*>(arg);
        std::unique_lock<std::mutex> lock(self.mutex);
        assert(command.check == (command.sequence ^ 0x55aa));
        self.entered_execute = true;
        self.cv.notify_all();
        self.cv.wait(lock, [&] { return !self.hold_execute; });
        self.executed.push_back(command.sequence);
    }
    static void Wake(void* arg) {
        auto& self = *static_cast<Context*>(arg);
        std::unique_lock<std::mutex> lock(self.mutex);
        ++self.wakes;
        if (self.wakes == 1 && self.hold_first_wake) {
            self.first_wake_entered = true;
            self.cv.notify_all();
            self.cv.wait(lock, [&] { return !self.hold_first_wake; });
        }
        self.cv.notify_all();
    }
    static void Finished(void* arg, uint64_t tag,
                         stopwatch_ble::HostPoster<Command, FakeAdapter, TestLock>::Completion) {
        auto& self = *static_cast<Context*>(arg);
        std::lock_guard<std::mutex> lock(self.mutex);
        self.finished.push_back(tag);
        self.cv.notify_all();
    }
    void WaitWake(unsigned n) {
        std::unique_lock<std::mutex> lock(mutex);
        cv.wait(lock, [&] { return wakes >= n; });
    }
};
using Poster = stopwatch_ble::HostPoster<Command, FakeAdapter, TestLock>;
Command Cmd(int n) { return {n, n ^ 0x55aa}; }

struct Fixture {
    FakeAdapter adapter;
    TestLock lock;
    Context context;
    Poster poster{adapter, lock, Context::Execute, Context::Wake, &context, Context::Finished};
    Poster::Completion completion{};
    void DispatchOne() {
        auto* event = adapter.Dequeue();
        assert(!adapter.dispatching.exchange(true));
        FakeAdapter::on_host = true;
        event->callback(event);
        FakeAdapter::on_host = false;
        assert(adapter.dispatching.exchange(false));
    }
};

void CallbackBeforeReturn() {
    Fixture f;
    assert(f.poster.Open());
    f.adapter.HoldReturn(true);
    std::thread poster([&] { assert(f.poster.Post(Cmd(1)) == Poster::PostResult::Posted); });
    f.adapter.WaitAdmission(1);
    f.DispatchOne();
    f.context.WaitWake(1);
    assert(!f.poster.TakeCompletion(f.completion));
    f.adapter.HoldReturn(false);
    poster.join();
    assert(f.poster.TakeCompletion(f.completion));
    assert(f.completion == Poster::Completion::Executed);
    assert(!f.poster.TakeCompletion(f.completion));
}

void ReturnBeforeCallback() {
    Fixture f;
    assert(f.poster.Post(Cmd(0)) == Poster::PostResult::Closed);
    assert(f.poster.Open());
    assert(f.poster.Post(Cmd(1)) == Poster::PostResult::Posted);
    assert(!f.poster.TakeCompletion(f.completion));
    assert(f.poster.Post(Cmd(2)) == Poster::PostResult::Busy);
    f.DispatchOne();
    assert(f.poster.TakeCompletion(f.completion));
    assert(f.completion == Poster::Completion::Executed);
}

void BlockedPutAndLateCompletion() {
    Fixture f;
    FakeAdapter::Event other;
    f.adapter.queued = &other;  // Occupy the bounded queue with an unrelated event.
    assert(f.poster.Open());
    std::thread poster([&] { assert(f.poster.Post(Cmd(7)) == Poster::PostResult::Posted); });
    f.adapter.WaitPut();
    f.poster.Close();
    assert(!f.poster.Open());
    assert(!f.poster.TakeCompletion(f.completion));
    assert(f.adapter.Dequeue() == &other);
    f.adapter.WaitAdmission(1);
    poster.join();
    assert(!f.poster.TakeCompletion(f.completion));
    f.DispatchOne();
    assert(f.poster.TakeCompletion(f.completion));
    assert(f.completion == Poster::Completion::Suppressed);
    assert(f.context.executed.empty());
    assert(f.poster.Post(Cmd(8)) == Poster::PostResult::Closed);
    assert(f.poster.Open());
    assert(f.poster.Post(Cmd(9)) == Poster::PostResult::Posted);
    f.DispatchOne();
    assert(f.poster.TakeCompletion(f.completion));
    assert(f.context.executed == std::vector<int>{9});
}

void CloseAfterClaim() {
    Fixture f;
    assert(f.poster.Open());
    f.context.hold_execute = true;
    assert(f.poster.Post(Cmd(1)) == Poster::PostResult::Posted);
    std::thread host([&] { f.DispatchOne(); });
    {
        std::unique_lock<std::mutex> lock(f.context.mutex);
        f.context.cv.wait(lock, [&] { return f.context.entered_execute; });
    }
    f.poster.Close();
    assert(!f.poster.Open());
    assert(!f.poster.TakeCompletion(f.completion));
    {
        std::lock_guard<std::mutex> lock(f.context.mutex);
        f.context.hold_execute = false;
        f.context.cv.notify_all();
    }
    host.join();
    assert(f.poster.TakeCompletion(f.completion));
    assert(f.completion == Poster::Completion::Executed);
    assert(f.poster.Open());
}

// Hold the dispatch wrapper after callback return. The next command may be
// queued on the other slot, but the host cannot enter it until wrapper return.
// This also exercises an explicit worker pump with several pending commands.
void PumpAndDispatcherBoundary() {
    Fixture f;
    assert(f.poster.Open());
    std::mutex mutex;
    std::condition_variable cv;
    bool first_callback_returned = false;
    bool release_dispatcher = false;
    std::thread host([&] {
        f.DispatchOne();
        {
            std::unique_lock<std::mutex> lock(mutex);
            first_callback_returned = true;
            cv.notify_all();
            cv.wait(lock, [&] { return release_dispatcher; });
        }
        f.DispatchOne();
        f.DispatchOne();
    });
    assert(f.poster.Post(Cmd(1)) == Poster::PostResult::Posted);
    {
        std::unique_lock<std::mutex> lock(mutex);
        cv.wait(lock, [&] { return first_callback_returned; });
    }
    assert(f.poster.TakeCompletion(f.completion));
    assert(f.poster.Post(Cmd(2)) == Poster::PostResult::Posted);
    assert(!f.poster.TakeCompletion(f.completion));
    assert(f.adapter.history[0] != f.adapter.history[1]);
    {
        std::lock_guard<std::mutex> lock(mutex);
        release_dispatcher = true;
        cv.notify_all();
    }
    f.context.WaitWake(2);
    assert(f.poster.TakeCompletion(f.completion));
    assert(f.poster.Post(Cmd(3)) == Poster::PostResult::Posted);
    f.context.WaitWake(3);
    assert(f.poster.TakeCompletion(f.completion));
    host.join();
    assert(f.adapter.history[0] == f.adapter.history[2]);
    assert((f.context.executed == std::vector<int>{1, 2, 3}));
}

// Hold the first callback inside Wake after it published completion. This
// deliberately blocking Wake is test-only: production Wake must not block.
void PumpWhileFirstCallbackIsInWake() {
    Fixture f;
    assert(f.poster.Open());
    f.context.hold_first_wake = true;
    assert(f.poster.Post(Cmd(1), 101) == Poster::PostResult::Posted);
    std::thread host([&] {
        f.DispatchOne();
        f.DispatchOne();
        f.DispatchOne();
    });
    {
        std::unique_lock<std::mutex> lock(f.context.mutex);
        f.context.cv.wait(lock, [&] { return f.context.first_wake_entered; });
    }
    assert(f.adapter.dispatching.load());
    assert(f.poster.TakeCompletion(f.completion));
    assert(f.completion == Poster::Completion::Executed);
    assert(f.poster.Post(Cmd(2), 102) == Poster::PostResult::Posted);
    assert(f.adapter.history[0] != f.adapter.history[1]);
    assert(!f.poster.TakeCompletion(f.completion));
    {
        std::lock_guard<std::mutex> lock(f.context.mutex);
        assert((f.context.executed == std::vector<int>{1}));
        assert(f.context.finished.empty());
        assert(f.adapter.dispatching.load());
        f.context.hold_first_wake = false;
        f.context.cv.notify_all();
    }
    f.context.WaitWake(2);
    assert(f.poster.TakeCompletion(f.completion));
    assert(f.completion == Poster::Completion::Executed);
    assert(f.poster.Post(Cmd(3)) == Poster::PostResult::Posted);
    f.context.WaitWake(3);
    assert(f.poster.TakeCompletion(f.completion));
    host.join();
    assert(f.adapter.history[0] == f.adapter.history[2]);
    assert((f.context.executed == std::vector<int>{1, 2, 3}));
    assert((f.context.finished == std::vector<uint64_t>{101, 102, 0}));
}

int main(int argc, char** argv) {
    assert(argc == 2);
    if (std::strcmp(argv[1], "callback-before-return") == 0)
        CallbackBeforeReturn();
    else if (std::strcmp(argv[1], "return-before-callback") == 0)
        ReturnBeforeCallback();
    else if (std::strcmp(argv[1], "blocked-put") == 0)
        BlockedPutAndLateCompletion();
    else if (std::strcmp(argv[1], "close-after-claim") == 0)
        CloseAfterClaim();
    else if (std::strcmp(argv[1], "pump") == 0)
        PumpAndDispatcherBoundary();
    else if (std::strcmp(argv[1], "wake-in-progress") == 0)
        PumpWhileFirstCallbackIsInWake();
    else
        return 2;
}
