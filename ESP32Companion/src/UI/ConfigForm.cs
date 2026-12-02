using System.ComponentModel;
using System.Diagnostics;
using System.Drawing;
using System.Text.Json;
using System.Windows.Forms;
using ESP32Companion.App;
using ESP32Companion.Models;
using ESP32Companion.Transport;
using Shortcut = ESP32Companion.Models.Shortcut;

namespace ESP32Companion.UI;

/// <summary>
/// Settings window. Tabs with plain fields for what people actually change (Wi-Fi, weather city,
/// pager, the dog's reminders, Steam friends, shortcuts, NFC tags, updates), and an Advanced tab with
/// a PropertyGrid over the whole <see cref="AppConfig"/> (serial, monitoring, bindings, ...).
/// Edits apply to a clone; the fields and the grid are synced when you switch tabs, and
/// <b>Save</b> raises <see cref="Saved"/>.
/// </summary>
public sealed class ConfigForm : Form
{
    private readonly CompanionService _service;
    private readonly AppConfig _working;
    private readonly TabControl _tabs = new() { Dock = DockStyle.Fill };
    private readonly PropertyGrid _grid;
    private readonly Label _info;

    // General
    private readonly CheckBox _startup = new() { Text = "Start with Windows", AutoSize = true };
    private readonly TextBox _ssid = Field();
    private readonly TextBox _password = Field(password: true);
    private readonly CheckBox _weatherOn = new() { Text = "Show the weather on the Dial's clock", AutoSize = true };
    private readonly TextBox _city = Field();
    private readonly ComboBox _units = new() { DropDownStyle = ComboBoxStyle.DropDownList, Width = 140 };

    // Pager
    private readonly CheckBox _pagerOn = new() { Text = "Pager on", AutoSize = true };
    private readonly TextBox _pagerUrl = Field();
    private readonly TextBox _group = Field();
    private readonly TextBox _name = Field();
    private readonly TextBox _dialName = Field();
    private readonly Label _dialNameHint = new() { AutoSize = true, ForeColor = SystemColors.GrayText, MaximumSize = new Size(560, 0) };
    private readonly Label _pagerTest = new() { AutoSize = true, ForeColor = SystemColors.GrayText };

    // Dog & Dial
    private readonly CheckBox _petOn = new() { Text = "Stand-up and water reminders", AutoSize = true };
    private readonly NumericUpDown _stand = Minutes();
    private readonly NumericUpDown _water = Minutes();
    private readonly CheckBox _quiet = new() { Text = "Quiet hours: no beeps", AutoSize = true };
    private readonly NumericUpDown _quietFrom = Hour(), _quietTo = Hour();
    private readonly CheckBox _bluetooth = new() { Text = "Bluetooth media remote when this app isn't running", AutoSize = true };
    private static readonly string[] ScreenNames = { "Clock", "Volume", "Mic", "Media", "Launch", "Friends", "Dog" };
    private readonly CheckBox[] _screens = ScreenNames.Select(n => new CheckBox { Text = n, AutoSize = true }).ToArray();
    private readonly CheckBox _ledsOn = new() { Text = "LEDs on", AutoSize = true };
    private readonly NumericUpDown _ledBright = new() { Minimum = 1, Maximum = 100, Increment = 5, Width = 56 };

    // Friends
    private readonly TextBox _steamKey = Field(password: true);
    private readonly TextBox _steamId = Field();
    private readonly DataGridView _servers = Grid();

    // Lists
    private readonly DataGridView _shortcuts = Grid();
    private readonly DataGridView _nfc = Grid();

    // Updates
    private readonly CheckBox _autoApp = new() { Text = "Update this app automatically", AutoSize = true };
    private readonly CheckBox _autoDial = new() { Text = "Update the Dial's firmware automatically", AutoSize = true };
    private readonly Label _versions = new() { AutoSize = true };
    private readonly Button _updateDial;

    /// <summary>Raised with the edited config when the user saves.</summary>
    public event Action<AppConfig>? Saved;

