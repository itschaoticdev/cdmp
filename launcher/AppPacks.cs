// Crimson Desert Multiplayer launcher. SPDX-License-Identifier: GPL-3.0-only
//
// 12-17 (Kody: "we shouldnt have to keep re signing a exe"): the launcher exe is a fixed shell
// (launcher.shell/) that never has to change. The launcher's code is CdmpLauncherApp.dll: the exe
// carries one copy, and newer copies come through the signed update list as an "app" line:
//     app <a.b.c> <min shell api> <sha256> <size> <https url>
// A downloaded app is kept with the exact manifest + signature that listed it, so at every start the
// shell checks it against the update key again (a file swapped on disk is never run). A pack that never
// opens its window twice is dropped and the exe's own copy runs. This file is compiled into BOTH the
// shell and the app (one copy of the rules).
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;

namespace Cdmp.Launcher;

internal sealed record AppLine(Version Version, int MinShell, string Sha256, long Size, string Url);

internal sealed class AppPackState
{
    public string? Current { get; set; }
    public int Trial { get; set; }
    public List<string> Bad { get; set; } = new();
}

internal static class AppPacks
{
    /// <summary>What the shell can host. A pack needing more waits for a new signed exe.</summary>
    public const int ShellApi = 1;
    public const int MaxTrials = 2;

    public static string Dir() =>
        Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "CDMP", "app");

    /// <summary>The "app" line of a manifest's text, or null (missing or malformed).</summary>
    public static AppLine? ParseLine(string manifestText)
    {
        foreach (var line in manifestText.Split('\n'))
        {
            var f = line.TrimEnd('\r').Split(' ');
            if (f.Length != 6 || f[0] != "app") continue;
            var p = f[1].Split('.');
            if (p.Length != 3 || !p.All(x => x.Length is > 0 and <= 4 && x.All(char.IsAsciiDigit))) return null;
            if (!int.TryParse(f[2], out var minShell) || minShell < 1) return null;
            if (f[3].Length != 64 || !f[3].All(c => c is >= '0' and <= '9' or >= 'a' and <= 'f')) return null;
            if (!long.TryParse(f[4], out var size) || size <= 0) return null;
            if (!Uri.TryCreate(f[5], UriKind.Absolute, out var u) || u.Scheme != Uri.UriSchemeHttps) return null;
            return new AppLine(new Version(int.Parse(p[0]), int.Parse(p[1]), int.Parse(p[2])), minShell, f[3], size, f[5]);
        }
        return null;
    }

    public static bool VerifySig(byte[] data, string sigBase64, byte[] publicKey)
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

    public static AppPackState Load(string dir)
    {
        try { return JsonSerializer.Deserialize<AppPackState>(File.ReadAllText(Path.Combine(dir, "state.json"))) ?? new(); }
        catch (Exception e) when (e is IOException or JsonException or UnauthorizedAccessException) { return new(); }
    }

    public static void Save(string dir, AppPackState s)
    {
        try
        {
            Directory.CreateDirectory(dir);
            var tmp = Path.Combine(dir, "state.json.tmp");
            File.WriteAllText(tmp, JsonSerializer.Serialize(s));
            File.Move(tmp, Path.Combine(dir, "state.json"), overwrite: true);
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException) { }
    }

    /// <summary>The app bytes if (data, manifest, sig) is a pack the update key vouches for and this shell can run.</summary>
    public static AppLine? Check(byte[] dll, byte[] manifest, string sig, byte[] publicKey, int shellApi = ShellApi)
    {
        if (!VerifySig(manifest, sig, publicKey) || manifest.Any(b => b >= 0x80)) return null;
        var line = ParseLine(Encoding.ASCII.GetString(manifest));
        if (line == null || line.MinShell > shellApi || dll.LongLength != line.Size) return null;
        return Convert.ToHexStringLower(SHA256.HashData(dll)) == line.Sha256 ? line : null;
    }

    /// <summary>Stores a downloaded app (already checked against the manifest by the caller; checked again here).</summary>
    public static void Install(string dir, byte[] dll, byte[] manifest, string sig, byte[] publicKey)
    {
        var line = Check(dll, manifest, sig, publicKey) ?? throw new InvalidDataException("the launcher update isn't vouched for by the signed list");
        var v = line.Version.ToString(3);
        Directory.CreateDirectory(dir);
        foreach (var (ext, bytes) in new[] { ("dll", dll), ("manifest", manifest), ("sig", Encoding.ASCII.GetBytes(sig.Trim())) })
        {
            var tmp = Path.Combine(dir, $"app-{v}.{ext}.tmp");
            File.WriteAllBytes(tmp, bytes);
            File.Move(tmp, Path.Combine(dir, $"app-{v}.{ext}"), overwrite: true);
        }
        var s = Load(dir);
        s.Bad.Remove(v);
        s.Current = v; s.Trial = 0;
        Save(dir, s);
        foreach (var f in Directory.GetFiles(dir, "app-*"))
            if (!Path.GetFileName(f).StartsWith($"app-{v}.", StringComparison.Ordinal))
                try { File.Delete(f); } catch (Exception e) when (e is IOException or UnauthorizedAccessException) { }
    }

    /// <summary>The stored app to run (and counts one trial), or null for the exe's own copy.</summary>
    public static (byte[] Dll, Version Version)? Choose(string dir, Version builtin, byte[] publicKey, int shellApi = ShellApi)
    {
        var s = Load(dir);
        if (s.Current is not { } v || s.Bad.Contains(v)) return null;
        if (s.Trial >= MaxTrials)
        {
            s.Bad.Add(v); s.Current = null; s.Trial = 0;
            Save(dir, s);
            return null;
        }
        byte[] dll, manifest; string sig;
        try
        {
            dll = File.ReadAllBytes(Path.Combine(dir, $"app-{v}.dll"));
            manifest = File.ReadAllBytes(Path.Combine(dir, $"app-{v}.manifest"));
            sig = File.ReadAllText(Path.Combine(dir, $"app-{v}.sig"));
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException) { return null; }
        var line = Check(dll, manifest, sig, publicKey, shellApi);
        if (line == null || line.Version.ToString(3) != v || line.Version <= builtin) return null;
        s.Trial++;
        Save(dir, s);
        return (dll, line.Version);
    }

    /// <summary>The window is up: the running pack starts fine.</summary>
    public static void MarkGood(string dir, string? runningPack)
    {
        if (runningPack == null) return;
        var s = Load(dir);
        if (s.Current == runningPack && s.Trial != 0) { s.Trial = 0; Save(dir, s); }
    }

    /// <summary>The pack failed before its window: never run it again (the exe's own copy takes over).</summary>
    public static void MarkBad(string dir, string version)
    {
        var s = Load(dir);
        if (!s.Bad.Contains(version)) s.Bad.Add(version);
        if (s.Current == version) { s.Current = null; s.Trial = 0; }
        Save(dir, s);
    }
}

/// <summary>What the shell told the app (AppContext data). All null when the app runs without the shell (tests, dotnet run).</summary>
internal static class ShellInfo
{
    public static Version? ShellVersion => AppContext.GetData("CDMP_SHELL_VERSION") is string s && Version.TryParse(s, out var v) ? v : null;
    public static int ShellApi => AppContext.GetData("CDMP_SHELL_API") is string s && int.TryParse(s, out var n) ? n : 0;
    public static string? RunningPack => AppContext.GetData("CDMP_PACK_VERSION") as string;
}
