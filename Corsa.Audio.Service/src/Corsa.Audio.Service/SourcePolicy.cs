namespace Corsa.Audio.Service;

public sealed record ConnectionAttempt(string BdAddr, string? DisplayName = null);
public sealed record AudioState(string? ActiveSourceBdAddr, DeviceRole? ActiveRole);
public enum PolicyDecision { Accept, RejectOccupied, RejectBlocked, PreemptGuestForOwner, PreemptGuestForGuest }

public static class SourcePolicy
{
    public static PolicyDecision Evaluate(DeviceRole incomingRole, DeviceRole? activeRole, bool isActiveSource)
    {
        if (incomingRole == DeviceRole.Blocked) return PolicyDecision.RejectBlocked;
        if (activeRole is null || isActiveSource) return PolicyDecision.Accept;
        if (activeRole == DeviceRole.Owner) return PolicyDecision.RejectOccupied;
        return incomingRole == DeviceRole.Owner
            ? PolicyDecision.PreemptGuestForOwner
            : PolicyDecision.PreemptGuestForGuest;
    }

    public static PolicyDecision Evaluate(ConnectionAttempt attempt, AudioState state, DeviceRegistry registry)
    {
        ArgumentNullException.ThrowIfNull(attempt);
        ArgumentNullException.ThrowIfNull(state);
        ArgumentNullException.ThrowIfNull(registry);
        var incomingAddress = BluetoothAddress.Normalize(attempt.BdAddr);
        var activeAddress = state.ActiveSourceBdAddr is null ? null : BluetoothAddress.Normalize(state.ActiveSourceBdAddr);
        return Evaluate(registry.ResolveRole(incomingAddress), state.ActiveRole, string.Equals(incomingAddress, activeAddress, StringComparison.Ordinal));
    }
}
