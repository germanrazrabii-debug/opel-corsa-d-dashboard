using System.Diagnostics;
using System.IO.Pipes;
using System.Runtime.InteropServices;
using System.Text.Json;
using Corsa.Audio.Contracts;

namespace Corsa.Audio.Service;

public sealed class BluetoothWorkerSupervisor : IAsyncDisposable
{
    private readonly SemaphoreSlim _gate = new(1, 1);
    private readonly string _workerPath;
    private Process? _worker;
    private WindowsJob? _job;
    private NamedPipeServerStream? _pipe;
    private WorkerPipeTransport? _transport;
    private Task? _receiveLoop;
    private Task? _heartbeatWatchdog;
    private CancellationTokenSource? _lifetime;
    private TaskCompletionSource _ready = new(TaskCreationOptions.RunContinuationsAsynchronously);
    private TaskCompletionSource _heartbeat = new(TaskCreationOptions.RunContinuationsAsynchronously);
    private DateTimeOffset _lastHeartbeatUtc;
    private int _heartbeatFaulted;
    private bool _intentionalStop;

    public BluetoothWorkerSupervisor(string workerPath)
    {
        ArgumentException.ThrowIfNullOrWhiteSpace(workerPath);
        _workerPath = workerPath;
    }

    public event EventHandler? UnexpectedWorkerExit;
    public event EventHandler<WorkerFrame>? WorkerFrameReceived;

    public int? WorkerProcessId => _worker is { HasExited: false } ? _worker.Id : null;
    public bool IsTransportConnected => _transport is not null;

    /// <summary>Enqueues a command only after the native worker has declared itself ready.</summary>
    public async Task SendCommandAsync(Guid correlationId, string name, object? payload, CancellationToken cancellationToken = default)
    {
        var transport = _transport ?? throw new InvalidOperationException("Bluetooth worker transport is unavailable.");
        var envelope = JsonSerializer.SerializeToUtf8Bytes(new { operation = name, payload });
        await transport.SendAsync((ushort)WorkerMessageType.Command, correlationId, envelope, cancellationToken).ConfigureAwait(false);
    }

    public async Task StartAsync(CancellationToken cancellationToken = default)
    {
        await _gate.WaitAsync(cancellationToken).ConfigureAwait(false);
        try
        {
            if (_worker is { HasExited: false }) return;
            if (!File.Exists(_workerPath)) throw new FileNotFoundException("Bluetooth worker executable was not found.", _workerPath);

            _intentionalStop = false;
            _ready = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
            _heartbeat = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
            _lifetime?.Cancel();
            _lifetime?.Dispose();
            _lifetime = new CancellationTokenSource();
            _lastHeartbeatUtc = DateTimeOffset.UtcNow;
            _heartbeatFaulted = 0;
            _job?.Dispose();
            _job = WindowsJob.CreateKillOnClose();
            var pipeName = $"CorsaAudioWorker-{Guid.NewGuid():N}";
            _pipe = WorkerPipeTransport.CreateServerPipe(pipeName);
            var startInfo = new ProcessStartInfo(_workerPath) { UseShellExecute = false };
            startInfo.WorkingDirectory = Path.Combine(Path.GetDirectoryName(_workerPath)!, "firmware");
            startInfo.ArgumentList.Add("--pipe");
            startInfo.ArgumentList.Add(pipeName);
            _worker = Process.Start(startInfo)
                ?? throw new InvalidOperationException("Bluetooth worker did not start.");
            _job.Assign(_worker);
            _worker.EnableRaisingEvents = true;
            _worker.Exited += (_, _) => { if (!_intentionalStop) UnexpectedWorkerExit?.Invoke(this, EventArgs.Empty); };
            await _pipe.WaitForConnectionAsync(cancellationToken).WaitAsync(TimeSpan.FromSeconds(20), cancellationToken).ConfigureAwait(false);
            _transport = new WorkerPipeTransport(_pipe);
            _pipe = null;
            _receiveLoop = ReceiveLoopAsync(_transport);
            await _ready.Task.WaitAsync(TimeSpan.FromSeconds(20), cancellationToken).ConfigureAwait(false);
            await _heartbeat.Task.WaitAsync(TimeSpan.FromSeconds(20), cancellationToken).ConfigureAwait(false);
            _heartbeatWatchdog = MonitorHeartbeatAsync(_lifetime.Token);
        }
        finally
        {
            _gate.Release();
        }
    }

    public async Task StopAsync(CancellationToken cancellationToken = default)
    {
        await _gate.WaitAsync(cancellationToken).ConfigureAwait(false);
        try
        {
            _intentionalStop = true;
            _lifetime?.Cancel();
            if (_transport is not null)
            {
                try { await _transport.SendAsync((ushort)WorkerMessageType.Shutdown, Guid.Empty, Array.Empty<byte>(), cancellationToken).ConfigureAwait(false); }
                catch (IOException) { }
                await _transport.DisposeAsync().ConfigureAwait(false);
                _transport = null;
            }
            _pipe?.Dispose();
            _pipe = null;
            _job?.Dispose();
            _job = null;
            if (_worker is not null)
            {
                await _worker.WaitForExitAsync(cancellationToken).ConfigureAwait(false);
                _worker.Dispose();
                _worker = null;
            }
        }
        finally
        {
            _gate.Release();
        }
    }

    public async ValueTask DisposeAsync()
    {
        await StopAsync().ConfigureAwait(false);
        _gate.Dispose();
    }

