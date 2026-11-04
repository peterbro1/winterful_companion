using ESP32Companion.Models;

namespace ESP32Companion.Integrations;

/// <summary>
/// STUB. Scaffolding for richer Spotify control (per-track art, like/seek, playlists) beyond
/// what the system media session already gives us.
///
/// TODO: implement the Spotify Web API OAuth PKCE flow using <see cref="SpotifyConfig.ClientId"/>,
/// cache the refresh token under %AppData%, and poll /me/player for the current track. Until then
/// now-playing is already covered by <c>MediaInfoProvider</c> (the GSMTC session), so this is
/// intentionally inert.
/// </summary>
public sealed class SpotifyIntegration : IIntegration
{
    private readonly SpotifyConfig _cfg;
    public SpotifyIntegration(SpotifyConfig cfg) => _cfg = cfg;

    public string Name => "Spotify (stub)";
    public bool Enabled => _cfg.Enabled && !string.IsNullOrWhiteSpace(_cfg.ClientId);
    public TimeSpan Interval => TimeSpan.FromSeconds(15);

    public void Refresh()
    {
        // TODO: call Spotify Web API; push richer now-playing to the device.
    }

    public void Dispose() { }
}

/// <summary>
/// STUB. Scaffolding for showing the next calendar event on the device.
///
/// TODO: fetch the configured ICS URL (<see cref="CalendarConfig.IcsUrl"/>), parse VEVENTs,
/// find the next upcoming event, and push a compact summary to the device. ICS parsing and a
/// device "agenda" screen are the remaining work.
/// </summary>
public sealed class CalendarIntegration : IIntegration
{
    private readonly CalendarConfig _cfg;
    public CalendarIntegration(CalendarConfig cfg) => _cfg = cfg;

    public string Name => "Calendar (stub)";
    public bool Enabled => _cfg.Enabled && !string.IsNullOrWhiteSpace(_cfg.IcsUrl);
    public TimeSpan Interval => TimeSpan.FromMinutes(10);

    public void Refresh()
    {
        // TODO: fetch + parse ICS, compute next event, send to device.
    }

    public void Dispose() { }
}
