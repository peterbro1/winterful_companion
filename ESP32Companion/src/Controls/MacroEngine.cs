namespace ESP32Companion.Controls;

/// <summary>
/// Runs a small, safe macro DSL: a sequence of <c>verb:arg</c> steps separated by <c>;</c>.
/// It only drives input and launches things the user already configured — it never evaluates
/// arbitrary code.
///
/// Verbs:
/// <list type="bullet">
///   <item><c>key:&lt;SendKeys seq&gt;</c> — send a key sequence (e.g. <c>key:^c</c>)</item>
///   <item><c>text:&lt;literal&gt;</c> — type literal text</item>
///   <item><c>run:&lt;path|url&gt;</c> — launch an app/URL</item>
///   <item><c>delay:&lt;ms&gt;</c> — wait</item>
///   <item><c>media:playpause|next|prev|stop</c></item>
///   <item><c>vol:up|down|mute</c></item>
/// </list>
/// Example: <c>run:notepad; delay:500; text:Hello; key:^s</c>
/// </summary>
public sealed class MacroEngine
{
    private readonly VolumeController _volume;

    public MacroEngine(VolumeController volume) => _volume = volume;

    public void Run(string? script)
    {
        if (string.IsNullOrWhiteSpace(script)) return;
        foreach (var raw in script.Split(';', StringSplitOptions.RemoveEmptyEntries))
        {
            var step = raw.Trim();
            var colon = step.IndexOf(':');
            var verb = (colon < 0 ? step : step[..colon]).Trim().ToLowerInvariant();
            var arg = colon < 0 ? "" : step[(colon + 1)..].Trim();

            switch (verb)
            {
                case "key":   InputSimulator.SendKeys(arg); break;
                case "text":  InputSimulator.SendKeys(EscapeForSendKeys(arg)); break;
                case "run":   AppLauncher.Launch(arg); break;
                case "delay": if (int.TryParse(arg, out var ms)) Thread.Sleep(Math.Clamp(ms, 0, 10000)); break;
                case "media":
                    switch (arg.ToLowerInvariant())
                    {
                        case "playpause": InputSimulator.MediaPlayPause(); break;
                        case "next": InputSimulator.MediaNext(); break;
                        case "prev": InputSimulator.MediaPrev(); break;
                        case "stop": InputSimulator.MediaStop(); break;
                    }
                    break;
                case "vol":
                    switch (arg.ToLowerInvariant())
                    {
                        case "up": _volume.VolumeUp(); break;
                        case "down": _volume.VolumeDown(); break;
                        case "mute": _volume.ToggleMute(); break;
                    }
                    break;
            }
        }
    }

    /// <summary>Escape SendKeys metacharacters so <c>text:</c> types literally.</summary>
    private static string EscapeForSendKeys(string s)
    {
        var sb = new System.Text.StringBuilder(s.Length);
        foreach (var c in s)
        {
            if (c is '+' or '^' or '%' or '~' or '(' or ')' or '{' or '}' or '[' or ']')
                sb.Append('{').Append(c).Append('}');
            else sb.Append(c);
        }
        return sb.ToString();
    }
}
