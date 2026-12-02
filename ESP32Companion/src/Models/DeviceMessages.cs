using System.Text.Json;
using System.Text.Json.Serialization;

namespace ESP32Companion.Models;

/// <summary>
/// Message type byte carried in every frame header (see docs/PROTOCOL.md).
/// Inbound (device → PC) ids are &lt; 0x80; outbound (PC → device) ids have the high bit set.
/// </summary>
public enum MessageType : byte
{
    // Inbound: device → PC
    Hello = 0x01,
    Input = 0x02,
    Ack   = 0x03,
    Log   = 0x04,
    Status = 0x05, // the Dial's Wi-Fi / Bluetooth / pager / online-update state, sent on change

    // Outbound: PC → device
    Probe    = 0x80, // handshake probe sent to an unidentified port
    HelloAck = 0x81,
    Stats    = 0x82,
    Media    = 0x83,
    // 0x84 was RgbState (RGB lighting, removed); not reused.
    Display  = 0x85,
    Ping     = 0x86,
    Menu     = 0x87, // names of the Launch-menu shortcuts
    Settings = 0x88, // Wi-Fi, clock, weather, pager, pet and Bluetooth settings the Dial keeps in flash
    Friends  = 0x89, // Steam friends online and game-server status
    FwBegin  = 0x8A, // firmware update over USB: start (size, md5, version)
    FwChunk  = 0x8B, // binary: 4-byte LE offset + up to 1000 bytes of image
    FwEnd    = 0x8C, // finish: device checks the MD5 and reboots into the new image
}

/// <summary>Shared JSON options for all protocol payloads (camelCase, compact).</summary>
public static class ProtocolJson
{
    public static readonly JsonSerializerOptions Options = new()
    {
        PropertyNamingPolicy = JsonNamingPolicy.CamelCase,
        DefaultIgnoreCondition = JsonIgnoreCondition.WhenWritingNull,
        PropertyNameCaseInsensitive = true,
    };

    public static byte[] Serialize<T>(T value) =>
        JsonSerializer.SerializeToUtf8Bytes(value, Options);

    public static T? Deserialize<T>(ReadOnlySpan<byte> utf8) =>
        JsonSerializer.Deserialize<T>(utf8, Options);
}

// ---- Inbound payloads (device → PC) ------------------------------------

/// <summary>Device announces itself on boot or in reply to a Probe.</summary>
public sealed class HelloMessage
{
    /// <summary>Protocol version the firmware speaks.</summary>
    public int Proto { get; set; }
    /// <summary>Firmware semantic version, e.g. "1.0.0".</summary>
    public string? Fw { get; set; }
    /// <summary>Device model string, e.g. "Elecrow-CrowPanel-1.28".</summary>
    public string? Dev { get; set; }
    /// <summary>Optional unique id (not PII; a board/session token).</summary>
    public string? Id { get; set; }
}

/// <summary>A normalized input event from the device.</summary>
public sealed class InputMessage
{
    /// <summary>"rotary" | "button" | "touch" | "nfc".</summary>
    public string Src { get; set; } = "";

    // rotary
    public int? Delta { get; set; }
    public int? Pos { get; set; }

    // button / touch
    /// <summary>button: "short"|"long"|"double"|"down"|"up"; touch: "tap"|"swipe".</summary>
    public string? Action { get; set; }

    // touch
    public int? X { get; set; }
    public int? Y { get; set; }
    /// <summary>swipe direction: "left"|"right"|"up"|"down".</summary>
    public string? Dir { get; set; }

    /// <summary>The Dial menu the input happened in ("clock", "volume", "mic", "media", "launch", "friends", "dog"); selects per-menu bindings.</summary>
    public string? Menu { get; set; }
    /// <summary>Launch menu: index of the selected shortcut (into the list sent in <see cref="MenuMessage"/>).</summary>
    public int? Item { get; set; }

    /// <summary>nfc: the tapped tag's UID as hex, e.g. "04A1B2C3D4".</summary>
    public string? Uid { get; set; }
}

public sealed class AckMessage
{
    public bool Ok { get; set; }
    /// <summary>The message type being acknowledged.</summary>
    public int Re { get; set; }
    /// <summary>FwChunk: the next image offset the device expects.</summary>
    public int? Off { get; set; }
    /// <summary>Why the request failed, when <see cref="Ok"/> is false.</summary>
    public string? Err { get; set; }
}

