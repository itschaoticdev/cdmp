using System.Drawing;
using System.Windows.Forms;

namespace Cdmp.Launcher;

/// <summary>
/// "Co-op settings" (launcher 0.6.13): the mod's co-op options a player may want to change, written into
/// cdmp.ini on every Start ([voice] enabled / ptt_key, [coop] partner_revive / no_menu_pause / horse /
/// enemy_hp_scale). cdmp.user.ini still overrides them.
/// </summary>
internal sealed class CoopSettingsForm : Form
{
    // Push-to-talk keys offered (virtual-key code, label).
    internal static readonly (int Vk, string Name)[] VoiceKeys =
    [
        (0x05, "Mouse 4 (side button)"),
        (0x06, "Mouse 5 (side button)"),
        (0x14, "Caps Lock"),
        (0x56, "V"),
        (0x42, "B"),
        (0x5A, "Z"),
    ];
    // Enemy toughness offered (enemy_hp_scale).
    internal static readonly (string Value, string Name)[] Toughness =
    [
        ("1", "Normal (like solo)"),
        ("1.5", "Tougher x1.5 (default)"),
        ("2", "Much tougher x2"),
    ];

    private readonly Settings _s;
    private readonly CheckBox _voice = new() { AutoSize = true };
    private readonly ComboBox _voiceKey = new() { DropDownStyle = ComboBoxStyle.DropDownList, Width = 220 };
    private readonly CheckBox _revive = new() { AutoSize = true };
    private readonly CheckBox _noPause = new() { AutoSize = true };
    private readonly CheckBox _horse = new() { AutoSize = true };
    private readonly CheckBox _three = new() { AutoSize = true };
    private readonly ComboBox _tough = new() { DropDownStyle = ComboBoxStyle.DropDownList, Width = 220 };
    private readonly Button _ok = new() { Width = 110, Height = 30, Tag = "primary" };
    private readonly Button _cancel = new() { Width = 110, Height = 30 };

    public CoopSettingsForm(Settings s)
    {
        _s = s;
        Text = L.T("Co-op settings");
        FormBorderStyle = FormBorderStyle.FixedDialog;
        MaximizeBox = MinimizeBox = false;
        StartPosition = FormStartPosition.CenterParent;
        AutoSize = true;
        AutoSizeMode = AutoSizeMode.GrowAndShrink;
        BackColor = Theme.Ground;
        ForeColor = Theme.Ink;
        Font = Theme.Body;
        Padding = new Padding(16);

        _voice.Text = L.T("Voice chat (push to talk, uses your Steam microphone settings)");
        _revive.Text = L.T("Revive your partner (hold E next to them when they are down)");
        _noPause.Text = L.T("Menus don't pause the world while in co-op");
        _horse.Text = L.T("Show the other player's horse (test)");
        _three.Text = L.T("Room for 3 players (test: all three of you tick this)");
        _ok.Text = L.T("Save");
        _cancel.Text = L.T("Cancel");
        foreach (var (_, name) in VoiceKeys) _voiceKey.Items.Add(L.T(name));
        foreach (var (_, name) in Toughness) _tough.Items.Add(L.T(name));
        foreach (var c in new ComboBox[] { _voiceKey, _tough })
        {
            c.BackColor = Theme.Field;
            c.ForeColor = Theme.Ink;
            c.FlatStyle = FlatStyle.Flat;
        }

        _voice.Checked = s.Voice;
        _voiceKey.SelectedIndex = Math.Max(0, Array.FindIndex(VoiceKeys, k => k.Vk == s.VoiceKey));
        _revive.Checked = s.PartnerRevive;
        _noPause.Checked = s.NoMenuPause;
        _horse.Checked = s.HorseCopy;
        _three.Checked = s.ThreePlayers;
        _tough.SelectedIndex = Math.Max(0, Array.FindIndex(Toughness, t => t.Value == s.EnemyHpScale));
        _voiceKey.Enabled = _voice.Checked;
        _voice.CheckedChanged += (_, _) => _voiceKey.Enabled = _voice.Checked;

        var root = new TableLayoutPanel { AutoSize = true, ColumnCount = 1, Dock = DockStyle.Fill };
        root.Controls.Add(_voice);
        root.Controls.Add(Labeled(L.T("Talk key:"), _voiceKey, 22));
        root.Controls.Add(_revive);
        root.Controls.Add(_noPause);
        root.Controls.Add(_horse);
        root.Controls.Add(_three);
        root.Controls.Add(Labeled(L.T("Enemies you fight together:"), _tough, 3));
        var note = new Label
        {
            Text = L.T("Both players should pick the same. Takes effect at the next Start."),
            AutoSize = true, ForeColor = Theme.Muted, Font = Theme.Small, Margin = new Padding(3, 8, 3, 8),
        };
        root.Controls.Add(note);
        var buttons = new FlowLayoutPanel { AutoSize = true, FlowDirection = FlowDirection.LeftToRight };
        _ok.Margin = new Padding(3, 3, 10, 3);
        buttons.Controls.AddRange([_ok, _cancel]);
        root.Controls.Add(buttons);
        Controls.Add(root);
        Theme.Apply(this);

        AcceptButton = _ok;
        CancelButton = _cancel;
        _ok.Click += (_, _) => { Save(); DialogResult = DialogResult.OK; Close(); };
        _cancel.Click += (_, _) => { DialogResult = DialogResult.Cancel; Close(); };
        HandleCreated += (_, _) => Theme.DarkTitleBar(this);
    }

