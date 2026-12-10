using System.ComponentModel;
using System.Text.Json;
using System.Text.Json.Nodes;
using System.Text.Json.Serialization;

namespace ESP32Companion.Models;

/// <summary>
/// All persisted settings. Serialized to <c>%AppData%\ESP32Companion\config.json</c>.
/// Every field has a safe default so a missing or partial file still yields a working app.
/// </summary>
public sealed class AppConfig
{
    public SerialConfig Serial { get; set; } = new();
    public MonitoringConfig Monitoring { get; set; } = new();
    public DisplayConfig Display { get; set; } = new();
    public IntegrationsConfig Integrations { get; set; } = new();
    public FirmwareConfig Firmware { get; set; } = new();
    public UpdatesConfig Updates { get; set; } = new();

    /// <summary>The Dial's own Wi-Fi: its clock, weather, pager and online updates use it.</summary>
    public WifiConfig Wifi { get; set; } = new();
    /// <summary>"Wanna play?" pages between friends' Dials, through your pager relay server.</summary>
    public PagerConfig Pager { get; set; } = new();
    /// <summary>Hours when the Dial stays silent (no beeps for pages); everything still shows on screen.</summary>
    public QuietHoursConfig QuietHours { get; set; } = new();
    /// <summary>Which screens (menus) the Dial shows when you swipe; switched-off ones are skipped.</summary>
    public ScreensConfig Screens { get; set; } = new();
    /// <summary>The CrowPanel's five RGB LEDs, used as notification lights (the M5 Dial has none).</summary>
    public DialLedsConfig Leds { get; set; } = new();

    /// <summary>Start the app automatically when the user logs in (HKCU Run key).</summary>
    public bool StartWithWindows { get; set; }

    /// <summary>Use the in-memory mock device instead of a real COM port (for testing/demo).</summary>
    public bool UseMockDevice { get; set; }

    /// <summary>Input-event → action bindings. Keys are canonical event ids (see <see cref="InputEvent"/>).</summary>
    public List<ControlBinding> Bindings { get; set; } = DefaultBindings();

    /// <summary>
    /// Programs/folders/URLs for the Dial's Launch menu (turn to pick, press to open). The first
    /// eight are sent to the Dial by name; edit them here. Targets and arguments may use
    /// environment variables such as %LocalAppData%.
    /// </summary>
    public List<Shortcut> Shortcuts { get; set; } = DefaultShortcuts();

    /// <summary>
    /// Settings-file format version. Files written before versioning have none and read as 0;
    /// <see cref="Load"/> upgrades them once (see <see cref="Upgrade"/>) and saves the result.
    /// </summary>
    public int ConfigVersion { get; set; }

    /// <summary>
    /// The "Pet" section of files older than v6, read only so <see cref="Upgrade"/> can carry its
    /// quiet hours over to <see cref="QuietHours"/>; then cleared, so it is never written back.
    /// </summary>
    [JsonPropertyName("Pet"), Browsable(false)]
    public LegacyPetConfig? LegacyPet { get; set; }

    /// <summary>The file this config was loaded from; <see cref="Save"/> writes back there.</summary>
    [JsonIgnore, Browsable(false)]
    public string? FilePath { get; private set; }
    public const int CurrentConfigVersion = 8;

    // --- persistence ----------------------------------------------------

    private static readonly JsonSerializerOptions Options = new()
    {
        WriteIndented = true,
        DefaultIgnoreCondition = JsonIgnoreCondition.WhenWritingNull,
        PropertyNameCaseInsensitive = true,
        ReadCommentHandling = JsonCommentHandling.Skip,
        AllowTrailingCommas = true
    };

