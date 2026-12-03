using System.Buffers.Binary;
using System.Runtime.InteropServices;

namespace Corsa.Audio.Contracts;

/// <summary>Incrementally decodes worker frames and isolates malformed messages.</summary>
public sealed class WorkerFrameDecoder
{
    private readonly List<byte> _buffer = [];

    public WorkerDecodeBatch Append(byte[] bytes)
    {
        ArgumentNullException.ThrowIfNull(bytes);
        _buffer.AddRange(bytes);
        var frames = new List<WorkerFrame>();
        var errors = new List<WorkerProtocolError>();

        while (TryTakeNext(frames, errors)) { }
        return new WorkerDecodeBatch(frames, errors);
    }

    private bool TryTakeNext(List<WorkerFrame> frames, List<WorkerProtocolError> errors)
    {
        if (_buffer.Count < sizeof(uint)) return false;

        var frameLength = BinaryPrimitives.ReadUInt32LittleEndian(CollectionsMarshal.AsSpan(_buffer));
        var minimumLength = WorkerFrameCodec.HeaderBytes + WorkerFrameCodec.CrcBytes;
        var maximumLength = WorkerFrameCodec.MaximumPayloadBytes + minimumLength;
        if (frameLength < minimumLength || frameLength > maximumLength)
        {
            errors.Add(new WorkerProtocolError("invalid_frame_length", $"Frame length {frameLength} is outside bounds."));
            _buffer.RemoveAt(0);
            return true;
        }

        var totalLength = checked((int)frameLength + sizeof(uint));
        if (_buffer.Count < totalLength) return false;

        var envelope = _buffer.GetRange(sizeof(uint), (int)frameLength).ToArray();
        _buffer.RemoveRange(0, totalLength);
        var contentLength = envelope.Length - WorkerFrameCodec.CrcBytes;
        var expectedCrc = BinaryPrimitives.ReadUInt32LittleEndian(envelope.AsSpan(contentLength));
        if (Crc32.Compute(envelope.AsSpan(0, contentLength)) != expectedCrc)
        {
            errors.Add(new WorkerProtocolError("crc_mismatch", "Frame checksum did not match."));
            return true;
        }

        var version = BinaryPrimitives.ReadUInt16LittleEndian(envelope);
        var type = BinaryPrimitives.ReadUInt16LittleEndian(envelope.AsSpan(2));
        var payloadLength = BinaryPrimitives.ReadUInt32LittleEndian(envelope.AsSpan(20));
        if (payloadLength != contentLength - WorkerFrameCodec.HeaderBytes)
        {
            errors.Add(new WorkerProtocolError("payload_length_mismatch", "Declared payload length did not match the envelope."));
            return true;
        }
        if (version != AudioProtocol.WorkerProtocolVersion)
        {
            errors.Add(new WorkerProtocolError("unsupported_protocol_version", $"Protocol version {version} is not supported."));
            return true;
        }
        if (type is 0 or > 9)
        {
            errors.Add(new WorkerProtocolError("unknown_message_type", $"Message type {type} is not recognized."));
            return true;
        }

        var correlationId = new Guid(envelope.AsSpan(4, 16));
        frames.Add(new WorkerFrame(version, type, correlationId, envelope.AsSpan(WorkerFrameCodec.HeaderBytes, (int)payloadLength).ToArray()));
        return true;
    }
}
