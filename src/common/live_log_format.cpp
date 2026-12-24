#include "common/live_log_format.h"

#include <algorithm>
#include <cstdio>

namespace cdmp::live {
namespace {

bool is_word(unsigned char c) {
    return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_' || c >= 0x80;
}
// Room code alphabet: 0-9 A-Z without I L O U.
bool in_alphabet(unsigned char c) {
    return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z' && c != 'I' && c != 'L' && c != 'O' && c != 'U');
}
bool past_f(unsigned char c) { return c >= 'G' && c <= 'Z'; }

bool boundary_before(const std::string& s, size_t i) { return i == 0 || !is_word(static_cast<unsigned char>(s[i - 1])); }
bool boundary_after(const std::string& s, size_t end) {
    return end >= s.size() || !is_word(static_cast<unsigned char>(s[end]));
}

// Length of the room code starting at i (19 dashed, 16 undashed), or 0.
size_t code_at(const std::string& s, size_t i) {
    if (!boundary_before(s, i)) return 0;
    auto c = [&](size_t k) { return static_cast<unsigned char>(s[k]); };
    if (i + 19 <= s.size()) {
        bool ok = true;
        for (size_t k = 0; k < 19 && ok; ++k) {
            ok = (k % 5 == 4) ? c(i + k) == '-' : in_alphabet(c(i + k));
        }
        if (ok && boundary_after(s, i + 19)) return 19;
    }
    if (i + 16 <= s.size()) {
        bool ok = true, letter = false;
        for (size_t k = 0; k < 16 && ok; ++k) {
            ok = in_alphabet(c(i + k));
            letter = letter || past_f(c(i + k));
        }
        if (ok && letter && boundary_after(s, i + 16)) return 16;
    }
    return 0;
}

// Length of the valid UTF-8 sequence at s[i], or 0.
size_t utf8_len(std::string_view s, size_t i) {
    const auto b0 = static_cast<unsigned char>(s[i]);
    if (b0 < 0x80) return 1;
    size_t n = 0;
    uint32_t cp = 0;
    if (b0 >= 0xC2 && b0 <= 0xDF) n = 2, cp = b0 & 0x1F;
    else if (b0 >= 0xE0 && b0 <= 0xEF) n = 3, cp = b0 & 0x0F;
    else if (b0 >= 0xF0 && b0 <= 0xF4) n = 4, cp = b0 & 0x07;
    else return 0;
    if (i + n > s.size()) return 0;
    for (size_t k = 1; k < n; ++k) {
        const auto b = static_cast<unsigned char>(s[i + k]);
        if ((b & 0xC0) != 0x80) return 0;
        cp = cp << 6 | (b & 0x3F);
    }
    if ((n == 3 && cp < 0x800) || (n == 4 && (cp < 0x10000 || cp > 0x10FFFF)) || (cp >= 0xD800 && cp <= 0xDFFF)) {
        return 0;
    }
    return n;
}

// Valid UTF-8, control characters out (tab kept; newlines kept if asked).
std::string fix_text(std::string_view s, size_t max_bytes, bool keep_newlines) {
    std::string out;
    out.reserve(std::min(s.size(), max_bytes));
    for (size_t i = 0; i < s.size();) {
        const size_t n = utf8_len(s, i);
        if (n == 0) {
            if (out.size() + 1 > max_bytes) break;
            out.push_back('?');
            ++i;
            continue;
        }
        if (out.size() + n > max_bytes) break;
        const auto c = static_cast<unsigned char>(s[i]);
        if (n == 1 && (c < 0x20 || c == 0x7F)) {
            if (c == '\t' || (keep_newlines && (c == '\n' || c == '\r'))) out.push_back(static_cast<char>(c));
            ++i;
            continue;
        }
        out.append(s.substr(i, n));
        i += n;
    }
    return out;
}

void json_field(std::string& out, const char* key, std::string_view value, bool comma = true) {
    if (comma) out.push_back(',');
    out.push_back('"');
    out.append(key);
    out.append("\":\"");
    json_escape_append(out, value);
    out.push_back('"');
}

}  // namespace

void scrub_room_codes(std::string& s) {
    static constexpr std::string_view kMark = "<room code>";
    std::string out;
    bool changed = false;
    size_t last = 0;
    for (size_t i = 0; i < s.size();) {
        const size_t n = in_alphabet(static_cast<unsigned char>(s[i])) ? code_at(s, i) : 0;
        if (!n) {
            ++i;
            continue;
        }
        if (!changed) out.reserve(s.size());
        changed = true;
        out.append(s, last, i - last);
        out.append(kMark);
        i += n;
        last = i;
    }
    if (!changed) return;
    out.append(s, last, std::string::npos);
    s = std::move(out);
}

std::string clean_line(std::string_view s, size_t max_bytes) { return fix_text(s, max_bytes, false); }

void json_escape_append(std::string& out, std::string_view s) {
    for (const char ch : s) {
        const auto c = static_cast<unsigned char>(ch);
        switch (c) {
            case '"': out.append("\\\""); break;
            case '\\': out.append("\\\\"); break;
            case '\n': out.append("\\n"); break;
            case '\r': out.append("\\r"); break;
            case '\t': out.append("\\t"); break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof buf, "\\u%04x", c);
                    out.append(buf);
                } else {
                    out.push_back(ch);
                }
        }
    }
}

