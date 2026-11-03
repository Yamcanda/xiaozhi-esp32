// Standalone contract tests for the host FIFO scheduling model and a small
// hypothetical host-serialized HID dispatcher. This does not compile or test
// the production backend and is not an implementation of NimBLE.
#include "stopwatch_ble_host_fifo_model.h"
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <string>
#include <vector>

using namespace host_fifo_model;

struct Link {
    bool connected = false;
    bool subscribed = false;
    int handle = 1;
    int peer = 0;
    unsigned generation = 0;
};
struct Report {
    int peer;
    bool pressed;
};

// Deliberately minimal prototype: the selected link transitions and Notify
// operations execute in host callbacks. The producer snapshots tokens; those
// callbacks recheck them. This models neither controller-side state nor actual
// notification delivery. Real code additionally needs synchronization,
// lifecycle, error/retry, transport, and release timing design.
struct Dispatcher {
    Queue queue{8};
    Link link;
    bool active = true;
    unsigned page_generation = 1;
    std::vector<Report> reports;
    std::vector<std::string> actions;
    // Unlike HCI disconnect/connect, the SDK can invoke NOTIFY_TX as part of
    // ble_gatts_notify_custom. Model this separate synchronous callback.
    std::function<void()> notify_tx;

    void connect(int peer) {
        ++link.generation;
        link.connected = link.subscribed = true;
        link.peer = peer;
        actions.push_back("connect:" + std::to_string(peer));
    }
    void disconnect() {
        actions.push_back("disconnect:" + std::to_string(link.peer));
        link.connected = link.subscribed = false;
        ++link.generation;
    }
    void deactivate() {
        active = false;
        ++page_generation;
    }
    void activate() {
        active = true;
        ++page_generation;
    }
    bool valid(unsigned generation) const {
        return link.connected && link.subscribed && generation == link.generation;
    }
    void press(unsigned generation, unsigned page) {
        if (active && page == page_generation && valid(generation)) {
            actions.push_back("press:" + std::to_string(link.peer));
            reports.push_back({link.peer, true});
            if (notify_tx)
                notify_tx();
        }
    }
    void release(unsigned generation) {
        if (valid(generation)) {
            actions.push_back("release:" + std::to_string(link.peer));
            reports.push_back({link.peer, false});
        }
    }
};

// Convenience only where the scenario guarantees capacity. A host callback
// must not assume this helper models a full queue or a nonblocking real put.
static void post(Queue& queue, Event& event) {
    auto put = queue.begin_put(event);
    assert(put.state == PutState::Enqueued);
    queue.finish_put(put);
}

static void fifo_and_duplicate() {
    Queue q(3);
    std::vector<int> calls;
    Event a{"a", [&] { calls.push_back(1); }};
    Event b{"b", [&] { calls.push_back(2); }};
    post(q, a);
    auto duplicate = q.begin_put(a);
    assert(duplicate.state == PutState::Returned && q.size() == 1);
    post(q, b);
    q.dispatch_one();
    assert(!a.queued && b.queued);
    // The queue flag is cleared on get, so the same event may be posted again.
    post(q, a);
    q.dispatch_one();
    q.dispatch_one();
    assert((calls == std::vector<int>{1, 2, 1}));
}

static void blocked_put_and_early_callback() {
    Queue q(1);
    std::vector<std::string> calls;
    Event first{"first", [&] { calls.push_back("first"); }};
    Event second{"second", [&] { calls.push_back("second"); }};
    post(q, first);
    auto blocked = q.begin_put(second);
    assert(blocked.state == PutState::Blocked && second.queued);
    auto duplicate = q.begin_put(second);
    assert(duplicate.state == PutState::Returned && q.size() == 1);
    q.dispatch_one();
    q.admit(blocked);
    // A higher priority host can dequeue and complete before xQueueSendToBack
    // returns to the producer; callbacks must not depend on post-return setup.
    q.dispatch_one();
    assert(blocked.state == PutState::Enqueued && !second.queued);
    q.finish_put(blocked);
    assert((calls == std::vector<std::string>{"first", "second"}));
    assert((q.trace == std::vector<std::string>{
        "put:first", "enqueue:first", "return:first", "put:second", "blocked:second",
        "put:second", "duplicate:second", "begin:first", "end:first", "enqueue:second",
        "begin:second", "end:second", "return:second"}));
}

