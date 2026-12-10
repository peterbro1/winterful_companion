using System.Text.Json;
using System.Threading;
using ESP32Companion.Controls;
using ESP32Companion.Firmware;
using ESP32Companion.Integrations;
using ESP32Companion.Models;
using ESP32Companion.Monitoring;
using ESP32Companion.Startup;
using ESP32Companion.Transport;

namespace ESP32Companion.App;

/// <summary>
/// The application core: it owns and wires together the device link, system monitoring, media
/// info, Windows controls, firmware and app updates, and optional
/// integrations. The tray and config UI talk only to this class.
///
/// Lifecycle: <see cref="Start"/> brings up the device link, the monitoring/stats push loop, and
/// the integration host; <see cref="Dispose"/> tears them all down.
/// </summary>
public sealed class CompanionService : IDisposable
{
    public AppConfig Config { get; private set; }

    public DeviceLink Link { get; }
    public ActionRouter Router { get; }
    public IntegrationHost Integrations { get; }
    public WeatherIntegration Weather { get; }
    public WindowsNotificationIntegration Notifications { get; }

    private readonly SystemMonitor _monitor;
    private readonly MediaInfoProvider _media = new();
    private readonly VolumeController _volume = new();
    private readonly DeviceFirmwareUpdater _firmware;
    private System.Threading.Timer? _statsTimer;
    private System.Threading.Timer? _settingsTimer;
    private System.Threading.Timer? _updateTimer;

    // Set while a firmware update streams to the Dial: every other push waits, so nothing
    // interleaves with the image chunks.
    private int _updating;
    private string? _autoUpdateTried;          // "deviceFw->imageVersion" already attempted this run
    private GitHubRelease? _release;
    private DateTime _releaseFetchedUtc;

    // Re-raised for the UI (always marshal to the UI thread in subscribers).
    public event Action<string>? StatusChanged;
    public event Action<string, string>? Notification; // title, message
    public event Action? DeviceConnected;
    public event Action? DeviceDisconnected;
    public event Action<string>? Log;
    /// <summary>The Dial's Wi-Fi / pager state changed (see <see cref="DialStatusText"/>).</summary>
    public event Action? DialStatusChanged;
    /// <summary>A newer app was installed and started; the tray should exit so it can take over.</summary>
    public event Action<string>? AppUpdateInstalled;

    public string DeviceStatus => Link.Status;

    /// <summary>The Dial's latest connectivity report, or null when it hasn't sent one.</summary>
    public DeviceStatusMessage? DialStatus { get; private set; }

    public bool UpdatingFirmware => Volatile.Read(ref _updating) == 1;

    public CompanionService(AppConfig config)
    {
        Config = config;

        _monitor = new SystemMonitor(config.Monitoring);

        Link = new DeviceLink(config.Serial, config.UseMockDevice);
        Link.StatusChanged += s => StatusChanged?.Invoke(s);
        Link.Connected += OnDeviceConnected;
        Link.ConnectionLost += OnDeviceDisconnected;
        Link.InputReceived += OnInput;
        Link.DeviceLog += l => Log?.Invoke($"[device:{l.Level}] {l.Msg}");
        Link.DeviceStatusReceived += s => { DialStatus = s; DialStatusChanged?.Invoke(); };

        _firmware = new DeviceFirmwareUpdater(Link);
        _firmware.Log += s => Log?.Invoke($"[firmware] {s}");

        var macros = new MacroEngine(_volume);
        Router = new ActionRouter(config, _volume, macros);
        Router.Log += s => Log?.Invoke($"[action] {s}");
        // Volume changes from the Dial are shown on it straight away, not on the next stats tick.
        Router.VolumeChanged += PushVolume;

        Notifications = new WindowsNotificationIntegration(
            () => config.Integrations.WindowsNotifications,
            (t, m) => Notification?.Invoke(t, m));
        Weather = new WeatherIntegration(config.Integrations.Weather);
        Weather.Updated += w => Log?.Invoke($"[weather] {w.Summary}");

        Integrations = new IntegrationHost(new IIntegration[]
        {
            Notifications,
            Weather,
            new SpotifyIntegration(config.Integrations.Spotify),
            new CalendarIntegration(config.Integrations.Calendar),
        });
    }

