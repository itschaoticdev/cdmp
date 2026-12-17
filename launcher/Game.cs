// Crimson Desert Multiplayer launcher. SPDX-License-Identifier: GPL-3.0-only
using System.Diagnostics;
using System.Security.Cryptography;
using System.Text.RegularExpressions;
using Microsoft.Win32;

namespace Cdmp.Launcher;

/// <summary>Finds Crimson Desert and installs or removes the mod in its bin64 folder.</summary>
internal static class Game
{
    public const string SteamAppId = "3321460";
    public const string Exe = "CrimsonDesert.exe";

    /// <summary>The bin64 folder of the Steam install, or null.</summary>
    public static string? Find()
    {
        foreach (var lib in SteamLibraries())
        {
            var manifest = Path.Combine(lib, "steamapps", $"appmanifest_{SteamAppId}.acf");
            if (!File.Exists(manifest)) continue;
            var m = Regex.Match(File.ReadAllText(manifest), "\"installdir\"\\s+\"([^\"]+)\"");
            if (!m.Success) continue;
            var dir = Path.Combine(lib, "steamapps", "common", m.Groups[1].Value);
            var bin = BinFolder(dir);
            if (bin != null) return bin;
        }
        return null;
    }

    /// <summary>The folder with CrimsonDesert.exe, given it or the game's root folder.</summary>
    public static string? BinFolder(string dir)
    {
        if (File.Exists(Path.Combine(dir, Exe))) return dir;
        var bin = Path.Combine(dir, "bin64");
        return File.Exists(Path.Combine(bin, Exe)) ? bin : null;
    }

    private static IEnumerable<string> SteamLibraries()
    {
        var steam = Registry.GetValue(@"HKEY_CURRENT_USER\Software\Valve\Steam", "SteamPath", null) as string
                    ?? Registry.GetValue(@"HKEY_LOCAL_MACHINE\SOFTWARE\WOW6432Node\Valve\Steam", "InstallPath", null) as string;
        if (steam == null) yield break;
        steam = steam.Replace('/', '\\');
        yield return steam;
        var vdf = Path.Combine(steam, "steamapps", "libraryfolders.vdf");
        if (!File.Exists(vdf)) yield break;
        foreach (Match m in Regex.Matches(File.ReadAllText(vdf), "\"path\"\\s+\"([^\"]+)\""))
            yield return m.Groups[1].Value.Replace(@"\\", @"\");
    }

    // The only game build the mod's offsets are for: kPeTimestamp in src/mod/game/offsets.h
    // (launcher.tests checks the two agree). Any other build and the mod switches its game
    // readers off, so co-op silently does nothing - better to say so before launching.
    public const uint SupportedPeTimestamp = 0x6B2386B5;
    public const string SupportedBuild = "1.0.0.4090";
    public const string BuildProblemPrefix = "This Crimson Desert is ";

    /// <summary>The PE header TimeDateStamp of the exe, or null if it isn't a readable PE file.</summary>
    public static uint? PeTimestamp(string exe)
    {
        try
        {
            using var r = new BinaryReader(File.OpenRead(exe));
            if (r.BaseStream.Length < 0x40 || r.ReadUInt16() != 0x5A4D) return null; // "MZ"
            r.BaseStream.Position = 0x3C;
            long nt = r.ReadUInt32();
            if (nt + 12 > r.BaseStream.Length) return null;
            r.BaseStream.Position = nt;
            if (r.ReadUInt32() != 0x00004550) return null; // "PE\0\0"
            r.BaseStream.Position = nt + 8;
            return r.ReadUInt32();
        }
        catch (IOException) { return null; }
        catch (UnauthorizedAccessException) { return null; }
    }

    /// <summary>Null when the game in bin is the build the mod supports, else what to tell the player.
    /// <paramref name="listed"/>: game builds the signed update list carries a mod for (a game
    /// patch ported after this launcher was built), so a patch doesn't need a new launcher.</summary>
    public static string? BuildProblem(string bin, Func<uint, bool>? listed = null)
    {
        var exe = Path.Combine(bin, Exe);
        var ts = PeTimestamp(exe);
        if (ts == SupportedPeTimestamp) return null;
        if (ts is { } listedTs && listed != null && listed(listedTs)) return null;
        // A patch can keep the file version and still move every offset, so the stamp is always shown.
        var ver = FileVersionInfo.GetVersionInfo(exe).FileVersion?.Trim();
        var stamp = ts is { } t ? $"build stamp 0x{t:X8}" : "unreadable exe";
        var which = string.IsNullOrEmpty(ver) ? $"an unknown version ({stamp})" : $"version {ver} ({stamp})";
        return $"{BuildProblemPrefix}{which}. This mod only works with {SupportedBuild} so far, " +
               "so co-op would stay off in game. Watch the mod page for an update.";
    }

    public static bool Running() => Process.GetProcessesByName("CrimsonDesert").Length > 0;

    public static void Launch() =>
        Process.Start(new ProcessStartInfo($"steam://rungameid/{SteamAppId}") { UseShellExecute = true });
}

internal enum ModState { NotInstalled, Installed, Outdated, ForeignLoader, Off }

/// <summary>
/// The files the launcher carries and puts in bin64. Since 12-17 (mod 0.5.116, launcher 0.7.1): cdmp.asi is the small
/// code-signed loader (src/loader, signed once) and the mod is cdmp-core.dll, which ends in our own signature
/// (update key) that the loader checks before loading it. Before that cdmp.asi was the mod itself ("old layout");
/// Install moves such a folder to the new layout. Plus Ultimate ASI Loader as winmm.dll.
/// </summary>
internal static class Mod
{
    internal const string AsiName = "cdmp.asi";
    internal const string CoreName = "cdmp-core.dll";
    // The game imports WINMM.dll, so Ultimate ASI Loader goes in as winmm.dll.
    private const string LoaderName = "winmm.dll";
    private const string CorePayload = "payload.cdmp-core.dll", SignedLoaderPayload = "payload.cdmp-loader.asi";

