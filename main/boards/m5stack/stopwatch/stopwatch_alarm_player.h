#pragma once

#include "sdkconfig.h"

#if CONFIG_STOPWATCH_LOCAL_APPS

#include <atomic>
#include <cstdint>
#include <functional>

class AudioService;

// Board-lifetime owner. Start/destruction are owner-task operations; requests
// and acknowledgements may be used from other tasks (including UI callbacks).
class StopwatchAlarmPlayer {
public:
    // The callback reports whether the requested output register write was verified.
    StopwatchAlarmPlayer(AudioService& audio, std::function<bool(bool)> motor);
    // Teardown joins the worker; do not destroy from an audio/UI callback or
    // from the motor callback. Stop callers before destruction begins; the
    // motor and AudioService must outlive us.
    ~StopwatchAlarmPlayer();
    StopwatchAlarmPlayer(const StopwatchAlarmPlayer&) = delete;
    StopwatchAlarmPlayer& operator=(const StopwatchAlarmPlayer&) = delete;

    // Creates one worker, without waiting for it or touching audio/hardware.
    // Idempotent after success; a failed task creation may be retried.
    bool Start();
    // Atomic request only: no allocation, I/O, waiting, or task notifications.
    // Stopping also cancels any pending or active click haptic.
    void SetRinging(bool ringing);
    // Non-blocking, best-effort short motor pulse. Requests are dropped while
    // ringing, stopping, already pulsing, before worker readiness, or while
    // motor state is unknown. Rapid clicks coalesce; they never queue. An
    // accepted click invalidates the stop acknowledgement until its motor-off
    // attempt has completed.
    void RequestHaptic();
    // Cancel pending/active haptic without stopping an alarm. An already-started
    // I2C HIGH cannot be revoked; the worker will attempt LOW asynchronously.
    void CancelHaptic();
    // Stop acknowledgement: no further audio or HIGH writes for this request,
    // and the first required LOW attempt has returned. If a write failed the
    // physical motor state is unknown; the worker keeps retrying LOW in the
    // background. A new request invalidates the acknowledgement. This does not
    // flush the shared decoder: up to 120 ms of submitted audio may remain;
    // gate voice until it drains. Before successful Start(), an idle request is
    // trivially acknowledged.
    bool IsStopped() const;

private:
    static void WorkerEntry(void* argument);
    void WorkerLoop();
    void SubmitPulse(uint32_t request);
    bool IsCurrent(uint32_t request) const;

    AudioService& audio_;
    std::function<bool(bool)> motor_;
    // Low bits encode idle/ringing/haptic; revisions prevent stale stop acks
    // from authorizing voice after an ABA or while a haptic is in flight.
    std::atomic<uint32_t> request_{0};
    std::atomic<uint32_t> stopped_request_{1};
    std::atomic<bool> motor_fault_{false};
    std::atomic<bool> started_{false};
    std::atomic<bool> shutdown_{false};
    std::atomic<bool> finished_{false};
};

#endif  // CONFIG_STOPWATCH_LOCAL_APPS