/// <summary>The Dial's connectivity, sent whenever it changes.</summary>
public sealed class DeviceStatusMessage
{
    public string? Wifi { get; set; }   // "off" | "connecting" | "connected" | "failed"
    public string? Ip { get; set; }
    public string? Ble { get; set; }    // "off" | "ready" | "connected"
    public string? Pager { get; set; }  // "off" | "connected"
    /// <summary>A newer firmware version the Dial found online, if any.</summary>
    public string? Ota { get; set; }
}

public sealed class LogMessage
{
    public string? Level { get; set; }
    public string? Msg { get; set; }
}

// ---- Outbound payloads (PC → device) -----------------------------------

public sealed class HelloAckMessage
{
    public int Proto { get; set; }
    public string Name { get; set; } = "ESP32Companion";
    /// <summary>PC local time ISO-8601, so the device can show a clock without an RTC.</summary>
    public string Time { get; set; } = DateTime.Now.ToString("o");
}

/// <summary>System stats pushed to the device for its gauges.</summary>
public sealed class StatsMessage
{
    public double CpuLoad { get; set; }        // percent 0-100
    public double? GpuLoad { get; set; }       // percent 0-100
    public double? GpuTemp { get; set; }       // °C
    public double RamUsedGb { get; set; }
    public double RamTotalGb { get; set; }
    public double RamLoad { get; set; }        // percent 0-100
    public int? Volume { get; set; }           // master volume 0-100, null if unavailable
    public bool Muted { get; set; }
    public bool MicMuted { get; set; }
    public int? MicVolume { get; set; }        // default microphone 0-100, null if there is none
    public int IdleSec { get; set; }           // seconds since the last keyboard/mouse input
}

/// <summary>Now-playing media info pushed to the device.</summary>
public sealed class MediaMessage
{
    public bool Playing { get; set; }
    public string? Title { get; set; }
    public string? Artist { get; set; }
    public string? App { get; set; }
}

/// <summary>Names of the Launch-menu shortcuts, in order; the device reports a choice by index.</summary>
public sealed class MenuMessage
{
    public List<string> Shortcuts { get; set; } = new();
}

/// <summary>
/// Everything the Dial keeps in flash so its clock, weather, pager, pet and Bluetooth remote work
/// with the PC off. Flat on purpose: every key is unique, so the firmware scans it without a JSON
/// library. Property order is the wire order.
/// </summary>
public sealed class SettingsMessage
{
    public long Epoch { get; set; }            // PC clock, unix seconds
    public int UtcOffset { get; set; }         // local offset from UTC, minutes
    public string Ssid { get; set; } = "";     // empty = no Wi-Fi
    public string? Pass { get; set; }          // omitted = keep the stored password
    public bool WeatherOn { get; set; }
    public double Lat { get; set; }
    public double Lon { get; set; }
    public bool Fahrenheit { get; set; }
    public bool PagerOn { get; set; }
    public string Group { get; set; } = "";
    public string Name { get; set; } = "";
    public string PagerUrl { get; set; } = "";  // the pager relay server (HTTPS)
    public bool PetOn { get; set; }
    public int Stand { get; set; }             // stand-up reminder, minutes of PC activity
    public int Water { get; set; }             // water reminder, minutes of PC activity
    public bool BleOn { get; set; }
    public int QuietFrom { get; set; } = -1;   // quiet hours (no beeps for pages and reminders), -1 = off
    public int QuietTo { get; set; } = -1;
    public int Menus { get; set; } = 0x7F;    // screens shown, bit n = menu n (clock, volume, mic, media, launch, friends, dog)
    public bool LedOn { get; set; } = true;    // CrowPanel notification LEDs (ignored on the M5 Dial)
    public int LedBright { get; set; } = 40;   // their brightness, 1-100 %
    public string OtaUrl { get; set; } = "";   // online update manifest; empty = no check
}

/// <summary>Friends online and game servers, friends first; at most eight entries.</summary>
public sealed class FriendsMessage
{
    public List<string> Names { get; set; } = new();
    /// <summary>Per entry: the game, "online", or "players/max" / "down" for a server.</summary>
    public List<string> Info { get; set; } = new();
    /// <summary>How many friends are online.</summary>
    public int Online { get; set; }
    /// <summary>A friend who just came online (shown once on the Dial), or null.</summary>
    public string? Joined { get; set; }
}

/// <summary>Starts a firmware update over USB.</summary>
public sealed class FwBeginMessage
{
    public int Size { get; set; }
    public string Md5 { get; set; } = "";      // lowercase hex
    public string Version { get; set; } = "";
}

/// <summary>Display behavior instruction for the device panel.</summary>
public sealed class DisplayMessage
{
    public int Brightness { get; set; }       // 0-100
    public string Theme { get; set; } = "dark";
    public string Screen { get; set; } = "stats";
}
