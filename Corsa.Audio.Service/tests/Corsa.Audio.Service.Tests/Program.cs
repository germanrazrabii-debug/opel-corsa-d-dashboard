using System.Reflection;
using System.Diagnostics;
using System.Collections;
using System.Net;
using System.Net.Http;
using System.Net.WebSockets;
using System.Text;
using System.Text.Json;
using System.Threading.Channels;
using Corsa.Audio.Service;
using Corsa.Audio.Contracts;

var failures = new List<string>();

void Expect(bool condition, string message)
{
    if (!condition) failures.Add(message);
}

var contractsAssembly = Assembly.Load("Corsa.Audio.Contracts");
var protocolType = contractsAssembly.GetType("Corsa.Audio.Contracts.AudioProtocol");
Expect(protocolType is not null, "AudioProtocol must be part of the public contracts assembly.");
Expect(protocolType?.GetProperty("ApiVersion", BindingFlags.Public | BindingFlags.Static)?.GetValue(null)?.ToString() == "v1",
    "Public API version must be v1.");
Expect(protocolType?.GetProperty("WorkerProtocolVersion", BindingFlags.Public | BindingFlags.Static)?.GetValue(null) is int workerVersion && workerVersion == 1,
    "Worker protocol version must be 1.");
var workerMessageType = contractsAssembly.GetType("Corsa.Audio.Contracts.WorkerMessageType");
Expect(workerMessageType is not null && Convert.ToUInt16(Enum.Parse(workerMessageType!, "Ready")) == 1 && Convert.ToUInt16(Enum.Parse(workerMessageType!, "Command")) == 4,
    "Worker message kinds must retain stable ready and command identifiers.");

var identityType = contractsAssembly.GetType("Corsa.Audio.Contracts.ProductIdentity");
Expect(identityType is not null, "ProductIdentity must be part of the public contracts assembly.");
Expect(identityType?.GetProperty("ServiceExecutable", BindingFlags.Public | BindingFlags.Static)?.GetValue(null)?.ToString() == "CorsaAudioService.exe",
    "Service executable must be CorsaAudioService.exe.");
Expect(identityType?.GetProperty("WorkerExecutable", BindingFlags.Public | BindingFlags.Static)?.GetValue(null)?.ToString() == "Corsa.Audio.Bluetooth.exe",
    "Worker executable must be Corsa.Audio.Bluetooth.exe.");
Expect(identityType?.GetProperty("CliExecutable", BindingFlags.Public | BindingFlags.Static)?.GetValue(null)?.ToString() == "Corsa.Audio.Cli.exe",
    "CLI executable must be Corsa.Audio.Cli.exe.");
Expect(identityType?.GetProperty("ServiceName", BindingFlags.Public | BindingFlags.Static)?.GetValue(null)?.ToString() == "CorsaAudioService",
    "SCM service name must be CorsaAudioService.");

Process StartWithMsvc(string command)
{
    const string devCmd = @"C:\Program Files\Microsoft Visual Studio\18\Community\Common7\Tools\VsDevCmd.bat";
    var startInfo = new ProcessStartInfo("cmd.exe",
        $"/d /c \"\"{devCmd}\" -arch=x64 -host_arch=x64 && {command}\"")
    {
        UseShellExecute = false
    };
    return Process.Start(startInfo)!;
}

var nativeSource = Path.GetFullPath("Corsa.Audio.Service/native/Corsa.Audio.Bluetooth");
var reproducibleBtstackPatch = Path.GetFullPath("Corsa.Audio.Service/native/third_party/btstack/patches/0001-corsa-mercusys-worker.patch");
Expect(File.Exists(reproducibleBtstackPatch), "A clean-base BTstack patch series must be retained with the service.");
if (File.Exists(reproducibleBtstackPatch))
{
    var patchText = File.ReadAllText(reproducibleBtstackPatch);
    Expect(patchText.Contains("corsa_worker_bridge_init", StringComparison.Ordinal) && patchText.Contains("corsa_worker_command_handler", StringComparison.Ordinal),
        "The reproducible BTstack patch must contain both bridge and command-dispatch integration.");
    Expect(patchText.Contains("corsa_emit_text_media", StringComparison.Ordinal) && patchText.Contains("CORSA_WORKER_HEARTBEAT", StringComparison.Ordinal),
        "The reproducible BTstack patch must retain metadata and heartbeat emission.");
    Expect(patchText.Contains("pairing/decision", StringComparison.Ordinal) && patchText.Contains("pairing_timeout", StringComparison.Ordinal),
        "The reproducible BTstack patch must retain correlated pairing decision and reject-timeout paths.");
    Expect(patchText.Contains("volumes/output", StringComparison.Ordinal) && patchText.Contains("portaudio_volume_updated", StringComparison.Ordinal),
        "The reproducible BTstack patch must apply output volume through the selected PortAudio sink.");
}
var nativeBuild = Path.GetFullPath("Corsa.Audio.Service/native/build-contract-test-msvc");
var cmake = StartWithMsvc($"cmake -G \"NMake Makefiles\" -S \"{nativeSource}\" -B \"{nativeBuild}\"");
cmake!.WaitForExit();
Expect(cmake.ExitCode == 0, "Native worker project must configure with CMake.");

if (cmake.ExitCode == 0)
{
    var nativeBuildRun = StartWithMsvc($"cmake --build \"{nativeBuild}\" --config Release");
    nativeBuildRun!.WaitForExit();
    Expect(nativeBuildRun.ExitCode == 0, "Native worker target must build.");
    Expect(Directory.EnumerateFiles(nativeBuild, "Corsa.Audio.Bluetooth.exe", SearchOption.AllDirectories).Any(),
        "Native worker build must produce Corsa.Audio.Bluetooth.exe.");
    var nativeExecutable = Directory.EnumerateFiles(nativeBuild, "Corsa.Audio.Bluetooth.exe", SearchOption.AllDirectories).Single();
    var nativeSelfTest = Process.Start(new ProcessStartInfo(nativeExecutable, "--self-test")
    {
        UseShellExecute = false,
        RedirectStandardOutput = true
    })!;
    var nativeSelfTestOutput = nativeSelfTest.StandardOutput.ReadToEnd();
    nativeSelfTest.WaitForExit();
    Expect(nativeSelfTest.ExitCode == 0 && nativeSelfTestOutput.Contains("PASS: worker frame codec", StringComparison.Ordinal),
        "Native worker must pass its real framed-IPC self-test.");
}

