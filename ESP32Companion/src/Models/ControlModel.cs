using System.ComponentModel;
using System.Text.Json.Serialization;

namespace ESP32Companion.Models;

/// <summary>
/// Canonical input-event ids the device can emit. These are the stable keys that
/// <see cref="ControlBinding"/> maps to actions. The wire protocol carries raw
/// rotary deltas / button actions / touch gestures; <c>InputRouter</c> normalizes
/// those into one of these.
/// </summary>
[JsonConverter(typeof(JsonStringEnumConverter))]
public enum InputEvent
{
    RotaryClockwise,
    RotaryCounterClockwise,
    ButtonShort,
    ButtonLong,
    ButtonDouble,
    TouchTap,
    TouchSwipeLeft,
    TouchSwipeRight,
    TouchSwipeUp,
    TouchSwipeDown,
}

/// <summary>What a bound input should do on the PC.</summary>
[JsonConverter(typeof(JsonStringEnumConverter))]
public enum ActionType
{
    None,
    VolumeUp,
    VolumeDown,
    VolumeMuteToggle,
    MediaPlayPause,
    MediaNext,
    MediaPrevious,
    MediaStop,
    LaunchApp,        // Arg = executable path or URI
    RunMacro,         // Arg = macro script (see MacroEngine)
    SendKeys,         // Arg = SendKeys-style key sequence (system shortcut)
    ShowConfig,       // open the config window
    LaunchShortcut,   // the Dial's Launch menu: open Shortcuts[item], where item comes from the device
    MicMuteToggle,    // default microphone (and the communications one) mute on/off
    MicVolumeUp,
    MicVolumeDown,
}

/// <summary>An action plus an optional string argument.</summary>
[TypeConverter(typeof(ExpandableObjectConverter))]
public sealed class ActionSpec
{
    public ActionType Type { get; set; }
    public string? Arg { get; set; }

    public ActionSpec() { }
    public ActionSpec(ActionType type, string? arg = null) { Type = type; Arg = arg; }

    public override string ToString() =>
        string.IsNullOrEmpty(Arg) ? Type.ToString() : $"{Type}({Arg})";
}

/// <summary>
/// Binds one input event to one action. With <see cref="Menu"/> set ("clock", "volume", "mic",
/// "media", "launch", "friends", "dog"), the binding applies only while the Dial shows that menu; a binding
/// without a menu is the fallback for every menu that has no binding of its own for the event.
/// </summary>
[TypeConverter(typeof(ExpandableObjectConverter))]
public sealed class ControlBinding
{
    public InputEvent Event { get; set; }
    public string? Menu { get; set; }
    public ActionSpec Action { get; set; } = new();

    public ControlBinding() { }
    public ControlBinding(InputEvent ev, ActionSpec action, string? menu = null) { Event = ev; Action = action; Menu = menu; }

    public override string ToString() => string.IsNullOrEmpty(Menu) ? $"{Event} → {Action}" : $"[{Menu}] {Event} → {Action}";
}

/// <summary>A program, folder, document or URL that the Dial's Launch menu can open.</summary>
[TypeConverter(typeof(ExpandableObjectConverter))]
public sealed class Shortcut
{
    /// <summary>Shown on the Dial (keep it short, ~12 characters).</summary>
    public string Name { get; set; } = "";
    /// <summary>Program name ("chrome"), full path, folder or URL; opened through the shell.</summary>
    public string Target { get; set; } = "";
    public string? Arguments { get; set; }

    public Shortcut() { }
    public Shortcut(string name, string target, string? arguments = null) { Name = name; Target = target; Arguments = arguments; }

    public override string ToString() => string.IsNullOrEmpty(Name) ? Target : Name;
}
