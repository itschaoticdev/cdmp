// Checks for the launcher's logic. No framework: each failure prints and the exit code is non-zero.
using Cdmp.Launcher;

if (args.Length is 2 or 3 && args[0] == "--shot")
{
    // Renders the window off-screen to a PNG (looking at the layout without opening it on a shared desktop).
    ApplicationConfiguration.Initialize();
    using var f = new MainForm { StartPosition = FormStartPosition.Manual, Location = new Point(-4000, -4000), ShowInTaskbar = false };
    f.Show();
    // --shot file.png warn|info: with a sample notice banner, to look at its colours.
    if (args.Length == 3) f.ShowNotice(new UpdateNotice(args[2] == "warn", "Game patch 1.0.0.4000 is out. Co-op is off on it until the mod catches up, usually a day or two."));
    Application.DoEvents();
    // DrawToBitmap draws the whole window, title bar included: size the picture to match.
    using var bmp = new Bitmap(f.Width, f.Height);
    f.DrawToBitmap(bmp, new Rectangle(Point.Empty, f.Size));
    bmp.Save(args[1]);
    return 0;
}

if (args.Length == 2 && args[0] == "--shot-coop")
{
    // The Co-op settings window, off-screen to a PNG.
    ApplicationConfiguration.Initialize();
    using var cf = new CoopSettingsForm(new Settings()) { StartPosition = FormStartPosition.Manual, Location = new Point(-4000, -4000), ShowInTaskbar = false };
    cf.Show();
    Application.DoEvents();
    using var cb = new Bitmap(cf.Width, cf.Height);
    cf.DrawToBitmap(cb, new Rectangle(Point.Empty, cf.Size));
    cb.Save(args[1]);
    return 0;
}

if (args.Length == 1 && args[0] == "--live-manifest")
{
    // Fetches the real signed manifest and checks it with the real public key (network; not part of the normal run).
    var lm = Updater.FetchManifestAsync().GetAwaiter().GetResult();
    Console.WriteLine(lm == null ? "live manifest: NOT verified" : $"live manifest: verified, {lm.Mods.Count} mod line(s), launcher {lm.Launcher?.Version.ToString() ?? "none"}");
    return lm == null ? 1 : 0;
}

if (args.Length == 1 && args[0] == "--relay-ping")
{
    // Pings the real relay (network; not part of the normal run). A guest Join for a random room: the relay keeps no state.
    var rp = RelayPing.MeasureAsync(Settings.DefaultRelay).GetAwaiter().GetResult();
    Console.WriteLine(rp is { } n ? $"relay {Settings.DefaultRelay}: {n} ms" : $"relay {Settings.DefaultRelay}: no answer");
    return rp == null ? 1 : 0;
}

int failures = 0;
void Check(bool ok, string what)
{
    if (ok) return;
    Console.WriteLine($"FAIL {what}");
    failures++;
}

// Room codes: the mod's format and the mod's typing rules (tests/relay_tests.inc).
var a = RoomCode.New();
var b = RoomCode.New();
Check(a.Length == 16 && a != b, "new codes are 16 chars and differ");
Check(a.All(c => "0123456789ABCDEFGHJKMNPQRSTVWXYZ".Contains(c)), "new code uses the Crockford alphabet");
Check(RoomCode.Format("01ABCDEFGHJKMNPQ") == "01AB-CDEF-GHJK-MNPQ", "format");
Check(RoomCode.Normalize("o1ab cdef-ghjk mnpq") == "01ABCDEFGHJKMNPQ", "normalize like the mod");
Check(RoomCode.Normalize("0IAB-CDEF-GHJK-MNPL") == "01ABCDEFGHJKMNP1", "I/L are 1");
Check(RoomCode.Normalize("ABCD-EFGH-JKMN") == null, "too short");
Check(RoomCode.Normalize("ABCD-EFGH-JKMN-PQRU") == null, "U is not a digit");
Check(RoomCode.Normalize(RoomCode.Format(a)) == a, "round trip");

// Ini edits keep comments and touch only the key in its section.
const string sample = "; top\r\n[net]\r\n; transport comment\r\ntransport=steam\r\nrole=host\r\n\r\n[steam]\r\npeer_steamid=\r\n";
var edited = Ini.Set(sample, "net", "transport", "relay");
Check(edited.Contains("transport=relay") && !edited.Contains("transport=steam") && edited.Contains("; transport comment"), "set existing key");
var added = Ini.Set(sample, "net", "send_rate_hz", "20");
Check(added.IndexOf("send_rate_hz=20") < added.IndexOf("[steam]"), "new key stays in its section");
var newSection = Ini.Set(sample, "relay", "room", "X");
Check(newSection.TrimEnd().EndsWith("[relay]\r\nroom=X"), "new section at the end");
Check(Ini.Set("[a]\r\n;x=1\r\n", "a", "x", "2").Contains("x=2") && Ini.Set("[a]\r\n;x=1\r\n", "a", "x", "2").Contains(";x=1"), "commented key is not edited");
Check(Ini.CleanName("Bad=Name;\nwith\ttabs and a very long tail that goes on") == "BadNamewithtabs and a ve", "name cleaned and cut to 24");
Check(Ini.CleanName("   ") == "Player", "empty name");

// The full ini from the real templates.
var host = Ini.Build(true, "Kody", "1.2.3.4:37020", "01ABCDEFGHJKMNPQ");
var guest = Ini.Build(false, "Friend", "1.2.3.4:37020", "01ABCDEFGHJKMNPQ");
foreach (var (ini, role) in new[] { (host, "host"), (guest, "guest") })
{
    Check(ini.Contains("transport=relay") && !ini.Contains("transport=steam"), $"{role}: relay transport");
    Check(ini.Contains($"role={role}"), $"{role}: role");
    Check(ini.Contains("[relay]") && ini.Contains("server=1.2.3.4:37020") && ini.Contains("room=01AB-CDEF-GHJK-MNPQ"), $"{role}: relay section");
    Check(ini.Contains("[coop]") && ini.Contains("enabled=1"), $"{role}: template kept");
}
Check(host.Contains("player_name=Kody") && host.Contains("enemy_relay=1"), "host template");
Check(guest.Contains("player_name=Friend") && guest.Contains("enemy_relay=0") && guest.Contains("time_sync=2"), "guest template");
Check(host.Contains("[report]") && host.Contains("live_log=1") && !host.Contains("live_log=0"), "live log on by default");
var live = Ini.Build(false, "Friend", "1.2.3.4:37020", "01ABCDEFGHJKMNPQ", liveLog: true);
Check(live.Contains("live_log=1") && !live.Contains("live_log=0"), "live log on when chosen");
var off = Ini.Build(false, "Friend", "1.2.3.4:37020", "01ABCDEFGHJKMNPQ", liveLog: false);
Check(off.Contains("live_log=0") && !off.Contains("live_log=1"), "live log off when turned off");
Check(new Settings().LiveLog, "live log setting defaults on");

// Public rooms: off unless the host asks; a guest never lists anything.
Check(host.Contains("public=0") && !host.Contains("public=1"), "public room off by default");
var pubIni = Ini.Build(true, "Kody", "1.2.3.4:37020", "01ABCDEFGHJKMNPQ", publicRoom: true, publicName: " Kody's=room;\n ");
Check(pubIni.Contains("public=1") && pubIni.Contains("public_name=Kody'sroom"), "public room listed, name cleaned for the ini");
var guestPub = Ini.Build(false, "Friend", "1.2.3.4:37020", "01ABCDEFGHJKMNPQ", publicRoom: true, publicName: "x");
Check(guestPub.Contains("public=0") && !guestPub.Contains("public_name=x"), "a guest never lists a room");
Check(!new Settings().PublicRoom, "public room setting defaults off");

// The "Servers" list: only well-formed rooms are shown.
var roomsJson = """
{"ok": true, "ttl": 90, "rooms": [
 {"code": "01AB-CDEF-GHJK-MNPQ", "name": "Kody\u0007's room", "players": 1, "max": 2, "build": "6B07E5E9", "version": "0.4.7", "age": 30},
 {"code": "o1ab cdef ghjk mnpl", "name": "", "players": 2, "max": 2, "build": "6b07e5e9", "version": "0.5.0", "age": 5},
 {"code": "not a code", "name": "bad code", "players": 1, "max": 2, "build": "6B07E5E9", "version": "0.4.7"},
 {"code": "01AB-CDEF-GHJK-MNPQ", "name": "too many", "players": 3, "max": 2, "build": "6B07E5E9", "version": "0.4.7"},
 {"code": "01AB-CDEF-GHJK-MNPQ", "name": "max 9", "players": 1, "max": 9, "build": "6B07E5E9", "version": "0.4.7"},
 {"code": "01AB-CDEF-GHJK-MNPQ", "name": "bad build", "players": 1, "max": 2, "build": "XYZ", "version": "0.4.7"},
 {"code": "01AB-CDEF-GHJK-MNPQ", "name": "bad version", "players": 1, "max": 2, "build": "6B07E5E9", "version": "1;rm"},
 {"code": "01AB-CDEF-GHJK-MNPQ", "name": "players as text", "players": "1", "max": 2, "build": "6B07E5E9", "version": "0.4.7"},
 "not an object"
]}
""";
var parsed = Rooms.Parse(roomsJson);
Check(parsed.Count == 2, "rooms: malformed entries skipped");
Check(parsed.Count == 2 && parsed[0].Code == "01ABCDEFGHJKMNPQ" && parsed[0].Name == "Kody's room" && parsed[0].Build == 0x6B07E5E9
      && parsed[0].Players == 1 && parsed[0].Max == 2 && !parsed[0].Full, "rooms: first room read and cleaned");
