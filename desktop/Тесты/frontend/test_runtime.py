import os
os.environ['QT_QPA_PLATFORM'] = 'offscreen'
import copy
import json
from pathlib import Path
import time
import unittest
from unittest.mock import patch
import secrets
import subprocess
import sys
from PySide6.QtCore import QRect, QEventLoop, QTimer
from PySide6.QtWidgets import QApplication
from PySide6.QtGui import QImage, QPainter
from PySide6.QtCore import QProcess
from PySide6.QtCore import QProcessEnvironment
from PySide6.QtNetwork import QLocalServer
from PySide6.QtCore import QLockFile
import tempfile
import sqlite3
import threading
from dashboard.scene import DashboardScene
from dashboard.controller import DashboardController
from dashboard.telemetry import INDICATORS
from panel import PanelAdapter
from runtime import BackendSession, parse_snapshot, monotonic_ms, encode
from display import preferred_screen, visible_geometry

APP = QApplication.instance() or QApplication([])
ROOT = Path(__file__).resolve().parents[2]/'Исходники'
BACKEND = Path(os.environ.get('CORSA_TEST_BACKEND_DIR', str(ROOT.parent/'Сборка'/'ipc-test-backend')))


def wait_until(predicate, timeout=4000):
    deadline = time.monotonic()+timeout/1000
    while time.monotonic() < deadline:
        APP.processEvents()
        if predicate():
            return True
        time.sleep(.005)
    return False


def message(now=1000, ttl=100):
    item = lambda value: {'available': True, 'value': value, 'ttl_ms': ttl}
    return {'type': 'state', 'version': 1, 'session': 'session', 'seq': 1, 'sent_ms': now,
        'sensors': {key: item(value) for key,value in [('rpm',7000),('speed_kmh',0),('fuel_percent',0),('coolant_c',120)]},
        'indicators': {'high_beam_enabled': item(False)},
        'media': {'available': True, 'title': 'Title', 'artist': 'Artist', 'album': 'Album',
                  'artwork': '', 'playback': 'playing', 'duration_ms': 1000, 'position_ms': 20,
                  'volume': 50, 'muted': False}}


