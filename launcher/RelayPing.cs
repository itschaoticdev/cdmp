// Crimson Desert Multiplayer launcher. SPDX-License-Identifier: GPL-3.0-only
using System.Diagnostics;
using System.Net;
using System.Net.Sockets;
using System.Security.Cryptography;

namespace Cdmp.Launcher;

/// <summary>
/// Round trip to the relay without joining anything. It sends a guest Join for a random room id that nobody
/// hosts. The relay answers JoinAck "nobody is hosting this room" and keeps no room or slot for it
/// (RelayCore::join in src/common/relay.cpp), so the live relay needs no change for this. A random 64-bit id
/// never matches a real room (those are hashes of room codes).
/// </summary>
internal static class RelayPing
{
    // src/common/relay.h: 'C' 'D' 'R' version | type | room id (8) | body. A Join is padded to 64 bytes
    // (the relay ignores shorter ones, so it cannot amplify traffic).
    private const byte Version = 1, Join = 1, JoinAck = 0x81, Guest = 2;
    private const int Header = 13, JoinSize = 64;

    public static byte[] Request(ReadOnlySpan<byte> room)
    {
        var b = new byte[JoinSize];
        b[0] = (byte)'C'; b[1] = (byte)'D'; b[2] = (byte)'R'; b[3] = Version;
        b[4] = Join;
        room.CopyTo(b.AsSpan(5, 8));
        b[Header] = Guest;
        return b;
    }

    /// <summary>The relay's JoinAck for our Join (same room id); anything else is not an answer.</summary>
    public static bool IsAnswer(ReadOnlySpan<byte> reply, ReadOnlySpan<byte> room) =>
        reply.Length >= Header + 2 && reply[0] == 'C' && reply[1] == 'D' && reply[2] == 'R' && reply[3] == Version
        && reply[4] == JoinAck && reply.Slice(5, 8).SequenceEqual(room);

    /// <summary>The best round trip in ms over a few tries, or null (no answer, bad address). Never throws.</summary>
    public static async Task<int?> MeasureAsync(string relay, int tries = 3, int timeoutMs = 1500, CancellationToken ct = default)
    {
        try
        {
            var ep = await ResolveAsync(relay, ct);
            if (ep == null) return null;
            using var udp = new UdpClient(ep.AddressFamily);
            int? best = null;
            for (int i = 0; i < tries && !ct.IsCancellationRequested; i++)
            {
                var room = RandomNumberGenerator.GetBytes(8);
                using var wait = CancellationTokenSource.CreateLinkedTokenSource(ct);
                wait.CancelAfter(timeoutMs);
                var sw = Stopwatch.StartNew();
                try
                {
                    await udp.SendAsync(Request(room), ep, wait.Token);
                    while (true)
                    {
                        var r = await udp.ReceiveAsync(wait.Token);
                        if (!r.RemoteEndPoint.Equals(ep) || !IsAnswer(r.Buffer, room)) continue;  // a late answer to an earlier try
                        int ms = (int)Math.Round(sw.Elapsed.TotalMilliseconds);
                        best = best is { } b ? Math.Min(b, ms) : ms;
                        break;
                    }
                }
                catch (OperationCanceledException) when (!ct.IsCancellationRequested) { }  // this try timed out
                catch (SocketException) { }  // Windows reports an ICMP "port unreachable" as a reset on the next receive
            }
            return best;
        }
        catch (Exception e) when (e is SocketException or OperationCanceledException or ArgumentException) { return null; }
    }

    /// <summary>"ip:port" or "host:port" (Settings.Relay) to an endpoint, or null.</summary>
    private static async Task<IPEndPoint?> ResolveAsync(string relay, CancellationToken ct)
    {
        if (IPEndPoint.TryParse(relay, out var ep) && ep.Port != 0) return ep;
        int colon = relay.LastIndexOf(':');
        if (colon <= 0 || !ushort.TryParse(relay[(colon + 1)..], out var port) || port == 0) return null;
        var addrs = await Dns.GetHostAddressesAsync(relay[..colon], ct);
        var a = addrs.FirstOrDefault(x => x.AddressFamily == AddressFamily.InterNetwork) ?? addrs.FirstOrDefault();
        return a == null ? null : new IPEndPoint(a, port);
    }
}
