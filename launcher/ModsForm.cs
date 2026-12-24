using System.Drawing;
using System.Text.RegularExpressions;
using System.Windows.Forms;

namespace Cdmp.Launcher;

/// <summary>
/// Launcher "Mods" window (12-16, with mod 0.5.114): the other .asi mods in the game folder, each one on or off
/// (off = moved into "CDMP disabled mods" next to the game, so the ASI loader skips it), the loader/proxy DLLs
/// (shown only: turning those off would stop every mod, CDMP too), and what the last co-op session found when it
/// compared mods with the other player ("Mods: compared with ..." in cdmp.log).
/// </summary>
internal static class ModList
{
    internal const string DisabledFolder = "CDMP disabled mods";

    // Same list as src/common/mod_list.h is_proxy_dll.
    internal static readonly string[] ProxyDlls =
    [
        "dxgi.dll", "d3d11.dll", "d3d12.dll", "d3d9.dll", "dinput8.dll", "version.dll", "winmm.dll", "winhttp.dll",
        "dsound.dll", "xinput1_3.dll", "xinput1_4.dll", "xinput9_1_0.dll", "wininet.dll", "opengl32.dll",
        "dbghelp.dll", "reshade64.dll", "renodx.dll",
    ];

    internal sealed record Entry(string Name, bool On, long Size);

    /// <summary>Other .asi mods, on (in bin64) and off (in the disabled folder), sorted by name. cdmp.asi is never listed.</summary>
    internal static List<Entry> Asi(string bin)
    {
        var list = new List<Entry>();
        void Add(string dir, bool on)
        {
            if (!Directory.Exists(dir)) return;
            foreach (var p in Directory.EnumerateFiles(dir, "*.asi"))
            {
                var name = Path.GetFileName(p);
                if (name.Equals("cdmp.asi", StringComparison.OrdinalIgnoreCase)) continue;
                if (!on && list.Any(e => e.Name.Equals(name, StringComparison.OrdinalIgnoreCase))) continue;
                long size = 0;
                try { size = new FileInfo(p).Length; } catch (IOException) { } catch (UnauthorizedAccessException) { }
                list.Add(new Entry(name, on, size));
            }
        }
        Add(bin, true);
        Add(Path.Combine(bin, DisabledFolder), false);
        list.Sort((x, y) => string.Compare(x.Name, y.Name, StringComparison.OrdinalIgnoreCase));
        return list;
    }

    /// <summary>Loader and proxy DLLs in the game folder (ReShade, ASI loaders, ...).</summary>
    internal static List<string> Proxies(string bin)
    {
        if (!Directory.Exists(bin)) return [];
        return Directory.EnumerateFiles(bin, "*.dll")
            .Select(Path.GetFileName)
            .Where(n => n != null && ProxyDlls.Contains(n.ToLowerInvariant()))
            .Select(n => n!)
            .OrderBy(n => n, StringComparer.OrdinalIgnoreCase)
            .ToList();
    }

    /// <summary>
    /// Turns one mod on or off by moving it between bin64 and the disabled folder. Refuses cdmp.asi and anything
    /// that is not a plain .asi name. Returns null when done, else the reason.
    /// </summary>
    internal static string? SetOn(string bin, string name, bool on)
    {
        if (name.Equals("cdmp.asi", StringComparison.OrdinalIgnoreCase)) return "CDMP itself stays on";
        if (!name.EndsWith(".asi", StringComparison.OrdinalIgnoreCase) || name != Path.GetFileName(name) ||
            name.IndexOfAny(Path.GetInvalidFileNameChars()) >= 0)
            return "not an .asi mod";
        var off = Path.Combine(bin, DisabledFolder);
        var from = Path.Combine(on ? off : bin, name);
        var to = Path.Combine(on ? bin : off, name);
        if (!File.Exists(from)) return File.Exists(to) ? null : "the file is gone";
        try
        {
            Directory.CreateDirectory(off);
            if (File.Exists(to)) return on ? "a mod with that name is already on" : "a copy is already in the disabled folder";
            File.Move(from, to);
            return null;
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException)
        {
            return "Windows would not move it (is the game running?)";
        }
    }

