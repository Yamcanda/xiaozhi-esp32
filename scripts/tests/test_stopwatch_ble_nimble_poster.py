"""Exercise the experimental actual NimBLE adapter using deterministic RTOS/NPL fakes."""
import pathlib
import shutil
import subprocess
import tempfile
import unittest

TESTS = pathlib.Path(__file__).resolve().parent
BOARD = TESTS.parents[1] / "main/boards/m5stack/stopwatch"
COMPILER = shutil.which("c++") or shutil.which("g++")


@unittest.skipUnless(COMPILER, "requires a host C++ compiler")
class ExperimentalNimblePosterTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory(prefix="stopwatch-nimble-poster-")
        cls.addClassCleanup(cls.tmp.cleanup)
        cls.binary = pathlib.Path(cls.tmp.name) / "nimble-poster.exe"
        result = subprocess.run(
            [COMPILER, "-std=c++17", "-Wall", "-Wextra", "-Werror", "-pthread",
             "-I", str(TESTS / "stopwatch_nimble_fake"), "-I", str(BOARD),
             str(TESTS / "stopwatch_ble_nimble_poster_driver.cc"), "-o", str(cls.binary)],
            capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=60)
        if result.returncode:
            raise AssertionError(result.stdout + result.stderr)

    def run_case(self, case):
        result = subprocess.run([str(self.binary), case], capture_output=True, text=True,
                                encoding="utf-8", errors="replace", timeout=10)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_nontrivial_command_rejected_at_compile_time(self):
        source = r'''
#include "stopwatch_ble_nimble_poster.h"
struct Command {
    int value{};
    Command& operator=(const Command& other) { value = other.value; return *this; }
};
using Poster = stopwatch_ble::experimental::NimblePoster<Command, 2, 4096>;
static_assert(sizeof(Poster) > 0, "instantiate poster");
'''
        source_path = pathlib.Path(self.tmp.name) / "bad_nimble_command.cc"
        source_path.write_text(source, encoding="utf-8")
        result = subprocess.run(
            [COMPILER, "-std=c++17", "-I", str(TESTS / "stopwatch_nimble_fake"),
             "-I", str(BOARD), "-fsyntax-only", str(source_path)],
            capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=60)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("Command must be trivially copyable and trivially copy-assignable",
                      result.stderr)

    def test_callback_completes_before_put_returns(self):
        self.run_case("early")

    def test_put_return_and_wake_boundary(self):
        self.run_case("return-first")

    def test_sequence_exhaustion_never_wraps(self):
        self.run_case("sequence-exhaustion")

    def test_bounded_mailbox_and_stop_during_blocked_put(self):
        self.run_case("full-stop")

    def test_reset_after_callback_claim(self):
        self.run_case("reset-claimed")

    def test_callback_dispatched_after_stop_is_suppressed(self):
        self.run_case("late")

    def test_task_creation_failure_is_permanent(self):
        self.run_case("create-failure")

    def test_missing_callback_remains_bounded_until_reset(self):
        self.run_case("lost")

    def test_pump_and_event_reuse_after_dispatch_boundary(self):
        self.run_case("pump")
