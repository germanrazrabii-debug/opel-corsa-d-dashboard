using System.Text.Json;

namespace Corsa.Audio.Service;

/// <summary>Validated JSON configuration with atomic replace and retained last-known-good copy.</summary>
public sealed class AudioConfigurationStore
{
    private static readonly JsonSerializerOptions JsonOptions = new() { WriteIndented = true, PropertyNamingPolicy = JsonNamingPolicy.CamelCase };
    private readonly string _configurationPath;
    private readonly string _lastKnownGoodPath;

    public AudioConfigurationStore(string directory)
    {
        ArgumentException.ThrowIfNullOrWhiteSpace(directory);
        _configurationPath = Path.Combine(directory, "corsa-audio.json");
        _lastKnownGoodPath = Path.Combine(directory, "corsa-audio.last-known-good.json");
    }

    public async Task<AudioConfiguration> LoadAsync(CancellationToken cancellationToken = default)
    {
        var loaded = await TryLoadAsync(_configurationPath, cancellationToken).ConfigureAwait(false)
            ?? await TryLoadAsync(_lastKnownGoodPath, cancellationToken).ConfigureAwait(false);
        return loaded ?? new AudioConfiguration();
    }

    public async Task SaveAsync(AudioConfiguration configuration, CancellationToken cancellationToken = default)
    {
        ArgumentNullException.ThrowIfNull(configuration);
        Validate(configuration);
        Directory.CreateDirectory(Path.GetDirectoryName(_configurationPath)!);
        var temporaryPath = _configurationPath + ".tmp";
        var json = JsonSerializer.Serialize(configuration, JsonOptions);
        await File.WriteAllTextAsync(temporaryPath, json, cancellationToken).ConfigureAwait(false);

        if (File.Exists(_configurationPath)) File.Copy(_configurationPath, _lastKnownGoodPath, true);
        File.Move(temporaryPath, _configurationPath, true);
        File.Copy(_configurationPath, _lastKnownGoodPath, true);
    }

    private static void Validate(AudioConfiguration value)
    {
        if (value.Port != 1001) throw new ArgumentOutOfRangeException(nameof(value), "Corsa Audio API is fixed to port 1001.");
        if (value.SourceVolume is < 0 or > 100 || value.OutputVolume is < 0 or > 100) throw new ArgumentOutOfRangeException(nameof(value), "Volumes must be in the 0-100 range.");
        if (value.ArtworkCacheBytes is < 0 or > 5 * 1024 * 1024) throw new ArgumentOutOfRangeException(nameof(value), "Artwork cache must not exceed 5 MiB.");
        if (value.LogRetentionDays != 7 || value.LogRetentionBytes != 500L * 1024 * 1024) throw new ArgumentOutOfRangeException(nameof(value), "Log retention is fixed by policy.");
        if (string.IsNullOrWhiteSpace(value.AdapterInstanceId) || string.IsNullOrWhiteSpace(value.OutputEndpointName)) throw new ArgumentException("Adapter and output selectors are required.", nameof(value));
    }

    private static async Task<AudioConfiguration?> TryLoadAsync(string path, CancellationToken cancellationToken)
    {
        if (!File.Exists(path)) return null;
        try
        {
            var configuration = JsonSerializer.Deserialize<AudioConfiguration>(await File.ReadAllTextAsync(path, cancellationToken).ConfigureAwait(false), JsonOptions);
            if (configuration is null) return null;
            Validate(configuration);
            return configuration;
        }
        catch (JsonException) { return null; }
        catch (ArgumentException) { return null; }
    }
}