    // Same list as src/common/mod_list.h is_loader_dll: they only load mods (we install winmm.dll ourselves).
    private static readonly string[] LoaderDlls =
    [
        "dinput8.dll", "version.dll", "winmm.dll", "winhttp.dll", "dsound.dll", "xinput1_3.dll", "xinput1_4.dll",
        "xinput9_1_0.dll", "wininet.dll",
    ];

    /// <summary>Why a mod of the other player's is not running here.</summary>
    internal enum Gap { Missing, TurnedOff, OtherVersion }

    /// <summary>
    /// The .asi mods the other player ran last time that are missing here, turned off here, or another version.
    /// One put in place since then is left out. We never copy the files over: they belong to their authors.
    /// </summary>
    internal static List<(string Name, Gap Why)> ToMatch(Comparison c, IReadOnlyCollection<Entry> here)
    {
        var list = new List<(string, Gap)>();
        foreach (var n in c.OnlyTheirs.Where(IsAsi))
        {
            var mine = here.FirstOrDefault(e => e.Name.Equals(n, StringComparison.OrdinalIgnoreCase));
            if (mine == null) list.Add((n, Gap.Missing));
            else if (!mine.On) list.Add((mine.Name, Gap.TurnedOff));
        }
        list.AddRange(c.Differ.Where(IsAsi).Select(n => (n, Gap.OtherVersion)));
        return list;
        static bool IsAsi(string n) => n.EndsWith(".asi", StringComparison.OrdinalIgnoreCase);
    }

    /// <summary>A web search for the mod's page on Nexus Mods only, so a copy-cat download site never shows up.</summary>
    internal static string FindUrl(string asi)
    {
        var words = Regex.Replace(Path.GetFileNameWithoutExtension(asi), @"[^\p{L}\p{N}.]+", " ").Trim();
        return "https://www.google.com/search?q=" + Uri.EscapeDataString($"site:nexusmods.com crimson desert {words}");
    }

    internal sealed record Comparison(string Partner, bool Same, int TheirCount, string[] OnlyOurs, string[] OnlyTheirs, string[] Differ);

    private static readonly Regex Compared = new(
        @"Mods: compared with '(?<p>[^']*)': (?:the other player runs the same (?<n>\d+) other mod|only ours: \[(?<o>[^\]]*)\] only theirs: \[(?<t>[^\]]*)\] other version: \[(?<d>[^\]]*)\])",
        RegexOptions.CultureInvariant);

    /// <summary>The last "Mods: compared with" line in the log text (mod 0.5.114+), or null.</summary>
    internal static Comparison? LastComparison(string logText)
    {
        Match? last = null;
        foreach (Match m in Compared.Matches(logText)) last = m;
        if (last == null) return null;
        static string[] Split(Group g) =>
            g.Success
                ? g.Value.Split(", ", StringSplitOptions.RemoveEmptyEntries | StringSplitOptions.TrimEntries)
                    .Where(n => !LoaderDlls.Contains(n)).ToArray()
                : [];
        if (last.Groups["n"].Success)
            return new Comparison(last.Groups["p"].Value, true, int.Parse(last.Groups["n"].Value), [], [], []);
        return new Comparison(last.Groups["p"].Value, false, -1, Split(last.Groups["o"]), Split(last.Groups["t"]), Split(last.Groups["d"]));
    }

    /// <summary>Reads cdmp.log then cdmp.1.log (the one before) for the newest comparison.</summary>
    internal static Comparison? LastComparisonIn(string bin)
    {
        foreach (var f in new[] { "cdmp.log", "cdmp.1.log" })
        {
            var p = Path.Combine(bin, f);
            if (!File.Exists(p)) continue;
            try
            {
                using var fs = new FileStream(p, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete);
                using var r = new StreamReader(fs);
                if (LastComparison(r.ReadToEnd()) is { } c) return c;
            }
            catch (IOException) { }
            catch (UnauthorizedAccessException) { }
        }
        return null;
    }

