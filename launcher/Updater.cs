// Crimson Desert Multiplayer launcher. SPDX-License-Identifier: GPL-3.0-only
using System.Diagnostics;
using System.Security.Cryptography;
using System.Text;

namespace Cdmp.Launcher;

/// <summary>One file the manifest offers: its version, SHA-256, size and where to get it.</summary>
internal sealed record UpdateEntry(Version Version, string Sha256, long Size, string Url);

/// <summary>A message from the developer for everyone (a banner); Warn shows it in amber.</summary>
internal sealed record UpdateNotice(bool Warn, string Text);

/// <summary>Whether co-op works on one game build. Off = known broken (say, right after a game patch).</summary>
internal sealed record BuildStatus(bool Off, string Text);

/// <summary>
/// The signed update manifest (tools/update/publish_update.py):
///   cdmp-update 1
///   mod &lt;a.b.c&gt; &lt;game PE timestamp, 8 uppercase hex&gt; &lt;sha256&gt; &lt;size&gt; &lt;https url&gt;
///   launcher &lt;a.b.c&gt; &lt;sha256&gt; &lt;size&gt; &lt;https url&gt;
///   notice &lt;info|warn&gt; &lt;text to the end of the line&gt;
///   status &lt;game PE timestamp&gt; &lt;ok|off&gt; &lt;text to the end of the line&gt;
/// Other line kinds are ignored; a malformed mod/launcher line rejects the whole manifest. A malformed
/// notice/status line is only skipped: a bad banner must never stop updates. Older launchers and mods
/// skip notice/status lines as unknown kinds, so adding them to the list breaks nobody.
/// </summary>
internal sealed class UpdateManifest
{
    public const string Header = "cdmp-update 1";
    /// <summary>Longest notice/status text the publisher writes (tools/update/publish_update.py).</summary>
    public const int MaxText = 300;
    public Dictionary<uint, UpdateEntry> Mods { get; } = new();
    public UpdateEntry? Launcher { get; private set; }
    public UpdateNotice? Notice { get; private set; }
    public Dictionary<uint, BuildStatus> Statuses { get; } = new();
    /// <summary>12-17: a newer launcher code pack (AppPacks.cs); null if none or malformed (skipped, never fatal).</summary>
    public AppLine? App { get; private set; }
    /// <summary>The exact signed bytes + signature: a downloaded app pack is kept with them (the shell re-checks it).</summary>
    public byte[] Raw { get; set; } = Array.Empty<byte>();
    public string Sig { get; set; } = "";

    public static UpdateManifest? Parse(byte[] data)
    {
        if (data.Any(b => b >= 0x80)) return null;
        var lines = Encoding.ASCII.GetString(data).Split('\n');
        if (lines.Length == 0 || lines[0] != Header) return null;
        var m = new UpdateManifest();
        m.App = AppPacks.ParseLine(Encoding.ASCII.GetString(data));
        foreach (var line in lines.Skip(1))
        {
            if (line.Length == 0) continue;
            var f = line.Split(' ');
            if (f[0] == "mod")
            {
                if (f.Length != 6 || !IsPe(f[2])) return null;
                var e = Entry(f[1], f[3], f[4], f[5]);
                if (e == null) return null;
                m.Mods[Convert.ToUInt32(f[2], 16)] = e;
            }
            else if (f[0] == "launcher")
            {
                if (f.Length != 5) return null;
                m.Launcher = Entry(f[1], f[2], f[3], f[4]);
                if (m.Launcher == null) return null;
            }
            else if (f[0] == "notice" && f.Length >= 3 && f[1] is "info" or "warn")
            {
                if (Text(line, 2) is { Length: > 0 } t) m.Notice = new UpdateNotice(f[1] == "warn", t);
            }
            else if (f[0] == "status" && f.Length >= 3 && IsPe(f[1]) && f[2] is "ok" or "off")
            {
                if (Text(line, 3) is { } t) m.Statuses[Convert.ToUInt32(f[1], 16)] = new BuildStatus(f[2] == "off", t);
            }
        }
        return m;
    }

    private static bool IsPe(string s) => s.Length == 8 && s.All(Uri.IsHexDigit) && s == s.ToUpperInvariant();

    /// <summary>What follows the first `fields` space-separated fields, or null if it is too long or not printable.</summary>
    private static string? Text(string line, int fields)
    {
        int at = 0;
        for (int i = 0; i < fields && at >= 0; i++)
        {
            at = line.IndexOf(' ', at);
            if (at >= 0) at++;
        }
        var t = at < 0 ? "" : line[at..].TrimEnd('\r', ' ');
        // Shown in the window as is: no control characters (they could fake extra lines).
        return t.Length <= MaxText && t.All(c => c is >= ' ' and <= '~') ? t : null;
    }

