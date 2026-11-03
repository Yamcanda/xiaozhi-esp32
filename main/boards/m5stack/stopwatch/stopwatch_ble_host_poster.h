#pragma once

#include <cstdint>
#include <type_traits>

namespace stopwatch_ble {

// A single in-flight operation, not a command queue. This is deliberately not
// wired into the backend. The owner and both initialized events must outlive
// every put, callback, and dispatcher reference, including across reset/stop.
//
// Adapter supplies Event, Init(Event*, void (*)(Event*), void*), Arg(Event*),
// and Put(Event*). It and Lock must be usable from poster and host tasks.
// Init is called once per fixed slot; Put has the semantics of
// task-context ble_npl_eventq_put (void return, may block indefinitely, exactly
// one later callback for an unqueued event). Lock supplies Lock/Unlock; an IDF
// implementation can use a portMUX critical section. No external function,
// including Put, Execute, or Wake, is called under that lock. Lock/Unlock must
// provide inter-task acquire/release synchronization, including on both cores.
//
// Each callback is the sole dispatch of that put, not a direct or recursive
// invocation by the adapter. The poster has no queue ownership, cancellation,
// controller barrier, or link/session validation; these belong to integration.
// Only the dedicated non-host poster task may call Post: never call it from a
// host callback or ISR. The host dispatcher must run callbacks serially and
// finish dispatching one event before entering the next. Two alternating event
// slots avoid assuming that publishing callback completion means the NPL
// dispatcher has returned. Entering the next callback proves the previous
// dispatch has returned; only then can its slot be posted again. This relies on
// the dispatcher not retaining or accessing the previous event afterwards.
// It is not a general-purpose reclamation or teardown barrier.
//
// The adapter and lock must remain alive for this object's lifetime. Each
// slot's event must be initialized once before use and deinitialized only
// after an externally established full host/put quiescence. This component has
// no teardown API; integration must arrange deinitialization independently.
// ESP-IDF 6.1 NPL event initialization itself may allocate; there is no per-post
// allocation.
// Neither NPL event removal nor dropped/duplicate callbacks are supported. A
// blocked Put cannot be canceled here. Closing the gate is nonblocking and prevents a
// callback not yet claimed from executing; a callback already claimed may run
// to completion. Open only succeeds when the prior result has been consumed.
// Wake is a nonblocking, task-context notification of callback completion; the
// worker must also inspect the state after Put returns to avoid missed wakes.
// Acquire/release synchronization publishes command and completion; the
// notification is not the memory barrier. The poster must finish Post before
// consuming completion and posting the next command. Wake can overlap the
// next Post, so it must not access mutable per-operation state or reenter Post.
// Execute is bounded/nonblocking on the host and must not retain the command
// reference. An optional CallbackFinished hook runs after Wake with a copied
// operation tag and completion; its last synchronized publication must be its final shared
// access. It must not block, throw, or reenter this poster. Observation of that
// publication is not dispatcher return or a teardown barrier. Execute and Wake
// must not throw. No methods are ISR-safe.
// Command must be small, default-constructible, trivially copyable and trivially
// copy-assignable. Assignment occurs under Lock and must not run user code.
template <typename Command, typename Adapter, typename Lock>
class HostPoster {
    static_assert(std::is_trivially_copyable<Command>::value &&
                      std::is_trivially_copy_assignable<Command>::value,
                  "Command must be trivially copyable and trivially copy-assignable");

public:
    using Event = typename Adapter::Event;
    using Execute = void (*)(void*, const Command&);
    using Wake = void (*)(void*);
    enum class PostResult : uint8_t { Posted, Busy, Closed };
    enum class Completion : uint8_t { Executed, Suppressed };
    using CallbackFinished = void (*)(void*, uint64_t, Completion);

    HostPoster(Adapter& adapter, Lock& lock, Execute execute, Wake wake, void* context,
               CallbackFinished callback_finished = nullptr)
        : adapter_(adapter),
          lock_(lock),
          execute_(execute),
          wake_(wake),
          context_(context),
          callback_finished_(callback_finished) {
        slots_[0].owner = this;
        slots_[1].owner = this;
        adapter_.Init(&slots_[0].event, &HostPoster::Dispatch, &slots_[0]);
        adapter_.Init(&slots_[1].event, &HostPoster::Dispatch, &slots_[1]);
    }
    HostPoster(const HostPoster&) = delete;
    HostPoster& operator=(const HostPoster&) = delete;

    // The call may block inside the adapter. A Posted result only records that
    // the void Put returned; it does not say whether the callback has finished.
    // tag is copied before completion publication and can identify this
    // operation in the optional final callback hook, even if the next Post
    // starts while Wake is still running.
    PostResult Post(const Command& command, uint64_t tag = 0) {
        lock_.Lock();
        if (!open_) {
            lock_.Unlock();
            return PostResult::Closed;
        }
        if (busy_) {
            lock_.Unlock();
            return PostResult::Busy;
        }
        busy_ = true;
        put_returned_ = false;
        callback_completed_ = false;
        command_ = command;
        tag_ = tag;
        Slot* slot = &slots_[next_slot_];
        next_slot_ ^= 1;
        lock_.Unlock();

        adapter_.Put(&slot->event);

        lock_.Lock();
        put_returned_ = true;
        lock_.Unlock();
        return PostResult::Posted;
    }

    // Both observations are required, independently: a callback can finish
    // before Put returns, and Put can return before the callback begins.
    bool TakeCompletion(Completion& completion) {
        lock_.Lock();
        bool ready = busy_ && put_returned_ && callback_completed_;
        if (ready) {
            completion = completion_;
            busy_ = false;
        }
        lock_.Unlock();
        return ready;
    }

    void Close() {
        lock_.Lock();
        open_ = false;
        lock_.Unlock();
    }

    bool Open() {
        lock_.Lock();
        bool opened = !busy_;
        if (opened) {
            open_ = true;
        }
        lock_.Unlock();
        return opened;
    }

private:
    struct Slot {
        Event event{};
        HostPoster* owner = nullptr;
    };

    static void Dispatch(Event* event) {
        // The adapter must make the initialized callback argument available.
        Slot* slot = static_cast<Slot*>(Adapter::Arg(event));
        HostPoster& self = *slot->owner;
        self.lock_.Lock();
        bool execute = self.open_;
        uint64_t tag = self.tag_;
        self.lock_.Unlock();

        if (execute) {
            self.execute_(self.context_, self.command_);
        }

        Completion completion = execute ? Completion::Executed : Completion::Suppressed;
        // Save everything needed after publication: the next Post may change
        // per-operation state as soon as callback_completed_ is observed.
        Wake wake = self.wake_;
        CallbackFinished finished = self.callback_finished_;
        void* context = self.context_;
        self.lock_.Lock();
        self.completion_ = completion;
        self.callback_completed_ = true;
        self.lock_.Unlock();
        wake(context);
        if (finished != nullptr) {
            finished(context, tag, completion);
        }
    }

    Adapter& adapter_;
    Lock& lock_;
    Execute execute_;
    Wake wake_;
    void* context_;
    CallbackFinished callback_finished_;
    Slot slots_[2]{};
    Command command_{};
    uint64_t tag_ = 0;
    unsigned next_slot_ = 0;
    bool open_ = false;
    bool busy_ = false;
    bool put_returned_ = false;
    bool callback_completed_ = false;
    Completion completion_ = Completion::Suppressed;
};

}  // namespace stopwatch_ble
