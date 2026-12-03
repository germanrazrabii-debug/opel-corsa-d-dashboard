using System.Net.WebSockets;
using System.Text;
using System.Text.Json;
using System.Text.Json.Serialization;
using Corsa.Audio.Service;

var builder = WebApplication.CreateBuilder(args);
builder.WebHost.UseUrls("http://0.0.0.0:1001");
builder.Services.ConfigureHttpJsonOptions(options => options.SerializerOptions.Converters.Add(new JsonStringEnumConverter()));
builder.Services.AddSingleton<AudioServiceRuntime>();
builder.Services.AddSingleton(_ => new JsonlLogStore(Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.CommonApplicationData), "CorsaAudio", "logs")));
builder.Services.AddSingleton<BluetoothWorkerHostedService>();
builder.Services.AddHostedService(static services => services.GetRequiredService<BluetoothWorkerHostedService>());
var app = builder.Build();
app.UseWebSockets();
var runtimeInstance = app.Services.GetRequiredService<AudioServiceRuntime>();
var logStore = app.Services.GetRequiredService<JsonlLogStore>();
runtimeInstance.SetEventLogger(item => logStore.WriteAsync(new LogRecord(item.TimestampUtc, "information", "runtime", item.Type, null, item.Payload)));
app.Lifetime.ApplicationStarted.Register(() => _ = runtimeInstance.InitializeAsync());

const string basePath = "/api/v1";
app.MapGet($"{basePath}/health", () => Results.Ok(new { status = "ready", apiVersion = "v1" }));
app.MapGet($"{basePath}/status", (AudioServiceRuntime runtime) => Results.Ok(new { state = "ready", epoch = runtime.Epoch, worker = runtime.WorkerState, media = runtime.MediaState, output = runtime.Configuration.OutputEndpointName }));
app.MapGet($"{basePath}/capabilities", (AudioServiceRuntime runtime) => Results.Ok(new { pairing = runtime.WorkerCapabilities.Pairing, discoverability = runtime.WorkerCapabilities.Discoverability, artwork = runtime.MediaState.Capabilities.Artwork, seek = runtime.MediaState.Capabilities.Seek, absoluteVolume = runtime.MediaState.Capabilities.AbsoluteVolume, rawHci = false, authentication = false }));
app.MapGet($"{basePath}/radio", (AudioServiceRuntime runtime) => Results.Ok(new { state = runtime.WorkerState is null ? "unavailable" : "ready", available = runtime.WorkerState is not null, adapter = "USB\\VID_2C4E&PID_0115\\000000000000" }));
app.MapGet($"{basePath}/discoverability", (AudioServiceRuntime runtime) => Results.Ok(new { state = runtime.WorkerCapabilities.Discoverability ? "available" : "unavailable", available = runtime.WorkerCapabilities.Discoverability, reason = runtime.WorkerCapabilities.Discoverability ? (string?)null : "worker_capability_not_reported" }));
app.MapGet($"{basePath}/pairing", (AudioServiceRuntime runtime) => Results.Ok(new { state = runtime.WorkerCapabilities.Pairing ? "available" : "unavailable", available = runtime.WorkerCapabilities.Pairing, reason = runtime.WorkerCapabilities.Pairing ? (string?)null : "worker_capability_not_reported" }));
app.MapGet($"{basePath}/devices", () => Results.Ok(new { state = "ready", devices = Array.Empty<object>() }));
app.MapGet($"{basePath}/policy", () => Results.Ok(new { state = "ready", activeSource = (string?)null, ownerConfigured = true, singleSource = true }));
app.MapGet($"{basePath}/recovery", (AudioServiceRuntime runtime) =>
{
    var recovery = runtime.RecoveryState;
    return Results.Ok(new { state = "armed", source = recovery.LastTrustedSourceBdAddr, intent = recovery.Intent.ToString().ToLowerInvariant(), recovery.WasPlayingBeforeCrash });
});
app.MapGet($"{basePath}/config", (AudioServiceRuntime runtime) => Results.Ok(new { state = "loaded", sourceVolume = runtime.Configuration.SourceVolume, outputVolume = runtime.Configuration.OutputVolume, artworkLimitBytes = MediaStateReducer.MaximumArtworkBytes }));
app.MapGet($"{basePath}/output", (AudioServiceRuntime runtime) => Results.Ok(new { state = "configured", endpoint = runtime.Configuration.OutputEndpointName, pinned = true }));
app.MapGet($"{basePath}/artwork", (AudioServiceRuntime runtime) => runtime.MediaState.Capabilities.Artwork
    ? Results.NotFound(new { error = "not_available" })
    : Results.NotFound(new { error = "unsupported", capability = false }));
