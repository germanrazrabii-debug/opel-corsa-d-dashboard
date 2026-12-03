using System.Collections.Concurrent;
using System.Text.Json;
using System.Threading.Channels;

namespace Corsa.Audio.Service;

public enum CommandState { Accepted, Succeeded, Failed, Unsupported, TimedOut }
public sealed record CommandResult(Guid CommandId, CommandState State, string Name, string? Error = null);
public sealed record ServiceEvent(Guid EventId, Guid Epoch, ulong Sequence, DateTimeOffset TimestampUtc, string Type, object Payload);
public sealed record WorkerCapabilities(bool Pairing, bool Discoverability);
public sealed record PairingDecision(Guid CorrelationId, string? BdAddr, bool Accept, string Reason, string? PreemptedSourceBdAddr = null);

public sealed class AudioServiceRuntime
{
    private readonly ConcurrentDictionary<Guid, CommandResult> _commands = new();
    private readonly ConcurrentDictionary<Guid, Channel<ServiceEvent>> _subscribers = new();
    private long _sequence;
    private readonly AudioConfigurationStore _configurationStore;
    private readonly DeviceRegistry _devices;
    private readonly SerializedSourcePolicy _sourcePolicy;
    private int _initialized;
    private Func<Guid, string, object?, CancellationToken, Task>? _workerCommandDispatcher;
    private Func<ServiceEvent, Task>? _eventLogger;
    private readonly object _workerSnapshotGate = new();
    private readonly object _recoveryGate = new();
    private object? _workerState;
    private MediaSnapshot _mediaState = MediaStateReducer.Initial;
    private WorkerCapabilities _workerCapabilities = new(false, false);
    private RecoveryState _recoveryState = new(null, RecoveryIntent.None, false);
    public Guid Epoch { get; } = Guid.NewGuid();
    public AudioConfiguration Configuration { get; private set; } = new();
    public DeviceRegistry Devices => _devices;
    public object? WorkerState { get { lock (_workerSnapshotGate) return _workerState; } }
    public MediaSnapshot MediaState { get { lock (_workerSnapshotGate) return _mediaState; } }
    public WorkerCapabilities WorkerCapabilities { get { lock (_workerSnapshotGate) return _workerCapabilities; } }
    public RecoveryState RecoveryState { get { lock (_recoveryGate) return _recoveryState; } }
    public AdmittedSourceSession? ActiveSession => _sourcePolicy.ActiveSession;

