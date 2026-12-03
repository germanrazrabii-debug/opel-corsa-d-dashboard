import os
os.environ['QT_QPA_PLATFORM']='offscreen'
import math
from pathlib import Path
import threading
import unittest
import tempfile

import numpy as np
from PySide6.QtCore import QCoreApplication, QEvent
from PySide6.QtGui import QFontDatabase, QImage
from PySide6.QtWidgets import QApplication

from dashboard.controller import DashboardController
from dashboard.scene import DashboardScene
from dashboard.telemetry import INDICATORS, TelemetryState, TelemetryUpdate
from dashboard.indicator_style import INDICATOR_COLORS, FuelDisplayPolicy, CoolantDisplayPolicy, RED, AMBER, GREEN, BLUE, WHITE

ROOT=Path(__file__).resolve().parents[2]/'Исходники/frontend'
APP=QApplication.instance() or QApplication([])
QFontDatabase.addApplicationFont(str(ROOT/'assets/fonts/DejaVuSans.ttf'))


class DashboardBehavior(unittest.TestCase):
    def setUp(self):
        self.scene=DashboardScene(ROOT/'assets')
        self.scene.timer.stop()
        self.controller=DashboardController(self.scene)

    def tearDown(self):
        APP.processEvents()
        self.controller.deleteLater()
        self.scene.deleteLater()
        QCoreApplication.sendPostedEvents(None,QEvent.Type.DeferredDelete)

    def test_exact_color_thresholds_and_continuity(self):
        for rpm,mix in [(0,0),(999,0),(1000,0),(2500,.5),(4000,1),
                        (5000,1.5),(6000,2),(8000,2)]:
            self.scene.set_rpm(rpm,immediate=True)
            self.assertAlmostEqual(self.scene.mix,mix)
        for boundary in (1000,4000,6000):
            self.assertLess(abs(self.scene.rpm_to_mix(boundary-.01)-
                                self.scene.rpm_to_mix(boundary+.01)),.00002)

    def test_calibrated_needle_crosses_every_actual_numeral_center(self):
        for index,(x,y) in enumerate(self.scene.calibration.centers):
            self.scene.set_rpm(index*1000,immediate=True)
            angle=math.radians(self.scene.needle.rotation())
            cross=(x-1024)*math.sin(angle)-(y-405)*math.cos(angle)
            self.assertAlmostEqual(cross,0,places=8)
            self.assertGreater((x-1024)*math.cos(angle)+(y-405)*math.sin(angle),0)
        angles=[self.scene.calibration.angle_for_rpm(rpm) for rpm in range(8001)]
        self.assertTrue(all(a<b for a,b in zip(angles,angles[1:])))

    def test_smoothing_settles_exactly_on_a_mark_without_overshoot(self):
        self.scene.set_rpm(1000)
        positions=[]
        for _ in range(100):
            self.scene.advance(.016)
            positions.append(self.scene.rpm)
        self.assertTrue(all(0<=p<=1000 for p in positions))
        self.assertEqual(positions[-1],1000)
        self.assertAlmostEqual(self.scene.needle.rotation(),self.scene.calibration.angles[1])

    def test_alarm_is_binary_starts_at_6000_and_stops_on_falling_rpm(self):
        self.scene.set_rpm(5999,immediate=True)
        self.assertFalse(self.scene.overrev)
        self.scene.set_rpm(6000,immediate=True)
        self.assertTrue(self.scene.overrev)
        self.assertEqual(self.scene.panel_root.opacity(),1)
        self.scene.advance(.2)
        self.assertEqual(self.scene.panel_root.opacity(),.08)
        self.scene.advance(.15)
        self.assertEqual(self.scene.panel_root.opacity(),1)
        for _ in range(100):
            self.scene.advance(.01)
            self.assertIn(self.scene.panel_root.opacity(),(1,.08))
        self.scene.set_rpm(5900)
        self.assertFalse(self.scene.overrev)
        self.assertEqual(self.scene.panel_root.opacity(),1)

    def test_needle_is_green_above_all_other_items_and_extends_past_rim(self):
        self.assertIsNone(self.scene.needle.parentItem())
        for item in self.scene.objects.values():
            if item is not self.scene.needle:
                self.assertIn(item.parentItem(),(self.scene.panel_root,self.scene.art_root,self.scene.semantic_root))
        self.assertIs(self.scene.art_root.parentItem(),self.scene.panel_root)
        for rpm in (0,4000,6000,8000):
            self.scene.set_rpm(rpm,immediate=True)
            self.scene.advance(.2)
            self.assertEqual(self.scene.needle.brush().color().name(),'#25f652')
            self.assertEqual(self.scene.needle.opacity(),1)
            self.assertEqual(self.scene.needle.zValue(),1000)
        self.assertGreaterEqual(self.scene.needle.path().boundingRect().right(),354)

    def test_turn_signal_on_is_continuous_until_off(self):
        self.scene.set_turn_signal('left',True)
        self.scene.set_turn_signal('right',False)
        self.assertTrue(self.scene.objects['turn_left'].isVisible())
        self.assertFalse(self.scene.objects['turn_right'].isVisible())
        self.scene.advance(.34)
        self.assertTrue(self.scene.objects['turn_left'].isVisible())
        self.scene.advance(.33)
        self.assertTrue(self.scene.objects['turn_left'].isVisible())
        self.scene.set_turn_signal('left',False)
        self.scene.advance(.66)
        self.assertFalse(self.scene.objects['turn_left'].isVisible())
        self.scene.advance(.4)
        self.scene.set_turn_signal('left',True)
        self.assertTrue(self.scene.objects['turn_left'].isVisible())

    def test_telemetry_from_worker_is_queued_copied_and_applied_in_gui_thread(self):
        payload={'rpm':1234,'speed_kmh':85,'fuel_percent':61,'indicators':{'abs':True}}
        receiver_threads=[]
        self.controller.stateChanged.connect(lambda _:receiver_threads.append(threading.get_ident()))
        producer=threading.Thread(target=lambda:self.controller.input.submit(payload))
        producer.start();producer.join()
        payload['indicators']['abs']=False
        self.assertIsNone(self.controller.state.rpm)
        APP.processEvents()
        self.assertEqual(receiver_threads,[threading.get_ident()])
        self.assertEqual(self.controller.state.rpm,1234)
        self.assertEqual(self.scene.speed,85)
        self.assertTrue(self.scene.objects['abs'].isVisible())

    def test_sparse_updates_preserve_other_values_and_other_indicators(self):
        self.controller.apply_update({'speed_kmh':87,'fuel_percent':63,
                                      'indicators':{'abs':True,'oil_level':True}})
        self.controller.apply_update({'rpm':2000,'indicators':{'abs':False}})
        self.assertEqual(self.scene.speed,87)
        self.assertEqual(self.scene.fuel,63)
        self.assertFalse(self.scene.objects['abs'].isVisible())
        self.assertTrue(self.scene.objects['oil_level'].isVisible())

    def test_negative_cold_coolant_reading_keeps_its_sign(self):
        self.controller.apply_update({'coolant_c':-25})
        self.assertEqual(self.scene.coolant_readout.value,'-25')
        self.assertEqual(len(self.scene.coolant_readout.glyph_items),3)

    def test_coolant_boundaries_color_the_complete_readout_independently_of_rpm(self):
        for temperature,color in ((-40,GREEN),(0,GREEN),(109,GREEN),(110,AMBER),
                                  (119,AMBER),(120,RED),(150,RED),(109,GREEN)):
            self.controller.input.submit({'coolant_c':temperature})
            APP.processEvents()
            for rpm in (0,4000,5900):
                self.scene.set_rpm(rpm,immediate=True)
                for name in ('coolant','coolant_unit','coolant_caption'):
                    self.assertEqual(self.scene.objects[name].color.name(),color)
                for glyph in self.scene.coolant_readout.glyph_items:
                    ink=glyph.color if hasattr(glyph,'color') else glyph.brush().color()
                    self.assertEqual(ink.name(),color)

    def test_coolant_color_matches_rounded_display_and_holds_without_new_input(self):
        for actual,shown,color in ((109.4,109,GREEN),(109.6,110,AMBER),
                                   (119.4,119,AMBER),(119.6,120,RED)):
            self.controller.apply_update({'coolant_c':actual})
            self.assertEqual(self.controller.state.coolant_c,actual)
            self.assertEqual(self.scene.coolant_readout.value,str(shown))
            self.assertEqual(self.scene.coolant_readout.color.name(),color)
        self.controller.apply_update({'speed_kmh':55,'rpm':2500})
        for _ in range(100):self.scene.advance(.025)
        self.assertEqual(self.scene.coolant_readout.value,'120')
        self.assertEqual(self.scene.coolant_readout.color.name(),RED)
        self.assertEqual(self.scene.coolant_readout.opacity(),1)
        self.assertEqual(self.scene.panel_root.opacity(),1)
        self.controller.reset()
        self.assertEqual(self.scene.coolant_readout.color.name(),WHITE)

    def test_coolant_coloring_keeps_the_external_overheat_lamp_independent(self):
        self.controller.apply_update({'coolant_c':120,'indicators':{'temperature_warning':False}})
        self.assertFalse(self.scene.objects['temperature_warning'].isVisible())
        self.controller.apply_update({'coolant_c':90,'indicators':{'temperature_warning':True}})
        self.assertEqual(self.scene.coolant_readout.color.name(),GREEN)
        self.assertTrue(self.scene.objects['temperature_warning'].isVisible())
        self.assertEqual(self.scene.objects['temperature_warning'].color.name(),RED)

    def test_coolant_policy_is_configurable_and_rejects_invalid_thresholds(self):
        policy=CoolantDisplayPolicy(high_c=108,critical_c=118)
        self.assertEqual((policy.color(107),policy.color(108),policy.color(118)),(GREEN,AMBER,RED))
        self.scene.coolant_policy=policy
        self.scene.set_values(coolant=118)
        self.assertEqual(self.scene.coolant_readout.color.name(),RED)
        for high,critical in ((120,110),(110,110),(-41,120),(110,151),(float('nan'),120)):
            with self.assertRaises(ValueError):CoolantDisplayPolicy(high,critical)

    def test_invalid_mixed_update_changes_nothing_and_ranges_are_clamped(self):
        initial=self.controller.state
        for bad in ({'rpm':1234,'fuel_percent':float('nan')},{'rpm':float('inf')},
                    {'rpm':True},{'turn_left':'false'},{'indicators':{'unknown':True}},
                    {'speed':50},{'track':None}):
            with self.assertRaises(ValueError):self.controller.input.submit(bad)
            APP.processEvents()
            self.assertEqual(self.controller.state,initial)
        update=TelemetryUpdate.parse({'rpm':9000,'speed_kmh':-2,'fuel_percent':140,'coolant_c':190})
        state=update.apply_to(TelemetryState())
        self.assertEqual((state.rpm,state.speed_kmh,state.fuel_percent,state.coolant_c),(8000,0,100,150))

    def test_real_sparse_frames_do_not_invent_other_values(self):
        self.controller.apply_update({'fuel_percent':23,'speed_kmh':11})
        self.controller.input.submit({'rpm':1500})
        APP.processEvents()
        self.assertEqual((self.scene.speed,self.scene.fuel),(11,23))
        self.assertEqual(self.scene._target_rpm,1500)

    def test_incoming_rpm_controls_alarm_without_a_test_source(self):
        self.controller.apply_update({'rpm':7000})
        self.assertTrue(self.scene.overrev)
        self.assertEqual(self.scene._target_rpm,7000)
        self.controller.apply_update({'rpm':500})
        self.assertFalse(self.scene.overrev)

    def test_palette_blends_premultiplied_rgba_without_a_white_brightness_dip(self):
        item=self.scene.objects['card_fuel']
        def pixels(mix):
            item.set_mix(mix)
            image=item._blended.toImage().convertToFormat(QImage.Format.Format_RGBA8888_Premultiplied)
            return np.frombuffer(image.constBits(),np.uint8).reshape(image.height(),image.width(),4).astype(float).copy()
        low,high,mid=pixels(0),pixels(1),pixels(.5)
        self.assertLessEqual(np.abs(mid-(low+high)*.5).max(),2)

    def _planet_pixels(self):
        from PySide6.QtGui import QPainter
        image=QImage(2048,138,QImage.Format.Format_RGBA8888)
        image.fill(0)
        painter=QPainter(image)
        self.scene.planet.paint(painter,None)
        painter.end()
        return np.frombuffer(image.constBits(),np.uint8).reshape(138,2048,4).copy()

    def test_planet_rotates_and_pauses_independently_of_telemetry(self):
        planet=self.scene.planet
        self.assertAlmostEqual(planet.speed,.4)
        planet.set_speed(2.5)
        planet.advance(2)
        self.assertAlmostEqual(planet.phase,5)
        planet.set_motion(False)
        planet.advance(10)
        self.assertAlmostEqual(planet.phase,5)
        planet.set_motion(True)
        self.controller.apply_update({'speed_kmh':45})
        planet.advance(2)
        self.assertAlmostEqual(planet.phase,10)
        planet.set_original(True)
        planet.advance(10)
        self.assertAlmostEqual(planet.phase,10)
        self.assertTrue(planet.reference.isVisible())

    def test_planet_has_changing_continents_and_a_seamless_full_revolution(self):
        planet=self.scene.planet
        first=self._planet_pixels()
        planet.set_phase(90)
        other=self._planet_pixels()
        self.assertGreater(np.abs(first.astype(float)-other).mean(),1)
        planet.set_phase(360)
        np.testing.assert_array_equal(first,self._planet_pixels())
        planet.set_phase(359.99)
        before=self._planet_pixels().astype(float)
        planet.set_phase(.01)
        after=self._planet_pixels().astype(float)
        self.assertLess(np.abs(before-after).mean(),.4)

    def test_planet_motion_changes_no_pixels_outside_its_own_layer(self):
        from PIL import Image,ImageChops
        with tempfile.TemporaryDirectory() as directory:
            first=Path(directory)/'first.png'
            other=Path(directory)/'other.png'
            self.scene.render_image(first)
            self.scene.planet.set_phase(90)
            self.scene.render_image(other)
            box=ImageChops.difference(Image.open(first).convert('RGB'),Image.open(other).convert('RGB')).getbbox()
        self.assertIsNotNone(box)
        self.assertGreaterEqual(box[1],630)
        self.assertLessEqual(box[3],768)

    def test_planet_pause_keeps_a_stable_picture_and_still_changes_rpm_color(self):
        planet=self.scene.planet
        planet.set_motion(False)
        first=self._planet_pixels()
        planet.advance(20)
        np.testing.assert_array_equal(first,self._planet_pixels())
        self.scene.set_rpm(4000,immediate=True)
        orange=self._planet_pixels()
        self.assertFalse(np.array_equal(first,orange))
        self.assertEqual(planet.phase,0)

    def _item_pixels(self,item):
        from PySide6.QtGui import QPainter
        bounds=item.boundingRect()
        image=QImage(round(bounds.width()),round(bounds.height()),QImage.Format.Format_RGBA8888)
        image.fill(0)
        painter=QPainter(image)
        item.paint(painter,None)
        painter.end()
        return np.frombuffer(image.constBits(),np.uint8).reshape(image.height(),image.width(),4).copy()

    def test_lamp_colors_are_rendered_independently_of_rpm_theme(self):
        expected={'engine':AMBER,'abs':AMBER,'oil_pressure':RED,'oil_level':AMBER,
                  'headlight':GREEN,'high_beam':BLUE,'position_light':GREEN,
                  'fog_front':GREEN,'fog_rear':AMBER,'battery':RED,'seatbelt':RED}
        self.assertEqual(set(INDICATOR_COLORS),set(INDICATORS))
        for name,color in expected.items():
            item=self.scene.objects[name]
            original=self._item_pixels(item)
            from PySide6.QtGui import QColor
            rgb=QColor(color).getRgb()[:3]
            opaque=original[:,:,3]>220
            self.assertTrue(opaque.any(),name)
            self.assertLessEqual(np.abs(original[:,:,:3][opaque].astype(int)-rgb).max(),2,name)
            for rpm in (1000,4000,6000,8000):
                self.scene.set_rpm(rpm,immediate=True)
                np.testing.assert_array_equal(original,self._item_pixels(item),err_msg=name)
        self.controller.apply_update({'indicators':{'high_beam':True,'headlight':False}})
        self.assertTrue(self.scene.objects['high_beam'].isVisible())
        self.assertFalse(self.scene.objects['headlight'].isVisible())

    def test_fuel_thresholds_use_actual_fractional_percent_and_color_every_glyph(self):
        for fuel,color in ((100,WHITE),(15.01,WHITE),(15,AMBER),(5.01,AMBER),
                           (5,RED),(0,RED),(30,WHITE),(9,AMBER),(4,RED)):
            self.controller.apply_update({'fuel_percent':fuel})
            for name in ('fuel_pump','fuel_unit','fuel_caption'):
                self.assertEqual(self.scene.objects[name].color.name(),color)
            self.assertTrue(all(g.color.name()==color for g in self.scene.fuel_readout.glyph_items))
            self.scene.set_rpm(6000,immediate=True)
            self.assertEqual(self.scene.objects['fuel_pump'].color.name(),color)
        policy=FuelDisplayPolicy(low_percent=12,critical_percent=3)
        self.assertEqual((policy.color(12.01),policy.color(12),policy.color(3)),(WHITE,AMBER,RED))
        with self.assertRaises(ValueError):FuelDisplayPolicy(low_percent=5,critical_percent=15)

    def test_low_fuel_auto_warning_preserves_backend_flag_and_visibility_filter(self):
        self.controller.apply_update({'fuel_percent':14,'indicators':{'fuel_warning':False}})
        self.assertTrue(self.scene.objects['fuel_warning'].isVisible())
        self.assertFalse(dict(self.controller.state.indicators)['fuel_warning'])
        self.scene.set_indicators_visible(False)
        self.assertFalse(self.scene.objects['fuel_warning'].isVisible())
        self.scene.set_indicators_visible(True)
        self.assertTrue(self.scene.objects['fuel_warning'].isVisible())
        self.controller.apply_update({'fuel_percent':50})
        self.assertFalse(self.scene.objects['fuel_warning'].isVisible())
        self.controller.apply_update({'indicators':{'fuel_warning':True}})
        self.assertTrue(self.scene.objects['fuel_warning'].isVisible())
        self.assertEqual(self.scene.objects['fuel_warning'].color.name(),AMBER)
        self.controller.apply_update({'fuel_percent':2})
        self.assertEqual(self.scene.objects['fuel_warning'].color.name(),RED)

    def test_indicator_tint_preserves_svg_alpha_and_survives_zoom_cache(self):
        from dashboard.vector import VectorItem
        from PySide6.QtGui import QColor
        item=self.scene.objects['abs']
        source=VectorItem.cached_pixmap(item.filename).toImage().convertToFormat(QImage.Format.Format_RGBA8888)
        alpha=np.frombuffer(source.constBits(),np.uint8).reshape(source.height(),source.width(),4)[:,:,3].copy()
        np.testing.assert_array_equal(alpha,self._item_pixels(item)[:,:,3])
        item._make_cache(2.)
        self.assertEqual(item.color,QColor(AMBER))
        self.assertEqual(item._pixmap.width(),source.width()*2)
        self.assertEqual(item._pixmap.toImage().pixelColor(0,0).alpha(),0)

    def test_turn_signals_are_symmetric_at_top_clear_of_readouts(self):
        def core_bounds(name):
            item=min(self.scene.objects[name].childItems(),key=lambda child:child.pen().widthF())
            return item.mapRectToScene(item.boundingRect())
        left=core_bounds('turn_left')
        right=core_bounds('turn_right')
        self.assertLess(left.bottom(),200)
        self.assertEqual(left.top(),right.top())
        self.assertAlmostEqual(left.center().x()+right.center().x(),2048,delta=1)
        for name in ('seatbelt','temperature_warning','speed_readout','fuel_readout'):
            self.assertFalse(left.intersects(self.scene.objects[name].sceneBoundingRect()))
            self.assertFalse(right.intersects(self.scene.objects[name].sceneBoundingRect()))

    def _scene_pixels(self):
        from PySide6.QtGui import QPainter
        image=QImage(2048,768,QImage.Format.Format_RGBA8888)
        image.fill(0)
        painter=QPainter(image)
        painter.setRenderHints(QPainter.Antialiasing|QPainter.SmoothPixmapTransform)
        self.scene.render(painter)
        painter.end()
        return np.frombuffer(image.constBits(),np.uint8).reshape(768,2048,4).copy()

    def test_idle_glitches_are_rare_short_and_cancel_on_actual_rpm_boundary(self):
        from dashboard.atmosphere import GlitchClock
        clock=GlitchClock()
        starts=[];ends=[];was_active=False
        for index in range(6000):
            clock.advance(.01,800)
            if clock.active and not was_active:starts.append((index+1)*.01)
            if was_active and not clock.active:ends.append((index+1)*.01)
            was_active=clock.active
        self.assertGreaterEqual(len(starts),3)
        self.assertTrue(8<=starts[0]<=15.02)
        for start,end in zip(starts,ends):self.assertTrue(.10<=round(end-start,3)<=.19)
        for start,end in zip(starts[1:],ends):self.assertTrue(8<=start-end<=15.02)
        self.scene.set_rpm(999,immediate=True)
        self.assertTrue(self.scene.preview_glitch())
        self.assertTrue(self.scene.glitch_effect.isEnabled())
        self.scene.set_rpm(1000)
        self.assertEqual(self.scene.rpm,999)  # visual needle has not caught up yet
        self.assertFalse(self.scene.glitch_effect.isEnabled())
        self.assertFalse(self.scene.preview_glitch())
        for rpm in (1000,4000,6000,8000):
            self.scene.set_rpm(rpm,immediate=True)
            for _ in range(100):self.scene.glitch_clock.advance(.25,rpm)
            self.assertFalse(self.scene.glitch_clock.active)

    def test_actual_glitch_changes_panel_pixels_but_preserves_data_lamps_and_needle(self):
        self.controller.apply_update({'rpm':800,'speed_kmh':72,'fuel_percent':73,'coolant_c':89,
                                      'indicators':{name:True for name in INDICATORS}})
        self.scene.set_rpm(800,immediate=True)
        before=self._scene_pixels()
        state=self.controller.state
        angle=self.scene.needle.rotation()
        self.assertTrue(self.scene.preview_glitch())
        during=self._scene_pixels()
        self.assertGreater(np.count_nonzero(np.any(before!=during,axis=2)),1000)
        for x,y,w,h in ((164,280,338,190),(1547,280,338,190),(880,348,294,155)):
            np.testing.assert_array_equal(before[y:y+h,x:x+w],during[y:y+h,x:x+w])
        for entry in self.scene.manifest['items']:
            if entry['name'] in INDICATORS:
                x,y,w,h=entry['box']
                np.testing.assert_array_equal(before[y:y+h,x:x+w],during[y:y+h,x:x+w],err_msg=entry['name'])
        self.assertEqual(self.controller.state,state)
        self.assertEqual(self.scene.needle.rotation(),angle)
        # The 800 RPM needle crosses the horizontal band near y=430.
        mask=np.all(before[:,:,:3]==(37,246,82),axis=2)
        mask[:390]=False;mask[460:]=False;mask[:,:670]=False;mask[:,920:]=False
        self.assertTrue(mask.any())
        np.testing.assert_array_equal(before[mask],during[mask])
        self.scene.glitch_clock.advance(.25,800)
        self.scene.glitch_effect.synchronize()
        np.testing.assert_array_equal(before,self._scene_pixels())

    def test_geometry_moves_only_in_background_and_effects_toggle_without_telemetry_changes(self):
        self.controller.apply_update({'rpm':0})
        before=self._scene_pixels()
        self.scene.geometry.advance(5)
        moved=self._scene_pixels()
        self.assertGreater(np.count_nonzero(np.any(before!=moved,axis=2)),100)
        for x,y,w,h in ((164,280,338,190),(1547,280,338,190),(680,80,690,550)):
            np.testing.assert_array_equal(before[y:y+h,x:x+w],moved[y:y+h,x:x+w])
        self.scene.set_effects_enabled(False)
        state=self.controller.state
        self.assertFalse(self.scene.geometry.isVisible())
        self.assertFalse(self.scene.preview_glitch())
        frozen=self._scene_pixels()
        self.scene.geometry.advance(20)
        np.testing.assert_array_equal(frozen,self._scene_pixels())
        self.scene.set_effects_enabled(True)
        self.scene.set_idle_glitch_enabled(False)
        self.assertFalse(self.scene.preview_glitch())
        self.assertTrue(self.scene.geometry.isVisible())
        self.controller.apply_update({'rpm':0})
        self.assertTrue(self.scene.visual_effects_enabled)
        self.assertFalse(self.scene.idle_glitch_enabled)
        self.assertEqual(self.controller.state,state)

    def test_glitch_respects_scaled_letterboxed_view_and_changes_render_size_safely(self):
        from PySide6.QtCore import QRectF
        from PySide6.QtGui import QColor,QPainter
        self.scene.set_rpm(800,immediate=True)
        def render():
            image=QImage(1280,720,QImage.Format.Format_RGBA8888)
            image.fill(QColor('#010302'))
            painter=QPainter(image)
            painter.setRenderHints(QPainter.Antialiasing|QPainter.SmoothPixmapTransform)
            self.scene.render(painter,QRectF(0,120,1280,480))
            painter.end()
            return np.frombuffer(image.constBits(),np.uint8).reshape(720,1280,4).copy()
        self._scene_pixels()  # warm SVG caches at both render resolutions
        before=render()
        self.scene.preview_glitch()
        self._scene_pixels()  # capture at another size before returning to this view
        during=render()
        np.testing.assert_array_equal(before[:120],during[:120])
        np.testing.assert_array_equal(before[600:],during[600:])
        self.assertGreater(np.count_nonzero(before!=during),1000)
        # Opaque numeral pixels must stay exact. Background artwork can be
        # resampled differently when Qt switches between capture sizes.
        speed_before=before[350:418,565:725]
        speed_during=during[350:418,565:725]
        core=np.all(speed_before[:,:,:3]==(247,243,231),axis=2)
        core=np.logical_and.reduce([np.roll(core,(dy,dx),axis=(0,1))
                                    for dy in (-1,0,1) for dx in (-1,0,1)])
        self.assertTrue(core.any())
        np.testing.assert_array_equal(speed_before[core],speed_during[core])
        self.scene.set_rpm(1000)
        np.testing.assert_array_equal(before,render())


if __name__=='__main__':unittest.main()
