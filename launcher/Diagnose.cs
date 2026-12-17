// Crimson Desert Multiplayer launcher. SPDX-License-Identifier: GPL-3.0-only
using System.Diagnostics;
using System.IO.Compression;
using System.Text;
using System.Text.RegularExpressions;

namespace Cdmp.Launcher;

/// <summary>
/// Takes personal details out of a text before it leaves the PC: player names, Steam ids, the Windows user and
/// PC name, and IP addresses. Each distinct value gets its own numbered stand-in (player1, player2, ...) and the
/// same value gets the same stand-in in every file, so a report still shows who did what. Room codes go too
/// (they work like a password).
/// </summary>
internal sealed partial class Anonymizer
{
    // Kept as they are: loopback, "any", and the public CDMP relay (useful in a report and not anyone's own address).
    private static readonly HashSet<string> KeepIps = ["127.0.0.1", "0.0.0.0", "255.255.255.255", Settings.DefaultRelay.Split(':')[0]];

    private readonly Dictionary<string, string> _names = new(StringComparer.OrdinalIgnoreCase);
    private readonly Dictionary<string, string> _ids = [];
    private readonly Dictionary<string, string> _ips = [];
    private readonly string? _user, _pc;

    public Anonymizer(string? windowsUser = null, string? pcName = null)
    {
        _user = Usable(windowsUser ?? Environment.UserName);
        _pc = Usable(pcName ?? Environment.MachineName);
    }

    private static string? Usable(string? s) => string.IsNullOrWhiteSpace(s) || s.Trim().Length < 2 ? null : s.Trim();

    /// <summary>A name to hide wherever it appears (the player's own, from the launcher).</summary>
    public void AddName(string? name)
    {
        var n = Usable(name);
        if (n == null || n.Equals("Player", StringComparison.OrdinalIgnoreCase) || _names.ContainsKey(n)) return;
        _names[n] = $"<player{_names.Count + 1}>";
    }

    // The mod's log names players in quotes after these words (log lines like: Config: player 'X', connected to peer 'X').
    [GeneratedRegex(@"(?:player|peer|connected to|Co-op:|guest|host|name)\s*'([^'\r\n]{1,32})'", RegexOptions.IgnoreCase)]
    private static partial Regex QuotedName();
    [GeneratedRegex(@"(?im)^\s*(?:player_name|public_name)\s*=\s*(.+?)\s*$")]
    private static partial Regex IniName();
    [GeneratedRegex(@"\b7656119\d{10}\b")]
    private static partial Regex SteamId();
    // An IPv4 address; a version number (1.0.0.3850, v1.2.3.4) is not one: checked in Replace.
    [GeneratedRegex(@"(?<![\w.])(\d{1,3})\.(\d{1,3})\.(\d{1,3})\.(\d{1,3})(?![\w.]*\d)")]
    private static partial Regex Ipv4();
    [GeneratedRegex(@"(?i)\b([A-Z]:\\(?:Users|Documents and Settings)\\)([^\\/\r\n""]+)")]
    private static partial Regex UserPath();

    /// <summary>Finds the names in a text first, so that every file of one report uses the same numbering.</summary>
    public void Learn(string text)
    {
        foreach (Match m in IniName().Matches(text)) AddName(m.Groups[1].Value);
        foreach (Match m in QuotedName().Matches(text)) AddName(m.Groups[1].Value);
    }

    public string Clean(string text)
    {
        text = Reports.Scrub(text);
        text = UserPath().Replace(text, "$1<user>");
        // Longest first: "Kody Smith" before "Kody".
        foreach (var (name, stand) in _names.OrderByDescending(p => p.Key.Length))
            text = Regex.Replace(text, NameBounds(name), stand, RegexOptions.IgnoreCase);
        if (_user != null) text = Regex.Replace(text, NameBounds(_user), "<user>", RegexOptions.IgnoreCase);
        if (_pc != null) text = Regex.Replace(text, NameBounds(_pc), "<pc>", RegexOptions.IgnoreCase);
        text = SteamId().Replace(text, m => Numbered(_ids, m.Value, "steamid"));
        text = Ipv4().Replace(text, m =>
        {
            for (int i = 1; i <= 4; i++) if (int.Parse(m.Groups[i].Value) > 255) return m.Value;
            // "v1.2.3.4" / "version 1.2.3.4": a version, not an address.
            int at = m.Index;
            if (at > 0 && char.ToLowerInvariant(text[at - 1]) == 'v') return m.Value;
            return KeepIps.Contains(m.Value) ? m.Value : Numbered(_ips, m.Value, "ip");
        });
        return text;
    }

    // Whole words only: a name "Al" must not eat "Alpha".
    private static string NameBounds(string s) => $@"(?<![\w]){Regex.Escape(s)}(?![\w])";

