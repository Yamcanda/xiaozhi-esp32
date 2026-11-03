"""Actual BLE backend under a deterministic, bounded host-FIFO schedule model.

This is not NimBLE, a controller barrier, a firmware build, or a hardware test.
Each schedule runs the production worker in its own process with fake IDF APIs.
"""
import pathlib
import shutil
import subprocess
import tempfile
import unittest

TESTS = pathlib.Path(__file__).resolve().parent
# Redirect the production source's IDF headers to the existing fake API.
HEADERS = (
    "sdkconfig.h", "esp_log.h", "esp_timer.h", "esp_idf_version.h", "nvs.h", "freertos/FreeRTOS.h",
    "freertos/task.h", "host/ble_att.h", "host/ble_gap.h", "host/ble_gatt.h",
    "host/ble_hs.h", "host/ble_sm.h", "host/ble_store.h", "host/ble_uuid.h",
    "host/util/util.h", "nimble/hci_common.h", "nimble/nimble_port.h",
    "nimble/nimble_port_freertos.h", "os/os_mbuf.h",
    "services/gap/ble_svc_gap.h", "services/gatt/ble_svc_gatt.h",
)
BOARD = TESTS.parents[1] / "main/boards/m5stack/stopwatch"
COMPILER = shutil.which("c++") or shutil.which("g++")


@unittest.skipUnless(COMPILER, "requires a host C++ compiler")
class StopwatchBleProductionFifoTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory(prefix="stopwatch-ble-production-fifo-")
        cls.addClassCleanup(cls.tmp.cleanup)
        tmp = pathlib.Path(cls.tmp.name)
        for header in HEADERS:
            path = tmp / header
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text('#include "stopwatch_ble_backend_stubs.h"\n', encoding="utf-8")
        cls.binary = tmp / "production-fifo.exe"
        result = subprocess.run(
            [COMPILER, "-std=c++17", "-Wall", "-Wextra", "-Werror", "-pthread",
             "-I", str(tmp), "-I", str(TESTS), "-I", str(BOARD),
             str(TESTS / "stopwatch_ble_production_fifo_driver.cc"), "-o", str(cls.binary)],
            capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=60)
        if result.returncode:
            raise AssertionError(result.stdout + result.stderr)

    def run_case(self, name):
        result = subprocess.run([str(self.binary), name], capture_output=True,
                                text=True, encoding="utf-8", errors="replace", timeout=10)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_press_release_on_original_peer(self):
        self.run_case("baseline")

    def test_bounded_deferred_fifo_does_not_serialize_worker(self):
        self.run_case("bounded")

    def test_dispatched_reconnect_invalidates_old_key(self):
        self.run_case("reconnect-first")

    def test_synchronous_gap_callback_invalidates_queued_key(self):
        self.run_case("synchronous")

    def test_delayed_controller_connect_can_cross_pairing_windows(self):
        self.run_case("delayed-connect-pair")

    def setUp(self):
        cases = {
            "test_known_defect_host_visible_reuse_between_check_and_notify": (
                "host-visible-race",
                "KNOWN_DEFECT: host-visible replacement received stale press without release"),
            "test_known_defect_controller_reuse_before_host_dispatch": (
                "controller-leads",
                "KNOWN_DEFECT: controller replacement received stale HID report"),
            "test_known_defect_security_targets_reused_handle": (
                "security-reuse",
                "KNOWN_DEFECT: stale security request targeted replacement peer"),
            "test_known_defect_termination_targets_reused_handle": (
                "terminate-reuse",
                "KNOWN_DEFECT: stale termination targeted replacement peer"),
        }
        case = cases.get(self._testMethodName)
        if case is None:
            return
        self.race = subprocess.run([str(self.binary), case[0]], capture_output=True,
                                   text=True, encoding="utf-8", errors="replace", timeout=10)
        # Do not let expectedFailure mask a crash, timeout, or broken fixture.
        if self.race.returncode not in (0, 42):
            raise RuntimeError(f"driver exited {self.race.returncode}: {self.race.stderr}")
        if self.race.returncode == 42 and case[1] not in self.race.stderr:
            raise RuntimeError(f"missing defect evidence: {self.race.stderr}")

    @unittest.expectedFailure
    def test_known_defect_host_visible_reuse_between_check_and_notify(self):
        self.assertEqual(self.race.returncode, 0, self.race.stderr)

    @unittest.expectedFailure
    def test_known_defect_controller_reuse_before_host_dispatch(self):
        self.assertEqual(self.race.returncode, 0, self.race.stderr)

    @unittest.expectedFailure
    def test_known_defect_security_targets_reused_handle(self):
        self.assertEqual(self.race.returncode, 0, self.race.stderr)

    @unittest.expectedFailure
    def test_known_defect_termination_targets_reused_handle(self):
        self.assertEqual(self.race.returncode, 0, self.race.stderr)
