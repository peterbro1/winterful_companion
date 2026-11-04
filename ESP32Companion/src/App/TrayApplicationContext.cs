using System.Drawing;
using System.Windows.Forms;
using ESP32Companion.Firmware;
using ESP32Companion.Models;
using ESP32Companion.UI;

namespace ESP32Companion.App;

/// <summary>
/// The tray application: a NotifyIcon with a context menu, the live service, and the config
/// window. Keeps a minimal footprint — no main window, everything runs from the tray.
/// </summary>
public sealed class TrayApplicationContext : ApplicationContext
{
    private readonly NotifyIcon _icon;
    private CompanionService _service;
    private ConfigForm? _configForm;
    private AppConfig _config;

    /// <param name="updated">Started by a self-update: say so once the tray icon is up.</param>
    public TrayApplicationContext(bool updated = false)
    {
        _ = _ui.Handle;  // create the marshalling window now, on the UI thread

        // A second launch of the exe sets this event: open Settings (see Program.Main).
        var showSettings = new EventWaitHandle(false, EventResetMode.AutoReset, Program.ShowSettingsEvent);
        ThreadPool.RegisterWaitForSingleObject(showSettings, (_, _) => RunOnUi(ShowConfig), null, Timeout.Infinite, executeOnlyOnce: false);

        _config = AppConfig.Load();
        _service = CreateService(_config);

        _icon = new NotifyIcon
        {
            Icon = AppIcon.Tray,
            Visible = true,
            Text = "ESP32 Companion",
        };
        _icon.DoubleClick += (_, _) => ShowConfig();
        _icon.ContextMenuStrip = BuildMenu();

        _service.Start();

        if (updated)
            _icon.ShowBalloonTip(4000, "ESP32 Companion", $"Updated to v{GitHubReleases.AppVersion}.", ToolTipIcon.Info);
    }

    private CompanionService CreateService(AppConfig config)
    {
        var svc = new CompanionService(config);
        svc.Log += AppLog.Write;
        svc.StatusChanged += s => AppLog.Write($"[link] {s}");
        svc.DialStatusChanged += () => AppLog.Write($"[dial] {svc.DialStatusText}");
        svc.StatusChanged += s => RunOnUi(() => { _icon.Text = Truncate($"ESP32 Companion — {s}", 63); });
        svc.Notification += (t, m) => RunOnUi(() => _icon.ShowBalloonTip(3000, t, m, ToolTipIcon.Info));
        svc.ShowConfigRequested += () => RunOnUi(ShowConfig);
        // A newer app has been installed and started; it waits for this one to exit.
        svc.AppUpdateInstalled += _ => RunOnUi(ExitThread);
        return svc;
    }

    private ContextMenuStrip BuildMenu()
    {
        var menu = new ContextMenuStrip();
        menu.Opening += (_, _) => RebuildMenu(menu);
        RebuildMenu(menu);
        return menu;
    }

    private void RebuildMenu(ContextMenuStrip menu)
    {
        menu.Items.Clear();

        var status = new ToolStripMenuItem(_service.DeviceStatus) { Enabled = false };
        menu.Items.Add(status);
        if (_service.DialStatusText is { } dial)
            menu.Items.Add(new ToolStripMenuItem(dial) { Enabled = false });
        menu.Items.Add(new ToolStripSeparator());

        var update = new ToolStripMenuItem(_service.UpdatingFirmware ? "Updating Dial firmware…" : "Update Dial firmware")
        {
            Enabled = _service.CanUpdateDevice,
            ToolTipText = DeviceFirmwareUpdater.Embedded is { } fw ? $"Built-in firmware: {fw.Version}" : null,
        };
        update.Click += (_, _) => _service.UpdateDeviceNow();
        menu.Items.Add(update);

        var config = new ToolStripMenuItem("Settings…");
        config.Click += (_, _) => ShowConfig();
        menu.Items.Add(config);

        var startup = new ToolStripMenuItem("Start with Windows") { Checked = _config.StartWithWindows, CheckOnClick = true };
        startup.Click += (_, _) =>
        {
            _config.StartWithWindows = startup.Checked;
            Startup.StartupManager.Set(_config.StartWithWindows);
            _config.Save();
        };
        menu.Items.Add(startup);

        menu.Items.Add(new ToolStripSeparator());

        var exit = new ToolStripMenuItem("Exit");
        exit.Click += (_, _) => ExitThread();
        menu.Items.Add(exit);
    }

    private void ShowConfig()
    {
        if (_configForm is { IsDisposed: false })
        {
            _configForm.WindowState = FormWindowState.Normal;
            _configForm.Activate();
            return;
        }
        _configForm = new ConfigForm(_config, _service);
        _configForm.Saved += OnConfigSaved;
        _configForm.Show();
    }

    private void OnConfigSaved(AppConfig newConfig)
    {
        // Persist, then restart the service so every config-derived component picks up changes.
        try
        {
            newConfig.Save();
            AppLog.Write($"Settings saved to {AppConfig.DefaultPath} (Wi-Fi {(newConfig.Wifi.Ssid.Length > 0 ? "set" : "empty")}, " +
                         $"pager server {(newConfig.Pager.ServerUrl.Length > 0 ? newConfig.Pager.ServerUrl : "empty")})");
        }
        catch (Exception ex)
        {
            AppLog.Write($"Saving settings failed: {ex}");
            MessageBox.Show($"Couldn't save the settings: {ex.Message}", "Dial Companion",
                MessageBoxButtons.OK, MessageBoxIcon.Error);
            return;
        }
        _config = newConfig;

        _service.Dispose();
        _service = CreateService(_config);
        _service.Start();
        _icon.ShowBalloonTip(2500, "Settings saved", "The Dial gets them as soon as it's connected.", ToolTipIcon.Info);
    }

    // Service events arrive on serial / timer threads. Windows must only be created and touched on
    // the UI thread (a Settings window opened from the Dial's long press on the serial thread had no
    // message loop and didn't respond), so everything is posted through this hidden control, whose
    // handle is created on the UI thread in the constructor.
    private readonly Control _ui = new();

    private void RunOnUi(Action action)
    {
        if (_ui.IsHandleCreated && !_ui.IsDisposed)
        {
            try { _ui.BeginInvoke(action); return; } catch (ObjectDisposedException) { return; }
        }
        action();
    }

    private static string Truncate(string s, int max) => s.Length <= max ? s : s[..max];

    protected override void Dispose(bool disposing)
    {
        if (disposing)
        {
            try { _service.Dispose(); } catch { }
            _icon.Visible = false;
            _icon.Dispose();
            _ui.Dispose();
        }
        base.Dispose(disposing);
    }
}