Process StartDotnet(string arguments) => Process.Start(new ProcessStartInfo("dotnet", arguments)
{
    UseShellExecute = false
})!;

var serviceProject = Path.GetFullPath("Corsa.Audio.Service/src/Corsa.Audio.Service/Corsa.Audio.Service.csproj");
var installScript = File.ReadAllText(Path.GetFullPath("Corsa.Audio.Service/installer/install.ps1"));
Expect(installScript.Contains("--service", StringComparison.Ordinal), "Installer must register the executable in SCM service mode.");
Expect(installScript.Contains("ProgramData", StringComparison.Ordinal), "Installer must create the ProgramData state root.");
var nativeBuildScript = File.ReadAllText(Path.GetFullPath("Corsa.Audio.Service/installer/build-btstack.ps1"));
Expect(nativeBuildScript.Contains("btstack-build-$sourceIdentity", StringComparison.Ordinal),
    "BTstack builds from different clean source roots must not reuse an incompatible CMake cache.");
Expect(nativeBuildScript.Contains("d69ae66d090e7a41839d2be3042da318feec6fc4", StringComparison.Ordinal), "Native build must pin the verified BTstack commit.");
Expect(nativeBuildScript.Contains("1D7A9597349AD89344FA16C1913D3E39E9A12E966E417CA16871BC79BBE59EDB", StringComparison.Ordinal), "Native build must verify the tested RTL8761BU firmware hash.");
var fullBuildScript = File.ReadAllText(Path.GetFullPath("Corsa.Audio.Service/installer/build.ps1"));
Expect(fullBuildScript.Contains("build-btstack.ps1", StringComparison.Ordinal) && fullBuildScript.Contains("Corsa.Audio.Bluetooth.exe", StringComparison.Ordinal),
    "The standard build must package the verified BTstack audio worker, not only the IPC harness.");
var packageScript = File.ReadAllText(Path.GetFullPath("Corsa.Audio.Service/installer/package.ps1"));
Expect(packageScript.Contains("Corsa.Audio.Bluetooth.exe", StringComparison.Ordinal) && packageScript.Contains("dotnet publish", StringComparison.Ordinal),
    "Packaging must place the actual BTstack worker beside the published service executable.");
var serviceBuild = StartDotnet($"build \"{serviceProject}\" -c Release");
serviceBuild.WaitForExit();
Expect(serviceBuild.ExitCode == 0, "Windows service project must build.");
Expect(File.Exists(Path.Combine(Path.GetDirectoryName(serviceProject)!, "bin", "Release", "net8.0", "CorsaAudioService.exe")),
    "Service build must produce CorsaAudioService.exe.");

var serviceExecutable = Path.Combine(Path.GetDirectoryName(serviceProject)!, "bin", "Release", "net8.0", "CorsaAudioService.exe");
Process? apiProcess = null;
try
{
    apiProcess = Process.Start(new ProcessStartInfo(serviceExecutable) { UseShellExecute = false });
    using var http = new HttpClient { Timeout = TimeSpan.FromSeconds(2) };
    HttpResponseMessage? health = null;
    for (var attempt = 0; attempt < 20 && health is null; attempt++)
    {
        try { health = await http.GetAsync("http://127.0.0.1:1001/api/v1/health"); }
        catch (HttpRequestException) { await Task.Delay(100); }
    }
    Expect(health?.StatusCode == HttpStatusCode.OK, "Kestrel must expose GET /api/v1/health on port 1001.");
    var accepted = await http.PostAsync("http://127.0.0.1:1001/api/v1/playback/play", null);
    Expect(accepted.StatusCode == HttpStatusCode.Accepted, "Playback commands must be accepted asynchronously.");
    var acceptedJson = JsonDocument.Parse(await accepted.Content.ReadAsStringAsync());
    var commandIdText = acceptedJson.RootElement.GetProperty("commandId").GetString();
    Expect(Guid.TryParse(commandIdText, out _), "Accepted command must include a valid commandId.");
    if (Guid.TryParse(commandIdText, out var commandId))
    {
        HttpResponseMessage? terminal = null;
        for (var attempt = 0; attempt < 10; attempt++)
        {
            terminal = await http.GetAsync($"http://127.0.0.1:1001/api/v1/commands/{commandId}");
            if ((int)terminal.StatusCode == 200 && (await terminal.Content.ReadAsStringAsync()).Contains("Failed", StringComparison.Ordinal)) break;
            await Task.Delay(50);
        }
        Expect(terminal?.StatusCode == HttpStatusCode.OK, "Command result lookup must return a terminal result.");
        Expect((await terminal!.Content.ReadAsStringAsync()).Contains("Failed", StringComparison.Ordinal) && (await terminal.Content.ReadAsStringAsync()).Contains("worker_unavailable", StringComparison.Ordinal),
            "Without a packaged worker, accepted playback must terminally report worker_unavailable rather than claim success.");
    }
    var guard = await http.PostAsync("http://127.0.0.1:1001/api/v1/adapter/reset", null);
    Expect(guard.StatusCode == HttpStatusCode.BadRequest, "Destructive API calls must require confirm=true.");
    foreach (var resource in new[] { "radio", "discoverability", "pairing", "devices", "policy", "recovery", "config", "output" })
    {
        var response = await http.GetAsync($"http://127.0.0.1:1001/api/v1/{resource}");
        Expect(response.StatusCode == HttpStatusCode.OK, $"GET /api/v1/{resource} must expose a resource snapshot.");
        var body = await response.Content.ReadAsStringAsync();
        Expect(body.Contains("state", StringComparison.OrdinalIgnoreCase), $"GET /api/v1/{resource} must include a state field.");
    }
    using (var ws = new ClientWebSocket())
    {
        await ws.ConnectAsync(new Uri("ws://127.0.0.1:1001/api/v1/events"), CancellationToken.None);
        var buffer = new byte[8192];
        var first = await ws.ReceiveAsync(buffer, CancellationToken.None);
        var firstText = Encoding.UTF8.GetString(buffer, 0, first.Count);
        Expect(first.MessageType == WebSocketMessageType.Text && firstText.Contains("snapshot", StringComparison.Ordinal),
            "WebSocket must send one initial snapshot event.");
        ws.Abort();
    }
}
finally
{
    if (apiProcess is { HasExited: false }) { apiProcess.Kill(true); await apiProcess.WaitForExitAsync(); }
}