    public ConfigForm(AppConfig config, CompanionService service)
    {
        _service = service;
        _working = Clone(config);

        Text = "Dial Companion — Settings";
        Icon = AppIcon.Window;
        Font = new Font("Segoe UI", 9f);
        Width = 640;
        Height = 600;
        MinimumSize = new Size(520, 480);
        StartPosition = FormStartPosition.CenterScreen;
        MinimizeBox = false;

        _units.Items.AddRange(new object[] { "Celsius", "Fahrenheit" });
        _updateDial = Button("Update Dial firmware now", (_, _) => { _service.UpdateDeviceNow(); _updateDial!.Enabled = false; });

        _tabs.TabPages.Add(GeneralTab());
        _tabs.TabPages.Add(PagerTab());
        _tabs.TabPages.Add(DogTab());
        _tabs.TabPages.Add(FriendsTab());
        _tabs.TabPages.Add(ListTab("Shortcuts", _shortcuts,
            "The Dial's Launch menu: turn to pick, press to open. The first 8 are shown. Target is a " +
            "program name (chrome), a full path, a folder or a web address.",
            Button("Add program…", (_, _) => AddProgram())));
        _tabs.TabPages.Add(ListTab("NFC tags", _nfc,
            "Tap a tag on the Dial and it appears here as \"New tag\". Give it a name and a Target " +
            "(a program, path, folder or web address) and tapping it opens that."));
        _tabs.TabPages.Add(UpdatesTab());

        _grid = new PropertyGrid { Dock = DockStyle.Fill, SelectedObject = _working, PropertySort = PropertySort.Categorized };
        var advanced = new TabPage("Advanced") { Padding = new Padding(6) };
        advanced.Controls.Add(_grid);
        advanced.Controls.Add(Hint("Everything, including the knob/button bindings per Dial menu and the serial port. " +
                                   "Expand a section with its arrow.", DockStyle.Top));
        _tabs.TabPages.Add(advanced);

        // Fields and the grid edit the same object: copy fields in before leaving a tab, and back out
        // when arriving, so edits made in either place survive.
        _tabs.Deselecting += (_, _) => StoreFields();
        _tabs.Selected += (_, _) => { LoadFields(); _grid.Refresh(); };

        _info = new Label { Dock = DockStyle.Bottom, Height = 54, Padding = new Padding(8, 4, 8, 0), AutoEllipsis = true };
        var buttons = new FlowLayoutPanel
        {
            Dock = DockStyle.Bottom, Height = 42, FlowDirection = FlowDirection.RightToLeft, Padding = new Padding(6),
        };
        buttons.Controls.Add(Button("Cancel", (_, _) => Close()));
        var save = Button("Save", (_, _) => SaveAndClose());
        save.Font = new Font(save.Font, FontStyle.Bold);
        buttons.Controls.Add(save);
        AcceptButton = save;

        Controls.Add(_tabs);
        Controls.Add(buttons);
        Controls.Add(_info);

        LoadFields();
        UpdateInfo();

        // Keep the status line live instead of a stale snapshot.
        _service.StatusChanged += OnServiceStatus;
        _service.DialStatusChanged += OnDialStatus;
        FormClosed += (_, _) =>
        {
            _service.StatusChanged -= OnServiceStatus;
            _service.DialStatusChanged -= OnDialStatus;
        };
    }

    // ---- tabs ----------------------------------------------------------

    private TabPage GeneralTab()
    {
        var t = Page("General");
        var useThis = Button("Use this PC's network", async (_, _) => await UseThisPcsNetwork());
        t.Add(_startup);
        t.Section("Wi-Fi (for the Dial)");
        t.Hint("With Wi-Fi the Dial keeps the time and weather with the PC off, can page friends, and updates itself.");
        t.Row("Network", _ssid, useThis);
        t.Row("Password", _password);
        t.Section("Weather");
        t.Add(_weatherOn);
        t.Row("City", _city);
        t.Row("Units", _units);
        t.Section("Troubleshooting");
        t.Buttons(Button("Detect ports", (_, _) => DetectPorts()), Button("Live stats", (_, _) => ShowLiveStats()));
        return t.Tab;
    }

