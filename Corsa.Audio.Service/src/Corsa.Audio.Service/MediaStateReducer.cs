namespace Corsa.Audio.Service;

public sealed record MediaCapabilities(bool Metadata, bool Artwork, bool Seek, bool AbsoluteVolume);
public sealed record MediaSnapshot(
    string? Title, string? Artist, string? Album, string? Genre, int? TrackNumber, int? TrackCount,
    TimeSpan? Duration, TimeSpan? Position, string? PlaybackState, int? SourceVolume, int OutputVolume,
    string? ArtworkId, MediaCapabilities Capabilities);
public sealed record MediaUpdate(
    string? Title = null, string? Artist = null, string? Album = null, string? Genre = null,
    int? TrackNumber = null, int? TrackCount = null, TimeSpan? Duration = null, TimeSpan? Position = null,
    string? PlaybackState = null, int? SourceVolume = null, int? OutputVolume = null,
    byte[]? Artwork = null, bool? ArtworkSupported = null, bool? SeekSupported = null, bool? AbsoluteVolumeSupported = null);

public static class MediaStateReducer
{
    public const int MaximumArtworkBytes = 5 * 1024 * 1024;

    public static MediaSnapshot Initial { get; } = new(null, null, null, null, null, null, null, null, null, null, 100, null,
        new MediaCapabilities(false, false, false, false));

    public static MediaSnapshot Apply(MediaSnapshot current, MediaUpdate update)
    {
        ArgumentNullException.ThrowIfNull(current);
        ArgumentNullException.ThrowIfNull(update);
        if (update.SourceVolume is < 0 or > 100 || update.OutputVolume is < 0 or > 100) throw new ArgumentOutOfRangeException(nameof(update));
        if (update.Artwork is { Length: > MaximumArtworkBytes }) throw new ArgumentOutOfRangeException(nameof(update), "Artwork exceeds 5 MiB.");
        var trackChanged = update.Title is not null && update.Title != current.Title;
        var capabilities = current.Capabilities with
        {
            Metadata = current.Capabilities.Metadata || update.Title is not null || update.Artist is not null || update.Album is not null,
            Artwork = update.ArtworkSupported ?? current.Capabilities.Artwork,
            Seek = update.SeekSupported ?? current.Capabilities.Seek,
            AbsoluteVolume = update.AbsoluteVolumeSupported ?? current.Capabilities.AbsoluteVolume
        };
        return new MediaSnapshot(
            update.Title ?? current.Title, update.Artist ?? current.Artist, update.Album ?? current.Album, update.Genre ?? current.Genre,
            update.TrackNumber ?? current.TrackNumber, update.TrackCount ?? current.TrackCount, update.Duration ?? current.Duration,
            trackChanged ? TimeSpan.Zero : update.Position ?? current.Position, update.PlaybackState ?? current.PlaybackState,
            update.SourceVolume ?? current.SourceVolume, update.OutputVolume ?? current.OutputVolume,
            update.Artwork is null ? current.ArtworkId : Convert.ToHexString(System.Security.Cryptography.SHA256.HashData(update.Artwork)), capabilities);
    }
}
