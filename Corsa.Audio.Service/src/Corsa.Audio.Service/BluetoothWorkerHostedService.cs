using System.Text;
using System.Text.Json;
using System.Collections.Concurrent;
using Corsa.Audio.Contracts;

namespace Corsa.Audio.Service;

/// <summary>Owns the packaged native worker for the lifetime of the Windows service.</summary>
public sealed class BluetoothWorkerHostedService(AudioServiceRuntime runtime) : IHostedService, IAsyncDisposable
{
    private static readonly WorkerRestartLoop RestartLoop = new(TimeSpan.FromSeconds(2), maximumAttempts: 3);
    private BluetoothWorkerSupervisor? _supervisor;
    private CancellationTokenSource? _lifetime;
    private Task? _recoveryTask;
    private int _stopping;
    private int _recoveryScheduled;
    private readonly ConcurrentDictionary<Guid, TaskCompletionSource<CommandState>> _workerCompletions = new();

    public async Task StartAsync(CancellationToken cancellationToken)
    {
        var workerPath = Path.Combine(AppContext.BaseDirectory, ProductIdentity.WorkerExecutable);
        if (!File.Exists(workerPath))
        {
            runtime.Publish("worker.unavailable", new { reason = "worker_binary_missing" });
            return;
        }

        _lifetime = CancellationTokenSource.CreateLinkedTokenSource(cancellationToken);
        _supervisor = new BluetoothWorkerSupervisor(workerPath);
        _supervisor.WorkerFrameReceived += OnWorkerFrame;
        _supervisor.UnexpectedWorkerExit += OnUnexpectedWorkerExit;
        try
        {
            await _supervisor.StartAsync(cancellationToken).ConfigureAwait(false);
            runtime.SetWorkerCommandDispatcher(_supervisor.SendCommandAsync);
            runtime.Publish("worker.transport.connected", new { processId = _supervisor.WorkerProcessId });
        }
        catch (Exception exception) when (exception is IOException or InvalidOperationException or TimeoutException or System.ComponentModel.Win32Exception)
        {
            runtime.Publish("worker.unavailable", new { reason = exception.GetType().Name, detail = exception.Message });
            await _supervisor.DisposeAsync().ConfigureAwait(false);
            _supervisor = null;
        }
    }

    public async Task StopAsync(CancellationToken cancellationToken)
    {
        Interlocked.Exchange(ref _stopping, 1);
        _lifetime?.Cancel();
        var recovery = _recoveryTask;
        if (recovery is not null)
        {
            try { await recovery.WaitAsync(cancellationToken).ConfigureAwait(false); }
            catch (OperationCanceledException) when (cancellationToken.IsCancellationRequested) { }
        }
        if (_supervisor is null) return;
        runtime.SetWorkerCommandDispatcher(null);
        _supervisor.WorkerFrameReceived -= OnWorkerFrame;
        _supervisor.UnexpectedWorkerExit -= OnUnexpectedWorkerExit;
        await _supervisor.StopAsync(cancellationToken).ConfigureAwait(false);
    }

    public async ValueTask DisposeAsync()
    {
        if (_supervisor is not null) await _supervisor.DisposeAsync().ConfigureAwait(false);
    }

    private void OnWorkerFrame(object? sender, WorkerFrame frame)
        => _ = ProcessWorkerFrameAsync(frame);

    private void OnUnexpectedWorkerExit(object? sender, EventArgs args)
    {
        if (Volatile.Read(ref _stopping) != 0) return;
        runtime.Publish("worker.exited", new { unexpected = true });
        runtime.SetWorkerCommandDispatcher(null);
        if (Interlocked.Exchange(ref _recoveryScheduled, 1) != 0) return;
        _recoveryTask = RecoverWorkerAsync();
    }

    private async Task RecoverWorkerAsync()
    {
        try
        {
            var supervisor = _supervisor;
            var lifetime = _lifetime;
            if (supervisor is null || lifetime is null) return;
            var recovered = await RestartLoop.RecoverAsync(async cancellationToken =>
            {
                await supervisor.StopAsync(cancellationToken).ConfigureAwait(false);
                await supervisor.StartAsync(cancellationToken).ConfigureAwait(false);
                runtime.SetWorkerCommandDispatcher(supervisor.SendCommandAsync);
                runtime.Publish("worker.transport.connected", new { processId = supervisor.WorkerProcessId, recovered = true });
                await runtime.ConfigureWorkerAdmissionAsync(cancellationToken).ConfigureAwait(false);
                if (!await RestoreRecoveryAsync().ConfigureAwait(false)) throw new IOException("recovery_plan_failed");
            }, lifetime.Token).ConfigureAwait(false);
            if (!recovered) runtime.Publish("worker.degraded", new { reason = "restart_budget_exhausted" });
        }
        catch (OperationCanceledException) when (_lifetime?.IsCancellationRequested == true) { }
        finally
        {
            Interlocked.Exchange(ref _recoveryScheduled, 0);
        }
    }

