// Compile beside an unmodified copy of the service MediaStateReducer.cs.
// No service process, Bluetooth, HTTP, or device is used by this fixture.
using System.Text.Json;
using Corsa.Audio.Service;
var options = new JsonSerializerOptions(JsonSerializerDefaults.Web);
var initial = MediaStateReducer.Initial;
var partial = MediaStateReducer.Apply(initial, new MediaUpdate(Title:"Track", Artist:"Artist", PlaybackState:"playing"));
var complete = MediaStateReducer.Apply(partial, new MediaUpdate(Album:"Album", Duration:TimeSpan.FromSeconds(120), Position:TimeSpan.FromSeconds(25), SourceVolume:42));
var unsupported = initial with { OutputVolume = 0 };
foreach (var item in new[] { initial, partial, complete, unsupported })
    Console.WriteLine(JsonSerializer.Serialize(new { state="ready", media=item }, options));