var cliProject = Path.GetFullPath("Corsa.Audio.Service/src/Corsa.Audio.Cli/Corsa.Audio.Cli.csproj");
var cliBuild = StartDotnet($"build \"{cliProject}\" -c Release");
cliBuild.WaitForExit();
Expect(cliBuild.ExitCode == 0, "CLI project must build.");
Expect(File.Exists(Path.Combine(Path.GetDirectoryName(cliProject)!, "bin", "Release", "net8.0", "Corsa.Audio.Cli.exe")),
    "CLI build must produce Corsa.Audio.Cli.exe.");

IReadOnlyList<object> ReadItems(object? batch, string name) =>
    ((IEnumerable?)batch?.GetType().GetProperty(name)?.GetValue(batch))?.Cast<object>().ToArray() ?? [];

var codecType = contractsAssembly.GetType("Corsa.Audio.Contracts.WorkerFrameCodec");
var decoderType = contractsAssembly.GetType("Corsa.Audio.Contracts.WorkerFrameDecoder");
Expect(codecType is not null && decoderType is not null, "Worker frame codec and incremental decoder must be public contracts.");
var encode = codecType?.GetMethod("Encode", BindingFlags.Public | BindingFlags.Static);
var append = decoderType?.GetMethod("Append", BindingFlags.Public | BindingFlags.Instance);
var correlationId = Guid.Parse("8d4cb80f-55dd-4f24-b902-fc7a9fc0a0d1");
var payload = new byte[] { 0x01, 0x02, 0x03 };
var encoded = encode?.Invoke(null, [(ushort)1, correlationId, payload]) as byte[];
Expect(encoded is { Length: > 0 }, "Worker encoder must produce a frame.");

if (encoded is not null && decoderType is not null && append is not null)
{
    var decoder = Activator.CreateInstance(decoderType)!;
    var fragmentedFirst = append.Invoke(decoder, [encoded[..3]]);
    Expect(ReadItems(fragmentedFirst, "Frames").Count == 0, "A fragmented frame must not be emitted early.");
    var fragmentedLast = append.Invoke(decoder, [encoded[3..]]);
    var frames = ReadItems(fragmentedLast, "Frames");
    Expect(frames.Count == 1, "The final fragment must emit exactly one frame.");
    if (frames.Count == 1)
    {
        Expect((ushort)frames[0].GetType().GetProperty("MessageType")!.GetValue(frames[0])! == 1, "Decoded frame type must round-trip.");
        Expect((Guid)frames[0].GetType().GetProperty("CorrelationId")!.GetValue(frames[0])! == correlationId, "Decoded correlation ID must round-trip.");
        Expect(((byte[])frames[0].GetType().GetProperty("Payload")!.GetValue(frames[0])!).SequenceEqual(payload), "Decoded payload must round-trip.");
    }

    var concatenated = encoded.Concat(encoded).ToArray();
    var twoFrames = ReadItems(append.Invoke(decoder, [concatenated]), "Frames");
    Expect(twoFrames.Count == 2, "Concatenated frames must be emitted in one append.");

    var crcDamaged = encoded.ToArray();
    crcDamaged[^1] ^= 0x80;
    var recovered = append.Invoke(decoder, [crcDamaged.Concat(encoded).ToArray()]);
    Expect(ReadItems(recovered, "Errors").Any(x => x.GetType().GetProperty("Code")?.GetValue(x)?.ToString() == "crc_mismatch"),
        "A CRC failure must be reported.");
    Expect(ReadItems(recovered, "Frames").Count == 1, "Decoder must resynchronize after a bad frame.");

    var unknown = encode!.Invoke(null, [(ushort)65535, correlationId, payload]) as byte[];
    var unknownResult = append.Invoke(decoder, [unknown!]);
    Expect(ReadItems(unknownResult, "Errors").Any(x => x.GetType().GetProperty("Code")?.GetValue(x)?.ToString() == "unknown_message_type"),
        "Unknown worker message type must be rejected safely.");
}

try
{
    encode?.Invoke(null, [(ushort)1, correlationId, new byte[1_048_577]]);
    failures.Add("Worker encoder must reject payloads over 1 MiB.");
}
catch (TargetInvocationException exception) when (exception.InnerException is ArgumentOutOfRangeException)
{
}

var serviceAssembly = Assembly.Load("CorsaAudioService");
var pipeType = serviceAssembly.GetType("Corsa.Audio.Service.WorkerPipeTransport");
Expect(pipeType is not null, "Service must expose the bounded named-pipe worker transport.");
Expect(pipeType?.GetMethod("SendAsync", BindingFlags.Public | BindingFlags.Instance) is not null,
    "Named-pipe worker transport must send framed messages asynchronously.");
Expect(pipeType?.GetMethod("ReceiveAsync", BindingFlags.Public | BindingFlags.Instance) is not null,
    "Named-pipe worker transport must receive framed messages asynchronously.");

var configurationStoreType = serviceAssembly.GetType("Corsa.Audio.Service.AudioConfigurationStore");
Expect(configurationStoreType is not null, "Service must expose an atomic audio configuration store.");
Expect(configurationStoreType?.GetMethod("LoadAsync", BindingFlags.Public | BindingFlags.Instance) is not null,
    "Configuration store must load validated state.");
Expect(configurationStoreType?.GetMethod("SaveAsync", BindingFlags.Public | BindingFlags.Instance) is not null,
    "Configuration store must atomically save validated state.");

var addressType = serviceAssembly.GetType("Corsa.Audio.Service.BluetoothAddress");
var registryType = serviceAssembly.GetType("Corsa.Audio.Service.DeviceRegistry");
var policyType = serviceAssembly.GetType("Corsa.Audio.Service.SourcePolicy");
Expect(addressType is not null && registryType is not null && policyType is not null,
    "Service must expose address-normalized registry and single-source policy.");