    public static string DefaultDirectory =>
        Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.ApplicationData), "ESP32Companion");

    public static string DefaultPath => Path.Combine(DefaultDirectory, "config.json");

    public static AppConfig Load(string? path = null)
    {
        path ??= DefaultPath;
        try
        {
            if (File.Exists(path))
            {
                var json = JsonNode.Parse(File.ReadAllText(path), documentOptions: new()
                {
                    CommentHandling = JsonCommentHandling.Skip,
                    AllowTrailingCommas = true,
                });
                bool dropped = DropRgbSettings(json);
                var cfg = json.Deserialize<AppConfig>(Options) ?? Fresh();
                cfg.FilePath = path;
                if (cfg.Upgrade() | dropped | cfg.EnsurePagerGroup())
                {
                    try { cfg.Save(path); } catch { /* upgraded in memory; retried next start */ }
                }
                return cfg;
            }

            // First run: save the defaults so generated values (the pager group) stay put.
            var fresh = Fresh();
            fresh.FilePath = path;
            try { fresh.Save(path); } catch { }
            return fresh;
        }
        catch
        {
            // A corrupt config must never block startup; fall back to defaults.
        }
        return Fresh();
    }

    private static AppConfig Fresh() => new() { ConfigVersion = CurrentConfigVersion };

    /// <summary>Give the pager a group code if it has none (cleared by hand). True if changed.</summary>
    private bool EnsurePagerGroup()
    {
        if (!string.IsNullOrWhiteSpace(Pager.Group)) return false;
        Pager.Group = PagerConfig.NewGroup();
        return true;
    }

    /// <summary>Bring a settings file written by an older build up to date. Returns true if changed.</summary>
    private bool Upgrade()
    {
        if (ConfigVersion >= CurrentConfigVersion) return false;

        if (ConfigVersion < 3)
        {
            // v3: the Dial has menus (launch, media, dog). Add their bindings unless the user
            // already has menu-scoped ones; the unscoped bindings keep driving the Volume menu.
            if (!Bindings.Any(b => !string.IsNullOrEmpty(b.Menu)))
                Bindings.AddRange(DefaultMenuBindings());
            // Older files have no Shortcuts property, so it already holds DefaultShortcuts().
        }

        // v4: RGB lighting was removed; DropRgbSettings has already rewritten the file's RGB
        // bindings before it was read, so there is nothing left to do here.

        if (ConfigVersion < 5)
        {
            // v5: the Dial gained Clock, Mic and Friends menus. Add their bindings unless the
            // user already scoped bindings to them. Weather now only needs a City, so turn it on.
            foreach (var menu in new[] { "clock", "mic", "friends" })
                if (!Bindings.Any(b => string.Equals(b.Menu, menu, StringComparison.OrdinalIgnoreCase)))
                    Bindings.AddRange(DefaultMenuBindings().Where(b => b.Menu == menu));
            Integrations.Weather.Enabled = true;
        }

        if (ConfigVersion < 6 && LegacyPet is { } pet)
        {
            // v6: the dog's stand-up and water reminders were removed. Keep the quiet hours,
            // which lived in the old "Pet" section.
            QuietHours.Enabled = pet.QuietHours;
            QuietHours.From = pet.QuietFrom;
            QuietHours.To = pet.QuietTo;
        }
        LegacyPet = null;

        if (ConfigVersion < 7 && IsOldDefaultShortcuts(Shortcuts))
        {
            // v7: new default shortcuts (Overwatch, Discord, Chrome). A list nobody changed gets
            // them; an edited one is kept. (Steam friends, Bluetooth and NFC tags were removed in
            // v7 too: their old sections are simply not read, and drop out when this file is saved.)
            Shortcuts = DefaultShortcuts();
        }

        if (ConfigVersion < 8 && string.IsNullOrWhiteSpace(Pager.ServerUrl))
        {
            // v8: the pager's group, server and name are kept on the Dial, and the app only sends
            // the ones set in it. Older builds made up a group code and used the Windows user name
            // on first run; with no server set they were never used, so clear them rather than let
            // them overwrite a Dial that was set up elsewhere.
            Pager.Group = "";
            if (Pager.Name == Environment.UserName) Pager.Name = "";
        }

        ConfigVersion = CurrentConfigVersion;
        return true;
    }

    /// <summary>
    /// RGB lighting (OpenRGB) was removed in v4. A file from before then still names the RGB
    /// actions, which no longer exist and would make the whole file unreadable (and so reset every
    /// setting), so rewrite it first: drop the OpenRgb section and the Lights-menu bindings, and
    /// turn any other RGB binding (the old "press = next rainbow colour") into mute. Returns true if
    /// anything changed. Runs on every load, so a hand-edited file is cleaned up too.
    /// </summary>
    private static bool DropRgbSettings(JsonNode? json)
    {
        if (json is not JsonObject root) return false;
        bool changed = false;

        foreach (var key in root.Select(p => p.Key).Where(k => k.Equals("OpenRgb", StringComparison.OrdinalIgnoreCase)).ToList())
            changed |= root.Remove(key);

        if (Get(root, "Bindings") is JsonArray bindings)
        {
            for (int i = bindings.Count - 1; i >= 0; i--)
            {
                if (bindings[i] is not JsonObject b || Get(b, "Action") is not JsonObject action) continue;
                var type = Get(action, "Type") is JsonValue v && v.TryGetValue<string>(out var t) ? t : null;
                if (type is null || !type.StartsWith("OpenRgb", StringComparison.OrdinalIgnoreCase)) continue;

                var menu = Get(b, "Menu") is JsonValue m && m.TryGetValue<string>(out var mn) ? mn : null;
                if (string.Equals(menu, "lights", StringComparison.OrdinalIgnoreCase))
                    bindings.RemoveAt(i);
                else
                    b[KeyOf(b, "Action")] = JsonSerializer.SerializeToNode(new ActionSpec(ActionType.VolumeMuteToggle), Options);
                changed = true;
            }
        }
        return changed;

        static string KeyOf(JsonObject o, string name) =>
            o.Select(p => p.Key).FirstOrDefault(k => k.Equals(name, StringComparison.OrdinalIgnoreCase)) ?? name;
        static JsonNode? Get(JsonObject o, string name) => o[KeyOf(o, name)];
    }

    public void Save(string? path = null)
    {
        path ??= FilePath ?? DefaultPath;
        Directory.CreateDirectory(Path.GetDirectoryName(path)!);
        // Write-then-replace so a crash mid-write can't truncate the live config.
        var tmp = path + ".tmp";
        File.WriteAllText(tmp, JsonSerializer.Serialize(this, Options));
        File.Copy(tmp, path, overwrite: true);
        File.Delete(tmp);
    }

    /// <summary>
    /// Sensible out-of-the-box mappings. The unscoped ones drive the Dial's Volume menu (and are
    /// the fallback elsewhere); the menu-scoped ones are added by <see cref="DefaultMenuBindings"/>.
    /// Swipes switch menus on the Dial itself and are not sent to the PC (firmware 1.2+).
    /// </summary>
    public static List<ControlBinding> DefaultBindings()
    {
        var bindings = new List<ControlBinding>
        {
            new(InputEvent.RotaryClockwise,        new(ActionType.VolumeUp)),
            new(InputEvent.RotaryCounterClockwise, new(ActionType.VolumeDown)),
            new(InputEvent.ButtonShort,            new(ActionType.VolumeMuteToggle)),
            new(InputEvent.ButtonDouble,           new(ActionType.MediaPlayPause)),
            new(InputEvent.ButtonLong,             new(ActionType.ShowConfig)),
            new(InputEvent.TouchSwipeLeft,         new(ActionType.MediaPrevious)),
            new(InputEvent.TouchSwipeRight,        new(ActionType.MediaNext)),
        };
        bindings.AddRange(DefaultMenuBindings());
        return bindings;
    }

    /// <summary>What the knob and press do in each Dial menu other than Volume.</summary>
    public static List<ControlBinding> DefaultMenuBindings() => new()
    {
        new(InputEvent.RotaryClockwise,        new(ActionType.None),                      "clock"),  // the Dial shows time + weather
        new(InputEvent.RotaryCounterClockwise, new(ActionType.None),                      "clock"),
        new(InputEvent.ButtonShort,            new(ActionType.None),                      "clock"),

        new(InputEvent.RotaryClockwise,        new(ActionType.MicVolumeUp),               "mic"),
        new(InputEvent.RotaryCounterClockwise, new(ActionType.MicVolumeDown),             "mic"),
        new(InputEvent.ButtonShort,            new(ActionType.MicMuteToggle),             "mic"),

        new(InputEvent.RotaryClockwise,        new(ActionType.None),                      "launch"), // picks on the Dial
        new(InputEvent.RotaryCounterClockwise, new(ActionType.None),                      "launch"),
        new(InputEvent.ButtonShort,            new(ActionType.LaunchShortcut),            "launch"),

        new(InputEvent.RotaryClockwise,        new(ActionType.MediaNext),                 "media"),
        new(InputEvent.RotaryCounterClockwise, new(ActionType.MediaPrevious),             "media"),
        new(InputEvent.ButtonShort,            new(ActionType.MediaPlayPause),            "media"),

        new(InputEvent.RotaryClockwise,        new(ActionType.None),                      "friends"), // the Page screen ("friends" on the wire)
        new(InputEvent.RotaryCounterClockwise, new(ActionType.None),                      "friends"),
        new(InputEvent.ButtonShort,            new(ActionType.None),                      "friends"), // sends a page from the Dial

        new(InputEvent.RotaryClockwise,        new(ActionType.None),                      "dog"),    // changes the pose on the Dial
        new(InputEvent.RotaryCounterClockwise, new(ActionType.None),                      "dog"),
        new(InputEvent.ButtonShort,            new(ActionType.None),                      "dog"),
    };

    /// <summary>
    /// Overwatch 2 through Battle.net (its --exec="launch Pro" switch starts the game; AppLauncher
    /// finds Battle.net if it isn't in the default folder), Discord through its updater (the way
    /// its own Start-menu shortcut opens it), and Chrome.
    /// </summary>
    public static List<Shortcut> DefaultShortcuts() => new()
    {
        new("Overwatch", @"%ProgramFiles(x86)%\Battle.net\Battle.net.exe", "--exec=\"launch Pro\""),
        new("Discord", @"%LocalAppData%\Discord\Update.exe", "--processStart Discord.exe"),
        new("Chrome", "chrome"),
    };

    /// <summary>The shortcut list before v7, exactly as it shipped.</summary>
    private static bool IsOldDefaultShortcuts(List<Shortcut> list)
    {
        (string Name, string Target)[] old = { ("Chrome", "chrome"), ("Explorer", "explorer"), ("Calculator", "calc"), ("Task Mgr", "taskmgr") };
        return list.Count == old.Length &&
               list.Zip(old).All(p => p.First.Name == p.Second.Name && p.First.Target == p.Second.Target &&
                                      string.IsNullOrEmpty(p.First.Arguments));
    }
}

