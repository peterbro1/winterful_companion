using System.Diagnostics;
using System.Text.Json;

namespace ESP32Companion.Firmware;

public sealed record FirmwareManifest(string Version, string Url, string? Notes);

public sealed record UpdateCheckResult(bool UpdateAvailable, string? LatestVersion, string? Notes, string? DownloadUrl, string? Error = null);

public sealed record FlashResult(bool Success, string Log);

/// <summary>
/// Firmware update module.
///
/// IMPLEMENTED: checking a small JSON manifest (<c>{ "version": "1.1.0", "url": "...", "notes": "..." }</c>)
/// for a newer version and downloading the referenced binary.
///
/// SCAFFOLDED: the USB-serial flash step. ESP32-S3 flashing is done by Espressif's <c>esptool</c>.
/// If <c>esptool</c> (or <c>esptool.py</c>) is on PATH, <see cref="FlashViaEsptool"/> drives it;
/// otherwise it returns a clear message telling the user how to install it. OTA (Wi-Fi) update is
/// documented as hardware-permitting in LIMITATIONS.md and is a firmware-side feature.
/// </summary>
public sealed class FirmwareUpdater
{
    private static readonly HttpClient Http = new() { Timeout = TimeSpan.FromSeconds(30) };

    public async Task<UpdateCheckResult> CheckAsync(string manifestUrl, string? installedVersion)
    {
        if (string.IsNullOrWhiteSpace(manifestUrl))
            return new UpdateCheckResult(false, null, null, null, "No manifest URL configured.");
        try
        {
            var json = await Http.GetStringAsync(manifestUrl);
            var manifest = JsonSerializer.Deserialize<FirmwareManifest>(json,
                new JsonSerializerOptions { PropertyNameCaseInsensitive = true });
            if (manifest is null)
                return new UpdateCheckResult(false, null, null, null, "Manifest could not be parsed.");

            bool newer = IsNewer(manifest.Version, installedVersion);
            return new UpdateCheckResult(newer, manifest.Version, manifest.Notes, manifest.Url);
        }
        catch (Exception ex)
        {
            return new UpdateCheckResult(false, null, null, null, ex.Message);
        }
    }

    public async Task<string> DownloadAsync(string url, string? destPath = null)
    {
        destPath ??= Path.Combine(Path.GetTempPath(), "esp32companion-fw", Path.GetFileName(new Uri(url).LocalPath));
        Directory.CreateDirectory(Path.GetDirectoryName(destPath)!);
        var bytes = await Http.GetByteArrayAsync(url);
        await File.WriteAllBytesAsync(destPath, bytes);
        return destPath;
    }

    /// <summary>
    /// Flash a downloaded binary to the device over USB serial using esptool.
    /// Requires esptool on PATH (pip install esptool, or Arduino's bundled esptool).
    /// The device must be on the given COM port; esptool triggers the ROM bootloader via DTR/RTS.
    /// </summary>
    public FlashResult FlashViaEsptool(string comPort, string binPath, int flashAddress = 0x10000)
    {
        var tool = FindEsptool();
        if (tool is null)
            return new FlashResult(false,
                "esptool not found on PATH. Install it with `pip install esptool`, or use the " +
                "esptool bundled with the Arduino ESP32 core, then retry. " +
                "Alternatively flash from the Arduino IDE.");

        if (!File.Exists(binPath))
            return new FlashResult(false, $"Firmware binary not found: {binPath}");

        // esptool --chip esp32s3 --port COMx --baud 921600 write_flash 0x10000 firmware.bin
        var args = $"--chip esp32s3 --port {comPort} --baud 921600 write_flash 0x{flashAddress:X} \"{binPath}\"";
        try
        {
            var psi = new ProcessStartInfo
            {
                FileName = tool.Value.FileName,
                Arguments = tool.Value.Prefix + args,
                RedirectStandardOutput = true,
                RedirectStandardError = true,
                UseShellExecute = false,
                CreateNoWindow = true,
            };
            using var proc = Process.Start(psi)!;
            var stdout = proc.StandardOutput.ReadToEnd();
            var stderr = proc.StandardError.ReadToEnd();
            proc.WaitForExit(120_000);
            bool ok = proc.HasExited && proc.ExitCode == 0;
            return new FlashResult(ok, stdout + stderr);
        }
        catch (Exception ex)
        {
            return new FlashResult(false, $"Flash failed: {ex.Message}");
        }
    }

    private static (string FileName, string Prefix)? FindEsptool()
    {
        // Prefer a native esptool.exe; fall back to `python -m esptool`.
        foreach (var exe in new[] { "esptool.exe", "esptool" })
            if (OnPath(exe)) return (exe, "");
        if (OnPath("python.exe") || OnPath("python")) return ("python", "-m esptool ");
        return null;
    }

    private static bool OnPath(string exe)
    {
        var paths = (Environment.GetEnvironmentVariable("PATH") ?? "").Split(Path.PathSeparator);
        return paths.Any(p => { try { return File.Exists(Path.Combine(p, exe)); } catch { return false; } });
    }

    /// <summary>True if <paramref name="candidate"/> is a higher dotted-numeric version than <paramref name="installed"/>.</summary>
    public static bool IsNewer(string candidate, string? installed)
    {
        if (string.IsNullOrWhiteSpace(installed)) return true;
        int[] Parse(string v) => v.TrimStart('v')
            .Split('.', '-')
            .Select(p => int.TryParse(p, out var n) ? n : 0)
            .ToArray();
        var a = Parse(candidate);
        var b = Parse(installed);
        for (int i = 0; i < Math.Max(a.Length, b.Length); i++)
        {
            int x = i < a.Length ? a[i] : 0;
            int y = i < b.Length ? b[i] : 0;
            if (x != y) return x > y;
        }
        return false;
    }
}
