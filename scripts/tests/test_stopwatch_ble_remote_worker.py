"""Exercise the BLE worker's fail-closed stop ordering with host fakes.

These tests simulate worker-visible callbacks only; they do not establish a
controller/host quiescence barrier or validate radio behavior.
"""
import pathlib
import shutil
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
SOURCE = ROOT / "main/boards/m5stack/stopwatch/stopwatch_ble_remote.cc"
COMPILER = shutil.which("c++") or shutil.which("g++")

PREAMBLE = r'''
#include <atomic>
#include <cassert>
#include <cstdint>
#include <deque>
#include <stdexcept>
#include <string>

enum class State { Stopped, Advertising, Connecting, Connected, Error };
enum class ClearBondsResult { Idle, Pending, Succeeded, Failed };
enum class Kind : uint8_t { Start, Stop, Pair, Key, Disconnect, Clear };
struct Command {
    Kind kind;
    uint16_t code = 0;
    uint8_t report = 0;
    uint16_t conn = 0;
    uint32_t epoch = 0;
    uint32_t page_generation = 0;
};
constexpr uint16_t kNoConnection = 0xffff;
constexpr int BLE_HS_EALREADY = 1;
constexpr int64_t kStopWaitUs = 5000000, kCleanupRetryUs = 1000000, kPairingWindowUs = 60000000;
constexpr int64_t kAdvResourceRetryUs = 200000, kSecurityEventWaitUs = 1000000;
constexpr unsigned kMaxAdvResourceAttempts = 6;
constexpr int BLE_HS_ENOMEM = 2;
enum class AdvertiseResult { Done, ResourceBusy, Failed };
std::atomic<State> s_state{State::Stopped};
std::atomic<ClearBondsResult> s_clear_result{ClearBondsResult::Pending};
std::atomic<bool> s_worker_enabled{false}, s_synced{true}, s_storage_dirty{false}, s_shutdown_unverified{false}, s_unavailable{false};
std::atomic<bool> s_page_active{true}, s_link_blocked{false}, s_encrypted{false};
std::atomic<uint16_t> s_connection{42};
std::atomic<uint32_t> s_pair_deadline_ms{0}, s_epoch{0}, s_link_epoch{0}, s_page_generation{1};
bool s_advertising_pair_mode = false;
int s_queue_lock = 0;
std::deque<Command> commands;
int64_t now = 0;
bool active = true;
int advertise_calls = 0, terminate_calls = 0, adv_stop_calls = 0, start_commands = 0;
int64_t restart_time = -1, first_terminate_time = -1;
std::string scenario;
constexpr const char* kTag = "test";
#define ESP_LOGE(...) ((void)0)
#define ESP_LOGW(...) ((void)0)
#define ESP_LOGI(...) ((void)0)
#define pdTRUE 1
#define pdMS_TO_TICKS(ms) (ms)
#define portENTER_CRITICAL(lock) ((void)(lock))
#define portEXIT_CRITICAL(lock) ((void)(lock))
int64_t esp_timer_get_time() { return now; }
bool Pop(Command& command) {
    if (commands.empty()) return false;
    command = commands.front();
    commands.pop_front();
    if (command.kind == Kind::Start && ++start_commands == 2) restart_time = now;
    return true;
}
bool InitBle() { return true; }
void UpdateState() { if (s_state.load() != State::Error) s_state.store(State::Stopped); }
bool ble_gap_adv_active() { return active; }
int ble_gap_adv_stop() { ++adv_stop_calls; active = false; return 0; }
bool Terminate() {
    if (s_connection.load() == kNoConnection) return true;
    if (first_terminate_time < 0) first_terminate_time = now;
    ++terminate_calls;
    return true;
}
bool TerminateMatching(uint16_t conn, uint32_t link) {
    if (conn != s_connection.load() || link != s_link_epoch.load() || !s_link_blocked.load()) return true;
    return Terminate();
}
bool PairingOpen() { return false; }
void BlockLink(uint16_t conn, uint32_t link_epoch) {
    if (conn != kNoConnection && conn == s_connection.load() && link_epoch == s_link_epoch.load()) {
        s_link_blocked.store(true);
        ++s_epoch;
    }
}
void SendKey(const Command&) {}
void ClearInWorker(const Command&) { s_clear_result.store(ClearBondsResult::Failed); }
AdvertiseResult Advertise() { ++advertise_calls; return AdvertiseResult::Done; }
int ble_gap_security_initiate(uint16_t) { return 0; }
void ulTaskNotifyTake(int, int ms) {
    now += int64_t(ms) * 1000;
    if (scenario == "late" && now == 200000) s_connection.store(42);
    if (now >= 7000000) throw std::runtime_error("done");
}
'''

DRIVER = r'''
int main(int argc, char** argv) {
    assert(argc == 2);
    scenario = argv[1];
    if (scenario == "unsynced") { s_synced = false; active = false; s_connection = kNoConnection; }
    if (scenario == "late") { active = false; s_connection = kNoConnection; }
    commands = {{Kind::Start}, {Kind::Stop}, {Kind::Start}, {Kind::Clear}};
    try { Worker(nullptr); } catch (const std::runtime_error&) {}
    assert(commands.empty());
    assert(s_shutdown_unverified && s_state == State::Error);
    assert(!s_worker_enabled);
    assert(s_clear_result == ClearBondsResult::Failed);
    assert(advertise_calls == 0);
    if (scenario == "stuck") {
        assert(restart_time >= kStopWaitUs);
        assert(!active && adv_stop_calls == 1);
        assert(terminate_calls >= 5 && terminate_calls <= 8);
    } else if (scenario == "unsynced") {
        assert(restart_time >= kStopWaitUs);
        assert(terminate_calls == 0 && adv_stop_calls == 0);
    } else if (scenario == "late") {
        // Host-visible stop completes before the delayed CONNECT callback.
        assert(restart_time == 0);
        assert(first_terminate_time >= 200000);
        assert(terminate_calls >= 5 && terminate_calls <= 8);
    } else assert(false);
}
'''


@unittest.skipUnless(COMPILER, "requires a host C++ compiler")
class StopwatchBleRemoteWorkerTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory(prefix="stopwatch-ble-worker-")
        cls.addClassCleanup(cls.tmp.cleanup)
        cls.binary = pathlib.Path(cls.tmp.name) / "worker.exe"
        source = SOURCE.read_text(encoding="utf-8")
        worker = "void Worker(void*) {" + source.split("void Worker(void*) {", 1)[1].split("\nbool EnsureWorker()", 1)[0]
        result = subprocess.run([COMPILER, "-std=c++17", "-Wall", "-Wextra", "-Werror", "-x", "c++", "-", "-o", str(cls.binary)],
                                input=PREAMBLE + worker + DRIVER, text=True, encoding="utf-8", errors="replace",
                                capture_output=True, timeout=60)
        if result.returncode:
            raise AssertionError(result.stdout + result.stderr)

    def test_stuck_disconnect_does_not_block_queue(self):
        self.run_case("stuck")

    def test_missing_sync_does_not_block_queue(self):
        self.run_case("unsynced")

    def test_delayed_connection_still_gets_cleanup(self):
        self.run_case("late")

    def run_case(self, scenario):
        result = subprocess.run([str(self.binary), scenario], text=True, encoding="utf-8", errors="replace",
                                capture_output=True, timeout=10)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
