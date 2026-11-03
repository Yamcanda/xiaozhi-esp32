#pragma once

#include <cstdint>

namespace StopwatchBleRemote {

enum class State { Stopped, Advertising, Connecting, Connected, Error };
enum class ClearBondsResult { Idle, Pending, RestartRequired, Succeeded, Failed };
// A moment-in-time classification, including terminal conditions before Error
// is published. Retry is not a guarantee that a subsequent Start will succeed.
enum class Recovery { Retry, RestartRequired };
Recovery GetRecovery();

// This default-off experiment disables HID keys and currently refuses startup
// on ESP: IDF's NPL event allocator can assert and the poster cannot reserve its
// two events. The fake-only bridge exercises permanent poster/monitor lifetime,
// terminal loss/Stop, and retirement deadlines; it is not enabled on hardware.
// A watchdog depends on its task being scheduled; it cannot provide real-time,
// controller/radio isolation or a quiescence barrier. Deactivate only closes
// page actions; the independent heartbeat continues while the connection lives.
//
// Boolean results indicate command acceptance, not completion or HID delivery.
// A host reset or unverified shutdown requires reboot; other startup errors may
// be retried. Accepted Start requests do not imply the remote can restart.
// Advertising stop after reset is best-effort, not a controller/radio barrier.
// Security initiation can race reset or connection-handle reuse after its checks;
// these checks do not provide a host/controller serialization barrier.
// Activate starts BLE if needed. Deactivate immediately gates new page actions,
// cancels uncommitted queued HID/Pair commands, and keeps the connection alive.
// A key or touch atomically committed before deactivation may physically notify
// after it returns. A committed swipe finishes its bounded
// trajectory on the same secure, subscribed link before releasing, even after
// mode/page/Stop; this reduces truncated swipes becoming taps but cannot guarantee
// host interpretation.
// A touch subscription or suspend gate lost after commit invalidates that touch
// even if restored before its next frame; the link is blocked and disconnect retried.
// Release failure blocks the link and triggers disconnect retries, but
// handle reuse between a link check and notification can send an old press to a
// replacement link without a release. This race is not yet resolved.
// Deactivation never waits for NimBLE or the worker.
bool Activate();
void Deactivate();
// Compatibility alias for Activate. Stop is an explicit terminal operation for
// this boot after initialization, and cannot be dropped by a full key queue.
bool Start();
// Opens a 60-second window for new Just Works bonds while the page is active.
// Deactivation revokes the window and requests termination of newly rejected
// unbonded links while advertising is restricted asynchronously. A connection/SMP
// exchange already admitted can finish bonding after deactivation. If termination
// of a rejected link fails, its peer can also initiate SMP before disconnection;
// the input/security-initiation gate does not intercept peer SMP or store writes.
// Just Works does not authenticate the peer.
bool BeginPairing();
bool IsPairing();
// A peer requested repeat pairing and was rejected. This is diagnostic only:
// it does not prove the host forgot its bond. Cleared by successful encryption.
bool RepeatPairingRejected();
void Stop();
State GetState();
// Indicates an established link, including one that is not HID-ready or is in error.
bool HasConnection();
bool SendPptPrevious();
bool SendPptNext();
// Experimental absolute touchscreen gestures. Up/down name finger direction;
// pause is a center tap, whose effect depends on the phone and application.
// A momentary local snapshot of touchscreen authorization, including page and
// touch CCCD; not a reservation or delivery guarantee.
bool IsSwipeReady();
bool SendSwipeUp();
bool SendSwipePause();
bool SendSwipeDown();
bool SendMediaPrevious();
bool SendMediaNext();
bool SendMediaPlayPause();
bool SendVolumeUp();
bool SendVolumeDown();
// Cancels queued and popped-but-uncommitted HID actions, including concurrent calls
// that captured the old key generation. Does not cancel pairing or other actions.
// A press committed before this call may notify later; its release still runs
// under the existing link/security checks. This is not a controller/radio barrier.
void CancelPendingKeys();
// Disconnect resumes advertising after the connection has actually closed.
bool Disconnect();
// Records a reset intent; no bond is removed until a later boot, before BLE init.
// This uses IDF 6.1's private NimBLE namespace and is best-effort, not atomic.
// The worker disables BLE for this boot; restart manually after RestartRequired.
// A failed intent write may still persist; inspect the result after restarting.
// False on IDF versions whose private NimBLE NVS layout has not been checked.
bool ClearBondsSupported();
bool ClearBonds();
// Queue acceptance is not completion. Succeeded means the namespace was empty
// on restart, not a guarantee across SDK/partition changes, corruption or power loss.
ClearBondsResult GetClearBondsResult();

}  // namespace StopwatchBleRemote