    private static string Numbered(Dictionary<string, string> map, string value, string kind)
    {
        if (!map.TryGetValue(value, out var stand)) map[value] = stand = $"<{kind}{map.Count + 1}>";
        return stand;
    }
}

/// <summary>Other mods in bin64 that matter to co-op: ASI loaders, .asi mods and ReShade. Never blocks anything.</summary>
internal static class OtherMods
{
    // Files that make the game load extra code. winmm.dll is ours when its bytes are (Mod.State checks that).
    private static readonly (string File, string What)[] Loaders =
    [
        ("dinput8.dll", "an ASI loader or mod (dinput8.dll)"),
        ("version.dll", "an ASI loader or mod (version.dll)"),
        ("dsound.dll", "an ASI loader or mod (dsound.dll)"),
        ("d3d11.dll", "a graphics hook (d3d11.dll)"),
        ("d3d12.dll", "a graphics hook (d3d12.dll)"),
        ("dxgi.dll", "ReShade or a graphics hook (dxgi.dll)"),
        ("xinput1_3.dll", "an input hook (xinput1_3.dll)"),
        ("xinput1_4.dll", "an input hook (xinput1_4.dll)"),
    ];

    public record Found(string Name, string Hint);

    public static List<Found> Scan(string bin, Func<string, bool>? isOurLoader = null)
    {
        var found = new List<Found>();
        try
        {
            foreach (var (file, what) in Loaders)
                if (File.Exists(Path.Combine(bin, file))) found.Add(new(file, what));
            var winmm = Path.Combine(bin, "winmm.dll");
            if (File.Exists(winmm) && isOurLoader != null && !isOurLoader(winmm))
                found.Add(new("winmm.dll", "another mod's ASI loader. One loader is enough: it loads every .asi in bin64"));
            foreach (var asi in Directory.EnumerateFiles(bin, "*.asi"))
            {
                var name = Path.GetFileName(asi);
                if (!name.Equals("cdmp.asi", StringComparison.OrdinalIgnoreCase))
                    found.Add(new(name, "another .asi mod. Gameplay mods must be the same on both PCs"));
            }
            if (File.Exists(Path.Combine(bin, "ReShade.ini")) || Directory.Exists(Path.Combine(bin, "reshade-shaders")))
                found.Add(new("ReShade", "ReShade. Usually fine; turn it off if the game crashes at start"));
        }
        catch (IOException) { }
        catch (UnauthorizedAccessException) { }
        return found;
    }

    /// <summary>One line for the window ("" when there is nothing).</summary>
    public static string Summary(List<Found> found) => found.Count switch
    {
        0 => "",
        1 => $"Other mod found: {found[0].Name}. Gameplay mods must match on both PCs.",
        _ => $"Other mods found: {string.Join(", ", found.Select(f => f.Name))}. Gameplay mods must match on both PCs.",
    };
}

/// <summary>
/// "Diagnose": one zip on the Desktop with everything needed to look into a problem (logs, settings, versions,
/// other mods, a short form to fill in), personal details taken out (Anonymizer). Nothing is sent anywhere:
/// the player attaches the zip where they ask for help.
/// </summary>
internal static class Diagnose
{
    public const string BugChannel = "#bug-reports on the CDMP Discord: " + MainForm.DiscordUrl;
    private const int MaxFile = 2 * 1024 * 1024;

    // cdmp.log, the previous sessions (cdmp.1.log newest ... cdmp.5.log), the probe report and the settings.
    public static readonly string[] GameFiles =
        ["cdmp.log", "cdmp.1.log", "cdmp.2.log", "cdmp.3.log", "cdmp.4.log", "cdmp.5.log", "cdmp_report.txt", "cdmp.ini", "cdmp.user.ini"];

    public const string BugForm =
        "CDMP BUG REPORT - fill in what you can, then post it with this zip.\r\n" +
        "=================================================================\r\n\r\n" +
        "What happened (one or two lines):\r\n\r\n\r\n" +
        "Roughly when (your clock, e.g. 21:40):\r\n\r\n" +
        "Were you the host or the guest?\r\n\r\n" +
        "What were you doing (riding, fast travel, a fight, a loading screen...)?\r\n\r\n\r\n" +
        "Does it happen again if you try the same thing?\r\n\r\n" +
        "Your friend's report zip too? (each game only knows its own side)\r\n\r\n" +
        "-----------------------------------------------------------------\r\n" +
        "Post it in " + BugChannel + "\r\n" +
        "or attach it to a post on the Nexus page. Player names, Steam ids, your Windows\r\n" +
        "user and PC name, IP addresses and room codes were taken out of these files.\r\n";

