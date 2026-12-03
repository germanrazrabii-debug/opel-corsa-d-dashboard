namespace Corsa.Audio.Contracts;

/// <summary>Stable message kinds shared by the service and the native BTstack worker.</summary>
public enum WorkerMessageType : ushort
{
    Ready = 1,
    State = 2,
    Media = 3,
    Command = 4,
    CommandResult = 5,
    Error = 6,
    Shutdown = 7,
    Heartbeat = 8,
    Pairing = 9
}
