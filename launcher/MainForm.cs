// Crimson Desert Multiplayer launcher. SPDX-License-Identifier: GPL-3.0-only
using System.Diagnostics;

namespace Cdmp.Launcher;

public sealed class MainForm : Form
{
    public const string SiteUrl = "https://cdmp.breakneckhosting.com";

    private readonly Settings _s = Settings.Load();
    private readonly Label _gamePath = new() { AutoSize = true, ForeColor = Theme.Ink, Font = Theme.Body, MaximumSize = new Size(380, 0) };
    private readonly Label _modState = new() { AutoSize = true, Font = Theme.Body };
    private readonly Button _browse = new() { Text = "Change...", Width = 90, Height = 28 };
    private readonly Button _install = new() { Text = "Install", Width = 90, Height = 28 };
    private readonly TextBox _name = new() { Width = 260 };
    private readonly RadioButton _hostMode = new() { Text = "Host a game", AutoSize = true };
    private readonly RadioButton _joinMode = new() { Text = "Join a friend", AutoSize = true };
    private readonly Label _hostCode = new() { AutoSize = true, Font = Theme.Code, ForeColor = Theme.Ink };
    private readonly Button _copy = new() { Text = "Copy", Width = 80, Height = 28 };
    private readonly Button _newCode = new() { Text = "New code", Width = 90, Height = 28 };
    private readonly TextBox _joinCode = new() { Width = 300, Font = new Font("Consolas", 14f), CharacterCasing = CharacterCasing.Upper };
    private readonly Label _hint = new() { AutoSize = true, ForeColor = Theme.Muted, Font = Theme.Small, MaximumSize = new Size(490, 0) };
    private readonly Button _play = new() { Text = "Start Crimson Desert", Tag = "primary", Height = 40, Dock = DockStyle.Fill };
    private readonly Button _sendLogs = new() { Text = "Send logs", Width = 110, Height = 28 };
    private readonly CheckBox _liveLog = new() { Text = "Share my log live with the CDMP developer while playing", AutoSize = true };
    private readonly Label _liveLogNote = new()
    {
        Text = "Helps fix bugs. Includes your player name; room codes are removed. After a crash, the last log is sent once too.",
        AutoSize = true, ForeColor = Theme.Muted, Font = Theme.Small, MaximumSize = new Size(450, 0),
    };
    private readonly CheckBox _autoUpdate = new() { Text = "Update automatically (launcher and mod)", AutoSize = true };
    private readonly Label _updateNote = new() { AutoSize = true, ForeColor = Theme.Muted, Font = Theme.Small, MaximumSize = new Size(450, 0) };
    // A newer mod for the installed game build, downloaded and checked (Updater); Start installs it.
    private byte[]? _pendingMod;
    private Version? _pendingModVersion;
    private uint _pendingModPe;
    private bool _started;
    private readonly Label _status = new() { AutoSize = true, ForeColor = Theme.Muted, Font = Theme.Small, MaximumSize = new Size(470, 0) };
    private readonly FlowLayoutPanel _hostPanel = new() { AutoSize = true, WrapContents = false, Margin = new Padding(0, 4, 0, 2) };
    private readonly FlowLayoutPanel _joinPanel = new() { AutoSize = true, WrapContents = false, Margin = new Padding(0, 4, 0, 2) };
    // Public rooms: a host may list its room; a guest picks one from the "Servers" list.
    private readonly CheckBox _public = new() { Text = "List my game publicly (anyone can join)", AutoSize = true };
    private readonly TextBox _publicName = new() { Width = 220, PlaceholderText = "Name in the list" };
    private readonly FlowLayoutPanel _publicPanel = new() { AutoSize = true, WrapContents = false, Margin = new Padding(0, 2, 0, 2) };
    private readonly FlowLayoutPanel _serversPanel = new() { AutoSize = true, FlowDirection = FlowDirection.TopDown, WrapContents = false, Margin = new Padding(0, 6, 0, 2) };
    private readonly ListView _servers = new()
    {
        View = View.Details, FullRowSelect = true, MultiSelect = false, HideSelection = false, HeaderStyle = ColumnHeaderStyle.Nonclickable,
        Width = 490, Height = 120, BorderStyle = BorderStyle.FixedSingle,
    };
    private readonly Button _refreshServers = new() { Text = "Refresh", Width = 90, Height = 28 };
    private readonly Button _joinServer = new() { Text = "Join selected", Width = 120, Height = 28 };
    private readonly Label _serversNote = new() { AutoSize = true, ForeColor = Theme.Muted, Font = Theme.Small, MaximumSize = new Size(490, 0) };
    private bool _fetchingServers;

