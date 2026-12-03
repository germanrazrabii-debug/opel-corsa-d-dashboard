namespace Corsa.Audio.Contracts;

/// <summary>Names of binaries exposed by the supported installation contract.</summary>
public static class ProductIdentity
{
    public static string ServiceName => "CorsaAudioService";
    public static string ServiceExecutable => "CorsaAudioService.exe";
    public static string WorkerExecutable => "Corsa.Audio.Bluetooth.exe";
    public static string CliExecutable => "Corsa.Audio.Cli.exe";
}
