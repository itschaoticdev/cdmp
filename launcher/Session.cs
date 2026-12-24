// Crimson Desert Multiplayer launcher. SPDX-License-Identifier: GPL-3.0-only
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;

namespace Cdmp.Launcher;

/// <summary>Room codes in the mod's format (src/common/room_code.cpp): 16 Crockford base32 characters.</summary>
internal static class RoomCode
{
    private const string Alphabet = "0123456789ABCDEFGHJKMNPQRSTVWXYZ";

    public static string New()
    {
        var sb = new StringBuilder(16);
        for (int i = 0; i < 16; i++) sb.Append(Alphabet[RandomNumberGenerator.GetInt32(32)]);
        return sb.ToString();
    }

    /// <summary>The canonical code from what someone typed or pasted, or null. Same rules as the mod.</summary>
    public static string? Normalize(string? text)
    {
        if (text == null) return null;
        var sb = new StringBuilder(16);
        foreach (var raw in text)
        {
            if (raw is '-' or ' ' or '\t') continue;
            var c = char.ToUpperInvariant(raw);
            c = c switch { 'O' => '0', 'I' or 'L' => '1', _ => c };
            if (Alphabet.IndexOf(c) < 0) return null;
            sb.Append(c);
        }
        return sb.Length == 16 ? sb.ToString() : null;
    }

    /// <summary>The code inside a longer text (a pasted invite), else null.</summary>
    public static string? Find(string? text) =>
        System.Text.RegularExpressions.Regex.Matches(text ?? "", @"(?<![0-9A-Za-z-])[0-9A-Za-z]{4}(?:-[0-9A-Za-z]{4}){3}(?![0-9A-Za-z-])")
            .Select(m => Normalize(m.Value)).FirstOrDefault(c => c != null);

    /// <summary>What "Copy invite" puts on the clipboard: everything a friend without CDMP needs, ready to paste.</summary>
    public static string Invite(string code, string site, Settings s)
    {
        var lines = new List<string>
        {
            L.T("Play Crimson Desert co-op with me!"),
            L.F("1. Get the CDMP launcher: {0}", site),
            L.F("2. Pick \"Join a friend\" and paste this code: {0}", Format(code)),
        };
        var ticks = new List<string>();
        if (s.ShareQuests) ticks.Add(L.T("Share quests and boss fights with my friend (beta)"));
        if (s.SteamRoute) ticks.Add(L.T("Use Steam's network when it is faster (beta)"));
        if (ticks.Count > 0) lines.Add(L.F("3. Tick: {0}", string.Join(" + ", ticks.Select(t => $"\"{t}\""))));
        lines.Add(L.F("{0}. Press Start. We need the same game version.", ticks.Count > 0 ? 4 : 3));
        return string.Join(Environment.NewLine, lines);
    }

    public static string Format(string code) =>
        string.Join("-", Enumerable.Range(0, code.Length / 4).Select(i => code.Substring(i * 4, 4)));
}

/// <summary>Edits cdmp.ini keys in place, keeping the comments of the template.</summary>
internal static class Ini
{
    public static string Set(string text, string section, string key, string value)
    {
        var lines = text.Replace("\r\n", "\n").Split('\n').ToList();
        int start = lines.FindIndex(l => l.Trim().Equals($"[{section}]", StringComparison.OrdinalIgnoreCase));
        if (start < 0)
        {
            if (lines.Count > 0 && lines[^1].Length != 0) lines.Add("");
            lines.Add($"[{section}]");
            lines.Add($"{key}={value}");
            return string.Join("\r\n", lines);
        }
        int end = lines.FindIndex(start + 1, l => l.TrimStart().StartsWith('['));
        if (end < 0) end = lines.Count;
        for (int i = start + 1; i < end; i++)
        {
            var t = lines[i].TrimStart();
            if (t.StartsWith(';')) continue;
            int eq = t.IndexOf('=');
            if (eq > 0 && t[..eq].Trim().Equals(key, StringComparison.OrdinalIgnoreCase))
            {
                lines[i] = $"{key}={value}";
                return string.Join("\r\n", lines);
            }
        }
        // Not there: right after the last non-empty line of the section.
        int at = end;
        while (at > start + 1 && lines[at - 1].Trim().Length == 0) at--;
        lines.Insert(at, $"{key}={value}");
        return string.Join("\r\n", lines);
    }

