// Crimson Desert Multiplayer launcher. SPDX-License-Identifier: GPL-3.0-only
using System.Diagnostics;

namespace Cdmp.Launcher;

public sealed class MainForm : Form
{
    public const string SiteUrl = "https://cdmp.breakneckhosting.com";
    // The CDMP Discord's permanent invite (server_ids.json "invite_url" from C:\cdmp_discord\setup_server.py).
    // While it is the placeholder, the footer shows no Discord link.
    public const string DiscordUrl = "https://discord.gg/wv3TCdW7b4";
    // What the launcher and mod send (PRIVACY.md) and the licences of CDMP and what it bundles.
    public const string PrivacyUrl = SiteUrl + "/privacy.html";
    public const string LicencesUrl = SiteUrl + "/licences.html";

    /// <summary>The footer's text and its links: (start, length, url). Discord only once a real invite is set.</summary>
    internal static (string Text, List<(int Start, int Length, string Url)> Links) FooterLinks(string discordUrl)
    {
        const string guide = "Guide and source";
        var text = "Not affiliated with Pearl Abyss. Free and open source (GPL-3.0). " + guide;
        var links = new List<(int, int, string)> { (text.IndexOf(guide, StringComparison.Ordinal), guide.Length, SiteUrl) };
        void Add(string label, string url)
        {
            text += " | ";
            links.Add((text.Length, label.Length, url));
            text += label;
        }
        if (IsDiscordInvite(discordUrl)) Add("Discord", discordUrl);
        Add("Privacy", PrivacyUrl);
        Add("Licences", LicencesUrl);
        return (text, links);
    }

    internal static bool IsDiscordInvite(string url) =>
        url.StartsWith("https://discord.gg/", StringComparison.Ordinal) && url.Length > "https://discord.gg/".Length &&
        !url.Contains("REPLACE", StringComparison.Ordinal) && url["https://discord.gg/".Length..].All(char.IsAsciiLetterOrDigit);

    private readonly Settings _s = Settings.Load();
    // The developer's notice from the signed update list (Updater.cs): a banner above everything else.
    private readonly Label _notice = new()
    {
        AutoSize = true, Font = Theme.Body, Visible = false, Padding = new Padding(8, 6, 8, 6),
        MaximumSize = new Size(490, 0), Margin = new Padding(3, 0, 3, 12),
    };
    // Shown when the update list says co-op is known not to work on the installed game build.
    private readonly Label _buildOff = new() { AutoSize = true, Font = Theme.Label, ForeColor = Theme.Bad, Visible = false, MaximumSize = new Size(470, 0) };
    private UpdateManifest? _manifest;
    private TableLayoutPanel _root = null!;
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
    private readonly Button _backups = new() { Text = "Save backups", Width = 120, Height = 28 };
    private readonly CheckBox _liveLog = new() { Text = "Share my log live with the CDMP developer while playing", AutoSize = true };
    private readonly Label _liveLogNote = new()
    {
        Text = "Helps fix bugs. Includes your player name and IP address; room codes are removed. After a crash, the last log is sent once too. See Privacy below.",
        AutoSize = true, ForeColor = Theme.Muted, Font = Theme.Small, MaximumSize = new Size(450, 0),
    };
    private readonly CheckBox _autoUpdate = new() { Text = "Update automatically (launcher and mod)", AutoSize = true };
    private readonly Label _updateNote = new() { AutoSize = true, ForeColor = Theme.Muted, Font = Theme.Small, MaximumSize = new Size(450, 0) };
    // A newer mod for the installed game build, downloaded and checked (Updater); Start installs it.
    private byte[]? _pendingMod;
    private Version? _pendingModVersion;
    private uint _pendingModPe;
    private bool _started;
    private readonly Label _ping = new() { AutoSize = true, ForeColor = Theme.Muted, Font = Theme.Small, Text = "Relay ping: measuring..." };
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
        ClientSize = new Size(540, BaseHeight);
        Icon = Icon.ExtractAssociatedIcon(Application.ExecutablePath);

        var root = _root = new TableLayoutPanel { Dock = DockStyle.Fill, ColumnCount = 1, Padding = new Padding(22, 18, 22, 14), AutoScroll = true };
        Controls.Add(root);

        root.Controls.Add(_notice);
        var title = new Label { Text = "Crimson Desert Multiplayer", Font = Theme.Title, ForeColor = Theme.Ink, AutoSize = true };
        var sub = new Label { Text = $"Unofficial co-op mod, alpha {typeof(MainForm).Assembly.GetName().Version?.ToString(3)}", ForeColor = Theme.Muted, AutoSize = true, Margin = new Padding(3, 0, 3, 14) };
        root.Controls.Add(title);
        root.Controls.Add(sub);

        root.Controls.Add(Section("Game"));
        var gameRow = Row(_gamePath);
        root.Controls.Add(gameRow);
        root.Controls.Add(Row(_modState));
        root.Controls.Add(Row(_buildOff));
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
        _ping.Margin = new Padding(3, 0, 3, 4);
        root.Controls.Add(_ping);
        root.Controls.Add(_status);
        root.Controls.Add(Row(_sendLogs, _backups));
        root.Controls.Add(Row(_liveLog));
        _liveLogNote.Margin = new Padding(22, 0, 3, 0);
        root.Controls.Add(_liveLogNote);
        root.Controls.Add(Row(_autoUpdate));
        _updateNote.Margin = new Padding(22, 0, 3, 0);
        root.Controls.Add(_updateNote);

