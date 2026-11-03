"""Exercise the opt-in production lifecycle observer, not a firmware or radio test."""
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
class StopwatchBleHostObserverTests(unittest.TestCase):
    def test_production_observer_fails_closed(self):
        with tempfile.TemporaryDirectory(prefix="stopwatch-observer-") as directory:
            tmp = pathlib.Path(directory)
            for header in (*HEADERS, "esp_attr.h"):
                path = tmp / header
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text('#include "stopwatch_ble_backend_stubs.h"\n', encoding="utf-8")
            binary = tmp / "observer.exe"
            result = subprocess.run(
                [COMPILER, "-std=c++17", "-Wall", "-Wextra", "-Werror", "-pthread",
                 "-I", str(tmp), "-I", str(TESTS), "-I", str(BOARD),
                 str(TESTS / "stopwatch_ble_host_observer_driver.cc"), "-o", str(binary)],
                capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=60)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            result = subprocess.run([str(binary)], capture_output=True, text=True,
                                    encoding="utf-8", errors="replace", timeout=10)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
