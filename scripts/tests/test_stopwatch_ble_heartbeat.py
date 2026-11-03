"""Actual backend heartbeat with controlled fake NPL, not a firmware scheduler test."""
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
class StopwatchBleHeartbeatTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory(prefix="stopwatch-heartbeat-")
        cls.addClassCleanup(cls.tmp.cleanup)
        tmp = pathlib.Path(cls.tmp.name)
        for header in (*HEADERS, "esp_attr.h"):
            path = tmp / header
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text('#include "stopwatch_ble_integration_stubs.h"\n', encoding="utf-8")
        cls.binary = tmp / "heartbeat.exe"
        result = subprocess.run(
            [COMPILER, "-std=c++17", "-Wall", "-Wextra", "-Werror", "-pthread",
             "-I", str(tmp), "-I", str(TESTS), "-I", str(BOARD),
             str(TESTS / "stopwatch_ble_heartbeat_driver.cc"), "-o", str(cls.binary)],
            capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=60)
        if result.returncode:
            raise AssertionError(result.stdout + result.stderr)
        cls.unreserved_binary = tmp / "unreserved.exe"
        result = subprocess.run(
            [COMPILER, "-std=c++17", "-Wall", "-Wextra", "-Werror", "-pthread",
             "-DSTOPWATCH_BLE_TEST_NO_RESERVATION", "-I", str(tmp), "-I", str(TESTS),
             "-I", str(BOARD), str(TESTS / "stopwatch_ble_heartbeat_driver.cc"),
             "-o", str(cls.unreserved_binary)], capture_output=True, text=True,
            encoding="utf-8", errors="replace", timeout=60)
        if result.returncode:
            raise AssertionError(result.stdout + result.stderr)
        cls.esp_binary = tmp / "esp-unreserved.exe"
        result = subprocess.run(
            [COMPILER, "-std=c++17", "-Wall", "-Wextra", "-Werror", "-pthread",
             "-DESP_PLATFORM=1", "-I", str(tmp), "-I", str(TESTS), "-I", str(BOARD),
             str(TESTS / "stopwatch_ble_heartbeat_driver.cc"), "-o", str(cls.esp_binary)],
            capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=60)
        if result.returncode:
            raise AssertionError(result.stdout + result.stderr)

    def test_unreserved_firmware_path_fails_closed(self):
        for binary in (self.unreserved_binary, self.esp_binary):
            with self.subTest(binary=binary.name):
                result = subprocess.run([str(binary), "unreserved"], capture_output=True,
                                        text=True, encoding="utf-8", errors="replace", timeout=10)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_scenarios(self):
        for scenario in ("success", "blocked", "early", "lost", "reset", "stop-start",
                         "unsynced", "poster-failure", "monitor-failure", "host-failure"):
            with self.subTest(scenario=scenario):
                result = subprocess.run([str(self.binary), scenario], capture_output=True,
                                        text=True, encoding="utf-8", errors="replace", timeout=10)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
