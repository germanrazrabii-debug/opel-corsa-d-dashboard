"""The frontend input contract. No transport, polling or vehicle code lives here."""
from collections.abc import Mapping
from dataclasses import dataclass, replace
import math
from numbers import Real

from PySide6.QtCore import QObject, Signal
from .ipc_status import LampStatus
from .turns import TurnRequest

INDICATORS = (
    'seatbelt', 'airbag', 'battery', 'engine', 'service', 'abs', 'brake',
    'steering', 'doors', 'brake_aux', 'headlight', 'position_light',
    'fog_front', 'fog_rear', 'gear', 'reverse', 'temperature_warning',
    'oil_pressure', 'oil_level', 'fuel_warning', 'tyre', 'cruise', 'parking',
    'high_beam',
    'esp','water_in_fuel','glow_plug','park_pilot','trailer_turn','afl','high_coolant','exterior_lighting',
)
RANGES = {'rpm': (0, 8000), 'speed_kmh': (0, 399),
          'fuel_percent': (0, 100), 'coolant_c': (-40, 150)}


@dataclass(frozen=True, slots=True)
class TelemetryState:
    rpm: float | None = None
    speed_kmh: float | None = None
    fuel_percent: float | None = None
    coolant_c: float | None = None
    turn_left: bool | None = None
    turn_right: bool | None = None
    turn_request: TurnRequest | None = None
    track: str = ''
    indicators: tuple = tuple((name, None) for name in INDICATORS)
    diagnostic_enabled: bool = False
    diagnostic_status: str = ''
    diagnostics: tuple = ()

    def as_dict(self):
        return {name: (dict(self.indicators) if name == 'indicators' else getattr(self, name))
                for name in self.__dataclass_fields__}


@dataclass(frozen=True, slots=True)
class TelemetryUpdate:
    """A validated immutable sparse update, safe to queue across Qt threads."""
    values: tuple

    @classmethod
    def parse(cls, payload):
        if not isinstance(payload, Mapping):
            raise TypeError('Telemetry update must be a mapping')
        known = set(TelemetryState.__dataclass_fields__)
        values = []
        for key, value in payload.items():
            if key not in known:
                raise ValueError(f'Unknown telemetry field: {key}')
            if key in RANGES:
                if value is None:
                    values.append((key, None))
                    continue
                if isinstance(value, bool) or not isinstance(value, Real) or not math.isfinite(value):
                    raise ValueError(f'{key} must be a finite number')
                low, high = RANGES[key]
                value = max(low, min(high, float(value)))
            elif key == 'diagnostic_status':
                if not isinstance(value,str) or len(value)>80:raise ValueError('Invalid diagnostic status')
            elif key == 'diagnostic_enabled':
                if type(value) is not bool:raise ValueError('Invalid diagnostic mode')
            elif key == 'diagnostics':
                if not isinstance(value,tuple) or len(value)>27 or any(not isinstance(item,LampStatus) for item in value):raise ValueError('Invalid lamp metadata')
            elif key in ('turn_left', 'turn_right'):
                if value is not None and type(value) is not bool:
                    raise ValueError(f'{key} must be a boolean')
            elif key == 'turn_request':
                if value is not None and not isinstance(value, TurnRequest):
                    raise ValueError('Invalid turn request metadata')
            elif key == 'track':
                if not isinstance(value, str):
                    raise ValueError('track must be a string')
                value = value[:256]
            elif key == 'indicators':
                if not isinstance(value, Mapping):
                    raise ValueError('indicators must be a mapping')
                for name, active in value.items():
                    if name not in INDICATORS or (active is not None and type(active) is not bool):
                        raise ValueError(f'Invalid indicator: {name}')
                value = tuple(value.items())
            values.append((key, value))
        return cls(tuple(values))

    def apply_to(self, state):
        fields = dict(self.values)
        if 'indicators' in fields:
            merged = dict(state.indicators)
            merged.update(fields['indicators'])
            fields['indicators'] = tuple(merged.items())
        return replace(state, **fields)


class DashboardInput(QObject):
    """Call submit(mapping) from a backend callback or worker thread.

    Validation happens before emission, so a rejected patch changes nothing.
    The controller receives the copied, immutable patch in the GUI thread.
    """
    updateReady = Signal(object)

    def submit(self, payload):
        update = TelemetryUpdate.parse(payload)
        self.updateReady.emit(update)
