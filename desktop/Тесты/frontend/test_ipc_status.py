import os
os.environ['QT_QPA_PLATFORM']='offscreen'
import copy
import functools
import json
from pathlib import Path
import subprocess
import tempfile
import time
import unittest
import ctypes
from unittest.mock import patch
from PySide6.QtCore import QCoreApplication,QEvent,QProcess
from PySide6.QtWidgets import QApplication
from dashboard.scene import DashboardScene
from dashboard.controller import DashboardController
from dashboard.ipc_status import SLOTS
from dashboard.indicator_style import AMBER,RED
from panel import PanelAdapter
from runtime import parse_snapshot,monotonic_ms,BackendSession

ROOT=Path(__file__).resolve().parents[2]/'Исходники'
BACKEND=ROOT.parent/'Сборка/ipc-test-backend'
APP=QApplication.instance() or QApplication([])

@functools.lru_cache()
def native_section():
    result=subprocess.run([str(BACKEND/'ipc_status_test.exe'),'--snapshot'],capture_output=True,text=True,encoding='utf-8',check=True)
    return json.loads(result.stdout)

def packet(section=None,now=None):
    now=monotonic_ms() if now is None else now
    unknown={'available':False,'ttl_ms':0}
    return {'type':'state','version':1,'session':'session','seq':1,'sent_ms':now,
        'sensors':{'rpm':unknown,'speed_kmh':unknown,'fuel_percent':{'available':True,'value':0,'ttl_ms':3000},'coolant_c':{'available':True,'value':90,'ttl_ms':3000}},
        'indicators':{name:{'available':True,'value':True,'ttl_ms':5000} for name in ('high_beam_enabled','left_turn_signal','right_turn_signal','hazard_enabled')},
        'media':{'available':False},'ipc_status':copy.deepcopy(native_section() if section is None else section)}

def wait(predicate,seconds=5):
    deadline=time.monotonic()+seconds
    while time.monotonic()<deadline:
        APP.processEvents()
        if predicate():return True
        time.sleep(.005)
    return False

