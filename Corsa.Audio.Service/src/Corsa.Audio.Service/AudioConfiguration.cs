namespace Corsa.Audio.Service;

public sealed record AudioConfiguration(
    int Port = 1001,
    string AdapterInstanceId = "USB\\VID_2C4E&PID_0115\\000000000000",
    string OutputEndpointName = "Динамики (Realtek High Definition Audio)",
    int SourceVolume = 100,
    int OutputVolume = 100,
    int ArtworkCacheBytes = 5 * 1024 * 1024,
    int LogRetentionDays = 7,
    long LogRetentionBytes = 500L * 1024 * 1024,
    IReadOnlyList<string>? OwnerBdAddrs = null,
    string? RecoveryBdAddr = null,
    RecoveryIntent RecoveryIntent = RecoveryIntent.None,
    bool WasPlayingBeforeCrash = false);