Check(parsed.Count == 2 && parsed[1].Code == "01ABCDEFGHJKMNP1" && parsed[1].Name == "CDMP room" && parsed[1].Full, "rooms: code typed like the mod, empty name, full");
Check(Rooms.Parse("garbage").Count == 0 && Rooms.Parse("[]").Count == 0 && Rooms.Parse("{\"rooms\": 5}").Count == 0, "rooms: garbage gives none");
Check(Rooms.CleanName(new string('n', 50)).Length == 32, "rooms: names cut to 32");
var fetched = Rooms.FetchAsync(new HttpClient(new FakeHandler(200, roomsJson)), "http://x/api/rooms").GetAwaiter().GetResult();
Check(fetched.Count == 2, "rooms: fetched through HTTP");
bool roomsThrew = false;
try { Rooms.FetchAsync(new HttpClient(new FakeHandler(429, "{}")), "http://x/api/rooms").GetAwaiter().GetResult(); }
catch (InvalidOperationException) { roomsThrew = true; }
Check(roomsThrew, "rooms: an error answer is reported, not shown as an empty list");

// Install / remove in a stand-in game folder.
var dir = Path.Combine(Path.GetTempPath(), "cdmp_launcher_test_" + Guid.NewGuid().ToString("N"));
Directory.CreateDirectory(Path.Combine(dir, "bin64"));
File.WriteAllText(Path.Combine(dir, "bin64", Game.Exe), "stand-in");
var bin = Game.BinFolder(dir)!;
Check(bin.EndsWith("bin64"), "bin64 found from the game root");
Check(Mod.State(bin) == ModState.NotInstalled, "starts not installed");
Mod.Install(bin);
Check(Mod.State(bin) == ModState.Installed, "installed");
var coreBytes = Mod.Payload("payload.cdmp-core.dll");
var signedLoaderBytes = Mod.Payload("payload.cdmp-loader.asi");
Check(File.ReadAllBytes(Path.Combine(bin, "cdmp.asi")).SequenceEqual(signedLoaderBytes), "cdmp.asi is the signed loader");
Check(File.ReadAllBytes(Path.Combine(bin, "cdmp-core.dll")).SequenceEqual(coreBytes), "cdmp-core.dll is the carried mod");
Check(Mod.VerifyCore(coreBytes), "the carried mod carries our signature (the loader would load it)");
Check(Mod.IsSignedLoader(signedLoaderBytes) && !Mod.IsSignedLoader(coreBytes), "loader and mod told apart");
Check(Mod.EmbeddedLoaderVersion() is { Major: >= 1 } && Mod.EmbeddedVersion() is { Major: 0 }, "loader 1.x, mod 0.x");
Check(Mod.HasSignedLoader(bin) && Mod.ModFile(bin).EndsWith("cdmp-core.dll") && Mod.InstalledVersion(bin) == Mod.EmbeddedVersion(),
      "the installed version is the mod's, not the loader's");
// Old layout (cdmp.asi = the mod, before 0.5.116): outdated, Install moves it to loader + core.
File.Delete(Path.Combine(bin, "cdmp-core.dll"));
File.WriteAllText(Path.Combine(bin, "cdmp.asi"), "old build");
Check(Mod.State(bin) == ModState.Outdated, "old layout is outdated");
Mod.Install(bin);
Check(Mod.State(bin) == ModState.Installed && Mod.HasSignedLoader(bin)
      && File.ReadAllBytes(Path.Combine(bin, "cdmp-core.dll")).SequenceEqual(coreBytes), "old layout moved to loader + core");
// A changed core: the loader would refuse it, so it is outdated and Start puts the signed one back.
var tampered = (byte[])coreBytes.Clone();
tampered[1000] ^= 1;
File.WriteAllBytes(Path.Combine(bin, "cdmp-core.dll"), tampered);
Check(!Mod.VerifyCore(tampered) && Mod.State(bin) == ModState.Outdated, "changed core is outdated");
Mod.Install(bin);
Check(File.ReadAllBytes(Path.Combine(bin, "cdmp-core.dll")).SequenceEqual(coreBytes), "changed core repaired");
// An unsigned download is never installed as the core.
Mod.Install(bin, System.Text.Encoding.ASCII.GetBytes("unsigned mod"));
Check(File.ReadAllBytes(Path.Combine(bin, "cdmp-core.dll")).SequenceEqual(coreBytes), "unsigned mod refused, carried one kept");
// Missing core under the loader: outdated (Start repairs).
File.Delete(Path.Combine(bin, "cdmp-core.dll"));
Check(Mod.State(bin) == ModState.Outdated, "missing core is outdated");
Mod.Install(bin);
Check(Mod.State(bin) == ModState.Installed, "missing core repaired");
Mod.TurnOff(bin);
Check(Mod.State(bin) == ModState.Off && File.Exists(Path.Combine(bin, "cdmp-core.dll")), "turn off renames the loader only");
Mod.TurnOn(bin);
Check(Mod.State(bin) == ModState.Installed, "turn on");
// VerifyCore with a throwaway key: body + r||s + CDMPSIG1.
using (var k = System.Security.Cryptography.ECDsa.Create(System.Security.Cryptography.ECCurve.NamedCurves.nistP256))
{
    var p = k.ExportParameters(false);
    var pub = p.Q.X!.Concat(p.Q.Y!).ToArray();
    var body = System.Text.Encoding.ASCII.GetBytes("MZ some core body");
    var sig = k.SignData(body, System.Security.Cryptography.HashAlgorithmName.SHA256,
                         System.Security.Cryptography.DSASignatureFormat.IeeeP1363FixedFieldConcatenation);
    var signedCore = body.Concat(sig).Concat("CDMPSIG1"u8.ToArray()).ToArray();
    Check(Mod.VerifyCore(signedCore, pub), "core signature verifies");
    Check(!Mod.VerifyCore(signedCore), "core signed by another key refused");
    var bad = (byte[])signedCore.Clone(); bad[3] ^= 1;
    Check(!Mod.VerifyCore(bad, pub) && !Mod.VerifyCore(body, pub), "changed or unsigned core refused");
}
File.WriteAllText(Path.Combine(bin, "cdmp.ini"), "keep me");
Mod.Remove(bin);
Check(!File.Exists(Path.Combine(bin, "cdmp.asi")) && !File.Exists(Path.Combine(bin, "cdmp-core.dll"))
      && !File.Exists(Path.Combine(bin, "winmm.dll")), "removed");
Check(File.ReadAllText(Path.Combine(bin, "cdmp.ini")) == "keep me", "ini kept on remove");
// Someone else's winmm.dll: never overwritten or deleted.
File.WriteAllText(Path.Combine(bin, "winmm.dll"), "another mod");
Check(Mod.State(bin) == ModState.ForeignLoader, "foreign loader detected");
bool threw = false;
try { Mod.Install(bin); } catch (InvalidOperationException) { threw = true; }
Check(threw && File.ReadAllText(Path.Combine(bin, "winmm.dll")) == "another mod", "foreign loader left alone on install");
Mod.Remove(bin);
Check(File.ReadAllText(Path.Combine(bin, "winmm.dll")) == "another mod", "foreign loader left alone on remove");
Directory.Delete(dir, true);

// Code signing is optional (AV/SmartScreen reputation only): updates are trusted through the
// ECDSA-signed update list, never the certificate. Say whether the embedded asi is signed; don't fail.
var payloadPath = Path.Combine(Path.GetTempPath(), "cdmp_payload_check.asi");
File.WriteAllBytes(payloadPath, Mod.Payload("payload.cdmp-loader.asi"));
try
{
    var signed = System.Security.Cryptography.X509Certificates.X509Certificate.CreateFromSignedFile(payloadPath);
    Console.WriteLine($"note: embedded loader is code-signed ({signed.Subject})");
}
catch (System.Security.Cryptography.CryptographicException) { Console.WriteLine("note: embedded loader is NOT code-signed (test build)"); }
File.Delete(payloadPath);

// Game build check: reads the PE TimeDateStamp of CrimsonDesert.exe.
static byte[] FakePe(uint timestamp)
{
    var b = new byte[0x200];
    b[0] = (byte)'M'; b[1] = (byte)'Z';
    BitConverter.GetBytes(0x80u).CopyTo(b, 0x3C);
    b[0x80] = (byte)'P'; b[0x81] = (byte)'E';
    BitConverter.GetBytes(timestamp).CopyTo(b, 0x88);
    return b;
}
var gdir = Path.Combine(Path.GetTempPath(), "cdmp_build_test_" + Guid.NewGuid().ToString("N"));
Directory.CreateDirectory(gdir);
var gexe = Path.Combine(gdir, Game.Exe);
File.WriteAllBytes(gexe, FakePe(Game.SupportedPeTimestamp));
Check(Game.PeTimestamp(gexe) == Game.SupportedPeTimestamp, "reads the PE timestamp");
Check(Game.BuildProblem(gdir) == null, "supported build has no problem");
File.WriteAllBytes(gexe, FakePe(0x6B000000));
var problem = Game.BuildProblem(gdir);
Check(problem != null && problem.StartsWith(Game.BuildProblemPrefix) && problem.Contains("0x6B000000") && problem.Contains(Game.SupportedBuild),
      "other build is reported with its stamp and the supported version");
