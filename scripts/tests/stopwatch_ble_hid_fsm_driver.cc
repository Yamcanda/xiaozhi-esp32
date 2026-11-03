#include "stopwatch_ble_hid_fsm.h"

#include <cassert>
#include <cstdint>
#include <cstring>
#include <deque>
#include <functional>
#include <vector>

using namespace stopwatch_ble;

struct Clock {
    uint64_t now = 0;
    uint64_t NowMs() const { return now; }
};
struct Adapter {
    struct Notification {
        HidLink link;
        HidReport report;
        uint16_t code;
        bool pressed;
    };
    std::vector<Notification> notifications;
    std::vector<HidLink> disconnects;
    std::deque<HidNotifyResult> results;
    std::function<void(bool)> during_notify;
    std::function<void()> during_disconnect;
    HidNotifyResult Notify(HidLink link, HidReport report, uint16_t code, bool pressed) {
        notifications.push_back({link, report, code, pressed});
        if (during_notify)
            during_notify(pressed);
        if (results.empty())
            return HidNotifyResult::Accepted;
        const auto result = results.front();
        results.pop_front();
        return result;
    }
    void Disconnect(HidLink link) {
        disconnects.push_back(link);
        if (during_disconnect)
            during_disconnect();
    }
};
using Machine = HidPressRelease<Adapter, Clock>;
constexpr HidLink kLink{7, 1};
constexpr HidLink kNext{7, 2};

struct Fixture {
    Adapter adapter;
    Clock clock;
    Machine fsm{adapter, clock};
    Machine::Token token{};
    Fixture() {
        assert(fsm.Activate());
        assert(fsm.Connected(kLink));
        fsm.SetReady(kLink, 3);
        assert(fsm.Capture(token));
    }
    Machine::SubmitResult Submit(HidReport report = HidReport::Keyboard, uint16_t code = 0x4f) {
        return fsm.Submit(token, report, code);
    }
};

void Normal() {
    Fixture f;
    uint64_t delay = 99;
    assert(!f.fsm.NextPollDelayMs(delay));
    assert(f.Submit() == Machine::SubmitResult::Submitted);
    assert(f.fsm.NextPollDelayMs(delay) && delay == 50);
    assert(f.fsm.Pending());
    assert(f.Submit() == Machine::SubmitResult::Busy);
    f.clock.now = 49;
    assert(f.fsm.NextPollDelayMs(delay) && delay == 1);
    f.fsm.Poll();
    assert(f.adapter.notifications.size() == 1);
    f.clock.now = 50;
    assert(f.fsm.NextPollDelayMs(delay) && delay == 0);
    f.fsm.Poll();
    assert(!f.fsm.NextPollDelayMs(delay));
    assert(f.adapter.notifications.size() == 2);
    const auto& release = f.adapter.notifications.back();
    assert(release.link == kLink && release.report == HidReport::Keyboard && !release.pressed &&
           release.code == 0);
    assert(!f.fsm.Pending());
    assert(f.Submit(HidReport::Consumer, 0x00e9) == Machine::SubmitResult::Submitted);
    f.clock.now = 100;
    f.fsm.Poll();
    assert(f.adapter.notifications.back().report == HidReport::Consumer);
    assert(!f.adapter.notifications.back().pressed);
}

void Retry() {
    Fixture f;
    f.adapter.results = {HidNotifyResult::Accepted, HidNotifyResult::Rejected,
                         HidNotifyResult::Unknown, HidNotifyResult::Rejected};
    assert(f.Submit() == Machine::SubmitResult::Submitted);
    f.clock.now = 50;
    f.fsm.Poll();
    f.clock.now = 69;
    f.fsm.Poll();
    assert(f.adapter.notifications.size() == 2);
    f.clock.now = 70;
    f.fsm.Poll();
    f.clock.now = 89;
    f.fsm.Poll();
    assert(f.adapter.notifications.size() == 3);
    f.clock.now = 90;
    f.fsm.Poll();
    assert(f.adapter.notifications.size() == 4 && f.fsm.Blocked());
    assert(f.Submit() == Machine::SubmitResult::Rejected);
    uint64_t delay;
    assert(f.fsm.NextPollDelayMs(delay) && delay == 0);
    f.fsm.Poll();
    assert(f.fsm.NextPollDelayMs(delay) && delay == 1000);
    assert(f.adapter.disconnects.size() == 1);
    f.clock.now = 1089;
    f.fsm.Poll();
    assert(f.adapter.disconnects.size() == 1);
    f.clock.now = 1090;
    f.fsm.Poll();
    assert(f.adapter.disconnects.size() == 2);
    f.fsm.Disconnected(kLink);
    f.fsm.Poll();
    assert(f.adapter.disconnects.size() == 2);
    assert(f.fsm.Connected(kNext));
    f.fsm.SetReady(kNext, 3);
    assert(f.fsm.Capture(f.token));
    assert(f.Submit() == Machine::SubmitResult::Submitted);
}