std::string live_body(const Header& h, const std::vector<std::string>& lines, uint64_t dropped) {
    std::string out;
    size_t total = 128 + h.name.size() + h.version.size();
    for (const auto& l : lines) total += l.size() + 4;
    out.reserve(total);
    out.push_back('{');
    json_field(out, "session", h.session, false);
    json_field(out, "version", h.version);
    json_field(out, "role", h.role);
    json_field(out, "name", h.name);
    out.append(",\"dropped\":");
    out.append(std::to_string(dropped));
    out.append(",\"lines\":[");
    for (size_t i = 0; i < lines.size(); ++i) {
        if (i) out.push_back(',');
        out.push_back('"');
        json_escape_append(out, lines[i]);
        out.push_back('"');
    }
    out.append("]}");
    return out;
}

std::string crash_report_body(std::string_view version, std::string_view name, std::string_view game,
                              std::string_view log_text, size_t max_bytes) {
    std::string_view tail = log_text;
    bool cut = false;
    if (tail.size() > max_bytes) {
        tail = tail.substr(tail.size() - max_bytes);
        const size_t nl = tail.find('\n');
        if (nl != std::string_view::npos) tail = tail.substr(nl + 1);
        cut = true;
    }
    std::string text = fix_text(tail, max_bytes, true);
    scrub_room_codes(text);
    if (cut) text.insert(0, "[earlier lines cut: the log was too long]\r\n");
    std::string out;
    out.reserve(text.size() + 512);
    out.push_back('{');
    json_field(out, "version", fix_text(version, 32, false), false);
    json_field(out, "name", fix_text(name, 40, false));
    json_field(out, "contact", "");
    json_field(out, "note", "auto crash upload: the mod sent the log of the last session, which ended in a crash");
    json_field(out, "game", fix_text(game, 40, false));
    out.append(",\"files\":{\"cdmp.log\":\"");
    json_escape_append(out, text);
    out.append("\"}}");
    return out;
}

std::string quit_crash_mod(std::string_view t) {
    const size_t clean = t.rfind("marked as a clean exit");
    if (clean == std::string_view::npos) return {};
    size_t fault = t.rfind("] Fault 0x");
    const size_t f2 = t.rfind(" Fault 0x");
    if (fault == std::string_view::npos || (f2 != std::string_view::npos && f2 > fault)) fault = f2;
    if (fault == std::string_view::npos || fault < clean) return {};
    size_t eol = t.find('\n', fault);
    if (eol == std::string_view::npos) eol = t.size();
    const std::string_view line = t.substr(fault, eol - fault);
    if (line.find("in another mod") == std::string_view::npos) return {};
    const size_t at = line.find(" at ");
    if (at == std::string_view::npos) return {};
    const size_t name = at + 4, plus = line.find("+0x", name);
    if (plus == std::string_view::npos || plus - name > 80) return {};
    return std::string(line.substr(name, plus - name));
}

namespace {
// "[hh:mm:ss" at the start of the line holding `at`, in seconds; -1 if there is none.
int line_seconds(std::string_view t, size_t at) {
    const size_t nl = t.rfind('\n', at);
    const size_t b = nl == std::string_view::npos ? 0 : nl + 1;
    if (b + 9 > t.size() || t[b] != '[' || t[b + 3] != ':' || t[b + 6] != ':') return -1;
    int v[3];
    for (int i = 0; i < 3; ++i) {
        const char h = t[b + 1 + 3 * i], l = t[b + 2 + 3 * i];
        if (h < '0' || h > '9' || l < '0' || l > '9') return -1;
        v[i] = (h - '0') * 10 + (l - '0');
    }
    return v[0] * 3600 + v[1] * 60 + v[2];
}
}  // namespace

