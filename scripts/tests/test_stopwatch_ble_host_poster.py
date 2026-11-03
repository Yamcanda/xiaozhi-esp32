"""Exercise the isolated actual host poster with a deterministic NPL fake."""
import pathlib
import shutil
import subprocess
import tempfile
import unittest

TESTS = pathlib.Path(__file__).resolve().parent
BOARD = TESTS.parents[1] / "main/boards/m5stack/stopwatch"
COMPILER = shutil.which("c++") or shutil.which("g++")


@unittest.skipUnless(COMPILER, "requires a host C++ compiler")
class StopwatchBleHostPosterTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory(prefix="stopwatch-host-poster-")
        cls.addClassCleanup(cls.tmp.cleanup)
        cls.binary = pathlib.Path(cls.tmp.name) / "host-poster.exe"
        result = subprocess.run(
            [COMPILER, "-std=c++17", "-Wall", "-Wextra", "-Werror", "-pthread",
             "-I", str(BOARD), str(TESTS / "stopwatch_ble_host_poster_driver.cc"),
             "-o", str(cls.binary)], capture_output=True, text=True,
            encoding="utf-8", errors="replace", timeout=60)
        if result.returncode:
            raise AssertionError(result.stdout + result.stderr)

    def run_case(self, case):
        result = subprocess.run([str(self.binary), case], capture_output=True, text=True,
                                encoding="utf-8", errors="replace", timeout=10)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_nontrivial_command_rejected_at_compile_time(self):
        source = r'''
#include "stopwatch_ble_host_poster.h"
struct Event {};
struct Adapter { using Event = ::Event; };
struct Lock {};
struct Command {
    int value{};
    Command& operator=(const Command& other) { value = other.value; return *this; }
};
using Poster = stopwatch_ble::HostPoster<Command, Adapter, Lock>;
static_assert(sizeof(Poster) > 0, "instantiate poster");
'''
        source_path = pathlib.Path(self.tmp.name) / "bad_host_command.cc"
        source_path.write_text(source, encoding="utf-8")
        result = subprocess.run(
            [COMPILER, "-std=c++17", "-I", str(BOARD), "-fsyntax-only", str(source_path)],
            capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=60)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("Command must be trivially copyable and trivially copy-assignable",
                      result.stderr)

    def test_callback_completes_before_put_returns(self):
        self.run_case("callback-before-return")

    def test_put_returns_before_callback(self):
        self.run_case("return-before-callback")

    def test_blocked_put_close_and_late_callback(self):
        self.run_case("blocked-put")

    def test_close_during_claimed_callback(self):
        self.run_case("close-after-claim")

    def test_pump_and_dispatcher_boundary(self):
        self.run_case("pump")

    def test_next_post_while_prior_callback_is_in_wake(self):
        self.run_case("wake-in-progress")