void Tokens() {
    Fixture f;
    auto old = f.token;
    f.fsm.Deactivate();
    assert(f.fsm.Activate());
    assert(f.fsm.Submit(old, HidReport::Keyboard, 1) == Machine::SubmitResult::Rejected);
    assert(f.fsm.Capture(f.token));
    old = f.token;
    f.fsm.SetReady(kLink, 2);
    f.fsm.SetReady(kLink, 3);
    assert(f.fsm.Submit(old, HidReport::Keyboard, 1) == Machine::SubmitResult::Rejected);
    assert(f.fsm.Capture(f.token));
    old = f.token;
    f.fsm.Disconnected(kLink);
    assert(f.fsm.Connected(kNext));
    f.fsm.SetReady(kNext, 3);
    f.fsm.Disconnected(kLink);
    assert(f.fsm.Submit(old, HidReport::Keyboard, 1) == Machine::SubmitResult::Rejected);
    assert(f.fsm.Capture(f.token));
    assert(f.Submit(HidReport::Keyboard, 0x100) == Machine::SubmitResult::Rejected);
    assert(f.Submit(HidReport::Keyboard, 0) == Machine::SubmitResult::Rejected);
    assert(f.Submit(static_cast<HidReport>(3), 1) == Machine::SubmitResult::Rejected);
    assert(f.Submit() == Machine::SubmitResult::Submitted);
}

void Deactivate() {
    Fixture f;
    f.adapter.during_notify = [&](bool pressed) {
        if (pressed) {
            f.fsm.Deactivate();
            assert(f.Submit() == Machine::SubmitResult::Busy);
            f.fsm.Poll();
        }
    };
    assert(f.Submit() == Machine::SubmitResult::Submitted);
    assert(f.fsm.Activate());
    f.clock.now = 50;
    f.fsm.Poll();
    assert(f.adapter.notifications.size() == 2 && !f.adapter.notifications.back().pressed);
    assert(f.Submit() == Machine::SubmitResult::Rejected);
}

void PressResults() {
    Fixture f;
    f.adapter.results.push_back(HidNotifyResult::Rejected);
    assert(f.Submit() == Machine::SubmitResult::Rejected);
    assert(!f.fsm.Pending() && !f.fsm.Blocked());
    f.adapter.results.push_back(HidNotifyResult::Unknown);
    assert(f.Submit() == Machine::SubmitResult::Unsafe);
    assert(f.fsm.Blocked());
    f.fsm.Poll();
    assert(f.adapter.disconnects.size() == 1);
}