static void queued_dispatch_is_serial() {
    Queue q(2);
    std::vector<int> calls;
    Event gap{"gap", [&] { calls.push_back(3); }};
    Event send{"send", [&] {
        calls.push_back(1);
        post(q, gap);  // external event is queued, not invoked by Notify
        calls.push_back(2);
    }};
    post(q, send);
    q.dispatch_one();
    assert((calls == std::vector<int>{1, 2}));
    q.dispatch_one();
    assert((calls == std::vector<int>{1, 2, 3}));
}

// A synchronous callback is not another Queue::dispatch_one; it can change
// host-visible state while a queued callback is still on the stack.
static void synchronous_gap_can_reenter_queued_callback() {
    Dispatcher d;
    d.connect(10);
    unsigned generation = d.link.generation, page = d.page_generation;
    d.notify_tx = [&] { d.disconnect(); };
    Event press{"press", [&] {
        d.press(generation, page);
        assert(!d.link.connected);  // The synchronous callback already ran.
    }};
    post(d.queue, press);
    d.queue.dispatch_one();
    assert((d.actions == std::vector<std::string>{"connect:10", "press:10", "disconnect:10"}));
}

// begin_put is split-phase, so the model returns Blocked rather than actually
// suspending the host stack. A real infinite-wait put here cannot return until
// the host drains the queue, but that same host is stuck inside the callback.
static void host_put_to_full_queue_can_deadlock() {
    Queue q(1);
    Event occupying{"occupying", [] {}};
    Event target{"target", [] {}};
    Event producer{"producer", [&] {
        post(q, occupying);
        auto blocked = q.begin_put(target);
        assert(blocked.state == PutState::Blocked && q.size() == 1 && target.queued);
        // Do not admit it here: no other modeled host can drain the FIFO.
    }};
    post(q, producer);
    q.dispatch_one();  // Simulation returns; a blocking put would not.
    assert(q.size() == 1 && target.queued);
}

// The controller can reuse a numeric handle before the old disconnect and new
// connect reach the host. This independent toy controller demonstrates that a
// valid host generation alone does not establish the recipient of a send.
static void controller_reuse_can_precede_host_callbacks() {
    Dispatcher d;
    d.connect(10);
    const unsigned old = d.link.generation, page = d.page_generation;
    int controller_handle = d.link.handle;
    int controller_peer = 20;  // Controller reused the handle; host still sees 10.
    assert(d.valid(old) && d.link.peer == 10 && controller_handle == d.link.handle);
    d.press(old, page);
    assert(d.reports.size() == 1 && d.reports[0].peer == 10);
    // reports records host intent only, not delivery to the controller peer.
    assert(controller_peer != d.reports[0].peer);
}

static void disconnect_before_press() {
    Dispatcher d;
    d.connect(10);
    unsigned old = d.link.generation, page = d.page_generation;
    Event disconnect{"disconnect", [&] { d.disconnect(); }};
    Event connect{"connect", [&] { d.connect(20); }};
    Event press{"press", [&] { d.press(old, page); }};
    post(d.queue, disconnect);
    post(d.queue, connect);
    post(d.queue, press);
    d.queue.dispatch_one();
    d.queue.dispatch_one();
    d.queue.dispatch_one();
    assert(d.link.handle == 1 && d.link.peer == 20 && d.reports.empty());
}

static void press_before_disconnect_and_release_after_reuse() {
    Dispatcher d;
    d.connect(10);
    unsigned old = d.link.generation, page = d.page_generation;
    Event disconnect{"disconnect", [&] { d.disconnect(); }};
    Event connect{"connect", [&] { d.connect(20); }};
    Event press{"press", [&] {
        d.press(old, page);
        // New GAP work is pending while this host callback runs; it cannot
        // preempt the press on this modeled dispatcher.
        post(d.queue, disconnect);
        post(d.queue, connect);
    }};
    Event release{"release", [&] { d.release(old); }};
    post(d.queue, press);
    d.queue.dispatch_one();
    assert(d.reports.size() == 1 && d.reports[0].peer == 10 && d.reports[0].pressed);
    post(d.queue, release);
    d.queue.dispatch_one();
    d.queue.dispatch_one();
    d.queue.dispatch_one();
    assert(d.link.handle == 1 && d.link.peer == 20 && d.reports.size() == 1);
    assert((d.actions == std::vector<std::string>{"connect:10", "press:10", "disconnect:10", "connect:20"}));
}