    /// <summary>Subscribers (the tray) handle ShowConfig from a device long-press.</summary>
    public event Action? ShowConfigRequested
    {
        add => Router.ShowConfigRequested += value;
        remove => Router.ShowConfigRequested -= value;
    }

    public void Start()
    {
        Log?.Invoke($"System monitor backend: {_monitor.Backend}");

        // Apply the start-with-Windows setting so the registry matches the config.
        StartupManager.Set(Config.StartWithWindows);

        // Older builds unpacked a bundled OpenRGB and the PawnIO installer (~55 MB) here. RGB
        // support is gone, so remove the leftovers.
        ThreadPool.QueueUserWorkItem(_ =>
        {
            try
            {
                var bundled = Path.Combine(
                    Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "ESP32Companion", "bundled");
                if (Directory.Exists(bundled)) Directory.Delete(bundled, recursive: true);
            }
            catch (Exception ex) { Log?.Invoke($"Could not remove old bundled files: {ex.Message}"); }
        });

        ThreadPool.QueueUserWorkItem(_ => GeocodeCityIfNeeded());

        Link.Start();
        Integrations.Start();

        _statsTimer = new System.Threading.Timer(_ => PushStats(), null,
            dueTime: 1000, period: Math.Max(250, Config.Monitoring.PollIntervalMs));
        // The Dial's clock drifts; the hourly settings push carries the PC time.
        _settingsTimer = new System.Threading.Timer(_ => PushSettings(), null,
            dueTime: TimeSpan.FromHours(1), period: TimeSpan.FromHours(1));

        if (!string.IsNullOrWhiteSpace(Config.Updates.EffectiveRepo))
            _updateTimer = new System.Threading.Timer(_ => CheckForUpdates(), null,
                dueTime: TimeSpan.FromSeconds(30), period: TimeSpan.FromHours(Math.Max(1, Config.Updates.CheckHours)));
    }

    private void OnDeviceConnected(HelloMessage hello)
    {
        Config.Firmware.InstalledVersion = hello.Fw;
        DeviceConnected?.Invoke();
        Notifications.Notify("ESP32 Companion", $"Connected to {hello.Dev ?? "device"} (fw {hello.Fw ?? "?"}).");

        // Send the initial display preferences, the Launch-menu shortcuts and the settings the Dial
        // keeps in flash.
        Link.SendDisplay(new DisplayMessage
        {
            Brightness = Config.Display.Brightness,
            Theme = Config.Display.Theme,
            Screen = Config.Display.DefaultScreen,
        });
        PushMenu();
        PushSettings();

        if (Config.Updates.AutoUpdateDevice && !string.IsNullOrWhiteSpace(hello.Fw))
            ThreadPool.QueueUserWorkItem(_ => UpdateDevice(hello.Fw, force: false));
    }

    /// <summary>Send the Launch-menu shortcut names (first eight, in order; the Dial picks by index).</summary>
    public void PushMenu()
    {
        if (!Link.IsConnected) return;
        Link.SendMenu(new MenuMessage
        {
            Shortcuts = Config.Shortcuts.Take(8)
                .Select(s => string.IsNullOrWhiteSpace(s.Name) ? s.Target : s.Name)
                .ToList(),
        });
    }

