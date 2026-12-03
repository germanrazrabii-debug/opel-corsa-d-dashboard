"""Connect validated data to the UI; the transport remains the caller's choice."""
from PySide6.QtCore import QObject, Qt, Signal, Slot
from .telemetry import DashboardInput, TelemetryState, TelemetryUpdate


class DashboardController(QObject):
    stateChanged = Signal(object)

    def __init__(self, scene, initial=None, parent=None):
        super().__init__(parent)
        self.scene = scene
        self.input = DashboardInput(self)
        self.input.updateReady.connect(self._receive_update, Qt.ConnectionType.QueuedConnection)
        self.state = initial or TelemetryState()
        self._present(self.state, immediate=True)

    @Slot(object)
    def _receive_update(self, update):
        self.scene.set_theme('auto')
        self._present(update.apply_to(self.state))

    def apply_update(self, payload):
        # The bounded IPC adapter calls this only in the GUI thread.
        self._receive_update(TelemetryUpdate.parse(payload))

    def _present(self, state, immediate=False):
        self.state = state
        self.scene.set_diagnostic_status(state.diagnostic_enabled,state.diagnostics)
        self.scene.set_values(state.speed_kmh, state.fuel_percent, state.coolant_c)
        self.scene.set_rpm(state.rpm, immediate=immediate)
        self.scene.set_track(state.track)
        self.scene.set_turn_request(state.turn_request)
        self.scene.set_turn_signal('left',state.turn_left)
        self.scene.set_turn_signal('right',state.turn_right)
        for name,active in state.indicators:
            self.scene.set_indicator(name,active)
        self.stateChanged.emit(state)

    def reset(self):
        self.scene.set_theme('auto',immediate=True)
        self.scene.reset_animation_clock()
        self._present(TelemetryState(),immediate=True)