static void page_tokens_and_committed_release() {
    Dispatcher d;
    d.connect(10);
    unsigned old = d.link.generation, page = d.page_generation;
    Event stale{"stale", [&] { d.press(old, page); }};
    post(d.queue, stale);
    d.deactivate();
    d.activate();
    d.queue.dispatch_one();
    assert(d.reports.empty());
    page = d.page_generation;
    Event press{"press", [&] { d.press(old, page); }};
    Event release{"release", [&] { d.release(old); }};
    post(d.queue, press);
    d.queue.dispatch_one();
    d.deactivate();
    post(d.queue, release);
    d.queue.dispatch_one();
    assert(d.reports.size() == 2 && d.reports[0].peer == 10 && d.reports[0].pressed &&
           d.reports[1].peer == 10 && !d.reports[1].pressed);
}

// A deliberately incomplete bounded sketch, not a functioning architecture.
// UI only writes into a fixed-size mailbox; a worker may block posting a
// persistent wake event. No retry/pump is implemented: accepted commands can
// stall, including after a release. Tests can explicitly invoke worker steps.
// This sequential simulation assumes atomic mailbox and wake transitions; it
// does not establish correctness, liveness, or actual UI responsiveness.
struct BoundedExample {
    static constexpr std::size_t kCapacity = 3;
    Queue host{1};
    Dispatcher hid;
    std::deque<unsigned> commands;
    bool page_active = true;
    bool stopped = false;
    bool link_blocked = false;
    bool press_in_flight = false;
    unsigned press_link = 0;
    unsigned accepted = 0;
    unsigned completed = 0;
    bool wake_owned = false;  // true from before begin_put through callback
    Event wake{"wake", [this] { on_wake(); }};  // lifetime covers reset and queued pointers

    BoundedExample() { hid.connect(10); }
    bool ui_send() {
        if (!page_active || stopped || link_blocked || commands.size() == kCapacity)
            return false;
        commands.push_back(hid.link.generation);
        ++accepted;
        return true;
    }
    void exit_page(bool stop) {
        page_active = false;
        stopped |= stop;
        commands.clear();
    }
    void on_wake() {
        wake_owned = false;
        if (commands.empty() || press_in_flight || !page_active || stopped || link_blocked)
            return;
        unsigned link = commands.front();
        commands.pop_front();
        if (!hid.valid(link))
            return;
        press_in_flight = true;  // publish before Notify's synchronous callback
        press_link = link;
        hid.press(link, hid.page_generation);
        ++completed;
    }
    Put worker_begin_wake() {
        assert(!wake_owned && !commands.empty());
        wake_owned = true;  // publish BEFORE put: callback may precede return
        return host.begin_put(wake);
    }
    void host_release(bool succeeds) {
        assert(press_in_flight);
        if (hid.valid(press_link)) {
            if (succeeds)
                hid.release(press_link);  // unconditional on page/stop
            else
                link_blocked = true;  // fail closed until disconnect
        }
        press_in_flight = false;
    }
    void reset() {
        // Invalidate logical work, never destroy or reinitialize the event while
        // the queue/put may hold its address. Reset itself runs on the host.
        hid.disconnect();
        commands.clear();
        page_active = false;
        stopped = true;
        if (press_in_flight)
            press_in_flight = false;  // old link is gone in this model
    }
};

static void bounded_ui_while_host_stalled_and_queue_full() {
    BoundedExample b;
    Event other{"other", [] {}};
    post(b.host, other);  // independent host event fills the host FIFO
    assert(b.ui_send());
    auto pending = b.worker_begin_wake();
    assert(pending.state == PutState::Blocked && b.wake.queued);
    for (int i = 0; i < 1000; ++i)
        b.ui_send();  // no host dispatch and no put from the UI
    assert(b.commands.size() == BoundedExample::kCapacity && b.accepted == 3);
    b.exit_page(true);  // even a saturated queue cannot prevent exit
    assert(b.commands.empty() && !b.ui_send());
    b.host.dispatch_one();
    b.host.admit(pending);
    b.host.dispatch_one();  // callback before put returns
    b.host.finish_put(pending);
    assert(!b.wake_owned && b.hid.reports.empty());
}

