"""Non-shipping actual backend + adapter composition with fake RTOS/NPL.

The harness manually composes Stop/reset and a simulated-clock test watchdog.
Untimestamped retirement observed only after its deadline is treated as a
failure, even if it actually occurred earlier. No actual backend hook, real-time
scheduler, firmware placement, radio behavior, or HID safety is validated.
"""
import pathlib
import shutil
import subprocess
import tempfile
import unittest

from test_stopwatch_ble_backend import HEADERS

TESTS = pathlib.Path(__file__).resolve().parent
BOARD = TESTS.parents[1] / "main/boards/m5stack/stopwatch"
COMPILER = shutil.which("c++") or shutil.which("g++")


@unittest.skipUnless(COMPILER, "requires a host C++ compiler")
class StopwatchBleIntegrationTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory(prefix="stopwatch-ble-integration-")
        cls.addClassCleanup(cls.tmp.cleanup)
        tmp = pathlib.Path(cls.tmp.name)
        for header in HEADERS:
            path = tmp / header
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text('#include "stopwatch_ble_integration_stubs.h"\n', encoding="utf-8")
        cls.binary = tmp / "ble-integration.exe"
        result = subprocess.run(
            [COMPILER, "-std=c++17", "-Wall", "-Wextra", "-Werror", "-pthread",
             "-I", str(tmp), "-I", str(TESTS), "-I", str(BOARD),
             str(TESTS / "stopwatch_ble_integration_driver.cc"), "-o", str(cls.binary)],
            capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=60)
        if result.returncode:
            raise AssertionError(result.stdout + result.stderr)

    def run_case(self, case):
        result = subprocess.run([str(self.binary), case], capture_output=True, text=True,
                                encoding="utf-8", errors="replace", timeout=10)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_manual_stop_closes_poster_and_backend_page_gate(self):
        self.run_case("blocked-stop")

    def test_manual_reset_closes_poster_and_backend_terminal_latch(self):
        self.run_case("blocked-reset")

    def test_simulated_deadline_closes_blocked_put(self):
        self.run_case("blocked-deadline")

    def test_early_callback_and_stalled_put_timeout_without_next_request(self):
        self.run_case("early-deadline")

    def test_lost_callback_manual_poll_suppresses_late_dispatch(self):
        self.run_case("lost-callback")

    def test_callback_after_deadline_before_poll_still_times_out(self):
        self.run_case("callback-after-deadline")

    def test_retirement_observed_before_deadline_allows_next_probe(self):
        self.run_case("normal-retirement")

    def test_delayed_poll_conservatively_rejects_untimestamped_retirement(self):
        self.run_case("delayed-poll")

    def test_delayed_callback_final_hook_prevents_retirement(self):
        self.run_case("delayed-final-hook")

    def test_backend_stop_alone_does_not_close_poster(self):
        self.run_case("backend-stop-gap")
