using System.Drawing;
using System.Reflection;
using System.Windows.Forms;

namespace ESP32Companion.UI;

/// <summary>
/// The app's icon (the dog on a Dial, Assets/dial.ico), loaded from the embedded copy at the sizes
/// Windows wants: the tray's small size and the window's title-bar size. Falls back to the stock
/// application icon if the resource is missing.
/// </summary>
public static class AppIcon
{
    public static Icon Tray { get; } = Load(SystemInformation.SmallIconSize);
    public static Icon Window { get; } = Load(SystemInformation.IconSize);

    private static Icon Load(Size size)
    {
        try
        {
            using var s = Assembly.GetExecutingAssembly().GetManifestResourceStream("dial.ico");
            if (s is not null) return new Icon(s, size);
        }
        catch { }
        return SystemIcons.Application;
    }
}