    private async Task ReceiveLoopAsync(WorkerPipeTransport transport)
    {
        try
        {
            while (true)
            {
                var batch = await transport.ReceiveAsync(CancellationToken.None).ConfigureAwait(false);
                foreach (var frame in batch.Frames)
                {
                    if (frame.MessageType == (ushort)WorkerMessageType.Ready) _ready.TrySetResult();
                    if (frame.MessageType == (ushort)WorkerMessageType.Heartbeat)
                    {
                        _lastHeartbeatUtc = DateTimeOffset.UtcNow;
                        _heartbeat.TrySetResult();
                    }
                    WorkerFrameReceived?.Invoke(this, frame);
                }
                if (batch.Errors.Count != 0) UnexpectedWorkerExit?.Invoke(this, EventArgs.Empty);
            }
        }
        catch (EndOfStreamException) { _ready.TrySetException(new EndOfStreamException("Worker pipe closed before readiness.")); if (!_intentionalStop) UnexpectedWorkerExit?.Invoke(this, EventArgs.Empty); }
        catch (ObjectDisposedException) { }
        catch (IOException exception) { _ready.TrySetException(exception); if (!_intentionalStop) UnexpectedWorkerExit?.Invoke(this, EventArgs.Empty); }
    }

    private async Task MonitorHeartbeatAsync(CancellationToken cancellationToken)
    {
        try
        {
            using var timer = new PeriodicTimer(TimeSpan.FromSeconds(5));
            while (await timer.WaitForNextTickAsync(cancellationToken).ConfigureAwait(false))
            {
                if (DateTimeOffset.UtcNow - _lastHeartbeatUtc <= TimeSpan.FromSeconds(20)) continue;
                if (Interlocked.Exchange(ref _heartbeatFaulted, 1) == 0) UnexpectedWorkerExit?.Invoke(this, EventArgs.Empty);
                return;
            }
        }
        catch (OperationCanceledException) { }
    }
}

internal sealed class WindowsJob : IDisposable
{
    private const uint JobObjectExtendedLimitInformationClass = 9;
    private const uint JobObjectLimitKillOnJobClose = 0x00002000;
    private IntPtr _handle;

    private WindowsJob(IntPtr handle) => _handle = handle;

    public static WindowsJob CreateKillOnClose()
    {
        if (!OperatingSystem.IsWindows()) throw new PlatformNotSupportedException("Windows Job Objects are required for the worker.");
        var handle = CreateJobObject(IntPtr.Zero, null);
        if (handle == IntPtr.Zero) throw new System.ComponentModel.Win32Exception(Marshal.GetLastWin32Error());
        var job = new WindowsJob(handle);
        try
        {
            var limits = new JobObjectExtendedLimitInformation();
            limits.BasicLimitInformation.LimitFlags = JobObjectLimitKillOnJobClose;
            var bytes = Marshal.SizeOf<JobObjectExtendedLimitInformation>();
            var memory = Marshal.AllocHGlobal(bytes);
            try
            {
                Marshal.StructureToPtr(limits, memory, false);
                if (!SetInformationJobObject(handle, JobObjectExtendedLimitInformationClass, memory, (uint)bytes))
                    throw new System.ComponentModel.Win32Exception(Marshal.GetLastWin32Error());
            }
            finally { Marshal.FreeHGlobal(memory); }
            return job;
        }
        catch { job.Dispose(); throw; }
    }

    public void Assign(Process process)
    {
        if (!AssignProcessToJobObject(_handle, process.Handle)) throw new System.ComponentModel.Win32Exception(Marshal.GetLastWin32Error());
    }

    public void Dispose()
    {
        if (_handle != IntPtr.Zero) { CloseHandle(_handle); _handle = IntPtr.Zero; }
    }

    [StructLayout(LayoutKind.Sequential)] private struct JobObjectBasicLimitInformation
    {
        public long PerProcessUserTimeLimit, PerJobUserTimeLimit;
        public uint LimitFlags;
        public UIntPtr MinimumWorkingSetSize, MaximumWorkingSetSize;
        public uint ActiveProcessLimit;
        public UIntPtr Affinity;
        public uint PriorityClass, SchedulingClass;
    }
    [StructLayout(LayoutKind.Sequential)] private struct IoCounters { public ulong ReadOperationCount, WriteOperationCount, OtherOperationCount, ReadTransferCount, WriteTransferCount, OtherTransferCount; }
    [StructLayout(LayoutKind.Sequential)] private struct JobObjectExtendedLimitInformation
    {
        public JobObjectBasicLimitInformation BasicLimitInformation;
        public IoCounters IoInfo;
        public UIntPtr ProcessMemoryLimit, JobMemoryLimit, PeakProcessMemoryUsed, PeakJobMemoryUsed;
    }
    [DllImport("kernel32.dll", SetLastError = true, CharSet = CharSet.Unicode)] private static extern IntPtr CreateJobObject(IntPtr attributes, string? name);
    [DllImport("kernel32.dll", SetLastError = true)] private static extern bool SetInformationJobObject(IntPtr job, uint infoClass, IntPtr info, uint length);
    [DllImport("kernel32.dll", SetLastError = true)] private static extern bool AssignProcessToJobObject(IntPtr job, IntPtr process);
    [DllImport("kernel32.dll", SetLastError = true)] private static extern bool CloseHandle(IntPtr handle);
}
