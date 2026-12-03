using System.Net.Http.Json;

var baseUrl = Environment.GetEnvironmentVariable("CORSA_AUDIO_BASE_URL")?.TrimEnd('/') ?? "http://127.0.0.1:1001/api/v1";
if (args.Length == 0)
{
    Console.Error.WriteLine("Usage: Corsa.Audio.Cli.exe status | health | command <path> [--confirm]");
    return 2;
}

using var client = new HttpClient { Timeout = TimeSpan.FromSeconds(10) };
try
{
    HttpResponseMessage response;
    if (args[0] is "status" or "health" or "capabilities")
        response = await client.GetAsync($"{baseUrl}/{args[0]}");
    else if (args[0] == "command" && args.Length >= 2)
    {
        var suffix = args.Contains("--confirm", StringComparer.Ordinal) ? "?confirm=true" : string.Empty;
        response = await client.PostAsync($"{baseUrl}/{args[1].TrimStart('/')}{suffix}", null);
    }
    else
    {
        Console.Error.WriteLine("Invalid command.");
        return 2;
    }

    var body = await response.Content.ReadAsStringAsync();
    Console.WriteLine(body);
    return response.IsSuccessStatusCode ? 0 : 1;
}
catch (HttpRequestException exception)
{
    Console.Error.WriteLine($"Service unreachable: {exception.Message}");
    return 3;
}