Check(Game.BuildProblem(gdir, pe => pe == 0x6B000000) == null, "a build the update list carries a mod for has no problem");
Check(Game.BuildProblem(gdir, pe => pe == 0x6B000001) != null, "a build the update list does not carry is still a problem");
File.WriteAllText(gexe, "stand-in");
Check(Game.BuildProblem(gdir, _ => true) != null, "an unreadable exe is never taken as listed");
Check(Game.PeTimestamp(gexe) == null && Game.BuildProblem(gdir) != null, "a non-PE exe is not taken as supported");
var truncated = FakePe(Game.SupportedPeTimestamp);
BitConverter.GetBytes(0x7FFFFFF0u).CopyTo(truncated, 0x3C);
File.WriteAllBytes(gexe, truncated);
Check(Game.PeTimestamp(gexe) == null, "e_lfanew past the end is rejected");
Directory.Delete(gdir, true);

// The launcher's supported build must be the one the mod's offsets are for.
string? offsets = null;
for (var d = new DirectoryInfo(AppContext.BaseDirectory); d != null && offsets == null; d = d.Parent)
    if (File.Exists(Path.Combine(d.FullName, "src", "mod", "game", "offsets.h"))) offsets = Path.Combine(d.FullName, "src", "mod", "game", "offsets.h");
if (offsets != null)
    Check(File.ReadAllText(offsets).Contains($"kPeTimestamp = 0x{Game.SupportedPeTimestamp:X8};"), "launcher build matches offsets.h kPeTimestamp");
else
    Check(false, "offsets.h found from " + AppContext.BaseDirectory);

// Send logs: what leaves the PC (Reports.cs, server tools/reports/cdmp_reports.py).
var rdir = Path.Combine(Path.GetTempPath(), "cdmp_reports_test_" + Guid.NewGuid().ToString("N"));
Directory.CreateDirectory(rdir);
Check(Reports.Build(rdir, "me", "", "", "0.6.4") == null, "nothing to send: no logs, no note");
File.WriteAllText(Path.Combine(rdir, "cdmp.log"), "INF Network: your room code is 7K3M-QX9P-2HTV-ZZ01 - give it\nWRN Puppet: x\n");
File.WriteAllText(Path.Combine(rdir, "cdmp.ini"), "[relay]\r\nroom=7K3M-QX9P-2HTV-ZZ01\r\n");
var rbody = Reports.Build(rdir, "me", "nexus: me", "can't see him", "0.6.4");
Check(rbody != null && !rbody.Contains("7K3M") && !rbody.Contains("ZZ01"), "room code never leaves the PC");
{
    using var rj = System.Text.Json.JsonDocument.Parse(rbody!);
    var rr = rj.RootElement;
    Check(rr.GetProperty("files").GetProperty("cdmp.log").GetString()!.Contains("WRN Puppet") && rr.GetProperty("note").GetString() == "can't see him"
          && rr.GetProperty("contact").GetString() == "nexus: me" && rr.GetProperty("version").GetString() == "0.6.4", "log, note and contact sent");
}
{   // only the end of a big log
    var big = new string('a', 900 * 1024) + "THE END";
    File.WriteAllText(Path.Combine(rdir, "cdmp.log"), big);
    var t = Reports.ReadTail(Path.Combine(rdir, "cdmp.log"), 800 * 1024);
    Check(t != null && t.Length <= 800 * 1024 && t.EndsWith("THE END"), "long log: its end is kept");
}
{   // the log stays readable while the game holds it open for writing
    using var held = new FileStream(Path.Combine(rdir, "cdmp.log"), FileMode.Open, FileAccess.ReadWrite, FileShare.ReadWrite);
    Check(Reports.ReadTail(Path.Combine(rdir, "cdmp.log"), 1000) != null, "log read while the game has it open");
}
Check(Reports.Scrub("0x7FFFFFFFFFFFFFFF") == "0x7FFFFFFFFFFFFFFF", "hex values kept");
{
    using var ok = new HttpClient(new FakeHandler(200, "{\"ok\": true, \"id\": 12}"));
    Check(Reports.SendAsync("{}", ok, "http://x/api/report").GetAwaiter().GetResult() == 12, "report number returned");
    using var limited = new HttpClient(new FakeHandler(429, "{\"ok\": false, \"error\": \"too many reports, try again in an hour\"}"));
    string? msg = null;
    try { Reports.SendAsync("{}", limited, "http://x/api/report").GetAwaiter().GetResult(); } catch (InvalidOperationException e) { msg = e.Message; }
    Check(msg != null && msg.Contains("too many"), "server's reason shown to the player");
}
Directory.Delete(rdir, true);

// Auto-update (Updater.cs, server tools/update/publish_update.py).
Check(Updater.ParseVersion("0.4.6") == new Version(0, 4, 6) && Updater.ParseVersion("10.20.300") == new Version(10, 20, 300), "versions parse");
foreach (var bad in new[] { "0.4", "0.4.6.1", "a.b.c", "0.4.-1", "0.4.12345", "", "0..1" })
    Check(Updater.ParseVersion(bad) == null, $"bad version '{bad}' refused");
