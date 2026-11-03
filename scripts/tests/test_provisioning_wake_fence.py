"""Regression for stale detector events crossing Wi-Fi provisioning activation."""

import unittest

from scripts.tests import test_wake_word_policy as harness


class ProvisioningWakeFenceTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        # Reuse the production-method extraction and fake engine without changing
        # the shared harness (which is also used by the navigation tests).
        previous = harness.CHECKS
        marker = '    if (test == "'
        if marker not in previous:
            raise AssertionError("shared harness case dispatch not found")
        harness.CHECKS = previous.replace(marker, CHECK + marker, 1)
        platform = harness.PLATFORM
        field_reader = harness.fields
        def hooked_fields(header, names):
            result = field_reader(header, names)
            return result.replace("std::atomic<uint32_t> wake_word_event_policy_",
                                  "HookAtomic<uint32_t> wake_word_event_policy_")
        harness.fields = hooked_fields
        harness.PLATFORM = platform.replace(
            "void store(T value) { value_.store(value); }",
            "void store(T value) { auto hook = std::move(before_store); before_store = {}; "
            "if (hook) hook(); value_.store(value); }\n    std::function<void()> before_store;", 1)
        harness.PLATFORM = harness.PLATFORM.replace(
            "    T load() const { return value_.load(); }",
            "    T load() const { return value_.load(); }\n"
            "    T exchange(T value) { return value_.exchange(value); }", 1)
        try:
            harness.WakeWordPolicyTests.setUpClass.__func__(cls)
        finally:
            harness.CHECKS = previous
            harness.PLATFORM = platform
            harness.fields = field_reader

    run_case = harness.WakeWordPolicyTests.run_case

    def test_queued_and_late_wakes_are_fenced_without_changing_preference(self):
        self.run_case("provisioning_fence")


CHECK = r'''
    if (test == "provisioning_fence") {
        for (bool preference : {true, false}) {
            Application device;
            device.state_machine_.use_real_transitions = true;
            auto& service = device.audio_service_;
            auto& detector = *service.audio_engine_;
            device.Enable();
            const uint32_t old = device.wake_word_policy_.load();
            device.Detect();  // Real callback has already published the wake event.
            assert(device.events & MAIN_EVENT_WAKE_WORD_DETECTED);
            if (!preference) {
                device.SetWakeWordDetectionEnabled(false);
                device.Drain();
            }
            const auto before = device.wake_word_policy_.load();
            device.state_machine_.state = kDeviceStateWifiConfiguring;
            device.events |= MAIN_EVENT_NETWORK_CONNECTED | MAIN_EVENT_STATE_CHANGED;
            device.FlushEvents();  // Network, state, then copied wake event.
            assert(device.GetDeviceState() == kDeviceStateActivating);
            assert((device.wake_word_policy_.load() & 1U) == unsigned(preference));
            assert(device.wake_word_policy_.load() != before);
            assert(!service.wake_word_detection_requested_ && !service.IsWakeWordRunning());
            assert(device.protocol_->opens == 0 && detector.encodes == 0);
            // A callback that was already in flight must not publish an old token.
            device.events = 0;
            device.callbacks.on_wake_word_detected("Late", old);
            assert(!(device.events & MAIN_EVENT_WAKE_WORD_DETECTED));
            device.ota_ = std::make_unique<Ota>();
            device.HandleActivationDoneEvent();
            device.ApplyIdleStateAudio();
            assert(service.IsWakeWordRunning() == preference);
            if (!preference) {
                device.SetWakeWordDetectionEnabled(true);
                device.Drain();
            }
            assert(detector.policy == device.wake_word_policy_.load());
            device.Detect();
            device.HandleWakeWordDetectedEvent();
            device.Drain();
            assert(device.GetDeviceState() == kDeviceStateListening);
            assert(device.protocol_->opens == 1);
        }
        // Pause a real callback after it passed its epoch check. It may still
        // publish a bit after the fence, but consumption must reject that token.
        Application inflight;
        inflight.state_machine_.use_real_transitions = true;
        inflight.Enable();
        inflight.state_machine_.state = kDeviceStateWifiConfiguring;
        inflight.wake_word_event_policy_.before_store = [&]() {
            inflight.HandleNetworkConnectedEvent();
            assert(inflight.GetDeviceState() == kDeviceStateActivating);
        };
        inflight.Detect();
        assert(inflight.events & MAIN_EVENT_WAKE_WORD_DETECTED);
        inflight.HandleWakeWordDetectedEvent();
        assert(inflight.GetDeviceState() == kDeviceStateActivating);
        assert(inflight.protocol_->opens == 0);
        // Existing activation wake behavior outside Wi-Fi provisioning remains.
        Application starting;
        starting.state_machine_.use_real_transitions = true;
        starting.Enable();
        starting.Detect();
        starting.state_machine_.state = kDeviceStateStarting;
        starting.events |= MAIN_EVENT_NETWORK_CONNECTED | MAIN_EVENT_STATE_CHANGED;
        starting.FlushEvents();
        assert(starting.GetDeviceState() == kDeviceStateIdle);
        return 0;
    }
'''
