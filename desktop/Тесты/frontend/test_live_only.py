"""A reusable scene starts neutral and never invents changing telemetry."""
import os
os.environ['QT_QPA_PLATFORM']='offscreen'
from pathlib import Path
import unittest
from PySide6.QtCore import QCoreApplication,QEvent
from PySide6.QtTest import QTest
from PySide6.QtWidgets import QApplication
from dashboard.controller import DashboardController
from dashboard.scene import DashboardScene
from dashboard.telemetry import INDICATORS,TelemetryState

ROOT=Path(__file__).resolve().parents[2]/'Исходники/frontend'
APP=QApplication.instance() or QApplication([])


class LiveOnlyBehavior(unittest.TestCase):
    def setUp(self):
        self.scene=DashboardScene(ROOT/'assets')
        self.scene.timer.stop()
        self.controller=None

    def tearDown(self):
        if self.controller:self.controller.deleteLater()
        self.scene.deleteLater()
        QCoreApplication.sendPostedEvents(None,QEvent.Type.DeferredDelete)

    def test_scene_alone_starts_with_zero_values_and_no_requested_lamps_or_turns(self):
        self.assertEqual((self.scene.speed,self.scene.rpm,self.scene.fuel,self.scene.coolant),(None,0,None,None))
        self.assertFalse(any(self.scene.indicator_states.values()))
        for name in INDICATORS:
            self.assertEqual(self.scene.objects[name].isVisible(),False,name)
        self.assertFalse(self.scene.objects['turn_left'].isVisible())
        self.assertFalse(self.scene.objects['turn_right'].isVisible())

    def test_values_and_lamp_requests_hold_while_visual_effects_continue(self):
        self.controller=DashboardController(self.scene)
        self.controller.input.submit({'rpm':800,'speed_kmh':37,'fuel_percent':63,'coolant_c':91,
                                      'indicators':{'engine':True,'high_beam':True},'turn_left':True})
        APP.processEvents()
        state=self.controller.state
        phase=self.scene.planet.phase
        saw_glitch=False
        for _ in range(800):
            self.scene.advance(.025)
            saw_glitch |= self.scene.glitch_clock.active
        self.assertEqual(self.controller.state,state)
        self.assertEqual((self.scene.speed,self.scene.fuel,self.scene.coolant),(37,63,91))
        self.assertEqual(self.scene._target_rpm,800)
        self.assertEqual(self.scene.indicator_states,dict(state.indicators))
        self.assertNotEqual(self.scene.planet.phase,phase)
        self.assertGreater(self.scene.geometry.time,19)
        self.assertTrue(saw_glitch)
        self.scene.timer.start()
        QTest.qWait(150)
        self.assertEqual(self.controller.state,state)
        self.scene.timer.stop()
        self.controller.input.submit({'rpm':4000,'turn_left':False})
        APP.processEvents()
        self.assertEqual(self.scene.speed,37)
        self.assertFalse(self.scene.objects['turn_left'].isVisible())
        self.controller.reset()
        self.assertEqual(self.controller.state,TelemetryState())
        self.assertTrue(self.scene.visual_effects_enabled)
        self.assertTrue(self.scene.planet.motion_enabled)