void Reentry() {
    {
        Fixture f;
        f.adapter.during_notify = [&](bool) {
            f.fsm.Disconnected(kLink);
            assert(f.fsm.Connected(kNext));
            f.fsm.SetReady(kNext, 3);
            f.fsm.Poll();
        };
        assert(f.Submit() == Machine::SubmitResult::Invalidated);
        assert(!f.fsm.Blocked() && !f.fsm.Pending());
        f.clock.now = 100;
        f.fsm.Poll();
        assert(f.adapter.notifications.size() == 1);
    }
    {
        Fixture f;
        f.adapter.during_notify = [&](bool pressed) {
            if (pressed)
                f.fsm.SetReady(kLink, 2);
        };
        f.adapter.results.push_back(HidNotifyResult::Rejected);
        assert(f.Submit() == Machine::SubmitResult::Invalidated);
        assert(f.fsm.Blocked());
        f.fsm.Poll();
        assert(f.adapter.disconnects.size() == 1);
    }
    {
        Fixture f;
        assert(f.Submit() == Machine::SubmitResult::Submitted);
        f.adapter.during_notify = [&](bool pressed) {
            if (!pressed) {
                f.fsm.SetReady(kLink, 2);
                f.fsm.SetReady(kLink, 3);
            }
        };
        f.clock.now = 50;
        f.fsm.Poll();
        assert(f.fsm.Blocked());
        f.fsm.Poll();
        assert(f.adapter.disconnects.size() == 1);
    }
    {
        Fixture f;
        f.adapter.results.push_back(HidNotifyResult::Unknown);
        assert(f.Submit() == Machine::SubmitResult::Unsafe);
        f.adapter.during_disconnect = [&] {
            f.fsm.Disconnected(kLink);
            assert(f.fsm.Connected(kNext));
            f.fsm.SetReady(kNext, 3);
        };
        f.fsm.Poll();
        assert(!f.fsm.Blocked() && f.fsm.Capture(f.token));
        assert(f.Submit() == Machine::SubmitResult::Submitted);
    }
}

void Lifecycle() {
    {
        Fixture f;
        assert(f.Submit() == Machine::SubmitResult::Submitted);
        f.fsm.Stop();
        assert(f.fsm.Terminal() && f.fsm.Blocked());
        assert(!f.fsm.Activate());
        f.adapter.during_disconnect = [&] {
            f.fsm.Stop();
            f.fsm.Poll();
        };
        f.fsm.Poll();
        f.fsm.Poll();
        assert(f.adapter.disconnects.size() == 1);
        f.clock.now = 50;
        f.fsm.Stop();
        f.fsm.Poll();
        assert(f.adapter.disconnects.size() == 1);
        assert(f.adapter.notifications.size() == 1);
        f.clock.now = 1000;
        f.fsm.Poll();
        assert(f.adapter.disconnects.size() == 2);
    }
    {
        Fixture f;
        f.adapter.during_notify = [&](bool) { f.fsm.HostLost(); };
        assert(f.Submit() == Machine::SubmitResult::Invalidated);
        assert(f.fsm.Terminal() && !f.fsm.Activate());
        f.fsm.Poll();
        assert(f.adapter.disconnects.empty());
        assert(!f.fsm.Connected(kNext));
    }
    {
        Fixture f;
        assert(!f.fsm.Connected(kNext));
        assert(f.fsm.Terminal());
    }
    {
        Fixture f;
        f.fsm.Disconnected(kLink);
        assert(!f.fsm.Connected(kLink));
        assert(f.fsm.Terminal());
    }
}

void RetrySuccessAndClock() {
    Fixture f;
    f.clock.now = 100;
    f.adapter.results = {HidNotifyResult::Accepted, HidNotifyResult::Rejected,
                         HidNotifyResult::Accepted};
    assert(f.Submit() == Machine::SubmitResult::Submitted);
    f.clock.now = 99;
    f.fsm.Poll();
    assert(f.adapter.notifications.size() == 1);
    f.clock.now = 150;
    f.fsm.Poll();
    f.clock.now = 170;
    f.fsm.Poll();
    assert(!f.fsm.Pending() && !f.fsm.Blocked());
    assert(f.adapter.notifications.size() == 3);
}

int main(int argc, char** argv) {
    assert(argc == 2);
    if (!std::strcmp(argv[1], "normal"))
        Normal();
    else if (!std::strcmp(argv[1], "retry"))
        Retry();
    else if (!std::strcmp(argv[1], "tokens"))
        Tokens();
    else if (!std::strcmp(argv[1], "deactivate"))
        Deactivate();
    else if (!std::strcmp(argv[1], "press-results"))
        PressResults();
    else if (!std::strcmp(argv[1], "reentry"))
        Reentry();
    else if (!std::strcmp(argv[1], "lifecycle"))
        Lifecycle();
    else if (!std::strcmp(argv[1], "retry-success-clock"))
        RetrySuccessAndClock();
    else
        return 2;
}