Expect(addressType?.GetMethod("Normalize", BindingFlags.Public | BindingFlags.Static) is not null,
    "BD_ADDR normalization must be public and deterministic.");
Expect(registryType?.GetMethod("ExpireGuests", BindingFlags.Public | BindingFlags.Instance) is not null,
    "Device registry must expire guest history after seven days.");
Expect(registryType?.GetMethod("LoadAsync", BindingFlags.Public | BindingFlags.Instance) is not null && registryType?.GetMethod("SaveAsync", BindingFlags.Public | BindingFlags.Instance) is not null,
    "Device registry must persist trusted records atomically.");
Expect(policyType?.GetMethods(BindingFlags.Public | BindingFlags.Static).Any(x => x.Name == "Evaluate") == true,
    "Single-source policy must expose a serialized connection decision.");
var serializedPolicyType = serviceAssembly.GetType("Corsa.Audio.Service.SerializedSourcePolicy");
Expect(serializedPolicyType?.GetMethod("EvaluateAndApplyAsync", BindingFlags.Public | BindingFlags.Instance) is not null,
    "Connection transitions must be serialized before a source becomes active.");
var recoveryPlannerType = serviceAssembly.GetType("Corsa.Audio.Service.RecoveryPlanner");
Expect(recoveryPlannerType?.GetMethod("Plan", BindingFlags.Public | BindingFlags.Static) is not null,
    "Recovery must plan A2DP then AVRCP before optional playback resume.");
var workerOperationForRecoveryAction = recoveryPlannerType?.GetMethod("WorkerOperation", BindingFlags.Public | BindingFlags.Static);
Expect(workerOperationForRecoveryAction is not null,
    "Each persisted recovery action must map to a concrete worker operation.");
if (workerOperationForRecoveryAction is not null)
{
    Expect(workerOperationForRecoveryAction.Invoke(null, [RecoveryAction.ConnectA2dp])?.ToString() == "a2dp/connect" &&
           workerOperationForRecoveryAction.Invoke(null, [RecoveryAction.ConnectAvrcp])?.ToString() == "avrcp/connect" &&
           workerOperationForRecoveryAction.Invoke(null, [RecoveryAction.Play])?.ToString() == "playback/play",
        "Recovery worker operations must connect A2DP, then AVRCP, then optionally resume playback.");
}
var supervisorType = serviceAssembly.GetType("Corsa.Audio.Service.BluetoothWorkerSupervisor");
Expect(supervisorType?.GetMethod("StartAsync", BindingFlags.Public | BindingFlags.Instance) is not null,
    "Service must supervise one native worker process.");
Expect(supervisorType?.GetMethod("StopAsync", BindingFlags.Public | BindingFlags.Instance) is not null,
    "Intentional worker stop must be distinguished from failure recovery.");
Expect(supervisorType?.GetProperty("IsTransportConnected", BindingFlags.Public | BindingFlags.Instance) is not null,
    "Worker supervisor must expose framed transport readiness, not only process existence.");
Expect(supervisorType?.GetMethod("SendCommandAsync", BindingFlags.Public | BindingFlags.Instance) is not null,
    "Worker supervisor must send correlated API commands over the framed transport.");
var restartLoopType = serviceAssembly.GetType("Corsa.Audio.Service.WorkerRestartLoop");
Expect(restartLoopType is not null,
    "Unexpected worker exits must use a bounded restart loop instead of leaving the service with a dead transport.");
var recoverAsync = restartLoopType?.GetMethod("RecoverAsync", BindingFlags.Public | BindingFlags.Instance);
Expect(recoverAsync is not null,
    "The bounded worker restart loop must expose an awaitable recovery operation.");
if (restartLoopType is not null && recoverAsync is not null)
{
    var loop = Activator.CreateInstance(restartLoopType, TimeSpan.Zero, 3)!;
    var starts = 0;
    Func<CancellationToken, Task> start = _ => ++starts == 1
        ? Task.FromException(new IOException("first worker launch fails"))
        : Task.CompletedTask;
    var recovered = await ((Task<bool>)recoverAsync.Invoke(loop, [start, CancellationToken.None])!);
    Expect(recovered && starts == 2,
        "Worker recovery must retry after one failed launch and stop after a ready launch.");

    starts = 0;
    start = _ => { starts++; return Task.FromException(new IOException("worker launch fails")); };
    recovered = await ((Task<bool>)recoverAsync.Invoke(loop, [start, CancellationToken.None])!);
    Expect(!recovered && starts == 3,
        "Worker recovery must enter degraded state after its bounded retry budget, without a restart storm.");
}
var hostedWorkerType = serviceAssembly.GetType("Corsa.Audio.Service.BluetoothWorkerHostedService");
Expect(hostedWorkerType is not null, "Service must own the packaged BTstack worker through a hosted lifecycle.");
var runtimeType = serviceAssembly.GetType("Corsa.Audio.Service.AudioServiceRuntime");
Expect(runtimeType?.GetMethod("AcceptCommand", BindingFlags.Public | BindingFlags.Instance) is not null,
    "API runtime must accept asynchronous commands and retain terminal result.");
Expect(runtimeType?.GetMethod("InitializeAsync", BindingFlags.Public | BindingFlags.Instance) is not null,
    "API runtime must load persisted configuration and device state at startup.");
Expect(runtimeType?.GetMethods(BindingFlags.Public | BindingFlags.Instance).Any(method => method.Name == "CompleteWorkerCommand") == true,
    "Only a correlated worker result may complete a pending API command.");