    private static FlowLayoutPanel Labeled(string label, Control c, int indent)
    {
        var f = new FlowLayoutPanel { AutoSize = true, WrapContents = false, Margin = new Padding(indent, 2, 3, 6) };
        f.Controls.Add(new Label { Text = label, AutoSize = true, Margin = new Padding(0, 6, 8, 0) });
        f.Controls.Add(c);
        return f;
    }

    private void Save()
    {
        _s.Voice = _voice.Checked;
        _s.VoiceKey = VoiceKeys[Math.Max(0, _voiceKey.SelectedIndex)].Vk;
        _s.PartnerRevive = _revive.Checked;
        _s.NoMenuPause = _noPause.Checked;
        _s.HorseCopy = _horse.Checked;
        _s.ThreePlayers = _three.Checked;
        _s.EnemyHpScale = Toughness[Math.Max(0, _tough.SelectedIndex)].Value;
        _s.Save();
    }

    /// <summary>The choices into the ini text a Start writes (before cdmp.user.ini is merged on top).</summary>
    internal static string Apply(string ini, Settings s)
    {
        ini = Ini.Set(ini, "voice", "enabled", s.Voice ? "1" : "0");
        ini = Ini.Set(ini, "voice", "ptt_key", s.VoiceKey.ToString());
        ini = Ini.Set(ini, "coop", "partner_revive", s.PartnerRevive ? "1" : "0");
        ini = Ini.Set(ini, "coop", "no_menu_pause", s.NoMenuPause ? "1" : "0");
        ini = Ini.Set(ini, "coop", "horse", s.HorseCopy ? "1" : "0");
        ini = Ini.Set(ini, "coop", "enemy_hp_scale", s.EnemyHpScale);
        ini = Ini.Set(ini, "coop", "shared_quests", s.ShareQuests ? "1" : "0");
        ini = Ini.Set(ini, "relay", "players", s.ThreePlayers ? "3" : "2");
        ini = Ini.Set(ini, "net", "steam_route", s.SteamRoute && !s.ThreePlayers ? "1" : "0");
        return ini;
    }

    /// <summary>
    /// The finished ini (after the merge): quest sharing never runs without the save backup, so an old
    /// save_backup=0 is turned back on for it, as the text under the tick box says.
    /// </summary>
    internal static string RequireBackup(string ini) =>
        Ini.Get(ini, "coop", "shared_quests") == "1" ? Ini.Set(ini, "coop", "save_backup", "1") : ini;
}
