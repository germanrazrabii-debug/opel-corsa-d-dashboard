namespace Corsa.Audio.Service;

public enum RecoveryIntent { None, Resume }
public enum RecoveryAction { ConnectA2dp, ConnectAvrcp, Play }

public sealed record RecoveryState(string? LastTrustedSourceBdAddr, RecoveryIntent Intent, bool WasPlayingBeforeCrash);

public static class RecoveryPlanner
{
    public static string WorkerOperation(RecoveryAction action) => action switch
    {
        RecoveryAction.ConnectA2dp => "a2dp/connect",
        RecoveryAction.ConnectAvrcp => "avrcp/connect",
        RecoveryAction.Play => "playback/play",
        _ => throw new ArgumentOutOfRangeException(nameof(action))
    };

    public static IReadOnlyList<RecoveryAction> Plan(RecoveryState state)
    {
        ArgumentNullException.ThrowIfNull(state);
        if (string.IsNullOrWhiteSpace(state.LastTrustedSourceBdAddr)) return [];

        var actions = new List<RecoveryAction> { RecoveryAction.ConnectA2dp, RecoveryAction.ConnectAvrcp };
        if (state.Intent == RecoveryIntent.Resume && state.WasPlayingBeforeCrash) actions.Add(RecoveryAction.Play);
        return actions;
    }

    public static RecoveryState ApplyPlaybackCommand(RecoveryState state, string command)
    {
        ArgumentNullException.ThrowIfNull(state);
        return command.ToLowerInvariant() switch
        {
            "play" => state with { Intent = RecoveryIntent.Resume, WasPlayingBeforeCrash = true },
            "pause" or "stop" => state with { Intent = RecoveryIntent.None, WasPlayingBeforeCrash = false },
            _ => state
        };
    }
}