class IpcLampTests(unittest.TestCase):
    def setUp(self):
        self.scene=DashboardScene(ROOT/'frontend/assets');self.scene.timer.stop()
        self.controller=DashboardController(self.scene)
    def tearDown(self):
        self.controller.deleteLater();self.scene.deleteLater()
        QCoreApplication.sendPostedEvents(None,QEvent.Type.DeferredDelete)
    def present(self,message):
        payload,deadlines,media=parse_snapshot(message,'session',0)
        self.controller.apply_update(payload)
        return payload,deadlines,media
    def test_native_schema_all_fields_and_exact_authority(self):
        payload,_,_=self.present(packet())
        self.assertEqual(len(payload['diagnostics']),27)
        self.assertTrue(payload['turn_left']);self.assertFalse(payload['turn_right'])
        self.assertFalse(payload['indicators']['high_beam'])
        self.assertFalse(payload['indicators']['fuel_warning'])
        self.assertTrue(self.scene.objects['turn_left'].isVisible())
        self.assertFalse(self.scene.objects['turn_right'].isVisible())
        entries={entry.name:entry for entry in payload['diagnostics']}
        self.assertEqual(entries['charging'].mapping,'verified')
        self.assertEqual(entries['oil_level_yellow'].mapping,'source')
        self.assertEqual((entries['high_beam'].block,entries['high_beam'].byte,entries['high_beam'].mask),(3,5,4))
        for name in ('eps_yellow','exterior_lighting'):
            self.assertIsNone(entries[name].active);self.assertIsNone(entries[name].mask)
    def test_disabled_is_not_off_and_does_not_draw_unknown(self):
        value=packet();value['ipc_status']['fields']['esp'].update(active=True,raw_bit=True)
        payload,_,_=self.present(value);entry=next(x for x in payload['diagnostics'] if x.name=='esp')
        self.assertTrue(entry.active);self.assertFalse(entry.enabled)
        for phase in (0,1.05,2.1):
            self.scene._time=phase;self.scene.advance(0)
            for slot in ('esp','glow_plug','water_in_fuel','cruise','fog_front','park_pilot','trailer_turn','afl','steering','exterior_lighting'):
                self.assertFalse(self.scene.objects[slot].isVisible(),slot)
    def test_on_continuous_off_hidden_unknown_one_second_ui_only(self):
        self.present(packet());self.scene.set_rpm(7000,immediate=True)
        for _ in range(30):
            self.scene.advance(.11)
            self.assertTrue(self.scene.objects['turn_left'].isVisible())
            self.assertFalse(self.scene.objects['turn_right'].isVisible())
            self.assertEqual(self.scene.objects['turn_left'].effectiveOpacity(),1)
        self.controller.apply_update({'turn_left':None,'indicators':{'high_beam':None}})
        self.scene._time=0;self.scene.advance(0)
        self.assertTrue(self.scene.objects['turn_left'].isVisible())
        self.scene.advance(1.01);self.assertFalse(self.scene.objects['turn_left'].isVisible())
        self.assertFalse(self.scene.objects['high_beam'].isVisible())
        self.scene.advance(1);self.assertTrue(self.scene.objects['turn_left'].isVisible())
        self.assertIsNone(self.scene.semantic_root.graphicsEffect())
    def test_lowfuel_and_two_coolant_lamps_never_or_numeric_threshold(self):
        value=packet();self.present(value)
        self.assertFalse(self.scene.objects['fuel_warning'].isVisible())
        self.assertEqual(self.scene.fuel_readout.color.name(),RED)
        value['sensors']['fuel_percent']['value']=80
        value['ipc_status']['fields']['low_fuel_lamp']['active']=True
        value['ipc_status']['fields']['coolant_telltale']['active']=False
        value['ipc_status']['fields']['high_coolant_lamp']['active']=True
        self.present(value)
        self.assertTrue(self.scene.objects['fuel_warning'].isVisible())
        self.assertEqual(self.scene.objects['fuel_warning'].color.name(),AMBER)
        self.assertFalse(self.scene.objects['temperature_warning'].isVisible())
        self.assertTrue(self.scene.objects['high_coolant'].isVisible())
        self.controller.apply_update({'fuel_percent':0,'indicators':{'fuel_warning':None}})
        self.scene._time=1.05;self.scene.advance(0)
        self.assertFalse(self.scene.objects['fuel_warning'].isVisible())
        self.assertFalse(self.scene.objects['brake_aux'].isVisible())
        for numeric in (None,0,80):
            for active in (True,False,None):
                value=packet();value['sensors']['fuel_percent']=({'available':False,'ttl_ms':0} if numeric is None else {'available':True,'value':numeric,'ttl_ms':3000})
                value['ipc_status']['fields']['low_fuel_lamp']['active']=active
                self.present(value);self.scene._time=1.1;self.scene.advance(0)
                self.assertEqual(self.scene.objects['fuel_warning'].color.name(),AMBER)
                self.assertEqual(self.scene.objects['fuel_warning'].isVisible(),active is True)
                self.assertEqual(self.scene.fuel_readout.value,'--' if numeric is None else str(numeric))
    def test_ipc_queue_age_and_frontend_expiry_keep_metadata_unknown(self):
        value=packet(now=1000)
        payload,_,_=parse_snapshot(value,'session',0,1400)
        self.assertTrue(payload['turn_left'])
        value['ipc_status']['fields']['turn_left']['ttl_ms']=200
        payload,_,_=parse_snapshot(value,'session',0,1400)
        self.assertIsNone(payload['turn_left'])
        adapter=PanelAdapter(self.scene,self.controller);adapter.expiry.stop()
        value=packet();start=value['sent_ms']
        for field in value['ipc_status']['fields'].values():
            if field['active'] is not None:field['ttl_ms']=20
        adapter.accept(parse_snapshot(value,'session',0,start))
        with patch('panel.monotonic_ms',return_value=start+25):adapter.expire()
        self.assertIsNone(self.controller.state.turn_left)
        self.assertIsNone(next(x for x in self.controller.state.diagnostics if x.name=='turn_left').active)
        adapter.deleteLater()
    def test_schema_rejects_invented_unknown_bits_wrong_types_and_equipment(self):
        for change in (lambda s:s['fields']['abs'].update(active=1),
            lambda s:s['fields']['abs'].update(ttl_ms=True),
            lambda s:s['fields']['eps_yellow'].update(block=3,byte=5,mask=2,mapping='verified',active=True),
            lambda s:s['fields']['esp'].update(equipment='enabled'),
            lambda s:s.update(authority='legacy'),
            lambda s:s.update(authority='invalid'),
            lambda s:s['fields'].pop('airbag')):
            value=packet();change(value['ipc_status'])
            with self.assertRaises(ValueError):parse_snapshot(value,'session',0)
    def test_native_invalid_config_keeps_authority_through_private_ipc(self):
        cases={
            'interval':'[Polling]\nenabled=true\ninterval_ms=0\n',
            'ttl':'[Polling]\nenabled=true\nttl_ms=0\n',
            'enabled_boolean':'[Polling]\nenabled=invalid\n',
            'equipment_boolean':'[Equipment]\nfog_rear=invalid\n',
            'yield_boolean':'[Polling]\nyield_to_external_tx=invalid\n',
            'engine':'[Vehicle]\nengine=invalid\n',
            'format':'[Polling\nenabled=true\n',
            'false_with_error':'[Polling]\nenabled=false\ninterval_ms=0\n',
            'unreadable_directory':None,'unreadable_file':'[Polling]\nenabled=true\n',
            'missing':None,'valid_false':'[Polling]\nenabled=false\n',
        }
        for name,content in cases.items():
            if name=='unreadable_file' and os.name!='nt':continue
            with self.subTest(case=name),tempfile.TemporaryDirectory() as folder:
                config=Path(folder)/'vehicle.ini';trace=Path(folder)/'native.json';handle=None
                if name=='unreadable_directory':config.mkdir()
                elif content is not None:config.write_text(content,encoding='utf-8')
                if name=='unreadable_file':
                    kernel=ctypes.WinDLL('kernel32',use_last_error=True)
                    kernel.CreateFileW.argtypes=[ctypes.c_wchar_p,ctypes.c_uint32,ctypes.c_uint32,ctypes.c_void_p,ctypes.c_uint32,ctypes.c_uint32,ctypes.c_void_p]
                    kernel.CreateFileW.restype=ctypes.c_void_p;kernel.CloseHandle.argtypes=[ctypes.c_void_p]
                    handle=kernel.CreateFileW(str(config),0x80000000,0,None,3,0x80,None)
                    self.assertNotIn(handle,(None,ctypes.c_void_p(-1).value))
                session=None
                try:
                    with patch.dict(os.environ,{'CORSA_TEST_IPC_CONFIG':'1','CORSA_TEST_IPC_CONFIG_TRACE':str(trace)}):
                        session=BackendSession(Path(folder),BACKEND/'frontend_ipc_test.exe',backend_offline=True)
                        received=[];failures=[];session.snapshot.connect(received.append);session.failed.connect(failures.append)
                        started=session.start()
                    self.assertTrue(started);self.assertTrue(wait(lambda:bool(received) or bool(failures),2),failures)
                    self.assertFalse(failures);payload=received[0][0];media=received[0][2]
                    native=json.loads(trace.read_text())
                    section=native['ipc_status'];error_case=name not in ('missing','valid_false')
                    self.assertEqual(bool(section['config_error']),error_case)
                    self.assertEqual(section['enabled'],name=='missing')
                    self.assertEqual(section['authority'],'legacy' if name=='valid_false' else 'diagnostic')
                    self.assertTrue(native['indicators']['high_beam_enabled']['value'])
                    for key in ('left_turn_signal','right_turn_signal','hazard_enabled'):
                        self.assertTrue(native['indicators'][key]['value'])
                    self.assertEqual(payload['fuel_percent'],0)
                    self.assertEqual(payload['rpm'],7000);self.assertEqual(payload['coolant_c'],120)
                    self.assertEqual(payload['speed_kmh'],101.0234375)
                    self.assertTrue(payload['indicators']['doors']);self.assertTrue(payload['indicators']['reverse'])
                    self.assertEqual(media['title'],'IPC test track');self.assertEqual(media['artist'],'IPC artist')
                    if name=='valid_false':
                        self.assertFalse(payload['diagnostic_enabled']);self.assertTrue(payload['indicators']['high_beam'])
                        self.assertTrue(payload['turn_left']);self.assertTrue(payload['turn_right'])
                        self.controller.apply_update(payload);self.assertTrue(self.scene.objects['fuel_warning'].isVisible())
                    else:
                        self.assertTrue(payload['diagnostic_enabled']);self.assertIsNone(payload['indicators']['high_beam'])
                        self.assertIsNone(payload['turn_left']);self.assertIsNone(payload['turn_right'])
                        self.assertIsNone(next(item for item in payload['diagnostics'] if item.name=='low_fuel_lamp').active)
                        for fuel in (None,0,80):
                            self.controller.apply_update({**payload,'fuel_percent':fuel});self.scene._time=1.1;self.scene.advance(0)
                            self.assertFalse(self.scene.objects['fuel_warning'].isVisible())
                            self.assertEqual(self.scene.objects['fuel_warning'].color.name(),AMBER)
                            self.assertFalse(self.scene.objects['high_beam'].isVisible())
                            self.assertFalse(self.scene.objects['turn_left'].isVisible())
                finally:
                    if session is not None:session.stop()
                    if handle is not None:kernel.CloseHandle(handle)
        print({'config_authority_pipeline':'PASS','cases':len(cases),'numeric_body_media':'preserved'})
    def test_actual_qt_thread_usb_reader_bridge_pipe_frontend_with_delay(self):
        with tempfile.TemporaryDirectory() as folder:
            trace=Path(folder)/'network.json'
            config=Path(folder)/'vehicle.ini';config.write_text('[Polling]\ninterval_ms=500\nttl_ms=700\n',encoding='utf-8')
            with patch.dict(os.environ,{'CORSA_TEST_IPC_PIPELINE':'1','CORSA_TEST_IPC_TRACE':str(trace)}):
                session=BackendSession(Path(folder),BACKEND/'frontend_ipc_test.exe',backend_offline=True)
                received=[];failures=[];session.snapshot.connect(received.append);session.failed.connect(failures.append)
                session.process.setStandardErrorFile(str(ROOT.parent/'Сборка/ipc-read-e2e-native.log'))
                self.assertTrue(session.start())
            try:
                self.assertTrue(wait(lambda:any(p[0].get('diagnostic_enabled') and p[0].get('turn_left') is True for p in received)),
                    {'errors':failures,'frames':len(received),'last':[(p[0].get('diagnostic_enabled'),p[0].get('turn_left'),[(e.name,e.active) for e in p[0].get('diagnostics',())[:2]]) for p in received[-3:]]})
                on=next(p for p in received if p[0].get('diagnostic_enabled') and p[0].get('turn_left') is True)
                self.controller.apply_update(on[0]);self.assertTrue(self.scene.objects['turn_left'].isVisible())
                self.assertFalse(on[0]['indicators']['high_beam'])
                self.assertTrue(wait(lambda:any(p[0].get('diagnostic_enabled') and any(e.name=='low_fuel_lamp' and e.active is False for e in p[0].get('diagnostics',())) for p in received)))
                # The second03 is held behind a real1.1s main-thread stall.
                started=time.monotonic()
                self.assertTrue(wait(lambda:time.monotonic()-started>3.5,5))
                final=received[-1][0]
                self.assertIsNone(final['turn_left']);self.assertIsNone(final['indicators']['high_beam'])
                self.assertEqual(len(final['diagnostics']),27)
                self.assertGreaterEqual(next(e for e in final['diagnostics'] if e.name=='turn_left').age_ms,700)
                self.assertEqual(next(e for e in final['diagnostics'] if e.name=='fog_rear').mapping,'source')
            finally:session.stop()
            self.assertEqual(session.process.exitStatus(),QProcess.ExitStatus.NormalExit)
            data=json.loads(trace.read_text())
            self.assertNotEqual(data['network_thread'],data['main_thread'])
            self.assertEqual(Path(data['config_path']),config.resolve())
            self.assertTrue(set(data['payloads'])<= {'021a9aaaaaaaaaaa','03aa0103aaaaaaaa','03aa0105aaaaaaaa'})
            self.assertIn('03aa0105aaaaaaaa',data['payloads'])
            print({'qt_pipeline':'PASS','separate_threads':True,'frames':len(received),
                'reads':len(data['payloads']),'late03_age_ms':next(e for e in final['diagnostics'] if e.name=='turn_left').age_ms})

if __name__=='__main__':unittest.main()