Check(Mod.IsNewer(new Version(0, 4, 10), new Version(0, 4, 9)) && !Mod.IsNewer(new Version(0, 4, 9), new Version(0, 4, 10)), "versions compare as numbers");
Check(Mod.IsNewer(new Version(0, 0, 1), null) && !Mod.IsNewer(null, new Version(0, 0, 1)) && !Mod.IsNewer(null, null), "no version = oldest");
{
    // 0.6.10 (machiats 12-09): a second, old CDMP in the game folder is switched off, other mods are not.
    var dupDir = Path.Combine(Path.GetTempPath(), "cdmp_dup_test_" + Guid.NewGuid().ToString("N"));
    Directory.CreateDirectory(dupDir);
    File.WriteAllBytes(Path.Combine(dupDir, "cdmp.asi"), System.Text.Encoding.ASCII.GetBytes("xx Crimson Desert Multiplayer xx"));
    File.WriteAllBytes(Path.Combine(dupDir, "cdmp.ini.asi"), System.Text.Encoding.ASCII.GetBytes("MZ .. Crimson Desert Multiplayer 0.4.3"));
    File.WriteAllBytes(Path.Combine(dupDir, "OtherMod.asi"), System.Text.Encoding.ASCII.GetBytes("MZ some other mod"));
    var dupOff = Mod.SwitchOffDuplicates(dupDir);
    Check(dupOff.Count == 1 && dupOff[0] == "cdmp.ini.asi", "the old second CDMP copy is switched off");
    Check(File.Exists(Path.Combine(dupDir, "cdmp.ini.asi" + Mod.DuplicateSuffix)) && !File.Exists(Path.Combine(dupDir, "cdmp.ini.asi")), "renamed to .duplicate-off");
    Check(File.Exists(Path.Combine(dupDir, "cdmp.asi")) && File.Exists(Path.Combine(dupDir, "OtherMod.asi")), "ours and other mods stay");
    Check(Mod.SwitchOffDuplicates(dupDir).Count == 0, "nothing left the second time");
    Directory.Delete(dupDir, true);
}
Check(Updater.Three(new Version(0, 6, 4, 0)) == new Version(0, 6, 4), "assembly version to 3 parts");
{
    // 0.6.11 (laurence 12-09): a download that drops goes on where it stopped (Range) and still checks the hash.
    var payload = new byte[700_000];
    new Random(7).NextBytes(payload);
    var sha = Convert.ToHexStringLower(System.Security.Cryptography.SHA256.HashData(payload));
    var port = new Random().Next(42000, 48000);
    var listener = new System.Net.HttpListener();
    listener.Prefixes.Add($"http://127.0.0.1:{port}/");
    listener.Start();
    int requests = 0, ranged = 0;
    var server = Task.Run(async () =>
    {
        while (listener.IsListening)
        {
            System.Net.HttpListenerContext ctx;
            try { ctx = await listener.GetContextAsync(); } catch { break; }
            requests++;
            long from = 0;
            var range = ctx.Request.Headers["Range"];
            if (range != null && range.StartsWith("bytes=")) { from = long.Parse(range[6..].TrimEnd('-')); ranged++; }
            var rest = payload.Length - from;
            ctx.Response.StatusCode = from > 0 ? 206 : 200;
            ctx.Response.ContentLength64 = rest;
            try
            {
                // The first answer breaks off after 200 KB (a dropped line); later ones send the rest.
                var n = requests == 1 ? 200_000 : (int)rest;
                await ctx.Response.OutputStream.WriteAsync(payload.AsMemory((int)from, n));
                if (requests == 1) ctx.Response.Abort(); else ctx.Response.Close();
            }
            catch { }
        }
    });
    var got = Updater.DownloadAsync(new UpdateEntry(new Version(9, 9, 9), sha, payload.Length, $"http://127.0.0.1:{port}/f.exe"), launcher: true)
        .GetAwaiter().GetResult();
    Check(got.AsSpan().SequenceEqual(payload), "a dropped download is finished and matches its hash");
    Check(ranged >= 1, "it went on with a Range request, not from the start");
    listener.Stop();
}
{
    // Signed by our own test key (never the real one).
    using var key = System.Security.Cryptography.ECDsa.Create(System.Security.Cryptography.ECCurve.NamedCurves.nistP256);
    var q = key.ExportParameters(false).Q;
    var pub = q.X!.Concat(q.Y!).ToArray();
    var sha = new string('a', 64);
    var text = $"cdmp-update 1\nmod 0.4.6 6B07E5E9 {sha} 4446208 https://x/update/files/cdmp-0.4.6-6B07E5E9.asi\nfuture kind ignored\nlauncher 0.6.5 {sha} 100 https://x/l.exe\n";
    var data = System.Text.Encoding.ASCII.GetBytes(text);
    var sig = Convert.ToBase64String(key.SignData(data, System.Security.Cryptography.HashAlgorithmName.SHA256,
        System.Security.Cryptography.DSASignatureFormat.IeeeP1363FixedFieldConcatenation));
    Check(Updater.Verify(data, sig, pub), "signature verifies");
    Check(!Updater.Verify(System.Text.Encoding.ASCII.GetBytes(text.Replace("0.4.6", "0.4.7")), sig, pub), "changed manifest fails");
    using var other = System.Security.Cryptography.ECDsa.Create(System.Security.Cryptography.ECCurve.NamedCurves.nistP256);
    var oq = other.ExportParameters(false).Q;
    Check(!Updater.Verify(data, sig, oq.X!.Concat(oq.Y!).ToArray()), "other key fails");
    Check(!Updater.Verify(data, "not base64!", pub) && !Updater.Verify(data, Convert.ToBase64String(new byte[10]), pub), "garbage signature fails");
    var m = UpdateManifest.Parse(data);
    Check(m != null && m.Mods.TryGetValue(0x6B07E5E9, out var me) && me.Version == new Version(0, 4, 6) && me.Size == 4446208
          && me.Sha256 == sha && m.Launcher?.Version == new Version(0, 6, 5), "manifest parsed, unknown kinds ignored");
}
Check(UpdateManifest.Parse(System.Text.Encoding.ASCII.GetBytes("cdmp-update 1\n")) is { Launcher: null } em && em.Mods.Count == 0, "empty manifest");
{
    // Notice and per-build status lines (publish_update.py --notice / --status).
    var sha = new string('a', 64);
    var old = $"cdmp-update 1\nmod 0.4.6 6B07E5E9 {sha} 4446208 https://x/m.asi\nlauncher 0.6.5 {sha} 100 https://x/l.exe\n";
    var withNew = old.Replace("launcher ", "notice warn Game patch 1.0.0.4000 is out: co-op is off until the mod catches up.\n"
        + "status 6B07E5E9 off Broken since the 12-01 patch;  fix coming\nstatus 6AE58024 ok\nlauncher ");
    var mo = UpdateManifest.Parse(System.Text.Encoding.ASCII.GetBytes(old))!;
    var mn = UpdateManifest.Parse(System.Text.Encoding.ASCII.GetBytes(withNew));
    // What older launchers read (they skip unknown kinds) is unchanged by the new lines.
    Check(mn != null && mn.Mods.Count == 1 && mn.Mods[0x6B07E5E9] == mo.Mods[0x6B07E5E9] && mn.Launcher == mo.Launcher, "mod/launcher lines unchanged by notice/status");
    Check(mo.Notice == null && mo.Statuses.Count == 0, "no notice in an old list");
    Check(mn?.Notice is { Warn: true } nt && nt.Text == "Game patch 1.0.0.4000 is out: co-op is off until the mod catches up.", "warn notice, text to end of line");
    Check(mn != null && mn.Statuses.TryGetValue(0x6B07E5E9, out var s1) && s1.Off && s1.Text == "Broken since the 12-01 patch;  fix coming", "off status with its text");
    Check(mn != null && mn.Statuses.TryGetValue(0x6AE58024, out var s2) && !s2.Off && s2.Text == "", "ok status without text");
    Check(UpdateManifest.Parse(System.Text.Encoding.ASCII.GetBytes("cdmp-update 1\nnotice info Hello\r\n"))?.Notice is { Warn: false, Text: "Hello" }, "info notice, CR trimmed");
    // Malformed ones are skipped, never the whole list (updates must keep working).
    foreach (var bad in new[] { "notice loud Hello", "notice warn ", "notice warn " + new string('x', 301), "notice warn tab\there",
                                "status 6b07e5e9 off x", "status 6B07E5E9 broken x", "status 6B07E5 off x", "status 6B07E5E9 off bell\a" })
    {
        var p = UpdateManifest.Parse(System.Text.Encoding.ASCII.GetBytes(old + bad + "\n"));
        Check(p != null && p.Mods.Count == 1 && p.Notice == null && p.Statuses.Count == 0, $"bad line skipped, list kept: {bad[..Math.Min(bad.Length, 30)]}");
    }
    Check(UpdateManifest.Parse(System.Text.Encoding.ASCII.GetBytes(old + "notice info " + new string('x', 300) + "\n"))?.Notice?.Text.Length == 300, "300-char notice kept");
    Check(UpdateManifest.Parse(System.Text.Encoding.UTF8.GetBytes(old + "notice info café\n")) == null, "non-ASCII list still refused");
}
foreach (var bad in new[] { "cdmp-update 2\n", "cdmp-update 1\nmod 0.4.6 6b07e5e9 " + new string('a', 64) + " 1 https://x\n",
                            "cdmp-update 1\nmod 0.4.6 6B07E5E9 " + new string('a', 64) + " 1 http://x\n",
                            "cdmp-update 1\nmod 0.4.6 6B07E5E9 " + new string('A', 64) + " 1 https://x\n",
                            "cdmp-update 1\nlauncher 0.6.5 " + new string('a', 64) + " -5 https://x\n" })
    Check(UpdateManifest.Parse(System.Text.Encoding.ASCII.GetBytes(bad)) == null, $"bad manifest refused: {bad.Replace("\n", " ")}");
{
    // Signed by the Python publisher (tools/update/test_vector.txt, a test key): both sides agree on the format.
    string? vec = null;
    for (var d = new DirectoryInfo(AppContext.BaseDirectory); d != null && vec == null; d = d.Parent)
        if (File.Exists(Path.Combine(d.FullName, "tools", "update", "test_vector.txt"))) vec = Path.Combine(d.FullName, "tools", "update", "test_vector.txt");
    if (vec == null) Check(false, "tools/update/test_vector.txt found");
    else
    {
        var all = File.ReadAllText(vec).Replace("\r\n", "\n");
        int cut = all.IndexOf("---\n", StringComparison.Ordinal);
        var head = all[..cut].Split('\n');
        var body = System.Text.Encoding.ASCII.GetBytes(all[(cut + 4)..]);
        var vpub = Convert.FromHexString(head.First(l => l.StartsWith("pub ")).Substring(4));
        var vsig = head.First(l => l.StartsWith("sig ")).Substring(4);
        Check(Updater.Verify(body, vsig, vpub), "Python-signed manifest verifies in the launcher");
        Check(UpdateManifest.Parse(body)?.Mods.ContainsKey(0x6B07E5E9) == true, "Python-built manifest parses");
    }
}
Check(UpdateKey.PublicKey.Length == 64, "real public key is 64 bytes");
Check(new Settings().AutoUpdate, "auto-update defaults on");
// Co-op settings (0.6.13): the mod's defaults, written into the ini a Start writes; cdmp.user.ini still wins.
{
    var st = new Settings();
    Check(st.Voice && st.VoiceKey == 0x05 && st.PartnerRevive && st.NoMenuPause && st.EnemyHpScale == "1.5" && !st.HorseCopy, "co-op settings: defaults = the mod's");
    var built = CoopSettingsForm.Apply("[coop]" + Environment.NewLine + "save_backup=1" + Environment.NewLine + "", st);
    Check(Ini.Get(built, "voice", "ptt_key") == "5" && Ini.Get(built, "coop", "enemy_hp_scale") == "1.5"
          && Ini.Get(built, "coop", "partner_revive") == "1" && Ini.Get(built, "coop", "save_backup") == "1"
          && Ini.Get(built, "coop", "horse") == "0", "co-op settings: written into the ini");
    st.Voice = false; st.EnemyHpScale = "2"; st.VoiceKey = 0x14; st.HorseCopy = true;
    built = CoopSettingsForm.Apply(built, st);
    Check(Ini.Get(built, "voice", "enabled") == "0" && Ini.Get(built, "voice", "ptt_key") == "20" && Ini.Get(built, "coop", "enemy_hp_scale") == "2"
          && Ini.Get(built, "coop", "horse") == "1", "co-op settings: changed values replace the old ones");
    var merged = Ini.Merge(built, null, "[coop]" + Environment.NewLine + "enemy_hp_scale=1" + Environment.NewLine + "");
    Check(Ini.Get(merged, "coop", "enemy_hp_scale") == "1", "co-op settings: cdmp.user.ini still overrides");
    // Room of three (0.7.5): off until ticked.
    Check(!new Settings().SteamRoute && Ini.Get(built, "net", "steam_route") == "0", "steam route: off by default");
    Check(Ini.Get(CoopSettingsForm.Apply(built, new Settings { SteamRoute = true }), "net", "steam_route") == "1", "steam route: written when ticked");
    Check(Ini.Get(CoopSettingsForm.Apply(built, new Settings { SteamRoute = true, ThreePlayers = true }), "net", "steam_route") == "0", "steam route: not with three players");
    {
        const string c = "01ABCDEFGHJKMNPQ";
        var plain = RoomCode.Invite(c, MainForm.SiteUrl, new Settings());
        var ticked = RoomCode.Invite(c, MainForm.SiteUrl, new Settings { ShareQuests = true, SteamRoute = true });
        Check(plain.Contains(MainForm.SiteUrl) && plain.Contains(RoomCode.Format(c)) && !plain.Contains("Tick") && plain.Contains("3. Press Start"), "invite: site and code");
        Check(ticked.Contains("3. Tick: \"Share quests") && ticked.Contains("Steam's network") && ticked.Contains("4. Press Start"), "invite: says what to tick");
        foreach (var lang in new[] { "en", "es", "ko" })
        {
            L.Use(lang);
            Check(RoomCode.Find(RoomCode.Invite(c, MainForm.SiteUrl, new Settings { ShareQuests = true })) == c, $"invite: the code is found in the pasted text ({lang})");
        }
        L.Use("en");
        Check(RoomCode.Find(null) == null && RoomCode.Find("no code in here-at-all") == null && RoomCode.Find("01AB-CDEF-GHJK-MNPQ-RSTV") == null, "invite: no code, none found");
    }
    Check(!new Settings().ThreePlayers && Ini.Get(built, "relay", "players") == "2", "three players: off by default");
    st.ThreePlayers = true;
    Check(Ini.Get(CoopSettingsForm.Apply(built, st), "relay", "players") == "3", "three players: written when ticked");
    // Shared quests (0.7.2): off until ticked, and never without the save backup.
    Check(!new Settings().ShareQuests && Ini.Get(built, "coop", "shared_quests") == "0", "shared quests: off by default");
    var noBackup = Ini.Set(built, "coop", "save_backup", "0");
    Check(Ini.Get(CoopSettingsForm.RequireBackup(noBackup), "coop", "save_backup") == "0", "shared quests off: the backup choice stays");
    st.ShareQuests = true;
    noBackup = Ini.Merge(CoopSettingsForm.Apply(built, st), noBackup, null);
    Check(Ini.Get(noBackup, "coop", "shared_quests") == "1" && Ini.Get(noBackup, "coop", "save_backup") == "0"
          && Ini.Get(CoopSettingsForm.RequireBackup(noBackup), "coop", "save_backup") == "1", "shared quests on: the backup is on too");
    Check(CoopSettingsForm.VoiceKeys.Any(k => k.Vk == st.VoiceKey) && CoopSettingsForm.Toughness.Any(t => t.Value == "1.5"), "co-op settings: offered choices");
}
{
    var u1 = Ini.Set(Ini.Build(true, "Kody", "1.2.3.4:37020", "01ABCDEFGHJKMNPQ"), "update", "auto", "1");
    var u0 = Ini.Set(u1, "update", "auto", "0");
    static int Lines(string ini, string line) => ini.Split('\n').Count(l => l.TrimEnd('\r') == line);
    Check(u1.Split("[update]").Length == 2 && Lines(u1, "auto=1") == 1 && Lines(u1, "auto=0") == 0, "[update] auto written");
    Check(u0.Split("[update]").Length == 2 && Lines(u0, "auto=0") == 1 && Lines(u0, "auto=1") == 0, "[update] auto turned off in place");
}
{
    // The asi's version resource, and never a downgrade.
    static byte[] FakeAsi(int major, int minor, int patch, string filler)
    {
        var b = new List<byte>(System.Text.Encoding.ASCII.GetBytes(filler));
        b.AddRange(new byte[] { 0xBD, 0x04, 0xEF, 0xFE, 0, 0, 1, 0 });
        b.AddRange(BitConverter.GetBytes((uint)(major << 16 | minor)));
        b.AddRange(BitConverter.GetBytes((uint)(patch << 16)));
        b.AddRange(new byte[32]);
        return b.ToArray();
    }
    Check(Mod.AsiVersion(FakeAsi(0, 4, 6, "x")) == new Version(0, 4, 6), "asi version read");
    Check(Mod.AsiVersion(System.Text.Encoding.ASCII.GetBytes("no resource here")) == null, "old asi has no version");
    // 12-17: the mod is cdmp-core.dll and must carry a signature; these fakes are signed with a throwaway key.
    using var tk = System.Security.Cryptography.ECDsa.Create(System.Security.Cryptography.ECCurve.NamedCurves.nistP256);
    var tq = tk.ExportParameters(false).Q;
    Mod.TestCoreKey = tq.X!.Concat(tq.Y!).ToArray();
    byte[] Signed(byte[] body) => body.Concat(tk.SignData(body, System.Security.Cryptography.HashAlgorithmName.SHA256,
        System.Security.Cryptography.DSASignatureFormat.IeeeP1363FixedFieldConcatenation)).Concat("CDMPSIG1"u8.ToArray()).ToArray();
    var udir = Path.Combine(Path.GetTempPath(), "cdmp_update_test_" + Guid.NewGuid().ToString("N"));
    Directory.CreateDirectory(udir);
    File.WriteAllText(Path.Combine(udir, Game.Exe), "stand-in");
    var core = Path.Combine(udir, "cdmp-core.dll");
    var newer = Signed(FakeAsi(99, 0, 0, "newer"));
    Check(Mod.Install(udir, newer) && Mod.InstalledVersion(udir) == new Version(99, 0, 0), "verified download installed");
    Check(Mod.State(udir) == ModState.Installed, "a newer installed mod counts as installed");
    Check(!Mod.Install(udir) && File.ReadAllBytes(core).SequenceEqual(newer), "ours never replaces a newer one");
    Check(!Mod.Install(udir, Signed(FakeAsi(98, 0, 0, "older"))) && Mod.InstalledVersion(udir) == new Version(99, 0, 0), "an older download never replaces it");
    Check(Mod.Install(udir, Signed(FakeAsi(99, 0, 1, "newest"))) && Mod.InstalledVersion(udir) == new Version(99, 0, 1), "a newer download replaces it");
    Check(!Mod.Install(udir, FakeAsi(99, 0, 2, "unsigned newer")) && Mod.InstalledVersion(udir) == new Version(99, 0, 1), "an unsigned newer download is refused");
    File.WriteAllText(core + ".old", "left by the mod's updater");
    File.WriteAllText(Path.Combine(udir, "cdmp.asi.old"), "left by the switch to the loader");
    Mod.Remove(udir);
    Check(!File.Exists(core) && !File.Exists(core + ".old") && !File.Exists(Path.Combine(udir, "cdmp.asi.old")), "remove also takes the updater's leftovers");
    Directory.Delete(udir, true);
    // No downgrade after the mod's own update: the mod swaps in place (src/mod/updater.cpp: cdmp-core.dll = the new
    // version, the loaded one becomes cdmp-core.dll.old). Start/Install, Turn off/on and Remove leave it alone.
    {
        var ddir = Path.Combine(Path.GetTempPath(), "cdmp_nodowngrade_test_" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(ddir);
        File.WriteAllText(Path.Combine(ddir, Game.Exe), "stand-in");
        Mod.TestCoreKey = null;
        Mod.Install(ddir);  // the launcher's own (older) build + loaders
        Mod.TestCoreKey = tq.X!.Concat(tq.Y!).ToArray();
        var dcore = Path.Combine(ddir, "cdmp-core.dll");
        var updated = Signed(FakeAsi(98, 7, 6, "self-updated"));
        File.Move(dcore, dcore + ".old");
        File.WriteAllBytes(dcore, updated);
        Check(Mod.State(ddir) == ModState.Installed, "no-downgrade: self-updated mod counts as installed (Start skips Install)");
        Check(!Mod.Install(ddir) && File.ReadAllBytes(dcore).SequenceEqual(updated), "no-downgrade: Install keeps the self-updated mod");
        Mod.TurnOff(ddir);
        Mod.TurnOn(ddir);
        Check(Mod.InstalledVersion(ddir) == new Version(98, 7, 6), "no-downgrade: off/on keeps the self-updated mod");
        Check(!Mod.Install(ddir, Signed(FakeAsi(98, 7, 5, "older download"))) && Mod.InstalledVersion(ddir) == new Version(98, 7, 6),
              "no-downgrade: an older verified download doesn't replace it either");
        // Old layout with a newer SIGNED mod as cdmp.asi (it updated itself before switching): kept, moved to the core.
        File.Delete(dcore);
        var legacy = Signed(FakeAsi(98, 8, 0, "legacy newer, Crimson Desert Multiplayer"));
        File.WriteAllBytes(Path.Combine(ddir, "cdmp.asi"), legacy);
        Check(Mod.State(ddir) == ModState.Outdated, "old layout with a newer mod: Start still moves it");
        Mod.Install(ddir);
        Check(Mod.HasSignedLoader(ddir) && File.ReadAllBytes(dcore).SequenceEqual(legacy), "old layout: its newer signed mod became cdmp-core.dll");
        Directory.Delete(ddir, true);
    }
    Mod.TestCoreKey = null;
}
{
    // Self-update file swap: a stand-in exe replaced by a real versioned file (this launcher build's own dll).
    var sdir = Path.Combine(Path.GetTempPath(), "cdmp_selfupd_" + Guid.NewGuid().ToString("N"));
    Directory.CreateDirectory(sdir);
    var fake = Path.Combine(sdir, "CDMP-Launcher.exe");
    File.WriteAllText(fake, "old launcher");
    var real = File.ReadAllBytes(typeof(Updater).Assembly.Location);
    var realVer = Updater.Three(typeof(Updater).Assembly.GetName().Version!);
    bool refused = false;
    try { Updater.Replace(fake, real, new Version(9, 9, 9)); } catch (InvalidDataException) { refused = true; }
    Check(refused && File.ReadAllText(fake) == "old launcher" && !File.Exists(fake + ".new"), "mislabelled launcher refused, old one kept");
    Updater.Replace(fake, real, realVer);
    Check(File.ReadAllBytes(fake).SequenceEqual(real) && File.ReadAllText(fake + ".old") == "old launcher", "launcher swapped, old one kept as .old");
    Updater.CleanupOldAsync(fake).GetAwaiter().GetResult();
    Check(!File.Exists(fake + ".old"), "old launcher cleaned up");
    Directory.Delete(sdir, true);
}

// "Save backups" opens the folder the mod writes (phase1-robust: save_cdmp_backups next to the saves).
Check(MainForm.SaveBackupFolder().EndsWith(@"\Pearl Abyss\CD\save_cdmp_backups"), "save backups folder is the mod's");

// footer: Discord link only with a real invite
{
    var (t0, l0) = MainForm.FooterLinks("https://discord.gg/REPLACE_WITH_INVITE");
    Check(l0.Count == 3 && !t0.Contains("Discord"), "placeholder invite: no Discord link");
    Check(t0.Substring(l0[1].Start, l0[1].Length) == "Privacy" && l0[1].Url == MainForm.PrivacyUrl, "privacy link covers its word");
    Check(t0.Substring(l0[2].Start, l0[2].Length) == "Licences" && l0[2].Url == MainForm.LicencesUrl, "licences link covers its word");
    Check(t0.Substring(l0[0].Start, l0[0].Length) == "Guide and source" && l0[0].Url == MainForm.SiteUrl, "guide link covers its words");
    var (t1, l1) = MainForm.FooterLinks("https://discord.gg/AbC123x");
    Check(l1.Count == 4 && t1.Substring(l1[1].Start, l1[1].Length) == "Discord" && l1[1].Url == "https://discord.gg/AbC123x", "real invite: Discord link");
    Check(l1.All(l => l.Url.StartsWith("https://", StringComparison.Ordinal)), "footer links are https");
    Check(!MainForm.IsDiscordInvite("http://discord.gg/AbC123x") && !MainForm.IsDiscordInvite("https://discord.gg/") &&
          !MainForm.IsDiscordInvite("https://discord.gg/a b") && !MainForm.IsDiscordInvite("https://evil.example/discord.gg/x"),
          "only https discord.gg invites");
    Check(MainForm.DiscordUrl == "https://discord.gg/REPLACE_WITH_INVITE" || MainForm.IsDiscordInvite(MainForm.DiscordUrl), "DiscordUrl is the placeholder or a valid invite");
}

{
    // Relay ping (RelayPing.cs): a guest Join for a random room, answered by a JoinAck (src/common/relay.h).
    var room = new byte[] { 1, 2, 3, 4, 5, 6, 7, 8 };
    var req = RelayPing.Request(room);
    Check(req.Length == 64 && req[0] == 'C' && req[1] == 'D' && req[2] == 'R' && req[3] == 1 && req[4] == 1
          && req.AsSpan(5, 8).SequenceEqual(room) && req[13] == 2 && req.Skip(14).All(x => x == 0), "ping is a padded guest Join");
    byte[] Ack(byte[] id) => [(byte)'C', (byte)'D', (byte)'R', 1, 0x81, .. id, 2, 0];
    Check(RelayPing.IsAnswer(Ack(room), room), "JoinAck for our room is the answer");
    Check(!RelayPing.IsAnswer(Ack([8, 7, 6, 5, 4, 3, 2, 1]), room) && !RelayPing.IsAnswer(Ack(room)[..14], room), "other room / short reply ignored");
    // A stand-in relay on loopback: first a reply for another room (ignored), then the real JoinAck.
    using var fake = new System.Net.Sockets.UdpClient(new System.Net.IPEndPoint(System.Net.IPAddress.Loopback, 0));
    var fakePort = ((System.Net.IPEndPoint)fake.Client.LocalEndPoint!).Port;
    int joins = 0;
    var server = Task.Run(async () =>
    {
        for (int i = 0; i < 3; i++)
        {
            var r = await fake.ReceiveAsync();
            if (r.Buffer.Length != 64 || r.Buffer[4] != 1 || r.Buffer[13] != 2) continue;
            joins++;
            await fake.SendAsync(Ack([9, 9, 9, 9, 9, 9, 9, 9]), r.RemoteEndPoint);
            await fake.SendAsync(Ack(r.Buffer[5..13]), r.RemoteEndPoint);
        }
    });
    var ms = RelayPing.MeasureAsync($"127.0.0.1:{fakePort}").GetAwaiter().GetResult();
    Check(ms is >= 0 and < 1500 && joins == 3, $"ping measured against a stand-in relay ({ms} ms, {joins} joins)");
    server.Wait(2000);
    // Nobody listening: no answer, quickly, never an exception.
    using var closed = new System.Net.Sockets.UdpClient(new System.Net.IPEndPoint(System.Net.IPAddress.Loopback, 0));
    var closedPort = ((System.Net.IPEndPoint)closed.Client.LocalEndPoint!).Port;
    closed.Close();
    Check(RelayPing.MeasureAsync($"127.0.0.1:{closedPort}", tries: 2, timeoutMs: 300).GetAwaiter().GetResult() == null, "no relay: no answer");
    Check(RelayPing.MeasureAsync("not an address").GetAwaiter().GetResult() == null, "bad address: no answer");
}

// ---------------- improve branch: vanilla mode, ini merge, anonymiser, diagnose zip, other mods, languages ----------------
{
    // Vanilla mode: off keeps the loader and cdmp.ini; on puts it back; Remove clears cdmp.asi.off too.
    var vdir = Path.Combine(Path.GetTempPath(), "cdmp_vanilla_test_" + Guid.NewGuid().ToString("N"));
    Directory.CreateDirectory(vdir);
    File.WriteAllText(Path.Combine(vdir, Game.Exe), "stand-in");
    Mod.Install(vdir);
    File.WriteAllText(Path.Combine(vdir, "cdmp.ini"), "mine");
    Mod.TurnOff(vdir);
    Check(Mod.State(vdir) == ModState.Off && File.Exists(Path.Combine(vdir, "cdmp.asi.off")) && !File.Exists(Path.Combine(vdir, "cdmp.asi"))
          && File.Exists(Path.Combine(vdir, "winmm.dll")) && File.ReadAllText(Path.Combine(vdir, "cdmp.ini")) == "mine", "vanilla: off keeps loader + ini");
    Mod.TurnOff(vdir);  // twice: no error
    Mod.TurnOn(vdir);
    Check(Mod.State(vdir) == ModState.Installed && !File.Exists(Path.Combine(vdir, "cdmp.asi.off")), "vanilla: on again");
    Mod.TurnOff(vdir);
    Mod.Install(vdir);  // Start while off installs = on; the .off copy goes
    Check(Mod.State(vdir) == ModState.Installed && !File.Exists(Path.Combine(vdir, "cdmp.asi.off")), "vanilla: install while off turns it on");
    Mod.TurnOff(vdir);
    Mod.Remove(vdir);
    Check(!File.Exists(Path.Combine(vdir, "cdmp.asi.off")) && !File.Exists(Path.Combine(vdir, "winmm.dll")) && Mod.State(vdir) == ModState.NotInstalled,
          "vanilla: remove while off removes everything of ours");
    Directory.Delete(vdir, true);

    // Ini: Get / Entries, and a Start keeps the player's own choices.
    const string iniOld = "[net]\r\nrole=guest\r\nban_list=cdmp_bans.txt\r\n[overlay]\r\n;language=es\r\nlanguage=es\r\nenabled=0\r\n[coop]\r\nhorse=0\r\n";
    Check(Ini.Get(iniOld, "net", "ban_list") == "cdmp_bans.txt" && Ini.Get(iniOld, "overlay", "language") == "es" && Ini.Get(iniOld, "net", "nope") == null,
          "ini: Get reads values, skips comments");
    Check(Ini.Entries("[a]\r\nx=1\r\n;y=2\r\n[b]\r\nz = 3\r\n").SequenceEqual([("a", "x", "1"), ("b", "z", "3")]), "ini: Entries");
    var built = Ini.Build(true, "Kody", "1.2.3.4:37020", "01ABCDEFGHJKMNPQ");
    var merged = Ini.Merge(built, iniOld, null);
    Check(Ini.Get(merged, "net", "ban_list") == "cdmp_bans.txt" && Ini.Get(merged, "overlay", "language") == "es"
          && Ini.Get(merged, "overlay", "enabled") == "0", "ini: ban list + overlay choices survive a Start");
    Check(Ini.Get(merged, "net", "role") == "host" && Ini.Get(merged, "coop", "horse") == Ini.Get(built, "coop", "horse"),
          "ini: launcher's role and the template's defaults (fixes) still win over the old file");
    var user = "[coop]\r\ndelay_ms=450\r\n[general]\r\nplayer_name=Hacker\r\n[relay]\r\nroom=XXXX\r\n";
    var withUser = Ini.Merge(built, null, user);
    Check(Ini.Get(withUser, "coop", "delay_ms") == "450", "ini: cdmp.user.ini overrides a setting");
    Check(Ini.Get(withUser, "general", "player_name") == "Kody" && Ini.Get(withUser, "relay", "room") == "01AB-CDEF-GHJK-MNPQ",
          "ini: cdmp.user.ini can't override what the window decides");
    Check(Ini.Merge(built, null, null) == built, "ini: nothing to keep = unchanged");

    // Anonymiser: names, Steam ids, user + PC name, IPs; numbering stable across files; versions untouched.
    var an = new Anonymizer("kodya", "DESKTOP-K0DY");
    an.AddName("Kody");
    const string log1 = "[14:37:56] Config: player 'Kody', peer 127.0.0.1:37015\r\n" +
                        "[14:38:14] Session: connected to peer 'Markain'\r\n" +
                        "Mod file: C:\\Users\\kodya\\Games\\Crimson Desert\\bin64\\cdmp.asi on DESKTOP-K0DY\r\n" +
                        "steam 76561198810140508 lobby 76561198000000001, peer 24.229.142.123:37015 relay 66.51.99.113:37020\r\n" +
                        "game 1.0.0.3850 launcher v1.2.3.4 mod 0.5.38 room=01AB-CDEF-GHJK-MNPQ\r\n" +
                        "Kodyfan is not Kody\r\n";
    an.Learn(log1);
    var c1 = an.Clean(log1);
    var c2 = an.Clean("again: 'Markain' from 24.229.142.123 steam 76561198810140508");
    Check(!c1.Contains("Kody'") && c1.Contains("player '<player1>'") && c1.Contains("peer '<player2>'"), "anon: player names numbered");
    Check(c1.Contains("Kodyfan is not <player1>"), "anon: whole words only");
    Check(!c1.Contains("kodya") && c1.Contains("C:\\Users\\<user>\\Games") && !c1.Contains("DESKTOP-K0DY") && c1.Contains("<pc>"), "anon: Windows user + PC name");
    Check(c1.Contains("steam <steamid1> lobby <steamid2>") && c2.Contains("steam <steamid1>"), "anon: Steam ids, same number in every file");
    Check(c1.Contains("peer <ip1>:37015") && c2.Contains("from <ip1>") && c1.Contains("127.0.0.1:37015") && c1.Contains("relay 66.51.99.113:37020"),
          "anon: IPs numbered, loopback + public relay kept");
    Check(c1.Contains("game 1.0.0.3850") && c1.Contains("launcher v1.2.3.4") && c1.Contains("mod 0.5.38"), "anon: version numbers untouched");
    Check(!c1.Contains("01AB-CDEF-GHJK-MNPQ") && c2.Contains("'<player2>'"), "anon: room code removed; numbering stable");

    // Other mods: loaders, .asi, ReShade; our own winmm.dll and cdmp.asi are not "other".
    var odir = Path.Combine(Path.GetTempPath(), "cdmp_othermods_test_" + Guid.NewGuid().ToString("N"));
    Directory.CreateDirectory(odir);
    File.WriteAllText(Path.Combine(odir, Game.Exe), "stand-in");
    Mod.Install(odir);
    Check(OtherMods.Scan(odir, Mod.IsOurLoader).Count == 0 && OtherMods.Summary([]) == "", "other mods: none next to ours");
    File.WriteAllText(Path.Combine(odir, "stamina.asi"), "x");
    File.WriteAllText(Path.Combine(odir, "dxgi.dll"), "x");
    File.WriteAllText(Path.Combine(odir, "ReShade.ini"), "x");
    var other = OtherMods.Scan(odir, Mod.IsOurLoader);
    Check(other.Select(o => o.Name).OrderBy(n => n, StringComparer.Ordinal).SequenceEqual(["ReShade", "dxgi.dll", "stamina.asi"]), "other mods: .asi, dxgi.dll, ReShade found");
    Check(OtherMods.Summary(other).StartsWith("Other mods found: ") && OtherMods.Summary(other).Contains("stamina.asi"), "other mods: one line");
    File.WriteAllText(Path.Combine(odir, "winmm.dll"), "another loader");
    Check(OtherMods.Scan(odir, Mod.IsOurLoader).Any(o => o.Name == "winmm.dll"), "other mods: a foreign winmm.dll is named");

    // Diagnose zip: the right files, cleaned, plus the form; nothing personal left.
    File.Delete(Path.Combine(odir, "winmm.dll"));
    Mod.Install(odir);
    File.WriteAllText(Path.Combine(odir, "cdmp.log"), log1);
    File.WriteAllText(Path.Combine(odir, "cdmp.1.log"), "previous session: connected to peer 'Markain' from 24.229.142.123\r\n");
    File.WriteAllText(Path.Combine(odir, "cdmp.ini"), "[general]\r\nplayer_name=Kody\r\n[relay]\r\nroom=01AB-CDEF-GHJK-MNPQ\r\n");
    var zipPath = Path.Combine(odir, "out", "diag.zip");
    var inZip = Diagnose.Build(zipPath, odir, "Kody", "9.9.9", new Anonymizer("kodya", "DESKTOP-K0DY"));
    using (var z = System.IO.Compression.ZipFile.OpenRead(zipPath))
    {
        var names = z.Entries.Select(e => e.FullName).ToList();
        Check(names.Contains("cdmp.log") && names.Contains("cdmp.1.log") && names.Contains("cdmp.ini") && names.Contains("versions.txt")
              && names.Contains("other-mods.txt") && names.Contains("BUG-REPORT.txt") && inZip.Count == names.Count - 1, "diagnose: files in the zip");
        string Entry(string n) { using var r = new StreamReader(z.GetEntry(n)!.Open()); return r.ReadToEnd(); }
        var all = string.Join("\n", names.Select(Entry));
        Check(!all.Contains("Kody'") && !all.Contains("player_name=Kody") && !all.Contains("Markain") && !all.Contains("76561198810140508")
              && !all.Contains("24.229.142.123") && !all.Contains("01AB-CDEF-GHJK-MNPQ") && !all.Contains("kodya") && !all.Contains("DESKTOP-K0DY"),
              "diagnose: nothing personal in any file");
        Check(Entry("cdmp.1.log").Contains("'<player2>'") && Entry("cdmp.log").Contains("peer '<player2>'"), "diagnose: same numbering across files");
        Check(Entry("versions.txt").Contains("Launcher: 9.9.9") && Entry("versions.txt").Contains(Game.SupportedBuild)
              && Entry("other-mods.txt").Contains("stamina.asi"), "diagnose: versions + other mods");
        Check(Entry("BUG-REPORT.txt").Contains("#bug-reports") && Entry("BUG-REPORT.txt").Contains(MainForm.DiscordUrl), "diagnose: bug form points at Discord");
    }
    Directory.Delete(odir, true);

    // Languages: English is the key and the fallback; every table row has both translations, placeholders kept.
    L.Use("ko");
    Check(L.T("Install") == "설치" && L.T("a line with no translation") == "a line with no translation", "lang: Korean + English fallback");
    L.Use("es");
    Check(L.F("Mod {0} installed", "0.5.38") == "Mod 0.5.38 instalado", "lang: Spanish with a placeholder");
    L.Use("xx");
    Check(L.Current == "en" && L.T("Install") == "Install", "lang: unknown language = English");
    foreach (var (en, (es, ko)) in L.Table)
    {
        Check(es.Length > 0 && ko.Length > 0, $"lang: both translations for '{en}'");
        int holes = System.Text.RegularExpressions.Regex.Matches(en, @"\{\d\}").Count;
        Check(System.Text.RegularExpressions.Regex.Matches(es, @"\{\d\}").Count == holes && System.Text.RegularExpressions.Regex.Matches(ko, @"\{\d\}").Count == holes,
              $"lang: placeholders kept in '{en}'");
    }
    L.Use("en");
    Check(MainForm.FooterLinks(MainForm.DiscordUrl).Text.StartsWith("Not affiliated with Pearl Abyss"), "lang: footer English by default");
}

// Mods window (ModsForm.cs): list, turn off/on, proxies, last comparison from cdmp.log.
{
    var mb = Path.Combine(Path.GetTempPath(), "cdmp_mods_test_" + Guid.NewGuid().ToString("N"));
    Directory.CreateDirectory(mb);
    try
    {
        File.WriteAllText(Path.Combine(mb, "cdmp.asi"), "x");
        File.WriteAllText(Path.Combine(mb, "Zoom.asi"), "abc");
        File.WriteAllText(Path.Combine(mb, "AutoLoot.asi"), "a");
        File.WriteAllText(Path.Combine(mb, "dxgi.dll"), "d");
        File.WriteAllText(Path.Combine(mb, "winmm.dll"), "d");
        File.WriteAllText(Path.Combine(mb, "steam_api64.dll"), "d");
        var l = ModList.Asi(mb);
        Check(l.Count == 2 && l[0].Name == "AutoLoot.asi" && l[1].Name == "Zoom.asi" && l.All(e => e.On), "mods: lists other .asi sorted, not cdmp.asi");
        Check(l[1].Size == 3, "mods: size");
        var px = ModList.Proxies(mb);
        Check(px.Count == 2 && px[0] == "dxgi.dll" && px[1] == "winmm.dll", "mods: proxies only (not steam_api64)");
        Check(ModList.SetOn(mb, "cdmp.asi", false) != null && File.Exists(Path.Combine(mb, "cdmp.asi")), "mods: cdmp.asi can't be turned off");
        Check(ModList.SetOn(mb, "..\\x.asi", false) != null && ModList.SetOn(mb, "dxgi.dll", false) != null, "mods: odd names refused");
        Check(ModList.SetOn(mb, "Zoom.asi", false) == null && !File.Exists(Path.Combine(mb, "Zoom.asi"))
              && File.Exists(Path.Combine(mb, ModList.DisabledFolder, "Zoom.asi")), "mods: off moves to the disabled folder");
        l = ModList.Asi(mb);
        Check(l.Count == 2 && l.Single(e => e.Name == "Zoom.asi").On == false, "mods: off one listed as off");
        Check(ModList.SetOn(mb, "Zoom.asi", false) == null, "mods: off twice is fine");
        File.WriteAllText(Path.Combine(mb, "Zoom.asi"), "new");
        Check(ModList.SetOn(mb, "Zoom.asi", true) != null && File.ReadAllText(Path.Combine(mb, "Zoom.asi")) == "new", "mods: on refuses to overwrite a newer copy");
        Check(ModList.Asi(mb).Count(e => e.Name == "Zoom.asi") == 1, "mods: same name on and off listed once (on)");
        File.Delete(Path.Combine(mb, "Zoom.asi"));
        Check(ModList.SetOn(mb, "Zoom.asi", true) == null && File.Exists(Path.Combine(mb, "Zoom.asi")), "mods: on moves it back");
        Check(ModList.LastComparisonIn(mb) == null, "mods: no log, no comparison");
        File.WriteAllText(Path.Combine(mb, "cdmp.1.log"), "[i] Mods: compared with 'Old': the other player runs the same 1 other mod(s) as we do\n");
        var c0 = ModList.LastComparisonIn(mb);
        Check(c0 is { Same: true, TheirCount: 1, Partner: "Old" }, "mods: falls back to cdmp.1.log");
        File.WriteAllText(Path.Combine(mb, "cdmp.log"),
            "[i] Mods: compared with 'A': the other player runs the same 2 other mod(s) as we do\n" +
            "[i] Mods: compared with 'Bob K': only ours: [Zoom.asi, dxgi.dll] only theirs: [] other version: [AutoLoot.asi]\n");
        var c = ModList.LastComparisonIn(mb);
        Check(c is { Same: false, Partner: "Bob K" } && c.OnlyOurs.SequenceEqual(new[] { "Zoom.asi", "dxgi.dll" }) && c.OnlyTheirs.Length == 0
              && c.Differ.SequenceEqual(new[] { "AutoLoot.asi" }), "mods: newest comparison parsed");
        var d = ModList.Describe(c!);
        Check(d.Contains("Bob K") && d.Contains("only you have: Zoom.asi, dxgi.dll") && !d.Contains("only they have") && d.Contains("other version: AutoLoot.asi"), "mods: describe");
        Check(ModList.Describe(c0!).Contains("same 1 other mod"), "mods: describe same");
        // Launcher 0.7.4: what to get to match the other player; mod loaders are no difference.
        File.WriteAllText(Path.Combine(mb, "cdmp.log"),
            "[i] Mods: compared with 'Bob K': only ours: [] only theirs: [dxgi.dll, new_mod 1.3.asi, offhere.asi, sincethen.asi, winmm.dll] other version: [autoloot.asi, version.dll]\n");
        File.WriteAllText(Path.Combine(mb, "SinceThen.asi"), "x"); File.WriteAllText(Path.Combine(mb, "OffHere.asi"), "x");
        Check(ModList.SetOn(mb, "OffHere.asi", false) == null, "mods: set up an off mod");
        var c2 = ModList.LastComparisonIn(mb)!;
        Check(!ModList.Describe(c2).Contains("winmm") && !ModList.Describe(c2).Contains("version.dll") && ModList.Describe(c2).Contains("dxgi.dll"), "mods: loaders are no difference");
        var gaps = ModList.ToMatch(c2, ModList.Asi(mb));
        Check(gaps.SequenceEqual(new[] { ("new_mod 1.3.asi", ModList.Gap.Missing), ("OffHere.asi", ModList.Gap.TurnedOff), ("autoloot.asi", ModList.Gap.OtherVersion) }), "mods: what to match");
        Check(ModList.FindUrl("new_mod 1.3.asi") == "https://www.google.com/search?q=site%3Anexusmods.com%20crimson%20desert%20new%20mod%201.3", "mods: find link");
        Check(ModList.FindUrl("a&b#\"c.asi").EndsWith("desert%20a%20b%20c"), "mods: find link takes no odd characters");
        File.WriteAllText(Path.Combine(mb, "cdmp.log"), "[i] Mods: compared with 'Al': only ours: [] only theirs: [winmm.dll] other version: []\n");
        var c3 = ModList.LastComparisonIn(mb)!;
        Check(ModList.Describe(c3) == "Last co-op: Al had the same mods as you." && ModList.ToMatch(c3, []).Count == 0, "mods: only a loader differs");
    }
    finally { try { Directory.Delete(mb, true); } catch (IOException) { } }
}

// 12-17 app packs (AppPacks.cs): launcher code updates without a new signed exe.
{
    using var key = System.Security.Cryptography.ECDsa.Create(System.Security.Cryptography.ECCurve.NamedCurves.nistP256);
    var kp = key.ExportParameters(false); var pub = kp.Q.X!.Concat(kp.Q.Y!).ToArray();
    using var other = System.Security.Cryptography.ECDsa.Create(System.Security.Cryptography.ECCurve.NamedCurves.nistP256);
    string SignM(byte[] d, System.Security.Cryptography.ECDsa k) => Convert.ToBase64String(k.SignData(d, System.Security.Cryptography.HashAlgorithmName.SHA256,
        System.Security.Cryptography.DSASignatureFormat.IeeeP1363FixedFieldConcatenation));
    byte[] ManifestFor(byte[] dll, string v, int minShell) => System.Text.Encoding.ASCII.GetBytes(
        $"cdmp-update 1\nlauncher 0.7.0 {new string('a', 64)} 10 https://x/l.exe\napp {v} {minShell} {Convert.ToHexStringLower(System.Security.Cryptography.SHA256.HashData(dll))} {dll.Length} https://x/app-{v}.dll\n");
    var dllA = System.Text.Encoding.ASCII.GetBytes("pretend app 0.7.1");
    var manA = ManifestFor(dllA, "0.7.1", 1); var sigA = SignM(manA, key);
    var pdir = Path.Combine(Path.GetTempPath(), "cdmp_packs_" + Guid.NewGuid().ToString("N"));
    try
    {
        Check(AppPacks.ParseLine("app 0.7.1 1 " + new string('b', 64) + " 5 https://x/a.dll") is { MinShell: 1 }, "app line parses");
        Check(AppPacks.ParseLine("app 0.7.1 1 " + new string('b', 64) + " 5 http://x/a.dll") == null, "app line: https only");
        Check(UpdateManifest.Parse(manA)?.App?.Version == new Version(0, 7, 1), "manifest carries the app line");
        Check(UpdateManifest.Parse(System.Text.Encoding.ASCII.GetBytes("cdmp-update 1\napp junk\n")) is { App: null }, "malformed app line skipped, list still read");
        Check(AppPacks.Check(dllA, manA, sigA, pub) != null, "pack vouched for by the signed list");
        Check(AppPacks.Check(dllA, manA, SignM(manA, other), pub) == null, "list signed by another key: refused");
        var bent = (byte[])dllA.Clone(); bent[0] ^= 1;
        Check(AppPacks.Check(bent, manA, sigA, pub) == null, "pack changed after download: refused");
        var manNew = ManifestFor(dllA, "0.7.1", 2);
        Check(AppPacks.Check(dllA, manNew, SignM(manNew, key), pub, shellApi: 1) == null, "pack needing a newer shell: refused");

        AppPacks.Install(pdir, dllA, manA, sigA, pub);
        Check(AppPacks.Choose(pdir, new Version(0, 7, 0), pub) is { } c1 && c1.Version == new Version(0, 7, 1), "installed pack chosen over older built-in");
        AppPacks.MarkGood(pdir, "0.7.1");
        Check(AppPacks.Load(pdir).Trial == 0, "window up: trial cleared");
        Check(AppPacks.Choose(pdir, new Version(0, 7, 1), pub) == null, "built-in as new as the pack: built-in runs");
        File.WriteAllBytes(Path.Combine(pdir, "app-0.7.1.dll"), bent);
        Check(AppPacks.Choose(pdir, new Version(0, 7, 0), pub) == null, "pack swapped on disk: never run");
        File.WriteAllBytes(Path.Combine(pdir, "app-0.7.1.dll"), dllA);
        Check(AppPacks.Choose(pdir, new Version(0, 7, 0), pub) != null, "start 1 without a window");
        Check(AppPacks.Choose(pdir, new Version(0, 7, 0), pub) != null, "start 2 without a window");
        Check(AppPacks.Choose(pdir, new Version(0, 7, 0), pub) == null && AppPacks.Load(pdir).Bad.Contains("0.7.1"), "after 2 failed starts the pack is dropped");
        Check(ShellInfo.ShellVersion == null && ShellInfo.RunningPack == null, "no shell info outside the shell");
    }
    finally { try { Directory.Delete(pdir, true); } catch (IOException) { } }
}

Console.WriteLine(failures == 0 ? "All launcher tests passed" : $"{failures} failed");
return failures == 0 ? 0 : 1;

sealed class FakeHandler(int status, string body) : HttpMessageHandler
{
    protected override Task<HttpResponseMessage> SendAsync(HttpRequestMessage request, CancellationToken ct) =>
        Task.FromResult(new HttpResponseMessage((System.Net.HttpStatusCode)status) { Content = new StringContent(body) });
}
