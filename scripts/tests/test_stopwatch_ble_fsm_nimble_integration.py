"""Non-shipping composition test; fakes do not model a BLE controller or backend."""
import pathlib
import shutil
import subprocess
import tempfile
import unittest

TESTS = pathlib.Path(__file__).resolve().parent
BOARD = TESTS.parents[1] / "main/boards/m5stack/stopwatch"
COMPILER = shutil.which("c++") or shutil.which("g++")


@unittest.skipUnless(COMPILER, "requires a host C++ compiler")
class ExperimentalFsmNimbleCompositionTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory(prefix="stopwatch-fsm-nimble-")
        cls.addClassCleanup(cls.tmp.cleanup)
        cls.binary = pathlib.Path(cls.tmp.name) / "fsm-nimble.exe"
        result = subprocess.run(
            [COMPILER, "-std=c++17", "-Wall", "-Wextra", "-Werror", "-pthread",
             "-I", str(TESTS / "stopwatch_nimble_fake"), "-I", str(BOARD),
             str(TESTS / "stopwatch_ble_fsm_nimble_integration_driver.cc"),
             "-o", str(cls.binary)], capture_output=True, text=True,
            encoding="utf-8", errors="replace", timeout=60)
        if result.returncode:
            raise AssertionError(result.stdout + result.stderr)

    def run_case(self, case):
        result = subprocess.run([str(self.binary), case], capture_output=True, text=True,
                                encoding="utf-8", errors="replace", timeout=10)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_deactivate_and_delayed_release_retries(self):
        self.run_case("release")

    def test_exhausted_release_retries_block_and_disconnect(self):
        self.run_case("retry-stop")

    def test_stop_while_press_is_pending(self):
        self.run_case("stop-pressed")

    def test_callback_reentry_and_reused_handle_replacement(self):
        self.run_case("reentry-replacement")

    def test_blocked_host_queue_delays_release(self):
        self.run_case("blocked-release")

    def test_blocked_host_queue_and_external_reset(self):
        self.run_case("blocked-reset")