        var (footerText, footerLinks) = FooterLinks(DiscordUrl);
        var footer = new LinkLabel
        {
            Text = footerText,
            AutoSize = true, Font = Theme.Small, LinkColor = Theme.Muted, ActiveLinkColor = Theme.Ink, ForeColor = Theme.Faint,
            Margin = new Padding(3, 12, 3, 0), MaximumSize = new Size(470, 0),
        };
        footer.Links.Clear();
        foreach (var (start, length, url) in footerLinks) footer.Links.Add(start, length, url);
        footer.LinkClicked += (_, e) => { if (e.Link?.LinkData is string url) Open(url); };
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
        _backups.Click += (_, _) => OpenBackups();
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
        Shown += async (_, _) => await MeasurePingAsync();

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
        ShowBuildStatus(bin);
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
        var problem = Game.BuildProblem(bin, Listed);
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
        if (Game.BuildProblem(bin, Listed) is { } problem) { Status(problem, bad: true); return; }
        if (BuildOff(bin) is { } off)
        {
            var why = off.Length > 0 ? $": {off.TrimEnd('.')}." : ".";
            if (MessageBox.Show(this, $"Co-op is known not to work on this game version yet{why} Start anyway?", Text,
                                MessageBoxButtons.YesNo, MessageBoxIcon.Warning, MessageBoxDefaultButton.Button2) != DialogResult.Yes) return;
        }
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

    /// <summary>The round trip to the relay both players go through: a high one explains laggy co-op before it starts.</summary>
    private async Task MeasurePingAsync()
    {
        var ms = await RelayPing.MeasureAsync(_s.Relay);
        _ping.Text = ms is { } n ? $"Relay ping: {n} ms" : "Relay ping: no answer (offline, or UDP blocked by a firewall?)";
        _ping.ForeColor = ms == null ? Theme.Bad : Theme.Muted;
    }

    // Where the mod copies the game's saves at the first co-op connection of a session (it keeps the newest 5).
    // The mod makes them, so they exist however the game was started; the launcher only shows the folder.
    public static string SaveBackupFolder() =>
        Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "Pearl Abyss", "CD", "save_cdmp_backups");

    private void OpenBackups()
    {
        var dir = SaveBackupFolder();
        // Never created here: an empty folder would only suggest backups that don't exist.
        if (!Directory.Exists(dir)) { Status("No backups yet: the mod makes one when you connect to another player."); return; }
        try { Process.Start(new ProcessStartInfo("explorer.exe", $"\"{dir}\"") { UseShellExecute = false }); }
        catch (Exception e) { Status($"Couldn't open {dir} ({e.Message}).", bad: true); }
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

    /// <summary>The update list's text for this folder's game build if co-op is known broken on it ("" = no text), else null.</summary>
    // The update list has a mod for this game build: supported even if newer than this launcher.
    private bool Listed(uint pe) => _manifest != null && _manifest.Mods.ContainsKey(pe);

    private string? BuildOff(string bin) =>
        _manifest != null && Game.PeTimestamp(Path.Combine(bin, Game.Exe)) is { } pe
        && _manifest.Statuses.TryGetValue(pe, out var st) && st.Off ? st.Text : null;

    private void ShowBuildStatus(string? bin)
    {
        var off = bin == null ? null : BuildOff(bin);
        _buildOff.Visible = off != null;
        _buildOff.Text = off is { Length: > 0 } ? $"Co-op is known not to work on this game version yet: {off}"
                                                 : "Co-op is known not to work on this game version yet.";
        FitHeight();
    }

    internal void ShowNotice(UpdateNotice? n)
    {
        _notice.Visible = n != null;
        if (n == null) { FitHeight(); return; }
        _notice.Text = n.Text;
        _notice.BackColor = n.Warn ? Theme.WarnGround : Theme.Panel;
        _notice.ForeColor = n.Warn ? Theme.Warn : Theme.Ink;
        FitHeight();
    }

    private const int BaseHeight = 870;  // fits the Servers list

    /// <summary>Grows the window for the banner / build warning instead of hiding the bottom rows behind a scroll bar.</summary>
    private void FitHeight()
    {
        if (_root == null) return;
        // A wrapped label gets its final height only after the current layout pass: measure after it.
        if (IsHandleCreated) BeginInvoke(MeasureAndFit);
        else MeasureAndFit();
    }

    private void MeasureAndFit()
    {
        _root.PerformLayout();
        var footer = _root.Controls[_root.Controls.Count - 1];  // always the last row
        int want = Math.Max(BaseHeight, footer.Bottom - _root.AutoScrollPosition.Y + footer.Margin.Bottom + _root.Padding.Bottom);
        int max = Screen.FromControl(this).WorkingArea.Height - (Height - ClientSize.Height);
        ClientSize = new Size(ClientSize.Width, Math.Min(want, max));
    }

    private bool _checking;

    /// <summary>
    /// Background check (never blocks the window): the launcher replaces itself, a newer mod is fetched for Start.
    /// The list is read even with updates off: its notice and "co-op broken on this build" warning still matter.
    /// </summary>
    private async Task CheckUpdatesAsync()
    {
        var exe = Updater.SelfExe();
        if (exe != null) _ = Updater.CleanupOldAsync(exe);
        if (_checking) return;
        _checking = true;
        try
        {
            UpdateNote(_s.AutoUpdate ? "Checking for updates..." : "Automatic updates are off.");
            var m = await Updater.FetchManifestAsync();
            if (m != null)
            {
                _manifest = m;
                ShowNotice(m.Notice);
                ShowBuildStatus(Bin);
                // A game build only the list knows (patched after this launcher) is fine now.
                if (Bin is { } b && _status.Text.StartsWith(Game.BuildProblemPrefix) && Game.BuildProblem(b, Listed) == null)
                    Status("");
            }
            if (!_s.AutoUpdate) { UpdateNote("Automatic updates are off."); return; }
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
