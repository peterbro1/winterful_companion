using System.Diagnostics;

namespace ESP32Companion.Integrations;

/// <summary>
/// Owns the optional integrations and runs each enabled one on its own cadence from a single
/// background thread. Keeps the core app decoupled: integrations are registered here and
/// nothing else needs to know they exist.
/// </summary>
public sealed class IntegrationHost : IDisposable
{
    private readonly List<IIntegration> _integrations;
    private readonly Dictionary<IIntegration, Stopwatch> _timers = new();
    private Thread? _worker;
    private volatile bool _running;

    public IReadOnlyList<IIntegration> Integrations => _integrations;

    public IntegrationHost(IEnumerable<IIntegration> integrations)
    {
        _integrations = integrations.ToList();
        foreach (var i in _integrations) _timers[i] = Stopwatch.StartNew();
    }

    public void Start()
    {
        if (_running) return;
        _running = true;
        _worker = new Thread(Loop) { IsBackground = true, Name = "IntegrationHost" };
        _worker.Start();
    }

    private void Loop()
    {
        // Fire each enabled integration once on startup, then on its interval.
        foreach (var i in _integrations) SafeRefresh(i, force: true);

        while (_running)
        {
            Thread.Sleep(1000);
            foreach (var i in _integrations)
            {
                if (!i.Enabled) continue;
                if (_timers[i].Elapsed >= i.Interval) SafeRefresh(i, force: false);
            }
        }
    }

    private void SafeRefresh(IIntegration i, bool force)
    {
        if (!force && !i.Enabled) return;
        try { if (i.Enabled) i.Refresh(); }
        catch { /* integrations must not crash the host */ }
        finally { _timers[i].Restart(); }
    }

    public void Stop()
    {
        _running = false;
        _worker?.Join(1500);
    }

    public void Dispose()
    {
        Stop();
        foreach (var i in _integrations) { try { i.Dispose(); } catch { } }
    }
}