    private static UpdateEntry? Entry(string ver, string sha, string size, string url)
    {
        var v = Updater.ParseVersion(ver);
        if (v == null || sha.Length != 64 || !sha.All(c => c is >= '0' and <= '9' or >= 'a' and <= 'f')) return null;
        if (!long.TryParse(size, out var n) || n <= 0) return null;
        if (!Uri.TryCreate(url, UriKind.Absolute, out var u) || u.Scheme != Uri.UriSchemeHttps) return null;
        return new UpdateEntry(v, sha, n, url);
    }
}

/// <summary>Fetches and checks updates: the manifest's signature, then each file's size and SHA-256.</summary>
internal static class Updater
{
    public const string ManifestUrl = MainForm.SiteUrl + "/update/manifest.txt";
    private const long MaxManifest = 64 * 1024, MaxMod = 32L << 20, MaxLauncher = 256L << 20;

    private static readonly HttpClient Http = MakeClient();

    private static HttpClient MakeClient()
    {
        var c = new HttpClient { Timeout = TimeSpan.FromSeconds(60) };
        c.DefaultRequestHeaders.UserAgent.ParseAdd($"CDMP-Launcher/{OwnVersion()}");
        return c;
    }

    /// <summary>"a.b.c" (each part 0-9999) or null.</summary>
    public static Version? ParseVersion(string s)
    {
        var p = s.Split('.');
        if (p.Length != 3) return null;
        var n = new int[3];
        for (int i = 0; i < 3; i++)
            if (p[i].Length is 0 or > 4 || !p[i].All(char.IsAsciiDigit) || !int.TryParse(p[i], out n[i])) return null;
        return new Version(n[0], n[1], n[2]);
    }

    /// <summary>Major.minor.build only (assembly versions carry a 4th part).</summary>
    public static Version Three(Version v) => new(v.Major, v.Minor, Math.Max(v.Build, 0));

    public static Version OwnVersion() => Three(typeof(Updater).Assembly.GetName().Version ?? new Version(0, 0, 0));

    /// <summary>ECDSA P-256 / SHA-256, signature = base64 of raw r||s (IEEE P1363), key = raw X||Y.</summary>
    public static bool Verify(byte[] data, string sigBase64, byte[] publicKey)
    {
        byte[] sig;
        try { sig = Convert.FromBase64String(sigBase64.Trim()); }
        catch (FormatException) { return false; }
        if (sig.Length != 64 || publicKey.Length != 64) return false;
        try
        {
            using var ec = ECDsa.Create(new ECParameters
            {
                Curve = ECCurve.NamedCurves.nistP256,
                Q = new ECPoint { X = publicKey[..32], Y = publicKey[32..] },
            });
            return ec.VerifyData(data, sig, HashAlgorithmName.SHA256, DSASignatureFormat.IeeeP1363FixedFieldConcatenation);
        }
        catch (CryptographicException) { return false; }
    }

    /// <summary>The verified manifest, or null (offline, bad signature, malformed). Never throws.</summary>
    public static async Task<UpdateManifest?> FetchManifestAsync(CancellationToken ct = default)
    {
        try
        {
            var t = DateTimeOffset.UtcNow.ToUnixTimeSeconds();
            var data = await GetAsync($"{ManifestUrl}?t={t}", MaxManifest, ct);
            var sig = Encoding.ASCII.GetString(await GetAsync($"{ManifestUrl}.sig?t={t}", 1024, ct));
            if (!Verify(data, sig, UpdateKey.PublicKey)) return null;
            var m = UpdateManifest.Parse(data);
            if (m != null) { m.Raw = data; m.Sig = sig.Trim(); }
            return m;
        }
        catch (Exception e) when (e is HttpRequestException or TaskCanceledException or IOException or InvalidDataException)
        {
            return null;
        }
    }

    /// <summary>The file's bytes if its size and SHA-256 match the manifest; throws otherwise.</summary>
    public static async Task<byte[]> DownloadAsync(UpdateEntry e, bool launcher, CancellationToken ct = default)
    {
        if (e.Size > (launcher ? MaxLauncher : MaxMod)) throw new InvalidDataException("update too large");
        var data = await GetBigAsync(e.Url, e.Size, ct);
        if (data.Length != e.Size) throw new InvalidDataException("update has the wrong size");
        if (Convert.ToHexStringLower(SHA256.HashData(data)) != e.Sha256) throw new InvalidDataException("update does not match its checksum");
        return data;
    }

    // 0.6.11 (laurence 12-09: the 53 MB launcher stopped at 9.5 MB = 60 s at ~160 KB/s): HttpClient.Timeout counts the
    // whole download, so a slow line never finished an update. Big files: no total limit, 30 s without a byte is a
    // stall, and a dropped download goes on from where it stopped (Range), up to 6 tries.
    private static readonly HttpClient BigHttp = MakeBigClient();
    private const int StallSeconds = 30, Tries = 6;

    private static HttpClient MakeBigClient()
    {
        var c = new HttpClient { Timeout = Timeout.InfiniteTimeSpan };
        c.DefaultRequestHeaders.UserAgent.ParseAdd($"CDMP-Launcher/{OwnVersion()}");
        return c;
    }