app.MapGet($"{basePath}/diagnostics", (AudioServiceRuntime runtime) => Results.Ok(new { state = "available", format = "json", worker = runtime.WorkerState, media = runtime.MediaState, logFiles = logStore.ListFiles().Select(Path.GetFileName) }));
app.MapGet($"{basePath}/logs", () => Results.Ok(new { state = "available", format = "jsonl", retentionDays = JsonlLogStore.RetentionDays, retentionBytes = JsonlLogStore.RetentionBytes, files = logStore.ListFiles().Select(Path.GetFileName) }));
app.MapGet($"{basePath}/metadata", (AudioServiceRuntime runtime) => Results.Ok(runtime.MediaState));
app.MapGet($"{basePath}/volumes/source", (AudioServiceRuntime runtime) => Results.Ok(new { volume = runtime.MediaState.SourceVolume, domain = "avrcp" }));
app.MapGet($"{basePath}/volumes/output", (AudioServiceRuntime runtime) => Results.Ok(new { volume = runtime.MediaState.OutputVolume, domain = "portaudio" }));
app.MapGet($"{basePath}/commands/{{commandId:guid}}", (Guid commandId, AudioServiceRuntime runtime) => runtime.GetCommand(commandId) is { } command ? Results.Ok(command) : Results.NotFound());
app.MapGet($"{basePath}/{{**resource}}", (string resource) => Results.Ok(new { resource, state = "available", capability = false }));
app.MapPost($"{basePath}/{{**action}}", async (string action, bool? confirm, HttpRequest request, AudioServiceRuntime runtime) =>
{
    if (action.StartsWith("pairing", StringComparison.OrdinalIgnoreCase) && !runtime.WorkerCapabilities.Pairing)
        return Results.StatusCode(StatusCodes.Status503ServiceUnavailable);
    if (action.StartsWith("discoverability", StringComparison.OrdinalIgnoreCase) && !runtime.WorkerCapabilities.Discoverability)
        return Results.StatusCode(StatusCodes.Status503ServiceUnavailable);
    var destructive = action.Contains("reset", StringComparison.OrdinalIgnoreCase) || action.Contains("restart", StringComparison.OrdinalIgnoreCase) || action.Contains("forget", StringComparison.OrdinalIgnoreCase) || action.Contains("block", StringComparison.OrdinalIgnoreCase);
    if (destructive && confirm != true) return Results.BadRequest(new { error = "confirm_required", message = "Destructive action requires confirm=true." });
    JsonElement? payload = null;
    if (request.ContentLength is > 0)
    {
        using var document = await JsonDocument.ParseAsync(request.Body, cancellationToken: request.HttpContext.RequestAborted);
        payload = document.RootElement.Clone();
    }
    return Results.Accepted($"{basePath}/commands", runtime.AcceptCommand(action, payload));
});
app.Map($"{basePath}/events", async (HttpContext context, AudioServiceRuntime runtime) =>
{
    if (!context.WebSockets.IsWebSocketRequest) { context.Response.StatusCode = StatusCodes.Status400BadRequest; return; }
    using var socket = await context.WebSockets.AcceptWebSocketAsync();
    var subscription = runtime.Subscribe();
    try
    {
        runtime.Publish("snapshot", new { state = "ready" });
        await foreach (var item in subscription.Reader.ReadAllAsync(context.RequestAborted))
            await socket.SendAsync(Encoding.UTF8.GetBytes(JsonSerializer.Serialize(item)), WebSocketMessageType.Text, true, context.RequestAborted);
    }
    catch (OperationCanceledException) { }
    finally { runtime.Unsubscribe(subscription.Id); }
});

if (args.Contains("--service", StringComparer.OrdinalIgnoreCase) && WindowsServiceBridge.TryRun(app))
    return;

await app.RunAsync();
