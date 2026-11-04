using System.Diagnostics;
using System.Reflection;
using System.Security.Cryptography;
using System.Text.Json;

namespace ESP32Companion.Firmware;

/// <summary>The latest GitHub release: its version (from the "vX.Y.Z" tag) and asset download URLs by name.</summary>
public sealed record GitHubRelease(string Version, IReadOnlyDictionary<string, string> Assets);

/// <summary>
/// Automatic updates from the project's GitHub releases ("owner/name"). A release carries:
/// <list type="bullet">
///   <item><c>ESP32Companion.exe</c> + <c>ESP32Companion.exe.sha256</c> — this app;</item>
///   <item><c>firmware.bin</c> + <c>firmware.bin.md5</c> + <c>manifest.json</c> — the Dial firmware
///         (the manifest is also what the Dial reads to update itself over Wi-Fi).</item>
/// </list>
/// Everything is verified against its checksum before use, and every failure is reported and
/// skipped: an update can never leave the app without a working exe.
/// </summary>
public static class GitHubReleases
{
    public const string AppAsset = "ESP32Companion.exe";
    public const string FirmwareAsset = "firmware.bin";

    /// <summary>Command-line flag the replacement exe is started with after a self-update.</summary>
    public const string UpdatedArg = "--updated";

    private static readonly HttpClient Http = CreateClient();

    private static HttpClient CreateClient()
    {
        var http = new HttpClient { Timeout = TimeSpan.FromMinutes(2) };
        http.DefaultRequestHeaders.UserAgent.ParseAdd("ESP32Companion");
        return http;
    }

    /// <summary>This app's version (the csproj Version).</summary>
    public static string AppVersion =>
        Assembly.GetExecutingAssembly().GetName().Version is { } v ? $"{v.Major}.{v.Minor}.{v.Build}" : "0.0.0";

    /// <summary>The latest release of <paramref name="repo"/> ("owner/name").</summary>
    public static async Task<GitHubRelease> GetLatestAsync(string repo)
    {
        var json = await Http.GetStringAsync($"https://api.github.com/repos/{repo.Trim()}/releases/latest");
        using var doc = JsonDocument.Parse(json);
        var root = doc.RootElement;
        var tag = root.GetProperty("tag_name").GetString() ?? "";
        var assets = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
        if (root.TryGetProperty("assets", out var list))
            foreach (var a in list.EnumerateArray())
                if (a.GetProperty("name").GetString() is { } name && a.GetProperty("browser_download_url").GetString() is { } url)
                    assets[name] = url;
        return new GitHubRelease(tag.TrimStart('v', 'V'), assets);
    }

    /// <summary>
    /// If <paramref name="release"/> is newer than this app, download and verify it, swap it in
    /// (the running exe becomes ".old"), start it, and return its version — the caller then exits.
    /// Returns null when there is nothing to do. Throws on failure, with the old exe still in place.
    /// </summary>
    public static async Task<string?> InstallAppUpdateAsync(GitHubRelease release)
    {
        if (!FirmwareUpdater.IsNewer(release.Version, AppVersion)) return null;
        if (!release.Assets.TryGetValue(AppAsset, out var exeUrl) ||
            !release.Assets.TryGetValue(AppAsset + ".sha256", out var shaUrl))
            throw new InvalidOperationException($"Release {release.Version} has no {AppAsset} + .sha256.");

        var exe = Environment.ProcessPath ?? throw new InvalidOperationException("Can't locate this app's exe.");
        if (!exe.EndsWith(".exe", StringComparison.OrdinalIgnoreCase) ||
            Path.GetFileNameWithoutExtension(exe).Equals("dotnet", StringComparison.OrdinalIgnoreCase))
            throw new InvalidOperationException("Not running as a published exe; skipping self-update.");

        var expected = FirstHexToken(await Http.GetStringAsync(shaUrl));
        var bytes = await Http.GetByteArrayAsync(exeUrl);
        var actual = Convert.ToHexString(SHA256.HashData(bytes));
        if (!actual.Equals(expected, StringComparison.OrdinalIgnoreCase))
            throw new InvalidOperationException("Downloaded app failed its SHA-256 check.");

        // Download next to the exe so the moves stay on one volume, then swap. Windows lets a
        // running exe be renamed but not overwritten.
        var fresh = exe + ".new";
        var old = exe + ".old";
        await File.WriteAllBytesAsync(fresh, bytes);
        File.Move(exe, old, overwrite: true);
        try
        {
            File.Move(fresh, exe);
        }
        catch
        {
            File.Move(old, exe); // put the working exe back
            throw;
        }

        try
        {
            Process.Start(new ProcessStartInfo(exe, UpdatedArg) { UseShellExecute = false, WorkingDirectory = Path.GetDirectoryName(exe)! });
        }
        catch
        {
            // Couldn't start the new one: restore the old exe so this app keeps working.
            File.Move(exe, fresh, overwrite: true);
            File.Move(old, exe);
            throw;
        }
        return release.Version;
    }

    /// <summary>Delete the ".old" exe a previous self-update left behind (it may still be locked briefly).</summary>
    public static void CleanUpOldExe()
    {
        var exe = Environment.ProcessPath;
        if (exe is null) return;
        foreach (var leftover in new[] { exe + ".old", exe + ".new" })
            for (int attempt = 0; attempt < 10 && File.Exists(leftover); attempt++)
            {
                try { File.Delete(leftover); }
                catch { Thread.Sleep(1000); }
            }
    }

    /// <summary>The release's Dial firmware version (from its manifest.json, else the tag), or null if it has none.</summary>
    public static async Task<string?> GetFirmwareVersionAsync(GitHubRelease release)
    {
        if (!release.Assets.ContainsKey(FirmwareAsset)) return null;
        if (release.Assets.TryGetValue("manifest.json", out var manifestUrl))
        {
            try
            {
                using var doc = JsonDocument.Parse(await Http.GetStringAsync(manifestUrl));
                if (doc.RootElement.TryGetProperty("version", out var v) && v.GetString() is { Length: > 0 } version)
                    return version.TrimStart('v', 'V');
            }
            catch { /* fall back to the tag */ }
        }
        return release.Version;
    }

    /// <summary>Download the release's firmware.bin and check it against firmware.bin.md5.</summary>
    public static async Task<FirmwareImage> DownloadFirmwareAsync(GitHubRelease release, string version)
    {
        if (!release.Assets.TryGetValue(FirmwareAsset, out var binUrl) ||
            !release.Assets.TryGetValue(FirmwareAsset + ".md5", out var md5Url))
            throw new InvalidOperationException($"Release {release.Version} has no {FirmwareAsset} + .md5.");

        var expected = FirstHexToken(await Http.GetStringAsync(md5Url));
        var data = await Http.GetByteArrayAsync(binUrl);
        if (!Convert.ToHexString(MD5.HashData(data)).Equals(expected, StringComparison.OrdinalIgnoreCase))
            throw new InvalidOperationException("Downloaded firmware failed its MD5 check.");
        return new FirmwareImage(data, version, $"release v{release.Version}");
    }

    /// <summary>The first whitespace-separated token (checksum files are "hash  filename").</summary>
    private static string FirstHexToken(string text) =>
        text.Split((char[]?)null, StringSplitOptions.RemoveEmptyEntries).FirstOrDefault() ?? "";
}
