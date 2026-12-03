using System.Text.Json;

namespace Corsa.Audio.Service;

public sealed record LogRecord(DateTimeOffset TimestampUtc, string Level, string Component, string Event, Guid? CorrelationId, object? Properties);

/// <summary>JSONL logger retaining at most seven days and 500 MiB across this module's log files.</summary>
public sealed class JsonlLogStore
{
    public const int RetentionDays = 7;
    public const long RetentionBytes = 500L * 1024 * 1024;
    private readonly string _directory;
    private readonly SemaphoreSlim _gate = new(1, 1);

    public JsonlLogStore(string directory) => _directory = directory ?? throw new ArgumentNullException(nameof(directory));

    public async Task WriteAsync(LogRecord record, CancellationToken cancellationToken = default)
    {
        ArgumentNullException.ThrowIfNull(record);
        Directory.CreateDirectory(_directory);
        var path = Path.Combine(_directory, $"corsa-audio-{record.TimestampUtc:yyyyMMdd}.jsonl");
        var line = JsonSerializer.Serialize(record) + Environment.NewLine;
        await _gate.WaitAsync(cancellationToken).ConfigureAwait(false);
        try
        {
            await File.AppendAllTextAsync(path, line, cancellationToken).ConfigureAwait(false);
            Prune(record.TimestampUtc);
        }
        finally { _gate.Release(); }
    }

    public IReadOnlyList<string> ListFiles() => Directory.Exists(_directory)
        ? Directory.EnumerateFiles(_directory, "corsa-audio-*.jsonl").OrderBy(x => x, StringComparer.Ordinal).ToArray()
        : [];

    private void Prune(DateTimeOffset now)
    {
        var files = new DirectoryInfo(_directory).EnumerateFiles("corsa-audio-*.jsonl").OrderBy(x => x.LastWriteTimeUtc).ToList();
        foreach (var file in files.Where(x => now.UtcDateTime - x.LastWriteTimeUtc > TimeSpan.FromDays(RetentionDays)).ToArray())
        {
            try { file.Delete(); files.Remove(file); } catch (IOException) { }
        }
        long total = files.Sum(x => x.Length);
        foreach (var file in files)
        {
            if (total <= RetentionBytes) break;
            try { total -= file.Length; file.Delete(); } catch (IOException) { }
        }
    }
}
