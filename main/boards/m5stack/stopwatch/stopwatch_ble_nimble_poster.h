#pragma once

// EXPERIMENTAL; not registered with the stopwatch backend or a build target.
//
// Integration contract (ESP-IDF 6.1 FreeRTOS NPL inspected, not firmware-built):
// * Construct exactly once in permanent storage AFTER successful nimble_port_init,
//   and Start exactly once before publishing this object to other tasks. The
//   NimBLE default queue, NPL, this object, its task, stack, context and both
//   initialized events must remain alive until device reboot. Do not call
//   nimble_port_stop/deinit, delete the task, remove its events, reset the NPL
//   queue, or deinitialize NPL while this adapter exists. In particular, a
//   blocked put cannot be canceled. This deliberately has no teardown/restart.
// * Place the entire instance, including its embedded TCB, stack, spinlocks and
//   mailbox, in aligned internal byte-accessible RAM, not PSRAM. In IDF 6.1 the
//   TCB must be internal byte-accessible and the stack defaults to that too;
//   some configurations permit external stacks, but this adapter deliberately
//   requires internal storage regardless. Ensure the context and any command
//   data meet host/task/cache access requirements as well. This is an owner
//   obligation, not runtime-validated here; invalid placement can assert in IDF.
// * Keep the existing host task and nimble_port_run(); do not call Pump/Post
//   from it. The dedicated static poster task alone calls the blocking NPL put.
//   Host event dispatch must be serial and must not retain an event after the
//   following event's callback begins, as in the inspected 6.1 port.
// * TrySubmit is bounded admission, not delivery. It may return Full, Stopped,
//   or Exhausted; an accepted command can still be dropped by Stop or host failure. The caller
//   must implement HID link/session validation, acknowledgement, stuck-key and
//   controller cleanup policy; no controller/connection barrier is provided.
// * Stop must be called on host reset, stop, loss of queue/host availability,
//   or any uncertainty. It permanently closes admission, drops queued commands,
//   suppresses callbacks not already claimed, and never waits for NPL. An
//   already claimed Execute may finish. Never reopen after Stop, even after a
//   subsequent host sync. If put or callback never returns, the bounded mailbox
//   can fill and all resources must remain live. The owner must detect host loss
//   and call Stop; there is no internal timeout/watchdog. Only reboot recovers it.
// * The observation API reports per-instance, non-wrapping admission IDs and
//   contiguous progress watermarks. IDs start at 1; 0 means no progress. A
//   request is retired only after its Put has returned and its callback has
//   finished all shared accesses, including Wake. This is NOT callback or host
//   dispatcher return, delivery, controller acknowledgement, or a teardown
//   barrier. Suppressed callbacks can retire; commands dropped by Stop cannot.
//   A stalled watermark can be timed by an independent task, which must supply
//   the clock, policy, and Stop on host loss. This is not a watchdog itself.
// * Execute runs on the host task, bounded and nonblocking, without re-entering
//   this adapter or retaining the reference. All public methods are task-only,
//   not ISR-safe. Start/constructor/Stop must not race initialization. The
//   Command must be small, default-constructible, trivially copyable and
//   trivially copy-assignable: assignments under the mailbox and poster locks
//   must not invoke user code. Stack size and task priority
//   are integration responsibilities; task notifications at index 0 are owned
//   exclusively by this dedicated task. If Start returns false, do not call Stop
//   or Start again; this instance remains permanently unavailable. Two events
//   are permanently allocated from NPL's bounded event pool when pool-backed,
//   or from its allocator otherwise. Reserve capacity before construction;
//   ble_npl_event_init returns no error and allocation failure may assert.
// * NPL events are initialized exactly once and intentionally never deinitialized
//   in this permanent-lifetime design. Safe reclamation would require a separate
//   full host-dispatch AND put-return quiescence proof before NPL teardown; neither
//   callback completion nor Stop supplies such a proof. IDF 6.0.1 and controller
//   reset/link teardown behavior have not been verified.

#include "stopwatch_ble_host_poster.h"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <type_traits>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nimble/nimble_port.h"

