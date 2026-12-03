"""Three UI pulses reconstructed from a standalone stalk request, not lamp feedback.

The local captures also contain full -> intermediate -> neutral releases. Only
neutral -> intermediate is admitted as a comfort request. Full turns and hazards
keep their existing status source; this module never latches a full turn.
"""
from dataclasses import dataclass
import math


@dataclass(frozen=True, slots=True)
class TurnEvent:
    sequence: int
    mode: int
    observed_at: float


@dataclass(frozen=True, slots=True)
class TurnRequest:
    generation: int
    mode: int
    expires_at: float
    events: tuple
    hazard: bool | None = None
    hazard_expires_at: float = 0.


def parse_request(value, sent_ms, hazard=None, hazard_deadline=None):
    if not isinstance(value, dict) or set(value) != {'generation', 'mode', 'ttl_ms', 'events'}:
        raise ValueError('Invalid turn request')
    generation, mode, ttl = (value[key] for key in ('generation', 'mode', 'ttl_ms'))
    if (type(generation) is not int or not 0 <= generation <= 2**53-1
            or type(mode) is not int or mode not in (-1, 0, 1, 2, 3, 4)
            or type(ttl) is not int or not 0 <= ttl <= 500
            or not isinstance(value['events'], list) or len(value['events']) > 16):
        raise ValueError('Invalid turn request fields')
    events = []
    previous_sequence, previous_time = 0, -math.inf
    for event in value['events']:
        if not isinstance(event, dict) or set(event) != {'seq', 'mode', 'age_ms'}:
            raise ValueError('Invalid turn event')
        seq, command, age = (event[key] for key in ('seq', 'mode', 'age_ms'))
        if (type(seq) is not int or not previous_sequence < seq <= 2**53-1
                or type(command) is not int or command not in (-1, 0, 1, 2, 3, 4)
                or type(age) is not int or not 0 <= age <= 10000):
            raise ValueError('Invalid turn event fields')
        observed = (sent_ms-age)/1000
        if observed < previous_time:
            raise ValueError('Unordered turn event times')
        events.append(TurnEvent(seq, command, observed))
        previous_sequence, previous_time = seq, observed
    if events and events[-1].mode != mode:
        raise ValueError('Turn history disagrees with current mode')
    return TurnRequest(generation, mode, (sent_ms+ttl)/1000, tuple(events),
                       hazard, (hazard_deadline or 0)/1000)


class ComfortTurns:
    def __init__(self, period_ms=1000):
        # A configurable UI approximation. No OEM period has been measured.
        self.set_period(period_ms)
        self.reset()

    def set_period(self, milliseconds):
        if type(milliseconds) not in (int, float) or not math.isfinite(milliseconds) or not 400 <= milliseconds <= 2000:
            raise ValueError('Comfort turn UI period must be 400..2000 ms')
        self.period = milliseconds/1000

    def reset(self):
        self.generation = None
        self.sequence = 0
        self.last_mode = -1
        self.expires_at = 0.
        self.started_at = None
        self.direction = None
        self.owns_arrows = False

    def _cancel(self):
        self.started_at = self.direction = None
        self.owns_arrows = False

    def accept(self, request, now):
        if request is None:
            self.reset()
            return
        if self.generation != request.generation:
            self.reset()
            self.generation = request.generation
        elif self.expires_at <= now:
            self._cancel()
            self.last_mode = -1
        self.expires_at = request.expires_at
        for event in request.events:
            if event.sequence <= self.sequence:
                continue
            if event.sequence != self.sequence+1:
                # Bounded history overflow: a missed full position must not
                # become an invented comfort request.
                self._cancel()
                self.last_mode = -1
            self.sequence = event.sequence
            if event.observed_at < now-.5:
                # Old history establishes the preceding position, never starts
                # animation. Decoder inserts UNKNOWN across source gaps.
                self._cancel()
                self.last_mode = event.mode
                continue
            mode = event.mode
            if mode in (1, 2) and self.last_mode == 0:
                self.direction = 'left' if mode == 1 else 'right'
                self.started_at = event.observed_at
                self.owns_arrows = True
            elif mode in (-1, 3, 4):
                self._cancel()
            self.last_mode = mode
        if (request.expires_at <= now or request.mode == -1
                or request.hazard is True and request.hazard_expires_at > now):
            self._cancel()
            self.last_mode = -1

    def visible(self, now):
        """None delegates to existing status authority; a tuple is UI output."""
        if self.expires_at <= now:
            self._cancel()
            self.last_mode = -1
        if not self.owns_arrows:
            return None
        elapsed = max(0., now-self.started_at)
        if elapsed >= 3*self.period:
            self._cancel()
            return None
        on = elapsed % self.period < self.period/2
        return (on and self.direction == 'left', on and self.direction == 'right')
