// Crimson Desert Multiplayer launcher. SPDX-License-Identifier: GPL-3.0-only
using System.Diagnostics;
using System.Net.Http;
using System.Text;
using System.Text.Json;
using System.Text.RegularExpressions;

namespace Cdmp.Launcher;

/// <summary>
/// "Send logs": cdmp.log, the probe's cdmp_report.txt and cdmp.ini from bin64 go to
/// cdmp.breakneckhosting.com/api/report (tools/reports/cdmp_reports.py), which saves them
/// and posts them to the staff channel. Until now testers had to upload logs to Google
/// Drive and paste a link in a Nexus comment.
/// </summary>
internal static partial class Reports
{
    public const string Url = MainForm.SiteUrl + "/api/report";
    private const int MaxLog = 800 * 1024;   // the end of the log: the session that went wrong
    private const int MaxOther = 100 * 1024;

    // Same alphabet as RoomCode; the room code works like a password.
    [GeneratedRegex(@"\b[0-9A-HJKMNP-TV-Z]{4}-[0-9A-HJKMNP-TV-Z]{4}-[0-9A-HJKMNP-TV-Z]{4}-[0-9A-HJKMNP-TV-Z]{4}\b")]
    private static partial Regex DashedCode();
    [GeneratedRegex(@"(?im)^(\s*room\s*=).*$")]
    private static partial Regex IniRoom();

    /// <summary>The text of one file, its end kept if it is long, with room codes removed.</summary>
    public static string? ReadTail(string path, int max)
    {
        try
        {
            using var fs = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete);
            if (fs.Length > max) fs.Seek(-max, SeekOrigin.End);
            using var sr = new StreamReader(fs, Encoding.UTF8, detectEncodingFromByteOrderMarks: true);
            return Scrub(sr.ReadToEnd());
        }
        catch (IOException) { return null; }
        catch (UnauthorizedAccessException) { return null; }
    }

    public static string Scrub(string text) => DashedCode().Replace(IniRoom().Replace(text, "$1 <removed>"), "<room code>");

    /// <summary>The JSON body; null when there is nothing to send.</summary>
    public static string? Build(string? bin, string name, string contact, string note, string version)
    {
        var files = new Dictionary<string, string>();
        string? game = null;
        if (bin != null)
        {
            foreach (var (file, max) in new[] { ("cdmp.log", MaxLog), ("cdmp_report.txt", MaxOther), ("cdmp.ini", MaxOther) })
            {
                if (ReadTail(Path.Combine(bin, file), max) is { } t) files[file] = t;
            }
            try { game = FileVersionInfo.GetVersionInfo(Path.Combine(bin, Game.Exe)).FileVersion?.Trim(); } catch { }
        }
        if (files.Count == 0 && note.Trim().Length == 0) return null;
        return JsonSerializer.Serialize(new { version, name, contact, note, game, files });
    }

    /// <summary>Sends it; the report number, or throws with a message for the player.</summary>
    public static async Task<int> SendAsync(string body, HttpClient? http = null, string url = Url)
    {
        using var own = http == null ? new HttpClient { Timeout = TimeSpan.FromSeconds(60) } : null;
        var client = http ?? own!;
        using var content = new StringContent(body, Encoding.UTF8, "application/json");
        using var res = await client.PostAsync(url, content).ConfigureAwait(false);
        var text = await res.Content.ReadAsStringAsync().ConfigureAwait(false);
        int id = 0;
        string? error = null;
        try
        {
            using var doc = JsonDocument.Parse(text);
            if (doc.RootElement.TryGetProperty("id", out var i)) id = i.GetInt32();
            if (doc.RootElement.TryGetProperty("error", out var e)) error = e.GetString();
        }
        catch (JsonException) { }
        if (!res.IsSuccessStatusCode || id <= 0)
            throw new InvalidOperationException(error ?? $"the server answered {(int)res.StatusCode}");
        return id;
    }
}

/// <summary>Asks what went wrong and who to answer before sending.</summary>
internal sealed class SendLogsDialog : Form
{
    public readonly TextBox Note = new() { Multiline = true, Width = 420, Height = 110, ScrollBars = ScrollBars.Vertical };
    public readonly TextBox Contact = new() { Width = 420 };

    public SendLogsDialog(string contact)
    {
        Text = "Send logs";
        FormBorderStyle = FormBorderStyle.FixedDialog;
        MaximizeBox = MinimizeBox = false;
        StartPosition = FormStartPosition.CenterParent;
        BackColor = Theme.Ground;
        ForeColor = Theme.Ink;
        Font = Theme.Body;
        AutoSize = true;
        AutoSizeMode = AutoSizeMode.GrowAndShrink;
        Contact.Text = contact;
        var send = new Button { Text = "Send", Tag = "primary", Width = 100, Height = 30, DialogResult = DialogResult.OK };
        var cancel = new Button { Text = "Cancel", Width = 100, Height = 30, DialogResult = DialogResult.Cancel };
        var root = new FlowLayoutPanel { FlowDirection = FlowDirection.TopDown, AutoSize = true, Padding = new Padding(16), WrapContents = false };
        Label L(string t, bool muted = false) => new() { Text = t, AutoSize = true, MaximumSize = new Size(420, 0), ForeColor = muted ? Theme.Muted : Theme.Ink, Margin = new Padding(0, 8, 0, 3) };
        root.Controls.Add(L("What went wrong? Who hosted, and what did each of you see?"));
        root.Controls.Add(Note);
        root.Controls.Add(L("Your Nexus or Discord name, so we can answer (optional):"));
        root.Controls.Add(Contact);
        root.Controls.Add(L("Sends cdmp.log, cdmp_report.txt and cdmp.ini from the game folder. Room codes are removed. " +
                            "Best: both players send logs from the same session.", muted: true));
        var buttons = new FlowLayoutPanel { AutoSize = true, Margin = new Padding(0, 10, 0, 0) };
        buttons.Controls.AddRange([send, cancel]);
        root.Controls.Add(buttons);
        Controls.Add(root);
        AcceptButton = null;   // Enter makes new lines in the note
        CancelButton = cancel;
        Theme.Apply(this);
        HandleCreated += (_, _) => Theme.DarkTitleBar(this);
    }
}
