using Microsoft.Win32;

namespace ESP32Companion.Startup;

/// <summary>
/// Toggles "start with Windows" via the per-user Run key
/// (<c>HKCU\Software\Microsoft\Windows\CurrentVersion\Run</c>). Per-user means no elevation,
/// and it points at the current executable path so a moved/renamed exe re-registers cleanly.
/// </summary>
public static class StartupManager
{
    private const string RunKey = @"Software\Microsoft\Windows\CurrentVersion\Run";
    private const string ValueName = "ESP32Companion";

    /// <summary>Path to the running executable, quoted. Falls back to the process module path.</summary>
    public static string ExecutablePath
    {
        get
        {
            var path = Environment.ProcessPath ?? System.Diagnostics.Process.GetCurrentProcess().MainModule!.FileName;
            return $"\"{path}\"";
        }
    }

    public static bool IsEnabled()
    {
        try
        {
            using var key = Registry.CurrentUser.OpenSubKey(RunKey);
            return key?.GetValue(ValueName) is string;
        }
        catch { return false; }
    }

    public static void Set(bool enabled)
    {
        try
        {
            using var key = Registry.CurrentUser.CreateSubKey(RunKey);
            if (key is null) return;
            if (enabled) key.SetValue(ValueName, ExecutablePath);
            else if (key.GetValue(ValueName) is not null) key.DeleteValue(ValueName, throwOnMissingValue: false);
        }
        catch
        {
            // Registry access denied / policy-locked — surface via UI state, don't crash.
        }
    }
}