var dispatched = new TaskCompletionSource<(Guid Id, string Name)>(TaskCreationOptions.RunContinuationsAsynchronously);
var workerBackedRuntime = new AudioServiceRuntime();
workerBackedRuntime.SetWorkerCommandDispatcher((id, name, _, _) =>
{
    dispatched.TrySetResult((id, name));
    return Task.CompletedTask;
});
var workerBackedCommand = workerBackedRuntime.AcceptCommand("playback/play", new { });
var sent = await dispatched.Task.WaitAsync(TimeSpan.FromSeconds(2));
Expect(sent.Id == workerBackedCommand.CommandId && sent.Name == "playback/play", "API command correlation and name must reach the worker dispatcher.");
Expect(workerBackedRuntime.GetCommand(workerBackedCommand.CommandId)?.State == CommandState.Accepted, "Dispatch acknowledgement alone must not complete an API command.");
workerBackedRuntime.CompleteWorkerCommand(workerBackedCommand.CommandId, true);
Expect(workerBackedRuntime.GetCommand(workerBackedCommand.CommandId)?.State == CommandState.Succeeded, "A matching worker result must complete the correlated API command.");
var unsupportedCommand = workerBackedRuntime.AcceptCommand("future/operation");
await dispatched.Task.WaitAsync(TimeSpan.FromSeconds(2));
workerBackedRuntime.CompleteWorkerCommand(unsupportedCommand.CommandId, CommandState.Unsupported, "operation_unsupported");
Expect(workerBackedRuntime.GetCommand(unsupportedCommand.CommandId)?.State == CommandState.Unsupported, "A worker unsupported result must stay terminally Unsupported, not be rewritten as failure.");

using (var mediaDocument = JsonDocument.Parse("{\"field\":\"title\",\"value\":\"Road test\"}"))
    workerBackedRuntime.ApplyWorkerSnapshot("media", mediaDocument.RootElement.Clone());
using (var statusDocument = JsonDocument.Parse("{\"field\":\"playStatus\",\"value\":\"playing\",\"durationMs\":240000,\"positionMs\":12000}"))
    workerBackedRuntime.ApplyWorkerSnapshot("media", statusDocument.RootElement.Clone());
using (var volumeDocument = JsonDocument.Parse("{\"field\":\"sourceVolume\",\"value\":42}"))
    workerBackedRuntime.ApplyWorkerSnapshot("media", volumeDocument.RootElement.Clone());
using (var outputVolumeDocument = JsonDocument.Parse("{\"field\":\"outputVolume\",\"value\":37}"))
    workerBackedRuntime.ApplyWorkerSnapshot("media", outputVolumeDocument.RootElement.Clone());
using (var artworkCapabilityDocument = JsonDocument.Parse("{\"field\":\"artwork\",\"supported\":false}"))
    workerBackedRuntime.ApplyWorkerSnapshot("media", artworkCapabilityDocument.RootElement.Clone());
Expect(workerBackedRuntime.MediaState.Title == "Road test" && workerBackedRuntime.MediaState.PlaybackState == "playing", "Worker metadata and playback frames must reduce into the API media snapshot.");
Expect(workerBackedRuntime.MediaState.Duration == TimeSpan.FromMinutes(4) && workerBackedRuntime.MediaState.Position == TimeSpan.FromSeconds(12), "Worker play-status timing must be represented in the API media snapshot.");
Expect(workerBackedRuntime.MediaState.SourceVolume == 42 && workerBackedRuntime.MediaState.Capabilities.AbsoluteVolume, "Worker source-volume notification must enable absolute-volume capability.");
Expect(workerBackedRuntime.MediaState.OutputVolume == 37 && !workerBackedRuntime.MediaState.Capabilities.Artwork, "Worker output-volume and artwork-capability frames must reduce into the API snapshot.");

Expect(workerBackedRuntime.WorkerCapabilities.Pairing == false && workerBackedRuntime.WorkerCapabilities.Discoverability == false,
    "Pairing and discoverability must remain unavailable until a worker reports each capability.");
using (var pairingCapability = JsonDocument.Parse("{\"capability\":\"pairing\",\"available\":true}"))
    workerBackedRuntime.ApplyWorkerSnapshot("state", pairingCapability.RootElement.Clone());
using (var discoverabilityCapability = JsonDocument.Parse("{\"capability\":\"discoverability\",\"available\":true}"))
    workerBackedRuntime.ApplyWorkerSnapshot("state", discoverabilityCapability.RootElement.Clone());
Expect(workerBackedRuntime.WorkerCapabilities.Pairing && workerBackedRuntime.WorkerCapabilities.Discoverability,
    "Observed worker capability frames must enable exactly their reported API capabilities.");

var startupAdmissionRuntime = new AudioServiceRuntime();
var startupOperations = new List<string>();
startupAdmissionRuntime.Devices.Trust("AA:BB:CC:DD:EE:07", DeviceRole.Owner, DateTimeOffset.UtcNow);
startupAdmissionRuntime.SetWorkerCommandDispatcher((_, name, _, _) =>
{
    startupOperations.Add(name);
    return Task.CompletedTask;
});
await startupAdmissionRuntime.ConfigureWorkerAdmissionAsync();
Expect(startupOperations.Contains("discoverability") && startupOperations.Contains("policy/owner"),
    "Every worker startup or recovery must restore discoverability and Owner policy without manual intervention.");

var observedConnectionRuntime = new AudioServiceRuntime();
var observedNow = DateTimeOffset.UtcNow;
observedConnectionRuntime.Devices.Trust("AA:BB:CC:DD:EE:08", DeviceRole.Guest, observedNow);
observedConnectionRuntime.Devices.Trust("AA:BB:CC:DD:EE:09", DeviceRole.Owner, observedNow);
using (var observedGuestConnection = JsonDocument.Parse("{\"connection\":\"a2dp\",\"state\":\"connected\",\"address\":\"AA:BB:CC:DD:EE:08\",\"admitted\":true,\"generation\":1}"))
    observedConnectionRuntime.ApplyWorkerSnapshot("state", observedGuestConnection.RootElement.Clone());
using (var observedOwnerPairing = JsonDocument.Parse("{\"address\":\"AA:BB:CC:DD:EE:09\",\"method\":\"justWorks\"}"))
{
    var observedPreemption = observedConnectionRuntime.EvaluatePairingRequest(Guid.NewGuid(), observedOwnerPairing.RootElement);
    Expect(observedPreemption.PreemptedSourceBdAddr == "AABBCCDDEE08",
        "An addressed A2DP connection event must restore the active Guest so an Owner can physically preempt it after restart.");
}