    public static byte[] Payload(string name)
    {
        using var s = typeof(Mod).Assembly.GetManifestResourceStream(name)
                      ?? throw new InvalidOperationException($"missing resource {name}");
        using var m = new MemoryStream();
        s.CopyTo(m);
        return m.ToArray();
    }

    public static string Template(bool host) =>
        System.Text.Encoding.UTF8.GetString(Payload(host ? "template.host.ini" : "template.guest.ini"));

    /// <summary>
    /// The version in a mod file's version resource (VS_FIXEDFILEINFO, cmake/cdmp_version.rc.in), or null for
    /// builds before 0.4.6, which have none (they count as older than any versioned build).
    /// </summary>
    public static Version? AsiVersion(byte[] asi)
    {
        // VS_FIXEDFILEINFO: dwSignature 0xFEEF04BD, dwStrucVersion, dwFileVersionMS, dwFileVersionLS.
        ReadOnlySpan<byte> sig = [0xBD, 0x04, 0xEF, 0xFE];
        int at = asi.AsSpan().LastIndexOf(sig);
        if (at < 0 || at + 16 > asi.Length) return null;
        uint ms = BitConverter.ToUInt32(asi, at + 8), ls = BitConverter.ToUInt32(asi, at + 12);
        return new Version((int)(ms >> 16), (int)(ms & 0xFFFF), (int)(ls >> 16));
    }

    private static readonly byte[] CoreMagic = "CDMPSIG1"u8.ToArray();
    private const int CoreTrailer = 64 + 8;

    /// <summary>Tests only: the key VerifyCore checks instead of the update key.</summary>
    internal static byte[]? TestCoreKey;

    /// <summary>The mod file ends in our signature over everything before it (what the signed loader checks).</summary>
    public static bool VerifyCore(byte[] data, byte[]? publicKey = null)
    {
        publicKey ??= TestCoreKey;
        if (data.Length <= CoreTrailer || !data.AsSpan(data.Length - 8).SequenceEqual(CoreMagic)) return false;
        var body = data[..^CoreTrailer];
        var sig = Convert.ToBase64String(data, data.Length - CoreTrailer, 64);
        return Updater.Verify(body, sig, publicKey ?? UpdateKey.PublicKey);
    }

    /// <summary>The signed loader (its ProductName "CDMP loader", UTF-16 in the version resource), not a mod build.</summary>
    public static bool IsSignedLoader(byte[] data) =>
        data.AsSpan().IndexOf(System.Text.Encoding.Unicode.GetBytes("CDMP loader")) >= 0
        && data.AsSpan().IndexOf("Crimson Desert Multiplayer"u8) < 0;

    private static byte[]? ReadOrNull(string path)
    {
        try { return File.Exists(path) ? File.ReadAllBytes(path) : null; }
        catch (IOException) { return null; }
        catch (UnauthorizedAccessException) { return null; }
    }

