using System.Management;
using System.Text.RegularExpressions;
using Microsoft.Win32;

namespace ESP32Companion.Transport;

/// <summary>One discovered serial port with whatever USB identity Windows knows.</summary>
public sealed record SerialPortInfo(string PortName, string? Description, string? HardwareId)
{
    /// <summary>USB VID as 4 hex chars (e.g. "303A"), or null for non-USB ports.</summary>
    public string? Vid => Extract(HardwareId, @"VID_([0-9A-Fa-f]{4})");
    /// <summary>USB PID as 4 hex chars, or null.</summary>
    public string? Pid => Extract(HardwareId, @"PID_([0-9A-Fa-f]{4})");

    private static string? Extract(string? s, string pattern)
    {
        if (s is null) return null;
        var m = Regex.Match(s, pattern);
        return m.Success ? m.Groups[1].Value.ToUpperInvariant() : null;
    }

    public override string ToString() =>
        Vid is null ? $"{PortName} — {Description}" : $"{PortName} — {Description} [VID {Vid} PID {Pid}]";
}

/// <summary>
/// Lists serial ports with their USB VID/PID. The primary source is the registry USB enumeration
/// (<c>HKLM\SYSTEM\CurrentControlSet\Enum\USB</c>), which maps USB VID/PID directly to a COM port
/// and, by living under the USB tree, naturally excludes Bluetooth virtual COM ports (which cause
/// slow, mis-binding probes). WMI and a bare port-name list are fallbacks.
/// </summary>
public static class SerialPortEnumerator
{
    public static IReadOnlyList<SerialPortInfo> List()
    {
        var byRegistry = ListFromRegistry();
        if (byRegistry.Count > 0) return byRegistry;

        var byWmi = ListFromWmi();
        if (byWmi.Count > 0) return byWmi;

        // Last resort: names only, no VID/PID (so filtered auto-detect can't match these).
        return System.IO.Ports.SerialPort.GetPortNames()
            .Select(p => new SerialPortInfo(p, null, null)).ToList();
    }

    /// <summary>USB serial ports from the registry: reliable, WMI-free, and Bluetooth-free.</summary>
    private static List<SerialPortInfo> ListFromRegistry()
    {
        var results = new List<SerialPortInfo>();
        try
        {
            using var usb = Registry.LocalMachine.OpenSubKey(@"SYSTEM\CurrentControlSet\Enum\USB");
            if (usb is null) return results;

            foreach (var vidPidName in usb.GetSubKeyNames()) // e.g. "VID_303A&PID_1001&MI_00"
            {
                using var vidPidKey = usb.OpenSubKey(vidPidName);
                if (vidPidKey is null) continue;
                foreach (var instanceName in vidPidKey.GetSubKeyNames())
                {
                    using var inst = vidPidKey.OpenSubKey(instanceName);
                    using var devParams = inst?.OpenSubKey("Device Parameters");
                    var portName = devParams?.GetValue("PortName") as string;
                    if (string.IsNullOrEmpty(portName)) continue;

                    var desc = (inst?.GetValue("FriendlyName") as string)
                               ?? (inst?.GetValue("DeviceDesc") as string);
                    desc = CleanDesc(desc);
                    results.Add(new SerialPortInfo(portName, desc, vidPidName));
                }
            }
        }
        catch { /* registry layout varies; fall back to WMI */ }
        return results;
    }

    private static List<SerialPortInfo> ListFromWmi()
    {
        var results = new List<SerialPortInfo>();
        try
        {
            using var searcher = new ManagementObjectSearcher(
                "SELECT Name, PNPDeviceID FROM Win32_PnPEntity WHERE PNPClass = 'Ports'");
            foreach (var o in searcher.Get())
            {
                var name = o["Name"]?.ToString() ?? "";
                var m = Regex.Match(name, @"\((COM\d+)\)");
                if (!m.Success) continue;
                var hwid = o["PNPDeviceID"]?.ToString();
                // Skip Bluetooth virtual serial ports — never the ESP32 board.
                if (hwid is not null && hwid.StartsWith("BTHENUM", StringComparison.OrdinalIgnoreCase)) continue;
                results.Add(new SerialPortInfo(m.Groups[1].Value,
                    Regex.Replace(name, @"\s*\(COM\d+\)", "").Trim(), hwid));
            }
        }
        catch { /* WMI unavailable */ }
        return results;
    }

    private static string? CleanDesc(string? s)
    {
        if (string.IsNullOrWhiteSpace(s)) return s;
        // Registry FriendlyName is like "USB Serial Device (COM4)"; drop the "(COMx)" tail.
        return Regex.Replace(s, @"\s*\(COM\d+\)", "").Trim();
    }

    /// <summary>
    /// Candidate ports for auto-detect. When <paramref name="vidPidFilters"/> is non-empty, ONLY
    /// ports whose USB VID/PID matches are returned — unrelated ports (a Bluetooth COM, a mouse
    /// dongle, another app's device) are never opened. There is intentionally NO fall-back to
    /// "probe everything": a board with an unlisted VID should be selected by setting its COM port
    /// explicitly in Settings. An empty filter list means "probe every port".
    /// </summary>
    public static IReadOnlyList<SerialPortInfo> CandidatesFor(IReadOnlyList<string> vidPidFilters)
    {
        var all = List();
        if (vidPidFilters.Count == 0) return all;
        return all.Where(p => Matches(p, vidPidFilters)).ToList();
    }

    public static bool Matches(SerialPortInfo p, IReadOnlyList<string> vidPidFilters)
    {
        var hw = (p.HardwareId ?? "").Replace("&", "");
        foreach (var f in vidPidFilters)
        {
            var needle = f.Replace(":", "").Replace("VID_", "").Replace("PID_", "");
            if (hw.Contains(needle, StringComparison.OrdinalIgnoreCase) ||
                $"{p.Vid}{p.Pid}".Contains(needle, StringComparison.OrdinalIgnoreCase))
                return true;
            if (p.Vid is not null && f.Contains(p.Vid, StringComparison.OrdinalIgnoreCase))
                return true;
        }
        return false;
    }
}
