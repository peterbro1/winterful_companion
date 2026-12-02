using System.Runtime.InteropServices;

namespace ESP32Companion.Monitoring;

/// <summary>
/// How long the user has been away from the keyboard and mouse (Win32 <c>GetLastInputInfo</c>).
/// The Dial's dog uses it to doze off while you're away.
/// </summary>
public static class IdleTime
{
    /// <summary>Seconds since the last keyboard/mouse input in this session, or 0 if unknown.</summary>
    public static int Seconds()
    {
        var info = new LASTINPUTINFO { cbSize = (uint)Marshal.SizeOf<LASTINPUTINFO>() };
        if (!GetLastInputInfo(ref info)) return 0;
        // Both are milliseconds since boot as 32-bit values, so unsigned subtraction survives the
        // 49-day wrap of the tick count.
        uint idleMs = unchecked((uint)Environment.TickCount - info.dwTime);
        return (int)(idleMs / 1000);
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct LASTINPUTINFO
    {
        public uint cbSize;
        public uint dwTime;
    }

    [DllImport("user32.dll")]
    private static extern bool GetLastInputInfo(ref LASTINPUTINFO plii);
}