var pairingCorrelation = Guid.NewGuid();
var pairingNow = DateTimeOffset.UtcNow;
workerBackedRuntime.Devices.Trust("AA:BB:CC:DD:EE:01", DeviceRole.Owner, pairingNow);
workerBackedRuntime.Devices.Trust("AA:BB:CC:DD:EE:02", DeviceRole.Guest, pairingNow);
workerBackedRuntime.Devices.Trust("AA:BB:CC:DD:EE:03", DeviceRole.Blocked, pairingNow);
using var ownerPairingRequest = JsonDocument.Parse("{\"address\":\"AA:BB:CC:DD:EE:01\",\"method\":\"numericComparison\",\"passkey\":123456}");
using var guestPairingRequest = JsonDocument.Parse("{\"address\":\"AA:BB:CC:DD:EE:02\",\"method\":\"justWorks\"}");
using var blockedPairingRequest = JsonDocument.Parse("{\"address\":\"AA:BB:CC:DD:EE:03\",\"method\":\"justWorks\"}");
using var malformedPairingRequest = JsonDocument.Parse("{\"method\":\"justWorks\"}");
var guestPairingDecision = workerBackedRuntime.EvaluatePairingRequest(Guid.NewGuid(), guestPairingRequest.RootElement);
var ownerPairingDecision = workerBackedRuntime.EvaluatePairingRequest(pairingCorrelation, ownerPairingRequest.RootElement);
var occupiedGuestPairingDecision = workerBackedRuntime.EvaluatePairingRequest(Guid.NewGuid(), guestPairingRequest.RootElement);
var blockedPairingDecision = workerBackedRuntime.EvaluatePairingRequest(Guid.NewGuid(), blockedPairingRequest.RootElement);
var malformedPairingDecision = workerBackedRuntime.EvaluatePairingRequest(Guid.NewGuid(), malformedPairingRequest.RootElement);
Expect(ownerPairingDecision.Accept && ownerPairingDecision.CorrelationId == pairingCorrelation, "Trusted owner pairing must accept and preserve worker correlation.");
Expect(guestPairingDecision.Accept, "Trusted guest pairing must accept when no audio source is active.");
Expect(!occupiedGuestPairingDecision.Accept && occupiedGuestPairingDecision.Reason == "policy_rejected", "A guest must not evict an active owner.");
Expect(!blockedPairingDecision.Accept && blockedPairingDecision.Reason == "blocked", "Blocked pairing must reject.");
Expect(!malformedPairingDecision.Accept && malformedPairingDecision.Reason == "malformed_request", "Malformed pairing request must reject without policy lookup.");
using (var guestA2dpReleased = JsonDocument.Parse("{\"connection\":\"a2dp\",\"state\":\"disconnected\",\"address\":\"AA:BB:CC:DD:EE:02\",\"generation\":1}"))
    workerBackedRuntime.ApplyWorkerSnapshot("state", guestA2dpReleased.RootElement.Clone());
using (var ownerA2dpConnected = JsonDocument.Parse("{\"connection\":\"a2dp\",\"state\":\"connected\",\"address\":\"AA:BB:CC:DD:EE:01\",\"admitted\":true,\"generation\":2}"))
    workerBackedRuntime.ApplyWorkerSnapshot("state", ownerA2dpConnected.RootElement.Clone());
var recoveryStateProperty = runtimeType?.GetProperty("RecoveryState", BindingFlags.Public | BindingFlags.Instance);
Expect(recoveryStateProperty is not null,
    "The runtime must retain recovery address and playback intent for worker replacement.");
if (recoveryStateProperty is not null)
{
    var recoveryState = recoveryStateProperty.GetValue(workerBackedRuntime)!;
    Expect(recoveryState.GetType().GetProperty("LastTrustedSourceBdAddr")?.GetValue(recoveryState)?.ToString() == "AABBCCDDEE01",
        "An Owner A2DP connection must become the recovery source after it preempts a Guest.");
    Expect(recoveryPlannerType?.GetMethod("Plan", BindingFlags.Public | BindingFlags.Static)?.Invoke(null, [recoveryState]) is IEnumerable recoveryPlan && recoveryPlan.Cast<object>().Count() == 2,
        "A persisted non-playing source must recover A2DP then AVRCP, without issuing Play.");
}

var automaticGuestRoot = Path.Combine(Path.GetTempPath(), "corsa-audio-automatic-guest-" + Guid.NewGuid().ToString("N"));
var originalStateRoot = Environment.GetEnvironmentVariable("CORSA_AUDIO_STATE_ROOT");
try
{
    Environment.SetEnvironmentVariable("CORSA_AUDIO_STATE_ROOT", automaticGuestRoot);
    var automaticGuestRuntime = new AudioServiceRuntime();
    await automaticGuestRuntime.InitializeAsync();
    using var automaticGuestRequest = JsonDocument.Parse("{\"address\":\"AA:BB:CC:DD:EE:04\",\"method\":\"justWorks\"}");
    var automaticGuestDecision = automaticGuestRuntime.EvaluatePairingRequest(Guid.NewGuid(), automaticGuestRequest.RootElement);
    Expect(automaticGuestDecision.Accept && automaticGuestDecision.Reason == "permitted",
        "An unknown device must be admitted as a Guest when the source channel is free.");
    var reloadedAutomaticGuestRegistry = new DeviceRegistry(automaticGuestRoot);
    await reloadedAutomaticGuestRegistry.LoadAsync();
    Expect(reloadedAutomaticGuestRegistry.TryGet("AA:BB:CC:DD:EE:04", out var automaticGuestRecord) && automaticGuestRecord?.Role == DeviceRole.Guest,
        "An automatically admitted unknown device must persist as a seven-day Guest.");
}
finally
{
    Environment.SetEnvironmentVariable("CORSA_AUDIO_STATE_ROOT", originalStateRoot);
    if (Directory.Exists(automaticGuestRoot)) Directory.Delete(automaticGuestRoot, true);
}