    internal static string Describe(Comparison c)
    {
        var who = string.IsNullOrWhiteSpace(c.Partner) ? L.T("the other player") : c.Partner;
        if (c.Same) return L.F("Last co-op: {0} had the same {1} other mod(s) as you.", who, c.TheirCount);
        if (c.OnlyOurs.Length + c.OnlyTheirs.Length + c.Differ.Length == 0) return L.F("Last co-op: {0} had the same mods as you.", who);
        var parts = new List<string>();
        if (c.OnlyOurs.Length > 0) parts.Add(L.F("only you have: {0}", string.Join(", ", c.OnlyOurs)));
        if (c.OnlyTheirs.Length > 0) parts.Add(L.F("only they have: {0}", string.Join(", ", c.OnlyTheirs)));
        if (c.Differ.Length > 0) parts.Add(L.F("other version: {0}", string.Join(", ", c.Differ)));
        return L.F("Last co-op with {0}: {1}. For the smoothest game, use the same mods.", who, string.Join("; ", parts));
    }
}

internal sealed class ModsForm : Form
{
    private readonly string _bin;
    private readonly CheckedListBox _list = new() { Width = 460, Height = 220, CheckOnClick = true, BorderStyle = BorderStyle.FixedSingle };
    private readonly Label _proxies = new() { AutoSize = true, MaximumSize = new Size(460, 0), Margin = new Padding(3, 6, 3, 3) };
    private readonly Label _compare = new() { AutoSize = true, MaximumSize = new Size(460, 0), Margin = new Padding(3, 6, 3, 3) };
    private readonly FlowLayoutPanel _match = new()
    {
        AutoSize = true, FlowDirection = FlowDirection.TopDown, WrapContents = false, MaximumSize = new Size(460, 170),
        AutoScroll = true, Margin = new Padding(0, 4, 0, 0),
    };
    private readonly Label _status = new() { AutoSize = true, MaximumSize = new Size(460, 0), Margin = new Padding(3, 4, 3, 4) };
    private readonly Button _openFolder = new() { Width = 140, Height = 30 };
    private readonly Button _close = new() { Width = 110, Height = 30, Tag = "primary" };
    private bool _filling;

    public ModsForm(string bin)
    {
        _bin = bin;
        Text = L.T("Mods");
        FormBorderStyle = FormBorderStyle.FixedDialog;
        MaximizeBox = MinimizeBox = false;
        StartPosition = FormStartPosition.CenterParent;
        AutoSize = true;
        AutoSizeMode = AutoSizeMode.GrowAndShrink;
        BackColor = Theme.Ground;
        ForeColor = Theme.Ink;
        Font = Theme.Body;
        Padding = new Padding(16);

        _list.BackColor = Theme.Field;
        _list.ForeColor = Theme.Ink;
        _openFolder.Text = L.T("Open game folder");
        _close.Text = L.T("Close");
        foreach (var l in new[] { _proxies, _compare, _status }) { l.ForeColor = Theme.Muted; l.Font = Theme.Small; }

        var root = new TableLayoutPanel { AutoSize = true, ColumnCount = 1, Dock = DockStyle.Fill };
        root.Controls.Add(new Label
        {
            Text = L.T("Other mods in the game folder. Untick one to turn it off (it moves to \"CDMP disabled mods\"). Takes effect at the next Start."),
            AutoSize = true, MaximumSize = new Size(460, 0), Margin = new Padding(3, 0, 3, 8),
        });
        root.Controls.Add(_list);
        root.Controls.Add(_status);
        root.Controls.Add(_proxies);
        root.Controls.Add(_compare);
        root.Controls.Add(_match);
        var buttons = new FlowLayoutPanel { AutoSize = true, FlowDirection = FlowDirection.LeftToRight, Margin = new Padding(0, 10, 0, 0) };
        _openFolder.Margin = new Padding(3, 3, 10, 3);
        buttons.Controls.AddRange([_openFolder, _close]);
        root.Controls.Add(buttons);
        Controls.Add(root);
        Theme.Apply(this);

        AcceptButton = _close;
        CancelButton = _close;
        _close.Click += (_, _) => Close();
        _openFolder.Click += (_, _) =>
        {
            try { System.Diagnostics.Process.Start("explorer.exe", $"\"{_bin}\""); } catch (System.ComponentModel.Win32Exception) { }
        };
        _list.ItemCheck += OnItemCheck;
        HandleCreated += (_, _) => Theme.DarkTitleBar(this);
        Fill();
    }

