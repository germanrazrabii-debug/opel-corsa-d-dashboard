"""Validated IPC lamp metadata and explicit diagnostic-to-artwork slots."""
from dataclasses import dataclass, replace

SLOTS = {
    'charging':'battery','oil_level_yellow':'oil_level','oil_pressure_red':'oil_pressure',
    'check_engine':'engine','svs':'service','water_in_fuel':'water_in_fuel','glow_plug':'glow_plug',
    'abs':'abs','esp':'esp','seat_belt':'seatbelt','airbag':'airbag','high_beam':'high_beam',
    'fog_front':'fog_front','fog_rear':'fog_rear','turn_left':'turn_left','turn_right':'turn_right',
    'parking_brake':'parking','coolant_telltale':'temperature_warning','cruise_control':'cruise',
    'park_pilot':'park_pilot','trailer_turn':'trailer_turn','afl':'afl','low_fuel_lamp':'fuel_warning',
    'high_coolant_lamp':'high_coolant','brake_fluid_ok':None,'eps_yellow':'steering',
    'exterior_lighting':'exterior_lighting',
}

@dataclass(frozen=True, slots=True)
class LampStatus:
    name:str
    active:bool|None
    enabled:bool
    mapping:str
    source:str
    block:int|None
    byte:int|None
    mask:int|None
    raw_bit:bool|None
    age_ms:int|None
    ttl_ms:int
    equipment:str

    def expired(self):
        return replace(self,active=None,raw_bit=None,ttl_ms=0)

def parse_status(section, sent, now):
    if not isinstance(section,dict) or section.get('version')!=1 or type(section.get('enabled')) is not bool:
        raise ValueError('Invalid IPC status header')
    authority=section.get('authority');error=section.get('config_error')
    if authority not in ('diagnostic','legacy') or not isinstance(error,str) or len(error)>256:
        raise ValueError('Invalid diagnostic authority')
    if error and (authority!='diagnostic' or section['enabled'] or section.get('status')!='configuration_error'):
        raise ValueError('Configuration failure cannot select passive fallback')
    if authority=='legacy' and (section['enabled'] or error or section.get('status')!='disabled'):
        raise ValueError('Legacy authority requires valid explicit disable')
    if type(section.get('identified')) is not bool or section.get('engine') not in ('petrol','diesel','unknown'):
        raise ValueError('Invalid IPC identity/profile')
    identity=section.get('observed_id')
    if identity is not None and (type(identity) is not int or not 0<=identity<=65535):raise ValueError('Invalid diagnostic identity')
    if section['identified'] and identity!=0x2004:raise ValueError('Unsupported IPC table identity')
    if section.get('status') not in ('no_session','await_identity','reading','unsupported_ipc','invalid_identity','stopped','configuration_error','disabled','exclusive_pause'):raise ValueError('Invalid reader status')
    if any(not isinstance(section.get(key),str) or not section[key].isdigit() or len(section[key])>20 for key in ('generation','revision')):
        raise ValueError('Invalid IPC status generation')
    if any(int(section[key])>2**64-1 for key in ('generation','revision')):raise ValueError('Oversized reader generation')
    fields=section.get('fields')
    if not isinstance(fields,dict) or set(fields)!=set(SLOTS):raise ValueError('Invalid IPC lamp set')
    entries=[];deadlines={}
    for name in SLOTS:
        value=fields[name]
        if not isinstance(value,dict):raise ValueError('Invalid IPC lamp')
        active,raw=value.get('active'),value.get('raw_bit')
        ttl,age=value.get('ttl_ms'),value.get('age_ms')
        mapping=value.get('mapping');block=value.get('block');byte=value.get('byte');mask=value.get('mask')
        if (active is not None and type(active) is not bool) or (raw is not None and type(raw) is not bool):raise ValueError('Invalid diagnostic boolean')
        if type(value.get('enabled')) is not bool or mapping not in ('verified','source','unknown') or value.get('source')!='ipc2004':raise ValueError('Invalid diagnostic provenance')
        if type(ttl) is not int or not 0<=ttl<=10000 or (age is not None and (type(age) is not int or age<0)):raise ValueError('Invalid diagnostic freshness')
        if block is not None and (type(block) is not int or block not in (3,5)):raise ValueError('Invalid diagnostic block')
        if block is None:
            if byte is not None or mask is not None or mapping!='unknown' or active is not None or raw is not None:raise ValueError('Unmapped field has invented data')
        elif type(byte) is not int or not 0<=byte<=7 or type(mask) is not int or not 1<=mask<=255:raise ValueError('Invalid diagnostic mask')
        if value.get('equipment') not in ('enabled','disabled','unconfirmed'):raise ValueError('Invalid equipment')
        if value['enabled']!=(value['equipment']=='enabled'):raise ValueError('Inconsistent equipment visibility')
        if name in ('eps_yellow','exterior_lighting') and (mapping!='unknown' or block is not None):raise ValueError('Unverified mapping for EPS/exterior')
        deadline=sent+ttl
        if not section['enabled'] or error or not section['identified'] or ttl==0 or deadline<=now:active=raw=None;ttl=0
        if active is not None:deadlines['diag:'+name]=deadline
        entries.append(LampStatus(name,active,value['enabled'],mapping,'ipc2004',block,byte,mask,raw,age,ttl,value['equipment']))
    return authority=='diagnostic',tuple(entries),deadlines