    /// <summary>The value of key in [section], or null (commented-out keys don't count).</summary>
    public static string? Get(string text, string section, string key)
    {
        string? current = null;
        foreach (var raw in text.Replace("\r\n", "\n").Split('\n'))
        {
            var t = raw.Trim();
            if (t.StartsWith('[') && t.EndsWith(']')) { current = t[1..^1].Trim(); continue; }
            if (t.Length == 0 || t.StartsWith(';') || t.StartsWith('#') || current == null) continue;
            int eq = t.IndexOf('=');
            if (eq > 0 && current.Equals(section, StringComparison.OrdinalIgnoreCase)
                && t[..eq].Trim().Equals(key, StringComparison.OrdinalIgnoreCase))
                return t[(eq + 1)..].Trim();
        }
        return null;
    }

    /// <summary>Every (section, key, value) of an ini, in order (commented-out keys skipped).</summary>
    public static IEnumerable<(string Section, string Key, string Value)> Entries(string text)
    {
        string? current = null;
        foreach (var raw in text.Replace("\r\n", "\n").Split('\n'))
        {
            var t = raw.Trim();
            if (t.StartsWith('[') && t.EndsWith(']')) { current = t[1..^1].Trim(); continue; }
            if (t.Length == 0 || t.StartsWith(';') || t.StartsWith('#') || current == null) continue;
            int eq = t.IndexOf('=');
            if (eq > 0) yield return (current, t[..eq].Trim(), t[(eq + 1)..].Trim());
        }
    }

    // The player's own choices in cdmp.ini that a Start must not reset to the template's value.
    // Everything else follows the template, so a new mod version's defaults (fixes) still reach everyone.
    public static readonly (string Section, string Key)[] Kept =
    [
        ("net", "ban_list"),
        ("overlay", "enabled"),
        ("overlay", "self_marker"),
        ("overlay", "language"),
        ("coop", "save_backup"),
    ];

    /// <summary>
    /// The ini a Start writes: <paramref name="built"/> (template + the launcher's choices), with the
    /// <see cref="Kept"/> keys of the old cdmp.ini, then every key of cdmp.user.ini on top (the place for
    /// your own settings: the launcher never writes it). Keys the launcher sets (name, role, relay, room)
    /// can't be overridden from cdmp.user.ini: the launcher's window decides those.
    /// </summary>
    public static string Merge(string built, string? oldIni, string? userIni)
    {
        if (oldIni != null)
            foreach (var (section, key) in Kept)
                if (Get(oldIni, section, key) is { } v) built = Set(built, section, key, v);
        if (userIni != null)
            foreach (var (section, key, value) in Entries(userIni))
                if (!LauncherOwned(section, key)) built = Set(built, section, key, value);
        return built;
    }

    private static bool LauncherOwned(string section, string key) => (section.ToLowerInvariant(), key.ToLowerInvariant()) switch
    {
        ("general", "player_name") or ("net", "transport") or ("net", "role") or ("net", "steam_route") or ("relay", "server") or ("relay", "room")
            or ("relay", "public") or ("relay", "public_name") or ("report", "live_log") or ("update", "auto") => true,
        _ => false,
    };

    /// <summary>Only what the mod reads in a name: printable ASCII, no '=' or newlines, 24 characters.</summary>
    public static string CleanName(string name)
    {
        var s = new string(name.Where(c => c >= 0x20 && c < 0x7F && c != '=' && c != ';').ToArray()).Trim();
        // 12-12: a folder path pasted as the name ("Q:\Steam\steamapps\commo") went to the other player.
        if (s.IndexOfAny(['\\', '/', ':']) >= 0) s = "";
        if (s.Length > 24) s = s[..24];
        return s.Length == 0 ? "Player" : s;
    }