    private TabPage PagerTab()
    {
        var t = Page("Pager");
        t.Hint("Press the knob in the Dial's Friends menu to send \"wanna play?\" to everyone with the same group " +
               "code. Pages go through your pager server (PagerServer in the project, behind a Cloudflare tunnel).");
        t.Add(_pagerOn);
        t.Row("Server address", _pagerUrl, Button("Test", async (_, _) => await TestPagerServer()));
        t.Add(_pagerTest);
        t.Row("Group code", _group,
            Button("Copy", (_, _) => { if (_group.Text.Length > 0) Clipboard.SetText(_group.Text); }),
            Button("New code", (_, _) => _group.Text = PagerConfig.NewGroup()));
        t.Hint("Share the group code with your friends; it's the group's password.");
        t.Row("Your name", _name);
        t.Row("This dial's name", _dialName);
        t.Add(_dialNameHint);
        return t.Tab;
    }

    private TabPage DogTab()
    {
        var t = Page("Dog & Dial");
        t.Section("Screens");
        t.Hint("Swiping on the Dial goes through the screens ticked here. Pages from friends show full screen either way.");
        var screens = new FlowLayoutPanel { AutoSize = true, WrapContents = true, Margin = new Padding(0, 0, 0, 6) };
        screens.Controls.AddRange(_screens);
        t.Add(screens);
        t.Section("Reminders");
        t.Add(_petOn);
        t.Row("Stand up after", _stand, new Label { Text = "minutes at the PC", AutoSize = true, Anchor = AnchorStyles.Left });
        t.Row("Drink water every", _water, new Label { Text = "minutes at the PC", AutoSize = true, Anchor = AnchorStyles.Left });
        t.Hint("Press the knob when the dog asks to say it's done. Breaks and petting (tap the screen) keep it happy.");
        t.Section("Quiet hours");
        t.Add(_quiet);
        t.Row("From", _quietFrom, new Label { Text = ":00   to", AutoSize = true, Anchor = AnchorStyles.Left }, _quietTo,
              new Label { Text = ":00", AutoSize = true, Anchor = AnchorStyles.Left });
        t.Hint("Pages and reminders still show on the screen, silently; a page nobody answered stays on the Dial " +
               "as \"paged at ...\" until you touch it.");
        t.Section("Bluetooth");
        t.Add(_bluetooth);
        t.Hint("Pair \"M5 Dial\" (a CrowPanel shows up as \"Dog Dial\") from a laptop, Mac or phone; Volume and Media " +
               "then control it whenever this app isn't connected.");
        t.Section("LEDs");
        t.Add(_ledsOn);
        t.Row("Brightness", _ledBright, new Label { Text = "%", AutoSize = true, Anchor = AnchorStyles.Left });
        t.Hint("Only the CrowPanel has LEDs (the M5 Dial has none). They stay off unless something needs you: " +
               "green while a friend's page is up, a gold flash when a friend is in, slow amber for a page you " +
               "missed, blue while an update installs. Dimmer in quiet hours.");
        return t.Tab;
    }

    private TabPage FriendsTab()
    {
        var t = Page("Friends");
        t.Hint("The Dial's Friends menu shows which Steam friends are online and what they're playing, plus your game servers.");
        var link = new LinkLabel { Text = "Get a free Steam Web API key", AutoSize = true };
        link.LinkClicked += (_, _) => Open("https://steamcommunity.com/dev/apikey");
        t.Row("Steam API key", _steamKey, link);
        t.Row("Your Steam ID", _steamId);
        t.Hint("Your 64-bit Steam ID (17 digits, e.g. from your profile URL). Your friends list must be public.");
        t.Section("Game servers");
        t.Hint("Kind is minecraft or source (CS2, TF2, Rust, ...). Port: 25565 for Minecraft, usually 27015 for Source.");
        _servers.Height = 160;
        _servers.Dock = DockStyle.None;
        _servers.Anchor = AnchorStyles.Left | AnchorStyles.Right | AnchorStyles.Top;
        t.Add(_servers, fill: true);
        return t.Tab;
    }

    private static TabPage ListTab(string title, DataGridView grid, string hint, params Control[] extra)
    {
        var tab = new TabPage(title) { Padding = new Padding(8) };
        tab.Controls.Add(grid);
        if (extra.Length > 0)
        {
            var bar = new FlowLayoutPanel { Dock = DockStyle.Bottom, Height = 36 };
            bar.Controls.AddRange(extra);
            tab.Controls.Add(bar);
        }
        tab.Controls.Add(Hint(hint, DockStyle.Top));
        return tab;
    }