    private async Task<bool> RestoreRecoveryAsync()
    {
        var recovery = runtime.RecoveryState;
        foreach (var action in RecoveryPlanner.Plan(recovery))
        {
            var operation = RecoveryPlanner.WorkerOperation(action);
            object payload = action is RecoveryAction.ConnectA2dp or RecoveryAction.ConnectAvrcp
                ? new { address = recovery.LastTrustedSourceBdAddr }
                : new { };
            if (!await DispatchAndAwaitWorkerOperationAsync(operation, payload).ConfigureAwait(false))
            {
                runtime.Publish("recovery.failed", new { action = action.ToString(), address = recovery.LastTrustedSourceBdAddr });
                return false;
            }
        }
        runtime.Publish("recovery.completed", new { address = recovery.LastTrustedSourceBdAddr, actionCount = RecoveryPlanner.Plan(recovery).Count });
        return true;
    }

    public async Task ProcessWorkerFrameAsync(WorkerFrame frame)
    {
        var payload = frame.Payload.Length == 0 ? null : TryReadJson(frame.Payload);
        var type = Enum.IsDefined(typeof(WorkerMessageType), frame.MessageType)
            ? ((WorkerMessageType)frame.MessageType).ToString().ToLowerInvariant()
            : "unknown";
        if (frame.MessageType == (ushort)WorkerMessageType.Pairing)
        {
            var decision = payload is JsonElement request
                ? runtime.EvaluatePairingRequest(frame.CorrelationId, request)
                : new PairingDecision(frame.CorrelationId, null, false, "malformed_request");
            runtime.Publish("worker.pairing", decision);
            try
            {
                await runtime.DispatchWorkerOperationAsync(decision.CorrelationId, "pairing/decision", new { address = decision.BdAddr, accept = decision.Accept, reason = decision.Reason }).ConfigureAwait(false);
            }
            catch (Exception exception)
            {
                runtime.Publish("worker.pairing.decision_unavailable", new { correlationId = decision.CorrelationId, reason = exception.Message });
            }
            return;
        }
        if (type is "state" or "media") runtime.ApplyWorkerSnapshot(type, payload);
        else runtime.Publish($"worker.{type}", new { correlationId = frame.CorrelationId, payload });
        if (frame.MessageType == (ushort)WorkerMessageType.CommandResult)
        {
            var workerState = payload is JsonElement json && json.TryGetProperty("state", out var state) ? state.GetString() : null;
            var resultState = workerState switch
            {
                "succeeded" => CommandState.Succeeded,
                "unsupported" => CommandState.Unsupported,
                "timed_out" => CommandState.TimedOut,
                _ => CommandState.Failed
            };
            var error = payload is JsonElement detail && detail.TryGetProperty("error", out var errorValue) ? errorValue.GetString() : null;
            runtime.CompleteWorkerCommand(frame.CorrelationId, resultState, error ?? (resultState == CommandState.Succeeded ? null : "worker_command_failed"));
            if (_workerCompletions.TryRemove(frame.CorrelationId, out var completion)) completion.TrySetResult(resultState);
        }
    }

    private async Task<bool> DispatchAndAwaitWorkerOperationAsync(string operation, object payload)
    {
        var correlationId = Guid.NewGuid();
        var completion = new TaskCompletionSource<CommandState>(TaskCreationOptions.RunContinuationsAsynchronously);
        if (!_workerCompletions.TryAdd(correlationId, completion)) return false;
        try
        {
            await runtime.DispatchWorkerOperationAsync(correlationId, operation, payload).ConfigureAwait(false);
            var state = await completion.Task.WaitAsync(TimeSpan.FromSeconds(15)).ConfigureAwait(false);
            return state == CommandState.Succeeded;
        }
        catch (Exception exception) when (exception is IOException or InvalidOperationException or TimeoutException)
        {
            runtime.Publish("worker.preemption_failed", new { operation, reason = exception.GetType().Name });
            return false;
        }
        finally
        {
            _workerCompletions.TryRemove(correlationId, out _);
        }
    }

    private static object? TryReadJson(byte[] payload)
    {
        try { return JsonSerializer.Deserialize<JsonElement>(payload); }
        catch (JsonException) { return new { encoding = "base64", data = Convert.ToBase64String(payload) }; }
    }
}
