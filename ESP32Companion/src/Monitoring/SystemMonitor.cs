using System.Diagnostics;
using System.Runtime.InteropServices;
using ESP32Companion.Models;
using LibreHardwareMonitor.Hardware;

namespace ESP32Companion.Monitoring;

/// <summary>
/// System sensor sampler. Prefers LibreHardwareMonitor (CPU/GPU/RAM load + GPU temperature);
/// if it can't initialize (or is disabled in config) it falls back to a lighter path built on
/// <see cref="PerformanceCounter"/> and the Win32 memory-status API — load only, no temperatures.
///
/// NOTE: LibreHardwareMonitor reports more temperature sensors when the app runs elevated.
/// Unprivileged, CPU/GPU load and RAM are reliable; CPU temperature is not (it reads 0 without a
/// kernel driver), so it isn't sampled. See LIMITATIONS.md.
/// </summary>
public sealed class SystemMonitor : ISystemMonitor
{
    private readonly Computer? _computer;
    private readonly UpdateVisitor _visitor = new();

    private readonly PerformanceCounter? _cpuCounter;

    public string Backend { get; }

    public SystemMonitor(MonitoringConfig cfg)
    {
        if (cfg.UseLibreHardwareMonitor)
        {
            try
            {
                _computer = new Computer
                {
                    IsCpuEnabled = true,
                    IsGpuEnabled = true,
                    IsMemoryEnabled = true,
                };
                _computer.Open();
                Backend = "LibreHardwareMonitor";
                return;
            }
            catch
            {
                _computer = null; // fall through to PerformanceCounter
            }
        }

        try
        {
            _cpuCounter = new PerformanceCounter("Processor", "% Processor Time", "_Total");
            _cpuCounter.NextValue(); // first read primes the counter
        }
        catch { _cpuCounter = null; }
        Backend = "PerformanceCounter";
    }

    public StatsMessage Sample()
    {
        try
        {
            return _computer is not null ? SampleLhm(_computer) : SampleFallback();
        }
        catch
        {
            return new StatsMessage(); // never throw out of a sampler
        }
    }

    private StatsMessage SampleLhm(Computer computer)
    {
        computer.Accept(_visitor);
        var s = new StatsMessage();

        foreach (var hw in computer.Hardware)
        {
            switch (hw.HardwareType)
            {
                case HardwareType.Cpu:
                    s.CpuLoad = FindLoad(hw, "CPU Total") ?? s.CpuLoad;
                    break;
                case HardwareType.GpuNvidia:
                case HardwareType.GpuAmd:
                case HardwareType.GpuIntel:
                    s.GpuLoad ??= FindLoad(hw, "GPU Core", "D3D 3D");
                    s.GpuTemp ??= FindTemp(hw, "GPU Core", "GPU Hot Spot");
                    break;
                case HardwareType.Memory:
                    s.RamLoad = FindLoad(hw, "Memory") ?? s.RamLoad;
                    var used = FindData(hw, "Memory Used");
                    var avail = FindData(hw, "Memory Available");
                    if (used is not null) s.RamUsedGb = used.Value;
                    if (used is not null && avail is not null) s.RamTotalGb = used.Value + avail.Value;
                    break;
            }
        }

        // Backfill memory totals from the OS if the sensor path was empty.
        if (s.RamTotalGb <= 0 && TryGetMemory(out var totalGb, out var usedGb, out var load))
        {
            s.RamTotalGb = totalGb; s.RamUsedGb = usedGb; s.RamLoad = load;
        }
        return s;
    }

    private StatsMessage SampleFallback()
    {
        var s = new StatsMessage();
        if (_cpuCounter is not null)
        {
            try { s.CpuLoad = Math.Round(_cpuCounter.NextValue(), 1); } catch { }
        }
        if (TryGetMemory(out var totalGb, out var usedGb, out var load))
        {
            s.RamTotalGb = totalGb; s.RamUsedGb = usedGb; s.RamLoad = load;
        }
        // No GPU / temperature sensors in the fallback path.
        return s;
    }

    private static double? FindLoad(IHardware hw, params string[] names)
        => FindSensor(hw, SensorType.Load, names);

    private static double? FindTemp(IHardware hw, params string[] names)
        => FindSensor(hw, SensorType.Temperature, names);

    private static double? FindData(IHardware hw, params string[] names)
        => FindSensor(hw, SensorType.Data, names);

    private static double? FindSensor(IHardware hw, SensorType type, string[] names)
    {
        // First try the preferred names in order, then any sensor of that type.
        foreach (var name in names)
            foreach (var sensor in hw.Sensors)
                if (sensor.SensorType == type && sensor.Value.HasValue &&
                    string.Equals(sensor.Name, name, StringComparison.OrdinalIgnoreCase))
                    return Math.Round(sensor.Value.Value, 1);

        foreach (var sensor in hw.Sensors)
            if (sensor.SensorType == type && sensor.Value.HasValue)
                return Math.Round(sensor.Value.Value, 1);
        return null;
    }

    // ---- Win32 memory status (fallback + backfill) ----------------------

    [StructLayout(LayoutKind.Sequential)]
    private struct MemoryStatusEx
    {
        public uint dwLength;
        public uint dwMemoryLoad;
        public ulong ullTotalPhys;
        public ulong ullAvailPhys;
        public ulong ullTotalPageFile;
        public ulong ullAvailPageFile;
        public ulong ullTotalVirtual;
        public ulong ullAvailVirtual;
        public ulong ullAvailExtendedVirtual;
    }

    [DllImport("kernel32.dll", SetLastError = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool GlobalMemoryStatusEx(ref MemoryStatusEx lpBuffer);

    private static bool TryGetMemory(out double totalGb, out double usedGb, out double loadPercent)
    {
        totalGb = usedGb = loadPercent = 0;
        var m = new MemoryStatusEx { dwLength = (uint)Marshal.SizeOf<MemoryStatusEx>() };
        if (!GlobalMemoryStatusEx(ref m)) return false;
        const double g = 1024.0 * 1024 * 1024;
        totalGb = Math.Round(m.ullTotalPhys / g, 2);
        usedGb = Math.Round((m.ullTotalPhys - m.ullAvailPhys) / g, 2);
        loadPercent = m.dwMemoryLoad;
        return true;
    }

    public void Dispose()
    {
        try { _computer?.Close(); } catch { }
        try { _cpuCounter?.Dispose(); } catch { }
    }

    /// <summary>Walks LibreHardwareMonitor's tree, calling Update() on every (sub)hardware node.</summary>
    private sealed class UpdateVisitor : IVisitor
    {
        public void VisitComputer(IComputer computer) => computer.Traverse(this);
        public void VisitHardware(IHardware hardware)
        {
            hardware.Update();
            foreach (var sub in hardware.SubHardware) sub.Accept(this);
        }
        public void VisitSensor(ISensor sensor) { }
        public void VisitParameter(IParameter parameter) { }
    }
}
