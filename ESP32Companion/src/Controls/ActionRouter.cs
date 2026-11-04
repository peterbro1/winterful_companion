using ESP32Companion.Models;

namespace ESP32Companion.Controls;

/// <summary>
/// Turns device input into PC actions. It normalizes a raw <see cref="InputMessage"/> into a
/// canonical <see cref="InputEvent"/>, looks up the user's binding, and runs the mapped action
/// (volume, microphone, media, launch, macro, key sequence, or show-config). NFC tags tapped on
/// the Dial are looked up in <see cref="AppConfig.NfcTags"/> instead of the bindings.
/// </summary>
public sealed class ActionRouter
{
    private readonly AppConfig _config;
    private readonly VolumeController _volume;
    private readonly MacroEngine _macros;

    /// <summary>Raised when a binding resolves to <see cref="ActionType.ShowConfig"/>.</summary>
    public event Action? ShowConfigRequested;

    /// <summary>Raised after an action changes the volume or mute, so the device can show it at once.</summary>
    public event Action? VolumeChanged;

    /// <summary>Raised with the UID of an NFC tag that wasn't known yet (it has just been added to the config).</summary>
    public event Action<string>? NewNfcTag;

    public event Action<string>? Log;

    public ActionRouter(AppConfig config, VolumeController volume, MacroEngine macros)
    {
        _config = config;
        _volume = volume;
        _macros = macros;
    }

    public void Handle(InputMessage input)
    {
        if (string.Equals(input.Src, "nfc", StringComparison.OrdinalIgnoreCase))
        {
            HandleNfc(input.Uid);
            return;
        }

        var (binding, repeat) = Resolve(input);
        if (binding is null) return;

        for (int i = 0; i < Math.Clamp(repeat, 1, 20); i++)
            Execute(binding.Action, input);
    }

    /// <summary>
    /// The binding an input maps to: one scoped to the Dial menu it came from, else the unscoped
    /// fallback. Returns the repeat count too (rotary detents). Pure, so it can be tested.
    /// </summary>
    public (ControlBinding? binding, int repeat) Resolve(InputMessage input)
    {
        var (ev, repeat) = Normalize(input);
        if (ev is null) return (null, 0);

        var menu = string.IsNullOrWhiteSpace(input.Menu) ? null : input.Menu;
        var binding =
            (menu is null ? null : _config.Bindings.FirstOrDefault(b =>
                b.Event == ev.Value && string.Equals(b.Menu, menu, StringComparison.OrdinalIgnoreCase)))
            ?? _config.Bindings.FirstOrDefault(b => b.Event == ev.Value && string.IsNullOrWhiteSpace(b.Menu));
        return (binding, repeat);
    }

    /// <summary>
    /// Open what the tapped tag is set to. An unknown tag is added to the config as "New tag" (and
    /// saved), so the user only has to fill in its Target.
    /// </summary>
    private void HandleNfc(string? uid)
    {
        uid = uid?.Trim().ToUpperInvariant();
        if (string.IsNullOrEmpty(uid)) return;

        var tag = _config.NfcTags.FirstOrDefault(t => string.Equals(t.Uid.Trim(), uid, StringComparison.OrdinalIgnoreCase));
        if (tag is null)
        {
            _config.NfcTags.Add(new NfcTag { Uid = uid, Name = "New tag" });
            try { _config.Save(); } catch (Exception ex) { Log?.Invoke($"NFC: could not save the new tag: {ex.Message}"); }
            Log?.Invoke($"NFC: new tag {uid} added to Settings > NfcTags");
            NewNfcTag?.Invoke(uid);
            return;
        }
        if (string.IsNullOrWhiteSpace(tag.Target))
        {
            Log?.Invoke($"NFC: tag {tag} has nothing to open yet (Settings > NfcTags)");
            return;
        }
        Log?.Invoke(AppLauncher.Launch(tag.Target, tag.Arguments)
            ? $"NFC: opened '{tag.Name}' ({tag.Target})"
            : $"NFC: could not open '{tag.Name}' ({tag.Target})");
    }