var routedPairingRuntime = new AudioServiceRuntime();
routedPairingRuntime.Devices.Trust("AA:BB:CC:DD:EE:05", DeviceRole.Owner, pairingNow);
var routedDecision = new TaskCompletionSource<(Guid CorrelationId, string Name, JsonElement Payload)>(TaskCreationOptions.RunContinuationsAsynchronously);
routedPairingRuntime.SetWorkerCommandDispatcher((id, name, payload, _) =>
{
    routedDecision.TrySetResult((id, name, JsonSerializer.SerializeToElement(payload)));
    return Task.CompletedTask;
});
var hostedPairingRuntime = new BluetoothWorkerHostedService(routedPairingRuntime);
var routedCorrelation = Guid.NewGuid();
using var routedRequest = JsonDocument.Parse("{\"address\":\"AA:BB:CC:DD:EE:05\",\"method\":\"justWorks\"}");
await hostedPairingRuntime.ProcessWorkerFrameAsync(new WorkerFrame(1, (ushort)WorkerMessageType.Pairing, routedCorrelation, JsonSerializer.SerializeToUtf8Bytes(routedRequest.RootElement)));
var routed = await routedDecision.Task.WaitAsync(TimeSpan.FromSeconds(2));
Expect(routed.CorrelationId == routedCorrelation && routed.Name == "pairing/decision" && routed.Payload.GetProperty("accept").GetBoolean(),
    "Inbound worker pairing must dispatch the service policy decision with its original correlation ID.");

var preemptionRuntime = new AudioServiceRuntime();
var preemptionCommands = Channel.CreateUnbounded<(Guid CorrelationId, string Name, JsonElement Payload)>();
preemptionRuntime.Devices.Trust("AA:BB:CC:DD:EE:10", DeviceRole.Guest, pairingNow);
preemptionRuntime.Devices.Trust("AA:BB:CC:DD:EE:11", DeviceRole.Owner, pairingNow);
preemptionRuntime.SetWorkerCommandDispatcher((id, name, payload, _) =>
{
    preemptionCommands.Writer.TryWrite((id, name, JsonSerializer.SerializeToElement(payload)));
    return Task.CompletedTask;
});
var preemptionHosted = new BluetoothWorkerHostedService(preemptionRuntime);
using var guestPreemptionRequest = JsonDocument.Parse("{\"address\":\"AA:BB:CC:DD:EE:10\",\"method\":\"justWorks\"}");
using var ownerPreemptionRequest = JsonDocument.Parse("{\"address\":\"AA:BB:CC:DD:EE:11\",\"method\":\"justWorks\"}");
await preemptionHosted.ProcessWorkerFrameAsync(new WorkerFrame(1, (ushort)WorkerMessageType.Pairing, Guid.NewGuid(), JsonSerializer.SerializeToUtf8Bytes(guestPreemptionRequest.RootElement)));
var guestPermit = await preemptionCommands.Reader.ReadAsync();
Expect(guestPermit.Name == "pairing/decision" && guestPermit.Payload.GetProperty("accept").GetBoolean(),
    "The initial Guest pairing must be permitted while the source channel is empty.");
using (var activeGuest = JsonDocument.Parse("{\"connection\":\"a2dp\",\"state\":\"connected\",\"address\":\"AA:BB:CC:DD:EE:10\",\"admitted\":true,\"generation\":1}"))
    preemptionRuntime.ApplyWorkerSnapshot("state", activeGuest.RootElement.Clone());
var ownerPreemptionTask = preemptionHosted.ProcessWorkerFrameAsync(new WorkerFrame(1, (ushort)WorkerMessageType.Pairing, Guid.NewGuid(), JsonSerializer.SerializeToUtf8Bytes(ownerPreemptionRequest.RootElement)));
var ownerPermit = await preemptionCommands.Reader.ReadAsync().AsTask().WaitAsync(TimeSpan.FromSeconds(2));
if (ownerPermit.Name == "devices/disconnect")
{
    preemptionHosted.ProcessWorkerFrameAsync(new WorkerFrame(1, (ushort)WorkerMessageType.CommandResult, ownerPermit.CorrelationId, JsonSerializer.SerializeToUtf8Bytes(new { state = "succeeded" }))).GetAwaiter().GetResult();
    await ownerPreemptionTask.WaitAsync(TimeSpan.FromSeconds(2));
}
else
{
    await ownerPreemptionTask.WaitAsync(TimeSpan.FromSeconds(2));
}
Expect(ownerPermit.Name == "pairing/decision" && ownerPermit.Payload.GetProperty("accept").GetBoolean(),
    "Owner pairing must be a candidate reservation; native worker admission owns profile handover.");

var sessionPolicyRoot = Path.Combine(Path.GetTempPath(), "corsa-audio-session-policy-" + Guid.NewGuid().ToString("N"));
try
{
    var sessionRegistry = new DeviceRegistry(sessionPolicyRoot);
    sessionRegistry.Trust("AA:BB:CC:DD:EE:20", DeviceRole.Guest, pairingNow);
    var sessionPolicy = new SerializedSourcePolicy(sessionRegistry);
    var reservation = await sessionPolicy.ReserveAsync(new ConnectionAttempt("AA:BB:CC:DD:EE:20"));
    Expect(reservation.Decision == PolicyDecision.Accept && sessionPolicy.ActiveSession is null,
        "Pairing must reserve a candidate without making it the active source.");
    var activeSession = await sessionPolicy.CommitConnectedAsync("AA:BB:CC:DD:EE:20");
    Expect(activeSession is not null && activeSession.BdAddr == "AABBCCDDEE20",
        "Only an addressed A2DP connection may commit a candidate as active.");
    sessionRegistry.Trust("AA:BB:CC:DD:EE:21", DeviceRole.Guest, pairingNow);
    var laterGuest = await sessionPolicy.ReserveAsync(new ConnectionAttempt("AA:BB:CC:DD:EE:21"));
    Expect(laterGuest.Decision == PolicyDecision.PreemptGuestForGuest && laterGuest.PreemptedSourceBdAddr == "AABBCCDDEE20",
        "Without an Owner, the last admitted Guest must replace the previous Guest source.");
    var staleClear = await sessionPolicy.ClearDisconnectedAsync("00:00:00:00:00:00", activeSession!.Generation);
    Expect(!staleClear && sessionPolicy.ActiveSession?.BdAddr == "AABBCCDDEE20",
        "A zero-address callback must not clear an admitted session.");
}
finally
{
    if (Directory.Exists(sessionPolicyRoot)) Directory.Delete(sessionPolicyRoot, true);
}

