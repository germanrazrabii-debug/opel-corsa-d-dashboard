namespace Corsa.Audio.Service;

/// <summary>Serializes source-admission transitions so at most one source is accepted.</summary>
public sealed class SerializedSourcePolicy : IAsyncDisposable
{
    private readonly DeviceRegistry _registry;
    private readonly SemaphoreSlim _gate = new(1, 1);
    private AdmittedSourceSession? _activeSession;
    private SourceReservation? _reservation;
    private long _nextGeneration;

    public SerializedSourcePolicy(DeviceRegistry registry) => _registry = registry ?? throw new ArgumentNullException(nameof(registry));

    public AdmittedSourceSession? ActiveSession
    {
        get
        {
            _gate.Wait();
            try { return _activeSession; }
            finally { _gate.Release(); }
        }
    }

    public async Task<SourceReservation> ReserveAsync(ConnectionAttempt attempt, CancellationToken cancellationToken = default)
    {
        ArgumentNullException.ThrowIfNull(attempt);
        var address = BluetoothAddress.Normalize(attempt.BdAddr);
        await _gate.WaitAsync(cancellationToken).ConfigureAwait(false);
        try
        {
            var role = _registry.ResolveRole(address);
            var active = _activeSession;
            var decision = active is null && _reservation is { Role: DeviceRole.Owner } pendingOwner &&
                !string.Equals(pendingOwner.BdAddr, address, StringComparison.Ordinal) && role == DeviceRole.Guest
                ? PolicyDecision.RejectOccupied
                : SourcePolicy.Evaluate(new ConnectionAttempt(address), new AudioState(active?.BdAddr, active?.Role), _registry);
            var reservation = new SourceReservation(decision, address, role,
                decision is PolicyDecision.PreemptGuestForOwner or PolicyDecision.PreemptGuestForGuest ? active?.BdAddr : null);
            if (decision is PolicyDecision.Accept or PolicyDecision.PreemptGuestForOwner or PolicyDecision.PreemptGuestForGuest) _reservation = reservation;
            return reservation;
        }
        finally { _gate.Release(); }
    }

    public async Task<AdmittedSourceSession?> CommitConnectedAsync(string bdAddr, CancellationToken cancellationToken = default)
        => await CommitConnectedAsync(bdAddr, checked(Interlocked.Increment(ref _nextGeneration)), cancellationToken).ConfigureAwait(false);

    public async Task<AdmittedSourceSession?> CommitConnectedAsync(string bdAddr, long generation, CancellationToken cancellationToken = default)
    {
        var address = BluetoothAddress.Normalize(bdAddr);
        if (generation < 1) return null;
        await _gate.WaitAsync(cancellationToken).ConfigureAwait(false);
        try
        {
            if (_activeSession is { } active && !string.Equals(active.BdAddr, address, StringComparison.Ordinal)) return null;
            if (_reservation is { } reservation && !string.Equals(reservation.BdAddr, address, StringComparison.Ordinal)) return null;
            var role = _reservation?.Role ?? _registry.ResolveRole(address);
            _nextGeneration = Math.Max(_nextGeneration, generation);
            _activeSession = new AdmittedSourceSession(address, role, generation);
            _reservation = null;
            return _activeSession;
        }
        finally { _gate.Release(); }
    }

    public async Task<bool> ClearDisconnectedAsync(string bdAddr, long generation, CancellationToken cancellationToken = default)
    {
        var address = BluetoothAddress.Normalize(bdAddr);
        if (address == "000000000000") return false;
        await _gate.WaitAsync(cancellationToken).ConfigureAwait(false);
        try
        {
            if (_activeSession is not { } active || active.Generation != generation || !string.Equals(active.BdAddr, address, StringComparison.Ordinal)) return false;
            _activeSession = null;
            return true;
        }
        finally { _gate.Release(); }
    }

    public async Task<PolicyDecision> EvaluateAndApplyAsync(ConnectionAttempt attempt, CancellationToken cancellationToken = default)
        => (await EvaluateAndApplyTransitionAsync(attempt, cancellationToken).ConfigureAwait(false)).Decision;

    /// <summary>Returns the source displaced by an accepted Owner transition while holding the admission lock.</summary>
    public async Task<SourcePolicyTransition> EvaluateAndApplyTransitionAsync(ConnectionAttempt attempt, CancellationToken cancellationToken = default)
    {
        await _gate.WaitAsync(cancellationToken).ConfigureAwait(false);
        try
        {
            var address = BluetoothAddress.Normalize(attempt.BdAddr);
            var previousSource = _activeSession?.BdAddr;
            var decision = SourcePolicy.Evaluate(new ConnectionAttempt(address), new AudioState(_activeSession?.BdAddr, _activeSession?.Role), _registry);
            if (decision is PolicyDecision.Accept or PolicyDecision.PreemptGuestForOwner or PolicyDecision.PreemptGuestForGuest)
                _activeSession = new AdmittedSourceSession(address, _registry.ResolveRole(address), checked(++_nextGeneration));
            return new SourcePolicyTransition(decision, decision is PolicyDecision.PreemptGuestForOwner or PolicyDecision.PreemptGuestForGuest ? previousSource : null);
        }
        finally
        {
            _gate.Release();
        }
    }

    public async Task ClearActiveAsync(string bdAddr, CancellationToken cancellationToken = default)
    {
        var normalized = BluetoothAddress.Normalize(bdAddr);
        await _gate.WaitAsync(cancellationToken).ConfigureAwait(false);
        try
        {
            if (string.Equals(_activeSession?.BdAddr, normalized, StringComparison.Ordinal)) _activeSession = null;
        }
        finally
        {
            _gate.Release();
        }
    }

    /// <summary>Rehydrates the active source from an addressed worker connection event.</summary>
    public async Task SetActiveAsync(string bdAddr, CancellationToken cancellationToken = default)
    {
        var normalized = BluetoothAddress.Normalize(bdAddr);
        await _gate.WaitAsync(cancellationToken).ConfigureAwait(false);
        try { _activeSession = new AdmittedSourceSession(normalized, _registry.ResolveRole(normalized), checked(++_nextGeneration)); }
        finally { _gate.Release(); }
    }

    public ValueTask DisposeAsync()
    {
        _gate.Dispose();
        return ValueTask.CompletedTask;
    }
}

public sealed record SourcePolicyTransition(PolicyDecision Decision, string? PreemptedSourceBdAddr);