    private TabPage UpdatesTab()
    {
        var t = Page("Updates");
        t.Add(_autoApp);
        t.Add(_autoDial);
        t.Hint("Updates come from the project's GitHub releases. The app checks every few hours; the Dial also " +
               "updates itself over Wi-Fi when the PC is off.");
        t.Add(_versions);
        t.Buttons(_updateDial);
        return t.Tab;
    }

    // ---- fields <-> config ---------------------------------------------

    private void LoadFields()
    {
        var c = _working;
        _startup.Checked = c.StartWithWindows;
        _ssid.Text = c.Wifi.Ssid;
        _password.Text = c.Wifi.Password;
        _weatherOn.Checked = c.Integrations.Weather.Enabled;
        _city.Text = c.Integrations.Weather.City;
        _units.SelectedIndex = string.Equals(c.Integrations.Weather.Units, "fahrenheit", StringComparison.OrdinalIgnoreCase) ? 1 : 0;

        _pagerOn.Checked = c.Pager.Enabled;
        _pagerUrl.Text = c.Pager.ServerUrl;
        _group.Text = c.Pager.Group;
        _name.Text = c.Pager.Name;
        var dial = _service.Link.Device;
        _dialName.Enabled = dial?.Id is { Length: > 0 };
        _dialName.Text = dial?.Id is { Length: > 0 } id && c.Pager.DialNames.TryGetValue(id, out var own) ? own : "";
        _dialNameHint.Text = _dialName.Enabled
            ? $"Only for the dial connected now ({dial!.Dev}). Leave it empty to use your name; handy with two dials on one PC."
            : "Connect a dial to give it a name of its own (handy with two dials on one PC).";

        bool[] screens = { c.Screens.Clock, c.Screens.Volume, c.Screens.Mic, c.Screens.Media, c.Screens.Launch, c.Screens.Friends, c.Screens.Dog };
        for (int i = 0; i < _screens.Length; i++) _screens[i].Checked = screens[i];
        _ledsOn.Checked = c.Leds.Enabled;
        _ledBright.Value = Math.Clamp(c.Leds.Brightness, 1, 100);

        _petOn.Checked = c.Pet.Enabled;
        _stand.Value = Math.Clamp(c.Pet.StandUpMinutes, (int)_stand.Minimum, (int)_stand.Maximum);
        _water.Value = Math.Clamp(c.Pet.WaterMinutes, (int)_water.Minimum, (int)_water.Maximum);
        _bluetooth.Checked = c.Bluetooth.Enabled;
        _quiet.Checked = c.Pet.QuietHours;
        _quietFrom.Value = Math.Clamp(c.Pet.QuietFrom, 0, 23);
        _quietTo.Value = Math.Clamp(c.Pet.QuietTo, 0, 23);

        _steamKey.Text = c.Friends.SteamApiKey;
        _steamId.Text = c.Friends.SteamId;

        // The grids edit the config's own lists (BindingList wraps, it doesn't copy).
        Bind(_servers, c.Friends.Servers);
        Bind(_shortcuts, c.Shortcuts);
        Bind(_nfc, c.NfcTags);

        _autoApp.Checked = c.Updates.AutoUpdateApp;
        _autoDial.Checked = c.Updates.AutoUpdateDevice;
        var repo = c.Updates.EffectiveRepo;
        _versions.Text =
            $"This app: {Application.ProductVersion.Split('+')[0]}     Dial firmware: {_service.Link.Device?.Fw ?? "not connected"}\n" +
            $"Releases from: {(repo.Length > 0 ? "github.com/" + repo : "(none — set Updates > GitHubRepo under Advanced)")}";
        _updateDial.Enabled = _service.CanUpdateDevice;
    }

