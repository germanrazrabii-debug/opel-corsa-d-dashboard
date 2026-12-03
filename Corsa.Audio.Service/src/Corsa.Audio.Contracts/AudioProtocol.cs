namespace Corsa.Audio.Contracts;

/// <summary>Stable public version identifiers shared by the service, CLI, and worker.</summary>
public static class AudioProtocol
{
    public static string ApiVersion => "v1";
    public static int WorkerProtocolVersion => 1;
}