    private static async Task<byte[]> GetBigAsync(string url, long size, CancellationToken ct)
    {
        using var m = new MemoryStream();
        var buf = new byte[81920];
        Exception? last = null;
        for (int attempt = 0; attempt < Tries && m.Length < size; attempt++)
        {
            ct.ThrowIfCancellationRequested();
            try
            {
                using var req = new HttpRequestMessage(HttpMethod.Get, url);
                if (m.Length > 0) req.Headers.Range = new System.Net.Http.Headers.RangeHeaderValue(m.Length, null);
                using var stall = CancellationTokenSource.CreateLinkedTokenSource(ct);
                stall.CancelAfter(TimeSpan.FromSeconds(StallSeconds));
                using var r = await BigHttp.SendAsync(req, HttpCompletionOption.ResponseHeadersRead, stall.Token);
                r.EnsureSuccessStatusCode();
                // The server ignored the Range: the whole file again.
                if (m.Length > 0 && r.StatusCode != System.Net.HttpStatusCode.PartialContent) m.SetLength(0);
                await using var s = await r.Content.ReadAsStreamAsync(stall.Token);
                int read;
                while (true)
                {
                    stall.CancelAfter(TimeSpan.FromSeconds(StallSeconds));
                    read = await s.ReadAsync(buf, stall.Token);
                    if (read <= 0) break;
                    if (m.Length + read > size) throw new InvalidDataException("response too large");
                    m.Write(buf, 0, read);
                }
            }
            catch (Exception e) when (!ct.IsCancellationRequested && e is HttpRequestException or IOException or TaskCanceledException or OperationCanceledException)
            {
                last = e;
                await Task.Delay(TimeSpan.FromSeconds(2 * (attempt + 1)), ct);
            }
        }
        if (m.Length != size) throw last ?? new InvalidDataException("update has the wrong size");
        return m.ToArray();
    }

    private static async Task<byte[]> GetAsync(string url, long max, CancellationToken ct)
    {
        using var r = await Http.GetAsync(url, HttpCompletionOption.ResponseHeadersRead, ct);
        r.EnsureSuccessStatusCode();
        if (r.Content.Headers.ContentLength is { } n && n > max) throw new InvalidDataException("response too large");
        await using var s = await r.Content.ReadAsStreamAsync(ct);
        using var m = new MemoryStream();
        var buf = new byte[81920];
        int read;
        while ((read = await s.ReadAsync(buf, ct)) > 0)
        {
            if (m.Length + read > max) throw new InvalidDataException("response too large");
            m.Write(buf, 0, read);
        }
        return m.ToArray();
    }

    // ------------------------------------------------------------ launcher self-update

    /// <summary>The running launcher's exe, or null when it can't replace itself (a dotnet build / debug run).</summary>
    public static string? SelfExe()
    {
        var exe = Environment.ProcessPath;
        if (exe == null || !exe.EndsWith(".exe", StringComparison.OrdinalIgnoreCase)) return null;
        // A framework-dependent build runs CDMP-Launcher.dll next to a stub exe: not what players have.
        if (File.Exists(Path.ChangeExtension(exe, ".dll"))) return null;
        return exe;
    }

    /// <summary>Removes the previous launcher left by a self-update (it may still be exiting: retried a few times).</summary>
    public static async Task CleanupOldAsync(string exe)
    {
        var old = exe + ".old";
        for (int i = 0; i < 10 && File.Exists(old); i++)
        {
            try { File.Delete(old); }
            catch (Exception e) when (e is IOException or UnauthorizedAccessException) { await Task.Delay(1000); }
        }
        try { if (File.Exists(exe + ".new")) File.Delete(exe + ".new"); } catch (Exception e) when (e is IOException or UnauthorizedAccessException) { }
    }

    /// <summary>
    /// Puts the new launcher in place of the running one: written as .new, the running exe renamed to .old
    /// (Windows allows renaming a running exe), .new renamed to the exe. Rolls back on failure.
    /// </summary>
    public static void Replace(string exe, byte[] data, Version expected)
    {
        var tmp = exe + ".new";
        var old = exe + ".old";
        File.WriteAllBytes(tmp, data);
        // The file must say it is that version, or a mislabelled upload would update and restart forever.
        var fv = FileVersionInfo.GetVersionInfo(tmp);
        if (new Version(fv.FileMajorPart, fv.FileMinorPart, fv.FileBuildPart) != expected)
        {
            File.Delete(tmp);
            throw new InvalidDataException($"the download says it is {fv.FileMajorPart}.{fv.FileMinorPart}.{fv.FileBuildPart}, not {expected}");
        }
        if (File.Exists(old)) File.Delete(old);
        File.Move(exe, old);
        try { File.Move(tmp, exe); }
        catch
        {
            File.Move(old, exe);
            throw;
        }
    }

    public static void Restart(string exe)
    {
        var args = Environment.GetCommandLineArgs().Skip(1).Select(a => a.Contains(' ') ? $"\"{a}\"" : a);
        Process.Start(new ProcessStartInfo(exe, string.Join(" ", args)) { UseShellExecute = false });
    }
}