namespace stopwatch_ble {
namespace experimental {

class CriticalLock {
public:
    void Lock() { portENTER_CRITICAL(&mux_); }
    void Unlock() { portEXIT_CRITICAL(&mux_); }

private:
    portMUX_TYPE mux_ = portMUX_INITIALIZER_UNLOCKED;
};

class NimbleAdapter {
public:
    using Event = ble_npl_event;

    void Init(Event* event, void (*callback)(Event*), void* arg) {
        ble_npl_event_init(event, callback, arg);
    }
    static void* Arg(Event* event) { return ble_npl_event_get_arg(event); }
    void Put(Event* event) { ble_npl_eventq_put(nimble_port_get_dflt_eventq(), event); }
};

template <typename Command, size_t Capacity, size_t StackBytes, typename SequenceType = uint64_t>
class NimblePoster {
    static_assert(std::is_trivially_copyable<Command>::value &&
                      std::is_trivially_copy_assignable<Command>::value,
                  "Command must be trivially copyable and trivially copy-assignable");
    static_assert(std::is_integral<SequenceType>::value && std::is_unsigned<SequenceType>::value &&
                      !std::is_same<SequenceType, bool>::value &&
                      sizeof(SequenceType) <= sizeof(uint64_t),
                  "sequence must be an unsigned integer no wider than uint64_t");
    static_assert(Capacity > 0, "mailbox must have at least one slot");
    static_assert(StackBytes > 0 && StackBytes % sizeof(StackType_t) == 0,
                  "stack size must be a nonzero whole number of StackType_t");
    using Poster = HostPoster<Command, NimbleAdapter, CriticalLock>;

public:
    using Execute = void (*)(void*, const Command&);
    using Sequence = SequenceType;
    enum class SubmitResult : uint8_t { Accepted, Full, Stopped, Exhausted };
    struct Observation {
        Sequence accepted;           // Highest accepted ID; 0 if none.
        Sequence put_returned;       // Contiguous IDs with returned Put calls.
        Sequence callback_finished;  // Contiguous IDs past final shared access.
        Sequence retired;            // Both conditions hold for all IDs through this value.
        bool accepting;
    };

    NimblePoster(Execute execute, void* context)
        : execute_(execute),
          context_(context),
          poster_(adapter_, poster_lock_, &ExecuteOnHost, &Wake, this, &CallbackFinished) {}
    NimblePoster(const NimblePoster&) = delete;
    NimblePoster& operator=(const NimblePoster&) = delete;
    // Required for static storage; normal firmware operation never runs it.
    // Destroying this object while NPL or its task is alive is forbidden.
    ~NimblePoster() = default;

    // Called exactly once, before this instance is published. If task creation
    // fails, the instance remains permanently stopped and must still survive.
    bool Start(UBaseType_t priority) {
        if (start_attempted_) {
            return false;
        }
        start_attempted_ = true;
        TaskHandle_t task =
            xTaskCreateStatic(&TaskEntry, "ble_poster", StackBytes, this, priority, stack_, &tcb_);
        if (task == nullptr) {
            return false;
        }
        task_ = task;
        if (!poster_.Open()) {
            return false;
        }
        mailbox_lock_.Lock();
        accepting_ = true;
        mailbox_lock_.Unlock();
        return true;
    }

    SubmitResult TrySubmit(const Command& command) {
        Sequence ignored;
        return TrySubmit(command, ignored);
    }

    // On Accepted, id receives a unique, strictly increasing ID. On failure,
    // id is unchanged. IDs never wrap: exhaustion is permanent for admission.
    // Safe from task context, including concurrent observers and submitters.
    SubmitResult TrySubmit(const Command& command, Sequence& id) {
        mailbox_lock_.Lock();
        SubmitResult result = SubmitResult::Stopped;
        if (accepting_) {
            if (count_ == Capacity) {
                result = SubmitResult::Full;
            } else if (accepted_ == std::numeric_limits<Sequence>::max()) {
                result = SubmitResult::Exhausted;
            } else {
                Entry& entry = queue_[(read_ + count_) % Capacity];
                entry.command = command;
                entry.id = ++accepted_;
                id = entry.id;
                ++count_;
                result = SubmitResult::Accepted;
            }
        }
        mailbox_lock_.Unlock();
        if (result == SubmitResult::Accepted) {
            xTaskNotifyGive(task_);
        }
        return result;
    }

