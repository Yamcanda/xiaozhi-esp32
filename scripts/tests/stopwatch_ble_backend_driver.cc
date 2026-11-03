// Exercises the production translation unit, with deterministic fake controller,
// clock, persistent store and worker wakeups. One process per scenario.
#include <cassert>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <string>
#include <thread>
#include "stopwatch_ble_backend_stubs.h"
#include "stopwatch_ble_remote.cc"

using namespace StopwatchBleRemote;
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
void launch() {
    fake::idle = idle;
    worker = std::thread([] {
        try {
            Worker(nullptr);
        } catch (const Done&) {
        }
    });
    std::unique_lock<std::mutex> lock(mu);
    cv.wait(lock, [] { return waiting; });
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
ble_addr_t address(uint8_t last, uint8_t type = BLE_ADDR_PUBLIC) {
    ble_addr_t a{};
    a.type = type;
    a.val[5] = last;
    return a;
}
void start() {
    assert(Start());
    launch();
    assert(ble_hs_cfg.sync_cb && ble_hs_cfg.reset_cb);
    ble_hs_cfg.sync_cb();
    step();
    assert(GetState() == State::Advertising);
}
void connect(uint16_t id, ble_addr_t a) {
    fake::advertising = false;
    fake::connected = true;
    fake::desc = {};
    fake::desc.conn_handle = id;
    fake::desc.peer_id_addr = a;
    ble_gap_event e{};
    e.type = BLE_GAP_EVENT_CONNECT;
    e.connect.conn_handle = id;
    GapEvent(&e, nullptr);
}
void disconnect_event(uint16_t id) {
    if (fake::desc.conn_handle == id)
        fake::connected = false;
    ble_gap_event e{};
    e.type = BLE_GAP_EVENT_DISCONNECT;
    e.disconnect.conn.conn_handle = id;
    GapEvent(&e, nullptr);
}
void encrypt(uint16_t id, bool encrypted, bool bonded, int status = 0) {
    if (fake::desc.conn_handle == id) {
        fake::desc.sec_state.encrypted = encrypted;
        fake::desc.sec_state.bonded = bonded;
    }
    ble_gap_event e{};
    e.type = BLE_GAP_EVENT_ENC_CHANGE;
    e.enc_change.conn_handle = id;
    e.enc_change.status = status;
    GapEvent(&e, nullptr);
}
void subscribe(uint16_t id, uint16_t attr, bool enabled) {
    ble_gap_event e{};
    e.type = BLE_GAP_EVENT_SUBSCRIBE;
    e.subscribe.conn_handle = id;
    e.subscribe.attr_handle = attr;
    e.subscribe.cur_notify = enabled;
    GapEvent(&e, nullptr);
}
void control(std::initializer_list<uint8_t> value, int expected = 0) {
    os_mbuf mb{std::vector<uint8_t>(value)};
    ble_gatt_access_ctxt ctx{BLE_GATT_ACCESS_OP_WRITE_CHR, &mb};
    assert(Access(0, 0, &ctx, reinterpret_cast<void*>(4)) == expected);
}
void ready(uint16_t id = 1) {
    fake::bonds.push_back(address(1));
    connect(id, address(1));
    step();
    encrypt(id, true, true);
    subscribe(id, s_keyboard_handle, true);
    subscribe(id, s_consumer_handle, true);
    subscribe(id, s_touch_handle, true);
    assert(GetState() == State::Connected);
}
void expect_key(uint16_t handle, std::initializer_list<uint8_t> bytes) {
    assert(fake::notifications.size() == 2);
    assert(fake::notifications[0].handle == handle &&
           fake::notifications[0].bytes == std::vector<uint8_t>(bytes));
    assert(fake::notifications[1].handle == handle &&
           fake::notifications[1].bytes == std::vector<uint8_t>(bytes.size(), 0));
    fake::notifications.clear();
}
void pairing() {
    fake::bonds.push_back(address(7));
    start();
    assert(fake::adv_params.filter_policy == BLE_HCI_ADV_FILT_CONN);
    assert(fake::adv_params.disc_mode == BLE_GAP_DISC_MODE_NON);
    assert(fake::whitelist.size() == 1 && fake::same_addr(fake::whitelist[0], address(7)));
    connect(1, address(9));
    assert(fake::terminated == std::vector<uint16_t>{1});
    disconnect_event(1);
    step();
    assert(BeginPairing());
    step();
    assert(IsPairing() && fake::adv_params.filter_policy == BLE_HCI_ADV_FILT_NONE);
    assert(fake::adv_params.disc_mode == BLE_GAP_DISC_MODE_GEN);
    connect(3, address(9));
    assert(fake::terminated.size() == 1);  // Unknown peer admitted only during pairing.
    disconnect_event(3);
    step();
    fake::now_us += 59999000;
    assert(IsPairing());
    fake::now_us += 1000;
    assert(!IsPairing());
    step();
    assert(fake::adv_params.filter_policy == BLE_HCI_ADV_FILT_CONN);
    assert(fake::adv_params.disc_mode == BLE_GAP_DISC_MODE_NON);
    connect(2, address(7, BLE_ADDR_PUBLIC_ID));
    assert(fake::terminated.size() == 1);  // identity addresses normalize before lookup
    step();
    assert(fake::security_requests.back() == 2);
    ble_gap_event repeat{};
    repeat.type = BLE_GAP_EVENT_REPEAT_PAIRING;
    assert(!RepeatPairingRejected());
    assert(GapEvent(&repeat, nullptr) == BLE_GAP_REPEAT_PAIRING_IGNORE);
    assert(RepeatPairingRejected() && fake::bonds.size() == 1);
    disconnect_event(2);
    step();
    assert(RepeatPairingRejected());
    assert(BeginPairing());
    step();
    assert(RepeatPairingRejected() && fake::bonds.size() == 1);
    connect(3, address(7));
    encrypt(3, true, true);
    assert(!RepeatPairingRejected() && fake::bonds.size() == 1);
}
void pairing_wrap() {
    // 60 seconds before the uint32_t millisecond counter wraps, the natural
    // deadline is zero, which is reserved for a closed window.
    fake::now_us = (int64_t{1} << 32) * 1000 - 60000000;
    start();
    assert(BeginPairing());
    step();
    assert(s_pair_deadline_ms == 1 && IsPairing());
    fake::now_us += 60000000;
    assert(IsPairing());  // sentinel collision extends this window by 1 ms
    fake::now_us += 1000;
    assert(!IsPairing());
    step();
    assert(s_pair_deadline_ms == 0 && fake::adv_params.filter_policy == BLE_HCI_ADV_FILT_CONN);

    // An ordinary nonzero deadline spanning the wrap still expires on time.
    fake::now_us = (int64_t{2} << 32) * 1000 - 30000000;
    assert(BeginPairing());
    step();
    assert(s_pair_deadline_ms == 30000 && IsPairing());
    fake::now_us += 59999000;
    assert(IsPairing());
    fake::now_us += 1000;
    assert(!IsPairing());
    step();
    assert(s_pair_deadline_ms == 0 && fake::adv_params.filter_policy == BLE_HCI_ADV_FILT_CONN);
}
void touch_descriptor() {
    start();
    // Parse short HID items rather than compare a copy of the descriptor.
    unsigned page = 0, id = 0, size = 0, count = 0, offset = 0;
    int32_t minimum = 0, maximum = 0;
    std::vector<unsigned> usages;
    std::vector<std::pair<unsigned, unsigned>> collections;
    bool touchscreen = false, finger = false, tip = false, padding = false, contact_id = false,
         xy = false;
    for (size_t i = 0; i < sizeof(kReportMap);) {
        const uint8_t prefix = kReportMap[i++];
        assert(prefix != 0xfe);
        unsigned n = prefix & 3;
        if (n == 3)
            n = 4;
        assert(i + n <= sizeof(kReportMap));
        uint32_t value = 0;
        for (unsigned j = 0; j < n; ++j)
            value |= uint32_t{kReportMap[i++]} << (8 * j);
        const unsigned type = (prefix >> 2) & 3, tag = prefix >> 4;
        if (type == 1) {
            if (tag == 0)
                page = value;
            if (tag == 1)
                minimum = n && (value & (1u << (n * 8 - 1)))
                              ? static_cast<int32_t>(value | (0xffffffffu << (n * 8)))
                              : static_cast<int32_t>(value);
            if (tag == 2)
                maximum = static_cast<int32_t>(value);
            if (tag == 7)
                size = value;
            if (tag == 8)
                id = value;
            if (tag == 9)
                count = value;
        } else if (type == 2 && tag == 0) {
            usages.push_back(value);
        } else if (type == 0) {
            if (tag == 10) {
                assert(!usages.empty());
                collections.emplace_back(page, usages.back());
                if (page == 0x0d) {
                    touchscreen |= usages.back() == 4 && value == 1;
                    finger |= id == 3 && usages.back() == 0x22 && value == 2 &&
                              collections.size() == 2 &&
                              collections[0] == std::make_pair(0x0du, 4u);
                }
            } else if (tag == 12) {
                assert(!collections.empty());
                collections.pop_back();
            }
            if (tag == 8 && id == 3) {
                assert(collections.size() == 2 && collections[0] == std::make_pair(0x0du, 4u) &&
                       collections[1] == std::make_pair(0x0du, 0x22u));
                if (offset == 0) {
                    tip = page == 0x0d && usages == std::vector<unsigned>{0x42} && size == 1 &&
                          count == 1 && minimum == 0 && maximum == 1 && value == 2;
                } else if (offset == 1) {
                    padding = size == 7 && count == 1 && value == 3;
                } else if (offset == 8) {
                    contact_id = page == 0x0d && usages == std::vector<unsigned>{0x51} &&
                                 size == 8 && count == 1 && minimum == 0 && maximum == 1 &&
                                 value == 2;
                } else if (offset == 16) {
                    xy = page == 1 && usages == std::vector<unsigned>({0x30, 0x31}) && size == 16 &&
                         count == 2 && minimum == 0 && maximum == 32767 && value == 2;
                }
                offset += size * count;
            }
            usages.clear();
        }
    }
    assert(collections.empty());
    assert(touchscreen && finger && tip && padding && contact_id && xy && offset == 48);
    const auto* chars = s_services[0].characteristics;
    assert(chars[5].uuid && chars[5].uuid->value == 0x2a4d && !chars[6].uuid);
    assert(chars[5].flags ==
           (BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_READ_ENC | BLE_GATT_CHR_F_NOTIFY));
    assert(chars[5].val_handle == &s_touch_handle && s_touch_handle != s_keyboard_handle &&
           s_touch_handle != s_consumer_handle);
    const auto* descriptor = chars[5].descriptors;
    assert(descriptor[0].uuid && descriptor[0].uuid->value == 0x2908 && !descriptor[1].uuid);
    assert(descriptor[0].att_flags == (BLE_ATT_F_READ | BLE_ATT_F_READ_ENC));
    os_mbuf reference{};
    ble_gatt_access_ctxt ref_ctx{BLE_GATT_ACCESS_OP_READ_DSC, &reference};
    assert(descriptor[0].access_cb(0, 0, &ref_ctx, descriptor[0].arg) == 0);
    assert(reference.bytes == std::vector<uint8_t>({3, 1}));
    os_mbuf report{};
    ble_gatt_access_ctxt report_ctx{BLE_GATT_ACCESS_OP_READ_CHR, &report};
    assert(chars[5].access_cb(0, 0, &report_ctx, chars[5].arg) == 0);
    assert(report.bytes == std::vector<uint8_t>(6, 0));
}

std::vector<std::vector<uint8_t>> touch_frames(std::initializer_list<uint16_t> ys) {
    std::vector<std::vector<uint8_t>> frames;
    for (uint16_t y : ys)
        frames.push_back({1, 0, 0, 64, static_cast<uint8_t>(y), static_cast<uint8_t>(y >> 8)});
    assert(!frames.empty());
    frames.push_back(frames.back());
    frames.back()[0] = 0;
    return frames;
}
const std::vector<std::vector<uint8_t>> kSwipeUpFrames =
    touch_frames({18022, 17367, 16712, 16056, 15401, 14745, 14090, 13435, 12779, 12124, 11468});
const std::vector<std::vector<uint8_t>> kSwipeDownFrames =
    touch_frames({11468, 12123, 12778, 13434, 14089, 14745, 15400, 16055, 16711, 17366, 18022});
const std::vector<std::vector<uint8_t>> kTapFrames = touch_frames({16384});

void touch_abort() {
    start();
    ready();
    // Exercise cancellation both early and late in a committed swipe; queued
    // contacts must not run after cancellation, page exit, or Stop.
    for (int scenario = 0; scenario < 5; ++scenario) {
        if (scenario >= 2) {
            assert(Activate());
            step();
        }
        assert(SendSwipeUp() && SendSwipeDown());
        fake::delay_ticks.clear();
        unsigned delays = 0;
        fake::delay = [&] {
            if (++delays != (scenario % 2 == 0 ? 1U : 9U))
                return;
            fake::delay = nullptr;
            if (scenario < 2)
                CancelPendingKeys();
            else if (scenario < 4)
                Deactivate();
            else
                Stop();
        };
        step();
        assert(fake::delay_ticks == std::vector<int>(10, 10));
        assert(fake::notifications.size() == kSwipeUpFrames.size());
        for (size_t i = 0; i < kSwipeUpFrames.size(); ++i) {
            assert(fake::notifications[i].handle == s_touch_handle);
            assert(fake::notifications[i].bytes == kSwipeUpFrames[i]);
        }
        fake::notifications.clear();
    }
}

void touch_link_change() {
    start();
    ready();
    assert(SendSwipeUp());
    fake::delay = [] {
        fake::delay = nullptr;
        disconnect_event(1);
        connect(1, address(1));
        encrypt(1, true, true);
        subscribe(1, s_touch_handle, true);
    };
    step();
    assert(fake::notifications.size() == 1);  // No intentional frame for the replacement.
}

void touch_recovered_gate(bool suspend) {
    start();
    ready();
    assert(SendSwipeUp());
    fake::delay = [suspend] {
        fake::delay = nullptr;
        if (suspend) {
            control({0});
            control({1});
        } else {
            subscribe(1, s_touch_handle, false);
            subscribe(1, s_touch_handle, true);
        }
    };
    step();
    assert(fake::notifications.size() == 1);  // No move or release on a lost gate.
    assert(s_link_blocked && fake::terminated == std::vector<uint16_t>{1});
    assert(!SendSwipeUp());
}

void touch_release_gate_race(int mode) {
    start();
    ready();
    assert(SendSwipeUp());
    int calls = 0;
    fake::before_notify = [&] {
        if (++calls != 12)
            return;
        fake::before_notify = nullptr;
        if (mode == 0) {
            subscribe(1, s_touch_handle, false);
            subscribe(1, s_touch_handle, true);
        } else if (mode == 1) {
            control({0});
            control({1});
        } else {
            subscribe(1, s_touch_handle, false);
            disconnect_event(1);
            connect(1, address(1));
            encrypt(1, true, true);
            subscribe(1, s_touch_handle, true);
        }
    };
    step();
    assert(calls == 12 && fake::notifications.size() == 12);
    assert(fake::notifications.back().bytes[0] == 0);
    if (mode != 2) {
        assert(s_link_blocked && fake::terminated == std::vector<uint16_t>{1});
        assert(!SendSwipeUp());
    } else {
        assert(!s_link_blocked && fake::terminated.empty());
        assert(SendSwipePause());
    }
}

void touch_unsubscribe() {
    start();
    ready();
    assert(SendSwipeUp());
    fake::delay = [] {
        fake::delay = nullptr;
        subscribe(1, s_touch_handle, false);
    };
    step();
    assert(fake::notifications.size() == 1 && s_link_blocked);
    assert(fake::terminated == std::vector<uint16_t>{1});
    assert(!IsSwipeReady() && !SendSwipeUp());
}

void touch_down_failure() {
    start();
    ready();
    assert(SendSwipeUp());
    int calls = 0;
    fake::before_notify = [&] {
        ++calls;
        fake::notify_rc = calls == 1 ? 1 : 0;
    };
    step();
    fake::before_notify = nullptr;
    assert(fake::notifications.size() == 2 && fake::notifications[1].bytes[0] == 0);
    assert(s_link_blocked && fake::terminated == std::vector<uint16_t>{1});
}

void touch_failure() {
    start();
    ready();
    assert(SendSwipeUp());
    unsigned delays = 0;
    fake::delay = [&] {
        if (++delays == 5) {
            fake::delay = nullptr;
            fake::notify_rc = 1;
        }
    };
    fake::delay_ticks.clear();
    step();
    assert(fake::delay_ticks == std::vector<int>({10, 10, 10, 10, 10, 20, 20}));
    // Five moves at 10 ms, then two release retries at 20 ms.
    assert(fake::notifications.size() == 9);  // Down, five moves, three up attempts.
    for (size_t i = 0; i <= 5; ++i)
        assert(fake::notifications[i].bytes == kSwipeUpFrames[i]);
    auto release = kSwipeUpFrames[5];
    release[0] = 0;
    for (size_t i = 6; i < 9; ++i)
        assert(fake::notifications[i].bytes == release);
    assert(s_link_blocked && fake::terminated == std::vector<uint16_t>{1});
    assert(!IsSwipeReady() && !SendSwipeDown());
}

void swipe_commands() {
    using Send = bool (*)();
    const Send commands[] = {SendSwipeUp, SendSwipePause, SendSwipeDown};
    auto rejected = [&] {
        for (auto send : commands)
            assert(!send());
    };
    rejected();  // No worker or connection.
    start();
    fake::bonds.push_back(address(1));
    connect(1, address(1));
    step();
    subscribe(1, s_keyboard_handle, true);
    rejected();  // Subscription without encryption is insufficient.
    subscribe(1, s_keyboard_handle, false);
    encrypt(1, true, true);
    subscribe(1, s_consumer_handle, true);
    assert(GetState() == State::Connected);
    rejected();  // Consumer subscription cannot authorize touch reports.
    subscribe(1, s_keyboard_handle, true);
    assert(!IsSwipeReady());
    subscribe(1, s_touch_handle, true);
    assert(IsSwipeReady());
    // A transient subscription loss invalidates already queued swipes.
    assert(SendSwipeUp());
    subscribe(1, s_touch_handle, false);
    subscribe(1, s_touch_handle, true);
    step();
    assert(fake::notifications.empty());
    const std::vector<std::vector<uint8_t>> expected[] = {kSwipeUpFrames, kTapFrames,
                                                          kSwipeDownFrames};
    for (unsigned i = 0; i < 3; ++i) {
        fake::delay_ticks.clear();
        assert(commands[i]());
        step();
        assert(fake::delay_ticks == (i == 1 ? std::vector<int>{30} : std::vector<int>(10, 10)));
        assert(fake::notifications.size() == expected[i].size());
        for (size_t j = 0; j < expected[i].size(); ++j) {
            assert(fake::notifications[j].handle == s_touch_handle);
            assert(fake::notifications[j].bytes == expected[i][j]);
        }
        fake::notifications.clear();
    }
    // A controller snapshot claiming encryption without a bond must not commit.
    fake::desc.sec_state.bonded = false;
    assert(SendSwipeUp());  // Acceptance is a local snapshot, not a reservation.
    step();
    assert(fake::notifications.empty());
    fake::desc.sec_state.bonded = true;
    // Queue cancellation before commit and after the command has been popped.
    assert(SendSwipeUp());
    CancelPendingKeys();
    step();
    assert(fake::notifications.empty());
    assert(SendSwipeUp());
    fake::before_conn_find = [] {
        fake::before_conn_find = nullptr;
        CancelPendingKeys();
    };
    step();
    assert(fake::notifications.empty());
    // Queue both directions and the tap together; each contact must finish
    // before the next begins, retaining its exact serialized report bytes.
    fake::delay_ticks.clear();
    std::vector<size_t> delay_counts;
    fake::before_notify = [&] { delay_counts.push_back(fake::delay_ticks.size()); };
    assert(SendSwipeUp() && SendSwipeDown() && SendSwipePause());
    assert(s_queue_count == 3);  // One command per complete contact.
    step();
    fake::before_notify = nullptr;
    size_t frame_index = 0;
    for (unsigned i : {0U, 2U, 1U}) {
        for (const auto& bytes : expected[i]) {
            assert(frame_index < fake::notifications.size());
            assert(fake::notifications[frame_index].handle == s_touch_handle);
            assert(fake::notifications[frame_index++].bytes == bytes);
        }
    }
    assert(frame_index == fake::notifications.size());
    std::vector<int> serialized_delays(20, 10);
    serialized_delays.push_back(30);
    assert(fake::delay_ticks == serialized_delays);
    assert(delay_counts ==
           std::vector<size_t>({0,  1,  2,  3,  4,  5,  6,  7,  8,  9,  10, 10, 10,
                                11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 20, 20, 21}));
    fake::notifications.clear();
    control({0});
    rejected();
    control({1});
    unsigned accepted = 0;
    while (SendSwipeUp())
        ++accepted;
    assert(accepted > 0 && accepted < kQueueSize);
    rejected();  // Shared bounded queue is full.
    Deactivate();
    rejected();
    step();
    assert(fake::notifications.empty());  // Pending presses were cancelled.
    assert(Activate());
    step();
    assert(SendSwipePause());
    fake::delay = [] { fake::notify_rc = 1; };
    step();
    assert(fake::notifications.size() == 4 && s_link_blocked);
    assert(fake::notifications[0].bytes == std::vector<uint8_t>({1, 0, 0, 64, 0, 64}));
    assert(fake::terminated == std::vector<uint16_t>{1});
    rejected();  // Release failure blocks subsequent commands.
}
void cancel_pending_keys() {
    start();
    ready();
    const uint32_t page = s_page_generation.load();
    const uint32_t epoch = s_epoch.load();
    assert(SendPptNext());
    assert(SendMediaNext());
    assert(SendSwipeDown());
    assert(Disconnect());
    CancelPendingKeys();
    assert(s_page_generation.load() == page && s_epoch.load() == epoch);
    assert(SendSwipeUp());
    Command command{};
    assert(Pop(command) && command.kind == Kind::Disconnect);
    assert(Pop(command) && command.kind == Kind::Key && command.report == kTouch &&
           command.code == 0);
    assert(!Pop(command));
    SendKey(command);
    assert(fake::notifications.size() == 12);
    fake::notifications.clear();

    assert(SendPptNext());
    fake::before_conn_find = [] {
        fake::before_conn_find = nullptr;
        CancelPendingKeys();  // Popped, but not yet committed.
    };
    step();
    assert(fake::notifications.empty());

    assert(SendPptNext());
    assert(SendMediaNext());
    fake::delay = [] {
        fake::delay = nullptr;
        CancelPendingKeys();  // First key committed; second remains queued.
        assert(SendSwipeDown());
    };
    step();
    assert(fake::notifications.size() == 14);
    assert((fake::notifications[0].bytes == std::vector<uint8_t>{0, 0, 0x4f, 0, 0, 0, 0, 0}));
    assert((fake::notifications[1].bytes == std::vector<uint8_t>(8, 0)));
    for (size_t i = 0; i < kSwipeDownFrames.size(); ++i)
        assert(fake::notifications[i + 2].bytes == kSwipeDownFrames[i]);
    fake::notifications.clear();

    bool cancelled = false;
    fake::after_unlock = [&] {
        fake::after_unlock = nullptr;
        CancelPendingKeys();  // Race after Key snapshots generation, before Push.
        cancelled = true;
    };
    assert(!SendPptNext() && cancelled);
    step();
    assert(fake::notifications.empty());

    assert(SendPptNext());
    disconnect_event(1);
    CancelPendingKeys();
    connect(1, address(1));
    encrypt(1, true, true);
    subscribe(1, s_keyboard_handle, true);
    subscribe(1, s_touch_handle, true);
    step();
    assert(fake::notifications.empty() && SendSwipePause());
    step();
    assert(fake::notifications.size() == 2);
    assert(fake::notifications[0].bytes == std::vector<uint8_t>({1, 0, 0, 64, 0, 64}));
    assert(fake::notifications[1].bytes == std::vector<uint8_t>({0, 0, 0, 64, 0, 64}));
}
void security() {
    start();
    fake::bonds.push_back(address(1));
    connect(1, address(1));
    step();
    assert(GetState() == State::Connecting && !SendPptNext());
    subscribe(1, s_keyboard_handle, true);
    assert(!SendPptNext());
    encrypt(1, true, false);
    assert(!SendPptNext() && fake::terminated.back() == 1);
    disconnect_event(1);
    step();
    connect(2, address(1));
    step();
    encrypt(2, true, true);
    assert(!SendPptNext());
    subscribe(2, s_keyboard_handle, true);
    assert(GetState() == State::Connected && !SendMediaNext());
    assert(SendPptNext());
    step();
    expect_key(s_keyboard_handle, {0, 0, 0x4f, 0, 0, 0, 0, 0});
    subscribe(2, s_consumer_handle, true);
    assert(SendVolumeUp());
    step();
    expect_key(s_consumer_handle, {0xe9, 0});
    control({2}, BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN);
    control({}, BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN);
    assert(GetState() == State::Connected);
    control({0});
    assert(GetState() == State::Connecting && !SendPptNext());
    control({1});
    assert(GetState() == State::Connected);
}
void security_initiation() {
    start();
    assert(BeginPairing());
    step();
    connect(1, address(9));
    // Model host-initiated pairing completing before the worker observes CONNECT.
    encrypt(1, true, true);
    subscribe(1, s_keyboard_handle, true);
    assert(GetState() == State::Connected && !IsPairing());
    step();
    assert(fake::security_requests.empty() && fake::terminated.empty());
    assert(SendPptNext());
    step();
    expect_key(s_keyboard_handle, {0, 0, 0x4f, 0, 0, 0, 0, 0});
    assert(fake::security_requests.empty());

    // A replacement link, even with the same handle, still needs its own request.
    disconnect_event(1);
    assert(BeginPairing());
    step();
    connect(1, address(10));
    step();
    assert(fake::security_requests == std::vector<uint16_t>{1});
    assert(fake::security_request_links.back().has_recipient &&
           fake::same_addr(fake::security_request_links.back().recipient, address(10)));
    assert(GetState() == State::Connecting && !SendPptNext());
    step();
    assert(fake::security_requests.size() == 1);
    encrypt(1, true, true);
    subscribe(1, s_keyboard_handle, true);
    step();
    assert(fake::security_requests.size() == 1 && fake::terminated.empty());
    assert(SendPptNext());
    step();
    expect_key(s_keyboard_handle, {0, 0, 0x4f, 0, 0, 0, 0, 0});
}
void pairing_complete(int status = 0) {
    ble_gap_event event{};
    event.type = BLE_GAP_EVENT_PARING_COMPLETE;
    event.pairing_complete.status = status;
    GapEvent(&event, nullptr);
}
void security_event_delayed() {
    fake::bonds.push_back(address(1));
    start();
    connect(1, address(1));
    fake::security_rc = 45;
    fake::before_security = [] {
        fake::before_security = nullptr;
        fake::desc.sec_state.encrypted = true;
        fake::desc.sec_state.bonded = true;
        pairing_complete();
    };
    step();
    assert(!s_encrypted && !s_link_blocked && fake::terminated.empty());
    subscribe(1, s_keyboard_handle, true);
    assert(!SendPptNext());
    encrypt(1, true, true);
    assert(GetState() == State::Connected && SendPptNext());
    step();
    expect_key(s_keyboard_handle, {0, 0, 0x4f, 0, 0, 0, 0, 0});
}
void security_pending_replacement(bool reused) {
    fake::bonds.push_back(address(1));
    fake::bonds.push_back(address(2));
    start();
    connect(1, address(1));
    fake::security_rc = 45;
    step();
    disconnect_event(1);
    const uint16_t replacement = reused ? 1 : 2;
    connect(replacement, address(2));
    fake::security_rc = 0;
    fake::now_us += kSecurityEventWaitUs;
    step();
    assert(!s_link_blocked && fake::terminated.empty());
    assert(fake::security_requests.size() == 2 && fake::security_requests.back() == replacement);
    encrypt(replacement, true, true);
    subscribe(replacement, s_keyboard_handle, true);
    assert(SendPptNext());
}
void security_blocked_replacement(bool reused) {
    fake::bonds.push_back(address(1));
    fake::bonds.push_back(address(2));
    start();
    connect(1, address(1));
    fake::security_rc = 45;
    step();
    bool injected = false;
    fake::after_unlock = [&] {
        if (!s_link_blocked.load())
            return;
        fake::after_unlock = nullptr;
        disconnect_event(1);
        connect(reused ? 1 : 2, address(2));
        injected = true;
    };
    fake::now_us += kSecurityEventWaitUs;
    fake::security_rc = 0;
    step();
    assert(injected && fake::terminated.empty() && !s_link_blocked);
    step();
    assert(fake::terminated.empty());
}
void security_pending_terminal(bool reset) {
    fake::bonds.push_back(address(1));
    start();
    connect(1, address(1));
    fake::security_rc = 45;
    step();
    if (reset)
        ble_hs_cfg.reset_cb(7);
    else
        Stop();
    fake::now_us += kSecurityEventWaitUs;
    step();
    assert(s_shutdown_unverified && !s_link_blocked && !SendPptNext());
    if (reset)
        assert(fake::terminated.empty());
}
void security_pending_retry_after_error() {
    fake::bonds.push_back(address(1));
    start();
    connect(1, address(1));
    fake::security_rc = 45;
    step();
    assert(fake::security_requests == std::vector<uint16_t>{1});
    assert(!s_link_blocked && fake::terminated.empty());

    // Force the abstract worker state, rather than asserting that current
    // single-link NimBLE can generate a retryable Error at this point.
    s_state.store(State::Error);
    assert(GetRecovery() == Recovery::Retry);
    step();
    fake::now_us += kSecurityEventWaitUs;
    step();
    assert(!s_link_blocked && fake::terminated.empty());  // Still in Error.
    assert(Activate());
    step();
    assert(s_link_blocked && fake::terminated == std::vector<uint16_t>{1});
    assert(!SendPptNext());
}
void security_pending_retry_after_success() {
    fake::bonds.push_back(address(1));
    start();
    connect(1, address(1));
    fake::security_rc = 45;
    step();
    s_state.store(State::Error);  // Defensive state-machine scenario only.
    step();
    pairing_complete();
    encrypt(1, true, true);
    subscribe(1, s_keyboard_handle, true);
    fake::now_us += kSecurityEventWaitUs;
    step();
    assert(GetState() == State::Error && fake::terminated.empty());
    assert(Activate());
    step();
    assert(!s_link_blocked && fake::terminated.empty());
    assert(GetState() == State::Connected && SendPptNext());
}
void security_pending_retry_failed_event(bool fail_before_retry) {
    fake::bonds.push_back(address(1));
    start();
    connect(1, address(1));
    fake::security_rc = 45;
    fake::terminate_rc = 42;  // Keep the failed link present for cleanup checks.
    step();
    assert(fake::security_requests == std::vector<uint16_t>{1});
    // Force an abstract retryable Error; this does not claim a reachable IDF path.
    s_state.store(State::Error);
    step();
    assert(GetRecovery() == Recovery::Retry && !s_link_blocked && !SendPptNext());
    if (!fail_before_retry) {
        assert(Activate());
        step();
        assert(GetState() == State::Connecting && !s_link_blocked && fake::terminated.empty());
    }
    pairing_complete(8);
    encrypt(1, false, false, 8);
    assert(s_link_blocked && fake::terminated == std::vector<uint16_t>{1});
    assert(!SendPptNext());
    step();
    if (fail_before_retry) {
        assert(GetState() == State::Error && GetRecovery() == Recovery::Retry);
        assert(Activate());
        step();
    }
    // A later successful notification cannot undo the failed-link latch.
    encrypt(1, true, true);
    subscribe(1, s_keyboard_handle, true);
    assert(s_link_blocked && GetState() != State::Connected && !SendPptNext());
    assert(fake::security_requests == std::vector<uint16_t>{1});
    const auto attempts = fake::terminated.size();
    fake::now_us += kCleanupRetryUs;
    step();
    assert(fake::terminated.size() == attempts + 1 && fake::terminated.back() == 1);
    disconnect_event(1);
    step();
    assert(!s_link_blocked && !HasConnection());
}
void security_pending_failed_event() {
    fake::bonds.push_back(address(1));
    start();
    connect(1, address(1));
    fake::security_rc = 45;
    step();
    pairing_complete(8);
    encrypt(1, false, false, 8);
    assert(s_link_blocked && fake::terminated == std::vector<uint16_t>{1});
    assert(!SendPptNext());
}
void security_pending_persistence_failure() {
    fake::bonds.push_back(address(1));
    start();
    connect(1, address(1));
    fake::security_rc = 45;
    fake::before_security = [] {
        fake::before_security = nullptr;
        fake::desc.sec_state.encrypted = true;
        fake::desc.sec_state.bonded = true;
        pairing_complete();
    };
    step();
    union ble_store_value value{};
    fake::write_rc = 5;
    assert(ble_hs_cfg.store_write_cb(BLE_STORE_OBJ_TYPE_PEER_SEC, &value) == 5);
    encrypt(1, true, true);
    assert(GetState() == State::Error && s_link_blocked && !SendPptNext());
    assert(fake::terminated == std::vector<uint16_t>{1});
}
void security_failure() {
    fake::bonds.push_back(address(1));
    start();
    connect(1, address(1));
    fake::security_rc = 45;
    step();
    assert(!s_link_blocked && fake::terminated.empty() && !SendPptNext());
    fake::now_us += kSecurityEventWaitUs - 1;
    step();
    assert(!s_link_blocked && fake::terminated.empty());
    ++fake::now_us;
    step();
    assert(s_link_blocked && fake::terminated == std::vector<uint16_t>{1});
    encrypt(1, true, true);
    subscribe(1, s_keyboard_handle, true);
    assert(!SendPptNext() && GetState() != State::Connected);
}
void security_encrypted_during_request() {
    fake::bonds.push_back(address(1));
    start();
    connect(1, address(1));
    fake::security_rc = 45;
    fake::before_security = [] {
        fake::before_security = nullptr;
        encrypt(1, true, true);
        subscribe(1, s_keyboard_handle, true);
    };
    step();
    assert(fake::security_requests == std::vector<uint16_t>{1});
    assert(!s_link_blocked && fake::terminated.empty() && GetState() == State::Connected);
    assert(SendPptNext());
    step();
    expect_key(s_keyboard_handle, {0, 0, 0x4f, 0, 0, 0, 0, 0});
}
void security_link_change() {
    fake::bonds.push_back(address(1));
    fake::bonds.push_back(address(2));
    start();
    connect(1, address(1));
    fake::security_rc = 45;
    fake::before_security = [] {
        fake::before_security = nullptr;
        disconnect_event(1);
        connect(1, address(2));
    };
    step();
    // This injected interleaving deliberately illustrates the remaining TOCTOU:
    // the stale security call can land on the replacement, not a fixed defect.
    assert(fake::security_request_links.size() == 1);
    assert(fake::same_addr(fake::security_request_links[0].recipient, address(2)));
    assert(!s_link_blocked && fake::terminated.empty());
    fake::security_rc = 0;
    step();
    assert(fake::security_requests.size() == 2 && !s_link_blocked);
    encrypt(1, true, true);
    subscribe(1, s_keyboard_handle, true);
    assert(SendPptNext());
    step();
    expect_key(s_keyboard_handle, {0, 0, 0x4f, 0, 0, 0, 0, 0});
}
void diagnostics() {
    start();
    fake::logs.clear();
    ble_gap_event event{};
    event.type = BLE_GAP_EVENT_CONNECT;
    event.connect.status = 13;
    GapEvent(&event, nullptr);
    fake::bonds.push_back(address(1));
    connect(1, address(1));
    fake::security_rc = BLE_HS_EALREADY;
    step();
    pairing_complete();
    encrypt(1, true, true);
    event = {};
    event.type = BLE_GAP_EVENT_DISCONNECT;
    event.disconnect.reason = 531;
    event.disconnect.conn.conn_handle = 1;
    fake::connected = false;
    GapEvent(&event, nullptr);
    assert((fake::logs ==
            std::vector<std::string>{"CONNECT status=13", "CONNECT status=0",
                                     "security initiate rc=32", "PAIRING_COMPLETE sm_reason=0",
                                     "ENC_CHANGE status=0", "DISCONNECT reason=531"}));
}
void touch_diagnostics() {
    fake::logs.clear();
    assert(!SendSwipeUp());
    assert(fake::logs.size() == 1 &&
           fake::logs[0] ==
               "Touch action snapshot accepted=0 observer=0 page=0 requested=0 worker=0 "
               "sync=0 shutdown=0 blocked=0 state=0 encrypted=0 storage_failed=0 "
               "suspended=0 mask=0 queued=0");
    for (int i = 0; i < 20; ++i) {
        assert(!IsSwipeReady());  // Polling must not produce logs.
        assert(!SendSwipeDown());
    }
    assert(fake::logs.size() == 1);
    fake::now_us += kTouchRejectLogIntervalUs;
    assert(!SendSwipePause() && fake::logs.size() == 2);
    fake::now_us -= 1;  // Backward/reordered samples must not open the limiter.
    assert(!SendSwipePause() && fake::logs.size() == 2);
    fake::now_us += 1;

    start();
    fake::bonds.push_back(address(1));
    connect(1234, address(1));
    step();
    fake::logs.clear();
    ble_gap_event event{};
    event.type = BLE_GAP_EVENT_SUBSCRIBE;
    event.subscribe.conn_handle = 1234;
    event.subscribe.attr_handle = s_touch_handle;
    event.subscribe.cur_notify = true;
    event.subscribe.reason = BLE_GAP_SUBSCRIBE_REASON_RESTORE;
    GapEvent(&event, nullptr);
    assert(fake::logs ==
           std::vector<std::string>{"SUBSCRIBE report=touch notify=1 reason=RESTORE mask=4"});
    assert(!SendSwipeUp());  // Subscription alone must not authorize input.
    const size_t count = fake::logs.size();
    event.subscribe.cur_notify = false;
    event.subscribe.reason = BLE_GAP_SUBSCRIBE_REASON_WRITE;
    GapEvent(&event, nullptr);
    assert(fake::logs.size() == count && !(s_subscribed.load() & kTouch));
    fake::now_us += kSubscribeLogIntervalUs;
    event.subscribe.cur_notify = true;
    GapEvent(&event, nullptr);
    assert(fake::logs.back() == "SUBSCRIBE report=touch notify=1 reason=WRITE mask=4");
    fake::now_us += kSubscribeLogIntervalUs;
    event.subscribe.cur_notify = false;
    event.subscribe.reason = BLE_GAP_SUBSCRIBE_REASON_TERM;
    GapEvent(&event, nullptr);
    assert(fake::logs.back() == "SUBSCRIBE report=touch notify=0 reason=TERM mask=0");
    const size_t before = fake::logs.size();
    event.subscribe.conn_handle = 4321;
    GapEvent(&event, nullptr);
    event.subscribe.conn_handle = 1234;
    event.subscribe.attr_handle = 9999;
    GapEvent(&event, nullptr);
    assert(fake::logs.size() == before && s_subscribed.load() == 0);
    encrypt(1234, true, true);
    assert(!SendSwipeUp());
    subscribe(1234, s_touch_handle, true);
    fake::now_us += kTouchRejectLogIntervalUs;
    assert(SendSwipeUp());
    assert(fake::logs.back().find("Touch action snapshot accepted=1") == 0);
    assert(fake::logs.back().find("mask=4") != std::string::npos);
    step();
    assert(fake::notifications.size() == 12);
}
void background_reconnect() {
    const ble_addr_t peer = address(7);
    fake::bonds.push_back(peer);
    start();
    assert(fake::whitelist.size() == 1 && fake::same_addr(fake::whitelist[0], peer));
    connect(1, address(7, BLE_ADDR_PUBLIC_ID));
    step();
    encrypt(1, true, true);
    subscribe(1, s_keyboard_handle, true);
    assert(GetState() == State::Connected);
    Deactivate();
    disconnect_event(1);
    step();
    assert(fake::advertising && !IsPairing());
    assert(fake::adv_params.filter_policy == BLE_HCI_ADV_FILT_CONN &&
           fake::adv_params.disc_mode == BLE_GAP_DISC_MODE_NON);
    assert(fake::whitelist.size() == 1 && fake::same_addr(fake::whitelist[0], peer));
    connect(2, address(7, BLE_ADDR_PUBLIC_ID));
    encrypt(2, true, true);
    subscribe(2, s_keyboard_handle, true);
    step();
    assert(fake::security_requests == std::vector<uint16_t>{1});
    assert(fake::terminated.empty() && GetState() == State::Connected && !SendPptNext());
    assert(Activate() && SendPptNext());
    step();
    expect_key(s_keyboard_handle, {0, 0, 0x4f, 0, 0, 0, 0, 0});
    disconnect_event(2);
    step();
    connect(3, address(9));
    assert(fake::terminated.back() == 3 && s_link_blocked);
}
void stale() {
    start();
    ready();
    assert(SendPptNext());
    subscribe(1, s_keyboard_handle, false);
    subscribe(1, s_keyboard_handle, true);
    step();
    assert(fake::notifications.empty());
    assert(SendPptNext());
    control({0});
    control({1});
    step();
    assert(fake::notifications.empty());
    assert(SendPptNext());
    disconnect_event(1);
    connect(1, address(1));
    encrypt(1, true, true);
    subscribe(1, s_keyboard_handle, true);
    step();
    assert(fake::notifications.empty());  // same handle reused on a different link
    assert(SendPptNext());
    disconnect_event(77);
    subscribe(77, s_keyboard_handle, false);
    encrypt(77, false, false, 1);
    assert(HasConnection() && GetState() == State::Connected);
    step();
    expect_key(s_keyboard_handle, {0, 0, 0x4f, 0, 0, 0, 0, 0});
    assert(Disconnect());
    disconnect_event(1);
    connect(2, address(1));
    const auto n = fake::terminated.size();
    step();
    assert(fake::terminated.size() == n);
}
void startup_retry() {
    fake::init_rc = 1;
    assert(Start());
    launch();
    assert(fake::init_count == 1 && GetState() == State::Error);
    assert(!s_shutdown_unverified && GetRecovery() == Recovery::Retry);
    Deactivate();
    fake::init_rc = 0;
    // Reopening retries an error from the previous visit.
    assert(Activate());
    assert(GetState() == State::Error);  // Acceptance is not completion.
    step();
    assert(fake::init_count == 2 && ble_hs_cfg.sync_cb);
    ble_hs_cfg.sync_cb();
    step();
    assert(GetState() == State::Advertising);
}
void delayed_connect_adv_slot() {
    fake::bonds.push_back(address(7));
    start();
    fake::adv_single_slot_model = true;
    // Controller has consumed its single connection slot, but CONNECT is queued.
    fake::advertising = false;
    fake::connected = true;
    fake::desc = {};
    fake::desc.conn_handle = 1;
    fake::desc.peer_id_addr = address(7);
    step();
    assert(GetState() != State::Error && fake::terminated.empty());
    connect(1, address(7));
    step();
    assert(fake::terminated.empty() && fake::security_requests == std::vector<uint16_t>{1});
    encrypt(1, true, true);
    subscribe(1, s_keyboard_handle, true);
    assert(GetState() == State::Connected);
}
void advertise_resource_retry() {
    fake::bonds.push_back(address(7));
    start();
    fake::advertising = false;
    fake::adv_start_rc = BLE_HS_ENOMEM;
    const int initial = fake::adv_start_count;
    step();
    assert(GetState() != State::Error && fake::adv_start_count == initial + 1);
    step();
    assert(fake::adv_start_count == initial + 1);  // Backoff, even on an early wake.
    fake::now_us += kAdvResourceRetryUs;
    step();
    assert(fake::adv_start_count == initial + 2 && GetState() != State::Error);
    fake::adv_start_rc = 0;
    fake::now_us += kAdvResourceRetryUs;
    step();
    assert(fake::advertising && fake::adv_start_count == initial + 3);
    assert(fake::adv_params.filter_policy == BLE_HCI_ADV_FILT_CONN && fake::whitelist.size() == 1 &&
           fake::same_addr(fake::whitelist[0], address(7)));

    // A later independent resource outage has a new bounded budget.
    fake::advertising = false;
    fake::adv_start_rc = BLE_HS_ENOMEM;
    for (unsigned i = 0; i < kMaxAdvResourceAttempts; ++i) {
        fake::now_us += kAdvResourceRetryUs;
        step();
        assert((GetState() == State::Error) == (i + 1 == kMaxAdvResourceAttempts));
    }
    const int exhausted = fake::adv_start_count;
    fake::now_us += 10 * kAdvResourceRetryUs;
    step();
    assert(fake::adv_start_count == exhausted && GetRecovery() == Recovery::Retry);
    fake::adv_start_rc = 0;
    assert(Activate());
    step();
    assert(GetState() == State::Advertising && fake::adv_start_count == exhausted + 1);
}
void advertise_failed_connect() {
    fake::bonds.push_back(address(7));
    start();
    fake::advertising = false;
    fake::adv_start_rc = BLE_HS_ENOMEM;
    step();
    ble_gap_event event{};
    event.type = BLE_GAP_EVENT_CONNECT;
    event.connect.status = 9;
    GapEvent(&event, nullptr);
    fake::adv_start_rc = 0;
    fake::now_us += kAdvResourceRetryUs;
    step();
    assert(GetState() == State::Advertising && fake::advertising && !HasConnection());
    assert(fake::adv_params.filter_policy == BLE_HCI_ADV_FILT_CONN && !IsPairing());
}
void advertise_resource_connect_during_start() {
    fake::bonds.push_back(address(7));
    start();
    fake::advertising = false;
    fake::adv_start_rc = BLE_HS_ENOMEM;
    const auto old_link = s_link_epoch.load();
    fake::before_adv_start = [] {
        fake::before_adv_start = nullptr;
        connect(1, address(7));
    };
    step();
    assert(s_link_epoch.load() != old_link && !s_link_blocked && fake::terminated.empty());
    fake::adv_start_rc = 0;
    step();
    assert(fake::security_requests == std::vector<uint16_t>{1});
    encrypt(1, true, true);
    subscribe(1, s_keyboard_handle, true);
    assert(GetState() == State::Connected);
}
void advertise_resource_pair_expiry() {
    fake::bonds.push_back(address(7));
    start();
    assert(BeginPairing());
    fake::adv_start_rc = BLE_HS_ENOMEM;
    step();
    assert(IsPairing() && !fake::advertising);
    fake::now_us += kPairingWindowUs;
    fake::adv_start_rc = 0;
    step();
    assert(!IsPairing() && fake::advertising &&
           fake::adv_params.filter_policy == BLE_HCI_ADV_FILT_CONN);
}
void advertise_policy_change_during_setup() {
    fake::bonds.push_back(address(7));
    start();
    assert(BeginPairing());
    fake::before_adv_fields = [] {
        fake::before_adv_fields = nullptr;
        Deactivate();
    };
    const int starts = fake::adv_start_count;
    step();
    assert(!IsPairing() && !fake::advertising && fake::adv_start_count == starts);
    step();
    assert(fake::advertising && fake::adv_params.filter_policy == BLE_HCI_ADV_FILT_CONN);
}
void advertise_resource_policy() {
    fake::bonds.push_back(address(7));
    start();
    assert(BeginPairing());
    fake::adv_start_rc = BLE_HS_ENOMEM;
    step();
    assert(IsPairing() && !fake::advertising && GetState() != State::Error);
    Deactivate();
    fake::adv_start_rc = 0;
    fake::now_us += kAdvResourceRetryUs;
    step();
    assert(!IsPairing() && fake::advertising);
    assert(fake::adv_params.filter_policy == BLE_HCI_ADV_FILT_CONN &&
           fake::adv_params.disc_mode == BLE_GAP_DISC_MODE_NON);
    connect(1, address(9));
    assert(fake::terminated.back() == 1);
}
void advertise_resource_terminal(bool reset) {
    start();
    fake::advertising = false;
    fake::adv_start_rc = BLE_HS_ENOMEM;
    step();
    const int starts = fake::adv_start_count;
    if (reset)
        ble_hs_cfg.reset_cb(7);
    else
        Stop();
    fake::adv_start_rc = 0;
    fake::now_us += kAdvResourceRetryUs;
    step();
    assert(fake::adv_start_count == starts && !fake::advertising && s_shutdown_unverified);
}
void advertise_other_enomem(bool fields) {
    assert(Activate());
    launch();
    if (fields)
        fake::adv_fields_rc = BLE_HS_ENOMEM;
    else
        fake::wl_set_rc = BLE_HS_ENOMEM;
    ble_hs_cfg.sync_cb();
    step();
    assert(GetState() == State::Error && fake::adv_start_count == 0);
    fake::now_us += kAdvResourceRetryUs;
    step();
    assert(GetState() == State::Error && fake::adv_start_count == 0);
}
void advertise_retry() {
    assert(Activate());
    launch();
    fake::adv_start_rc = 1;
    ble_hs_cfg.sync_cb();
    step();
    assert(GetState() == State::Error && GetRecovery() == Recovery::Retry);
    assert(fake::adv_start_count == 1 && !fake::advertising);
    Deactivate();
    fake::adv_start_rc = 0;
    assert(Activate());
    assert(GetState() == State::Error);
    step();
    assert(fake::init_count == 1 && fake::adv_start_count == 2);
    assert(GetState() == State::Advertising);
}
void terminal_init(const std::string& scenario) {
    fake::missing_store = scenario == "missing-store";
    fake::gatt_rc = scenario == "gatt-failure" ? 1 : 0;
    fake::host_task_failure = scenario == "host-task-failure";
    assert(Activate());
    launch();
    assert(GetState() == State::Error && GetRecovery() == Recovery::RestartRequired);
    assert(Activate());  // The queue may still accept a terminal Start.
    step();
    assert(GetState() == State::Error && fake::init_count == 1 && !s_worker_enabled);
}
void address_failure() {
    assert(Activate());
    launch();
    fake::addr_rc = 1;
    ble_hs_cfg.sync_cb();
    assert(GetState() == State::Error && GetRecovery() == Recovery::RestartRequired);
    assert(Activate());
    step();
    assert(GetState() == State::Error && !s_worker_enabled && !fake::advertising);
}
void reset_racing_retry() {
    assert(Activate());
    launch();
    fake::adv_start_rc = 1;
    ble_hs_cfg.sync_cb();
    step();
    assert(GetState() == State::Error && GetRecovery() == Recovery::Retry);
    assert(Activate());  // Accepted against the retryable snapshot.
    ble_hs_cfg.reset_cb(7);
    assert(GetRecovery() == Recovery::RestartRequired);
    fake::adv_start_rc = 0;
    ble_hs_cfg.sync_cb();
    step();
    assert(GetState() == State::Error && !s_worker_enabled && fake::adv_start_count == 1);
}
void retry_failed_adv_stop() {
    start();
    fake::adv_stop_rc = 7;
    assert(BeginPairing());
    step();
    assert(GetState() == State::Error && GetRecovery() == Recovery::Retry);
    assert(fake::advertising && !IsPairing());
    assert(fake::adv_params.filter_policy == BLE_HCI_ADV_FILT_CONN);
    fake::adv_stop_rc = 0;
    assert(Activate());
    step();
    assert(GetState() == State::Advertising && fake::advertising);
    assert(fake::adv_params.filter_policy == BLE_HCI_ADV_FILT_CONN);
    assert(BeginPairing());
    step();
    assert(IsPairing() && fake::adv_params.filter_policy == BLE_HCI_ADV_FILT_NONE);
}
void retry_failed_expired_adv_stop(bool close_page) {
    start();
    assert(BeginPairing());
    step();
    assert(IsPairing() && fake::adv_params.filter_policy == BLE_HCI_ADV_FILT_NONE);
    fake::adv_stop_rc = 7;
    if (close_page)
        Deactivate();
    else
        fake::now_us += 60000000;
    step();
    assert(GetState() == State::Error && !IsPairing() && fake::advertising);
    assert(fake::adv_params.filter_policy == BLE_HCI_ADV_FILT_NONE);
    connect(22, address(9));
    assert(fake::terminated.back() == 22);  // Open controller policy is not permission to pair.
    disconnect_event(22);
    fake::advertising = true;  // Model the still-active open advertisement after failed stop.
    assert(Activate());
    step();
    assert(GetState() == State::Error && fake::advertising && !IsPairing());
    assert(fake::adv_params.filter_policy == BLE_HCI_ADV_FILT_NONE);
    fake::adv_stop_rc = 0;
    assert(Activate());
    step();
    assert(GetState() == State::Advertising && fake::advertising && !IsPairing());
    assert(fake::adv_params.filter_policy == BLE_HCI_ADV_FILT_CONN);
    assert(BeginPairing());
    step();
    assert(IsPairing() && fake::adv_params.filter_policy == BLE_HCI_ADV_FILT_NONE);
}
void reset_during_retry_adv_stop() {
    start();
    assert(BeginPairing());
    step();
    fake::adv_stop_rc = 7;
    Deactivate();
    step();
    assert(GetState() == State::Error && fake::advertising && !IsPairing());
    assert(Activate());
    fake::adv_stop_rc = 0;
    fake::before_adv_stop = [] {
        fake::before_adv_stop = nullptr;
        ble_hs_cfg.reset_cb(7);
        ble_hs_cfg.sync_cb();
    };
    const auto starts = fake::adv_start_count;
    step();
    assert(GetState() == State::Error && GetRecovery() == Recovery::RestartRequired);
    assert(!s_worker_enabled && fake::adv_start_count == starts && !fake::advertising);
}
void host_reset_queued_start() {
    start();
    ready();
    assert(SendPptNext());
    Stop();
    assert(Start());  // Accepted before the host reports its reset.
    ble_hs_cfg.reset_cb(7);
    fake::connected = false;
    fake::advertising = false;
    assert(GetState() == State::Error && !HasConnection());
    assert(GetRecovery() == Recovery::RestartRequired);
    assert(Start() && Activate() && !SendPptNext() && !BeginPairing());
    step();
    assert(GetState() == State::Error && fake::notifications.empty());
    ble_hs_cfg.sync_cb();
    step();
    assert(GetState() == State::Error && !fake::advertising);
    connect(2, address(1));
    assert(fake::terminated.back() == 2);
    encrypt(2, true, true);
    subscribe(2, s_keyboard_handle, true);
    step();
    assert(GetState() == State::Error && !SendPptNext());
    assert(fake::notifications.empty());
    disconnect_event(2);
    Deactivate();
    assert(Activate());
    Stop();
    step();
    assert(GetState() == State::Error);
}
void host_reset_disabled() {
    start();
    Stop();
    fake::advertising = false;
    step();
    assert(!s_worker_enabled && GetState() == State::Stopped);
    ble_hs_cfg.reset_cb(7);
    assert(GetState() == State::Error && Start());
    ble_hs_cfg.sync_cb();
    step();
    assert(GetState() == State::Error && !fake::advertising);
}
void reset_during_pair_stop() {
    start();
    assert(BeginPairing());
    fake::before_adv_stop = [] {
        fake::before_adv_stop = nullptr;
        ble_hs_cfg.reset_cb(7);
        ble_hs_cfg.sync_cb();
    };
    step();
    assert(GetState() == State::Error && s_shutdown_unverified);
    assert(s_pair_deadline_ms == 0 && !IsPairing() && !fake::advertising);
    connect(5, address(9));
    assert(fake::terminated.back() == 5 && !IsPairing());
}
void reset_during_whitelist() {
    assert(Start());
    launch();
    ble_hs_cfg.sync_cb();
    fake::before_wl_set = [] {
        fake::before_wl_set = nullptr;
        ble_hs_cfg.reset_cb(7);
        ble_hs_cfg.sync_cb();
    };
    step();
    assert(GetState() == State::Error && s_shutdown_unverified);
    assert(fake::adv_start_count == 0 && !fake::advertising);
    step();
    assert(fake::adv_start_count == 0 && !fake::advertising);
}
void reset_during_adv_start() {
    assert(Start());
    launch();
    ble_hs_cfg.sync_cb();
    fake::before_adv_start = [] {
        fake::before_adv_start = nullptr;
        ble_hs_cfg.reset_cb(7);
        ble_hs_cfg.sync_cb();
        fake::adv_stop_rc = 7;
    };
    step();
    assert(GetState() == State::Error && fake::adv_start_count == 1);
    assert(fake::adv_stop_count == 1 && fake::advertising);
    fake::adv_stop_rc = 0;
    step();
    assert(fake::adv_stop_count == 2 && !fake::advertising);
    assert(GetState() == State::Error && fake::adv_start_count == 1);
}
void persistence() {
    start();
    ready();
    assert(ble_hs_cfg.sm_bonding == 1 && ble_hs_cfg.sm_mitm == 0 && ble_hs_cfg.sm_sc == 1);
    assert(ble_hs_cfg.store_status_cb(nullptr, nullptr) == BLE_HS_ESTORE_CAP);
    union ble_store_value value{};
    fake::write_rc = 5;
    assert(ble_hs_cfg.store_write_cb(BLE_STORE_OBJ_TYPE_PEER_SEC, &value) == 5);
    assert(GetRecovery() == Recovery::RestartRequired);  // Before Error is published.
    assert(!SendPptNext());
    encrypt(1, true, true);
    assert(GetState() == State::Error && fake::terminated.back() == 1);
    disconnect_event(1);
    connect(2, address(1));  // failed persistence must not silently allow another link
    assert(fake::terminated.back() == 2);
    assert(Start());
    step();
    assert(GetState() == State::Error && !SendPptNext());
}
void release() {
    start();
    ready();
    assert(SendPptNext());
    fake::delay = [] {
        fake::delay = nullptr;
        Stop();
    };
    step();
    expect_key(s_keyboard_handle, {0, 0, 0x4f, 0, 0, 0, 0, 0});
    // An accepted press is released even when page Stop arrives during the delay.
}
void release_failure() {
    start();
    ready();
    assert(SendPptNext());
    fake::delay = [] { fake::notify_rc = 1; };
    step();
    assert(fake::notifications.size() == 4);  // one successful press, three release attempts
    assert(fake::terminated == std::vector<uint16_t>{1});
}
void queue_stop() {
    start();
    ready();
    unsigned accepted = 0;
    while (SendPptNext())
        ++accepted;
    assert(accepted > 0 && accepted < 16);
    Stop();
    step();
    assert(fake::notifications.empty());
    assert(!fake::terminated.empty() && fake::terminated.back() == 1);
    disconnect_event(1);
    step();
    assert(GetState() == State::Stopped && !HasConnection());
}
void shutdown_restart() {
    start();
    ready();
    Stop();
    assert(Start());  // queued before the worker sees Stop
    step();
    assert(s_shutdown_unverified && !s_worker_enabled);
    assert(GetRecovery() == Recovery::RestartRequired);
    disconnect_event(1);
    step();
    assert(GetState() == State::Error && !s_worker_enabled);

    // Even if a stale state/worker observation says ready, the latch itself
    // prevents accepting and sending a key on a late connection.
    connect(2, address(1));
    encrypt(2, true, true);
    subscribe(2, s_keyboard_handle, true);
    s_worker_enabled.store(true);
    s_state.store(State::Connected);
    assert(!SendPptNext());
    SendKey({Kind::Key, 0x4f, kKeyboard, 2, s_epoch.load(), s_page_generation.load(),
             s_key_generation});
    assert(fake::notifications.empty());
}
void shutdown_error_callbacks() {
    start();
    fake::adv_stop_rc = 7;
    Stop();
    step();
    assert(s_shutdown_unverified && !s_worker_enabled && GetState() == State::Error);
    ble_gap_event event{};
    event.type = BLE_GAP_EVENT_ADV_COMPLETE;
    GapEvent(&event, nullptr);
    assert(GetState() == State::Error);
    control({1});
    assert(GetState() == State::Error);
    connect(1, address(1));
    assert(GetState() == State::Error);
    disconnect_event(1);
    assert(GetState() == State::Error);
}
void page_connection() {
    start();
    ready();
    assert(fake::init_count == 1);
    assert(SendPptNext());
    Deactivate();
    assert(HasConnection() && GetState() == State::Connected);
    assert(!SendPptNext() && !SendMediaNext() && !BeginPairing());
    step();
    assert(fake::notifications.empty() && fake::terminated.empty());
    assert(Activate());
    step();
    assert(fake::init_count == 1 && HasConnection() && GetState() == State::Connected);
    assert(fake::notifications.empty());
    assert(SendPptNext());
    step();
    expect_key(s_keyboard_handle, {0, 0, 0x4f, 0, 0, 0, 0, 0});
    assert(SendPptNext());
    Deactivate();
    assert(Activate());
    step();
    assert(fake::notifications.empty() && fake::terminated.empty());
    assert(SendMediaNext());
    step();
    expect_key(s_consumer_handle, {0xb5, 0});
}
void page_pairing() {
    fake::bonds.push_back(address(7));
    start();
    assert(BeginPairing());
    Deactivate();
    assert(!IsPairing());
    assert(Activate());
    step();
    assert(!IsPairing() && fake::adv_params.filter_policy == BLE_HCI_ADV_FILT_CONN);
    assert(BeginPairing());
    step();
    assert(IsPairing());
    assert(fake::adv_params.filter_policy == BLE_HCI_ADV_FILT_NONE);
    Deactivate();
    assert(!IsPairing());
    // A connection racing controller advertising cleanup is still rejected.
    connect(4, address(9));
    assert(fake::terminated.back() == 4);
    disconnect_event(4);
    step();
    assert(fake::adv_params.filter_policy == BLE_HCI_ADV_FILT_CONN);
    assert(fake::adv_params.disc_mode == BLE_GAP_DISC_MODE_NON);
    assert(Activate());
    step();
    assert(!IsPairing());
    assert(BeginPairing());
    step();
    assert(IsPairing());
    Deactivate();
    assert(Activate());
    step();
    assert(!IsPairing() && fake::adv_params.filter_policy == BLE_HCI_ADV_FILT_CONN);
}
void page_pair_inflight() {
    start();
    assert(BeginPairing());
    step();
    connect(4, address(9));
    assert(fake::terminated.empty());
    Deactivate();
    // An already admitted Just Works pairing cannot be rolled back by leaving.
    fake::bonds.push_back(address(9));
    encrypt(4, true, true);
    subscribe(4, s_keyboard_handle, true);
    step();
    assert(HasConnection() && fake::terminated.empty() && !SendPptNext());
    assert(Activate());
    assert(SendPptNext());
    step();
    expect_key(s_keyboard_handle, {0, 0, 0x4f, 0, 0, 0, 0, 0});
}
void page_release() {
    start();
    ready();
    assert(SendPptNext());
    fake::delay = [] {
        fake::delay = nullptr;
        Deactivate();
    };
    step();
    expect_key(s_keyboard_handle, {0, 0, 0x4f, 0, 0, 0, 0, 0});
    assert(fake::terminated.empty() && HasConnection());
    assert(!SendPptNext());
    assert(Activate());
    assert(SendPptNext());
    step();
    expect_key(s_keyboard_handle, {0, 0, 0x4f, 0, 0, 0, 0, 0});
}
void page_queue_stop() {
    start();
    ready();
    unsigned accepted = 0;
    while (SendPptNext())
        ++accepted;
    assert(accepted > 0);
    Deactivate();
    Stop();
    step();
    assert(fake::notifications.empty() && !fake::terminated.empty());
    disconnect_event(1);
    step();
    assert(s_shutdown_unverified && GetState() == State::Stopped);
    assert(Activate());
    step();
    assert(GetState() == State::Error && !s_worker_enabled);
}
void unsafe_release_retry() {
    start();
    ready();
    fake::terminate_rc = 42;
    assert(SendPptNext());
    assert(SendPptNext());
    fake::delay = [] { fake::notify_rc = 1; };
    step();
    assert(s_link_blocked && fake::notifications.size() == 4 && fake::terminated.size() == 1);
    fake::notify_rc = 0;
    fake::delay = nullptr;
    encrypt(1, true, true);
    subscribe(1, s_keyboard_handle, true);
    assert(GetState() != State::Connected && !SendPptNext());
    Deactivate();
    assert(Activate());
    step();
    assert(!SendPptNext() && fake::notifications.size() == 4);
    fake::now_us += 1000000;
    step();
    assert(fake::terminated.size() == 2);
    fake::terminate_rc = BLE_HS_ENOTCONN;
    fake::now_us += 1000000;
    step();
    assert(fake::terminated.size() == 3 && !SendPptNext());
    disconnect_event(1);
    step();
    connect(1, address(1));
    step();
    encrypt(1, true, true);
    subscribe(1, s_keyboard_handle, true);
    assert(!s_link_blocked && SendPptNext());
    fake::notifications.clear();
    step();
    expect_key(s_keyboard_handle, {0, 0, 0x4f, 0, 0, 0, 0, 0});
}
void unsafe_unsubscribe_retry() {
    start();
    ready();
    fake::terminate_rc = 42;
    assert(SendPptNext());
    fake::delay = [] {
        fake::delay = nullptr;
        subscribe(1, s_keyboard_handle, false);
    };
    step();
    assert(s_link_blocked && fake::notifications.size() == 1 && fake::terminated.size() == 1);
    subscribe(1, s_keyboard_handle, true);
    assert(!SendPptNext());
    fake::now_us += 1000000;
    step();
    assert(fake::terminated.size() == 2);
    disconnect_event(1);
    step();
}
void rejected_link_retry() {
    start();
    fake::terminate_rc = 42;
    connect(1, address(9));
    assert(s_link_blocked && fake::terminated.size() == 1);
    encrypt(1, true, true);
    subscribe(1, s_keyboard_handle, true);
    assert(!SendPptNext());
    step();
    assert(fake::security_requests.empty() && fake::terminated.size() == 2);
    assert(Activate());
    step();
    assert(!SendPptNext());
    fake::now_us += 1000000;
    step();
    assert(fake::terminated.size() == 3);
    disconnect_event(1);
    step();
    fake::bonds.push_back(address(7));
    connect(1, address(7));
    step();
    assert(!s_link_blocked && fake::security_requests == std::vector<uint16_t>{1});
    encrypt(1, true, true);
    subscribe(1, s_keyboard_handle, true);
    assert(SendPptNext());
    step();
    expect_key(s_keyboard_handle, {0, 0, 0x4f, 0, 0, 0, 0, 0});
}
void key_commit_boundary() {
    start();
    ready();
    assert(SendPptNext());
    fake::before_conn_find = [] {
        fake::before_conn_find = nullptr;
        Deactivate();
    };
    step();
    assert(fake::notifications.empty());
    assert(Activate());
    assert(SendPptNext());
    fake::before_notify = [] {
        fake::before_notify = nullptr;
        assert(s_press_in_flight);
        Deactivate();
    };
    step();
    expect_key(s_keyboard_handle, {0, 0, 0x4f, 0, 0, 0, 0, 0});
    assert(!s_press_in_flight && !SendPptNext());
}
void press_link_reused_toctou() {
    start();
    ready();
    // Both peers are bonded so the replacement is admitted outside pairing mode.
    fake::bonds.push_back(address(2));
    assert(SendPptNext());
    bool injected = false;
    const auto old_epoch = s_link_epoch.load();
    fake::before_notify = [&] {
        fake::before_notify = nullptr;
        assert(s_press_in_flight && s_link_epoch.load() == old_epoch);
        disconnect_event(1);
        connect(1, address(2));
        encrypt(1, true, true);
        subscribe(1, s_keyboard_handle, true);
        assert(s_link_epoch.load() != old_epoch && GetState() == State::Connected);
        injected = true;
    };
    step();
    assert(injected);
    // A fixed backend must never deliver the old press to the replacement. If it
    // does, require the exact known failure (press and no release), not any error.
    if (!fake::notifications.empty()) {
        assert(fake::notifications.size() == 1);
        const auto& notification = fake::notifications[0];
        assert(notification.conn == 1 && notification.handle == s_keyboard_handle);
        assert(notification.has_recipient && fake::same_addr(notification.recipient, address(2)));
        assert((notification.bytes == std::vector<uint8_t>{0, 0, 0x4f, 0, 0, 0, 0, 0}));
        assert(fake::terminated.empty());
        std::fprintf(stderr,
                     "KNOWN_DEFECT: stale press delivered to replacement peer without release\n");
        finish();
        std::exit(42);
    }
}
void release_link_reused() {
    start();
    ready();
    assert(SendPptNext());
    fake::delay = [] {
        fake::delay = nullptr;
        disconnect_event(1);
        connect(1, address(1));
        encrypt(1, true, true);
        subscribe(1, s_keyboard_handle, true);
    };
    step();
    assert(fake::notifications.size() == 1 && !s_link_blocked && fake::terminated.empty());
    fake::notifications.clear();
    assert(SendPptNext());
    step();
    expect_key(s_keyboard_handle, {0, 0, 0x4f, 0, 0, 0, 0, 0});
}
void unsafe_old_link_replaced_during_release() {
    start();
    ready();
    assert(SendPptNext());
    fake::delay = [] {
        fake::delay = nullptr;
        fake::before_conn_find = [] {
            fake::before_conn_find = nullptr;
            disconnect_event(1);
            connect(1, address(1));
            encrypt(1, true, true);
            subscribe(1, s_keyboard_handle, true);
        };
    };
    step();
    assert(!s_link_blocked && fake::terminated.empty());
    // Same handle after link reuse must not receive an old release either.
    assert(fake::notifications.size() == 1);
    fake::notifications.clear();
    assert(SendPptNext());
    step();
    expect_key(s_keyboard_handle, {0, 0, 0x4f, 0, 0, 0, 0, 0});
}
void clear() {
    start();
    ready();
    fake::nvs["nimble_bond"]["our_sec_1"] = 1;
    fake::nvs["wifi"]["ssid"] = 7;
    assert(ClearBonds());
    assert(GetClearBondsResult() == ClearBondsResult::Pending);
    assert(!ClearBonds());
    step();
    assert(GetClearBondsResult() == ClearBondsResult::RestartRequired);
    assert(fake::nvs["sw_ble_reset"]["intent"] == 1);
    assert(fake::nvs["nimble_bond"].size() == 1);
    assert(fake::nvs["wifi"]["ssid"] == 7);
    assert(RecoverBeforeBle());
    assert(GetClearBondsResult() == ClearBondsResult::Succeeded);
    assert(fake::nvs["nimble_bond"].empty());
    assert(!fake::nvs["sw_ble_reset"].count("intent"));
    assert(fake::nvs["wifi"]["ssid"] == 7);
    fake::nvs["nimble_bond"]["new_bond"] = 1;
    s_clear_result.store(ClearBondsResult::Idle);
    assert(RecoverBeforeBle());
    assert(GetClearBondsResult() == ClearBondsResult::Idle);
    assert(fake::nvs["nimble_bond"].size() == 1);
}
void clear_cancel() {
    start();
    fake::nvs["nimble_bond"]["our_sec_1"] = 1;
    assert(ClearBonds());
    Deactivate();
    step();
    assert(GetClearBondsResult() == ClearBondsResult::Failed);
    assert(!fake::nvs["sw_ble_reset"].count("intent"));
    assert(fake::nvs["nimble_bond"].size() == 1);
}
void clear_storage_race() {
    start();
    assert(ClearBonds());
    s_storage_dirty.store(true);
    step();
    assert(GetClearBondsResult() == ClearBondsResult::Failed);
    assert(!fake::nvs["sw_ble_reset"].count("intent"));
    assert(!ClearBonds());
}
void recovery_boot() {
    fake::nvs["sw_ble_reset"]["intent"] = 1;
    fake::nvs["nimble_bond"]["our_sec_1"] = 1;
    fake::nvs["wifi"]["ssid"] = 7;
    fake::nvs_failure = "erase";
    assert(Start());
    launch();
    assert(fake::init_count == 0);
    assert(GetClearBondsResult() == ClearBondsResult::Failed);
    assert(GetRecovery() == Recovery::RestartRequired);
    assert(!ClearBonds());
    assert(fake::nvs["sw_ble_reset"]["intent"] == 1);
    assert(fake::nvs["nimble_bond"].size() == 1);
    assert(fake::nvs["wifi"]["ssid"] == 7);
}
void recovery_invalid_marker(uint8_t marker) {
    fake::nvs["sw_ble_reset"]["intent"] = marker;
    fake::nvs["nimble_bond"]["our_sec_1"] = 1;
    fake::nvs["wifi"]["ssid"] = 7;
    assert(Start());
    launch();
    assert(fake::init_count == 0);
    assert(GetClearBondsResult() == ClearBondsResult::Failed);
    assert(GetRecovery() == Recovery::RestartRequired);
    assert(fake::nvs["sw_ble_reset"]["intent"] == marker);
    assert(fake::nvs["nimble_bond"].size() == 1);
    assert(fake::nvs["wifi"]["ssid"] == 7);
}
void recovery_completion_failure(const std::string& failure) {
    fake::nvs["sw_ble_reset"]["intent"] = 1;
    fake::nvs["nimble_bond"]["our_sec_1"] = 1;
    fake::nvs["wifi"]["ssid"] = 7;
    if (failure == "erase-key")
        fake::nvs_failure = failure;
    else
        fake::nvs_fail_recovery_commit_number = failure == "first-commit" ? 1 : 2;
    assert(Start());
    launch();
    assert(fake::init_count == 0);
    assert(GetClearBondsResult() == ClearBondsResult::Failed);
    assert(GetRecovery() == Recovery::RestartRequired);
    assert(fake::nvs["nimble_bond"].empty());
    assert(fake::nvs["wifi"]["ssid"] == 7);
    // Fake writes take effect immediately, even if the following commit fails.
    // Test control flow only, not a claim about durable NVS state after power loss.
    if (failure != "second-commit")
        assert(fake::nvs["sw_ble_reset"]["intent"] == 2);
    fake::nvs_failure.clear();
    fake::nvs_fail_recovery_commit_number = 0;
    s_clear_result.store(ClearBondsResult::Idle);
    assert(RecoverBeforeBle());
    if (failure == "second-commit")
        assert(GetClearBondsResult() == ClearBondsResult::Idle);
    else
        assert(GetClearBondsResult() == ClearBondsResult::Succeeded);
    assert(!fake::nvs["sw_ble_reset"].count("intent"));
}
void recovery_multiple_initializations() {
    fake::nvs["sw_ble_reset"]["intent"] = 1;
    fake::nvs["nimble_bond"]["old_bond"] = 1;
    fake::nvs["wifi"]["ssid"] = 7;
    assert(InitBle());
    assert(fake::init_count == 1);
    assert(GetClearBondsResult() == ClearBondsResult::Succeeded);
    assert(fake::nvs["nimble_bond"].empty());
    assert(!fake::nvs["sw_ble_reset"].count("intent"));
    fake::nvs["nimble_bond"]["new_bond"] = 1;
    s_clear_result.store(ClearBondsResult::Idle);  // Simulated fresh process globals.
    assert(InitBle());
    assert(fake::init_count == 2);
    assert(GetClearBondsResult() == ClearBondsResult::Idle);
    assert(fake::nvs["nimble_bond"].count("new_bond") == 1);
    assert(fake::nvs["wifi"]["ssid"] == 7);
    // The fake does not tear down and recreate a real NimBLE controller.
    launch();  // The shared test harness joins the fake worker on exit.
}
void clear_failure(const std::string& mode) {
    start();
    fake::nvs["nimble_bond"]["our_sec_1"] = 1;
    fake::nvs["wifi"]["ssid"] = 7;
    if (mode == "intent") {
        fake::nvs_failure = "set";
        assert(ClearBonds());
        step();
        assert(GetClearBondsResult() == ClearBondsResult::Failed);
        assert(fake::nvs["nimble_bond"].size() == 1);
        assert(GetRecovery() == Recovery::RestartRequired);
    } else {
        assert(ClearBonds());
        step();
        fake::nvs_failure = mode;
        assert(!RecoverBeforeBle());
        assert(fake::nvs["sw_ble_reset"]["intent"] == 1);
        fake::nvs_failure.clear();
        assert(RecoverBeforeBle());
        assert(fake::nvs["nimble_bond"].empty());
    }
    assert(fake::nvs["wifi"]["ssid"] == 7);
}
}  // namespace
int main(int argc, char** argv) {
    assert(argc == 2);
    std::string test = argv[1];
    if (test == "pairing")
        pairing();
    else if (test == "pairing-wrap")
        pairing_wrap();
    else if (test == "security")
        security();
    else if (test == "touch-diagnostics")
        touch_diagnostics();
    else if (test == "touch-descriptor")
        touch_descriptor();
    else if (test == "touch-abort")
        touch_abort();
    else if (test == "touch-link-change")
        touch_link_change();
    else if (test == "touch-recovered-subscription")
        touch_recovered_gate(false);
    else if (test == "touch-recovered-suspend")
        touch_recovered_gate(true);
    else if (test == "touch-release-subscription-race")
        touch_release_gate_race(0);
    else if (test == "touch-release-suspend-race")
        touch_release_gate_race(1);
    else if (test == "touch-release-replacement-race")
        touch_release_gate_race(2);
    else if (test == "touch-unsubscribe")
        touch_unsubscribe();
    else if (test == "touch-down-failure")
        touch_down_failure();
    else if (test == "touch-failure")
        touch_failure();
    else if (test == "swipe-commands")
        swipe_commands();
    else if (test == "cancel-pending-keys")
        cancel_pending_keys();
    else if (test == "security-initiation")
        security_initiation();
    else if (test == "security-event-delayed")
        security_event_delayed();
    else if (test == "security-pending-replacement" || test == "security-pending-reuse")
        security_pending_replacement(test == "security-pending-reuse");
    else if (test == "security-blocked-replacement" || test == "security-blocked-reuse")
        security_blocked_replacement(test == "security-blocked-reuse");
    else if (test == "security-pending-reset" || test == "security-pending-stop")
        security_pending_terminal(test == "security-pending-reset");
    else if (test == "security-pending-retry-error")
        security_pending_retry_after_error();
    else if (test == "security-pending-retry-success")
        security_pending_retry_after_success();
    else if (test == "security-failed-event-before-retry" ||
             test == "security-failed-event-after-retry")
        security_pending_retry_failed_event(test == "security-failed-event-before-retry");
    else if (test == "security-pending-failed-event")
        security_pending_failed_event();
    else if (test == "security-pending-persistence")
        security_pending_persistence_failure();
    else if (test == "security-failure")
        security_failure();
    else if (test == "security-encrypted-during-request")
        security_encrypted_during_request();
    else if (test == "security-link-change")
        security_link_change();
    else if (test == "diagnostics")
        diagnostics();
    else if (test == "background-reconnect")
        background_reconnect();
    else if (test == "stale")
        stale();
    else if (test == "startup-retry")
        startup_retry();
    else if (test == "delayed-connect-adv-slot")
        delayed_connect_adv_slot();
    else if (test == "advertise-resource-retry")
        advertise_resource_retry();
    else if (test == "advertise-failed-connect")
        advertise_failed_connect();
    else if (test == "advertise-resource-connect-during-start")
        advertise_resource_connect_during_start();
    else if (test == "advertise-resource-pair-expiry")
        advertise_resource_pair_expiry();
    else if (test == "advertise-policy-change-during-setup")
        advertise_policy_change_during_setup();
    else if (test == "advertise-resource-policy")
        advertise_resource_policy();
    else if (test == "advertise-resource-reset" || test == "advertise-resource-stop")
        advertise_resource_terminal(test == "advertise-resource-reset");
    else if (test == "advertise-fields-enomem" || test == "advertise-whitelist-enomem")
        advertise_other_enomem(test == "advertise-fields-enomem");
    else if (test == "advertise-retry")
        advertise_retry();
    else if (test == "missing-store" || test == "gatt-failure" || test == "host-task-failure")
        terminal_init(test);
    else if (test == "address-failure")
        address_failure();
    else if (test == "reset-racing-retry")
        reset_racing_retry();
    else if (test == "retry-failed-adv-stop")
        retry_failed_adv_stop();
    else if (test == "retry-expired-adv-stop" || test == "retry-closed-adv-stop")
        retry_failed_expired_adv_stop(test == "retry-closed-adv-stop");
    else if (test == "reset-during-retry-adv-stop")
        reset_during_retry_adv_stop();
    else if (test == "host-reset-queued-start")
        host_reset_queued_start();
    else if (test == "host-reset-disabled")
        host_reset_disabled();
    else if (test == "reset-during-pair-stop")
        reset_during_pair_stop();
    else if (test == "reset-during-whitelist")
        reset_during_whitelist();
    else if (test == "reset-during-adv-start")
        reset_during_adv_start();
    else if (test == "persistence")
        persistence();
    else if (test == "release")
        release();
    else if (test == "release-failure")
        release_failure();
    else if (test == "queue-stop")
        queue_stop();
    else if (test == "shutdown-restart")
        shutdown_restart();
    else if (test == "shutdown-error-callbacks")
        shutdown_error_callbacks();
    else if (test == "page-connection")
        page_connection();
    else if (test == "page-pairing")
        page_pairing();
    else if (test == "page-pair-inflight")
        page_pair_inflight();
    else if (test == "page-release")
        page_release();
    else if (test == "page-queue-stop")
        page_queue_stop();
    else if (test == "unsafe-release-retry")
        unsafe_release_retry();
    else if (test == "unsafe-unsubscribe-retry")
        unsafe_unsubscribe_retry();
    else if (test == "rejected-link-retry")
        rejected_link_retry();
    else if (test == "key-commit-boundary")
        key_commit_boundary();
    else if (test == "old-link-replaced-release")
        unsafe_old_link_replaced_during_release();
    else if (test == "press-link-reused-toctou")
        press_link_reused_toctou();
    else if (test == "release-link-reused")
        release_link_reused();
    else if (test == "clear")
        clear();
    else if (test == "clear-cancel")
        clear_cancel();
    else if (test == "clear-storage-race")
        clear_storage_race();
    else if (test == "recovery-boot")
        recovery_boot();
    else if (test == "recovery-unknown")
        recovery_invalid_marker(99);
    else if (test == "recovery-complete-with-bond")
        recovery_invalid_marker(2);
    else if (test == "recovery-multiple-init")
        recovery_multiple_initializations();
    else if (test.rfind("recovery-completion-", 0) == 0)
        recovery_completion_failure(test.substr(20));
    else if (test.rfind("clear-failure-", 0) == 0)
        clear_failure(test.substr(14));
    else
        assert(false);
    finish();
}