std::string stop_crash_mod(std::string_view t) {
    if (t.find("marked as a clean exit") != std::string_view::npos) return {};
    const size_t fault = t.rfind(" Fault 0x");
    if (fault == std::string_view::npos) return {};
    const std::string_view line = t.substr(fault, t.find('\n', fault) - fault);
    if (line.find("in another mod") == std::string_view::npos) return {};
    const size_t at = line.find(" at ");
    const size_t plus = at == std::string_view::npos ? at : line.find("+0x", at);
    if (plus == std::string_view::npos || plus - at > 84) return {};
    // The last line with a time (a cut-off last line has none).
    const int from = line_seconds(t, fault);
    int to = -1;
    for (size_t p = t.size(); p > fault && to < 0;) {
        to = line_seconds(t, p - 1);
        const size_t nl = t.rfind('\n', p - 1);
        if (nl == std::string_view::npos) break;
        p = nl;
    }
    if (from < 0 || to < 0 || (to - from + 86400) % 86400 > 5) return {};
    return std::string(line.substr(at + 4, plus - at - 4));
}

bool log_shows_crash(std::string_view t) {
    if (t.find("Game error: \"[Crash]") != std::string_view::npos) return true;
    if (!quit_crash_mod(t).empty()) return false;  // another mod, after the game started quitting
    size_t fault = t.rfind("] Fault 0x");
    const size_t f2 = t.rfind(" Fault 0x");
    if (fault == std::string_view::npos || (f2 != std::string_view::npos && f2 > fault)) fault = f2;
    if (fault == std::string_view::npos) return false;
    // A fault the game (or another mod) handled, then a normal quit (visao 12-06: a fault in
    // another .asi, then "marked as a clean exit"): not a crash.
    const size_t clean = t.rfind("marked as a clean exit");
    return clean == std::string_view::npos || clean < fault;
}

std::string game_version_in_log(std::string_view t) {
    static constexpr std::string_view kKey = "Host version: ";
    const size_t at = t.find(kKey);
    if (at == std::string_view::npos) return {};
    size_t i = at + kKey.size(), end = i;
    while (end < t.size() && end - i < 24 && ((t[end] >= '0' && t[end] <= '9') || t[end] == '.')) ++end;
    return std::string(t.substr(i, end - i));
}

uint64_t fnv1a(std::string_view s) {
    uint64_t h = 1469598103934665603ull;
    for (const char c : s) {
        h ^= static_cast<unsigned char>(c);
        h *= 1099511628211ull;
    }
    return h;
}

uint32_t next_backoff_ms(uint32_t current_ms) {
    if (current_ms < 3000) return 3000;
    return std::min<uint32_t>(current_ms * 2, 60000);
}

void LineQueue::push(std::string line) {
    bytes_ += line.size();
    q_.push_back(std::move(line));
    trim();
}

std::vector<std::string> LineQueue::take(size_t max_lines, size_t max_bytes) {
    std::vector<std::string> out;
    size_t used = 0;
    while (!q_.empty() && out.size() < max_lines) {
        const size_t n = q_.front().size() + 4;
        if (!out.empty() && used + n > max_bytes) break;
        used += n;
        bytes_ -= q_.front().size();
        out.push_back(std::move(q_.front()));
        q_.pop_front();
    }
    return out;
}

void LineQueue::put_back(std::vector<std::string> lines) {
    for (auto it = lines.rbegin(); it != lines.rend(); ++it) {
        bytes_ += it->size();
        q_.push_front(std::move(*it));
    }
    trim();
}

void LineQueue::clear() {
    q_.clear();
    bytes_ = 0;
}

void LineQueue::set_cap(size_t cap_bytes) {
    cap_ = cap_bytes;
    trim();
}

void LineQueue::trim() {
    while (bytes_ > cap_ && !q_.empty()) {
        bytes_ -= q_.front().size();
        q_.pop_front();
        ++dropped_;
    }
}

}  // namespace cdmp::live