    private void StoreFields()
    {
        foreach (var g in new[] { _servers, _shortcuts, _nfc }) g.EndEdit();
        var c = _working;
        c.StartWithWindows = _startup.Checked;
        c.Wifi.Ssid = _ssid.Text.Trim();
        c.Wifi.Password = _password.Text;
        c.Integrations.Weather.Enabled = _weatherOn.Checked;
        c.Integrations.Weather.City = _city.Text.Trim();
        c.Integrations.Weather.Units = _units.SelectedIndex == 1 ? "fahrenheit" : "celsius";

        c.Pager.Enabled = _pagerOn.Checked;
        c.Pager.ServerUrl = _pagerUrl.Text.Trim().TrimEnd('/');
        c.Pager.Group = _group.Text.Trim().ToLowerInvariant();
        c.Pager.Name = _name.Text.Trim();
        if (_service.Link.Device?.Id is { Length: > 0 } dialId)
        {
            var own = _dialName.Text.Trim();
            if (own.Length == 0 || own == c.Pager.Name) c.Pager.DialNames.Remove(dialId);
            else c.Pager.DialNames[dialId] = own;
        }

        c.Screens.Clock = _screens[0].Checked;
        c.Screens.Volume = _screens[1].Checked;
        c.Screens.Mic = _screens[2].Checked;
        c.Screens.Media = _screens[3].Checked;
        c.Screens.Launch = _screens[4].Checked;
        c.Screens.Friends = _screens[5].Checked;
        c.Screens.Dog = _screens[6].Checked;
        c.Leds.Enabled = _ledsOn.Checked;
        c.Leds.Brightness = (int)_ledBright.Value;

        c.Pet.Enabled = _petOn.Checked;
        c.Pet.StandUpMinutes = (int)_stand.Value;
        c.Pet.WaterMinutes = (int)_water.Value;
        c.Bluetooth.Enabled = _bluetooth.Checked;
        c.Pet.QuietHours = _quiet.Checked;
        c.Pet.QuietFrom = (int)_quietFrom.Value;
        c.Pet.QuietTo = (int)_quietTo.Value;

        c.Friends.SteamApiKey = _steamKey.Text.Trim();
        c.Friends.SteamId = _steamId.Text.Trim();

        c.Updates.AutoUpdateApp = _autoApp.Checked;
        c.Updates.AutoUpdateDevice = _autoDial.Checked;
    }

    private void SaveAndClose()
    {
        StoreFields();
        if (_working.Pager.Group.Length is > 0 and < 8 || _working.Pager.Group.Any(ch => !char.IsAsciiLetterOrDigit(ch)))
        {
            _tabs.SelectedIndex = 1;
            MessageBox.Show(this, "The group code must be at least 8 letters or digits.", "Pager",
                MessageBoxButtons.OK, MessageBoxIcon.Warning);
            return;
        }
        if (!_screens.Any(s => s.Checked))
        {
            _tabs.SelectedIndex = 2;
            MessageBox.Show(this, "Keep at least one screen on.", "Screens", MessageBoxButtons.OK, MessageBoxIcon.Warning);
            return;
        }
        // Drop rows left empty in the grids (on the copy: the grids are bound to _working's lists).
        var saved = Clone(_working);
        saved.Shortcuts.RemoveAll(s => string.IsNullOrWhiteSpace(s.Target));
        saved.Friends.Servers.RemoveAll(s => string.IsNullOrWhiteSpace(s.Host));
        saved.NfcTags.RemoveAll(t => string.IsNullOrWhiteSpace(t.Uid));
        Saved?.Invoke(saved);
        Close();
    }

    // ---- actions -------------------------------------------------------

    private async Task TestPagerServer()
    {
        var url = _pagerUrl.Text.Trim().TrimEnd('/');
        if (url.Length == 0) { _pagerTest.Text = "Enter the server address first."; return; }
        _pagerTest.Text = "Testing…";
        try
        {
            using var http = new HttpClient { Timeout = TimeSpan.FromSeconds(8) };
            var body = await http.GetStringAsync(url + "/healthz");
            _pagerTest.Text = body.Contains("ok") ? "✓ The pager server answered." : $"Answered, but not like a pager server: {body[..Math.Min(body.Length, 60)]}";
        }
        catch (Exception ex)
        {
            _pagerTest.Text = $"✗ No answer: {ex.Message}";
        }
    }