[TypeConverter(typeof(SectionConverter))]
public sealed class SerialConfig
{
    /// <summary>COM port, e.g. "COM5". Empty = auto-detect.</summary>
    public string PortName { get; set; } = "";

    public int BaudRate { get; set; } = 115200;

    /// <summary>When true, probe candidate ports (optionally VID/PID-filtered) with a handshake.</summary>
    public bool AutoDetect { get; set; } = true;

    /// <summary>
    /// Optional USB VID:PID filters to narrow auto-detect, e.g. "303A:1001" (Espressif).
    /// Empty list = probe every available port. Matching is by substring on the hardware id.
    /// </summary>
    public List<string> VidPidFilters { get; set; } = new()
    {
        "303A", // Espressif (native USB CDC, e.g. ESP32-S3)
        "1A86", // QinHeng CH340 / CH9102 USB-UART bridge
        "10C4", // Silicon Labs CP210x bridge
        "0403", // FTDI bridge
    };

    /// <summary>Milliseconds to wait for a Hello reply when probing a port.</summary>
    public int HandshakeTimeoutMs { get; set; } = 1500;

    /// <summary>Milliseconds between reconnect attempts after an unplug.</summary>
    public int ReconnectIntervalMs { get; set; } = 2000;
}

[TypeConverter(typeof(SectionConverter))]
public sealed class MonitoringConfig
{
    public bool Enabled { get; set; } = true;
    /// <summary>How often to sample sensors and push stats to the device.</summary>
    public int PollIntervalMs { get; set; } = 1000;
    /// <summary>Use LibreHardwareMonitor (richer temps). Falls back to PerformanceCounter if it fails.</summary>
    public bool UseLibreHardwareMonitor { get; set; } = true;
}