    /// <summary>The settings the Dial keeps in flash (Wi-Fi, clock, weather, pager, quiet hours, screens, LEDs, online updates).</summary>
    public SettingsMessage BuildSettings()
    {
        var weather = Config.Integrations.Weather;
        var city = weather.City.Trim();
        var repo = Config.Updates.EffectiveRepo;
        var ssid = Config.Wifi.Ssid.Trim();
        var pagerUrl = Config.Pager.ServerUrl.Trim().TrimEnd('/');
        var pagerGroup = Config.Pager.Group.Trim();
        bool pagerSet = pagerUrl.Length > 0 && pagerGroup.Length > 0;
        return new SettingsMessage
        {
            Epoch = DateTimeOffset.UtcNow.ToUnixTimeSeconds(),
            UtcOffset = (int)TimeZoneInfo.Local.GetUtcOffset(DateTime.UtcNow).TotalMinutes,
            Ssid = ssid,
            Pass = ssid.Length > 0 ? Config.Wifi.Password : null,
            // Only once the coordinates belong to the City, so the Dial never shows another town.
            WeatherOn = weather.Enabled && city.Length > 0 && string.Equals(city, weather.GeocodedCity, StringComparison.OrdinalIgnoreCase),
            Lat = Math.Round(weather.Latitude, 4),
            Lon = Math.Round(weather.Longitude, 4),
            Fahrenheit = string.Equals(weather.Units, "fahrenheit", StringComparison.OrdinalIgnoreCase),
            // The pager lives on the Dial: send only what this app has set (see SettingsMessage).
            // Turning it off here always reaches the Dial; a server + group set here replace the
            // Dial's; with neither set, the Dial keeps the ones it was set up with.
            PagerOn = !Config.Pager.Enabled ? false : pagerSet ? true : null,
            Group = Config.Pager.Enabled && pagerSet ? pagerGroup : null,
            PagerUrl = Config.Pager.Enabled && pagerSet ? pagerUrl : null,
            Name = Config.Pager.NameFor(Link.Device?.Id) is { Length: > 0 } pagerName ? pagerName : null,
            QuietFrom = Config.QuietHours.Enabled ? Math.Clamp(Config.QuietHours.From, 0, 23) : -1,
            QuietTo = Config.QuietHours.Enabled ? Math.Clamp(Config.QuietHours.To, 0, 23) : -1,
            Menus = Config.Screens.Mask(),
            LedOn = Config.Leds.Enabled,
            LedBright = Math.Clamp(Config.Leds.Brightness, 1, 100),
            OtaUrl = repo.Length > 0
                ? $"https://github.com/{repo}/releases/latest/download/manifest.json"
                : Config.Firmware.ManifestUrl.Trim(),
        };
    }

    public void PushSettings()
    {
        if (!Link.IsConnected || UpdatingFirmware) return;
        Link.SendSettings(BuildSettings());
    }

    private void OnDeviceDisconnected()
    {
        DialStatus = null;
        DialStatusChanged?.Invoke();
        DeviceDisconnected?.Invoke();
        Notifications.Notify("ESP32 Companion", "Device disconnected. Reconnecting…");
    }

    private void OnInput(InputMessage input)
    {
        if (string.Equals(input.Src, "pager", StringComparison.OrdinalIgnoreCase))
        {
            OnPage(input);
            return;
        }
        Log?.Invoke($"[input] {input.Src} {input.Action ?? input.Delta?.ToString() ?? ""} {input.Dir ?? ""}".Trim());
        Router.Handle(input);
    }

    /// <summary>A page reached the Dial: chime on the PC too (not in quiet hours), so it's heard from
    /// the next room.</summary>
    private void OnPage(InputMessage page)
    {
        var kind = page.Kind == "ok" ? "ok" : "play";
        bool quiet = InQuietHours(DateTime.Now.Hour);
        Log?.Invoke($"[pager] {(kind == "ok" ? "I'm in" : "wanna play?")} from {page.From}" +
                    (!Config.Pager.Sound ? " (sound off)" : quiet ? " (quiet hours)" : ""));
        if (Config.Pager.Sound && !quiet) PagerChime.Play(kind);
    }

    private bool InQuietHours(int hour)
    {
        var q = Config.QuietHours;
        if (!q.Enabled || q.From == q.To) return false;
        return q.From < q.To ? hour >= q.From && hour < q.To : hour >= q.From || hour < q.To;
    }

    private readonly object _statsLock = new();
    private StatsMessage? _lastStats;

    /// <summary>Sample sensors + media and push to the device (called by the stats timer).</summary>
    public void PushStats()
    {
        if (!Link.IsConnected || UpdatingFirmware) return;
        try
        {
            if (Config.Monitoring.Enabled)
            {
                var stats = _monitor.Sample();
                FillAudio(stats);
                stats.IdleSec = IdleTime.Seconds();
                lock (_statsLock) _lastStats = stats;
                Link.SendStats(stats);
            }

            if (Config.Display.SendMedia)
                Link.SendMedia(_media.Current());
        }
        catch (Exception ex)
        {
            Log?.Invoke($"[stats] {ex.Message}");
        }
    }

    /// <summary>Re-send the last stats with the current volume and mic, without re-sampling the sensors.</summary>
    private void PushVolume()
    {
        if (!Link.IsConnected || UpdatingFirmware) return;
        StatsMessage? stats;
        lock (_statsLock) stats = _lastStats;
        if (stats is null) { PushStats(); return; }
        FillAudio(stats);
        Link.SendStats(stats);
    }