    public AudioServiceRuntime()
    {
        var root = Environment.GetEnvironmentVariable("CORSA_AUDIO_STATE_ROOT")
            ?? Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.CommonApplicationData), "CorsaAudio", "config");
        _configurationStore = new AudioConfigurationStore(root);
        _devices = new DeviceRegistry(root);
        _sourcePolicy = new SerializedSourcePolicy(_devices);
    }

    public async Task InitializeAsync(CancellationToken cancellationToken = default)
    {
        if (Interlocked.Exchange(ref _initialized, 1) != 0) return;
        Configuration = await _configurationStore.LoadAsync(cancellationToken).ConfigureAwait(false);
        await _devices.LoadAsync(cancellationToken).ConfigureAwait(false);
        var recoveryAddress = ResolveRecoveryAddress();
        lock (_recoveryGate)
            _recoveryState = new RecoveryState(recoveryAddress, Configuration.RecoveryIntent, Configuration.WasPlayingBeforeCrash);
        lock (_workerSnapshotGate) _mediaState = _mediaState with { OutputVolume = Configuration.OutputVolume };
        await ConfigureWorkerAdmissionAsync(cancellationToken).ConfigureAwait(false);
        Publish("service.ready", new { epoch = Epoch, adapter = Configuration.AdapterInstanceId, deviceCount = _devices.Snapshot().Count });
    }

    public CommandResult AcceptCommand(string name, object? payload = null)
    {
        UpdateRecoveryIntent(name);
        var result = new CommandResult(Guid.NewGuid(), CommandState.Accepted, name);
        _commands[result.CommandId] = result;
        Publish("command.accepted", result);
        _ = DispatchAsync(result, payload);
        return result;
    }

    public CommandResult? GetCommand(Guid commandId) => _commands.GetValueOrDefault(commandId);

    public ServiceEvent Publish(string type, object payload)
    {
        var item = new ServiceEvent(Guid.NewGuid(), Epoch, unchecked((ulong)Interlocked.Increment(ref _sequence)), DateTimeOffset.UtcNow, type, payload);
        foreach (var subscriber in _subscribers.Values) subscriber.Writer.TryWrite(item);
        if (Volatile.Read(ref _eventLogger) is { } logger) _ = TryWriteEventAsync(logger, item);
        return item;
    }

    public (Guid Id, ChannelReader<ServiceEvent> Reader) Subscribe()
    {
        var id = Guid.NewGuid();
        var channel = Channel.CreateBounded<ServiceEvent>(new BoundedChannelOptions(128) { FullMode = BoundedChannelFullMode.DropOldest, SingleReader = true });
        _subscribers[id] = channel;
        return (id, channel.Reader);
    }

    public void Unsubscribe(Guid id)
    {
        if (_subscribers.TryRemove(id, out var channel)) channel.Writer.TryComplete();
    }

    public void SetWorkerCommandDispatcher(Func<Guid, string, object?, CancellationToken, Task>? dispatcher) =>
        Volatile.Write(ref _workerCommandDispatcher, dispatcher);

    public void SetEventLogger(Func<ServiceEvent, Task>? logger) => Volatile.Write(ref _eventLogger, logger);

    public Task DispatchWorkerOperationAsync(Guid correlationId, string name, object? payload, CancellationToken cancellationToken = default)
    {
        var dispatcher = Volatile.Read(ref _workerCommandDispatcher) ?? throw new InvalidOperationException("worker_unavailable");
        return dispatcher(correlationId, name, payload, cancellationToken);
    }

    public async Task ConfigureWorkerAdmissionAsync(CancellationToken cancellationToken = default)
    {
        try
        {
            await DispatchWorkerOperationAsync(Guid.NewGuid(), "discoverability", new { enabled = true }, cancellationToken).ConfigureAwait(false);
            Publish("worker.discoverability_configured", new { enabled = true });
        }
        catch (Exception exception) when (exception is InvalidOperationException or IOException)
        {
            Publish("worker.discoverability_unavailable", new { reason = exception.GetType().Name });
        }

        var owner = _devices.Snapshot().FirstOrDefault(device => device.Role == DeviceRole.Owner);
        if (owner is null) return;
        try
        {
            await DispatchWorkerOperationAsync(Guid.NewGuid(), "policy/owner", new { address = owner.BdAddr }, cancellationToken).ConfigureAwait(false);
            Publish("worker.admission_policy_configured", new { owner = owner.BdAddr });
        }
        catch (Exception exception) when (exception is InvalidOperationException or IOException)
        {
            Publish("worker.admission_policy_unavailable", new { reason = exception.GetType().Name });
        }
    }

    public void CompleteWorkerCommand(Guid commandId, bool succeeded, string? error = null)
        => CompleteWorkerCommand(commandId, succeeded ? CommandState.Succeeded : CommandState.Failed, error);

    public void CompleteWorkerCommand(Guid commandId, CommandState state, string? error = null)
    {
        if (!_commands.TryGetValue(commandId, out var accepted)) return;
        if (state == CommandState.Accepted) throw new ArgumentOutOfRangeException(nameof(state), "Worker completion must be terminal.");
        var completed = accepted with { State = state, Error = error };
        _commands[commandId] = completed;
        Publish("command.completed", completed);
    }

    public void ApplyWorkerSnapshot(string type, object? payload)
    {
        lock (_workerSnapshotGate)
        {
            if (type == "state")
            {
                _workerState = payload;
                if (payload is JsonElement state && state.TryGetProperty("capability", out var capability) && state.TryGetProperty("available", out var available) && available.ValueKind is JsonValueKind.True or JsonValueKind.False)
                {
                    _workerCapabilities = capability.GetString() switch
                    {
                        "pairing" => _workerCapabilities with { Pairing = available.GetBoolean() },
                        "discoverability" => _workerCapabilities with { Discoverability = available.GetBoolean() },
                        _ => _workerCapabilities
                    };
                }
                ObserveAddressedA2dpState(payload);
            }
            if (type == "media" && payload is JsonElement media) _mediaState = MediaStateReducer.Apply(_mediaState, ParseMediaUpdate(media));
        }
        Publish($"worker.{type}", payload ?? new { });
    }

    public PairingDecision EvaluatePairingRequest(Guid correlationId, JsonElement request)
    {
        if (request.ValueKind != JsonValueKind.Object || !request.TryGetProperty("address", out var addressValue) || addressValue.ValueKind != JsonValueKind.String ||
            !request.TryGetProperty("method", out var methodValue) || string.IsNullOrWhiteSpace(methodValue.GetString()))
            return new PairingDecision(correlationId, null, false, "malformed_request");

        string address;
        try { address = BluetoothAddress.Normalize(addressValue.GetString()!); }
        catch (ArgumentException) { return new PairingDecision(correlationId, null, false, "malformed_request"); }

        if (!_devices.TryGet(address, out var device) || device is null)
        {
            try
            {
                _devices.Trust(address, DeviceRole.Guest, DateTimeOffset.UtcNow);
                _devices.SaveAsync().GetAwaiter().GetResult();
            }
            catch (IOException)
            {
                return new PairingDecision(correlationId, address, false, "registry_unavailable");
            }
        }

        var reservation = _sourcePolicy.ReserveAsync(new ConnectionAttempt(address)).GetAwaiter().GetResult();
        var transition = new SourcePolicyTransition(reservation.Decision, reservation.PreemptedSourceBdAddr);
        var decision = transition.Decision switch
        {
            PolicyDecision.Accept or PolicyDecision.PreemptGuestForOwner or PolicyDecision.PreemptGuestForGuest => new PairingDecision(correlationId, address, true, "permitted", transition.PreemptedSourceBdAddr),
            PolicyDecision.RejectBlocked => new PairingDecision(correlationId, address, false, "blocked"),
            _ => new PairingDecision(correlationId, address, false, "policy_rejected")
        };
        return decision;
    }

    private void ObserveAddressedA2dpState(object? payload)
    {
        if (payload is not JsonElement state || state.ValueKind != JsonValueKind.Object ||
            !state.TryGetProperty("connection", out var connection) || connection.GetString() != "a2dp" ||
            !state.TryGetProperty("state", out var connectionState) ||
            !state.TryGetProperty("address", out var addressValue) || addressValue.ValueKind != JsonValueKind.String ||
            !state.TryGetProperty("generation", out var generationValue) || !generationValue.TryGetInt64(out var generation) || generation < 1)
            return;
        string address;
        try { address = BluetoothAddress.Normalize(addressValue.GetString()!); }
        catch (ArgumentException) { return; }
        if (connectionState.GetString() == "connected" && state.TryGetProperty("admitted", out var admitted) && admitted.ValueKind is JsonValueKind.True && admitted.GetBoolean())
        {
            var session = _sourcePolicy.CommitConnectedAsync(address, generation).GetAwaiter().GetResult();
            if (session is not null) UpdateRecoverySource(address);
        }
        else if (connectionState.GetString() == "disconnected")
        {
            if (_sourcePolicy.ClearDisconnectedAsync(address, generation).GetAwaiter().GetResult()) ClearRecoverySource(address);
        }
    }

    private string? ResolveRecoveryAddress()
    {
        if (!string.IsNullOrWhiteSpace(Configuration.RecoveryBdAddr) && _devices.TryGet(Configuration.RecoveryBdAddr, out var configured) && configured is { Role: not DeviceRole.Blocked })
            return configured.BdAddr;
        foreach (var address in Configuration.OwnerBdAddrs ?? [])
            if (_devices.TryGet(address, out var owner) && owner?.Role == DeviceRole.Owner) return owner.BdAddr;
        return _devices.Snapshot().FirstOrDefault(device => device.Role == DeviceRole.Owner)?.BdAddr;
    }

    private void UpdateRecoverySource(string address)
    {
        var normalized = BluetoothAddress.Normalize(address);
        lock (_recoveryGate)
        {
            _recoveryState = _recoveryState with { LastTrustedSourceBdAddr = normalized };
            Configuration = Configuration with { RecoveryBdAddr = normalized, RecoveryIntent = _recoveryState.Intent, WasPlayingBeforeCrash = _recoveryState.WasPlayingBeforeCrash };
        }
        PersistRecoveryIfInitialized();
    }

    private void ClearRecoverySource(string address)
    {
        var normalized = BluetoothAddress.Normalize(address);
        lock (_recoveryGate)
        {
            if (!string.Equals(_recoveryState.LastTrustedSourceBdAddr, normalized, StringComparison.Ordinal)) return;
            _recoveryState = new RecoveryState(null, RecoveryIntent.None, false);
            Configuration = Configuration with { RecoveryBdAddr = null, RecoveryIntent = RecoveryIntent.None, WasPlayingBeforeCrash = false };
        }
        PersistRecoveryIfInitialized();
    }

    private void UpdateRecoveryIntent(string command)
    {
        if (!command.StartsWith("playback/", StringComparison.OrdinalIgnoreCase)) return;
        lock (_recoveryGate)
        {
            if (string.IsNullOrWhiteSpace(_recoveryState.LastTrustedSourceBdAddr)) return;
            _recoveryState = RecoveryPlanner.ApplyPlaybackCommand(_recoveryState, command["playback/".Length..]);
            Configuration = Configuration with { RecoveryBdAddr = _recoveryState.LastTrustedSourceBdAddr, RecoveryIntent = _recoveryState.Intent, WasPlayingBeforeCrash = _recoveryState.WasPlayingBeforeCrash };
        }
        PersistRecoveryIfInitialized();
    }

    private void PersistRecoveryIfInitialized()
    {
        if (Volatile.Read(ref _initialized) == 0) return;
        try { _configurationStore.SaveAsync(Configuration).GetAwaiter().GetResult(); }
        catch (Exception exception) when (exception is IOException or UnauthorizedAccessException)
        {
            Publish("recovery.persistence_failed", new { reason = exception.GetType().Name });
        }
    }

    private static MediaUpdate ParseMediaUpdate(JsonElement media)
    {
        var field = media.TryGetProperty("field", out var fieldValue) ? fieldValue.GetString() : null;
        string? Text(string name) => media.TryGetProperty(name, out var value) && value.ValueKind == JsonValueKind.String ? value.GetString() : null;
        int? Number(string name) => media.TryGetProperty(name, out var value) && value.TryGetInt32(out var number) ? number : null;
        bool? Boolean(string name) => media.TryGetProperty(name, out var value) && value.ValueKind is JsonValueKind.True or JsonValueKind.False ? value.GetBoolean() : null;
        return field switch
        {
            "title" => new MediaUpdate(Title: Text("value")),
            "artist" => new MediaUpdate(Artist: Text("value")),
            "album" => new MediaUpdate(Album: Text("value")),
            "genre" => new MediaUpdate(Genre: Text("value")),
            "sourceVolume" => new MediaUpdate(SourceVolume: Number("value"), AbsoluteVolumeSupported: true),
            "outputVolume" => new MediaUpdate(OutputVolume: Number("value")),
            "artwork" => new MediaUpdate(ArtworkSupported: Boolean("supported")),
            "playStatus" => new MediaUpdate(PlaybackState: Text("value"), Duration: Number("durationMs") is { } duration ? TimeSpan.FromMilliseconds(duration) : null, Position: Number("positionMs") is { } position ? TimeSpan.FromMilliseconds(position) : null),
            _ when Text("playback") is { } playback => new MediaUpdate(PlaybackState: playback),
            _ => new MediaUpdate()
        };
    }

    private async Task DispatchAsync(CommandResult accepted, object? payload)
    {
        if (Volatile.Read(ref _workerCommandDispatcher) is null)
        {
            CompleteWorkerCommand(accepted.CommandId, false, "worker_unavailable");
            return;
        }
        try { await DispatchWorkerOperationAsync(accepted.CommandId, accepted.Name, payload, CancellationToken.None).ConfigureAwait(false); }
        catch (Exception exception) { CompleteWorkerCommand(accepted.CommandId, false, exception.Message); }
    }

    private static async Task TryWriteEventAsync(Func<ServiceEvent, Task> logger, ServiceEvent item)
    {
        try { await logger(item).ConfigureAwait(false); }
        catch (Exception) { }
    }
}
