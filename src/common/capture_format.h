#pragma once
// Pure parts of "capture on request" (mod/capture_upload.cpp, tools/reports/cdmp_reports.py):
// the server can ask one player's mod to record this session's packets (the sniffer's
// cdmp_packets_*.bin) and send them, compressed, at the next start. Kody 12-15: "make it so we
// can get these" - before, a player had to set [sniffer] record=1 (the launcher rewrites cdmp.ini
// at every Start, so it never stuck) and zip and attach a 50-100 MB file.
//
// GET  /api/capture/want?name=..&role=..&build=..&version=.. -> {"ok":true,"record":true,"ticket":"<32 hex>"}
//      or {"ok":true,"record":false}. Only players named in the server's capture_rules.json get a ticket.
// POST /api/capture?ticket=..&part=N&of=M&raw=R  body = one compressed frame (see below), N < M.
//      200 {"ok":true,"done":bool}; 403/404 = ticket unknown or expired (give up); anything else = try later.
//
// The .bin is cut into blocks of kBlockBytes; each block is compressed alone (Windows LZMS) and
// sent as one part: "CDZ1" u32 index u32 count u32 raw_len u32 comp_len, then comp_len bytes.
// The server joins the parts in order into capture.cdz; capture_unpack.py turns that back into the .bin.
// No Windows, no network here: unit-tested in tests/tests.cpp.

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <string>
#include <string_view>

namespace cdmp::capture {

inline constexpr size_t kBlockBytes = 8u * 1024 * 1024;        // raw bytes per part
inline constexpr size_t kMaxPartBody = 9u * 1024 * 1024;       // server: body <= 9 MB
inline constexpr uint64_t kMaxCaptureBytes = 600ull << 20;     // bigger captures are not sent
inline constexpr uint32_t kMaxParts = 80;                      // server: of <= 80
inline constexpr size_t kTicketLen = 32;
inline constexpr char kMagic[4] = {'C', 'D', 'Z', '1'};
inline constexpr size_t kFrameHeader = 20;

inline bool valid_ticket(std::string_view t) {
    if (t.size() != kTicketLen) return false;
    for (const char c : t)
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    return true;
}

struct Want {
    bool record = false;
    std::string ticket;  // valid_ticket() when record
};

// The server's answer to /api/capture/want. Anything odd = don't record.
inline Want parse_want(std::string_view body) {
    Want w;
    auto value_after = [&](std::string_view key) -> std::string_view {
        const size_t k = body.find(key);
        if (k == std::string_view::npos) return {};
        size_t at = body.find(':', k + key.size());
        if (at == std::string_view::npos) return {};
        ++at;
        while (at < body.size() && (body[at] == ' ' || body[at] == '\t')) ++at;
        return body.substr(at);
    };
    const std::string_view rec = value_after("\"record\"");
    if (rec.substr(0, 4) != "true") return w;
    std::string_view t = value_after("\"ticket\"");
    if (t.empty() || t[0] != '"') return w;
    t.remove_prefix(1);
    const size_t end = t.find('"');
    if (end == std::string_view::npos || !valid_ticket(t.substr(0, end))) return w;
    w.record = true;
    w.ticket = std::string(t.substr(0, end));
    return w;
}

// Query-string value: A-Z a-z 0-9 - _ . ~ kept, the rest %XX (UTF-8 bytes).
inline std::string url_encode(std::string_view s) {
    static const char* kHex = "0123456789ABCDEF";
    std::string out;
    for (const unsigned char c : s) {
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_' ||
            c == '.' || c == '~') {
            out += static_cast<char>(c);
        } else {
            out += '%';
            out += kHex[c >> 4];
            out += kHex[c & 15];
        }
    }
    return out;
}

inline uint32_t part_count(uint64_t file_bytes) {
    if (file_bytes == 0) return 0;
    return static_cast<uint32_t>((file_bytes + kBlockBytes - 1) / kBlockBytes);
}

inline void put_u32(std::string& out, uint32_t v) {
    for (int i = 0; i < 4; ++i) out += static_cast<char>((v >> (8 * i)) & 0xFF);
}

inline std::string frame_header(uint32_t index, uint32_t count, uint32_t raw_len, uint32_t comp_len) {
    std::string h(kMagic, 4);
    put_u32(h, index);
    put_u32(h, count);
    put_u32(h, raw_len);
    put_u32(h, comp_len);
    return h;
}

struct Frame {
    uint32_t index, count, raw_len, comp_len;
};

inline std::optional<Frame> parse_frame_header(std::string_view b) {
    if (b.size() < kFrameHeader || std::memcmp(b.data(), kMagic, 4) != 0) return std::nullopt;
    auto u32 = [&](size_t at) {
        uint32_t v = 0;
        for (int i = 0; i < 4; ++i) v |= static_cast<uint32_t>(static_cast<unsigned char>(b[at + i])) << (8 * i);
        return v;
    };
    Frame f{u32(4), u32(8), u32(12), u32(16)};
    if (f.count == 0 || f.index >= f.count || f.raw_len > kBlockBytes) return std::nullopt;
    return f;
}

// GET /api/capture/status?ticket=.. -> {"ok":true,"have":[0,1,2]}: the parts the server already has,
// so an upload cut off (game closed, connection lost) goes on where it stopped. Bit i of the
// result = part i is there (parts < 64 only; later ones are just sent again).
inline uint64_t parse_have(std::string_view body) {
    uint64_t have = 0;
    const size_t k = body.find("\"have\"");
    if (k == std::string_view::npos) return 0;
    size_t at = body.find('[', k);
    const size_t end = at == std::string_view::npos ? at : body.find(']', at);
    if (end == std::string_view::npos) return 0;
    uint32_t v = 0;
    bool digits = false;
    for (++at; at <= end; ++at) {
        const char c = body[at];
        if (c >= '0' && c <= '9') {
            v = v * 10 + static_cast<uint32_t>(c - '0');
            digits = true;
            if (v > 100000) return have;
        } else {
            if (digits && v < 64) have |= uint64_t{1} << v;
            v = 0;
            digits = false;
        }
    }
    return have;
}

// "<ticket>\n<asked|own>\n" next to cdmp_packets_<stamp>.bin, as cdmp_packets_<stamp>.ticket.
// asked = recorded only because the server asked: the files are deleted once sent.
// own   = the player had [sniffer] record=1 anyway: their files stay.
inline std::string ticket_file_text(std::string_view ticket, bool asked) {
    return std::string(ticket) + "\n" + (asked ? "asked" : "own") + "\n";
}

struct TicketFile {
    std::string ticket;
    bool asked = true;
};

inline std::optional<TicketFile> parse_ticket_file(std::string_view s) {
    const size_t nl = s.find('\n');
    std::string_view t = s.substr(0, nl);
    while (!t.empty() && (t.back() == '\r' || t.back() == ' ')) t.remove_suffix(1);
    if (!valid_ticket(t)) return std::nullopt;
    TicketFile f;
    f.ticket = std::string(t);
    f.asked = nl == std::string_view::npos || s.substr(nl + 1, 3) != "own";
    return f;
}

}  // namespace cdmp::capture
