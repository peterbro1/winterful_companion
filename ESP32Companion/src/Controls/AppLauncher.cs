using System.Diagnostics;
using Microsoft.Win32;

namespace ESP32Companion.Controls;

/// <summary>Launches applications, documents, folders, and URIs via the shell.</summary>
public static class AppLauncher
{
    /// <summary>
    /// Start an executable, document, folder, or URL. Uses ShellExecute so "https://…",
    /// "notepad", "C:\path\app.exe", and "C:\folder" all work. Environment variables in the target
    /// and arguments (%LocalAppData%, %ProgramFiles(x86)%, …) are expanded first. Returns false on
    /// failure.
    /// </summary>
    public static bool Launch(string target, string? arguments = null)
    {
        if (string.IsNullOrWhiteSpace(target)) return false;
        try
        {
            var psi = new ProcessStartInfo
            {
                FileName = Resolve(Environment.ExpandEnvironmentVariables(target.Trim())),
                Arguments = Environment.ExpandEnvironmentVariables(arguments ?? ""),
                UseShellExecute = true, // required for URLs/documents and to respect file associations
            };
            Process.Start(psi);
            return true;
        }
        catch
        {
            return false;
        }
    }

    /// <summary>
    /// A full path to a program that isn't there: for a few launchers that people install
    /// somewhere other than the default folder (only Battle.net so far), look up where the
    /// installer put it. Anything else is returned unchanged.
    /// </summary>
    private static string Resolve(string path)
    {
        if (!Path.IsPathRooted(path) || File.Exists(path) || Directory.Exists(path)) return path;
        if (!string.Equals(Path.GetFileName(path), "Battle.net.exe", StringComparison.OrdinalIgnoreCase)) return path;

        foreach (var key in new[]
                 {
                     @"SOFTWARE\WOW6432Node\Microsoft\Windows\CurrentVersion\Uninstall\Battle.net",
                     @"SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\Battle.net",
                 })
        {
            try
            {
                using var k = Registry.LocalMachine.OpenSubKey(key);
                if (k?.GetValue("InstallLocation") is string dir && dir.Length > 0)
                {
                    var exe = Path.Combine(dir, "Battle.net.exe");
                    if (File.Exists(exe)) return exe;
                }
            }
            catch
            {
                // Unreadable key: try the next one.
            }
        }
        return path;
    }
}
