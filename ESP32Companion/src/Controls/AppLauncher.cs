using System.Diagnostics;

namespace ESP32Companion.Controls;

/// <summary>Launches applications, documents, folders, and URIs via the shell.</summary>
public static class AppLauncher
{
    /// <summary>
    /// Start an executable, document, folder, or URL. Uses ShellExecute so "https://…",
    /// "notepad", "C:\path\app.exe", and "C:\folder" all work. Returns false on failure.
    /// </summary>
    public static bool Launch(string target, string? arguments = null)
    {
        if (string.IsNullOrWhiteSpace(target)) return false;
        try
        {
            var psi = new ProcessStartInfo
            {
                FileName = target,
                Arguments = arguments ?? "",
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
}