    private void AddProgram()
    {
        using var dlg = new OpenFileDialog
        {
            Title = "Pick a program or shortcut",
            Filter = "Programs and shortcuts|*.exe;*.lnk;*.url;*.bat;*.cmd|All files|*.*",
            DereferenceLinks = false,
        };
        if (dlg.ShowDialog(this) != DialogResult.OK) return;
        _shortcuts.EndEdit();
        var name = Path.GetFileNameWithoutExtension(dlg.FileName);
        if (_shortcuts.DataSource is BindingList<Shortcut> list)
            list.Add(new Shortcut(name.Length > 12 ? name[..12] : name, dlg.FileName));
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

    /// <summary>
    /// Fills in the Wi-Fi this PC is on. The name comes from Windows' connection profile (no Location
    /// permission needed, unlike `netsh wlan show interfaces` on current Windows 11). The password is
    /// readable only by administrators, so on request it is exported once through an elevated
    /// `netsh wlan export profile ... key=clear` (one UAC prompt); the exported file is deleted as
    /// soon as it has been read.
    /// </summary>
    private async Task UseThisPcsNetwork()
    {
        var profile = CurrentWifiProfile();
        if (profile is null)
        {
            MessageBox.Show(this, "Couldn't find a Wi-Fi connection on this PC; type the network name and password.", "Wi-Fi");
            return;
        }
        _ssid.Text = profile;

        var ask = MessageBox.Show(this,
            $"Network: {profile}\n\nAlso fill in its password? Windows only shows saved Wi-Fi passwords to " +
            "administrators, so it will ask for permission once.",
            "Wi-Fi", MessageBoxButtons.YesNo, MessageBoxIcon.Question);
        if (ask != DialogResult.Yes) return;

        var dir = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
                               "ESP32Companion", "wifi-" + Guid.NewGuid().ToString("N"));
        try
        {
            Directory.CreateDirectory(dir);
            var psi = new ProcessStartInfo("netsh", $"wlan export profile name=\"{profile.Replace("\"", "")}\" key=clear folder=\"{dir}\"")
            {
                UseShellExecute = true, Verb = "runas", WindowStyle = ProcessWindowStyle.Hidden,
            };
            await Task.Run(() =>
            {
                using var p = Process.Start(psi);
                p?.WaitForExit(30000);
            });

