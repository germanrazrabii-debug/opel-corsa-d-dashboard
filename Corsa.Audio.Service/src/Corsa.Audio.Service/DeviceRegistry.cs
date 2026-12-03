using System.Text.Json;

namespace Corsa.Audio.Service;

public enum DeviceRole { Owner, Guest, Blocked }

public sealed record DeviceRecord(string BdAddr, DeviceRole Role, DateTimeOffset TrustedAtUtc, DateTimeOffset LastSeenUtc, string? DisplayName);

/// <summary>Thread-safe device history; guests age out after seven non-sliding days.</summary>
public sealed class DeviceRegistry
{
    private readonly object _gate = new();
    private readonly Dictionary<string, DeviceRecord> _devices = new(StringComparer.Ordinal);
    private readonly string? _path;
    private readonly string? _lastKnownGoodPath;

    public DeviceRegistry() : this(null) { }

    public DeviceRegistry(string? directory)
    {
        directory ??= Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.CommonApplicationData), "CorsaAudio", "config");
        if (!string.IsNullOrWhiteSpace(directory))
        {
            _path = Path.Combine(directory, "devices.json");
            _lastKnownGoodPath = _path + ".last-known-good";
        }
    }

    public DeviceRecord Trust(string bdAddr, DeviceRole role, DateTimeOffset nowUtc, string? displayName = null)
    {
        var key = BluetoothAddress.Normalize(bdAddr);
        lock (_gate)
        {
            if (_devices.TryGetValue(key, out var existing))
            {
                var updated = existing with { Role = role, LastSeenUtc = nowUtc, DisplayName = displayName ?? existing.DisplayName };
                _devices[key] = updated;
                return updated;
            }
            var created = new DeviceRecord(key, role, nowUtc, nowUtc, displayName);
            _devices.Add(key, created);
            return created;
        }
    }

    public DeviceRole ResolveRole(string bdAddr)
    {
        var key = BluetoothAddress.Normalize(bdAddr);
        lock (_gate) return _devices.TryGetValue(key, out var record) ? record.Role : DeviceRole.Guest;
    }

    public bool TryGet(string bdAddr, out DeviceRecord? record)
    {
        var key = BluetoothAddress.Normalize(bdAddr);
        lock (_gate) return _devices.TryGetValue(key, out record);
    }

    public IReadOnlyList<DeviceRecord> Snapshot()
    {
        lock (_gate) return _devices.Values.OrderBy(x => x.BdAddr, StringComparer.Ordinal).ToArray();
    }

    public int ExpireGuests(DateTimeOffset nowUtc)
    {
        lock (_gate)
        {
            var expired = _devices.Values.Where(x => x.Role == DeviceRole.Guest && nowUtc - x.TrustedAtUtc >= TimeSpan.FromDays(7)).Select(x => x.BdAddr).ToArray();
            foreach (var address in expired) _devices.Remove(address);
            return expired.Length;
        }
    }

    public async Task LoadAsync(CancellationToken cancellationToken = default)
    {
        if (_path is null) return;
        var json = await ReadFirstValidAsync(cancellationToken).ConfigureAwait(false);
        if (json is null) return;
        DeviceRecord[]? records;
        try { records = JsonSerializer.Deserialize<DeviceRecord[]>(json); }
        catch (JsonException) { return; }
        if (records is null) return;
        lock (_gate)
        {
            _devices.Clear();
            foreach (var record in records)
            {
                try
                {
                    var normalized = BluetoothAddress.Normalize(record.BdAddr);
                    _devices[normalized] = record with { BdAddr = normalized };
                }
                catch (ArgumentException) { }
            }
        }
    }

    public async Task SaveAsync(CancellationToken cancellationToken = default)
    {
        if (_path is null) return;
        DeviceRecord[] records;
        lock (_gate) records = _devices.Values.OrderBy(x => x.BdAddr, StringComparer.Ordinal).ToArray();
        Directory.CreateDirectory(Path.GetDirectoryName(_path)!);
        var temporary = _path + ".tmp";
        await File.WriteAllTextAsync(temporary, JsonSerializer.Serialize(records, new JsonSerializerOptions { WriteIndented = true }), cancellationToken).ConfigureAwait(false);
        if (File.Exists(_path)) File.Copy(_path, _lastKnownGoodPath!, true);
        File.Move(temporary, _path, true);
        File.Copy(_path, _lastKnownGoodPath!, true);
    }

    private async Task<string?> ReadFirstValidAsync(CancellationToken cancellationToken)
    {
        foreach (var candidate in new[] { _path, _lastKnownGoodPath })
        {
            if (candidate is null || !File.Exists(candidate)) continue;
            try
            {
                var text = await File.ReadAllTextAsync(candidate, cancellationToken).ConfigureAwait(false);
                JsonSerializer.Deserialize<DeviceRecord[]>(text);
                return text;
            }
            catch (JsonException) { }
            catch (IOException) { }
        }
        return null;
    }
}
