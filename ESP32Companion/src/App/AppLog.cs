namespace ESP32Companion.App;

/// <summary>
/// A small rolling log file, %LocalAppData%\ESP32Companion\companion.log (the previous one is kept
/// as companion.log.1), so problems on a friend's PC can be diagnosed after the fact. Never throws.
/// </summary>
public static class AppLog
{
    private const long MaxBytes = 512 * 1024;
    private static readonly object Sync = new();

    public static string FilePath { get; } = Path.Combine(
        Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "ESP32Companion", "companion.log");

    public static void Write(string message)
    {
        try
        {
            lock (Sync)
            {
                Directory.CreateDirectory(Path.GetDirectoryName(FilePath)!);
                var info = new FileInfo(FilePath);
                if (info.Exists && info.Length > MaxBytes)
                    File.Move(FilePath, FilePath + ".1", overwrite: true);
                File.AppendAllText(FilePath, $"{DateTime.Now:yyyy-MM-dd HH:mm:ss} {message}{Environment.NewLine}");
            }
        }
        catch
        {
            // Logging must never take the app down.
        }
    }

    // While no Dial answers, the link retries every ~2 s and reports "Searching…", "Probing COMx…",
    // "No device found" each time. Logged every time, that filled the 512 KB log in about an hour
    // and rolled away whatever happened before it (such as a failed firmware update). So a repeated
    // status is written at most once per RepeatEvery; Connected / Disconnected lines always are,
    // and start a fresh round.
    private static readonly TimeSpan RepeatEvery = TimeSpan.FromMinutes(15);
    private static readonly Dictionary<string, DateTime> LastLinkStatus = new();

    /// <summary>Log a device-link status line, skipping repeats of the reconnect loop.</summary>
    public static void WriteLinkStatus(string status)
    {
        bool transition = status.StartsWith("Connected", StringComparison.Ordinal) ||
                          status.StartsWith("Disconnected", StringComparison.Ordinal);
        lock (LastLinkStatus)
        {
            var now = DateTime.UtcNow;
            if (transition || LastLinkStatus.Count > 64)
                LastLinkStatus.Clear();
            if (!transition)
            {
                if (LastLinkStatus.TryGetValue(status, out var last) && now - last < RepeatEvery) return;
                LastLinkStatus[status] = now;
            }
        }
        Write($"[link] {status}");
    }
}
