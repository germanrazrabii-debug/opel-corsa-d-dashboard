import os
os.environ.setdefault('QT_QPA_PLATFORM', 'offscreen')
import tempfile
import unittest
from pathlib import Path
from unittest.mock import Mock, patch

from PySide6.QtWidgets import QApplication
from power import IdlePolicy, PowerConfig, HibernateController, WindowsHibernateAction, load_power_config

APP = QApplication.instance() or QApplication([])


class Clock:
    def __init__(self): self.now = 1000
    def __call__(self): return self.now


class FakeLid:
    def __init__(self): self.value, self.revision = 0, 0
    def snapshot(self): return self.revision, self.value
    def set(self, value): self.value, self.revision = value, self.revision+1
    def close(self): pass


class PowerTests(unittest.TestCase):
    def setUp(self):
        self.clock = Clock()
        self.config = PowerConfig(enabled=True, idle_seconds=30)
        self.lid = FakeLid()
        patcher = patch('power.WindowsLidMonitor', return_value=self.lid)
        patcher.start()
        self.addCleanup(patcher.stop)

    def test_open_and_unknown_lid_block_and_closed_starts_full_interval(self):
        action = Mock()
        controller = HibernateController(self.config, clock=self.clock, action=action, flush=lambda: None)
        controller.timer.stop()
        for state in (1, None):
            self.lid.set(state)
            self.clock.now += 900000
            controller.check()
            controller._preflight(controller.generation)
            action.request.assert_not_called()
        self.lid.set(0)
        controller.check()
        self.clock.now += 29999
        controller.check()
        action.request.assert_not_called()
        self.clock.now += 1
        controller.check()
        controller._preflight(controller.generation)
        action.request.assert_called_once()
        controller.stop()

    def test_lid_open_cancels_queued_attempt_and_fast_open_close_resets(self):
        action = Mock()
        controller = HibernateController(self.config, clock=self.clock, action=action, flush=lambda: None)
        controller.timer.stop()
        self.clock.now += 30000
        controller.check()
        old_generation = controller.generation
        self.lid.set(1)
        controller._preflight(old_generation)
        action.request.assert_not_called()
        self.assertFalse(controller.inflight)
        self.lid.set(0)
        controller.check()
        self.clock.now += 29999
        self.lid.set(1)
        self.lid.set(0)
        controller.check()
        self.clock.now += 29999
        controller.check()
        action.request.assert_not_called()
        self.clock.now += 1
        controller.check()
        controller._preflight(controller.generation)
        action.request.assert_called_once()
        controller.stop()

    def test_lid_open_during_flush_prevents_os_request(self):
        action = Mock()
        controller = HibernateController(self.config, clock=self.clock, action=action,
            flush=lambda: self.lid.set(1))
        controller.timer.stop()
        self.clock.now += 30000
        controller.check()
        controller._preflight(controller.generation)
        action.request.assert_not_called()
        controller.stop()

    def test_unknown_startup_deadline_and_one_shot(self):
        policy = IdlePolicy(self.config, self.clock)
        self.clock.now += 29999
        self.assertFalse(policy.tick())
        self.clock.now += 1
        self.assertTrue(policy.tick())
        self.clock.now += 60000
        self.assertFalse(policy.tick())

    def test_any_fresh_300_cancels_and_restarts_full_interval(self):
        policy = IdlePolicy(self.config, self.clock)
        self.clock.now += 29999
        policy.observe(300, self.clock.now + 2000)
        self.clock.now += 1
        self.assertFalse(policy.tick())
        policy.observe(299, self.clock.now + 2000)
        self.clock.now += 29999
        self.assertFalse(policy.tick())
        self.clock.now += 1
        self.assertTrue(policy.tick())

    def test_fresh_running_ttl_expiry_counts_from_source_deadline(self):
        policy = IdlePolicy(self.config, self.clock)
        policy.observe(900, self.clock.now + 2000)
        self.clock.now += 31999
        self.assertFalse(policy.tick())
        self.clock.now += 1
        self.assertTrue(policy.tick())

    def test_missing_snapshot_and_disconnect_keep_low_countdown(self):
        policy = IdlePolicy(self.config, self.clock)
        policy.observe(0, self.clock.now + 2000)
        self.clock.now += 10000
        policy.observe(None, None)
        policy.disconnected()
        self.clock.now += 20000
        self.assertTrue(policy.tick())

    def test_disconnect_starts_unknown_after_running(self):
        policy = IdlePolicy(self.config, self.clock)
        policy.observe(800, self.clock.now + 2000)
        self.clock.now += 1000
        policy.disconnected()
        self.clock.now += 29999
        self.assertFalse(policy.tick())
        self.clock.now += 1
        self.assertTrue(policy.tick())

    def test_expired_running_packet_cannot_cancel(self):
        policy = IdlePolicy(self.config, self.clock)
        self.clock.now += 30000
        policy.observe(900, self.clock.now)
        self.assertTrue(policy.tick())

    def test_config_opt_in_invalid_and_offline_override(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory)/'power.ini'
            self.assertFalse(load_power_config(path).enabled)
            for contents in ('[Power]\nenabled=true\nidle_seconds=nope\n',
                             '[Power]\nenabled=true\nidle_seconds=29\n',
                             '[Power]\nenabled=true\nidle_seconds=3601\n',
                             '[Power]\nenabled=true\nidle_seconds=30\nextra=x\n',
                             '[Power]\nidle_seconds=30\n'):
                path.write_text(contents, encoding='utf-8')
                self.assertFalse(load_power_config(path).enabled)
            path.write_text('[Power]\nenabled=true\nidle_seconds=30\n', encoding='utf-8')
            self.assertTrue(load_power_config(path).enabled)
            self.assertFalse(load_power_config(path, offline=True).enabled)

    def test_controller_flushes_then_requests_without_backend_stop_or_retry(self):
        events = []
        callbacks = []
        class Action:
            def request(self, callback):
                events.append('request'); callbacks.append(callback)
        controller = HibernateController(self.config, clock=self.clock,
            action=Action(), flush=lambda: events.append('flush'))
        controller.timer.stop()
        self.clock.now += 30000
        controller.check()
        self.assertEqual(events, [])
        controller._preflight(controller.generation)
        self.assertEqual(events, ['flush', 'request'])
        callbacks.pop()(False, 'denied')
        self.assertEqual(events, ['flush', 'request'])
        self.clock.now += 30000
        controller.check()
        self.assertEqual(events.count('request'), 1)
        controller.accept(({'rpm': 600}, {'rpm': self.clock.now+2000}, {}))
        controller.disconnected('lost')
        self.clock.now += 30000
        controller.check()
        controller._preflight(controller.generation)
        self.assertEqual(events.count('request'), 2)
        controller.stop()

    def test_fresh_running_between_expiry_and_preflight_cancels_request(self):
        action = Mock()
        controller = HibernateController(self.config, clock=self.clock,
            action=action, flush=lambda: None)
        controller.timer.stop()
        self.clock.now += 30000
        controller.check()
        self.assertTrue(controller.preflight_pending)
        controller.accept(({'rpm': 300}, {'rpm': self.clock.now+2000}, {}))
        controller._preflight(controller.generation)
        action.request.assert_not_called()
        self.assertFalse(controller.inflight)
        controller.stop()

    def test_coalesced_high_proof_cancels_low_at_preflight_without_replay_extension(self):
        action = Mock()
        controller = HibernateController(self.config, clock=self.clock,
            action=action, flush=lambda: None)
        controller.timer.stop()
        self.clock.now += 30000
        controller.check()
        proof = self.clock.now-100
        packet = ({'rpm': 100}, {'rpm': self.clock.now+2000}, {}, proof)
        controller.accept(packet)
        controller._preflight(controller.generation)
        action.request.assert_not_called()
        restarted_at = controller.policy.idle_since
        self.clock.now += 10000
        controller.accept(({'rpm': 100}, {'rpm': self.clock.now+2000}, {}, proof))
        self.assertEqual(controller.policy.idle_since, restarted_at)
        self.clock.now += 20000
        controller.check()
        controller._preflight(controller.generation)
        action.request.assert_called_once()
        controller.stop()

    def test_invalid_or_future_coalesced_proof_does_not_reset_policy(self):
        for proof in (float('nan'), float('inf'), True, -1, 1000000, '30000'):
            policy = IdlePolicy(self.config, self.clock)
            self.clock.now += 1000
            initial = policy.idle_since
            policy.observe(100, self.clock.now+2000, proof)
            self.assertEqual(policy.idle_since, initial)

    def test_preflight_rechecks_after_log_flush_and_flush_failure_never_requests(self):
        for fail in (False, True):
            action = Mock()
            def flush():
                if fail:
                    raise OSError('flush failed')
                controller.accept(({'rpm': 500}, {'rpm': self.clock.now+2000}, {}))
            controller = HibernateController(self.config, clock=self.clock,
                action=action, flush=flush)
            controller.timer.stop()
            self.clock.now += 30000
            controller.check()
            controller._preflight(controller.generation)
            action.request.assert_not_called()
            self.assertFalse(controller.inflight)
            controller.stop()

    def test_disabled_policy_never_invokes_backend_or_action(self):
        action = Mock()
        controller = HibernateController(PowerConfig(),
            clock=self.clock, action=action)
        self.clock.now += 10**12
        controller.accept(({'rpm': 0}, {'rpm': self.clock.now+2000}, {}))
        controller.disconnected('lost')
        controller.check()
        action.request.assert_not_called()
        self.assertFalse(controller.timer.isActive())
        controller.stop()

    def test_accepted_request_resume_resets_without_backend_restart(self):
        action = Mock()
        controller = HibernateController(self.config,
            clock=self.clock, action=action, flush=lambda: None)
        controller.timer.stop()
        self.clock.now += 30000
        controller.check()
        controller._preflight(controller.generation)
        callback = action.request.call_args.args[0]
        callback(True, 'accepted')
        self.assertTrue(controller.request_accepted)
        self.clock.now += 900000
        controller.resume()
        self.assertFalse(controller.request_accepted)
        controller.check()
        self.assertEqual(action.request.call_count, 1)
        callback(False, 'old callback after resume')
        self.assertFalse(controller.request_accepted)
        controller.stop()

    def test_resume_clears_attempt_and_starts_new_full_interval(self):
        policy = IdlePolicy(self.config, self.clock)
        self.clock.now += 30000
        self.assertTrue(policy.tick())
        self.clock.now += 900000
        policy.resume()
        self.assertFalse(policy.tick())
        self.clock.now += 30000
        self.assertTrue(policy.tick())

    def test_windows_command_is_absolute_async_h_only_and_completion_is_once(self):
        with tempfile.TemporaryDirectory() as directory, patch('power.QProcess') as process_type:
            root = Path(directory)
            (root/'System32').mkdir()
            executable = root/'System32'/'shutdown.exe'
            executable.write_bytes(b'not an executable; QProcess is mocked')
            with patch.dict(os.environ, {'SystemRoot': str(root)}):
                action = WindowsHibernateAction()
                callback = Mock()
                action.request(callback)
                process_type.return_value.start.assert_called_once_with(str(executable), ['/h'])
                action._finished(0, process_type.ExitStatus.NormalExit)
                action._complete(False, 'late duplicate')
                callback.assert_called_once_with(True, 'request accepted')

    def test_windows_failed_command_and_non_absolute_root_are_rejected(self):
        with patch('power.QProcess') as process_type:
            with patch.dict(os.environ, {'SystemRoot': '.'}):
                action = WindowsHibernateAction()
                callback = Mock()
                action.request(callback)
                process_type.return_value.start.assert_not_called()
                self.assertFalse(callback.call_args.args[0])
            action.callback = callback = Mock()
            action._finished(5, process_type.ExitStatus.NormalExit)
            self.assertFalse(callback.call_args.args[0])

if __name__ == '__main__':
    unittest.main()
