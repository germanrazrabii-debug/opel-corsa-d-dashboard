using System.Buffers.Binary;

namespace Corsa.Audio.Contracts;

/// <summary>Versioned, length-prefixed worker IPC envelope encoder.</summary>
public static class WorkerFrameCodec
{
    public const int MaximumPayloadBytes = 1_048_576;
    internal const int HeaderBytes = 24;
    internal const int CrcBytes = 4;

    public static byte[] Encode(ushort messageType, Guid correlationId, byte[] payload)
    {
        ArgumentNullException.ThrowIfNull(payload);
        if (payload.Length > MaximumPayloadBytes)
            throw new ArgumentOutOfRangeException(nameof(payload), $"Payload must not exceed {MaximumPayloadBytes} bytes.");

        var envelopeLength = HeaderBytes + payload.Length + CrcBytes;
        var result = new byte[sizeof(uint) + envelopeLength];
        var envelope = result.AsSpan(sizeof(uint));
        BinaryPrimitives.WriteUInt32LittleEndian(result, (uint)envelopeLength);
        BinaryPrimitives.WriteUInt16LittleEndian(envelope, (ushort)AudioProtocol.WorkerProtocolVersion);
        BinaryPrimitives.WriteUInt16LittleEndian(envelope[2..], messageType);
        correlationId.TryWriteBytes(envelope[4..20]);
        BinaryPrimitives.WriteUInt32LittleEndian(envelope[20..], (uint)payload.Length);
        payload.CopyTo(envelope[HeaderBytes..]);
        BinaryPrimitives.WriteUInt32LittleEndian(envelope[(HeaderBytes + payload.Length)..], Crc32.Compute(envelope[..(HeaderBytes + payload.Length)]));
        return result;
    }
}