    private void FillAudio(StatsMessage stats)
    {
        stats.Volume = _volume.GetVolumePercent() is var v and >= 0 ? v : null;
        stats.Muted = _volume.IsMuted();
        stats.MicVolume = _volume.GetMicVolumePercent() is var m and >= 0 ? m : null;
        stats.MicMuted = stats.MicVolume is not null && _volume.IsMicMuted();
    }

    /// <summary>One line for the tray and Settings, e.g. "Dial Wi-Fi: connected (192.168.1.20) · Pager: connected".</summary>
    public string? DialStatusText
    {
        get
        {
            var s = DialStatus;
            if (s is null) return null;
            var parts = new List<string>
            {
                s.Wifi == "connected" && !string.IsNullOrEmpty(s.Ip) ? $"Wi-Fi: connected ({s.Ip})" : $"Wi-Fi: {s.Wifi ?? "off"}",
            };
            if (s.Pager is { Length: > 0 } pager && pager != "off") parts.Add($"Pager: {pager}");
            if (!string.IsNullOrEmpty(s.Ota)) parts.Add($"firmware {s.Ota} available");
            return "Dial " + string.Join(" · ", parts);
        }
    }

    // ---- weather location ---------------------------------------------

    private static readonly HttpClient Http = new() { Timeout = TimeSpan.FromSeconds(10) };

    /// <summary>Look the City up once (Open-Meteo geocoding) and keep its coordinates for the Dial's weather.</summary>
    private void GeocodeCityIfNeeded()
    {
        var weather = Config.Integrations.Weather;
        var city = weather.City.Trim();
        if (city.Length == 0 || string.Equals(city, weather.GeocodedCity, StringComparison.OrdinalIgnoreCase)) return;
        try
        {
            var json = Http.GetStringAsync(
                $"https://geocoding-api.open-meteo.com/v1/search?name={Uri.EscapeDataString(city)}&count=1").GetAwaiter().GetResult();
            using var doc = JsonDocument.Parse(json);
            if (!doc.RootElement.TryGetProperty("results", out var results) || results.GetArrayLength() == 0)
            {
                Log?.Invoke($"[weather] No place called \"{city}\" found; check Settings > Integrations > Weather > City.");
                return;
            }
            var place = results[0];
            weather.Latitude = place.GetProperty("latitude").GetDouble();
            weather.Longitude = place.GetProperty("longitude").GetDouble();
            weather.GeocodedCity = city;
            var country = place.TryGetProperty("country", out var c) ? c.GetString() : null;
            Log?.Invoke($"[weather] {city} → {weather.Latitude:0.##}, {weather.Longitude:0.##} ({place.GetProperty("name").GetString()}{(country is null ? "" : ", " + country)})");
            try { Config.Save(); } catch { /* looked up again next start */ }
            PushSettings();
        }
        catch (Exception ex)
        {
            Log?.Invoke($"[weather] Could not look up \"{city}\": {ex.Message}");
        }
    }

    // ---- updates --------------------------------------------------------

    /// <summary>The latest GitHub release, cached for <see cref="UpdatesConfig.CheckHours"/>; null if no repo is set.</summary>
    private GitHubRelease? GetRelease()
    {
        var repo = Config.Updates.EffectiveRepo;
        if (repo.Length == 0) return null;
        if (_release is null || DateTime.UtcNow - _releaseFetchedUtc > TimeSpan.FromHours(Math.Max(1, Config.Updates.CheckHours)) - TimeSpan.FromMinutes(5))
        {
            _release = GitHubReleases.GetLatestAsync(repo).GetAwaiter().GetResult();
            _releaseFetchedUtc = DateTime.UtcNow;
        }
        return _release;
    }