[TypeConverter(typeof(SectionConverter))]
public sealed class DisplayConfig
{
    /// <summary>0-100 target screen brightness for the device panel.</summary>
    public int Brightness { get; set; } = 80;
    /// <summary>"dark" | "light" — themed hint for the device UI.</summary>
    public string Theme { get; set; } = "dark";
    /// <summary>Which screen the device should show by default: "stats" | "media" | "clock".</summary>
    public string DefaultScreen { get; set; } = "stats";
    /// <summary>Send now-playing media to the device.</summary>
    public bool SendMedia { get; set; } = true;
}

[TypeConverter(typeof(SectionConverter))]
public sealed class IntegrationsConfig
{
    public WeatherConfig Weather { get; set; } = new();
    public bool WindowsNotifications { get; set; } = true;
    public SpotifyConfig Spotify { get; set; } = new();
    public CalendarConfig Calendar { get; set; } = new();
}

[TypeConverter(typeof(SectionConverter))]
public sealed class WeatherConfig
{
    /// <summary>Show the weather on the Dial (needs <see cref="City"/> and the Dial's Wi-Fi).</summary>
    public bool Enabled { get; set; } = true;
    /// <summary>Your city, e.g. "Seattle". Looked up once to set Latitude/Longitude.</summary>
    public string City { get; set; } = "";
    /// <summary>The City that Latitude/Longitude were last looked up for (internal cache).</summary>
    [Browsable(false)]
    public string? GeocodedCity { get; set; }
    public double Latitude { get; set; } = 40.7128;
    public double Longitude { get; set; } = -74.0060;
    /// <summary>"celsius" | "fahrenheit".</summary>
    public string Units { get; set; } = "celsius";
    public int RefreshMinutes { get; set; } = 30;
}

