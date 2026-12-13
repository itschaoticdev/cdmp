#pragma once
// The last-exit marker (cdmp_last_exit.txt next to cdmp.log). While the mod
// runs it says "clean=0" with the uptime and the last co-op state, rewritten
// now and then; a clean exit rewrites it with "clean=1". At the next start a
// marker still saying clean=0 means the previous run ended without a clean
// exit (crash, hang killed, power loss), and the log says so. Text format,
// one key=value per line, unknown keys ignored. Pure logic, unit-tested; the
// file handling is in src/mod/exit_marker.cpp.

#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>
#include <string_view>

namespace cdmp::exit_marker {

inline constexpr std::string_view kMagic = "cdmp-exit 1";

struct Marker {
    bool clean = false;
    uint64_t uptime_s = 0;
    std::string state;    // the last co-op state seen ("connected to 'Bob' as guest, ...")
    std::string version;  // the mod's version line
    std::string started;  // local time the run started, "2026-11-30 15:00:00"
    uint32_t faults = 0;  // Fault lines crash_log wrote in that run
    std::string last_fault;  // 0.5.99: where the last one was ("CharacterCreator.asi+0x604F0 (another mod)")
};

// Keeps a value on one line.
inline std::string one_line(std::string_view v, size_t max = 200) {
    std::string out;
    for (char c : v.substr(0, max)) out += (c == '\r' || c == '\n') ? ' ' : c;
    return out;
}

// Writes the marker into buf without allocating (the clean exit is written
// at process exit, src/mod/last_exit.cpp); the strings must already be one
// line each (one_line). Returns the length, or 0 if it does not fit.
inline size_t format_to(const Marker& m, char* buf, size_t n) {
    const int w = std::snprintf(buf, n,
                                "%.*s\nclean=%d\nuptime_s=%llu\nfaults=%u\nstarted=%s\nversion=%s\nstate=%s\n"
                                "last_fault=%s\n",
                                static_cast<int>(kMagic.size()), kMagic.data(), m.clean ? 1 : 0,
                                static_cast<unsigned long long>(m.uptime_s), m.faults, m.started.c_str(),
                                m.version.c_str(), m.state.c_str(), m.last_fault.c_str());
    return w > 0 && static_cast<size_t>(w) < n ? static_cast<size_t>(w) : 0;
}

inline std::string format(const Marker& m) {
    Marker c = m;
    c.started = one_line(m.started);
    c.version = one_line(m.version);
    c.state = one_line(m.state);
    c.last_fault = one_line(m.last_fault, 120);
    std::string s(1024, '\0');
    s.resize(format_to(c, s.data(), s.size()));
    return s;
}

// nullopt unless it starts with the magic line.
inline std::optional<Marker> parse(std::string_view text) {
    if (!text.starts_with(kMagic)) return std::nullopt;
    Marker m;
    bool has_clean = false;
    size_t at = 0;
    while (at < text.size()) {
        size_t nl = text.find('\n', at);
        if (nl == std::string_view::npos) nl = text.size();
        std::string_view line = text.substr(at, nl - at);
        at = nl + 1;
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        const size_t eq = line.find('=');
        if (eq == std::string_view::npos) continue;
        const std::string_view k = line.substr(0, eq), v = line.substr(eq + 1);
        const auto num = [&] {
            uint64_t n = 0;
            for (char c : v) {
                if (c < '0' || c > '9' || n > 1'000'000'000'000ull) return n;
                n = n * 10 + static_cast<uint64_t>(c - '0');
            }
            return n;
        };
        if (k == "clean") {
            m.clean = v == "1";
            has_clean = true;
        } else if (k == "uptime_s") {
            m.uptime_s = num();
        } else if (k == "faults") {
            m.faults = static_cast<uint32_t>(num() > 1000000 ? 1000000 : num());
        } else if (k == "started") {
            m.started = one_line(v);
        } else if (k == "version") {
            m.version = one_line(v);
        } else if (k == "state") {
            m.state = one_line(v);
        } else if (k == "last_fault") {
            m.last_fault = one_line(v, 120);
        }
    }
    if (!has_clean) return std::nullopt;
    return m;
}

// "1 h 02 m", "3 m 05 s", "42 s".
inline std::string duration(uint64_t s) {
    char b[48];
    if (s >= 3600) {
        std::snprintf(b, sizeof b, "%llu h %02llu m", static_cast<unsigned long long>(s / 3600),
                      static_cast<unsigned long long>(s / 60 % 60));
    } else if (s >= 60) {
        std::snprintf(b, sizeof b, "%llu m %02llu s", static_cast<unsigned long long>(s / 60),
                      static_cast<unsigned long long>(s % 60));
    } else {
        std::snprintf(b, sizeof b, "%llu s", static_cast<unsigned long long>(s));
    }
    return b;
}

// The line for the log at the next start; "" when the last exit was clean
// (or there is no marker: a first run, or a version without markers).
inline std::string unclean_note(const std::optional<Marker>& m) {
    if (!m || m->clean) return {};
    std::string s = "previous run did not exit cleanly (ran at least " + duration(m->uptime_s) + ", last state " +
                    (m->state.empty() ? std::string("unknown") : m->state);
    if (m->faults) s += ", " + std::to_string(m->faults) + " fault line(s) logged";
    if (m->faults && !m->last_fault.empty()) s += ", the last in " + m->last_fault;
    if (!m->started.empty()) s += ", started " + m->started;
    if (!m->version.empty()) s += ", " + m->version;
    return s + ")";
}

}  // namespace cdmp::exit_marker