static void accepted_second_command_needs_explicit_pump() {
    BoundedExample b;
    assert(b.ui_send() && b.ui_send());
    auto first = b.worker_begin_wake();
    b.host.dispatch_one();
    b.host.finish_put(first);
    assert(b.accepted == 2 && b.completed == 1 && b.commands.size() == 1);
    b.host_release(true);
    // Nothing automatically posts another wake after release.
    assert(b.host.size() == 0 && !b.wake_owned && b.completed == 1 && b.commands.size() == 1);
    auto second = b.worker_begin_wake();  // Explicit, externally supplied pump step.
    b.host.dispatch_one();
    b.host.finish_put(second);
    assert(b.completed == 2 && b.commands.empty() && b.press_in_flight);
    b.host_release(true);
    assert(b.hid.reports.size() == 4);
}

static void in_flight_exit_release_or_block() {
    for (bool stop : {false, true}) {
        for (bool release_succeeds : {false, true}) {
            BoundedExample b;
            assert(b.ui_send());
            auto put = b.worker_begin_wake();
            b.host.dispatch_one();  // press committed before put returns
            b.host.finish_put(put);
            assert(b.press_in_flight && b.hid.reports.size() == 1);
            b.exit_page(stop);
            b.host_release(release_succeeds);
            assert(!b.press_in_flight);
            if (release_succeeds) {
                assert(!b.link_blocked && b.hid.reports.size() == 2 &&
                       !b.hid.reports.back().pressed);
            } else {
                assert(b.link_blocked && b.hid.reports.size() == 1);
                // Even after page reactivation, an unsafe link cannot accept input.
                b.page_active = true;
                assert(!b.ui_send());
            }
        }
    }
}

static void synchronous_notify_tx() {
    BoundedExample b;
    std::vector<std::string> order;
    b.hid.notify_tx = [&] {
        assert(b.press_in_flight && b.press_link == b.hid.link.generation);
        order.push_back("notify-tx");
    };
    assert(b.ui_send());
    auto put = b.worker_begin_wake();
    order.push_back("before-host-dispatch");
    b.host.dispatch_one();
    order.push_back("after-host-dispatch");
    b.host.finish_put(put);
    assert((order == std::vector<std::string>{"before-host-dispatch", "notify-tx",
                                              "after-host-dispatch"}));
    b.exit_page(false);
    b.host_release(true);
    assert(b.hid.reports.size() == 2 && !b.hid.reports.back().pressed);
}

// Only the lifetime of this stack-allocated sketch is tested: b remains alive
// until the blocked put returns and the wake callback completes. This does not
// model destruction, restart, or lifetime management of a production object.
static void sketch_reset_while_persistent_wake_is_blocked() {
    BoundedExample b;
    Event reset{"reset", [&] { b.reset(); }};
    post(b.host, reset);
    assert(b.ui_send());
    auto put = b.worker_begin_wake();
    assert(put.state == PutState::Blocked);
    Event* original = &b.wake;
    b.host.dispatch_one();
    assert(&b.wake == original && b.wake.queued);
    b.host.admit(put);
    b.host.dispatch_one();
    b.host.finish_put(put);
    assert(&b.wake == original && !b.wake.queued && !b.wake_owned && b.hid.reports.empty());
}

int main(int argc, char** argv) {
    assert(argc == 2);
    const std::string test = argv[1];
    if (test == "bounded-ui")
        bounded_ui_while_host_stalled_and_queue_full();
    else if (test == "exit-release")
        in_flight_exit_release_or_block();
    else if (test == "sketch-reset-blocked-wake")
        sketch_reset_while_persistent_wake_is_blocked();
    else if (test == "missing-pump")
        accepted_second_command_needs_explicit_pump();
    else if (test == "sync-gap")
        synchronous_gap_can_reenter_queued_callback();
    else if (test == "host-put-full")
        host_put_to_full_queue_can_deadlock();
    else if (test == "controller-reuse")
        controller_reuse_can_precede_host_callbacks();
    else if (test == "notify-tx")
        synchronous_notify_tx();
    else if (test == "fifo-duplicate")
        fifo_and_duplicate();
    else if (test == "blocked-put")
        blocked_put_and_early_callback();
    else if (test == "queued-dispatch-serial")
        queued_dispatch_is_serial();
    else if (test == "disconnect-first")
        disconnect_before_press();
    else if (test == "press-first")
        press_before_disconnect_and_release_after_reuse();
    else if (test == "page-generation")
        page_tokens_and_committed_release();
    else
        return 2;
}
