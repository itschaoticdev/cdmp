// Crimson Desert Multiplayer launcher. SPDX-License-Identifier: GPL-3.0-only
using System.Globalization;
using System.Net.Http;
using System.Text.Json;
using System.Text.RegularExpressions;

namespace Cdmp.Launcher;

/// <summary>One public room: a host that chose to be listed ([relay] public=1).</summary>
internal sealed record PublicRoom(string Code, string Name, int Players, int Max, uint Build, string Version, int AgeSeconds)
{
    public bool Full => Players >= Max;
}

/// <summary>
/// The "Servers" list: GET cdmp.breakneckhosting.com/api/rooms (tools/reports/cdmp_reports.py). Hosts announce
/// themselves from the mod (src/mod/room_announce.cpp); the list never has IPs, only room codes.
/// </summary>
internal static partial class Rooms
{
    public const string Url = MainForm.SiteUrl + "/api/rooms";
    private const int MaxRooms = 500;

    [GeneratedRegex(@"^[0-9]{1,3}(\.[0-9]{1,4}){1,3}$")]
    private static partial Regex VersionRe();

    /// <summary>Printable ASCII, trimmed, 32 characters: what the mod and the server allow too.</summary>
    public static string CleanName(string? name)
    {
        var s = new string((name ?? "").Where(c => c >= 0x20 && c < 0x7F).ToArray()).Trim();
        return s.Length > 32 ? s[..32].TrimEnd() : s;
    }

    /// <summary>The rooms in a server answer; anything malformed is skipped, never trusted.</summary>
    public static List<PublicRoom> Parse(string json)
    {
        var list = new List<PublicRoom>();
        JsonDocument doc;
        try { doc = JsonDocument.Parse(json); }
        catch (JsonException) { return list; }
        using (doc)
        {
            if (doc.RootElement.ValueKind != JsonValueKind.Object || !doc.RootElement.TryGetProperty("rooms", out var rooms) ||
                rooms.ValueKind != JsonValueKind.Array)
                return list;
            foreach (var r in rooms.EnumerateArray())
            {
                if (list.Count >= MaxRooms) break;
                if (r.ValueKind != JsonValueKind.Object) continue;
                string? Str(string k) => r.TryGetProperty(k, out var v) && v.ValueKind == JsonValueKind.String ? v.GetString() : null;
                int? Int(string k) => r.TryGetProperty(k, out var v) && v.ValueKind == JsonValueKind.Number && v.TryGetInt32(out var i) ? i : null;
                var code = RoomCode.Normalize(Str("code"));
                var players = Int("players");
                var max = Int("max");
                var build = Str("build");
                var version = Str("version");
                if (code == null || players is not { } p || max is not { } m || m < 2 || m > 4 || p < 1 || p > m) continue;
                if (build is not { Length: 8 } || !uint.TryParse(build, NumberStyles.HexNumber, CultureInfo.InvariantCulture, out var pe)) continue;
                if (version == null || !VersionRe().IsMatch(version)) continue;
                var name = CleanName(Str("name"));
                list.Add(new PublicRoom(code, name.Length == 0 ? "CDMP room" : name, p, m, pe, version, Math.Max(0, Int("age") ?? 0)));
            }
        }
        return list;
    }

    public static async Task<List<PublicRoom>> FetchAsync(HttpClient? http = null, string url = Url)
    {
        using var own = http == null ? new HttpClient { Timeout = TimeSpan.FromSeconds(15) } : null;
        var client = http ?? own!;
        using var res = await client.GetAsync(url).ConfigureAwait(false);
        if (!res.IsSuccessStatusCode) throw new InvalidOperationException($"the server answered {(int)res.StatusCode}");
        return Parse(await res.Content.ReadAsStringAsync().ConfigureAwait(false));
    }
}
