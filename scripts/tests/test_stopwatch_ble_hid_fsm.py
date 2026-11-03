"""Compile and exercise the independent production HID FSM with a host adapter."""
import pathlib
import shutil
import subprocess
import tempfile
import unittest

TESTS = pathlib.Path(__file__).resolve().parent
BOARD = TESTS.parents[1] / "main/boards/m5stack/stopwatch"
COMPILER = shutil.which("c++") or shutil.which("g++")


@unittest.skipUnless(COMPILER, "requires a host C++ compiler")
class StopwatchBleHidFsmTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory(prefix="stopwatch-hid-fsm-")
        cls.addClassCleanup(cls.tmp.cleanup)
        cls.binary = pathlib.Path(cls.tmp.name) / "hid-fsm.exe"
        result = subprocess.run(
            [COMPILER, "-std=c++17", "-Wall", "-Wextra", "-Werror",
             "-I", str(BOARD), str(TESTS / "stopwatch_ble_hid_fsm_driver.cc"),
             "-o", str(cls.binary)], capture_output=True, text=True,
            encoding="utf-8", errors="replace", timeout=60)
        if result.returncode:
            raise AssertionError(result.stdout + result.stderr)

    def run_case(self, case):
        result = subprocess.run([str(self.binary), case], capture_output=True, text=True,
                                encoding="utf-8", errors="replace", timeout=10)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_normal_press_release(self):
        self.run_case("normal")

    def test_retries_and_disconnect(self):
        self.run_case("retry")

    def test_stale_tokens_and_reused_handles(self):
        self.run_case("tokens")

    def test_deactivation_preserves_committed_release(self):
        self.run_case("deactivate")

    def test_press_result_contract(self):
        self.run_case("press-results")

    def test_synchronous_reentry(self):
        self.run_case("reentry")

    def test_stop_and_host_loss_are_terminal(self):
        self.run_case("lifecycle")

    def test_retry_success_and_defensive_clock_check(self):
        self.run_case("retry-success-clock")