    private void Fill()
    {
        _filling = true;
        _list.Items.Clear();
        var mods = ModList.Asi(_bin);
        foreach (var e in mods) _list.Items.Add(e.Name, e.On);
        _filling = false;
        if (mods.Count == 0) _status.Text = L.T("No other .asi mods. CDMP is the only one.");
        else _status.Text = L.F("{0} on, {1} off.", mods.Count(e => e.On), mods.Count(e => !e.On));

        var px = ModList.Proxies(_bin);
        _proxies.Text = px.Count == 0
            ? ""
            : L.F("Loaders and overlays (always on, needed by the mods): {0}", string.Join(", ", px));
        _proxies.Visible = px.Count > 0;

        var c = ModList.LastComparisonIn(_bin);
        _compare.Text = c == null
            ? L.T("After your next co-op session this shows which mods you and the other player have different.")
            : ModList.Describe(c);
        FillMatch(c == null ? [] : ModList.ToMatch(c, mods));
    }

    /// <summary>One row per mod to get, update or turn on, with a link that looks it up on Nexus Mods.</summary>
    private void FillMatch(List<(string Name, ModList.Gap Why)> rows)
    {
        while (_match.Controls.Count > 0) _match.Controls[0].Dispose();
        _match.Visible = rows.Count > 0;
        foreach (var (name, why) in rows)
        {
            if (why == ModList.Gap.TurnedOff)
            {
                _match.Controls.Add(new Label
                {
                    Text = L.F("{0}: you have it, tick it above", name),
                    AutoSize = true, ForeColor = Theme.Muted, Font = Theme.Small, Margin = new Padding(3, 2, 3, 2),
                });
                continue;
            }
            var find = L.T("find it");
            var text = (why == ModList.Gap.Missing ? L.F("{0}: you don't have it", name) : L.F("{0}: other version", name)) + "  ";
            var link = new LinkLabel
            {
                Text = text + find, AutoSize = true, ForeColor = Theme.Muted, LinkColor = Theme.Ink, ActiveLinkColor = Theme.Ink,
                Font = Theme.Small, Margin = new Padding(3, 2, 3, 2), LinkArea = new LinkArea(text.Length, find.Length),
            };
            link.LinkClicked += (_, _) =>
            {
                try
                {
                    System.Diagnostics.Process.Start(new System.Diagnostics.ProcessStartInfo(ModList.FindUrl(name)) { UseShellExecute = true });
                }
                catch (System.ComponentModel.Win32Exception) { }
            };
            _match.Controls.Add(link);
        }
    }

    private void OnItemCheck(object? sender, ItemCheckEventArgs e)
    {
        if (_filling) return;
        var name = (string)_list.Items[e.Index];
        var on = e.NewValue == CheckState.Checked;
        if (Game.Running())
        {
            e.NewValue = e.CurrentValue;
            _status.Text = L.T("Close the game first, then change mods.");
            return;
        }
        var err = ModList.SetOn(_bin, name, on);
        if (err != null)
        {
            e.NewValue = e.CurrentValue;
            _status.Text = L.F("{0}: {1}", name, L.T(err));
            return;
        }
        if (ModList.LastComparisonIn(_bin) is { } c)
        {
            var now = ModList.Asi(_bin);
            FillMatch(ModList.ToMatch(c, now));
        }
        _status.Text = on ? L.F("{0} is on from the next Start.", name) : L.F("{0} is off from the next Start.", name);
    }
}
