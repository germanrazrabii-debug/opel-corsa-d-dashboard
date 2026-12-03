namespace Corsa.Audio.Contracts;

public sealed record WorkerFrame(int Version, ushort MessageType, Guid CorrelationId, byte[] Payload);

public sealed record WorkerProtocolError(string Code, string Detail);

public sealed record WorkerDecodeBatch(IReadOnlyList<WorkerFrame> Frames, IReadOnlyList<WorkerProtocolError> Errors);