var admittedRuntime = new AudioServiceRuntime();
admittedRuntime.Devices.Trust("AA:BB:CC:DD:EE:30", DeviceRole.Guest, pairingNow);
using (var admittedConnected = JsonDocument.Parse("{\"connection\":\"a2dp\",\"state\":\"connected\",\"address\":\"AA:BB:CC:DD:EE:30\",\"admitted\":true,\"generation\":7}"))
    admittedRuntime.ApplyWorkerSnapshot("state", admittedConnected.RootElement.Clone());
using (var rejectedCandidate = JsonDocument.Parse("{\"connection\":\"a2dp\",\"state\":\"disconnected\",\"address\":\"AA:BB:CC:DD:EE:31\",\"admitted\":false,\"generation\":6}"))
    admittedRuntime.ApplyWorkerSnapshot("state", rejectedCandidate.RootElement.Clone());
Expect(admittedRuntime.ActiveSession?.BdAddr == "AABBCCDDEE30" && admittedRuntime.ActiveSession.Generation == 7,
    "A rejected candidate disconnect must not clear an admitted source generation.");
using (var admittedReleased = JsonDocument.Parse("{\"connection\":\"a2dp\",\"state\":\"disconnected\",\"address\":\"AA:BB:CC:DD:EE:30\",\"generation\":7}"))
    admittedRuntime.ApplyWorkerSnapshot("state", admittedReleased.RootElement.Clone());
Expect(RecoveryPlanner.Plan(admittedRuntime.RecoveryState).Count == 0,
    "A normal admitted-session release must clear recovery instead of reconnecting the old source.");
var mediaReducerType = serviceAssembly.GetType("Corsa.Audio.Service.MediaStateReducer");
Expect(mediaReducerType?.GetMethod("Apply", BindingFlags.Public | BindingFlags.Static) is not null,
    "Media state must be reduced immutably with explicit capabilities.");
var logStoreType = serviceAssembly.GetType("Corsa.Audio.Service.JsonlLogStore");
Expect(logStoreType?.GetMethod("WriteAsync", BindingFlags.Public | BindingFlags.Instance) is not null,
    "Service must write bounded structured JSONL logs.");
var serviceBridgeType = serviceAssembly.GetType("Corsa.Audio.Service.WindowsServiceBridge");
Expect(serviceBridgeType?.GetMethod("TryRun", BindingFlags.Public | BindingFlags.Static) is not null,
    "Service executable must expose an SCM bridge for non-interactive startup.");

if (addressType is not null && registryType is not null && policyType is not null)
{
    var normalize = addressType.GetMethod("Normalize", BindingFlags.Public | BindingFlags.Static)!;
    Expect(normalize.Invoke(null, ["aa-bb:cc dd ee ff"])?.ToString() == "AABBCCDDEEFF", "BD_ADDR normalization must ignore separators, casing, and whitespace.");

    var registry = Activator.CreateInstance(registryType)!;
    var roleType = serviceAssembly.GetType("Corsa.Audio.Service.DeviceRole")!;
    var owner = Enum.Parse(roleType, "Owner");
    var guest = Enum.Parse(roleType, "Guest");
    var blocked = Enum.Parse(roleType, "Blocked");
    var now = DateTimeOffset.Parse("2026-09-14T00:00:00Z");
    var trust = registryType.GetMethod("Trust")!;
    var firstOwner = trust.Invoke(registry, ["AA:BB:CC:DD:EE:FF", owner, now, "POCO X7 Pro"]);
    var updatedOwner = trust.Invoke(registry, ["AABBCCDDEEFF", owner, now.AddHours(1), "spoofed name"]);
    Expect((DateTimeOffset)firstOwner!.GetType().GetProperty("TrustedAtUtc")!.GetValue(firstOwner)! == (DateTimeOffset)updatedOwner!.GetType().GetProperty("TrustedAtUtc")!.GetValue(updatedOwner)!,
        "Trusted timestamp must remain immutable when a known BD_ADDR is updated.");
    trust.Invoke(registry, ["11:22:33:44:55:66", guest, now, "guest"]);
    Expect((int)registryType.GetMethod("ExpireGuests")!.Invoke(registry, [now.AddDays(7)])! == 1,
        "Guest history must expire exactly at the seven-day UTC boundary.");

    var persistenceRoot = Path.Combine(Path.GetTempPath(), "corsa-audio-registry-test-" + Guid.NewGuid().ToString("N"));
    Directory.CreateDirectory(persistenceRoot);
    try
    {
        var persistentRegistry = Activator.CreateInstance(registryType, [persistenceRoot])!;
        trust = registryType.GetMethod("Trust")!;
        trust.Invoke(persistentRegistry, ["AA:BB:CC:DD:EE:FF", owner, now, "POCO X7 Pro"]);
        await (Task)registryType.GetMethod("SaveAsync")!.Invoke(persistentRegistry, [CancellationToken.None])!;
        var reloaded = Activator.CreateInstance(registryType, [persistenceRoot])!;
        await (Task)registryType.GetMethod("LoadAsync")!.Invoke(reloaded, [CancellationToken.None])!;
        var snapshot = (IEnumerable?)registryType.GetMethod("Snapshot")!.Invoke(reloaded, null);
        Expect(snapshot?.Cast<object>().Any(x => x.GetType().GetProperty("BdAddr")?.GetValue(x)?.ToString() == "AABBCCDDEEFF") == true,
            "Trusted device records must survive a registry reload.");
    }
    finally { Directory.Delete(persistenceRoot, true); }

    var evaluate = policyType.GetMethods(BindingFlags.Public | BindingFlags.Static).Single(x => x.Name == "Evaluate" && x.GetParameters().Length == 3 && x.GetParameters()[0].ParameterType == roleType);
    Expect(evaluate.Invoke(null, [owner, guest, false])?.ToString() == "PreemptGuestForOwner", "Owner must preempt an active guest by BD_ADDR role.");
    Expect(evaluate.Invoke(null, [guest, owner, false])?.ToString() == "RejectOccupied", "Guest must not preempt an active owner.");
    Expect(evaluate.Invoke(null, [blocked, null, false])?.ToString() == "RejectBlocked", "Blocked device must always be rejected.");
}

if (failures.Count == 0)
{
    Console.WriteLine("PASS: public protocol contract");
    return 0;
}

foreach (var failure in failures) Console.Error.WriteLine($"FAIL: {failure}");
return 1;