class RuntimeTests(unittest.TestCase):
    def test_initial_ready_deadline_is_independent_of_watchdog_callback_order(self):
        class Socket:
            def __init__(self, now): self.data=encode(dict(message(now),ready=True))
            def readAll(self): result=self.data;self.data=b'';return result
        for now,expired in ((15001,False),(15002,True)):
            for watch_first in (False,True):
                with self.subTest(now=now,watch_first=watch_first):
                    session=BackendSession(ROOT);session.session='session'
                    session.started_at=session.last_frame=1;session.socket=Socket(now)
                    frames=[];failures=[]
                    session.snapshot.connect(frames.append);session.failed.connect(failures.append)
                    callbacks=(session._watch,session._read) if watch_first else (session._read,session._watch)
                    with patch('runtime.monotonic_ms',return_value=now),patch('runtime.logging.error') as log,\
                            patch.object(session,'stop',side_effect=lambda:setattr(session,'stopping',True)):
                        for callback in callbacks:callback()
                    self.assertEqual(session.ready,not expired)
                    self.assertEqual(len(frames),0 if expired else 1)
                    self.assertEqual(session.sequence,0 if expired else 1)
                    self.assertEqual(failures,['Инициализация ядра не завершена'] if expired else [])
                    if expired:self.assertEqual(log.call_args.args[1],'initialization_timeout')
                    session.socket=None;session.deleteLater()

    def test_stale_drain_is_bounded_and_does_not_renew_liveness_or_source_ttl(self):
        class Socket:
            def __init__(self, data): self.data=data
            def readAll(self): result=self.data;self.data=b'';return result
        session=BackendSession(ROOT);session.session='session';session.ready=True
        session.last_frame=200;session.started_at=100
        frames=[];session.snapshot.connect(frames.append)
        old=message(1000,300);fresh=message(1600,300);fresh['seq']=2
        session.socket=Socket(encode(old)+encode(fresh))
        with patch('runtime.monotonic_ms',return_value=1700):session._read()
        self.assertEqual(session.sequence,2)
        self.assertEqual(session.last_frame,1600)
        self.assertEqual(frames[-1][1]['rpm'],1900)
        session.socket=Socket(encode(dict(message(1600),seq=3)))
        with patch('runtime.monotonic_ms',return_value=2400):session._read()
        self.assertEqual(session.sequence,3)
        self.assertEqual(session.last_frame,1600)
        with patch.object(session,'_fail') as failed,patch('runtime.monotonic_ms',return_value=3601):
            session._watch();self.assertEqual(failed.call_args.args[1],'fresh_snapshot_timeout')
        session.socket=Socket(b''.join(encode(dict(message(1000),seq=n)) for n in range(4,15)))
        with patch.object(session,'_fail') as failed,patch('runtime.monotonic_ms',return_value=3601):
            session._read();self.assertEqual(failed.call_args.args[1],'ipc_validation')
        session.socket=None;session.deleteLater()

    def test_stale_invalid_content_is_still_fatal_and_failure_trace_is_private(self):
        class Socket:
            def readAll(self):
                invalid=message(1000);invalid['sensors']['rpm']['value']=True
                return encode(invalid)
        session=BackendSession(ROOT);session.session='session';session.ready=True;session.socket=Socket()
        with patch.object(session,'stop'),patch('runtime.monotonic_ms',return_value=2000),self.assertLogs(level='ERROR') as trace:
            session._read()
        self.assertTrue(session.failed_once)
        self.assertIn('code=ipc_validation',trace.output[0])
        self.assertNotIn(session.token,trace.output[0]);self.assertNotIn('Title',trace.output[0])
        session.socket=None;session.deleteLater()

    @unittest.skipUnless((BACKEND/'frontend_ipc_test.exe').exists(),'native IPC helper not staged')
    def test_real_wal_startup_lock_28s_completes_initialization_without_extending_sensor_ttl(self):
        with tempfile.TemporaryDirectory() as folder:
            database=Path(folder)/'startup.sqlite'
            connection=sqlite3.connect(database,check_same_thread=False)
            connection.execute('PRAGMA journal_mode=WAL');connection.execute('CREATE TABLE held(x)');connection.commit()
            connection.execute('BEGIN IMMEDIATE');connection.execute('INSERT INTO held VALUES(1)')
            session=BackendSession(ROOT,BACKEND/'frontend_ipc_test.exe',backend_offline=True)
            frames=[];errors=[];session.snapshot.connect(frames.append);session.failed.connect(errors.append)
            release=threading.Thread(target=lambda:(time.sleep(2.8),connection.commit()))
            started=time.monotonic()
            try:
                with patch.dict(os.environ,{'CORSA_TEST_STARTUP_DB':str(database)}):self.assertTrue(session.start())
                release.start()
                self.assertTrue(wait_until(lambda:session.ready and len(frames)>1,6000),errors)
                self.assertGreater(time.monotonic()-started,2.5)
                self.assertFalse(errors)
                self.assertTrue(all(frame[0]['rpm'] is None for frame in frames))
                self.assertEqual(session.process.state(),QProcess.ProcessState.Running)
            finally:
                if release.ident is not None:release.join()
                session.stop();connection.close()

    @unittest.skipUnless((BACKEND/'frontend_ipc_test.exe').exists(),'native IPC helper not staged')
    def test_initialization_heartbeat_cannot_extend_absolute_deadline(self):
        session=BackendSession(ROOT,BACKEND/'frontend_ipc_test.exe',backend_offline=True)
        frames=[];errors=[];session.snapshot.connect(frames.append);session.failed.connect(errors.append)
        try:
            with patch.dict(os.environ,{'CORSA_TEST_INITIALIZATION_HANG':'1'}),patch('runtime.STARTUP_TIMEOUT_MS',600):
                self.assertTrue(session.start())
                self.assertTrue(wait_until(lambda:bool(errors),2500))
            self.assertGreater(len(frames),1)
            self.assertEqual(errors,['Инициализация ядра не завершена'])
            self.assertEqual(session.process.state(),QProcess.ProcessState.NotRunning)
        finally:session.stop()

    @unittest.skipUnless((BACKEND/'frontend_ipc_test.exe').exists(),'native IPC helper not staged')
    def test_700ms_ui_stall_drains_old_frames_and_recovers_fresh_state(self):
        session=BackendSession(ROOT,BACKEND/'frontend_ipc_test.exe',backend_offline=True)
        frames=[];errors=[];session.snapshot.connect(frames.append);session.failed.connect(errors.append)
        try:
            self.assertTrue(session.start());self.assertTrue(wait_until(lambda:len(frames)>1))
            before=session.sequence;time.sleep(.7)
            self.assertTrue(wait_until(lambda:session.sequence>=before+5),errors)
            self.assertFalse(errors);self.assertEqual(session.process.state(),QProcess.ProcessState.Running)
        finally:session.stop()

    @unittest.skipUnless((BACKEND/'frontend_ipc_test.exe').exists(),'native IPC helper not staged')
    def test_actual_serialized_audio_dtos_through_native_pipe_and_frontend(self):
        session=BackendSession(ROOT,BACKEND/'frontend_ipc_test.exe',backend_offline=True)
        frames=[];errors=[];session.snapshot.connect(frames.append);session.failed.connect(errors.append)
        fixture=ROOT.parent/'Тесты'/'native'/'fixtures'/'audio_status.jsonl'
        try:
            with patch.dict(os.environ,{'CORSA_TEST_AUDIO_FIXTURE':str(fixture)}):self.assertTrue(session.start())
            self.assertTrue(wait_until(lambda:any(frame[2].get('duration_ms')==120000 for frame in frames)),errors)
            complete=next(frame[2] for frame in frames if frame[2].get('duration_ms')==120000)
            self.assertEqual((complete['title'],complete['artist'],complete['album']),('Track','Artist','Album'))
            self.assertEqual((complete['position_ms'],complete['source_volume'],complete['output_volume']),(25000,42,100))
            self.assertTrue(any(f[2].get('title')=='Track' and f[2].get('album')=='' and f[2].get('volume')==-1 for f in frames))
            self.assertTrue(wait_until(lambda:frames[-1][2].get('output_volume')==0),errors)
            self.assertEqual(frames[-1][0]['track'],'');self.assertEqual(frames[-1][2]['source_volume'],-1)
            self.assertFalse(errors)
        finally:session.stop()

    @unittest.skipUnless((BACKEND/'frontend_ipc_test.exe').exists(),'native IPC helper not staged')
    def test_normal_shutdown_preserves_audit_after_real_sqlite_contention(self):
        with tempfile.TemporaryDirectory() as folder:
            database=Path(folder)/'shutdown.sqlite'
            with patch.dict(os.environ,{'CORSA_TEST_SHUTDOWN_DB':str(database)}):
                session=BackendSession(ROOT,BACKEND/'frontend_ipc_test.exe',backend_offline=True)
                frames=[];session.snapshot.connect(frames.append)
                self.assertTrue(session.start())
                self.assertTrue(wait_until(lambda:bool(frames)))
            locked=threading.Event()
            def hold_lock():
                connection=sqlite3.connect(database,timeout=3)
                try:
                    connection.execute('BEGIN IMMEDIATE');locked.set();time.sleep(2.8);connection.rollback()
                finally:connection.close()
            holder=threading.Thread(target=hold_lock);holder.start()
            try:
                self.assertTrue(locked.wait(2))
                started=time.monotonic();session.stop();elapsed=time.monotonic()-started
                print({'shutdown_elapsed_s':round(elapsed,3),'native_exit':session.process.exitCode(),
                    'cleanup_marker':Path(str(database)+'.exited').is_file()})
                self.assertEqual(session.process.exitStatus(),QProcess.ExitStatus.NormalExit)
                self.assertEqual(session.process.exitCode(),0)
                self.assertTrue(Path(str(database)+'.exited').is_file(),'native cleanup was forcibly interrupted')
                self.assertGreater(elapsed,2.5)
                self.assertLess(elapsed,6)
            finally:
                holder.join();session.stop()
            connection=sqlite3.connect(database)
            try:
                self.assertEqual(connection.execute('SELECT COUNT(*) FROM can_tx_audit').fetchone()[0],400)
                self.assertEqual(connection.execute('SELECT COUNT(*) FROM can_tx_events').fetchone()[0],400)
            finally:connection.close()
    def test_turn_on_stays_visible_through_repeated_hazard_snapshots(self):
        scene=DashboardScene(ROOT/'frontend'/'assets');scene.timer.stop()
        controller=DashboardController(scene)
        controller.apply_update({'turn_left':True,'turn_right':False})
        scene.advance(.4)
        self.assertTrue(scene.objects['turn_left'].isVisible())
        controller.apply_update({'turn_left':True,'turn_right':True})
        self.assertTrue(scene.objects['turn_left'].isVisible())
        self.assertTrue(scene.objects['turn_right'].isVisible())
        scene.advance(.2)
        controller.apply_update({'turn_left':True,'turn_right':True})
        scene.advance(.2)
        self.assertTrue(scene.objects['turn_left'].isVisible())
        self.assertTrue(scene.objects['turn_right'].isVisible())
        scene.advance(.3)
        self.assertTrue(scene.objects['turn_left'].isVisible())
        self.assertTrue(scene.objects['turn_right'].isVisible())
        controller.apply_update({'turn_left':True,'turn_right':False})
        self.assertTrue(scene.objects['turn_left'].isVisible())
        self.assertFalse(scene.objects['turn_right'].isVisible())
        controller.deleteLater();scene.deleteLater();APP.processEvents()
    def test_instance_lock_allows_only_one_owner(self):
        with tempfile.TemporaryDirectory() as folder:
            first=QLockFile(str(Path(folder)/'frontend.lock'))
            second=QLockFile(str(Path(folder)/'frontend.lock'))
            self.assertTrue(first.tryLock(0))
            self.assertFalse(second.tryLock(0))
            first.unlock()
            self.assertTrue(second.tryLock(0))
            second.unlock()

    def test_hazard_keeps_both_turns_active_with_neutral_stalk(self):
        data=message()
        item=lambda v,ttl: {'available':True,'value':v,'ttl_ms':ttl}
        data['indicators'].update(left_turn_signal=item(False,500),right_turn_signal=item(False,500),hazard_enabled=item(True,3000))
        payload,deadlines,_=parse_snapshot(data,'session',0,1000)
        self.assertTrue(payload['turn_left']);self.assertTrue(payload['turn_right'])
        self.assertEqual(deadlines['turn_left'],4000)
        data['indicators']['hazard_enabled']=item(False,3000)
        payload,deadlines,_=parse_snapshot(data,'session',0,1000)
        self.assertFalse(payload['turn_left']);self.assertFalse(payload['turn_right'])
        self.assertEqual(deadlines['turn_left'],1500)
    def test_invalid_source_types_and_old_or_duplicate_envelopes_are_rejected(self):
        for mutate in [lambda m:m.update(seq=0), lambda m:m.update(sent_ms=0),
                       lambda m:m['sensors']['rpm'].update(value=True),
                       lambda m:m['sensors']['rpm'].update(value=10**400),
                       lambda m:m.update(sent_ms=10**400),
                       lambda m:m.update(seq=10**400),
                       lambda m:m['sensors']['rpm'].update(ttl_ms=-1),
                       lambda m:m['indicators']['high_beam_enabled'].update(value=1)]:
            data=message(); mutate(data)
            with self.assertRaises(ValueError): parse_snapshot(data,'session',0,1000)

    def test_delayed_source_is_unknown_without_freshness_restart(self):
        payload, deadlines, _media = parse_snapshot(message(1000,100),'session',0,1150)
        self.assertIsNone(payload['rpm'])
        self.assertEqual(deadlines,{})
        payload, deadlines, _media = parse_snapshot(message(1000,300),'session',0,1150)
        self.assertEqual(deadlines['rpm'],1300)
        self.assertEqual(payload['speed_kmh'],0)

    def test_bad_media_clears_only_music_and_keeps_sensor_snapshot(self):
        for media in (None,[],{}, {'available':True}):
            data=message();data['media']=media
            payload,deadlines,parsed=parse_snapshot(data,'session',0,1000)
            self.assertEqual(payload['rpm'],7000)
            self.assertIn('rpm',deadlines)
            self.assertFalse(parsed['available'])
        for key,value in (('duration_ms',-1),('position_ms',-1),('volume',101),('volume',True),
                          ('duration_ms',10**400),('title',[]),('muted',1),('artwork','x'*(512*1024+1))):
            data=message();data['media'][key]=value
            payload,_deadlines,parsed=parse_snapshot(data,'session',0,1000)
            self.assertEqual(payload['rpm'],7000)
            self.assertFalse(parsed['available'])
            self.assertEqual(payload['track'],'')

    def test_secondary_selection_and_relative_visible_rectangle(self):
        self.assertEqual(preferred_screen(['primary','left'],'primary'),'left')
        self.assertEqual(preferred_screen(['primary'],'primary'),'primary')
        full=QRect(1366,0,1920,1080); available=QRect(1366,0,1920,1040)
        self.assertEqual(visible_geometry(full,available,[0,4/1080,1,720/1080]),QRect(1366,4,1920,720))
        for fields in [('bad',0,1,1),(0,'bad',1,1),(0,0,0,1),(0,0,1,float('nan'))]:
            self.assertEqual(visible_geometry(full,available,fields),available)
        self.assertEqual(visible_geometry(QRect(-1920,-100,1920,1080),available,[.1,.1,.8,.8]),QRect(-1728,8,1536,864))

    def test_unknown_zero_expiry_and_overrev_cancel_in_real_scene(self):
        scene=DashboardScene(ROOT/'frontend'/'assets'); scene.timer.stop()
        controller=DashboardController(scene); adapter=PanelAdapter(scene,controller)
        self.assertEqual(scene.speed_readout.value,'--')
        self.assertFalse(scene.objects['fuel_warning'].isVisible())
        self.assertFalse(scene.needle.isVisible())
        data=message(monotonic_ms(),100)
        adapter.accept(parse_snapshot(data,'session',0))
        self.assertTrue(scene.overrev)
        self.assertTrue(scene.objects['fuel_warning'].isVisible())
        self.assertEqual(scene.speed_readout.value,'0')
        self.assertFalse(dict(controller.state.indicators)['high_beam'])
        self.assertIsNone(dict(controller.state.indicators)['abs'])
        self.assertTrue(wait_until(lambda:controller.state.rpm is None))
        self.assertFalse(scene.overrev)
        self.assertEqual(scene.speed_readout.value,'--')
        self.assertFalse(scene.needle.isVisible())
        self.assertFalse(scene.objects['fuel_warning'].isVisible())
        self.assertIn('Artist',adapter.subtitle.text())
        self.assertIn('Album',adapter.subtitle.text())
        adapter.unknown('Disconnected')
        self.assertEqual(adapter.subtitle.text(),'')
        adapter.expiry.stop(); scene.timer.stop()
        adapter.deleteLater(); controller.deleteLater(); scene.deleteLater(); APP.processEvents()

    @unittest.skipUnless((BACKEND/'frontend_ipc_test.exe').exists(),'native IPC helper not staged')
    def test_native_synthetic_snapshot_expiry_and_bounded_shutdown(self):
        session=BackendSession(ROOT, BACKEND/'frontend_ipc_test.exe',backend_offline=True)
        frames=[]; errors=[]
        session.snapshot.connect(frames.append); session.failed.connect(errors.append)
        try:
            self.assertTrue(session.start())
            self.assertTrue(wait_until(lambda:len(frames)>0),errors)
            self.assertEqual(frames[0][0]['rpm'],7000)
            self.assertEqual(frames[0][0]['speed_kmh'],101.0234375)
            self.assertTrue(frames[0][0]['indicators']['doors'])
            self.assertTrue(frames[0][0]['indicators']['reverse'])
            self.assertTrue(frames[0][0]['turn_left'])
            self.assertTrue(frames[0][0]['turn_right'])
            self.assertTrue(wait_until(lambda:frames[-1][0]['rpm'] is None))
            self.assertFalse(errors, errors)
        finally:
            session.stop()
        self.assertEqual(session.process.state(),QProcess.ProcessState.NotRunning)

    @unittest.skipUnless((BACKEND/'Corsa_Backend.exe').exists(),'native backend not staged')
    def test_actual_backend_offline_handshake_unknown_state_and_disconnect_cleanup(self):
        session=BackendSession(ROOT, BACKEND/'Corsa_Backend.exe',backend_offline=True)
        frames=[]; errors=[]
        session.snapshot.connect(frames.append); session.failed.connect(errors.append)
        try:
            self.assertTrue(session.start())
            self.assertTrue(wait_until(lambda:len(frames)>0),errors)
            self.assertTrue(all(frames[0][0][name] is None for name in ('rpm','speed_kmh','fuel_percent','coolant_c')))
            session.socket.abort()
            self.assertTrue(wait_until(lambda:session.process.state()==QProcess.ProcessState.NotRunning))
            self.assertTrue(errors)
        finally:
            session.stop()

    @unittest.skipUnless((BACKEND/'frontend_ipc_test.exe').exists(),'native IPC helper not staged')
    def test_v46_usb_to_widgets_fallback_zero_session_loss_and_backend_loss(self):
        scene=DashboardScene(ROOT/'frontend'/'assets'); scene.timer.stop()
        controller=DashboardController(scene); adapter=PanelAdapter(scene,controller)
        session=BackendSession(ROOT,BACKEND/'frontend_ipc_test.exe',backend_offline=True)
        errors=[]
        session.snapshot.connect(adapter.accept)
        session.failed.connect(lambda reason:(errors.append(reason),adapter.unknown(reason)))
        try:
            with patch.dict(os.environ,{'CORSA_TEST_FUEL_V46':'1'}):
                self.assertTrue(session.start())
            value=lambda:controller.state.fuel_percent
            self.assertIsNone(value())
            self.assertEqual(scene.fuel_readout.value,'--')
            self.assertTrue(wait_until(lambda:value()==25))  # SW only.
            self.assertTrue(wait_until(lambda:value() is not None and abs(value()-96.4705882353)<1e-8))
            self.assertEqual(scene.fuel_readout.value,'96')
            self.assertTrue(wait_until(lambda:value()==25))  # Invalid HS zero -> SW.
            self.assertFalse(scene.objects['fuel_warning'].isVisible())
            self.assertTrue(wait_until(lambda:value()==0))  # Fresh valid HS zero.
            self.assertEqual(scene.fuel_readout.value,'0')
            self.assertTrue(scene.objects['fuel_warning'].isVisible())
            evidence=ROOT.parent/'Сборка'/'verification'/'fuel-v46-zero.png'
            evidence.parent.mkdir(parents=True,exist_ok=True)
            image=QImage(2048,768,QImage.Format.Format_RGBA8888)
            image.fill(0);painter=QPainter(image);scene.render(painter);painter.end()
            self.assertTrue(image.save(str(evidence)))
            self.assertTrue(wait_until(lambda:value()==25))  # A lost; B still fresh.
            self.assertTrue(wait_until(lambda:value() is None))  # Both lost.
            self.assertEqual(scene.fuel_readout.value,'--')
            self.assertFalse(scene.objects['fuel_warning'].isVisible())
            self.assertTrue(wait_until(lambda:value()==60))  # New A session/new frame.
            self.assertFalse(errors,errors)
            session.process.kill()
            self.assertTrue(wait_until(lambda:bool(errors)))
            self.assertIsNone(value())
            self.assertEqual(scene.fuel_readout.value,'--')
            self.assertFalse(scene.objects['fuel_warning'].isVisible())
        finally:
            session.stop();adapter.expiry.stop();scene.timer.stop()
            adapter.deleteLater();controller.deleteLater();scene.deleteLater();APP.processEvents()

    @unittest.skipUnless((BACKEND/'frontend_ipc_test.exe').exists(),'native IPC helper not staged')
    def test_native_bad_media_does_not_shutdown_can_backend_or_panel(self):
        session=BackendSession(ROOT,BACKEND/'frontend_ipc_test.exe',backend_offline=True)
        frames=[];errors=[];session.snapshot.connect(frames.append);session.failed.connect(errors.append)
        try:
            with patch.dict(os.environ,{'CORSA_TEST_BAD_MEDIA':'1'}):self.assertTrue(session.start())
            self.assertTrue(wait_until(lambda:len(frames)>0),errors)
            self.assertEqual(frames[0][0]['rpm'],7000)
            self.assertFalse(frames[0][2]['available'])
            self.assertTrue(wait_until(lambda:frames[-1][0]['rpm']==4321))
            self.assertEqual(session.process.state(),QProcess.ProcessState.Running)
            self.assertFalse(errors,errors)
        finally:session.stop()

    @unittest.skipUnless((BACKEND/'frontend_ipc_test.exe').exists(),'native IPC helper not staged')
    def test_partial_ack_and_parent_death_close_native_child(self):
        token=secrets.token_hex(32)
        server=QLocalServer();name='corsa-'+secrets.token_hex(16)
        self.assertTrue(server.listen(name))
        dummy=subprocess.Popen([sys.executable,'-c','import time;time.sleep(10)'],
            creationflags=subprocess.CREATE_NO_WINDOW if os.name=='nt' else 0)
        process=QProcess();env=QProcessEnvironment.systemEnvironment();env.insert('CORSA_IPC_TOKEN',token)
        process.setProcessEnvironment(env)
        sockets=[];data=bytearray();got_state=[]
        def connected():
            socket=server.nextPendingConnection();sockets.append(socket)
            def read():
                data.extend(bytes(socket.readAll()))
                while b'\n' in data:
                    line,_,rest=data.partition(b'\n');data[:]=rest
                    message=json.loads(line)
                    if message['type']=='hello':
                        ack=encode({'type':'accept','version':1,'token':token})
                        socket.write(ack[:8]);socket.flush()
                        QTimer.singleShot(50,lambda:socket.write(ack[8:]))
                    elif message['type']=='state':got_state.append(message)
            socket.readyRead.connect(read);read()
        server.newConnection.connect(connected)
        try:
            process.start(str(BACKEND/'frontend_ipc_test.exe'),['--ipc-name',name,'--parent-pid',str(dummy.pid),'--offline-smoke','--hold-shutdown-for-test','--block-main-for-test'])
            self.assertTrue(process.waitForStarted(2000))
            self.assertTrue(wait_until(lambda:len(got_state)>0))
            time.sleep(.4)  # Native main thread is now deliberately stalled.
            dummy.terminate();dummy.wait(timeout=3)
            self.assertTrue(wait_until(lambda:process.state()==QProcess.ProcessState.NotRunning,7000))
        finally:
            if dummy.poll() is None:dummy.kill();dummy.wait(timeout=3)
            if process.state()!=QProcess.ProcessState.NotRunning:process.kill();process.waitForFinished(1000)
            for socket in sockets:socket.abort()
            server.close()