            var file = Directory.GetFiles(dir, "*.xml").FirstOrDefault();
            if (file is null) throw new InvalidOperationException("Windows didn't export the profile.");
            var xml = System.Xml.Linq.XDocument.Load(file);
            string? Find(string name) => xml.Descendants().FirstOrDefault(e => e.Name.LocalName == name)?.Value;
            if (Find("name") is { Length: > 0 } ssid) _ssid.Text = ssid;  // the real network name (SSIDConfig/SSID/name)
            if (Find("keyMaterial") is { Length: > 0 } key)
            {
                _password.Text = key;
                MessageBox.Show(this, "Network name and password filled in. Press Save to send them to the Dial.", "Wi-Fi");
            }
            else
            {
                MessageBox.Show(this, "This network has no saved password (open or work/school sign-in); the Dial can only " +
                                      "join networks with a password or none.", "Wi-Fi");
            }
        }
        catch (System.ComponentModel.Win32Exception ex) when (ex.NativeErrorCode == 1223)
        {
            // The UAC prompt was declined: leave the password for the user to type.
        }
        catch (Exception ex)
        {
            MessageBox.Show(this, $"Couldn't read the password ({ex.Message}); type it instead.", "Wi-Fi");
        }
        finally
        {
            try { Directory.Delete(dir, recursive: true); } catch { }
        }
    }

    /// <summary>The Wi-Fi profile (normally the network name) this PC is using, or null.</summary>
    private static string? CurrentWifiProfile()
    {
        try
        {
            var profiles = new[] { Windows.Networking.Connectivity.NetworkInformation.GetInternetConnectionProfile() }
                .Concat(Windows.Networking.Connectivity.NetworkInformation.GetConnectionProfiles());
            return profiles.FirstOrDefault(p => p is { IsWlanConnectionProfile: true } &&
                       p.GetNetworkConnectivityLevel() != Windows.Networking.Connectivity.NetworkConnectivityLevel.None)
                   ?.ProfileName;
        }
        catch
        {
            return null;
        }
    }

    private static void Open(string url)
    {
        try { Process.Start(new ProcessStartInfo(url) { UseShellExecute = true }); } catch { }
    }

    // ---- status line ---------------------------------------------------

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
            (_service.DialStatusText is { } dial ? dial : $"Monitor: {_service.MonitorBackend}");
        _updateDial.Enabled = _service.CanUpdateDevice;
    }

    // ---- layout helpers ------------------------------------------------

    /// <summary>A scrolling tab laid out as rows of label + field (+ extra controls).</summary>
    private sealed class PageBuilder
    {
        public TabPage Tab { get; }
        private readonly TableLayoutPanel _table;

        public PageBuilder(string title)
        {
            Tab = new TabPage(title) { Padding = new Padding(10), AutoScroll = true };
            _table = new TableLayoutPanel
            {
                Dock = DockStyle.Top, AutoSize = true, ColumnCount = 3, AutoSizeMode = AutoSizeMode.GrowAndShrink,
            };
            _table.ColumnStyles.Add(new ColumnStyle(SizeType.Absolute, 130));
            _table.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 100));
            _table.ColumnStyles.Add(new ColumnStyle(SizeType.AutoSize));
            Tab.Controls.Add(_table);
        }

        public void Row(string label, Control field, params Control[] extra)
        {
            _table.Controls.Add(new Label { Text = label, AutoSize = true, Anchor = AnchorStyles.Left, Margin = new Padding(0, 7, 6, 3) });
            field.Anchor = AnchorStyles.Left | AnchorStyles.Right;
            if (field is NumericUpDown or ComboBox) field.Anchor = AnchorStyles.Left;
            _table.Controls.Add(field);
            if (extra.Length == 0) _table.Controls.Add(new Label { AutoSize = true });
            else if (extra.Length == 1) _table.Controls.Add(extra[0]);
            else
            {
                var flow = new FlowLayoutPanel { AutoSize = true, WrapContents = false, Margin = Padding.Empty };
                flow.Controls.AddRange(extra);
                _table.Controls.Add(flow);
            }
        }

        public void Add(Control c, bool fill = false)
        {
            if (fill) c.Anchor = AnchorStyles.Left | AnchorStyles.Right;
            _table.Controls.Add(c);
            _table.SetColumnSpan(c, 3);
        }

        public void Section(string title) =>
            Add(new Label { Text = title, AutoSize = true, Font = new Font("Segoe UI", 10f, FontStyle.Bold), Margin = new Padding(0, 14, 0, 2) });

        public void Hint(string text) => Add(ConfigForm.Hint(text, DockStyle.None));

        public void Buttons(params Control[] buttons)
        {
            var flow = new FlowLayoutPanel { AutoSize = true, Margin = new Padding(0, 4, 0, 0) };
            flow.Controls.AddRange(buttons);
            Add(flow);
        }
    }

    private static PageBuilder Page(string title) => new(title);

    private static Label Hint(string text, DockStyle dock) => new()
    {
        Text = text, Dock = dock, AutoSize = dock == DockStyle.None, MaximumSize = new Size(560, 0),
        Height = dock == DockStyle.Top ? 40 : 0, ForeColor = SystemColors.GrayText, Margin = new Padding(0, 2, 0, 6),
    };

    private static TextBox Field(bool password = false) => new() { Width = 260, UseSystemPasswordChar = password };

    private static NumericUpDown Hour() => new() { Minimum = 0, Maximum = 23, Width = 56 };

    private static NumericUpDown Minutes() => new() { Minimum = 10, Maximum = 600, Increment = 5, Width = 80 };

    private static DataGridView Grid() => new()
    {
        Dock = DockStyle.Fill, AutoSizeColumnsMode = DataGridViewAutoSizeColumnsMode.Fill, AllowUserToAddRows = true,
        AllowUserToDeleteRows = true, RowHeadersWidth = 28, BackgroundColor = SystemColors.Window,
        BorderStyle = BorderStyle.FixedSingle,
    };

    private static void Bind<T>(DataGridView grid, List<T> list) where T : new()
    {
        grid.DataSource = null;
        grid.DataSource = new BindingList<T>(list) { AllowNew = true, AllowRemove = true };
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
