using System.Text.Json;
using System.Windows.Forms;
using ESP32Companion.App;
using ESP32Companion.Models;
using ESP32Companion.Transport;

namespace ESP32Companion.UI;

/// <summary>
/// Settings window. A PropertyGrid edits the whole <see cref="AppConfig"/> tree (serial,
/// monitoring, display, integrations, firmware, the Launch-menu shortcuts, and the input→action
/// bindings via its collection editor), plus a small toolbar for port detection and a live
/// sensor readout. Edits apply to a clone; <b>Save</b> raises <see cref="Saved"/>.
/// </summary>
public sealed class ConfigForm : Form
{
    private readonly CompanionService _service;
    private readonly AppConfig _working;
    private readonly PropertyGrid _grid;
    private readonly Label _info;

    /// <summary>Raised with the edited config when the user saves.</summary>
    public event Action<AppConfig>? Saved;

    public ConfigForm(AppConfig config, CompanionService service)
    {
        _service = service;
        _working = Clone(config);

        Text = "ESP32 Companion — Settings";
        Width = 560;
        Height = 620;
        StartPosition = FormStartPosition.CenterScreen;
        MinimizeBox = false;

        _grid = new PropertyGrid
        {
            Dock = DockStyle.Fill,
            SelectedObject = _working,
            PropertySort = PropertySort.Categorized,
            ToolbarVisible = true,
        };

        var toolbar = new FlowLayoutPanel { Dock = DockStyle.Top, Height = 36, Padding = new Padding(4) };
        toolbar.Controls.Add(Button("Detect ports", (_, _) => DetectPorts()));
        toolbar.Controls.Add(Button("Live stats", (_, _) => ShowLiveStats()));

        _info = new Label { Dock = DockStyle.Bottom, Height = 68, Padding = new Padding(6), AutoEllipsis = true };
        UpdateInfo();

        var buttons = new FlowLayoutPanel
        {
            Dock = DockStyle.Bottom, Height = 40, FlowDirection = FlowDirection.RightToLeft, Padding = new Padding(4),
        };
        buttons.Controls.Add(Button("Cancel", (_, _) => Close()));
        var save = Button("Save", (_, _) => { Saved?.Invoke(Clone(_working)); Close(); });
        save.Font = new System.Drawing.Font(save.Font, System.Drawing.FontStyle.Bold);
        buttons.Controls.Add(save);

        Controls.Add(_grid);
        Controls.Add(toolbar);
        Controls.Add(buttons);
        Controls.Add(_info);

        // Keep the status line live instead of a stale snapshot.
        _service.StatusChanged += OnServiceStatus;
        _service.DialStatusChanged += OnDialStatus;
        FormClosed += (_, _) =>
        {
            _service.StatusChanged -= OnServiceStatus;
            _service.DialStatusChanged -= OnDialStatus;
        };
    }

    private void OnServiceStatus(string _) => OnDialStatus();

    private void OnDialStatus()
    {
        if (IsDisposed) return;
        try { BeginInvoke(new Action(UpdateInfo)); } catch { }
    }

    private void UpdateInfo()
    {
        _info.Text =
            $"Device: {_service.DeviceStatus}\n" +
            (_service.DialStatusText is { } dial ? dial + "\n" : "") +
            $"Monitor: {_service.MonitorBackend}";
    }

    private void DetectPorts()
    {
        var ports = SerialPortEnumerator.List();
        var text = ports.Count == 0
            ? "No serial ports found."
            : string.Join("\n", ports.Select(p => p.ToString()));
        MessageBox.Show(this, text, "Detected serial ports", MessageBoxButtons.OK, MessageBoxIcon.Information);
    }

    private void ShowLiveStats()
    {
        var s = _service.SampleStats();
        MessageBox.Show(this,
            $"CPU load: {s.CpuLoad}%\n" +
            $"GPU load: {s.GpuLoad?.ToString() ?? "n/a"}%   temp: {s.GpuTemp?.ToString() ?? "n/a"}°C\n" +
            $"RAM: {s.RamUsedGb:0.0}/{s.RamTotalGb:0.0} GB ({s.RamLoad}%)\n\n" +
            $"Backend: {_service.MonitorBackend}",
            "Live system stats", MessageBoxButtons.OK, MessageBoxIcon.Information);
    }

    private static Button Button(string text, EventHandler onClick)
    {
        var b = new Button { Text = text, AutoSize = true };
        b.Click += onClick;
        return b;
    }

    private static AppConfig Clone(AppConfig c) =>
        JsonSerializer.Deserialize<AppConfig>(JsonSerializer.Serialize(c))!;
}
