using ESP32Companion.Models;

namespace ESP32Companion.Monitoring;

/// <summary>Samples system sensors into a <see cref="StatsMessage"/>.</summary>
public interface ISystemMonitor : IDisposable
{
    /// <summary>Read the current CPU/GPU/RAM load and temperatures. Never throws; missing values are null.</summary>
    StatsMessage Sample();

    /// <summary>Short description of the backend in use (for diagnostics/UI).</summary>
    string Backend { get; }
}
