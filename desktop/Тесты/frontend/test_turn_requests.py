import os
os.environ['QT_QPA_PLATFORM'] = 'offscreen'
import unittest
from dataclasses import replace
from pathlib import Path
from unittest.mock import patch
from PySide6.QtWidgets import QApplication
from dashboard.scene import DashboardScene
from dashboard.controller import DashboardController
from dashboard.turns import ComfortTurns, TurnRequest, TurnEvent
from panel import PanelAdapter
from test_runtime import message
from runtime import parse_snapshot, BackendSession, encode

APP = QApplication.instance() or QApplication([])
ROOT = Path(__file__).resolve().parents[2]/'Исходники'


def request(modes, now=1., generation=0, ttl=.5):
    return TurnRequest(generation, modes[-1], now+ttl,
                       tuple(TurnEvent(index+1, mode, now-.01*(len(modes)-index-1))
                             for index, mode in enumerate(modes)))


class TurnRequestRegression(unittest.TestCase):
    def test_short_request_and_release_survive_one_snapshot(self):
        packet = message(1000)
        packet['turn_request'] = {'generation': 0, 'mode': 0, 'ttl_ms': 500,
            'events': [{'seq': 1, 'mode': 0, 'age_ms': 60},
                       {'seq': 2, 'mode': 1, 'age_ms': 40},
                       {'seq': 3, 'mode': 0, 'age_ms': 0}]}
        payload, _, _ = parse_snapshot(packet, 'session', 0, now=1000)
        self.assertIn('turn_request', payload,
                      'soft press then neutral must survive snapshot coalescing')
        model = ComfortTurns()
        model.accept(payload['turn_request'], 1.)
        self.assertEqual(model.visible(1.), (True, False))

    def test_three_pulses_with_fresh_neutral_and_no_snapshot_retrigger(self):
        for mode, expected in ((1, (True, False)), (2, (False, True))):
            model = ComfortTurns()
            sample = request([0, mode, 0])
            model.accept(sample, 1.)
            started = model.started_at
            previous = False
            rises = 0
            for step in range(65):
                now = 1.+step*.05
                # No new edges: periodic neutral renews source freshness only.
                model.accept(replace(sample, expires_at=now+.5), now)
                pair = model.visible(now)
                on = any(pair) if pair is not None else False
                if on and not previous: rises += 1
                if on: self.assertEqual(pair, expected)
                previous = on
            self.assertEqual(rises, 3)
            self.assertIsNone(model.started_at)
            self.assertIsNone(model.visible(started+3.1))

    def test_release_from_full_cannot_start_comfort(self):
        for modes in ([0, 3, 1, 0], [0, 4, 2, 0], [3, 1, 0], [4, 2, 0]):
            model = ComfortTurns()
            model.accept(request(modes), 1.)
            self.assertIsNone(model.visible(1.))
        model = ComfortTurns()
        model.accept(request([0, 1, 3, 1, 0]), 1.)
        self.assertIsNone(model.visible(1.))

    def test_periodic_held_soft_request_cannot_restart_completed_animation(self):
        model=ComfortTurns();sample=request([0,1]);model.accept(sample,1.)
        for step in range(1,40):
            now=1.+step*.1
            model.accept(replace(sample,expires_at=now+.5),now)
            model.visible(now)
        self.assertIsNone(model.started_at)
        self.assertIsNone(model.visible(5.))
        self.assertEqual(model.sequence,2)

    def test_initial_intermediate_without_neutral_is_ambiguous(self):
        model = ComfortTurns()
        model.accept(request([1, 0]), 1.)
        self.assertIsNone(model.visible(1.))

    def test_old_neutral_is_history_not_a_new_animation(self):
        model = ComfortTurns()
        sample = TurnRequest(0, 1, 1.5, (TurnEvent(1, 0, -9.), TurnEvent(2, 1, 1.)))
        model.accept(sample, 1.)
        self.assertEqual(model.visible(1.), (True, False))

    def test_source_loss_generation_unknown_and_overflow_cancel(self):
        for changed in (replace(request([0, 1, 0]), expires_at=1.),
                        request([0], generation=1), request([0, 1, -1]),
                        TurnRequest(0, 1, 1.5, (TurnEvent(7, 1, 1.),))):
            model = ComfortTurns(); model.accept(request([0, 1, 0]), 1.)
            model.accept(changed, 1.1)
            self.assertIsNone(model.visible(1.1))
        model = ComfortTurns(); model.accept(request([0, 1, 0]), 1.)
        self.assertIsNone(model.visible(1.51))
        model.accept(replace(request([0, 1, 0]), expires_at=3.), 2.)
        self.assertIsNone(model.visible(2.))
        model.accept(None, 2.)
        self.assertIsNone(model.visible(2.))

    def test_full_or_hazard_overrides_soft_without_resurrection(self):
        for modes in ([0, 1, 3], [0, 2, 4]):
            model = ComfortTurns(); model.accept(request(modes), 1.)
            self.assertIsNone(model.visible(1.))
        model = ComfortTurns()
        sample = replace(request([0, 1, 0]), hazard=True, hazard_expires_at=2.)
        model.accept(sample, 1.)
        self.assertIsNone(model.visible(1.))
        model.accept(replace(sample, hazard=False), 1.1)
        self.assertIsNone(model.visible(1.1))

    def test_latest_unambiguous_opposite_request_replaces_old(self):
        model = ComfortTurns()
        model.accept(request([0, 1, 0]), 1.)
        model.accept(request([0, 1, 0, 2, 0], now=1.2), 1.2)
        self.assertEqual(model.visible(1.2), (False, True))

    def test_stale_events_do_not_replay_and_delay_does_not_extend_timing(self):
        model = ComfortTurns()
        sample = request([0, 1, 0])
        model.accept(sample, 1.2)
        self.assertAlmostEqual(model.started_at, .99)
        model = ComfortTurns(); model.accept(replace(sample, expires_at=3.), 2.)
        self.assertIsNone(model.visible(2.))

    def test_burst_drain_keeps_edge_history_from_latest_snapshot(self):
        class Socket:
            def __init__(self, data): self.data = data
            def readAll(self): data=self.data; self.data=b''; return data
        session = BackendSession(ROOT)
        session.session='session'; session.ready=True
        first = message(1000)
        first['turn_request']={'generation':0, 'mode':1, 'ttl_ms':480,
            'events':[{'seq':1,'mode':0,'age_ms':40},{'seq':2,'mode':1,'age_ms':20}]}
        second=message(1020); second['seq']=2
        second['turn_request']={'generation':0,'mode':0,'ttl_ms':500,
            'events':[{'seq':1,'mode':0,'age_ms':60},{'seq':2,'mode':1,'age_ms':40},{'seq':3,'mode':0,'age_ms':0}]}
        session.socket=Socket(encode(first)+encode(second))
        frames=[]; session.snapshot.connect(frames.append)
        with patch('runtime.monotonic_ms', return_value=1020): session._read()
        self.assertEqual(len(frames),1)
        model=ComfortTurns(); model.accept(frames[0][0]['turn_request'],1.02)
        self.assertEqual(model.visible(1.02),(True,False))
        session.socket=None; session.deleteLater()

    def test_engine_proof_is_strict_and_each_validated_burst_sample_survives(self):
        class Socket:
            def __init__(self,data): self.data=data
            def readAll(self): data=self.data;self.data=b'';return data
        session=BackendSession(ROOT); session.session='session';session.ready=True
        frames=[]; validated=[]
        session.snapshot.connect(frames.append);session.validated_sample.connect(validated.append)
        packets=[]
        for seq,proof in ((1,990),(2,995),(3,995)):
            packet=message(1000);packet['seq']=seq;packet['engine_activity']={'last_running_ms':proof}
            packets.append(packet)
        session.socket=Socket(b''.join(encode(packet) for packet in packets))
        with patch('runtime.monotonic_ms',return_value=1000): session._read()
        self.assertEqual([item[3] for item in validated],[990,995,995])
        self.assertEqual(len(frames),1);self.assertEqual(len(frames[0]),3)
        regressed=message(1000);regressed['seq']=4;regressed['engine_activity']={'last_running_ms':994}
        session.socket=Socket(encode(regressed))
        with patch('runtime.monotonic_ms',return_value=1000),patch.object(session,'_fail') as failed:
            session._read();self.assertEqual(failed.call_args.args[1],'ipc_validation')
        session.socket=None;session.deleteLater()
        for value in ({}, {'last_running_ms':-1}, {'last_running_ms':True}, {'last_running_ms':float('nan')},
                      {'last_running_ms':1006}, {'last_running_ms':0,'other':0}, []):
            packet=message(1000);packet['engine_activity']=value
            with self.assertRaises(ValueError): parse_snapshot(packet,'session',0,now=1000)

    def test_scene_comfort_overrides_off_feedback_only_for_three_pulses(self):
        scene=DashboardScene(ROOT/'frontend/assets'); scene.timer.stop()
        controller=DashboardController(scene)
        scene._turn_clock=lambda:1.
        try:
            controller.apply_update({'turn_left':False,'turn_right':False,
                                     'turn_request':request([0,1,0])})
            self.assertTrue(scene.objects['turn_left'].isVisible())
            self.assertFalse(scene.objects['turn_right'].isVisible())
            self.assertIn('UI',scene.objects['turn_left'].toolTip())
            scene._turn_clock=lambda:1.6
            scene.advance(0)
            # Expiry beats completing the three pulses when CAN disappears.
            self.assertFalse(scene.objects['turn_left'].isVisible())
            controller.reset()
            self.assertIsNone(scene.comfort_turns.visible(1.))
        finally:
            controller.deleteLater();scene.deleteLater()

    def test_completed_comfort_releases_existing_diagnostic_authority(self):
        scene=DashboardScene(ROOT/'frontend/assets');scene.timer.stop()
        controller=DashboardController(scene)
        scene._turn_clock=lambda:1.
        try:
            sample=request([0,1,0]);controller.apply_update({'turn_left':False,'turn_right':True,'turn_request':sample})
            self.assertFalse(scene.objects['turn_right'].isVisible())
            # New neutral receipts keep the source fresh; they are not edges.
            for step in range(1,32):
                now=1.+step*.1
                scene._turn_clock=lambda value=now:value
                controller.apply_update({'turn_request':replace(sample,expires_at=now+.5)})
            self.assertIsNone(scene.comfort_turns.visible(4.1))
            self.assertTrue(scene.objects['turn_right'].isVisible())
        finally:
            controller.deleteLater();scene.deleteLater()

    def test_request_schema_and_period_are_strict(self):
        good={'generation':0,'mode':0,'ttl_ms':500,'events':[]}
        for key,value in (('mode',True),('mode',5),('ttl_ms',501),('generation',-1),('events',[{}]),('events',[{}]*17)):
            packet=message(); packet['turn_request']={**good,key:value}
            with self.assertRaises(ValueError): parse_snapshot(packet,'session',0,now=1000)
        for period in (0,399,2001,True,float('nan')):
            with self.assertRaises(ValueError): ComfortTurns(period)
        self.assertEqual(ComfortTurns(800).period,.8)


if __name__ == '__main__':
    unittest.main()