    /// <summary>Builds the zip at <paramref name="zipPath"/>; returns what went in (for the status line).</summary>
    public static List<string> Build(string zipPath, string? bin, string playerName, string launcherVersion, Anonymizer? anon = null)
    {
        anon ??= new Anonymizer();
        anon.AddName(playerName);
        var texts = new List<(string Name, string Text)>();
        if (bin != null)
            foreach (var f in GameFiles)
                if (ReadText(Path.Combine(bin, f)) is { } t) texts.Add((f, t));
        var launcherJson = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.ApplicationData), "CDMP", "launcher.json");
        if (ReadText(launcherJson) is { } lj) texts.Add(("launcher.json", DropContact(lj)));
        texts.Add(("versions.txt", Versions(bin, launcherVersion)));
        texts.Add(("other-mods.txt", OtherModsText(bin)));

        foreach (var (_, t) in texts) anon.Learn(t);   // every name first: the same numbering in every file
        var added = new List<string>();
        Directory.CreateDirectory(Path.GetDirectoryName(zipPath)!);
        if (File.Exists(zipPath)) File.Delete(zipPath);
        using (var zip = ZipFile.Open(zipPath, ZipArchiveMode.Create))
        {
            foreach (var (name, text) in texts)
            {
                Write(zip, name, anon.Clean(text));
                added.Add(name);
            }
            Write(zip, "BUG-REPORT.txt", BugForm);
        }
        return added;
    }

    public static string DefaultZipPath() =>
        Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.DesktopDirectory), $"CDMP-diagnose-{DateTime.Now:yyyyMMdd-HHmmss}.zip");

    private static void Write(ZipArchive zip, string name, string text)
    {
        using var w = new StreamWriter(zip.CreateEntry(name, CompressionLevel.Optimal).Open(), new UTF8Encoding(false));
        w.Write(text);
    }

    private static string? ReadText(string path)
    {
        try
        {
            using var fs = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete);
            if (fs.Length > MaxFile) fs.Seek(-MaxFile, SeekOrigin.End);   // the end: the session that went wrong
            using var sr = new StreamReader(fs, Encoding.UTF8, detectEncodingFromByteOrderMarks: true);
            return sr.ReadToEnd();
        }
        catch (IOException) { return null; }
        catch (UnauthorizedAccessException) { return null; }
    }

    // The contact field (Discord name / e-mail the player typed for "Send logs") stays out of a zip they post publicly.
    private static string DropContact(string json) =>
        Regex.Replace(json, "(\"Contact\"\\s*:\\s*)\"(?:[^\"\\\\]|\\\\.)*\"", "$1\"<removed>\"");

    internal static string Versions(string? bin, string launcherVersion)
    {
        var sb = new StringBuilder();
        sb.AppendLine($"Launcher: {launcherVersion}");
        sb.AppendLine($"Windows: {Environment.OSVersion.VersionString}{(Environment.Is64BitOperatingSystem ? " 64-bit" : "")}");
        sb.AppendLine($"Report made: {DateTime.Now:yyyy-MM-dd HH:mm:ss} (UTC{DateTimeOffset.Now:zzz})");
        if (bin == null) { sb.AppendLine("Game folder: not found"); return sb.ToString(); }
        var exe = Path.Combine(bin, Game.Exe);
        string? ver = null;
        try { ver = FileVersionInfo.GetVersionInfo(exe).FileVersion?.Trim(); } catch { }
        var pe = Game.PeTimestamp(exe);
        sb.AppendLine($"Game: {ver ?? "unknown"} (build stamp {(pe is { } p ? $"0x{p:X8}" : "unreadable")}; the mod is for {Game.SupportedBuild})");
        sb.AppendLine($"Game folder: {bin}");
        sb.AppendLine($"Mod: {Mod.State(bin)}, installed version {Mod.InstalledVersion(bin)?.ToString() ?? "none"}, launcher carries {Mod.EmbeddedVersion()?.ToString() ?? "?"}");
        sb.AppendLine($"Layout: {(Mod.HasSignedLoader(bin) ? "signed loader (cdmp.asi) + cdmp-core.dll" : "old (cdmp.asi is the mod)")}");
        foreach (var f in new[] { "cdmp.asi", "cdmp.asi.off", "cdmp-core.dll", "cdmp_loader.txt", "winmm.dll", "cdmp.ini" })
        {
            var fi = new FileInfo(Path.Combine(bin, f));
            if (fi.Exists) sb.AppendLine($"  {f}: {fi.Length} bytes, {fi.LastWriteTime:yyyy-MM-dd HH:mm}");
        }
        return sb.ToString();
    }

    private static string OtherModsText(string? bin)
    {
        if (bin == null) return "Game folder not found.\r\n";
        var found = OtherMods.Scan(bin, Mod.IsOurLoader);
        if (found.Count == 0) return "No other loaders, .asi mods or ReShade in bin64.\r\n";
        return string.Join("\r\n", found.Select(f => $"{f.Name}: {f.Hint}")) + "\r\n";
    }
}
