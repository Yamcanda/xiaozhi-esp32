#pragma once

#include <cstdint>
#include <limits>

namespace stopwatch_ble {

// Independent host-domain core; NOT wired to the stopwatch backend. It neither
// posts events nor owns a lock, task, timer, controller barrier, or BLE objects.
// Every call (including link/readiness events and Poll) must be serialized on
// the same host dispatcher, with no integration lock held. A synchronous
// callback from Adapter may reenter lifecycle/event methods; Submit and Poll
// reject reentry. No callback may destroy or move the machine. Cross-task
// page/stop requests must be posted to that dispatcher, not call this object directly.
// The dispatch order is the linearization order: Deactivate cannot revoke a
// press whose Submit has already entered Adapter::Notify.
//
// Integration must deliver every host-visible connect, disconnect, readiness
// loss, reset and stop in order, before later work, and must not reuse a link
// epoch during this object's lifetime (including after handle reuse). Readiness
// means the report is usable (connected, bonded/encrypted, subscribed, not
// suspended, and any other backend policy). An invalidated queued Token must
// never be reconstructed from current state. Link events must identify the
// actual link, not merely a possibly reused handle. Host loss is terminal.
// Epochs must be strictly increasing for each successive Connected call.
// These requirements do not establish a controller/radio barrier: an event
// not yet visible to the host or an already accepted notification may race a
// physical link change. Neither success nor disconnect request proves delivery
// or release. The backend must establish the missing host/controller guarantees
// and independently arrange safe shutdown before shipping.
//
// Adapter::Notify(link, report, code, pressed) returns HidNotifyResult. Rejected
// means definitely not accepted; Unknown means acceptance cannot be excluded.
// On return, even for Unknown, the attempt must have either been submitted or
// definitively discarded: no later deferred submission is allowed. Submissions
// on one link/report must be ordered, including across uncertain results, or a
// late retry can release a subsequent press. Accepted means host submission only,
// not peer delivery. Release uses code zero. Adapter::Disconnect(link) requests
// termination, with no guarantee of completion. Both calls are bounded,
// nonblocking, do not throw, and may synchronously reenter event methods. They
// must not retain references. Clock::NowMs() returns non-wrapping monotonic
// uint64_t milliseconds, is bounded/nonblocking, and does not reenter. Adapter
// and Clock outlive the machine. No allocations or locks are used here.
//
// The owner must call Poll promptly after every event and at/before timer
// deadlines, including after synchronous callbacks return. No timer is armed by
// this class. A late Poll delays release/disconnect; there is no real-time or
// delivery guarantee. Exactly one press is in flight; there is no key queue.
// A failed release gets at most three total attempts, spaced at least 20 ms.
// Once blocked, the link stays blocked until its matching disconnect event;
// Poll retries disconnect at most once per 1000 ms until then.
struct HidLink {
    uint16_t handle = 0;
    uint64_t epoch = 0;
};

inline bool operator==(HidLink a, HidLink b) { return a.handle == b.handle && a.epoch == b.epoch; }

enum class HidReport : uint8_t { Keyboard = 1, Consumer = 2 };
enum class HidNotifyResult : uint8_t { Accepted, Rejected, Unknown };

template <typename Adapter, typename Clock>
class HidPressRelease {
public:
    struct Token {
        HidLink link{};
        uint64_t page_generation = 0;
        uint64_t readiness_generation = 0;
    };
    enum class SubmitResult : uint8_t { Submitted, Rejected, Busy, Invalidated, Unsafe };

    HidPressRelease(Adapter& adapter, Clock& clock) : adapter_(adapter), clock_(clock) {}
    HidPressRelease(const HidPressRelease&) = delete;
    HidPressRelease& operator=(const HidPressRelease&) = delete;

    bool Activate() {
        if (terminal_)
            return false;
        if (!active_) {
            if (!Bump(page_generation_))
                return false;
            active_ = true;
        }
        return true;
    }

    // Deactivation invalidates uncommitted tokens, but a committed press keeps
    // its release obligation even if the page is activated again.
    void Deactivate() {
        if (active_) {
            active_ = false;
            Bump(page_generation_);
        }
    }

    // A connect cannot replace a live link; fail closed if a disconnect was
    // missed or the epoch is zero, repeated, or goes backwards.
    bool Connected(HidLink link) {
        if (terminal_)
            return false;
        if (connected_ || link.epoch == 0 || link.epoch <= last_link_epoch_) {
            HostLost();
            return false;
        }
        last_link_epoch_ = link.epoch;
        link_ = link;
        connected_ = true;
        blocked_ = false;
        ready_ = 0;
        return Bump(readiness_generation_);
    }

    void Disconnected(HidLink link) {
        if (!connected_ || !(link == link_))
            return;  // Stale disconnect cannot clear a replacement link.
        connected_ = false;
        blocked_ = false;
        ready_ = 0;
        phase_ = Phase::Idle;
    }

    // Mask bits match HidReport. Any change revokes previously captured tokens.
    void SetReady(HidLink link, uint8_t mask) {
        if (!connected_ || !(link == link_) || terminal_)
            return;
        mask &= 3;
        if (ready_ == mask)
            return;
        ready_ = mask;
        if (!Bump(readiness_generation_))
            return;
        if (phase_ != Phase::Idle && !(ready_ & static_cast<uint8_t>(report_)))
            Block();
    }

    bool Capture(Token& token) const {
        if (terminal_ || !active_ || !connected_ || blocked_ || ready_ == 0)
            return false;
        token = {link_, page_generation_, readiness_generation_};
        return true;
    }

