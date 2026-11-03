// Exercises the opt-in, fail-closed observer in the actual production backend.
// Fake host callbacks run serially here; this is not a controller or IDF test.
#define CONFIG_STOPWATCH_BLE_HOST_OBSERVER_EXPERIMENTAL 1
// The legacy serial observer fake has infallible in-memory event construction.
#define STOPWATCH_BLE_TEST_RESERVED_NPL_EVENTS 1
#define main legacy_backend_driver_main
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wreturn-type"
#include "stopwatch_ble_backend_driver.cc"
#pragma GCC diagnostic pop
#undef main

int main() {
    start();
    ready();
    assert(s_observer_connected && s_observer_link.handle == 1 && s_observer_link.epoch == 1);
    // Activation is deliberately test-only: production has no page/command bridge.
    assert(s_observer.Activate());
    decltype(s_observer)::Token token{};
    assert(s_observer.Capture(token));
    assert(!SendPptNext() && !SendMediaNext());
    assert(!IsSwipeReady() && !SendSwipeUp() && !SendSwipePause() && !SendSwipeDown());
    step();
    assert(fake::notifications.empty());

    subscribe(1, s_keyboard_handle, false);
    assert(s_observer.Submit(token, stopwatch_ble::HidReport::Keyboard, 0x4f) ==
           decltype(s_observer)::SubmitResult::Rejected);
    subscribe(1, s_keyboard_handle, true);
    assert(s_observer.Capture(token));
    control({0});
    assert(s_observer.Submit(token, stopwatch_ble::HidReport::Keyboard, 0x4f) ==
           decltype(s_observer)::SubmitResult::Rejected);
    control({1});
    assert(s_observer.Capture(token));
    const auto first = s_observer_link;
    disconnect_event(1);
    connect(1, address(1));
    encrypt(1, true, true);
    subscribe(1, s_keyboard_handle, true);
    assert(s_observer_link.epoch == first.epoch + 1);
    assert(s_observer.Submit(token, stopwatch_ble::HidReport::Keyboard, 0x4f) ==
           decltype(s_observer)::SubmitResult::Rejected);
    assert(s_observer.Capture(token));
    fake::write_rc = 1;
    ble_store_value value{};
    assert(StoreWrite(BLE_STORE_OBJ_TYPE_OUR_SEC, &value) == 1);
    assert(s_observer.Submit(token, stopwatch_ble::HidReport::Keyboard, 0x4f) ==
           decltype(s_observer)::SubmitResult::Rejected);
    assert(!s_observer.Capture(token));
    OnReset(1);
    assert(s_observer.Terminal() && !s_observer.Capture(token));
    OnSync();  // A later host sync cannot revive this observer.
    assert(s_observer.Terminal() && !s_observer.Capture(token));
    Stop();
    assert(!SendPptNext() && fake::notifications.empty());
    finish();
}
