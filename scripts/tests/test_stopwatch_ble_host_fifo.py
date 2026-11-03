"""Host FIFO schedule-model tests; these do not exercise production NimBLE."""
import pathlib
import shutil
import subprocess
import tempfile
import unittest

TESTS = pathlib.Path(__file__).resolve().parent
COMPILER = shutil.which("c++") or shutil.which("g++")


@unittest.skipUnless(COMPILER, "requires a host C++ compiler")
class StopwatchBleHostFifoTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory(prefix="stopwatch-ble-host-fifo-")
        cls.addClassCleanup(cls.tmp.cleanup)
        cls.binary = pathlib.Path(cls.tmp.name) / "host-fifo.exe"
        result = subprocess.run(
            [COMPILER, "-std=c++17", "-Wall", "-Wextra", "-Werror", "-pthread",
             str(TESTS / "stopwatch_ble_host_fifo_driver.cc"), "-o", str(cls.binary)],
            capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=60)
        if result.returncode:
            raise AssertionError(result.stdout + result.stderr)

    def run_case(self, case):
        result = subprocess.run([str(self.binary), case], capture_output=True, text=True,
                                encoding="utf-8", errors="replace", timeout=10)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_bounded_ui_during_stalled_host_and_full_queue(self):
        self.run_case("bounded-ui")

    def test_exit_during_press_releases_or_blocks(self):
        self.run_case("exit-release")

    def test_sketch_reset_keeps_blocked_wake_alive_while_owner_lives(self):
        self.run_case("sketch-reset-blocked-wake")

    def test_accepted_second_command_stalls_without_explicit_pump(self):
        self.run_case("missing-pump")

    def test_synchronous_callback_can_change_state_inside_queued_callback(self):
        self.run_case("sync-gap")

    def test_host_put_to_full_queue_can_deadlock(self):
        self.run_case("host-put-full")

    def test_controller_reuse_can_precede_host_callbacks(self):
        self.run_case("controller-reuse")

    def test_synchronous_notify_tx_sees_published_press(self):
        self.run_case("notify-tx")

    def test_fifo_duplicate_and_event_reuse(self):
        self.run_case("fifo-duplicate")

    def test_blocked_put_and_callback_before_put_returns(self):
        self.run_case("blocked-put")

    def test_queued_dispatch_is_serial_for_returning_callbacks(self):
        self.run_case("queued-dispatch-serial")

    def test_host_processed_reconnect_before_old_press(self):
        self.run_case("disconnect-first")

    def test_host_processed_reconnect_before_old_release(self):
        self.run_case("press-first")

    def test_page_generation_invalidates_old_work(self):
        self.run_case("page-generation")