    SubmitResult Submit(const Token& token, HidReport report, uint16_t code) {
        if (in_adapter_ || phase_ != Phase::Idle)
            return SubmitResult::Busy;
        const uint8_t bit = static_cast<uint8_t>(report);
        if (terminal_ || !active_ || !connected_ || blocked_ || !(token.link == link_) ||
            token.page_generation != page_generation_ ||
            token.readiness_generation != readiness_generation_ || (bit != 1 && bit != 2) ||
            !(ready_ & bit) || code == 0 || (report == HidReport::Keyboard && code > 0xff))
            return SubmitResult::Rejected;

        report_ = report;
        phase_ = Phase::Pressing;  // Commit before the call, including synchronous reentry.
        const HidLink submitted_link = link_;
        in_adapter_ = true;
        const HidNotifyResult result = adapter_.Notify(submitted_link, report, code, true);
        in_adapter_ = false;
        // A callback may have removed/blocked the link or stopped the machine.
        if (!connected_ || !(link_ == submitted_link) || phase_ != Phase::Pressing)
            return SubmitResult::Invalidated;
        if (result == HidNotifyResult::Rejected) {
            phase_ = Phase::Idle;
            return SubmitResult::Rejected;
        }
        if (result != HidNotifyResult::Accepted) {
            Block();
            return SubmitResult::Unsafe;
        }
        // Scheduling starts after submission returns, so it cannot make the
        // 50 ms interval shorter, but a slow adapter extends the hold time.
        phase_ = Phase::Waiting;
        timer_start_ = clock_.NowMs();
        timer_delay_ = 50;
        attempts_ = 0;
        return SubmitResult::Submitted;
    }

    // One bounded external operation at most per call. Poll again after a
    // release failure that blocked the link to initiate disconnect immediately.
    void Poll() {
        if (in_adapter_ || !connected_ || host_lost_)
            return;
        if (blocked_) {
            const uint64_t now = clock_.NowMs();
            if (disconnect_requested_ && !Elapsed(now, disconnect_start_, 1000))
                return;
            disconnect_requested_ = true;
            disconnect_start_ = now;
            const HidLink link = link_;
            in_adapter_ = true;
            adapter_.Disconnect(link);
            in_adapter_ = false;
            return;
        }
        if (phase_ != Phase::Waiting || !Elapsed(clock_.NowMs(), timer_start_, timer_delay_))
            return;
        const HidLink link = link_;
        const HidReport report = report_;
        phase_ = Phase::Releasing;
        ++attempts_;
        in_adapter_ = true;
        const HidNotifyResult result = adapter_.Notify(link, report, 0, false);
        in_adapter_ = false;
        if (!connected_ || !(link_ == link) || phase_ != Phase::Releasing)
            return;
        if (result == HidNotifyResult::Accepted) {
            phase_ = Phase::Idle;
        } else if (attempts_ == 3) {
            Block();
        } else {
            phase_ = Phase::Waiting;
            timer_start_ = clock_.NowMs();
            timer_delay_ = 20;
        }
    }

    // Stop is terminal. Outstanding/uncertain keys are not silently cleared:
    // the current link is blocked and must be disconnected by subsequent Polls.
    void Stop() {
        terminal_ = true;
        active_ = false;
        if (connected_)
            Block();
    }

    // Host loss means no host operations are safe; cleanup requires an external
    // recovery/barrier. It is terminal even if a later sync callback arrives.
    void HostLost() {
        terminal_ = true;
        host_lost_ = true;
        active_ = false;
        connected_ = false;
        blocked_ = false;
        ready_ = 0;
        phase_ = Phase::Idle;
    }

    // Returns the maximum time until Poll is due, or false if no timer is
    // needed. Zero means Poll now. Recalculate after every event or Poll.
    // The scheduler must round down, not oversleep this delay.
    bool NextPollDelayMs(uint64_t& delay) const {
        if (in_adapter_ || !connected_ || host_lost_)
            return false;
        uint64_t start;
        uint64_t interval;
        if (blocked_) {
            if (!disconnect_requested_) {
                delay = 0;
                return true;
            }
            start = disconnect_start_;
            interval = 1000;
        } else if (phase_ == Phase::Waiting) {
            start = timer_start_;
            interval = timer_delay_;
        } else {
            return false;
        }
        const uint64_t now = clock_.NowMs();
        delay = now < start ? interval : (now - start >= interval ? 0 : interval - (now - start));
        return true;
    }

    bool Blocked() const { return blocked_; }
    bool Terminal() const { return terminal_; }
    bool Pending() const { return phase_ != Phase::Idle; }

private:
    enum class Phase : uint8_t { Idle, Pressing, Waiting, Releasing };
    static bool Elapsed(uint64_t now, uint64_t start, uint64_t delay) {
        return now >= start && now - start >= delay;
    }
    bool Bump(uint64_t& value) {
        if (value == std::numeric_limits<uint64_t>::max()) {
            HostLost();
            return false;
        }
        ++value;
        return true;
    }
    void Block() {
        if (!blocked_) {
            blocked_ = true;
            disconnect_requested_ = false;
        }
        phase_ = Phase::Idle;
    }

    Adapter& adapter_;
    Clock& clock_;
    HidLink link_{};
    uint64_t last_link_epoch_ = 0;
    uint64_t page_generation_ = 0;
    uint64_t readiness_generation_ = 0;
    uint64_t timer_start_ = 0;
    uint64_t disconnect_start_ = 0;
    uint8_t timer_delay_ = 0;
    uint8_t ready_ = 0;
    uint8_t attempts_ = 0;
    HidReport report_ = HidReport::Keyboard;
    Phase phase_ = Phase::Idle;
    bool active_ = false;
    bool connected_ = false;
    bool blocked_ = false;
    bool terminal_ = false;
    bool host_lost_ = false;
    bool in_adapter_ = false;
    bool disconnect_requested_ = false;
};

}  // namespace stopwatch_ble