    /// <summary>Periodic check: replace this app with a newer release, and update an out-of-date Dial.</summary>
    private void CheckForUpdates()
    {
        try
        {
            _releaseFetchedUtc = DateTime.MinValue; // always ask GitHub on the periodic check
            var release = GetRelease();
            if (release is null) return;

            if (Config.Updates.AutoUpdateApp)
            {
                try
                {
                    var installed = GitHubReleases.InstallAppUpdateAsync(release).GetAwaiter().GetResult();
                    if (installed is not null)
                    {
                        Log?.Invoke($"[update] Installed ESP32Companion {installed}; restarting.");
                        AppUpdateInstalled?.Invoke(installed);
                        return;
                    }
                }
                catch (Exception ex)
                {
                    Log?.Invoke($"[update] App update skipped: {ex.Message}");
                }
            }

            if (Config.Updates.AutoUpdateDevice && Link.IsConnected && Link.Device?.Fw is { Length: > 0 } fw)
                UpdateDevice(fw, force: false);
        }
        catch (Exception ex)
        {
            Log?.Invoke($"[update] Update check failed: {ex.Message}");
        }
    }

    /// <summary>True when the Settings/tray "Update Dial firmware" item has something to install.</summary>
    public bool CanUpdateDevice => Link.IsConnected && !UpdatingFirmware &&
        (DeviceFirmwareUpdater.Embedded is not null || !string.IsNullOrWhiteSpace(Config.Updates.EffectiveRepo));

    /// <summary>The tray's "Update Dial firmware": install the newest image now, even if it isn't newer.</summary>
    public void UpdateDeviceNow() =>
        ThreadPool.QueueUserWorkItem(_ => UpdateDevice(Link.Device?.Fw, force: true));

    /// <summary>
    /// Push the newest firmware available — the latest GitHub release if it is newer than the
    /// built-in image, else the built-in one — when it is newer than <paramref name="deviceFw"/>
    /// (or always, if <paramref name="force"/>). Runs on a worker thread; reports by notification.
    /// </summary>
    private void UpdateDevice(string? deviceFw, bool force)
    {
        if (Interlocked.Exchange(ref _updating, 1) == 1) return;
        try
        {
            var best = DeviceFirmwareUpdater.Embedded;
            try
            {
                if (GetRelease() is { } release &&
                    GitHubReleases.GetFirmwareVersionAsync(release).GetAwaiter().GetResult() is { } version &&
                    (best is null || FirmwareUpdater.IsNewer(version, best.Version)) &&
                    (force || FirmwareUpdater.IsNewer(version, deviceFw)))
                    best = GitHubReleases.DownloadFirmwareAsync(release, version).GetAwaiter().GetResult();
            }
            catch (Exception ex)
            {
                Log?.Invoke($"[firmware] Release firmware unavailable, using the built-in copy: {ex.Message}");
            }

            if (best is null)
            {
                if (force) Notification?.Invoke("Dial update", "No firmware to install: this build has none built in and no GitHub repo is set.");
                return;
            }
            if (!force)
            {
                if (!FirmwareUpdater.IsNewer(best.Version, deviceFw)) return;
                // Don't retry the same failed update on every reconnect.
                var attempt = $"{deviceFw}->{best.Version}";
                if (attempt == _autoUpdateTried) return;
                _autoUpdateTried = attempt;
            }

            Notification?.Invoke("Dial update", $"Updating the Dial to firmware {best.Version}… keep it plugged in.");
            var error = _firmware.Push(best);
            if (error is null)
                Notification?.Invoke("Dial updated", $"Firmware {best.Version} installed; the Dial is restarting.");
            else
            {
                Log?.Invoke($"[firmware] {error}");
                Notification?.Invoke("Dial update failed", error);
            }
        }
        catch (Exception ex)
        {
            Log?.Invoke($"[firmware] Update failed: {ex.Message}");
        }
        finally
        {
            Volatile.Write(ref _updating, 0);
        }
    }

    /// <summary>Latest system sample (for the config UI's live readout).</summary>
    public StatsMessage SampleStats() => _monitor.Sample();
    public string MonitorBackend => _monitor.Backend;

    /// <summary>Re-create the service's config-derived state after the user edits settings.</summary>
    public void ApplyConfig(AppConfig newConfig)
    {
        // The simplest correct approach is a full restart of the service; the tray does that.
        Config = newConfig;
    }

    public void Dispose()
    {
        _statsTimer?.Dispose();
        _settingsTimer?.Dispose();
        _updateTimer?.Dispose();
        try { Link.Dispose(); } catch { }
        try { Integrations.Dispose(); } catch { }
        try { _monitor.Dispose(); } catch { }
    }
}
