using System.IO.Pipes;
using Corsa.Audio.Contracts;

namespace Corsa.Audio.Service;

/// <summary>Single-stream, framed worker IPC transport with serialized writes and cancellable reads.</summary>
public sealed class WorkerPipeTransport(Stream stream) : IAsyncDisposable
{
    private readonly Stream _stream = stream ?? throw new ArgumentNullException(nameof(stream));
    private readonly WorkerFrameDecoder _decoder = new();
    private readonly SemaphoreSlim _writeLock = new(1, 1);
    private readonly byte[] _readBuffer = new byte[64 * 1024];

    public static NamedPipeServerStream CreateServerPipe(string pipeName) =>
        new(pipeName, PipeDirection.InOut, 1, PipeTransmissionMode.Byte, PipeOptions.Asynchronous);

    public static async Task<WorkerPipeTransport> ConnectAsync(string pipeName, CancellationToken cancellationToken)
    {
        var pipe = new NamedPipeClientStream(".", pipeName, PipeDirection.InOut, PipeOptions.Asynchronous);
        await pipe.ConnectAsync(cancellationToken).ConfigureAwait(false);
        return new WorkerPipeTransport(pipe);
    }

    public async Task SendAsync(ushort messageType, Guid correlationId, byte[] payload, CancellationToken cancellationToken)
    {
        var frame = WorkerFrameCodec.Encode(messageType, correlationId, payload);
        await _writeLock.WaitAsync(cancellationToken).ConfigureAwait(false);
        try
        {
            await _stream.WriteAsync(frame, cancellationToken).ConfigureAwait(false);
            await _stream.FlushAsync(cancellationToken).ConfigureAwait(false);
        }
        finally
        {
            _writeLock.Release();
        }
    }

    public async Task<WorkerDecodeBatch> ReceiveAsync(CancellationToken cancellationToken)
    {
        var read = await _stream.ReadAsync(_readBuffer, cancellationToken).ConfigureAwait(false);
        if (read == 0) throw new EndOfStreamException("Worker pipe closed.");
        return _decoder.Append(_readBuffer[..read]);
    }

    public async ValueTask DisposeAsync()
    {
        await _stream.DisposeAsync().ConfigureAwait(false);
        _writeLock.Dispose();
    }
}
