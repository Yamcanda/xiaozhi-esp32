"""Deterministic tests of the actual Stopwatch BLE backend with fake IDF APIs.

The fake store/controller does not implement SMP, actual NVS, NimBLE scheduling,
or radio behavior. Hardware security and persistence still require device tests.
"""
import pathlib
import shutil
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
BOARD = ROOT / "main/boards/m5stack/stopwatch"
TESTS = ROOT / "scripts/tests"
COMPILER = shutil.which("c++") or shutil.which("g++")

# The production source includes IDF headers by their real names. Redirect them
# to a single fake API in an isolated temporary include directory.
HEADERS = (
    "sdkconfig.h", "esp_log.h", "esp_timer.h", "esp_idf_version.h", "nvs.h", "freertos/FreeRTOS.h",
    "freertos/task.h", "host/ble_att.h", "host/ble_gap.h", "host/ble_gatt.h",
    "host/ble_hs.h", "host/ble_sm.h", "host/ble_store.h", "host/ble_uuid.h",
    "host/util/util.h", "nimble/hci_common.h", "nimble/nimble_port.h",
    "nimble/nimble_port_freertos.h", "os/os_mbuf.h",
    "services/gap/ble_svc_gap.h", "services/gatt/ble_svc_gatt.h",
)


@unittest.skipUnless(COMPILER, "requires a host C++ compiler")
class StopwatchBleBackendTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory(prefix="stopwatch-ble-backend-")
        cls.addClassCleanup(cls.tmp.cleanup)
        tmp = pathlib.Path(cls.tmp.name)
        for header in HEADERS:
            path = tmp / header
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text('#include "stopwatch_ble_backend_stubs.h"\n', encoding="utf-8")
        cls.binary = tmp / "ble-backend.exe"
        result = subprocess.run(
            [COMPILER, "-std=c++17", "-Wall", "-Wextra", "-Werror", "-pthread",
             "-I", str(tmp), "-I", str(TESTS), "-I", str(BOARD),
             str(TESTS / "stopwatch_ble_backend_driver.cc"), "-o", str(cls.binary)],
            capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=60)
        if result.returncode:
            raise AssertionError(result.stdout + result.stderr)

    def run_case(self, name):
        result = subprocess.run([str(self.binary), name], capture_output=True,
                                text=True, encoding="utf-8", errors="replace", timeout=10)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_pairing_window_and_known_peer_boundary(self):
        self.run_case("pairing")

    def test_pairing_deadline_sentinel_and_counter_wrap(self):
        self.run_case("pairing-wrap")

    def test_encryption_bond_subscription_and_suspend_gates(self):
        self.run_case("security")

    def test_swipe_touch_reports_and_availability(self):
        self.run_case("swipe-commands")

    def test_touch_diagnostics_are_throttled_and_do_not_grant_access(self):
        self.run_case("touch-diagnostics")

    def test_touch_descriptor_semantics(self):
        self.run_case("touch-descriptor")

    def test_touch_cancellation_finishes_committed_swipe(self):
        self.run_case("touch-abort")

    def test_touch_stops_on_reused_link(self):
        self.run_case("touch-link-change")

    def test_touch_down_failure_still_releases_and_blocks(self):
        self.run_case("touch-down-failure")

    def test_touch_transient_gate_loss_blocks_even_after_recovery(self):
        for case in ("touch-recovered-subscription", "touch-recovered-suspend"):
            with self.subTest(case=case):
                self.run_case(case)

    def test_touch_release_notify_gate_loss_or_link_replacement(self):
        for case in ("touch-release-subscription-race", "touch-release-suspend-race",
                     "touch-release-replacement-race"):
            with self.subTest(case=case):
                self.run_case(case)

    def test_touch_unsubscribe_blocks_link(self):
        self.run_case("touch-unsubscribe")

    def test_touch_move_and_release_failure_blocks_link(self):
        self.run_case("touch-failure")

    def test_mode_switch_cancels_uncommitted_keys_only(self):
        self.run_case("cancel-pending-keys")

    def test_swipe_commands_unavailable_when_backend_disabled(self):
        with tempfile.TemporaryDirectory(prefix="stopwatch-ble-disabled-") as directory:
            tmp = pathlib.Path(directory)
            (tmp / "sdkconfig.h").write_text("#define CONFIG_STOPWATCH_BLE_REMOTE 0\n", encoding="utf-8")
            driver = tmp / "disabled.cc"
            driver.write_text(
                '#include "stopwatch_ble_remote.h"\n'
                'int main() {\n'
                '    StopwatchBleRemote::CancelPendingKeys();\n'
                '    return StopwatchBleRemote::IsSwipeReady() || StopwatchBleRemote::SendSwipeUp() || '
                'StopwatchBleRemote::SendSwipePause() || '
                'StopwatchBleRemote::SendSwipeDown();\n'
                '}\n', encoding="utf-8")
            binary = tmp / "disabled.exe"
            result = subprocess.run(
                [COMPILER, "-std=c++17", "-Wall", "-Wextra", "-Werror", "-I", str(tmp),
                 "-I", str(BOARD), str(BOARD / "stopwatch_ble_remote.cc"), str(driver),
                 "-o", str(binary)], capture_output=True, text=True, encoding="utf-8",
                errors="replace", timeout=60)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            result = subprocess.run([str(binary)], capture_output=True, text=True,
                                    encoding="utf-8", errors="replace", timeout=10)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_host_and_worker_security_initiation_per_link(self):
        self.run_case("security-initiation")

    def test_security_complete_before_delayed_encryption_callback(self):
        self.run_case("security-event-delayed")

    def test_pending_security_failure_does_not_target_replacement(self):
        for scenario in ("security-pending-replacement", "security-pending-reuse",
                         "security-blocked-replacement", "security-blocked-reuse"):
            with self.subTest(scenario=scenario):
                self.run_case(scenario)

    def test_pending_security_failure_respects_stop_and_reset(self):
        for scenario in ("security-pending-reset", "security-pending-stop"):
            with self.subTest(scenario=scenario):
                self.run_case(scenario)

    def test_pending_security_failure_survives_retryable_error(self):
        self.run_case("security-pending-retry-error")

    def test_pending_security_success_during_retryable_error(self):
        self.run_case("security-pending-retry-success")

    def test_failed_encryption_event_before_or_after_retry(self):
        for scenario in ("security-failed-event-before-retry", "security-failed-event-after-retry"):
            with self.subTest(scenario=scenario):
                self.run_case(scenario)

    def test_pending_security_failure_rejects_failed_encryption_event(self):
        self.run_case("security-pending-failed-event")

    def test_pending_security_failure_rejects_failed_persistence(self):
        self.run_case("security-pending-persistence")

    def test_security_initiation_failure_still_blocks_link(self):
        self.run_case("security-failure")

    def test_security_success_during_failed_request(self):
        self.run_case("security-encrypted-during-request")

    def test_security_request_failure_after_link_replacement(self):
        self.run_case("security-link-change")

    def test_diagnostic_status_logs(self):
        self.run_case("diagnostics")

    def test_bonded_peer_reconnects_while_page_inactive(self):
        self.run_case("background-reconnect")

    def test_stale_commands_and_events_across_link_reuse(self):
        self.run_case("stale")

    def test_initialization_failure_can_be_retried(self):
        self.run_case("startup-retry")

    def test_pending_connect_does_not_fail_advertising(self):
        self.run_case("delayed-connect-adv-slot")

    def test_advertising_resource_retry_is_bounded_and_recoverable(self):
        self.run_case("advertise-resource-retry")

    def test_failed_connect_callback_allows_advertising_retry(self):
        self.run_case("advertise-failed-connect")

    def test_connect_callback_inside_failed_advertising_start(self):
        self.run_case("advertise-resource-connect-during-start")

    def test_advertising_resource_retry_rechecks_pairing_expiry(self):
        self.run_case("advertise-resource-pair-expiry")

    def test_pairing_revocation_during_advertising_setup(self):
        self.run_case("advertise-policy-change-during-setup")

    def test_advertising_resource_retry_rechecks_pairing_policy(self):
        self.run_case("advertise-resource-policy")

    def test_advertising_resource_retry_respects_terminal_lifecycle(self):
        for scenario in ("advertise-resource-reset", "advertise-resource-stop"):
            with self.subTest(scenario=scenario):
                self.run_case(scenario)

    def test_other_advertising_enomem_is_not_retried(self):
        for scenario in ("advertise-fields-enomem", "advertise-whitelist-enomem"):
            with self.subTest(scenario=scenario):
                self.run_case(scenario)

    def test_advertising_failure_can_be_retried_after_close(self):
        self.run_case("advertise-retry")

    def test_initialization_terminal_failures(self):
        for scenario in ("missing-store", "gatt-failure", "host-task-failure"):
            with self.subTest(scenario=scenario):
                self.run_case(scenario)

    def test_address_setup_failure_is_terminal(self):
        self.run_case("address-failure")

    def test_reset_after_retry_acceptance_stays_terminal(self):
        self.run_case("reset-racing-retry")

    def test_retry_after_pair_advertising_stop_failure(self):
        self.run_case("retry-failed-adv-stop")

    def test_retry_reconciles_open_advertising_after_expiry_or_close(self):
        for scenario in ("retry-expired-adv-stop", "retry-closed-adv-stop"):
            with self.subTest(scenario=scenario):
                self.run_case(scenario)

    def test_reset_during_retry_advertising_stop_remains_terminal(self):
        self.run_case("reset-during-retry-adv-stop")

    def test_host_reset_latches_with_queued_start_and_late_callbacks(self):
        self.run_case("host-reset-queued-start")

    def test_host_reset_latches_even_when_worker_disabled(self):
        self.run_case("host-reset-disabled")

    def test_reset_during_pair_advertising_stop_does_not_reopen_window(self):
        self.run_case("reset-during-pair-stop")

    def test_reset_during_whitelist_does_not_start_advertising(self):
        self.run_case("reset-during-whitelist")

    def test_reset_during_advertising_start_attempts_stop_and_retries(self):
        self.run_case("reset-during-adv-start")

    def test_persistence_failure_blocks_connection(self):
        self.run_case("persistence")

    def test_stop_during_press_still_releases(self):
        self.run_case("release")

    def test_failed_key_release_disconnects(self):
        self.run_case("release-failure")

    def test_saturated_queue_cannot_prevent_stop(self):
        self.run_case("queue-stop")

    def test_queued_restart_and_latched_hid_gates(self):
        self.run_case("shutdown-restart")

    def test_callbacks_preserve_shutdown_cleanup_error(self):
        self.run_case("shutdown-error-callbacks")

    def test_navigation_preserves_connection_and_invalidates_hid(self):
        self.run_case("page-connection")

    def test_navigation_revokes_queued_and_open_pairing(self):
        self.run_case("page-pairing")

    def test_admitted_pairing_can_complete_after_navigation(self):
        self.run_case("page-pair-inflight")

    def test_navigation_during_press_still_releases(self):
        self.run_case("page-release")

    def test_deactivation_cannot_defeat_terminal_stop(self):
        self.run_case("page-queue-stop")

    def test_failed_release_blocks_input_and_retries_until_disconnect(self):
        self.run_case("unsafe-release-retry")

    def test_unsubscribe_during_press_blocks_until_disconnect(self):
        self.run_case("unsafe-unsubscribe-retry")

    def test_rejected_link_never_starts_security_and_retries_disconnect(self):
        self.run_case("rejected-link-retry")

    def test_page_exit_and_press_commit_are_ordered(self):
        self.run_case("key-commit-boundary")

    def setUp(self):
        if self._testMethodName != "test_known_defect_press_must_not_reach_reused_link":
            return
        self.reuse_result = subprocess.run(
            [str(self.binary), "press-link-reused-toctou"], capture_output=True,
            text=True, encoding="utf-8", errors="replace", timeout=10)
        # setUp errors are not masked by expectedFailure on the test method.
        if self.reuse_result.returncode not in (0, 42):
            raise RuntimeError(f"driver exited {self.reuse_result.returncode}: {self.reuse_result.stderr}")
        if (self.reuse_result.returncode == 42 and
                "KNOWN_DEFECT: stale press delivered to replacement peer without release" not in self.reuse_result.stderr):
            raise RuntimeError(f"missing defect evidence: {self.reuse_result.stderr}")

    @unittest.expectedFailure
    def test_known_defect_press_must_not_reach_reused_link(self):
        self.assertEqual(self.reuse_result.returncode, 0, self.reuse_result.stderr)

    def test_release_never_targets_reused_connection_handle(self):
        self.run_case("release-link-reused")

    def test_old_release_does_not_touch_replacement_link(self):
        self.run_case("old-link-replaced-release")

    def test_clear_requires_restart_and_preserves_other_namespaces(self):
        self.run_case("clear")

    def test_deactivation_cancels_uncommitted_clear(self):
        self.run_case("clear-cancel")

    def test_storage_error_revokes_queued_clear(self):
        self.run_case("clear-storage-race")

    def test_recovery_failure_blocks_controller_initialization(self):
        self.run_case("recovery-boot")

    def test_unknown_intent_and_complete_marker_with_bond_block_init(self):
        for mode in ("recovery-unknown", "recovery-complete-with-bond"):
            with self.subTest(mode=mode):
                self.run_case(mode)

    def test_recovery_completion_commit_and_marker_erase_failures_block_init(self):
        for mode in ("first-commit", "second-commit", "erase-key"):
            with self.subTest(mode=mode):
                self.run_case("recovery-completion-" + mode)

    def test_repeated_simulated_initializations_preserve_new_bond(self):
        self.run_case("recovery-multiple-init")

    def test_clear_failures_retain_intent_for_retry(self):
        for mode in ("intent", "erase", "iterate", "commit:nimble_bond"):
            with self.subTest(mode=mode):
                self.run_case("clear-failure-" + mode)