[TypeConverter(typeof(SectionConverter))]
public sealed class SpotifyConfig
{
    public bool Enabled { get; set; }
    public string ClientId { get; set; } = "";
    public string ClientSecret { get; set; } = "";
}

[TypeConverter(typeof(SectionConverter))]
public sealed class CalendarConfig
{
    public bool Enabled { get; set; }
    public string IcsUrl { get; set; } = "";
}

[TypeConverter(typeof(SectionConverter))]
public sealed class FirmwareConfig
{
    public bool CheckForUpdates { get; set; }
    /// <summary>URL returning a small JSON manifest {version, url, notes}. Empty = disabled.</summary>
    public string ManifestUrl { get; set; } = "";
    /// <summary>Current firmware version reported by the device's Hello (filled at runtime).</summary>
    public string? InstalledVersion { get; set; }
}

/// <summary>
/// Automatic updates from the project's GitHub releases. Everything here is off while
/// <see cref="EffectiveRepo"/> is empty.
/// </summary>
[TypeConverter(typeof(SectionConverter))]
public sealed class UpdatesConfig
{
    /// <summary>
    /// The GitHub repository the releases come from, "owner/name". Empty = the repository this build
    /// was released from (stamped in by the release workflow; empty for local builds).
    /// </summary>
    public string GitHubRepo { get; set; } = "";

    /// <summary>The repo a release build came from (`-p:UpdateRepo=owner/name`), or "".</summary>
    public static readonly string BuiltInRepo =
        typeof(UpdatesConfig).Assembly.GetCustomAttributes(typeof(System.Reflection.AssemblyMetadataAttribute), false)
            .Cast<System.Reflection.AssemblyMetadataAttribute>()
            .FirstOrDefault(a => a.Key == "UpdateRepo")?.Value ?? "";

    [JsonIgnore, Browsable(false)]
    public string EffectiveRepo => string.IsNullOrWhiteSpace(GitHubRepo) ? BuiltInRepo : GitHubRepo.Trim();
    /// <summary>Replace this app with a newer release automatically.</summary>
    public bool AutoUpdateApp { get; set; } = true;
    /// <summary>Update a connected Dial running older firmware (from the release, or the copy built into this app).</summary>
    public bool AutoUpdateDevice { get; set; } = true;
    /// <summary>How often to look for a new release.</summary>
    public int CheckHours { get; set; } = 6;
}

[TypeConverter(typeof(SectionConverter))]
public sealed class WifiConfig
{
    /// <summary>Network name. Empty = the Dial stays off Wi-Fi.</summary>
    public string Ssid { get; set; } = "";
    [PasswordPropertyText(true)]
    public string Password { get; set; } = "";
}

