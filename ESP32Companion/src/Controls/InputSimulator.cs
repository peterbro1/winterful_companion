using System.Runtime.InteropServices;

namespace ESP32Companion.Controls;

/// <summary>
/// Sends media transport keys (play/pause, next, prev, stop) via <c>keybd_event</c>, and
/// arbitrary key sequences via WinForms <see cref="System.Windows.Forms.SendKeys"/> for
/// system shortcuts (e.g. "^{ESC}", "%{TAB}", "{VOLUME_UP}").
/// </summary>
public static class InputSimulator
{
    private const byte VK_MEDIA_NEXT_TRACK = 0xB0;
    private const byte VK_MEDIA_PREV_TRACK = 0xB1;
    private const byte VK_MEDIA_STOP       = 0xB2;
    private const byte VK_MEDIA_PLAY_PAUSE = 0xB3;

    private const uint KEYEVENTF_EXTENDEDKEY = 0x0001;
    private const uint KEYEVENTF_KEYUP       = 0x0002;

    [DllImport("user32.dll")]
    private static extern void keybd_event(byte bVk, byte bScan, uint dwFlags, UIntPtr dwExtraInfo);

    public static void MediaPlayPause() => TapKey(VK_MEDIA_PLAY_PAUSE);
    public static void MediaNext()      => TapKey(VK_MEDIA_NEXT_TRACK);
    public static void MediaPrev()      => TapKey(VK_MEDIA_PREV_TRACK);
    public static void MediaStop()      => TapKey(VK_MEDIA_STOP);

    private static void TapKey(byte vk)
    {
        keybd_event(vk, 0, KEYEVENTF_EXTENDEDKEY, UIntPtr.Zero);
        keybd_event(vk, 0, KEYEVENTF_EXTENDEDKEY | KEYEVENTF_KEYUP, UIntPtr.Zero);
    }

    /// <summary>Send a WinForms SendKeys sequence, e.g. "^c", "%{F4}", "{VOLUME_MUTE}".</summary>
    public static void SendKeys(string sequence)
    {
        try { System.Windows.Forms.SendKeys.SendWait(sequence); }
        catch { /* invalid sequence — ignore */ }
    }
}
