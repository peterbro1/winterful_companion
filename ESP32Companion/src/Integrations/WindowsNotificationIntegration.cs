using Microsoft.Win32;

namespace ESP32Companion.Integrations;

/// <summary>
/// A WORKING integration: surfaces app events as Windows tray balloon notifications.
/// (Balloon tips are used rather than toast XML so no AppUserModelID registration is needed
/// for an uninstalled, portable single-file app.)
///
/// This integration is event-driven — <see cref="Notify"/> is called by the app — so its
/// periodic <see cref="Refresh"/> is a no-op.
/// </summary>
public sealed class WindowsNotificationIntegration : IIntegration
{
    private readonly Func<bool> _enabled;
    private readonly Action<string, string> _balloon;

    public string Name => "Windows Notifications";
    public bool Enabled => _enabled();
    public TimeSpan Interval => TimeSpan.FromDays(1); // event-driven, not polled

    /// <param name="balloon">Shows a tray balloon (title, message). Supplied by the tray context.</param>
    public WindowsNotificationIntegration(Func<bool> enabled, Action<string, string> balloon)
    {
        _enabled = enabled;
        _balloon = balloon;
    }

    public void Notify(string title, string message)
    {
        if (!Enabled) return;
        try { _balloon(title, message); } catch { /* ignore */ }
    }

    public void Refresh() { }
    public void Dispose() { }
}