    public MainForm()
    {
        Text = "Crimson Desert Multiplayer";
        BackColor = Theme.Ground;
        ForeColor = Theme.Ink;
        Font = Theme.Body;
        FormBorderStyle = FormBorderStyle.FixedSingle;
        MaximizeBox = false;
        StartPosition = FormStartPosition.CenterScreen;
        ClientSize = new Size(540, 860);
        Icon = Icon.ExtractAssociatedIcon(Application.ExecutablePath);

        var root = new TableLayoutPanel { Dock = DockStyle.Fill, ColumnCount = 1, Padding = new Padding(22, 18, 22, 14), AutoScroll = true };
        Controls.Add(root);

        var title = new Label { Text = "Crimson Desert Multiplayer", Font = Theme.Title, ForeColor = Theme.Ink, AutoSize = true };
        var sub = new Label { Text = $"Unofficial co-op mod, alpha {typeof(MainForm).Assembly.GetName().Version?.ToString(3)}", ForeColor = Theme.Muted, AutoSize = true, Margin = new Padding(3, 0, 3, 14) };
        root.Controls.Add(title);
        root.Controls.Add(sub);

        root.Controls.Add(Section("Game"));
        var gameRow = Row(_gamePath);
        root.Controls.Add(gameRow);
        root.Controls.Add(Row(_modState));
        root.Controls.Add(Row(_browse, _install));

        root.Controls.Add(Section("Your name"));
        root.Controls.Add(Row(_name));

        root.Controls.Add(Section("Play"));
        root.Controls.Add(Row(_hostMode, _joinMode));

        _hostPanel.Controls.AddRange([_hostCode, _copy, _newCode]);
        _hostCode.Margin = new Padding(3, 0, 6, 0);
        _copy.Margin = _newCode.Margin = new Padding(6, 4, 0, 0);
        _joinPanel.Controls.Add(_joinCode);
        root.Controls.Add(_hostPanel);
        _publicPanel.Controls.AddRange([_public, _publicName]);
        _public.Margin = new Padding(3, 6, 8, 0);
        root.Controls.Add(_publicPanel);
        root.Controls.Add(_joinPanel);
        root.Controls.Add(_hint);
        _servers.Columns.Add("Servers (public games)", 250);
        _servers.Columns.Add("Players", 70);
        _servers.Columns.Add("Mod", 70);
        _servers.Columns.Add("Game", 80);
        _servers.BackColor = Theme.Field;
        _servers.ForeColor = Theme.Ink;
        var serverButtons = new FlowLayoutPanel { AutoSize = true, WrapContents = false, Margin = new Padding(0, 4, 0, 0) };
        serverButtons.Controls.AddRange([_refreshServers, _joinServer]);
        _refreshServers.Margin = new Padding(0, 0, 8, 0);
        _serversPanel.Controls.AddRange([_servers, serverButtons, _serversNote]);
        root.Controls.Add(_serversPanel);

        var playHolder = new Panel { Height = 40, Dock = DockStyle.Top, Margin = new Padding(3, 16, 3, 6) };
        playHolder.Controls.Add(_play);
        root.Controls.Add(playHolder);
        root.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 100));
        playHolder.Width = 490;
        root.Controls.Add(_status);
        root.Controls.Add(Row(_sendLogs));
        root.Controls.Add(Row(_liveLog));
        _liveLogNote.Margin = new Padding(22, 0, 3, 0);
        root.Controls.Add(_liveLogNote);
        root.Controls.Add(Row(_autoUpdate));
        _updateNote.Margin = new Padding(22, 0, 3, 0);
        root.Controls.Add(_updateNote);

        var footer = new LinkLabel
        {
            Text = "Not affiliated with Pearl Abyss. Free and open source (GPL-3.0). Guide and source",
            AutoSize = true, Font = Theme.Small, LinkColor = Theme.Muted, ActiveLinkColor = Theme.Ink, ForeColor = Theme.Faint,
            Margin = new Padding(3, 12, 3, 0), MaximumSize = new Size(470, 0),
        };
        footer.LinkArea = new LinkArea(footer.Text.IndexOf("Guide", StringComparison.Ordinal), "Guide and source".Length);
        footer.LinkClicked += (_, _) => Open(SiteUrl);
        root.Controls.Add(footer);

        Theme.Apply(this);
        _hostCode.Font = Theme.Code;

        _name.Text = _s.Name;
        _joinCode.Text = _s.JoinCode is { } j ? RoomCode.Format(j) : "";
        _s.HostCode ??= RoomCode.New();
        _hostMode.Checked = _s.Host;
        _liveLog.Checked = _s.LiveLog;
        _public.Checked = _s.PublicRoom;
        _publicName.Text = _s.PublicName;
        _autoUpdate.Checked = _s.AutoUpdate;
        _joinMode.Checked = !_s.Host;

        _browse.Click += (_, _) => PickGame();
        _install.Click += (_, _) => ToggleInstall();
        _hostMode.CheckedChanged += (_, _) => ShowMode();
        _copy.Click += (_, _) => { Clipboard.SetText(RoomCode.Format(_s.HostCode!)); Status("Code copied. Send it to your friend."); };
        _newCode.Click += (_, _) => { _s.HostCode = RoomCode.New(); ShowMode(); _s.Save(); };
        _joinCode.TextChanged += (_, _) => ShowMode();
        _play.Click += (_, _) => Play();
        _public.CheckedChanged += (_, _) => { _s.PublicRoom = _public.Checked; _s.Save(); ShowMode(); };
        _refreshServers.Click += async (_, _) => await RefreshServersAsync();
        _joinServer.Click += (_, _) => JoinSelectedServer();
        _servers.DoubleClick += (_, _) => JoinSelectedServer();
        _servers.SelectedIndexChanged += (_, _) => _joinServer.Enabled = _servers.SelectedItems.Count == 1;
        _joinServer.Enabled = false;
        _sendLogs.Click += async (_, _) => await SendLogs();
        _liveLog.CheckedChanged += (_, _) => { _s.LiveLog = _liveLog.Checked; _s.Save(); };
        FormClosing += (_, _) => { _s.Name = _name.Text; _s.PublicName = _publicName.Text; _s.JoinCode = RoomCode.Normalize(_joinCode.Text) ?? _s.JoinCode; _s.Save(); };
        HandleCreated += (_, _) => Theme.DarkTitleBar(this);
        _autoUpdate.CheckedChanged += async (_, _) =>
        {
            _s.AutoUpdate = _autoUpdate.Checked;
            _s.Save();
            if (_autoUpdate.Checked) await CheckUpdatesAsync();
            else UpdateNote("Automatic updates are off.");
        };
        Shown += async (_, _) => await CheckUpdatesAsync();

        if (_s.GameDir == null || Game.BinFolder(_s.GameDir) == null) _s.GameDir = Game.Find();
        RefreshGame();
        ShowMode();
    }

    private static Label Section(string text) => new()
    {
        Text = text, Font = Theme.Label, ForeColor = Theme.Muted, AutoSize = true, Margin = new Padding(3, 12, 3, 4),
    };

    private static FlowLayoutPanel Row(params Control[] items)
    {
        var f = new FlowLayoutPanel { AutoSize = true, FlowDirection = FlowDirection.LeftToRight, WrapContents = false, Margin = new Padding(0, 2, 0, 2) };
        foreach (var c in items) { c.Margin = new Padding(3, 3, 12, 3); f.Controls.Add(c); }
        return f;
    }

    private string? Bin => _s.GameDir is { } d ? Game.BinFolder(d) : null;

    private void RefreshGame()
    {
        var bin = Bin;
        if (bin == null)
        {
            _gamePath.Text = "Crimson Desert not found. Click Change... and pick its folder.";
            _modState.Text = "";
            _install.Enabled = false;
            _play.Enabled = false;
            return;
        }
        _gamePath.Text = bin;
        _install.Enabled = true;
        _play.Enabled = true;
        var problem = Game.BuildProblem(bin);
        if (problem != null) Status(problem, bad: true);
        else if (_status.Text.StartsWith(Game.BuildProblemPrefix)) Status(""); // a supported folder was picked after an old one
        switch (Mod.State(bin))
        {
            case ModState.Installed:
                _modState.Text = Mod.InstalledVersion(bin) is { } v ? $"Mod {v} installed" : "Mod installed";
                if (PendingFor(bin) is { } p) _modState.Text += $" ({p} downloaded, Start installs it)";
                _modState.ForeColor = Theme.Good; _install.Text = "Remove"; break;
            case ModState.Outdated: _modState.Text = "Mod installed (older version, Start will update it)"; _modState.ForeColor = Theme.Muted; _install.Text = "Remove"; break;
            case ModState.ForeignLoader: _modState.Text = "Another mod's winmm.dll is in the game folder"; _modState.ForeColor = Theme.Bad; _install.Text = "Install"; break;
            default: _modState.Text = "Mod not installed (Start installs it)"; _modState.ForeColor = Theme.Muted; _install.Text = "Install"; break;
        }
    }

    private void ShowMode()
    {
        bool host = _hostMode.Checked;
        _s.Host = host;
        _hostPanel.Visible = host;
        _publicPanel.Visible = host;
        _publicName.Enabled = _public.Checked;
        _joinPanel.Visible = !host;
        _serversPanel.Visible = !host;
        _hostCode.Text = RoomCode.Format(_s.HostCode!);
        if (host)
        {
            _hint.Text = _public.Checked
                ? "Your game will be in the public list while you host: anyone can join with this code. A ban list ([net] ban_list in cdmp.ini) keeps people out."
                : "Send this code to your friend, then press Start. Anyone with the code can join, so only share it with them.";
        }
        else
        {
            var code = RoomCode.Normalize(_joinCode.Text);
            _hint.Text = _joinCode.Text.Trim().Length == 0 ? "Paste the code your friend sent you."
                       : code == null ? "That doesn't look like a code yet (16 letters and numbers)."
                       : "Code OK. Your friend has to start their game first.";
        }
    }

    private void PickGame()
    {
        using var dlg = new FolderBrowserDialog { Description = "Pick the Crimson Desert folder", UseDescriptionForTitle = true };
        if (dlg.ShowDialog(this) != DialogResult.OK) return;
        if (Game.BinFolder(dlg.SelectedPath) == null)
        {
            Status($"No {Game.Exe} in that folder or its bin64 folder.", bad: true);
            return;
        }
        _s.GameDir = dlg.SelectedPath;
        _s.Save();
        RefreshGame();
    }

    private void ToggleInstall()
    {
        var bin = Bin;
        if (bin == null) return;
        try
        {
            if (Mod.State(bin) is ModState.Installed or ModState.Outdated) { Mod.Remove(bin); Status("Mod removed. Your cdmp.ini and logs were kept."); }
            else { Mod.Install(bin); Status("Mod installed."); }
        }
        catch (Exception e) { Status(e.Message, bad: true); }
        RefreshGame();
    }

    private void Play()
    {
        var bin = Bin;
        if (bin == null) return;
        bool host = _hostMode.Checked;
        string? code = host ? _s.HostCode : RoomCode.Normalize(_joinCode.Text);
        if (code == null) { Status("Enter your friend's code first.", bad: true); return; }
        if (Game.BuildProblem(bin) is { } problem) { Status(problem, bad: true); return; }
        try
        {
            if (PendingFor(bin) != null) Mod.Install(bin, _pendingMod);  // newer than what's installed and ours
            else if (Mod.State(bin) != ModState.Installed) Mod.Install(bin);
            var ini = Path.Combine(bin, "cdmp.ini");
            if (File.Exists(ini) && !File.Exists(ini + ".before-launcher")) File.Copy(ini, ini + ".before-launcher");
            var text = Ini.Build(host, _name.Text, _s.Relay, code, _liveLog.Checked, _public.Checked, _publicName.Text);
            text = Ini.Set(text, "update", "auto", _autoUpdate.Checked ? "1" : "0");
            File.WriteAllText(ini, text, new System.Text.UTF8Encoding(false));
            _started = true;
            _s.Name = _name.Text;
            _s.PublicName = _publicName.Text;
            if (!host) _s.JoinCode = code;
            _s.Save();
            Game.Launch();
            Status(host ? "Starting the game. Your friend can join once you're in the world."
                        : "Starting the game. You'll meet your friend once you're both in the world.");
        }
        catch (Exception e) { Status(e.Message, bad: true); }
        RefreshGame();
    }

    /// <summary>Fills the "Servers" list from the public room list (never blocks the window).</summary>
    private async Task RefreshServersAsync()
    {
        if (_fetchingServers) return;
        _fetchingServers = true;
        _refreshServers.Enabled = false;
        _serversNote.Text = "Loading public games...";
        try
        {
            var rooms = await Rooms.FetchAsync();
            uint? mine = Bin is { } bin ? Game.PeTimestamp(Path.Combine(bin, Game.Exe)) : null;
            _servers.BeginUpdate();
            _servers.Items.Clear();
            // Joinable first: same game build, not full.
            foreach (var r in rooms.OrderBy(r => r.Build != mine).ThenBy(r => r.Full).ThenBy(r => r.Name, StringComparer.OrdinalIgnoreCase))
            {
                var item = new ListViewItem(r.Name) { Tag = r };
                item.SubItems.Add($"{r.Players}/{r.Max}");
                item.SubItems.Add(r.Version);
                item.SubItems.Add(mine == null ? $"{r.Build:X8}" : r.Build == mine ? "same" : "other");
                if (r.Build != mine || r.Full) item.ForeColor = Theme.Muted;
                _servers.Items.Add(item);
            }
            _servers.EndUpdate();
            _serversNote.Text = rooms.Count == 0 ? "No public games right now. Hosts choose to be listed."
                : $"{rooms.Count} public game(s). Only games of the same game version (\"same\") can be joined.";
        }
        catch (Exception e)
        {
            _serversNote.Text = $"Couldn't load the list ({e.Message}).";
        }
        finally
        {
            _fetchingServers = false;
            _refreshServers.Enabled = true;
        }
    }

    private void JoinSelectedServer()
    {
        if (_servers.SelectedItems.Count != 1 || _servers.SelectedItems[0].Tag is not PublicRoom r) return;
        _joinMode.Checked = true;
        _joinCode.Text = RoomCode.Format(r.Code);
        ShowMode();
        Status(r.Full ? $"'{r.Name}' is full right now; you'll get in when a place frees up." : $"Code of '{r.Name}' filled in. Press Start to join.");
    }

    private async Task SendLogs()
    {
        using var dlg = new SendLogsDialog(_s.Contact);
        if (dlg.ShowDialog(this) != DialogResult.OK) return;
        _s.Contact = dlg.Contact.Text.Trim();
        _s.Save();
        var version = typeof(MainForm).Assembly.GetName().Version?.ToString(3) ?? "?";
        var body = Reports.Build(Bin, _name.Text.Trim(), _s.Contact, dlg.Note.Text.Trim(), version);
        if (body == null) { Status("No cdmp.log in the game folder yet. Play a session first, or write what went wrong.", bad: true); return; }
        _sendLogs.Enabled = false;
        Status("Sending your logs...");
        try
        {
            int id = await Reports.SendAsync(body);
            Status($"Logs sent - report #{id}. Mention that number on Nexus if you post about it.");
        }
        catch (Exception e)
        {
            Status($"Couldn't send the logs ({e.Message}). You can attach cdmp.log from the game's bin64 folder to a Nexus post instead.", bad: true);
        }
        finally { _sendLogs.Enabled = true; }
    }

    /// <summary>The downloaded mod's version if it is for this folder's game build and newer than what's there.</summary>
    private Version? PendingFor(string bin)
    {
        if (_pendingMod == null || Game.PeTimestamp(Path.Combine(bin, Game.Exe)) != _pendingModPe) return null;
        var have = Mod.InstalledVersion(bin);
        var ours = Mod.EmbeddedVersion();
        return Mod.IsNewer(_pendingModVersion, have) && Mod.IsNewer(_pendingModVersion, ours) ? _pendingModVersion : null;
    }

    private bool _checking;

    /// <summary>Background check (never blocks the window): the launcher replaces itself, a newer mod is fetched for Start.</summary>
    private async Task CheckUpdatesAsync()
    {
        var exe = Updater.SelfExe();
        if (exe != null) _ = Updater.CleanupOldAsync(exe);
        if (!_s.AutoUpdate) { UpdateNote("Automatic updates are off."); return; }
        if (_checking) return;
        _checking = true;
        try
        {
            UpdateNote("Checking for updates...");
            var m = await Updater.FetchManifestAsync();
            if (m == null) { UpdateNote("Couldn't check for updates right now."); return; }
            var notes = new List<string>();
            if (m.Launcher is { } l && l.Version > Updater.OwnVersion())
            {
                if (exe == null) notes.Add($"Launcher {l.Version} is out (this copy can't update itself).");
                else
                {
                    try
                    {
                        UpdateNote($"Downloading launcher {l.Version}...");
                        var data = await Updater.DownloadAsync(l, launcher: true);
                        Updater.Replace(exe, data, l.Version);
                        if (!_started)
                        {
                            UpdateNote($"Launcher {l.Version} installed. Restarting...");
                            Updater.Restart(exe);
                            Close();
                            return;
                        }
                        notes.Add($"Launcher {l.Version} installed; it opens next time.");
                    }
                    catch (Exception e) { notes.Add($"Launcher update failed ({e.Message}); keeping this one."); }
                }
            }
            if (Bin is { } bin && Game.PeTimestamp(Path.Combine(bin, Game.Exe)) is { } pe && m.Mods.TryGetValue(pe, out var mod)
                && Mod.IsNewer(mod.Version, Mod.InstalledVersion(bin)) && Mod.IsNewer(mod.Version, Mod.EmbeddedVersion()))
            {
                try
                {
                    var data = await Updater.DownloadAsync(mod, launcher: false);
                    if (Mod.AsiVersion(data) != mod.Version) throw new InvalidDataException("the file's version differs");
                    (_pendingMod, _pendingModVersion, _pendingModPe) = (data, mod.Version, pe);
                    notes.Add($"Mod {mod.Version} downloaded; Start installs it.");
                    RefreshGame();
                }
                catch (Exception e) { notes.Add($"Mod update failed ({e.Message})."); }
            }
            UpdateNote(notes.Count > 0 ? string.Join(" ", notes) : "Up to date.");
        }
        finally { _checking = false; }
    }

    private void UpdateNote(string text) => _updateNote.Text = text;

    private void Status(string text, bool bad = false)
    {
        _status.Text = text;
        _status.ForeColor = bad ? Theme.Bad : Theme.Muted;
    }

    private static void Open(string url)
    {
        try { Process.Start(new ProcessStartInfo(url) { UseShellExecute = true }); } catch { }
    }
}
