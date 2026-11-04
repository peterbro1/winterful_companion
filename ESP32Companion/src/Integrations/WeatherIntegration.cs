using System.Text.Json;
using ESP32Companion.Models;

namespace ESP32Companion.Integrations;

/// <summary>Latest weather reading.</summary>
public sealed record WeatherReading(double Temperature, string Units, int WeatherCode, DateTime FetchedUtc)
{
    public string Summary => $"{Temperature:0.#}°{(Units == "fahrenheit" ? "F" : "C")} ({Describe(WeatherCode)})";

    private static string Describe(int code) => code switch
    {
        0 => "clear",
        >= 1 and <= 3 => "partly cloudy",
        45 or 48 => "fog",
        >= 51 and <= 67 => "rain",
        >= 71 and <= 77 => "snow",
        >= 80 and <= 82 => "showers",
        >= 95 => "thunderstorm",
        _ => "—",
    };
}

/// <summary>
/// A WORKING integration using the free, key-less Open-Meteo API. It fetches the current
/// temperature on a slow cadence and exposes the latest reading plus an <see cref="Updated"/>
/// event. All network access is wrapped — failures leave the previous reading in place.
/// </summary>
public sealed class WeatherIntegration : IIntegration
{
    private static readonly HttpClient Http = new() { Timeout = TimeSpan.FromSeconds(10) };
    private readonly WeatherConfig _cfg;

    public string Name => "Weather (Open-Meteo)";
    public bool Enabled => _cfg.Enabled && !string.IsNullOrWhiteSpace(_cfg.City); // a City sets the location
    public TimeSpan Interval => TimeSpan.FromMinutes(Math.Clamp(_cfg.RefreshMinutes, 5, 240));

    public WeatherReading? Latest { get; private set; }
    public event Action<WeatherReading>? Updated;

    public WeatherIntegration(WeatherConfig cfg) => _cfg = cfg;

    public void Refresh()
    {
        if (!Enabled) return;
        try
        {
            var url =
                $"https://api.open-meteo.com/v1/forecast?latitude={_cfg.Latitude}&longitude={_cfg.Longitude}" +
                $"&current=temperature_2m,weather_code&temperature_unit={_cfg.Units}";
            var json = Http.GetStringAsync(url).GetAwaiter().GetResult();
            using var doc = JsonDocument.Parse(json);
            var current = doc.RootElement.GetProperty("current");
            var temp = current.GetProperty("temperature_2m").GetDouble();
            var code = current.TryGetProperty("weather_code", out var wc) ? wc.GetInt32() : 0;

            Latest = new WeatherReading(temp, _cfg.Units, code, DateTime.UtcNow);
            Updated?.Invoke(Latest);
        }
        catch
        {
            // Keep the previous reading on any failure (offline, rate-limited, etc.).
        }
    }

    public void Dispose() { }
}
