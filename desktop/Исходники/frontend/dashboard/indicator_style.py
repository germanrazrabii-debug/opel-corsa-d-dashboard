"""Semantic lamp colors and configurable display thresholds (not ECU rules)."""
from dataclasses import dataclass

RED = '#ff3344'
AMBER = '#ffbd26'
GREEN = '#35ef72'
BLUE = '#398dff'
WHITE = '#f7f3e7'

# Separate oil pressure (red) from oil level (amber); headlight is dipped beam.
# Gear/reverse are informational labels, not fault lamps.
INDICATOR_COLORS = {
    'seatbelt': RED, 'airbag': RED, 'battery': RED, 'engine': AMBER,
    'service': AMBER, 'abs': AMBER, 'brake': RED, 'steering': AMBER,
    'doors': RED, 'brake_aux': RED, 'headlight': GREEN,
    'position_light': GREEN, 'fog_front': GREEN, 'fog_rear': AMBER,
    'gear': WHITE, 'reverse': WHITE, 'temperature_warning': RED,
    'oil_pressure': RED, 'oil_level': AMBER, 'fuel_warning': AMBER,
    'tyre': AMBER, 'cruise': GREEN, 'parking': RED, 'high_beam': BLUE,
    'esp':AMBER,'water_in_fuel':AMBER,'glow_plug':AMBER,'park_pilot':AMBER,
    'trailer_turn':GREEN,'afl':AMBER,'high_coolant':RED,'exterior_lighting':GREEN,
}


@dataclass(frozen=True)
class FuelDisplayPolicy:
    low_percent: float = 15.
    critical_percent: float = 5.

    def __post_init__(self):
        if not 0 <= self.critical_percent < self.low_percent <= 100:
            raise ValueError('Fuel thresholds must satisfy 0 <= critical < low <= 100')

    def color(self, percent):
        if percent <= self.critical_percent:return RED
        if percent <= self.low_percent:return AMBER
        return WHITE

    def low(self, percent):
        return percent <= self.low_percent


@dataclass(frozen=True)
class CoolantDisplayPolicy:
    high_c: float = 110.
    critical_c: float = 120.

    def __post_init__(self):
        if not -40 <= self.high_c < self.critical_c <= 150:
            raise ValueError('Coolant thresholds must satisfy -40 <= high < critical <= 150')

    def color(self, temperature):
        if temperature >= self.critical_c:return RED
        if temperature >= self.high_c:return AMBER
        return GREEN