    /// <summary>Map a raw input message to a canonical event and a repeat count (for rotary steps).</summary>
    private static (InputEvent? ev, int repeat) Normalize(InputMessage m)
    {
        switch (m.Src?.ToLowerInvariant())
        {
            case "rotary":
                var delta = m.Delta ?? 0;
                if (delta == 0) return (null, 0);
                return (delta > 0 ? InputEvent.RotaryClockwise : InputEvent.RotaryCounterClockwise, Math.Abs(delta));

            case "button":
                return (m.Action?.ToLowerInvariant() switch
                {
                    "short" => InputEvent.ButtonShort,
                    "long"  => InputEvent.ButtonLong,
                    "double" => InputEvent.ButtonDouble,
                    _ => (InputEvent?)null,
                }, 1);

            case "touch":
                if (string.Equals(m.Action, "tap", StringComparison.OrdinalIgnoreCase))
                    return (InputEvent.TouchTap, 1);
                if (string.Equals(m.Action, "swipe", StringComparison.OrdinalIgnoreCase))
                    return (m.Dir?.ToLowerInvariant() switch
                    {
                        "left"  => InputEvent.TouchSwipeLeft,
                        "right" => InputEvent.TouchSwipeRight,
                        "up"    => InputEvent.TouchSwipeUp,
                        "down"  => InputEvent.TouchSwipeDown,
                        _ => (InputEvent?)null,
                    }, 1);
                return (null, 0);

            default:
                return (null, 0);
        }
    }

    private void Execute(ActionSpec action, InputMessage? input = null)
    {
        try
        {
            switch (action.Type)
            {
                case ActionType.None: break;
                case ActionType.VolumeUp: _volume.VolumeUp(); VolumeChanged?.Invoke(); break;
                case ActionType.VolumeDown: _volume.VolumeDown(); VolumeChanged?.Invoke(); break;
                case ActionType.VolumeMuteToggle: _volume.ToggleMute(); VolumeChanged?.Invoke(); break;
                case ActionType.MicMuteToggle: _volume.ToggleMicMute(); VolumeChanged?.Invoke(); break;
                case ActionType.MicVolumeUp: _volume.MicVolumeUp(); VolumeChanged?.Invoke(); break;
                case ActionType.MicVolumeDown: _volume.MicVolumeDown(); VolumeChanged?.Invoke(); break;
                case ActionType.MediaPlayPause: InputSimulator.MediaPlayPause(); break;
                case ActionType.MediaNext: InputSimulator.MediaNext(); break;
                case ActionType.MediaPrevious: InputSimulator.MediaPrev(); break;
                case ActionType.MediaStop: InputSimulator.MediaStop(); break;
                case ActionType.LaunchApp: AppLauncher.Launch(action.Arg ?? ""); break;
                case ActionType.RunMacro: _macros.Run(action.Arg); break;
                case ActionType.SendKeys: InputSimulator.SendKeys(action.Arg ?? ""); break;
                case ActionType.ShowConfig: ShowConfigRequested?.Invoke(); break;
                case ActionType.LaunchShortcut:
                    var index = input?.Item ?? -1;
                    if (index < 0 || index >= _config.Shortcuts.Count)
                    {
                        Log?.Invoke($"Launch: no shortcut #{index}");
                        break;
                    }
                    var sc = _config.Shortcuts[index];
                    Log?.Invoke(AppLauncher.Launch(sc.Target, sc.Arguments)
                        ? $"Launch: opened '{sc.Name}' ({sc.Target})"
                        : $"Launch: could not open '{sc.Name}' ({sc.Target})");
                    break;
            }
        }
        catch (Exception ex)
        {
            Log?.Invoke($"Action {action} failed: {ex.Message}");
        }
    }
}
