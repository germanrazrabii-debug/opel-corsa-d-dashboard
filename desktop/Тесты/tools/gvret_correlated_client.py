"""Explicit opt-in GVRET client. No reconnect, retry, or automatic Return frame."""
import socket
import struct
import time


class Unsupported(RuntimeError):
    pass


class DeliveryUnknown(RuntimeError):
    pass


def envelope(payload):
    return b'\xf1\xe0'+struct.pack('<H',len(payload))+payload


class Client:
    def __init__(self, connection):
        self.connection=connection
        self.enabled=False
        self.generation=None
        self.next_id=0

    def _read(self, count):
        result=bytearray()
        while len(result)<count:
            remaining=self._deadline-time.monotonic()
            if remaining<=0:raise DeliveryUnknown('absolute deadline expired')
            self.connection.settimeout(remaining)
            part=self.connection.recv(count-len(result))
            if not part:raise DeliveryUnknown('connection closed; do not automatically resend')
            result.extend(part)
        return bytes(result)

    def _frame(self):
        marker=self._read(2)
        if marker==b'\xf1\x00':
            header=self._read(9)
            dlc=header[8]&15
            if dlc>8:raise DeliveryUnknown('invalid RX frame')
            return 'rx',header+self._read(dlc+1)
        if marker==b'\xf1\xe1':return 'probe',self._read(19)
        if marker==b'\xf1\xe0':
            length=struct.unpack('<H',self._read(2))[0]
            if length>256:raise DeliveryUnknown('oversized extension')
            body=self._read(length)
            if len(body)==5 and body[0]==0x84:
                self.tx_mask=body[1];self.readiness=body[2:5]
                return 'caps',body
            return 'extension',body
        raise DeliveryUnknown('unexpected protocol marker')

    def negotiate(self, timeout=2):
        self.connection.settimeout(timeout)
        self._deadline=time.monotonic()+timeout
        # This two-byte query is harmless to the old unknown-command parser.
        # Never send a long E0 packet until exact magic/version/features arrive.
        self.connection.sendall(b'\xf1\xe1')
        deadline=time.monotonic()+timeout
        try:
            while time.monotonic()<deadline:
                kind,body=self._frame()
                if kind in ('rx','caps'):continue
                if kind!='probe' or body[:7]!=b'CTX1\x01\x07\x00':raise Unsupported('unsupported extension')
                self.generation=struct.unpack_from('<Q',body,7)[0]
                self.tx_mask=body[15]
                self.readiness=body[16:19]
                self.connection.sendall(envelope(b'\x01CTX1'+struct.pack('<Q',self.generation)))
                while time.monotonic()<deadline:
                    kind,ack=self._frame()
                    if kind in ('rx','caps'):continue
                    if kind!='extension' or len(ack)!=11 or ack[:2]!=b'\x81\x01' or struct.unpack_from('<Q',ack,2)[0]!=self.generation:
                        raise Unsupported('invalid opt-in acknowledgment')
                    self.enabled=True
                    return
        except (socket.timeout,DeliveryUnknown) as exc:
            raise Unsupported('no verified extension; no long-packet/plain-TX fallback') from exc
        raise Unsupported('extension negotiation deadline')

    def transmit(self,bus,can_id,data=b'',flags=0,dlc=None,timeout=30):
        if not self.enabled:raise Unsupported('negotiate before transmission')
        dlc=len(data) if dlc is None else dlc
        if bus not in (0,1,2) or flags not in (0,1,2,3) or not 0<=dlc<=8 or len(data)>8:
            raise ValueError('invalid frame')
        if not 0<=can_id<=(0x1fffffff if flags&1 else 0x7ff):raise ValueError('invalid CAN ID')
        if flags&2:
            if data:raise ValueError('RTR carries no payload')
        elif len(data)!=dlc:raise ValueError('data/DLC mismatch')
        self.next_id+=1;request=self.next_id
        payload=b'\x02'+struct.pack('<QQBBIB',self.generation,request,bus,flags,can_id,dlc)+data.ljust(8,b'\x00')
        self.connection.settimeout(timeout)
        self._deadline=time.monotonic()+timeout
        try:
            self.connection.sendall(envelope(payload))
            deadline=time.monotonic()+timeout
            while time.monotonic()<deadline:
                kind,body=self._frame()
                if kind!='extension' or not body or body[0]!=0x82:continue
                if len(body)<32:raise DeliveryUnknown('invalid status')
                if struct.unpack_from('<Q',body,1)[0]!=request:continue
                if body[13]!=1:continue  # accepted is not SENT.
                raw=struct.unpack_from('<H',body,15)[0]
                return {'request_id':request,'host_id':struct.unpack_from('<I',body,9)[0],
                    'outcome':body[14],'raw_usb_code':None if raw==65535 else raw,
                    'reason':body[32:32+body[31]].decode('utf-8',errors='replace')}
        except (OSError,DeliveryUnknown) as exc:
            raise DeliveryUnknown('delivery unconfirmed; do not automatically resend or Return') from exc
        raise DeliveryUnknown('completion deadline; do not automatically resend')


if __name__=='__main__':
    import argparse
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--host',default='127.0.0.1');parser.add_argument('--port',type=int,default=23)
    args=parser.parse_args()
    with socket.create_connection((args.host,args.port),timeout=2) as connection:
        client=Client(connection);client.negotiate()
        print({'generation':client.generation,'tx_mask':client.tx_mask,'readiness':list(client.readiness)})
    # CLI intentionally performs discovery only. User code must explicitly call transmit.