[TypeConverter(typeof(SectionConverter))]
public sealed class PagerConfig
{
    public bool Enabled { get; set; } = true;
    /// <summary>Chime on this PC when a page (or an "I'm in") reaches the Dial; not in quiet hours.</summary>
    public bool Sound { get; set; } = true;
    /// <summary>Shared by your group of friends: give everyone the same code. It is the group's secret.
    /// Empty = keep the code saved on the Dial.</summary>
    public string Group { get; set; } = "";
    /// <summary>Shown on your friends' Dials when you page them. Empty = keep the Dial's.</summary>
    public string Name { get; set; } = "";
    /// <summary>Your pager relay server, e.g. "https://pager.example.com". Empty = keep the Dial's.</summary>
    public string ServerUrl { get; set; } = "";
    /// <summary>
    /// A different name for a particular dial, keyed by its device id (e.g. a second dial on the
    /// same PC). Dials not listed use <see cref="Name"/>.
    /// </summary>
    public Dictionary<string, string> DialNames { get; set; } = new();

    /// <summary>The name a dial pages with: its own entry in <see cref="DialNames"/>, else <see cref="Name"/>.</summary>
    public string NameFor(string? deviceId) =>
        deviceId is { Length: > 0 } && DialNames.TryGetValue(deviceId, out var n) && !string.IsNullOrWhiteSpace(n)
            ? n.Trim() : Name.Trim();

    /// <summary>A random 12-character lowercase letters-and-digits code.</summary>
    public static string NewGroup()
    {
        const string chars = "abcdefghijklmnopqrstuvwxyz0123456789";
        return string.Create(12, 0, (span, _) =>
        {
            for (int i = 0; i < span.Length; i++)
                span[i] = chars[System.Security.Cryptography.RandomNumberGenerator.GetInt32(chars.Length)];
        });
    }
}

/// <summary>Between these hours (0-23) the Dial doesn't beep for pages.</summary>
[TypeConverter(typeof(SectionConverter))]
public sealed class QuietHoursConfig
{
    public bool Enabled { get; set; } = true;
    public int From { get; set; } = 23;
    public int To { get; set; } = 7;
}

/// <summary>The quiet hours as stored in the "Pet" section of settings files older than v6.</summary>
public sealed class LegacyPetConfig
{
    public bool QuietHours { get; set; } = true;
    public int QuietFrom { get; set; } = 23;
    public int QuietTo { get; set; } = 7;
}

/// <summary>The Dial's screens, in swipe order. At least one stays on.</summary>
[TypeConverter(typeof(SectionConverter))]
public sealed class ScreensConfig
{
    public bool Clock { get; set; } = true;
    public bool Volume { get; set; } = true;
    public bool Mic { get; set; } = true;
    public bool Media { get; set; } = true;
    public bool Launch { get; set; } = true;
    public bool Friends { get; set; } = true;
    public bool Dog { get; set; } = true;
    /// <summary>The win/loss tally (kept on the Dial itself).</summary>
    public bool Score { get; set; } = true;

    /// <summary>Bit n = the firmware's menu n (clock, volume, mic, media, launch, page, dog, score); never 0.
    /// <see cref="Friends"/> is the Page screen (it kept its old name so saved settings still load).</summary>
    public int Mask()
    {
        bool[] on = { Clock, Volume, Mic, Media, Launch, Friends, Dog, Score };
        int m = 0;
        for (int i = 0; i < on.Length; i++) if (on[i]) m |= 1 << i;
        return m == 0 ? 0xFF : m;
    }
}

[TypeConverter(typeof(SectionConverter))]
public sealed class DialLedsConfig
{
    /// <summary>Light the CrowPanel's LEDs for pages, missed pages and updates (off otherwise).</summary>
    public bool Enabled { get; set; } = true;
    /// <summary>1-100 %. Quiet hours dim them further.</summary>
    public int Brightness { get; set; } = 40;
}

/// <summary>
/// Lets the Settings window's Advanced grid expand a settings section in place, without printing
/// the section's class name as its value.
/// </summary>
public sealed class SectionConverter : ExpandableObjectConverter
{
    public override object? ConvertTo(ITypeDescriptorContext? context, System.Globalization.CultureInfo? culture,
        object? value, Type destinationType) =>
        destinationType == typeof(string) ? "" : base.ConvertTo(context, culture, value, destinationType);
}