    /// <summary>cdmp.asi is our signed loader (the new layout).</summary>
    public static bool HasSignedLoader(string bin) => ReadOrNull(Path.Combine(bin, AsiName)) is { } d && IsSignedLoader(d);

    /// <summary>The file holding the mod: cdmp-core.dll under the signed loader, else cdmp.asi (old layout).</summary>
    public static string ModFile(string bin) => Path.Combine(bin, HasSignedLoader(bin) ? CoreName : AsiName);

    public static Version? InstalledVersion(string bin) => ReadOrNull(ModFile(bin)) is { } d ? AsiVersion(d) : null;

    public static Version? EmbeddedVersion() => AsiVersion(Payload(CorePayload));
    public static Version? EmbeddedLoaderVersion() => AsiVersion(Payload(SignedLoaderPayload));

    public const string DuplicateSuffix = ".duplicate-off";

    /// <summary>
    /// machiats 12-09: an old CDMP 0.4.3 saved as "cdmp.ini.asi" loaded next to cdmp.asi. Two copies in one game:
    /// the old one took the relay room and the other player joined it (no character, an hour of restarts). Any
    /// other *.asi in the game folder that is a CDMP build is renamed to "*.duplicate-off" (the loader only loads
    /// *.asi). Returns the names switched off. Never throws.
    /// </summary>
    public static List<string> SwitchOffDuplicates(string bin)
    {
        var done = new List<string>();
        try
        {
            foreach (var asi in Directory.EnumerateFiles(bin, "*.asi").ToList())
            {
                var name = Path.GetFileName(asi);
                if (name.Equals(AsiName, StringComparison.OrdinalIgnoreCase) || !IsCdmpFile(asi)) continue;
                try
                {
                    File.Move(asi, asi + DuplicateSuffix, overwrite: true);
                    done.Add(name);
                }
                catch (IOException) { }
                catch (UnauthorizedAccessException) { }
            }
        }
        catch (IOException) { }
        catch (UnauthorizedAccessException) { }
        return done;
    }

    /// <summary>Every CDMP build since 0.3 carries this banner text.</summary>
    public static bool IsCdmpFile(string path)
    {
        try
        {
            var info = new FileInfo(path);
            if (!info.Exists || info.Length > 64L << 20) return false;
            ReadOnlySpan<byte> marker = "Crimson Desert Multiplayer"u8;
            return File.ReadAllBytes(path).AsSpan().IndexOf(marker) >= 0;
        }
        catch (IOException) { return false; }
        catch (UnauthorizedAccessException) { return false; }
    }

    public static ModState State(string bin)
    {
        var loader = Path.Combine(bin, LoaderName);
        if (File.Exists(loader) && !IsOurLoader(loader)) return ModState.ForeignLoader;
        var asi = Path.Combine(bin, AsiName);
        // Switched off (vanilla): the loader only loads *.asi, so cdmp.asi.off sits there unused, settings kept.
        if (!File.Exists(asi) && File.Exists(asi + OffSuffix)) return ModState.Off;
        if (!File.Exists(asi) || !File.Exists(loader)) return ModState.NotInstalled;
        // Old layout (cdmp.asi is the mod): Start moves it to the signed loader.
        if (!HasSignedLoader(bin)) return ModState.Outdated;
        var core = ReadOrNull(Path.Combine(bin, CoreName));
        if (core == null || !VerifyCore(core)) return ModState.Outdated;  // Start repairs it
        if (IsNewer(EmbeddedLoaderVersion(), AsiVersion(File.ReadAllBytes(asi)))) return ModState.Outdated;
        if (core.AsSpan().SequenceEqual(Payload(CorePayload))) return ModState.Installed;
        // A newer mod than ours (the auto-update put it there) is installed, not outdated: never replaced by ours.
        return IsNewer(AsiVersion(core), EmbeddedVersion()) ? ModState.Installed : ModState.Outdated;
    }

    public const string OffSuffix = ".off";

    public static bool IsOurLoader(string path) => SameBytes(path, Payload("payload.winmm.dll"));

