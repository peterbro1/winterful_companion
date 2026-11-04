namespace ESP32Companion.Integrations;

/// <summary>
/// A pluggable optional feature (weather, notifications, Spotify, calendar, …). Integrations
/// are polled on a slow cadence and can push their own frames to the device or raise desktop
/// notifications. They must never throw out of <see cref="Refresh"/>.
///
/// To add one: implement this interface and register it in <c>IntegrationHost</c>.
/// </summary>
public interface IIntegration : IDisposable
{
    string Name { get; }
    bool Enabled { get; }

    /// <summary>How often <see cref="Refresh"/> should run.</summary>
    TimeSpan Interval { get; }

    /// <summary>Do the periodic work. Called on a background thread; must not throw.</summary>
    void Refresh();
}
