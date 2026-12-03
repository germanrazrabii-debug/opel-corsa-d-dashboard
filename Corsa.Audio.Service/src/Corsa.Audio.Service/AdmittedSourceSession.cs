namespace Corsa.Audio.Service;

/// <summary>One media source that has actually completed A2DP admission.</summary>
public sealed record AdmittedSourceSession(string BdAddr, DeviceRole Role, long Generation);

/// <summary>A permitted candidate that is not active until an addressed A2DP event arrives.</summary>
public sealed record SourceReservation(PolicyDecision Decision, string BdAddr, DeviceRole Role, string? PreemptedSourceBdAddr);