    /// <summary>The full cdmp.ini for a host or a guest joining through the relay.</summary>
    /// <param name="liveLog">[report] live_log: the mod sends its log live to the CDMP developer (on by default).</param>
    /// <param name="publicRoom">[relay] public: a host lists its room on the public room list (off by default).</param>
    /// <param name="publicName">[relay] public_name: the name in that list (empty = the player name).</param>
    public static string Build(bool host, string name, string relay, string code, bool liveLog = true,
                               bool publicRoom = false, string publicName = "")
    {
        var text = Mod.Template(host);
        text = Set(text, "general", "player_name", CleanName(name));
        text = Set(text, "net", "transport", "relay");
        text = Set(text, "net", "role", host ? "host" : "guest");
        text = Set(text, "relay", "server", relay);
        text = Set(text, "relay", "room", RoomCode.Format(code));
        text = Set(text, "report", "live_log", liveLog ? "1" : "0");
        text = Set(text, "relay", "public", host && publicRoom ? "1" : "0");
        text = Set(text, "relay", "public_name", host && publicRoom ? new string(Rooms.CleanName(publicName).Where(c => c != '=' && c != ';').ToArray()) : "");
        return text;
    }
}

/// <summary>What the launcher remembers, in %APPDATA%\CDMP\launcher.json.</summary>
internal sealed class Settings
{
    // Breakneck's relay (tools/relay, cdmp_relay.exe).
    public const string DefaultRelay = "66.51.99.113:37020";

    public string Name { get; set; } = Environment.UserName;
    public string? GameDir { get; set; }
    /// <summary>On by default: the launcher and the mod update themselves ([update] auto in cdmp.ini; Updater.cs).</summary>
    public bool AutoUpdate { get; set; } = true;
    public string? HostCode { get; set; }
    public string? JoinCode { get; set; }
    public bool Host { get; set; } = true;
    public string Relay { get; set; } = DefaultRelay;
    public string Contact { get; set; } = "";
    /// <summary>On by default: the mod sends its log live while playing ([report] live_log).</summary>
    public bool LiveLog { get; set; } = true;
    /// <summary>Off by default: a host lists its room on the public room list ([relay] public).</summary>
    public bool PublicRoom { get; set; }
    public string PublicName { get; set; } = "";
    /// <summary>"" = Windows' language when the launcher has it (en, es, ko), else English.</summary>
    public string Language { get; set; } = "";
    // Co-op settings (CoopSettings.cs, launcher 0.6.13): the mod's defaults.
    public bool Voice { get; set; } = true;
    public int VoiceKey { get; set; } = 0x05;  // Mouse 4
    public bool PartnerRevive { get; set; } = true;
    public bool NoMenuPause { get; set; } = true;
    public string EnemyHpScale { get; set; } = "1.5";
    /// <summary>Launcher 0.6.14: [coop] horse (the other player's horse copy, mod 0.5.74+; off = test feature).</summary>
    public bool HorseCopy { get; set; }
    /// <summary>Launcher 0.7.2: [coop] shared_quests (mod 0.5.138+), the tick box above Start. Off by default: beta.</summary>
    public bool ShareQuests { get; set; }
    /// <summary>Launcher 0.7.5: [relay] players=3 (mod 0.5.147+). Off by default: test.</summary>
    public bool ThreePlayers { get; set; }
    /// <summary>Launcher 0.7.6: [net] steam_route (mod 0.5.153+). Off by default: both see each other's Steam account.</summary>
    public bool SteamRoute { get; set; }

    private static string PathOf() =>
        Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.ApplicationData), "CDMP", "launcher.json");

    public static Settings Load()
    {
        try { return JsonSerializer.Deserialize<Settings>(File.ReadAllText(PathOf())) ?? new Settings(); }
        catch { return new Settings(); }
    }

    public void Save()
    {
        try
        {
            Directory.CreateDirectory(Path.GetDirectoryName(PathOf())!);
            File.WriteAllText(PathOf(), JsonSerializer.Serialize(this, new JsonSerializerOptions { WriteIndented = true }));
        }
        catch { }
    }
}
