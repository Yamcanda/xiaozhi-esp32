// Schedule-driven test of the actual backend, not a proposed serialization fix.
// The bounded host FIFO is a model: a queued item is a chosen callback boundary,
// not necessarily an individual NimBLE NPL event. The backend worker is real
// production code; its fake IDF calls and controller are not real NimBLE/radio.
#include <cassert>
#include <condition_variable>
#include <cstdio>
#include <mutex>
#include <string>
#include <thread>

#include "stopwatch_ble_backend_stubs.h"
#include "stopwatch_ble_host_fifo_model.h"
#include "stopwatch_ble_remote.cc"

using namespace StopwatchBleRemote;
using host_fifo_model::Event;
using host_fifo_model::PutState;
using host_fifo_model::Queue;

namespace {
std::mutex mu;
std::condition_variable cv;
bool waiting = false, resume = false, quitting = false;
struct Done {};
std::thread worker;

void idle() {
    std::unique_lock<std::mutex> lock(mu);
    waiting = true;
    cv.notify_all();
    cv.wait(lock, [] { return resume || quitting; });
    if (quitting)
        throw Done{};
    resume = false;
    waiting = false;
}
void start() {
    fake::idle = idle;
    assert(Start());
    worker = std::thread([] {
        try {
            Worker(nullptr);
        } catch (const Done&) {
        }
    });
    {
        std::unique_lock<std::mutex> lock(mu);
        cv.wait(lock, [] { return waiting; });
    }
    assert(ble_hs_cfg.sync_cb);
    ble_hs_cfg.sync_cb();
    std::unique_lock<std::mutex> lock(mu);
    resume = true;
    cv.notify_all();
    cv.wait(lock, [] { return !resume && waiting; });
    assert(GetState() == State::Advertising);
}
void step() {
    std::unique_lock<std::mutex> lock(mu);
    resume = true;
    cv.notify_all();
    cv.wait(lock, [] { return !resume && waiting; });
}
void finish() {
    {
        std::lock_guard<std::mutex> lock(mu);
        quitting = true;
        cv.notify_all();
    }
    worker.join();
}
ble_addr_t addr(uint8_t id) {
    ble_addr_t a{};
    a.val[5] = id;
    return a;
}
constexpr uint16_t link = 7;
// fake::desc is the host-visible connection database used by conn_find. The
// independent controller snapshot may change before any host callback runs.
ble_gap_conn_desc controller;
void controller_connect(uint8_t peer) {
    controller = {};
    controller.conn_handle = link;
    controller.peer_id_addr = addr(peer);
    controller.sec_state.encrypted = true;
    controller.sec_state.bonded = true;
}
void host_connect() {
    fake::connected = true;
    fake::advertising = false;
    fake::desc = controller;
    ble_gap_event e{};
    e.type = BLE_GAP_EVENT_CONNECT;
    e.connect.conn_handle = link;
    GapEvent(&e, nullptr);
}
void host_disconnect() {
    fake::connected = false;
    ble_gap_event e{};
    e.type = BLE_GAP_EVENT_DISCONNECT;
    e.disconnect.conn.conn_handle = link;
    GapEvent(&e, nullptr);
}
void host_encryption() {
    ble_gap_event e{};
    e.type = BLE_GAP_EVENT_ENC_CHANGE;
    e.enc_change.conn_handle = link;
    GapEvent(&e, nullptr);
}
void host_subscribe(bool enabled) {
    ble_gap_event e{};
    e.type = BLE_GAP_EVENT_SUBSCRIBE;
    e.subscribe.conn_handle = link;
    e.subscribe.attr_handle = s_keyboard_handle;
    e.subscribe.cur_notify = enabled;
    GapEvent(&e, nullptr);
}
void put(Queue& q, Event& e) {
    auto p = q.begin_put(e);
    assert(p.state == PutState::Enqueued);
    q.finish_put(p);
}
void ready(Queue& q) {
    fake::bonds.push_back(addr(1));
    fake::bonds.push_back(addr(2));
    controller_connect(1);
    Event connect{"connect", host_connect};
    Event encrypt{"encrypt", host_encryption};
    Event subscribe{"subscribe", [] { host_subscribe(true); }};
    put(q, connect);
    put(q, encrypt);
    put(q, subscribe);
    assert(!HasConnection());  // FIFO admission alone does not dispatch.
    q.dispatch_one();
    q.dispatch_one();
    q.dispatch_one();
    assert(GetState() == State::Connected);
    step();
}
void expect_press_release(uint8_t peer) {
    assert(fake::notifications.size() == 2);
    const auto& press = fake::notifications[0];
    const auto& release = fake::notifications[1];
    assert(press.conn == link && release.conn == link);
    assert(press.handle == s_keyboard_handle && release.handle == s_keyboard_handle);
    assert(press.has_recipient && fake::same_addr(press.recipient, addr(peer)));
    assert(release.has_recipient && fake::same_addr(release.recipient, addr(peer)));
    assert(press.bytes == std::vector<uint8_t>({0, 0, 0x4f, 0, 0, 0, 0, 0}));
    assert(release.bytes == std::vector<uint8_t>(8, 0));
}
void baseline() {
    Queue q(3);
    start();
    ready(q);
    assert(SendPptNext());
    assert(fake::notifications.empty());
    step();
    expect_press_release(1);
}
void bounded() {
    Queue q(3);
    start();
    ready(q);
    int dispatched = 0;
    Event a{"a", [&] { assert(dispatched++ == 0); }};
    Event b{"b", [&] { assert(dispatched++ == 1); }};
    Event c{"c", [&] { assert(dispatched++ == 2); }};
    Event d{"d", [&] { assert(dispatched++ == 3); }};
    put(q, a);
    put(q, b);
    put(q, c);
    auto blocked = q.begin_put(d);
    assert(blocked.state == PutState::Blocked && q.size() == 3);
    assert(SendPptNext());
    step();  // Independent model FIFO; this does not test real NPL wakeups.
    expect_press_release(1);
    assert(dispatched == 0);
    q.dispatch_one();
    q.admit(blocked);
    q.finish_put(blocked);
    q.dispatch_one();
    q.dispatch_one();
    q.dispatch_one();
    assert(dispatched == 4 && q.size() == 0);
}
void reconnect_before_worker() {
    Queue q(3);
    start();
    ready(q);
    assert(SendPptNext());
    controller_connect(2);
    Event disconnect{"disconnect", host_disconnect};
    Event connect{"connect", host_connect};
    put(q, disconnect);
    put(q, connect);
    q.dispatch_one();
    q.dispatch_one();
    host_encryption();
    host_subscribe(true);
    step();
    assert(fake::notifications.empty());
    assert(SendPptNext());
    step();
    expect_press_release(2);
}
void synchronous_callback() {
    Queue q(3);
    start();
    ready(q);
    // Synthetic nested callback injection exercises the backend's epoch gate;
    // it is not evidence this exact nested GAP sequence occurs in NimBLE.
    Event outer{"outer", [&] {
                    host_subscribe(false);
                    assert(!SendPptNext());
                    host_subscribe(true);
                }};
    assert(SendPptNext());
    put(q, outer);
    q.dispatch_one();
    step();
    assert(fake::notifications.empty());  // Epoch invalidates the accepted key.
    assert(SendPptNext());
    step();
    expect_press_release(1);
}
// Expected-failing invariant: host-visible disconnect/reconnect can run after
// the backend's final check but before its notification call resolves the
// reused handle. The hook deliberately dispatches actual production callbacks.
int host_visible_race() {
    Queue q(3);
    start();
    ready(q);
    assert(SendPptNext());
    controller_connect(2);
    Event disconnect{"disconnect", host_disconnect};
    Event connect{"connect", host_connect};
    put(q, disconnect);
    put(q, connect);
    bool injected = false;
    fake::before_notify = [&] {
        assert(!injected);
        injected = true;
        q.dispatch_one();
        q.dispatch_one();
        host_encryption();
        host_subscribe(true);
    };
    step();
    fake::before_notify = {};
    assert(injected && q.size() == 0);
    assert(GetState() == State::Connected);
    if (!fake::notifications.empty() && fake::notifications[0].has_recipient &&
        fake::same_addr(fake::notifications[0].recipient, addr(2)) &&
        fake::notifications[0].bytes == std::vector<uint8_t>({0, 0, 0x4f, 0, 0, 0, 0, 0}) &&
        fake::notifications.size() == 1) {
        std::fprintf(
            stderr,
            "KNOWN_DEFECT: host-visible replacement received stale press without release\n");
        return 42;
    }
    assert(fake::notifications.empty());
    return 0;
}
// These injections model a host callback on another task between the worker's
// check and the handle-specific SDK call. They do not assert nested NPL
// dispatch or that a particular controller permits handle reuse this quickly.
int handle_specific_race(bool security) {
    Queue q(3);
    start();
    ready(q);
    fake::security_request_links.clear();
    fake::terminated_links.clear();
    if (security) {
        host_disconnect();
        controller_connect(1);
        host_connect();
    } else {
        assert(Disconnect());
    }
    controller_connect(2);
    Event disconnect{"disconnect", host_disconnect};
    Event connect{"connect", host_connect};
    put(q, disconnect);
    put(q, connect);
    bool injected = false;
    auto replace_link = [&] {
        injected = true;
        q.dispatch_one();
        q.dispatch_one();
    };
    if (security)
        fake::before_security = replace_link;
    else
        fake::before_terminate = replace_link;
    step();
    fake::before_security = {};
    fake::before_terminate = {};
    assert(injected && q.size() == 0);
    const auto& calls = security ? fake::security_request_links : fake::terminated_links;
    assert(!calls.empty());
    const bool leaked = calls[0].conn == link && calls[0].has_recipient &&
                        fake::same_addr(calls[0].recipient, addr(2));
    if (leaked) {
        std::fprintf(stderr,
                     security ? "KNOWN_DEFECT: stale security request targeted replacement peer\n"
                              : "KNOWN_DEFECT: stale termination targeted replacement peer\n");
        return 42;
    }
    return 0;
}

// A pending controller connection from an old, still-open advertisement can
// reach the host only after a fresh pairing request opens a new window. A
// successful adv_stop is deliberately not modeled as a connection barrier.
// This characterizes the current admission rule, not a radio feasibility proof.
void delayed_connect_crosses_pair_window() {
    Queue q(3);
    start();
    assert(BeginPairing());
    step();
    assert(IsPairing() && fake::adv_params.filter_policy == BLE_HCI_ADV_FILT_NONE);
    Deactivate();
    assert(Activate() && !IsPairing());
    controller_connect(9);  // Controller admitted while old open advertising persists.
    Event connect{"connect", host_connect};
    put(q, connect);  // CONNECT not yet visible to the backend.
    assert(BeginPairing());
    step();
    assert(IsPairing() && q.size() == 1);
    q.dispatch_one();
    assert(HasConnection() && !s_link_blocked && fake::terminated.empty());
}

// Controller handle reuse is a distinct schedule: pending host callbacks do not
// yet reflect the controller. Resolve only the notify recipient against the
// controller snapshot; restore the host database immediately after resolution.
int controller_leads_host() {
    Queue q(3);
    start();
    ready(q);
    assert(SendPptNext());
    controller_connect(2);
    Event disconnect{"disconnect", host_disconnect};
    Event connect{"connect", host_connect};
    put(q, disconnect);
    put(q, connect);
    assert(fake::same_addr(fake::desc.peer_id_addr, addr(1)));
    // The existing stub resolves recipient after this hook, so publish the
    // controller view there. No host GAP callbacks are dispatched until later.
    const ble_gap_conn_desc host_view = fake::desc;
    fake::before_notify = [&] { fake::desc = controller; };
    // The worker delays between press and release, allowing the host database
    // to be restored before the release's security and connection checks.
    fake::delay = [&] { fake::desc = host_view; };
    step();
    fake::before_notify = {};
    fake::delay = {};
    fake::desc = host_view;
    // Resolving the handle against a replacement controller link is a defect,
    // even when the fake host later accepts both the press and release. This
    // adversarial model does not establish that hardware permits the schedule.
    const bool leaked = !fake::notifications.empty() && fake::notifications[0].has_recipient &&
                        fake::same_addr(fake::notifications[0].recipient, addr(2));
    if (leaked)
        expect_press_release(2);
    else
        assert(fake::notifications.empty());
    assert(q.size() == 2 && s_connection.load() == link);
    assert(fake::same_addr(fake::desc.peer_id_addr, addr(1)));
    q.dispatch_one();
    q.dispatch_one();
    assert(q.size() == 0);
    if (leaked) {
        std::fprintf(stderr, "KNOWN_DEFECT: controller replacement received stale HID report\n");
        return 42;
    }
    return 0;
}
}  // namespace

int main(int argc, char** argv) {
    if (argc != 2)
        return 2;
    std::string name(argv[1]);
    int result = 0;
    if (name == "baseline")
        baseline();
    else if (name == "bounded")
        bounded();
    else if (name == "reconnect-first")
        reconnect_before_worker();
    else if (name == "synchronous")
        synchronous_callback();
    else if (name == "host-visible-race")
        result = host_visible_race();
    else if (name == "security-reuse")
        result = handle_specific_race(true);
    else if (name == "terminate-reuse")
        result = handle_specific_race(false);
    else if (name == "delayed-connect-pair")
        delayed_connect_crosses_pair_window();
    else if (name == "controller-leads")
        result = controller_leads_host();
    else
        return 2;
    finish();
    return result;
}
