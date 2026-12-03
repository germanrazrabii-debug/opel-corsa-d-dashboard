import socket
import struct
import sys
import threading
import unittest
from pathlib import Path
sys.path.insert(0,str(Path(__file__).resolve().parents[1]/'tools'))
from gvret_correlated_client import Client,Unsupported,DeliveryUnknown,envelope


def read_exact(connection,count):
    data=b''
    while len(data)<count:
        part=connection.recv(count-len(data))
        if not part:break
        data+=part
    return data


class CorrelatedClient(unittest.TestCase):
    def test_old_parser_probe_cannot_emit_can_or_trigger_long_packet_fallback(self):
        client_socket,server=socket.socketpair();received=[]
        def legacy():
            with server:
                server.settimeout(.5)
                try:
                    while True:
                        part=server.recv(1024)
                        if not part:break
                        received.append(part)
                except TimeoutError:pass
        thread=threading.Thread(target=legacy);thread.start()
        with client_socket:
            client=Client(client_socket)
            with self.assertRaises(Unsupported):client.negotiate(.1)
            with self.assertRaises(Unsupported):client.transmit(2,0x255,b'\xf1\x00\x01\x02\x03\x04\x05\x06')
        thread.join(1)
        wire=b''.join(received)
        self.assertEqual(wire,b'\xf1\xe1')
        # Old process_input consumes F1 E1 as an unknown two-byte command;
        # there is no payload to rescan for an embedded F1 00 TX command.
        index=0;can_requests=0
        while index+1<len(wire):
            if wire[index]==0xf1:
                can_requests+=wire[index+1]==0
                index+=2
            else:index+=1
        self.assertEqual(can_requests,0)

    def _run_peer(self,disconnect=False):
        client_socket,server=socket.socketpair();requests=[];errors=[]
        def mock():
            try:
                with server:
                    self.assertEqual(read_exact(server,2),b'\xf1\xe1')
                    server.sendall(b'\xf1\xe1CTX1\x01\x07\x00'+struct.pack('<Q',42)+b'\x07\x00\x00\x00')
                    header=read_exact(server,4);body=read_exact(server,struct.unpack_from('<H',header,2)[0])
                    self.assertEqual(body,b'\x01CTX1'+struct.pack('<Q',42))
                    server.sendall(envelope(b'\x81\x01'+struct.pack('<Q',42)+b'\x07'))
                    header=read_exact(server,4);requests.append(read_exact(server,struct.unpack_from('<H',header,2)[0]))
                    if disconnect:return
                    answer=b'\x82'+struct.pack('<QIBBHBI',1,123,1,3,7,2,0x255)+b'\xff'+struct.pack('<Q',9)+b'\x10delivery_unknown'
                    server.sendall(envelope(answer))
            except Exception as exc:errors.append(exc)
        thread=threading.Thread(target=mock);thread.start()
        try:
            with client_socket:
                client=Client(client_socket);client.negotiate(.5)
                if disconnect:
                    with self.assertRaises(DeliveryUnknown):client.transmit(2,0x255,bytes.fromhex('0120000000000000'),timeout=.5)
                else:
                    answer=client.transmit(2,0x255,bytes.fromhex('0120000000000000'),timeout=.5)
                    self.assertEqual(answer['raw_usb_code'],7);self.assertEqual(answer['outcome'],3)
        finally:thread.join(1)
        self.assertFalse(errors,errors);self.assertEqual(len(requests),1)
        self.assertEqual(struct.unpack_from('<QQ',requests[0],1),(42,1))
        self.assertEqual(requests[0][-8:],bytes.fromhex('0120000000000000'))

    def test_verified_negotiation_and_raw_unknown_status(self):self._run_peer()
    def test_disconnect_does_not_retry_or_inject_return(self):self._run_peer(True)