    /// <summary>
    /// Vanilla mode: renames cdmp.asi to cdmp.asi.off, so the game starts without co-op. The loader, cdmp.ini and the
    /// logs stay; TurnOn puts it back. Without the mod there are no co-op hooks at all (nothing for a patch to break).
    /// </summary>
    public static void TurnOff(string bin)
    {
        if (Game.Running()) throw new InvalidOperationException("Close Crimson Desert first (its files are locked while it runs).");
        var asi = Path.Combine(bin, AsiName);
        if (!File.Exists(asi)) return;
        var off = asi + OffSuffix;
        if (File.Exists(off)) File.Delete(off);
        File.Move(asi, off);
    }

    public static void TurnOn(string bin)
    {
        if (Game.Running()) throw new InvalidOperationException("Close Crimson Desert first (its files are locked while it runs).");
        var asi = Path.Combine(bin, AsiName);
        var off = asi + OffSuffix;
        if (!File.Exists(off)) return;
        if (File.Exists(asi)) { File.Delete(off); return; }  // a newer cdmp.asi came meanwhile: keep it
        File.Move(off, asi);
    }

    /// <summary>a > b, where null (no version resource) is older than anything versioned.</summary>
    public static bool IsNewer(Version? a, Version? b) => a != null && (b == null || a > b);

    /// <summary>
    /// Installs the signed loader as cdmp.asi and the mod as cdmp-core.dll: `core` (a verified download) or the
    /// carried one, never over a newer installed mod, and only a mod carrying our signature (the loader refuses
    /// anything else). An old-layout folder is moved over, keeping its mod if that is newer and signed.
    /// Returns whether cdmp-core.dll was written.
    /// </summary>
    public static bool Install(string bin, byte[]? core = null)
    {
        if (Game.Running()) throw new InvalidOperationException("Close Crimson Desert first (its files are locked while it runs).");
        if (State(bin) == ModState.ForeignLoader)
            throw new InvalidOperationException("Another mod's winmm.dll is in the game folder. Remove it first, or install the mod by hand.");
        var ours = Payload(CorePayload);
        if (core == null || !VerifyCore(core)) core = ours;
        var asiPath = Path.Combine(bin, AsiName);
        var corePath = Path.Combine(bin, CoreName);
        var asi = ReadOrNull(asiPath);
        // Old layout: cdmp.asi is the mod. Keep it if it is newer than what we have and signed.
        if (asi != null && !IsSignedLoader(asi) && IsNewer(AsiVersion(asi), AsiVersion(core)) && VerifyCore(asi)) core = asi;
        var have = ReadOrNull(corePath);
        bool write = have == null || !VerifyCore(have) || !IsNewer(AsiVersion(have), AsiVersion(core));
        if (write && have != null && have.AsSpan().SequenceEqual(core)) write = false;
        // The mod first: the loader never sees a folder without its core.
        if (write) WriteReplace(corePath, core);
        var signedLoader = Payload(SignedLoaderPayload);
        if (asi == null || !IsSignedLoader(asi) || IsNewer(AsiVersion(signedLoader), AsiVersion(asi)))
            WriteReplace(asiPath, signedLoader);
        if (File.Exists(asiPath + OffSuffix)) File.Delete(asiPath + OffSuffix);  // installed = on
        var loader = Path.Combine(bin, LoaderName);
        if (!File.Exists(loader)) File.WriteAllBytes(loader, Payload("payload.winmm.dll"));
        return write;
    }

    private static void WriteReplace(string path, byte[] data)
    {
        var tmp = path + ".new";
        File.WriteAllBytes(tmp, data);
        File.Move(tmp, path, overwrite: true);
    }

    /// <summary>Removes what we installed. cdmp.ini and the logs stay.</summary>
    public static void Remove(string bin)
    {
        if (Game.Running()) throw new InvalidOperationException("Close Crimson Desert first (its files are locked while it runs).");
        foreach (var name in new[] { AsiName, CoreName })
        {
            var path = Path.Combine(bin, name);
            if (File.Exists(path)) File.Delete(path);
            // What the mod's own auto-update may have left (src/mod/updater.cpp).
            foreach (var leftover in new[] { path + ".new", path + ".old", path + OffSuffix })
                if (File.Exists(leftover)) File.Delete(leftover);
        }
        var loader = Path.Combine(bin, LoaderName);
        // Only our loader: never someone else's winmm.dll.
        if (File.Exists(loader) && IsOurLoader(loader)) File.Delete(loader);
    }

    private static bool SameBytes(string path, byte[] data)
    {
        var info = new FileInfo(path);
        if (info.Length != data.Length) return false;
        return SHA256.HashData(File.ReadAllBytes(path)).AsSpan().SequenceEqual(SHA256.HashData(data));
    }
}