    // Nonblocking coherent snapshot. A watermark can lag a completed callback
    // and Post until their publishing task gets the lock. In particular, a Stop
    // dropping mailbox entries leaves permanent holes, not false completion.
    // Compare only IDs from this instance; the instance must remain alive.
    Observation Observe() {
        mailbox_lock_.Lock();
        Observation result{accepted_, put_returned_, callback_finished_, retired_, accepting_};
        mailbox_lock_.Unlock();
        return result;
    }

    // Callable on the host callback task as well as any other task. No NPL put.
    void Stop() {
        mailbox_lock_.Lock();
        accepting_ = false;
        read_ = 0;
        count_ = 0;
        mailbox_lock_.Unlock();
        poster_.Close();
        if (task_ != nullptr) {
            xTaskNotifyGive(task_);
        }
    }

private:
    struct Entry {
        Command command{};
        Sequence id = 0;
    };

    // Call with mailbox_lock_ held. Posts are sequential and host callbacks
    // are serialized, so both component watermarks advance in FIFO order.
    void UpdateRetired() {
        retired_ = put_returned_ < callback_finished_ ? put_returned_ : callback_finished_;
    }
    static void CallbackFinished(void* arg, uint64_t id, typename Poster::Completion) {
        auto& self = *static_cast<NimblePoster*>(arg);
        self.mailbox_lock_.Lock();
        self.callback_finished_ = static_cast<Sequence>(id);
        self.UpdateRetired();
        // This unlock is the callback's final shared access. Its release and
        // Observe's acquire publish all prior callback work to an observer.
        self.mailbox_lock_.Unlock();
    }

    static void ExecuteOnHost(void* arg, const Command& command) {
        auto& self = *static_cast<NimblePoster*>(arg);
        self.execute_(self.context_, command);
    }
    static void Wake(void* arg) {
        auto& self = *static_cast<NimblePoster*>(arg);
        xTaskNotifyGive(self.task_);
    }
    static void TaskEntry(void* arg) { static_cast<NimblePoster*>(arg)->Run(); }

    bool Pop(Entry& entry) {
        mailbox_lock_.Lock();
        bool found = accepting_ && count_ != 0;
        if (found) {
            entry = queue_[read_];
            read_ = (read_ + 1) % Capacity;
            --count_;
        }
        mailbox_lock_.Unlock();
        return found;
    }
    void Run() {
        for (;;) {
            ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
            Entry entry{};
            while (Pop(entry)) {
                if (poster_.Post(entry.command, entry.id) != Poster::PostResult::Posted) {
                    continue;
                }
                mailbox_lock_.Lock();
                put_returned_ = entry.id;
                UpdateRetired();
                mailbox_lock_.Unlock();
                typename Poster::Completion completion;
                // Check immediately after Post returns: Wake can happen before
                // the put returns or before the first wait. Notifications are
                // only hints; the poster lock publishes the actual state.
                while (!poster_.TakeCompletion(completion)) {
                    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
                }
            }
        }
    }

    Execute execute_;
    void* context_;
    NimbleAdapter adapter_;
    CriticalLock poster_lock_;
    CriticalLock mailbox_lock_;
    Poster poster_;
    Entry queue_[Capacity]{};
    Sequence accepted_ = 0;
    Sequence put_returned_ = 0;
    Sequence callback_finished_ = 0;
    Sequence retired_ = 0;
    size_t read_ = 0;
    size_t count_ = 0;
    bool accepting_ = false;
    bool start_attempted_ = false;  // Start is called by the initialization owner only.
    TaskHandle_t task_ = nullptr;   // Published before the object becomes accessible.
    StaticTask_t tcb_{};
    StackType_t stack_[StackBytes / sizeof(StackType_t)]{};
};

}  // namespace experimental
}  // namespace stopwatch_ble
