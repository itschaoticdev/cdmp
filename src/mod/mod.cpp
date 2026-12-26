#include "mod/mod.h"

#include <cmath>
#include <cstring>
#include <exception>
#include <memory>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "build_id.h"
#include "common/client_session.h"
#include "common/clock.h"
#include <random>
#include "common/friend2_rules.h"
#include "common/party.h"
#include "common/dual_path.h"
#include "common/relay_transport.h"
#include "common/room_code.h"
#include "common/single_game.h"
#include "common/traffic_stats.h"
#include "common/transport.h"
#include "common/udp.h"
#include "common/update_manifest.h"
#include "mod/config.h"
#include "common/overlay_guard.h"
#include "mod/crash_log.h"
#include "mod/freeze_watch.h"
#include "mod/last_exit.h"
#include "mod/live_log.h"
#include "mod/capture_upload.h"
#include "mod/room_announce.h"
#include "mod/updater.h"
#include "mod/game/game_errors.h"
#include "mod/game/offsets.h"
#include "mod/game/player_reader.h"
#include "mod/game/safe_memory.h"
#include "mod/log.h"
#include "mod/other_games.h"
#include "mod/net/menu_pause.h"
#include "mod/net/quest_link.h"
#include "mod/net/voice_chat.h"
#include "mod/net/coop.h"
#include "mod/net/loop_timing.h"
#include "mod/net/aggro_test.h"
#include "mod/net/attack_probe.h"
#include "mod/net/enemy_relay.h"
#include "mod/net/horse_diag.h"
#include "mod/net/local_capture.h"
#include "mod/net/guest_hits.h"
#include "mod/net/loot_twin.h"
#include "mod/net/learnt_store.h"
#include "mod/net/native_suppress.h"
#include "mod/net/piece4_test.h"
#include "mod/net/second_friend.h"
#include "mod/net/two_friends_test.h"
#include "mod/net/player_hits.h"
#include "mod/net/puppet_minimap.h"
#include "mod/net/remote_puppet.h"
#include "mod/net/steam_transport.h"
#include "mod/net/time_sync.h"
#include "mod/net/troc_sniffer.h"
#include "mod/render/dx12_hook.h"
#include "mod/render/hud.h"

#pragma comment(lib, "version.lib")

#include <windows.h>
#include <tlhelp32.h>

namespace cdmp {
namespace {

// 0.5.114: size and fnv1a of a mod's file (its first mod_list::kHashBytes), for the co-op mod comparison.
bool hash_mod_file(const wchar_t* path, uint32_t& size, uint32_t& hash) {
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER li{};
    GetFileSizeEx(f, &li);
    size = static_cast<uint32_t>(std::min<int64_t>(li.QuadPart, 0xFFFFFFFFll));
    hash = 2166136261u;
    std::vector<uint8_t> buf(1 << 20);
    size_t total = 0;
    DWORD got = 0;
    while (total < mod_list::kHashBytes && ReadFile(f, buf.data(), static_cast<DWORD>(buf.size()), &got, nullptr) &&
           got > 0) {
        hash = mod_list::fnv1a(std::span<const uint8_t>(buf.data(), got), hash);
        total += got;
    }
    CloseHandle(f);
    return true;
}

// 0.5.46: the other mods in the game (names only), so a crash can be matched with them
// (Azero273 + rkc10 12-07: a skill on the other player's character had no data here).
// 0.5.114: the .asi mods and proxy DLLs also go to co-op (mod_list.h), compared with the other player's.
void log_other_mods() {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, GetCurrentProcessId());
    if (snap == INVALID_HANDLE_VALUE) return;
    // 0.5.66: every .asi (no cap: LA_Luka runs 24, the old cap was 40 names), and the DLLs loaded from the
    // game's own folder: ReShade/RenoDX (dxgi.dll), second ASI loaders (version.dll, dinput8.dll) and
    // the game's own DLLs never showed in the logs before.
    wchar_t exe[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::wstring dir = exe;
    dir = dir.substr(0, dir.find_last_of(L"\\/") + 1);
    auto lower = [](std::wstring v) {
        for (auto& ch : v) ch = static_cast<wchar_t>(towlower(ch));
        return v;
    };
    const std::wstring ldir = lower(dir);
    auto narrow = [](const std::wstring& w) {
        std::string out;
        for (wchar_t ch : w) out += ch < 128 ? static_cast<char>(ch) : '?';
        return out;
    };
    std::string asi, dlls;
    int n = 0, nd = 0;
    std::vector<mod_list::Entry> mods;
    auto add_mod = [&](const MODULEENTRY32W& m) {
        mod_list::Entry e;
        e.name = mod_list::clean_name(narrow(m.szModule));
        if (e.name.empty() || mods.size() >= mod_list::kMaxEntries) return;
        hash_mod_file(m.szExePath, e.size, e.hash);
        mods.push_back(std::move(e));
    };
    MODULEENTRY32W me{};
    me.dwSize = sizeof me;
    for (BOOL ok = Module32FirstW(snap, &me); ok; ok = Module32NextW(snap, &me)) {
        std::wstring name = me.szModule;
        if (name.size() < 4) continue;
        const std::wstring ext = lower(name.substr(name.size() - 4));
        if (ext == L".asi") {
            if (_wcsicmp(name.c_str(), L"cdmp.asi") == 0) continue;
            asi += (n++ ? ", " : "") + narrow(name);
            add_mod(me);
        } else if (lower(me.szExePath).rfind(ldir, 0) == 0 && ext != L".exe" &&
                   _wcsicmp(name.c_str(), update::kCoreName) != 0) {  // cdmp-core.dll: this mod
            std::wstring rel = std::wstring(me.szExePath).substr(dir.size());
            dlls += (nd++ ? ", " : "") + narrow(rel);
            if (mod_list::is_proxy_dll(mod_list::clean_name(narrow(name)))) add_mod(me);
        }
    }
    CloseHandle(snap);
    log::info("Mods: {} other .asi mod(s) loaded{}{}", n, n ? ": " : "", asi);
    log::info("Mods: {} DLL(s) loaded from the game folder{}{}", nd, nd ? ": " : "", dlls);
    net::coop_set_local_mods(std::move(mods));
}

std::wstring module_path(HMODULE module);
std::string narrow(const std::wstring& w);

// 12-09 (DARKL): after adding QuestsToDo.asi (their 20th mod) the game closed at the title screen four times in a
// row, with no fault of ours, and they kept restarting. Runs that ended uncleanly before the world are counted
// (cdmp_prestart_fails.txt); on the 3rd in a row (and every 5th after) a message names the newest other .asi in
// the game folder - the usual cause. Reaching the world, or a clean exit, resets the count.
void check_prestart_crashes(const std::wstring& dir, const std::string& previous_exit) {
    const std::wstring file = dir + L"cdmp_prestart_fails.txt";
    int n = 0;
    if (previous_exit.find(", not in world") != std::string::npos) {
        if (FILE* f = _wfopen(file.c_str(), L"r")) {
            if (std::fscanf(f, "%d", &n) != 1) n = 0;
            std::fclose(f);
        }
        ++n;
    }
    if (FILE* f = _wfopen(file.c_str(), L"w")) {
        std::fprintf(f, "%d\n", n);
        std::fclose(f);
    }
    if (n < 3 || (n != 3 && n % 5 != 0)) return;
    // The newest other .asi (by its last change) in the game folder.
    std::wstring newest;
    FILETIME newest_t{};
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((dir + L"*.asi").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (_wcsicmp(fd.cFileName, L"cdmp.asi") == 0) continue;
            if (newest.empty() || CompareFileTime(&fd.ftLastWriteTime, &newest_t) > 0) {
                newest = fd.cFileName;
                newest_t = fd.ftLastWriteTime;
            }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    log::warn("Start-up: the game closed before reaching the world {} times in a row (no fault of the mod logged); "
              "the newest other mod here is {}", n, newest.empty() ? std::string("(none)") : narrow(newest));
    if (newest.empty()) return;
    auto* text = new std::wstring(
        L"Crimson Desert closed before reaching the world the last " + std::to_wstring(n) +
        L" times.\n\nThe newest mod in the game folder is " + newest +
        L". A mod added recently is the usual cause: move it out of the bin64 folder and start the game again.\n\n"
        L"(Crimson Desert Multiplayer)");
    CloseHandle(CreateThread(
        nullptr, 0,
        [](LPVOID p) -> DWORD {
            std::unique_ptr<std::wstring> t(static_cast<std::wstring*>(p));
            MessageBoxW(nullptr, t->c_str(), L"Crimson Desert Multiplayer",
                        MB_OK | MB_ICONWARNING | MB_SETFOREGROUND | MB_TOPMOST);
            return 0;
        },
        text, 0, nullptr));
}

// The file is a CDMP build (every version since 0.3 logs this banner).
bool is_cdmp_file(const std::wstring& path) {
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size{};
    std::string data;
    if (GetFileSizeEx(f, &size) && size.QuadPart > 0 && size.QuadPart < (64LL << 20)) {
        data.resize(static_cast<size_t>(size.QuadPart));
        DWORD got = 0;
        if (!ReadFile(f, data.data(), static_cast<DWORD>(data.size()), &got, nullptr)) got = 0;
        data.resize(got);
    }
    CloseHandle(f);
    return data.find("Crimson Desert Multiplayer") != std::string::npos;
}

// machiats 12-09: an old CDMP 0.4.3 saved as "cdmp.ini.asi" was loaded next to cdmp.asi 0.5.53. Two copies in one
// game, same cdmp.ini: the old one held the relay room as host (ours got "someone else is hosting this room") and
// laurence joined that one, which never sent a character (an hour of restarts). Another CDMP module in this game is
// renamed to "<name>.duplicate-off" (the loader only loads *.asi, so it is off from the next start) and the player is
// told to restart. Only cdmp.asi does that; a stray copy only says so.
void handle_duplicate_copies(HMODULE self) {
    const std::wstring own = module_path(self);
    const size_t own_slash = own.find_last_of(L"\\/");
    const std::wstring own_name = own_slash == std::wstring::npos ? own : own.substr(own_slash + 1);
    // 12-17: under the signed loader the mod is cdmp-core.dll, and cdmp.asi is the loader (not a copy).
    const bool canonical = _wcsicmp(own_name.c_str(), L"cdmp.asi") == 0 ||
                           _wcsicmp(own_name.c_str(), update::kCoreName) == 0;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, GetCurrentProcessId());
    if (snap == INVALID_HANDLE_VALUE) return;
    std::vector<std::wstring> others;
    MODULEENTRY32W me{};
    me.dwSize = sizeof me;
    for (BOOL ok = Module32FirstW(snap, &me); ok; ok = Module32NextW(snap, &me)) {
        if (me.hModule == self) continue;
        const std::wstring path = me.szExePath;
        if (path.size() < 4 || _wcsicmp(path.c_str() + path.size() - 4, L".asi") != 0) continue;
        if (GetProcAddress(me.hModule, "cdmp_loader_version")) continue;  // the signed loader that loaded us
        if (is_cdmp_file(path)) others.push_back(path);
    }
    CloseHandle(snap);
    for (const std::wstring& path : others) {
        const std::string name = narrow(path.substr(path.find_last_of(L"\\/") + 1));
        if (!canonical) {
            log::warn("Mods: this is a second copy of CDMP ({}); the real one, {}, is loaded too. Delete this file.",
                      narrow(own_name), name);
            continue;
        }
        const std::wstring off = path + L".duplicate-off";
        const bool moved = MoveFileExW(path.c_str(), off.c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
        log::warn("Mods: ANOTHER COPY OF CDMP is loaded too: {} (an old version, same settings: it takes your room and "
                  "the other player joins it instead of you). {}",
                  name, moved ? "Renamed it to " + name + ".duplicate-off: restart the game."
                              : std::format("Could not rename it (error {}): delete it from the game folder.", GetLastError()));
        render::hud_notice(render::NoticeSlot::Duplicate,
                           moved ? "an old second copy of the mod (" + name + ") was loaded too and gets in the way: "
                                   "it is switched off now, restart the game"
                                 : "an old second copy of the mod (" + name + ") is loaded too and gets in the way: "
                                   "delete it from the game folder and restart",
                           true);
    }
}

// The commit this build comes from (build_id.h): both players must match.
constexpr uint32_t kModBuild = CDMP_BUILD_ID;

HMODULE g_self = nullptr;

// 12-17: which file loaded us, for the logs: the signed loader (cdmp.asi -> cdmp-core.dll) or cdmp.asi itself.
void log_loader() {
    HMODULE ld = GetModuleHandleW(L"cdmp.asi");
    const auto version = ld && ld != g_self ? reinterpret_cast<int (*)()>(GetProcAddress(ld, "cdmp_loader_version")) : nullptr;
    if (!version) {
        log::info("Loader: none (cdmp.asi is this mod; it moves to the signed loader by itself)");
        return;
    }
    const auto status = reinterpret_cast<const wchar_t* (*)()>(GetProcAddress(ld, "cdmp_loader_status"));
    log::info("Loader: signed loader (API {}) {}, {}", version(), narrow(module_path(ld)),
              status ? narrow(status()) : std::string("no status"));
}

HANDLE g_thread = nullptr;
HANDLE g_stop = nullptr;
HANDLE g_late_thread = nullptr;
bool g_freeze_watch = true;  // [report] freeze_watch (0.5.68)

bool stop_requested(DWORD wait_ms = 0) {
    return WaitForSingleObject(g_stop, wait_ms) == WAIT_OBJECT_0;
}

std::wstring module_path(HMODULE module) {
    std::wstring path(MAX_PATH, L'\0');
    for (;;) {
        const DWORD n = GetModuleFileNameW(module, path.data(), static_cast<DWORD>(path.size()));
        if (n == 0) return {};
        if (n < path.size()) {
            path.resize(n);
            return path;
        }
        path.resize(path.size() * 2);
    }
}

std::wstring dir_of(const std::wstring& path) {
    const auto slash = path.find_last_of(L"\\/");
    return slash == std::wstring::npos ? std::wstring{} : path.substr(0, slash + 1);
}

std::string narrow(const std::wstring& w) {
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr,
                                      0, nullptr, nullptr);
    std::string s(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr,
                        nullptr);
    return s;
}

std::string file_version(const std::wstring& path) {
    DWORD handle = 0;
    const DWORD size = GetFileVersionInfoSizeW(path.c_str(), &handle);
    if (size == 0) return "unknown";
    std::vector<uint8_t> data(size);
    if (!GetFileVersionInfoW(path.c_str(), 0, size, data.data())) return "unknown";
    VS_FIXEDFILEINFO* info = nullptr;
    UINT len = 0;
    if (!VerQueryValueW(data.data(), L"\\", reinterpret_cast<void**>(&info), &len) || !info)
        return "unknown";
    return std::format("{}.{}.{}.{}", HIWORD(info->dwFileVersionMS), LOWORD(info->dwFileVersionMS),
                       HIWORD(info->dwFileVersionLS), LOWORD(info->dwFileVersionLS));
}

// Facts that identify the exact game build. Every offset/signature we find
// later is only valid for one build, so the log must always say which one.
bool log_process_info() {
    const std::wstring exe = module_path(nullptr);
    const auto base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);

    log::info("Host process: {} (PID {})", narrow(exe), GetCurrentProcessId());
    log::info("Host version: {}  image base: 0x{:X}  image size: 0x{:X}  PE timestamp: 0x{:08X}",
              file_version(exe), base, nt->OptionalHeader.SizeOfImage, nt->FileHeader.TimeDateStamp);

    const bool in_game = exe.ends_with(L"\\CrimsonDesert.exe");
    log::info("{}", in_game ? "Running inside CrimsonDesert.exe"
                            : "Not running inside the game (test host); game features stay off");

    if (HMODULE winmm = GetModuleHandleW(L"winmm.dll")) {
        log::info("winmm.dll loaded from: {}", narrow(module_path(winmm)));
    }
    return in_game;
}

// Outside the game (test host) there is no player to read, so we walk a 2 m
// circle instead, flagged as synthetic.
proto::PlayerState synthetic_state(uint32_t t_ms) {
    const float angle = static_cast<float>(t_ms % 8000) / 8000.0f * 6.2831853f;
    proto::PlayerState s;
    s.pos = {2.0f * std::cos(angle), 0.0f, 2.0f * std::sin(angle)};
    s.rot = {0.0f, std::sin(angle * 0.5f), 0.0f, std::cos(angle * 0.5f)};
    s.flags = proto::kStateSynthetic;
    return s;
}

// Where the local player's state comes from: game memory inside the game,
// the synthetic circle in the test host.
class LocalSource {
public:
    explicit LocalSource(bool in_game) : in_game_(in_game) {
        if (!in_game_) return;
        if (reader_.init()) {
            log::info("Game reader enabled (build 1.0.0.4090 offsets)");
        } else {
            log::warn("Game reader DISABLED: {}. Only networking will run.",
                      reader_.last_failure());
            // Before this, an unsupported game patch only showed as a grey "You: ..." line:
            // players connected and saw nothing, with no idea why.
            const std::string why = reader_.last_failure();
            render::hud_notice(render::NoticeSlot::GameBuild,
                               why.find("unsupported") != std::string::npos
                                   ? "this game version is not supported by CDMP " CDMP_VERSION
                                     " yet, so co-op is off. The CDMP update for it installs itself."
                                   : "CDMP could not read the game (" + why + "), so co-op is off.",
                               true);
        }
    }

    // nullopt while the player is not in the world: nothing is sent then.
    std::optional<proto::PlayerState> sample(uint32_t now) {
        if (!in_game_) return synthetic_state(now);

        last_ = reader_.read();
        // Log only transitions, not every failed 20 Hz read.
        const std::string status = last_ ? "in world" : reader_.last_failure();
        if (status != status_) {
            log::info("Local player: {}", status);
            status_ = status;
        }
        net::sniffer_note_local_read(
            last_ ? PlacedGate::Read::Placed
            : (status.find("no controlled actor") != std::string::npos || status.find("actor parked") != std::string::npos)
                ? PlacedGate::Read::Unplaced
                : PlacedGate::Read::Unknown);
        if (!last_) return std::nullopt;

        proto::PlayerState s;
        s.pos = last_->position;
        s.rot = last_->rotation;
        s.health = last_->health;
        s.health_max = last_->health_max;
        return s;
    }

    const std::optional<game::PlayerSnapshot>& snapshot() const { return last_; }
    bool in_game() const { return in_game_; }
    const std::string& status() const { return status_; }

    std::string describe() const {
        if (!in_game_) return "synthetic";
        if (!last_) return "unavailable (" + status_ + ")";
        const auto& p = *last_;
        return std::format("pos ({:.2f}, {:.2f}, {:.2f}) rot ({:.3f}, {:.3f}, {:.3f}, {:.3f}) "
                           "hp {:.1f}/{:.1f} stamina {:.1f}/{:.1f} | check vs game global {:.2f} m",
                           p.position.x, p.position.y, p.position.z, p.rotation.x, p.rotation.y,
                           p.rotation.z, p.rotation.w, p.health, p.health_max, p.stamina,
                           p.stamina_max, p.static_pos_error);
    }

private:
    bool in_game_;
    game::PlayerReader reader_;
    std::optional<game::PlayerSnapshot> last_;
    std::string status_;
};

// Which road the game takes to the other player, and what to do about a long one. Each is said once per game.
constexpr double kHighPingMs = 200.0;
constexpr uint32_t kHighPingForMs = 30000;
constexpr const char* kSteamTick = "\"Use Steam's network when it is faster\" in the CDMP launcher";

void route_notices(const ClientSession& session, net::DualPath* dual, bool connected, bool just_connected, uint32_t now) {
    static bool told_route = false, told_ping = false;
    static uint32_t since = 0, high_since = 0;
    if (just_connected) since = now | 1u;
    if (dual) {
        if (const auto c = dual->take_change()) {
            log::info("Network: now over {} (Steam {} ms, relay {} ms){}", c->steam ? "Steam" : "the relay", c->steam_ms,
                      c->relay_ms, c->lost ? ": Steam went quiet" : "");
            if (c->steam && !told_route) {
                told_route = true;
                render::hud_notice(render::NoticeSlot::Chat,
                                   c->relay_ms > 0 ? std::format("Playing over Steam: ping {} ms (it was {} ms)", c->steam_ms, c->relay_ms)
                                                   : std::format("Playing over Steam: ping {} ms", c->steam_ms),
                                   false, 8000, true);
            }
        }
    }
    const double rtt = session.stats().rtt_ms;
    if (!connected || told_ping || rtt < kHighPingMs) {
        high_since = 0;
        return;
    }
    if (!high_since) high_since = now | 1u;
    if (now - high_since < kHighPingForMs || now - since < kHighPingForMs) return;
    if (dual && dual->introduced()) return;  // both have it on: this is the best there is
    told_ping = true;
    log::info("Network: high ping ({:.0f} ms) for {} s; {}", rtt, kHighPingForMs / 1000,
              dual ? "the other player has not turned the Steam route on" : "the Steam route is off here");
    render::hud_notice(render::NoticeSlot::Chat,
                       dual ? std::format("High ping ({:.0f} ms). Ask {} to tick {} too", rtt, session.peer_name(), kSteamTick)
                            : std::format("High ping ({:.0f} ms). It may help if you both tick {}", rtt, kSteamTick),
                       true, 15000, true);
}

void run_network(const Config& cfg, LocalSource& local) {
    if (!net::startup()) {
        log::error("Winsock startup failed");
        return;
    }

    // A guest knows whom to talk to; a host learns it from the first Hello.
    const bool host = cfg.net_role_host;
    std::unique_ptr<net::Transport> transport;
    net::SteamTransport* steam = nullptr;
    net::RelayTransport* relay = nullptr;
    net::DualPath* dual = nullptr;  // the relay and Steam side by side ([net] steam_route)
    std::optional<net::PeerAddr> peer;
    if (cfg.net_transport_steam) {
        if (!local.in_game()) {
            log::error("The Steam transport only works inside the game");
            net::cleanup();
            return;
        }
        auto st = std::make_unique<net::SteamTransport>(cfg.steam_channel, host, cfg.steam_peer_id);
        steam = st.get();
        transport = std::move(st);
        if (!host && cfg.steam_peer_id) {
            peer = net::PeerAddr::steam(cfg.steam_peer_id);
            steam->set_peer(cfg.steam_peer_id);
        }
    } else if (cfg.net_transport_relay) {
        // Anyone with the room code, through cdmp_relay. The code keys the
        // encryption and the relay only forwards, so like Steam it hides the
        // IPs and nobody without the code can talk to us.
        std::string code;
        if (auto c = net::normalize_room_code(cfg.relay_room)) {
            code = *c;
        } else if (host && cfg.relay_room.empty()) {
            code = net::generate_room_code();
            log::info("Network: your room code is {} - give it to your friend", net::format_room_code(code));
        } else {
            log::error("Network: [relay] room '{}' is not a room code (XXXX-XXXX-XXXX-XXXX)", cfg.relay_room);
            net::cleanup();
            return;
        }
        // An empty server (2 players' ini, 12-20 and 12-22) ended co-op without a word: the public relay.
        std::string server_host = cfg.relay_server.empty() ? std::string(kDefaultRelay) : cfg.relay_server;
        uint16_t server_port = 37020;
        if (const auto colon = server_host.rfind(':'); colon != std::string::npos) {
            server_port = static_cast<uint16_t>(std::strtoul(server_host.c_str() + colon + 1, nullptr, 10));
            server_host.resize(colon);
        }
        const auto relay_ep = server_host.empty() ? std::nullopt : net::Endpoint::resolve(server_host, server_port);
        if (!relay_ep) {
            log::error("Network: cannot resolve the relay '{}'; set [relay] server=host:port", cfg.relay_server);
            net::cleanup();
            return;
        }
        auto rt = std::make_unique<net::RelayTransport>();
        // One guest place, or two with [relay] players=3 (second_friend.h).
        net::RelayTransport::Options ro;
        ro.max_guests = cfg.relay_three ? 2 : 1;
        if (cfg.relay_fallback && relay_ep->is_loopback()) {
            const std::string normal = kDefaultRelay;
            const auto colon = normal.rfind(':');
            ro.fallback = net::Endpoint::resolve(
                normal.substr(0, colon), static_cast<uint16_t>(std::strtoul(normal.c_str() + colon + 1, nullptr, 10)));
        }
        if (!rt->open(*relay_ep, code, host, ro)) {
            log::error("Network: cannot open the relay transport: {}", net::UdpSocket::last_error());
            net::cleanup();
            return;
        }
        relay = rt.get();
        if (cfg.steam_route && !cfg.relay_three && local.in_game()) {
            auto st = std::make_unique<net::SteamTransport>(cfg.steam_channel, false, 0, /*quiet=*/true);
            auto* link = st.get();
            auto dp = std::make_unique<net::DualPath>(
                std::move(rt),
                net::DualPath::Steam{std::move(st), [link] { return link->own_id(); },
                                     [link](uint64_t id) { link->set_peer(id); }},
                [] { return now_ms(); });
            dual = dp.get();
            transport = std::move(dp);
            log::info("Network: Steam route on: used when it is faster than the relay and the other player has it on too");
        } else {
            if (cfg.steam_route) log::info("Network: Steam route off: it is for two players only");
            transport = std::move(rt);
        }
        if (host && cfg.relay_public) {
            room_announce::Settings ra;
            ra.code = code;
            ra.name = cfg.relay_public_name.empty() ? cfg.player_name : cfg.relay_public_name;
            ra.version = CDMP_VERSION;
            ra.max_players = 1 + relay->max_guests();
            room_announce::start(ra);
        }
        // There is only one other player in a room: the guest knows whom to
        // talk to; the host still locks on at the first Hello.
        if (!host) peer = net::PeerAddr::relay();
    } else {
        // UDP is only for tests on one PC (cdmp_peer, cdmp_host): it never
        // leaves this computer. Between players only Steam is used: it hides
        // the IPs, encrypts, and the host accepts only friends.
        auto udp = std::make_unique<net::UdpTransport>();
        bool ok = false;
        if (host) {
            ok = udp->open(cfg.peer_port, /*loopback_only=*/true);
        } else if (auto ep = net::Endpoint::resolve(cfg.peer_host, cfg.peer_port)) {
            if (!ep->is_loopback()) {
                log::error("UDP only connects within this PC (tests); to play with someone use transport=steam");
                net::cleanup();
                return;
            }
            peer = net::PeerAddr::udp(*ep);
            ok = udp->open(0, true);
        } else {
            log::error("Cannot resolve peer host '{}'", cfg.peer_host);
            net::cleanup();
            return;
        }
        if (!ok) {
            log::error("Cannot open UDP socket: {}", net::UdpSocket::last_error());
            net::cleanup();
            return;
        }
        transport = std::move(udp);
    }
    // Traffic statistics (traffic_stats.h): wire = datagram + what the transport adds, when known.
    auto traffic = std::make_unique<TrafficStats>();
    if (steam) {
        traffic->set_link_overhead(0, false);
    } else {
        traffic->set_link_overhead(28 + (relay ? static_cast<uint32_t>(net::relay::kHeader + net::RoomCipher::kOverhead) : 0),
                                   true);
    }
    log::info("Network: {} as {}; peer {}", transport->status(), host ? "host" : "guest",
              peer ? peer->str() : (host ? "= whoever connects" : "= the only friend playing"));

    // Rooms of three: who is there and their datagrams come through this; without it everything is as in a room of
    // two. The full link (session, coop) is with one friend, the light one (second) with the other.
    std::unique_ptr<party::Party> room;
    friend2::Pairing pairing(host);
    std::unique_ptr<net::SecondFriend> second;
    ClientSession session(
        cfg.player_name, kModBuild,
        [&](const std::vector<uint8_t>& bytes) {
            if (!peer) return;
            traffic->add(true, bytes, now_ms());
            if (room) {
                room->send(pairing.full(), bytes, now_ms());
                return;
            }
            transport->send(*peer, bytes);
        },
        [](const std::string& text) { log::info("Session: {}", text); },
        host ? ClientSession::Role::Responder : ClientSession::Role::Initiator);
    if (!cfg.ban_list_note.empty()) {
        log::info("Network: {}{}", cfg.ban_list_note, host ? "" : " (only a host uses it)");
    }
    if (host && !cfg.ban_list.empty()) session.set_refuse_list(cfg.ban_list);
    uint32_t last_busy_reply = 0;  // host: "room full" answers to other players, at most 1/s
    bool relay_stop_seen = false;
    bool relay_waiting_seen = false;
    bool local_relay_told = false, local_alone_told = false, fell_back_told = false;
    bool relay_full_seen = false;  // 0.5.101: RoomFull was on the overlay only
    uint32_t relay_ready_ms = 0;   // 12-13: last time the relay had us in the room
    uint32_t relay_alone_since = 0;  // 0.5.98: guest alone in a room nobody hosts, since (now_ms)
    bool relay_alone_told = false;
    // [net] debug_no_timeout: a peer stopped in a debugger is not dropped.
    const uint32_t base_timeout = cfg.net_debug_no_timeout ? 3600000u : ClientSession::kTimeoutMs;
    session.set_timeout_ms(base_timeout);
    if (cfg.net_debug_no_timeout) log::warn("Network: debug_no_timeout=1: a silent peer is dropped after 1 h, not 5 s");
    bool was_connected = false;
    uint32_t peer_since = 0;  // host: when it locked onto its player
    uint32_t last_friend_scan = 0;
    size_t last_friend_count = SIZE_MAX;

    std::unique_ptr<net::CoopLink> coop;
    if (cfg.coop_enabled && local.in_game()) {
        coop = std::make_unique<net::CoopLink>(session, cfg.coop_delay_ms, cfg.coop_offset_m,
                                               cfg.coop_map_pin);
        // A real other player (Steam or relay): each side only takes what the other role sends.
        coop->set_strict_roles(steam != nullptr || relay != nullptr);
        coop->set_delay_floor(cfg.coop_delay_floor_ms);
        coop->set_quick_chat(cfg.coop_quick_chat);
        coop->set_partner_revive(cfg.coop_partner_revive);
        coop->set_base_timeout(base_timeout);
        coop->set_save_backup(cfg.coop_save_backup);
    }
    // Push-to-talk voice (voice_chat.h): only with a real other player and only in co-op.
    std::unique_ptr<net::VoiceChat> voice;
    if (coop && cfg.voice_enabled && (steam != nullptr || relay != nullptr)) {
        net::VoiceConfig vc;
        vc.ptt_vk = cfg.voice_ptt_key;
        vc.volume = cfg.voice_volume;
        voice = std::make_unique<net::VoiceChat>(vc);
        if (voice->available() || voice->pending()) coop->set_voice(voice.get());  // on_packet ignores until On
    }
    bool voice_was_connected = false;

    if (relay && cfg.relay_three) {
        std::random_device rd;
        room = std::make_unique<party::Party>(
            host, static_cast<uint8_t>(2), static_cast<uint32_t>(rd()) | 1u,
            [&](uint8_t slot, std::span<const uint8_t> frame) {
                transport->send(host ? net::PeerAddr::relay_slot(slot) : net::PeerAddr::relay(), frame);
            },
            [&](uint8_t slot, std::span<const uint8_t> datagram) {
                if (slot == pairing.full()) {
                    traffic->add(false, datagram, now_ms());
                    session.on_datagram(datagram, now_ms());
                } else if (second && slot == pairing.light()) {
                    second->on_datagram(datagram, now_ms());
                }
            });
        if (coop) coop->set_tee([&](const proto::GameEvent& ev, uint32_t now) {
            if (second) second->send_event(ev, now);
        });
        log::info("Network: room of three (beta): {}", host ? "two friends can join" : "we can see a second friend");
    }
    bool room_ready = false;
    uint64_t room_refused = 0;
    const auto room_left = [&] {
        for (const auto& e : relay->take_slot_events()) {
            if (!e.joined && (host || e.slot == party::kHost)) room->on_left(e.slot);
        }
    };
    const auto room_changes = [&](uint32_t now) {
        for (const auto& c : room->take_changes()) {
            const auto r = pairing.on_change(c.slot, c.joined);
            log::info("Network: player in place {} {}{}", c.slot, c.joined ? "came" : "left",
                      r.promoted ? "; the other friend gets the full link" : "");
            if (r.light_closed) {
                if (r.promoted) second->leave(now);  // they say Hello again, to the full link
                second.reset();
            }
            if (r.full_closed) {
                session.disconnect(now);
                peer.reset();
            }
            if (r.full_opened && host) {
                peer = net::PeerAddr::relay_slot(pairing.full());
                peer_since = now;
            }
            if (r.light_opened) {
                net::SecondFriend::Setup su;
                su.our_name = cfg.player_name;
                su.mod_build = kModBuild;
                su.host = host;
                su.greets = !host && party::Party::we_greet(room->own_slot(), c.slot);
                su.delay_cap_ms = cfg.coop_delay_ms;
                su.delay_floor_ms = cfg.coop_delay_floor_ms;
                su.base_timeout_ms = base_timeout;
                su.map_pin = cfg.coop_map_pin;
                if (host) su.refuse = cfg.ban_list;
                second = std::make_unique<net::SecondFriend>(su, [&, slot = c.slot](const std::vector<uint8_t>& b) {
                    room->send(slot, b, now_ms());
                });
            }
        }
    };
    // Host: a guest on the ban list is out, and learns why first (block sends what waits).
    const auto room_refuse = [&](uint8_t slot) {
        log::info("Network: the player in place {} is on the ban list; refused", slot);
        room->block(slot);
        if (relay->kick(slot, 10)) log::info("Network: removed from the relay room for 10 minutes");
    };

    const uint32_t state_interval = 1000 / cfg.send_rate_hz;
    uint32_t last_state = 0;
    uint32_t last_report = now_ms();
    // Ctrl+F12 writes a numbered mark in the log: both players press it at the
    // same moment ("now!") so their logs can be lined up afterwards.
    bool mark_was_down = false;
    int marks = 0;
    std::vector<uint8_t> buf(room ? party::kMaxFrame : proto::kMaxPacketSize);

    while (!stop_requested()) {
        net::loop_timing::g_meter.pass();
        transport->poll(now_ms());

        // Steam guest without a configured host: the only friend playing.
        if (steam && !host && !peer && steam->ready() && now_ms() - last_friend_scan >= 2000) {
            last_friend_scan = now_ms();
            const auto playing = steam->friends_playing();
            if (playing.size() == 1) {
                peer = net::PeerAddr::steam(playing[0].id);
                steam->set_peer(playing[0].id);
                log::info("Network: connecting to '{}' (the only friend playing)", playing[0].name);
            } else if (playing.size() != last_friend_count) {
                last_friend_count = playing.size();
                log::info("Network: {} friends playing; put the host's SteamID64 in [steam] "
                          "peer_steamid (listed above when Steam got ready)",
                          playing.size());
            }
        }

        // Everything that is waiting, not one datagram per loop: with ~100
        // events/s (a busy city) handling one per loop built a backlog of
        // seconds in the first real test (RTT up to 2.9 s).
        net::PeerAddr from;
        int timeout = 5;
        net::loop_timing::mark(net::loop_timing::Receive);
        for (int handled = 0; handled < 512; ++handled) {
            auto n = transport->recv(from, buf, timeout);
            if (handled == 0) net::loop_timing::mark(net::loop_timing::Wait);
            if (!n) break;
            timeout = 0;
            if (room) {
                room_left();  // before anything of whoever has that place now
                room->on_frame(host ? static_cast<uint8_t>(from.value) : party::kHost, {buf.data(), *n}, now_ms());
                room_changes(now_ms());
                if (host && session.stats().refused != room_refused) {
                    room_refused = session.stats().refused;
                    room_refuse(pairing.full());
                }
                if (host && second && second->refused()) room_refuse(pairing.light());
                continue;
            }
            if (host && !peer) {
                // Lock onto the first player who greets us.
                // Only a Hello of our protocol: one of another version would
                // never connect and would keep the place (security review M2).
                auto packet = proto::decode({buf.data(), *n});
                if (packet && packet->version == proto::kVersion &&
                    std::holds_alternative<proto::Hello>(packet->body)) {
                    peer = from;
                    peer_since = now_ms();
                    if (steam) steam->set_peer(from.value);
                    log::info("Network: player at {} is joining", from.str());
                }
            }
            if (peer && from == *peer) {
                traffic->add(false, {buf.data(), *n}, now_ms());
                const uint64_t refused_before = session.stats().refused;
                session.on_datagram({buf.data(), *n}, now_ms(), from.kind == net::PeerAddr::Kind::Steam ? from.value : 0);
                if (host && session.stats().refused != refused_before) {
                    // On the ban list: the Refused went out; free the place for someone else.
                    log::info("Network: {} is on the ban list; refused", from.str());
                    if (relay && from.kind == net::PeerAddr::Kind::Relay && from.value != 0 &&
                        relay->kick(static_cast<uint8_t>(from.value), 10)) {
                        log::info("Network: removed from the relay room for 10 minutes");
                    }
                    peer.reset();
                    if (steam) steam->set_peer(0);
                    if (dual) dual->forget_peer();
                }
            } else if (host && peer && now_ms() - last_busy_reply >= 1000) {
                // Someone else says Hello while we have our player: tell them, so
                // their game waits (and says why) instead of guessing.
                auto packet = proto::decode({buf.data(), *n});
                if (packet && packet->version == proto::kVersion &&
                    std::holds_alternative<proto::Hello>(packet->body)) {
                    last_busy_reply = now_ms();
                    transport->send(from, ClientSession::refusal_packet(proto::Reason::RoomFull));
                }
            }
        }

        if (room) {
            room_left();
            if (room_ready && !relay->ready() && !host) room->on_left(net::relay::kNoSlot);  // we lost our place
            room_ready = relay->ready();
            const uint32_t t = now_ms();
            if (host) {
                if (const uint8_t s = pairing.full(); s != friend2::Pairing::kNone) {
                    room->note_session(s, session.state() == ClientSession::State::Connected, t);
                }
                if (second) room->note_session(pairing.light(), second->connected(), t);
            }
            room->tick(t);
            room_changes(t);
        }

        // The relay says the host removed us: the session stops saying Hello
        // too, and the overlay and the log say why.
        if (relay && !host && relay->stopped() && !relay_stop_seen) {
            relay_stop_seen = true;
            const auto why = relay->last_status() == net::relay::Status::Banned ? proto::Reason::Banned
                                                                                : proto::Reason::Kicked;
            log::warn("Network: {}", net::relay::status_text(relay->last_status()));
            session.stop(why, now_ms());
        }
        if (relay && !relay->stopped()) relay_stop_seen = false;
        if (relay && relay->fell_back() && !fell_back_told) {
            fell_back_told = true;
            log::warn("Network: the relay is set to this PC and nothing answers there, so we use the normal relay ({}) "
                      "for this session. To stay on your own relay start it before the game, or set fallback=0 in "
                      "cdmp.ini under [relay]", kDefaultRelay);
            render::hud_notice(render::NoticeSlot::Relay,
                               "your own relay doesn't answer, so you are on the normal relay now. Your friend must "
                               "be on the normal relay too.",
                               true, 2 * 60 * 1000);
        }
        if (relay && relay->local_relay_silent() != local_relay_told) {
            local_relay_told = !local_relay_told;
            if (local_relay_told) {
                log::warn("Network: the relay is set to this PC and nothing answers there, so nobody can join. Start "
                          "your own relay program, or go back to the normal relay: in cdmp.ini, under [relay], leave "
                          "server= empty; if the launcher puts it back, close it and set \"Relay\" to \"{}\" in "
                          "%APPDATA%\\CDMP\\launcher.json. Then restart the game.", kDefaultRelay);
                render::hud_notice(render::NoticeSlot::Relay,
                                   "nobody can join you: the relay is set to this PC and nothing answers there. In "
                                   "cdmp.ini, leave server= empty and restart the game.",
                                   true, 10 * 60 * 1000);  // the overlay may only show once in the world
            } else {
                log::info("Network: the relay on this PC answers now");
                render::hud_notice(render::NoticeSlot::Relay, "", false);
            }
        }
        if (relay && relay->local_relay_alone() != local_alone_told) {
            local_alone_told = !local_alone_told;
            if (local_alone_told) {
                log::warn("Network: hosting on a relay on this PC and nobody has joined. Friends on the normal relay "
                          "can't see this room. To use the normal relay: in cdmp.ini, under [relay], leave server= "
                          "empty; if the launcher puts it back, close it and set \"Relay\" to \"{}\" in "
                          "%APPDATA%\\CDMP\\launcher.json. Then restart the game.", kDefaultRelay);
                render::hud_notice(render::NoticeSlot::Relay,
                                   "friends on the normal relay can't join you: you host on a relay on this PC. In "
                                   "cdmp.ini, leave server= empty and restart the game.",
                                   true, 10 * 60 * 1000);
            } else if (!local_relay_told) {
                render::hud_notice(render::NoticeSlot::Relay, "", false);
            }
        }
        // 12-12: both friends picked Join; the relay says another guest waits on this code.
        if (relay && !host) {
            const uint8_t others = relay->last_status() == net::relay::Status::NoHost ? relay->other_guests_waiting() : 0;
            if (others && !relay_waiting_seen) {
                log::warn("Network: {} other player(s) wait in this room as guest too and nobody hosts - one of you "
                          "must start as HOST with the same room code",
                          others);
            }
            relay_waiting_seen = others != 0;
            if (relay->ready()) relay_ready_ms = now_ms() | 1;
            const bool full = !relay->ready() && relay->last_status() == net::relay::Status::RoomFull;
            if (full && !relay_full_seen) {
                // 12-13 (matth, Cloudflare WARP): in the room until a moment ago = our network changed our port or
                // address; the relay gives our place back once the old one is quiet (3-15 s). Not a third player.
                if (relay_ready_ms && now_ms() - relay_ready_ms < 20000) {
                    log::info("Network: our network changed our address; the relay gives our place back in a few "
                              "seconds");
                } else {
                    log::warn("Network: {} - {}", net::relay::status_text(net::relay::Status::RoomFull),
                              net::relay::status_advice(net::relay::Status::RoomFull, true));
                }
            }
            relay_full_seen = full;
            const bool alone = !relay->ready() && relay->last_status() == net::relay::Status::NoHost && others == 0;
            if (!alone) {
                relay_alone_since = 0;
            } else if (!relay_alone_since) {
                relay_alone_since = now_ms() | 1;
            } else if (!relay_alone_told && now_ms() - relay_alone_since >= net::relay::kAloneAdviceMin * 60000) {
                relay_alone_told = true;
                log::info("Network: nobody has hosted this room for {} min (alone as guest) - the overlay points to "
                          "the host check and the CDMP Discord #find-co-op-partner", net::relay::kAloneAdviceMin);
            }
        }
        if (relay && host && cfg.relay_public) room_announce::update(relay->ready(), 1 + relay->guests());

        const uint32_t now = now_ms();
        net::loop_timing::mark(net::loop_timing::Receive);
        session.tick(now);
        if (voice && voice->pending()) voice->poll(now);
        if (voice && voice->available()) {
            const bool connected = session.state() == ClientSession::State::Connected;
            if (!connected && voice_was_connected) voice->reset();
            voice_was_connected = connected;
            HWND fg = GetForegroundWindow();
            DWORD pid = 0;
            if (fg) GetWindowThreadProcessId(fg, &pid);
            voice->tick(now, connected, pid == GetCurrentProcessId(),
                        [&](proto::GameEvent e) { session.send_event(std::move(e), now); });
        }
        traffic->tick(now);
        if (traffic->take_long_ready() && (traffic->last_long().sent.packets || traffic->last_long().received.packets)) {
            log::info("Net: {}", traffic->log_line(now));
        }
        const bool connected = session.state() == ClientSession::State::Connected;
        if (room) {
            // The room says who came and left (room_changes).
        } else if (host && was_connected && !connected && peer) {
            log::info("Network: {} left; waiting for a player", peer->str());
            peer.reset();
            if (steam) steam->set_peer(0);
            if (dual) dual->forget_peer();
        } else if (host && !was_connected && !connected && peer && now - peer_since > 5000) {
            log::info("Network: {} did not complete the handshake; waiting for a player", peer->str());
            peer.reset();
            if (steam) steam->set_peer(0);
        }
        if (relay && !room) route_notices(session, dual, connected, connected && !was_connected, now);
        was_connected = connected;
        if (coop || second) {
            std::optional<proto::Vec3> pos;
            proto::Quat rot;
            if (local.snapshot()) {
                pos = local.snapshot()->position;
                rot = local.snapshot()->rotation;
            }
            net::loop_timing::mark(net::loop_timing::Session);
            if (coop) coop->update(pos, rot, now);
            net::loop_timing::mark(net::loop_timing::CoopRest);
            if (second) second->update(pos, rot, now);
        }

        if (now - last_state >= state_interval) {
            last_state = now;
            if (auto state = local.sample(now)) {
                net::hits_note_own_health(state->health, state->health_max);
                session.send_local_state(*state, now);
                if (second) second->send_state(*state, now);
            }

            render::HudData hud;
            hud.connected = session.state() == ClientSession::State::Connected;
            hud.peer_name = session.peer_name();
            hud.rtt_ms = session.stats().rtt_ms;
            hud.local = local.snapshot();
            hud.local_status = local.status();
            hud.remote = session.remote_state();
            hud.peer_problem = session.peer_problem();
            if (!hud.peer_problem.empty()) hud.update_ready = updater::installed_version();
            hud.we_are_newest = updater::newest();
            if (relay && !relay->ready()) {
                hud.relay_status = static_cast<int>(relay->last_status());
                hud.relay_other_guests = relay->other_guests_waiting();
                hud.relay_alone_min = relay_alone_since ? static_cast<int>((now_ms() - relay_alone_since) / 60000) : 0;
            }
            // In co-op, put the marker on the character actually drawn (it
            // plays the network state `delay` ms later).
            if (coop && hud.remote) {
                if (auto pos = net::puppet_position()) hud.remote->pos = *pos;
            }
            if (coop) hud.enemy_zone = net::suppress_hud_text();
            if (second && second->connected()) {
                hud.second_name = second->name();
                hud.second = second->shown_state(now);
            }
            if (coop) hud.peer_loading = coop->peer_loading_name();
            hud.hide_remote_marker = net::puppet_marks_hidden();
            if (coop) {
                if (hud.local && hud.local->stamina_max > 0) coop->note_own_stamina(hud.local->stamina / hud.local->stamina_max);
                hud.remote_stamina = coop->partner_stamina();
                if (voice) hud.remote_talking = voice->partner_talking();
            }
            {
                // Traffic of the last second (F8 panel).
                const auto& w = traffic->last_second();
                const double secs = w.ms ? w.ms / 1000.0 : 1.0;
                const auto p50 = traffic->ping_percentile(50, now), p95 = traffic->ping_percentile(95, now);
                hud.traffic = std::format("Traffic: up {:.1f} KB/s, down {:.1f} KB/s | ping p50 {} p95 {} ms | lost {} "
                                          "(streak {})",
                                          w.sent.wire / 1024.0 / secs, w.received.wire / 1024.0 / secs,
                                          p50 ? std::to_string(*p50) : "-", p95 ? std::to_string(*p95) : "-", w.lost,
                                          w.max_loss_streak);
                if (coop) hud.traffic += std::format(" | delay {} ms", coop->playout_delay_ms());
                hud.traffic_top = TrafficStats::top_lines(w, 5);
            }
            render::hud_update(std::move(hud));
        }

        net::loop_timing::mark(net::loop_timing::State);
        const bool mark_down = (GetAsyncKeyState(VK_CONTROL) & 0x8000) && (GetAsyncKeyState(VK_F12) & 0x8000);
        if (mark_down && !mark_was_down) log::warn("=== MARK {} (Ctrl+F12) ===", ++marks);
        mark_was_down = mark_down;
        if (now - last_report >= 5000) {
            last_report = now;
            const auto& st = session.stats();
            const char* state =
                session.state() == ClientSession::State::Connected ? "connected" : "connecting";
            std::string remote = "none";
            if (const auto& rs = session.remote_state()) {
                remote = std::format("({:.2f}, {:.2f}, {:.2f}) hp {:.1f}", rs->pos.x, rs->pos.y,
                                     rs->pos.z, rs->health);
            }
            log::info("Net: {} | sent {} recv {} rejected {} | rtt {:.1f} ms | remote states {} | "
                      "last remote {} | reliable pending {} refused {} | unknown kinds {} | {}",
                      state, st.sent, st.received, st.rejected, st.rtt_ms, st.remote_states, remote,
                      session.reliable_pending(), session.reliable_refused(), st.unknown_kinds,
                      transport->status());
            // Once when it changes, then once a minute (it was every 5 s).
            static std::string last_problem;
            static uint32_t last_problem_ms = 0;
            if (const auto& pp = session.peer_problem(); !pp.empty()) {
                if (pp != last_problem || now - last_problem_ms >= 60000) {
                    // vince 12-13: 0.5.99 was already downloaded, yet told "update both" each minute.
                    if (const std::string ready = updater::installed_version(); !ready.empty()) {
                        log::warn("Net: {}; CDMP {} is already downloaded here: restart the game to run it", pp, ready);
                    } else if (updater::newest()) {
                        log::warn("Net: {}; ours is the newest: the other player needs to update (by hand from "
                                  "cdmp.breakneckhosting.com if theirs does not update itself)", pp);
                    } else {
                        log::warn("Net: {}", pp);
                    }
                    last_problem = pp;
                    last_problem_ms = now;
                }
            } else {
                last_problem.clear();
            }
            log::info("Local: {}", local.describe());
            if (coop) log::info("{}", coop->describe());
            if (second) log::info("{}", second->describe());
            if (room) {
                const auto& rs = room->stats();
                log::info("Room of three: frames out {} ({} datagrams, {} passed on, {} over the limit) | malformed {}",
                          rs.frames_out, rs.datagrams_out, rs.forwarded, rs.forward_limited + rs.host_limited, rs.malformed);
            }
            {
                // The last-exit marker's state (last_exit.h).
                std::string ms = session.state() == ClientSession::State::Connected
                                     ? std::format("connected to '{}' as {}", session.peer_name(), host ? "host" : "guest")
                                     : std::format("{} as {}", host ? "waiting for a player" : "connecting", host ? "host" : "guest");
                if (coop) ms += net::puppet_spawned() ? ", other player loaded" : ", other player not loaded";
                if (local.in_game()) ms += local.snapshot() ? ", in world" : ", not in world";
                last_exit::update(ms);
            }
            if (cfg.overlay_enabled) {
                const auto ov = render::status();
                log::info("Overlay: installed {} disabled {} | presents {} drawn {} | queue {}{}",
                          ov.installed, ov.disabled, ov.presents, ov.frames_drawn,
                          ov.queue_source.empty() ? "-" : ov.queue_source,
                          ov.last_error.empty() ? "" : " | error: " + ov.last_error);
            }
        }
        net::loop_timing::mark(net::loop_timing::Report);
        FILETIME made{}, ended{}, kernel{}, user{};
        GetThreadTimes(GetCurrentThread(), &made, &ended, &kernel, &user);
        const auto hundred_ns = [](const FILETIME& t) {
            return static_cast<int64_t>((static_cast<uint64_t>(t.dwHighDateTime) << 32) | t.dwLowDateTime);
        };
        if (auto line = net::loop_timing::g_meter.take(net::loop_timing::now_us(),
                                                       (hundred_ns(kernel) + hundred_ns(user)) / 10);
            !line.empty() && session.state() == ClientSession::State::Connected) {
            log::info("Timing: network loop: {}", line);
        }
    }

    if (second) second->leave(now_ms());
    second.reset();
    coop.reset();
    session.disconnect(now_ms());
    if (room) room->tick(now_ms() + party::Party::kFlushMs);  // the goodbyes go out now
    room.reset();
    room_announce::stop();
    transport.reset();
    net::cleanup();
    log::info("Network stopped");
}

// The game's own top-level window, once it is visible and reasonably large.
bool game_window_visible() {
    struct Ctx {
        DWORD pid;
        bool found;
    } ctx{GetCurrentProcessId(), false};
    EnumWindows(
        [](HWND hwnd, LPARAM lp) -> BOOL {
            auto* c = reinterpret_cast<Ctx*>(lp);
            DWORD pid = 0;
            GetWindowThreadProcessId(hwnd, &pid);
            RECT r{};
            if (pid == c->pid && IsWindowVisible(hwnd) && GetClientRect(hwnd, &r) &&
                r.right - r.left >= 640 && r.bottom - r.top >= 360) {
                c->found = true;
                return FALSE;
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&ctx));
    return ctx.found;
}

struct LateInit {
    bool in_game;
    bool overlay;
    bool sniffer;
    bool clone_hotkeys;
    uint32_t mirror_delay_ms;
    float mirror_offset_m;
    bool coop;
    float coop_offset_m;
    bool coop_horse;
    bool coop_horse_wanted;
    bool coop_equip;
    bool coop_damage;
    bool combat_tests;
    bool record;
    std::wstring dir;
    int minimap_icon;
    bool minimap_cycle;
    bool aggro_test;
    bool enemies_target_copy;
    bool enemy_relay;
    bool piece4_test;
    bool two_friends;
    bool guest_hits, guest_hit_stagger, player_hit_react, player_hit_lethal;
    bool attack_probe;
    int copy_attack_slots;
    uint8_t pin_shape, pin_colour;
};

// Dev: Ctrl+F9 / Ctrl+Shift+F9 walk the game's icon table for the other
// player's minimap icon. The game only draws a changed icon if it creates it
// anew (live test: changing it in place made it vanish), so each step
// reloads the copy.
void minimap_cycle_loop() {
    log::info("Minimap: Ctrl+F9 / Ctrl+Shift+F9 change the other player's icon");
    bool was_down = false;
    while (!stop_requested(50)) {
        const bool ctrl = (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;
        const bool down = ctrl && (GetAsyncKeyState(VK_F9) & 0x8000) != 0;
        if (down && !was_down) {
            const bool back = (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;
            int at = net::puppet_minimap_offset();
            if (at < 0xEA || at > 0x16C) at = game::build_4090::kMinimapIconPlayerArrow;
            else at += back ? -2 : 2;
            if (at > 0x16C) at = 0xEA;
            if (at < 0xEA) at = 0x16C;
            net::puppet_minimap_set_offset(at);
            net::puppet_request_reload();
        }
        was_down = down;
        net::puppet_minimap_tick();
    }
}

// Combat injection tests (dev, combate-coop.md §6). They post client->server
// packets into the game's own server, next to the nearest NPC:
//   Ctrl+F6  T2: VaryStatByAccInputReq(npc, HP, -5)      does HP drop? death? loot?
//   Ctrl+F7  T3: AttackByCollisionReq(npc, player, ...)  native hit reaction/damage?
// Results show in cdmp_packets.log (VaryHPAck, AttackTargetAck, NotifyHandleDeadAck...).
void combat_test_loop() {
    log::warn("Combat tests ON: Ctrl+F6 = T2 (HP -5 on nearest NPC), Ctrl+F7 = T3 (collision hit). "
              "These WRITE to the game: do not save afterwards");
    game::PlayerReader reader;
    reader.init();
    bool f6_was = false, f7_was = false;
    auto packet = [](uint16_t op, const std::vector<uint8_t>& payload) {
        std::vector<uint8_t> p(5 + payload.size());
        const uint16_t len = static_cast<uint16_t>(payload.size());
        std::memcpy(p.data(), &op, 2);
        p[2] = 0;  // slot 0, as in every captured Req
        std::memcpy(p.data() + 3, &len, 2);
        std::memcpy(p.data() + 5, payload.data(), payload.size());
        return p;
    };
    while (!stop_requested(50)) {
        const bool ctrl = (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;
        const bool f6 = ctrl && (GetAsyncKeyState(VK_F6) & 0x8000) != 0;
        const bool f7 = ctrl && (GetAsyncKeyState(VK_F7) & 0x8000) != 0;
        if ((f6 && !f6_was) || (f7 && !f7_was)) {
            auto me = reader.read();
            auto npc = me ? net::capture_nearest_actor(me->position, 15.0f) : std::nullopt;
            // Prefer the enemy the player just hit (certainly has hit points).
            if (npc && net::capture_last_attack_target() && npc->key != net::capture_last_attack_target()) {
                log::info("Combat test: nearest enemy 0x{:08X} is not the last one you hit (0x{:08X}); "
                          "using the nearest",
                          npc->key, net::capture_last_attack_target());
            }
            if (!npc) {
                log::warn("Combat test: no enemy with hit points moving within 15 m (hit one first)");
            } else if (f6) {
                std::vector<uint8_t> b(16);
                const uint32_t hp_stat = 0x000F4240;
                const int64_t delta = -5000;  // -5 HP (x1000)
                std::memcpy(b.data(), &npc->key, 4);
                std::memcpy(b.data() + 4, &hp_stat, 4);
                std::memcpy(b.data() + 8, &delta, 8);
                const bool ok = net::sniffer_inject_c2s(packet(cdmp::game::build_4090::kOpVaryStatByAccInputReq, b));
                log::info("Combat test T2: VaryStatByAccInputReq(0x{:08X} at {:.1f} m, HP, -5) {}",
                          npc->key, npc->distance, ok ? "queued" : "NOT queued");
            } else {
                // victim, attacker, u32, vec3 position, vec3 direction, u32 hash, u32.
                std::vector<uint8_t> b(44, 0);
                const uint32_t player = net::capture_own_player_key();
                uint32_t hash = net::capture_last_attack_hash();
                if (!hash) hash = 0xF2EE2678;  // a hash seen in captura 2
                const float pos[3] = {npc->pos.x, npc->pos.y + 1.0f, npc->pos.z};
                const float dx = npc->pos.x - me->position.x, dz = npc->pos.z - me->position.z;
                const float len = std::sqrt(dx * dx + dz * dz) + 1e-4f;
                const float dir[3] = {dx / len, 0.0f, dz / len};
                std::memcpy(b.data(), &npc->key, 4);
                std::memcpy(b.data() + 4, &player, 4);
                std::memcpy(b.data() + 12, pos, 12);
                std::memcpy(b.data() + 24, dir, 12);
                std::memcpy(b.data() + 36, &hash, 4);
                const bool ok = net::sniffer_inject_c2s(packet(cdmp::game::build_4090::kOpAttackByCollisionReq, b));
                log::info("Combat test T3: AttackByCollisionReq(0x{:08X} at {:.1f} m, hash 0x{:08X}) {}",
                          npc->key, npc->distance, hash, ok ? "queued" : "NOT queued");
            }
        }
        f6_was = f6;
        f7_was = f7;
    }
}

// Single-PC mirror (dev): F9 spawns a copy of the player that replays the
// player's own events after `delay_ms`, F10 removes it, F11 pauses it. Same
// sender (local_capture) and receiver (remote_puppet) as co-op, minus the
// network and with the same game clock on both ends.
void mirror_hotkey_loop(uint32_t delay_ms) {
    log::info("Mirror hotkeys active: F9 = spawn your copy, F10 = remove it, "
              "F11 = mirroring on/off (delay {} ms)", delay_ms);
    auto mirror_sink = [delay_ms](const proto::GameEvent& ev) {
        if (ev.kind == proto::EventKind::Damage) return;  // same world: would double every hit
        net::puppet_event(ev, static_cast<int64_t>(delay_ms), delay_ms);
    };
    game::PlayerReader reader;
    reader.init();
    bool mirror_on = true;
    bool f9_was = false, f10_was = false, f11_was = false;
    while (!stop_requested(50)) {
        const bool f9 = (GetAsyncKeyState(VK_F9) & 0x8000) != 0;
        const bool f10 = (GetAsyncKeyState(VK_F10) & 0x8000) != 0;
        const bool f11 = (GetAsyncKeyState(VK_F11) & 0x8000) != 0;
        if (f11 && !f11_was) {
            mirror_on = !mirror_on;
            log::info("Mirror {}", mirror_on ? "ON" : "OFF");
            net::capture_set_sink(mirror_on && net::puppet_spawned() ? net::EventSink(mirror_sink)
                                                                     : net::EventSink{});
        }
        if (f9 && !f9_was) {
            auto me = reader.read();
            auto info = me ? net::capture_spawn_info(me->position, me->rotation) : std::nullopt;
            if (!me) {
                log::warn("F9: player not in world ({})", reader.last_failure());
            } else if (!info) {
                log::warn("F9: no templates yet (load a save with the sniffer on, then try again)");
            } else if (net::puppet_spawn(*info)) {
                if (mirror_on) net::capture_set_sink(mirror_sink);
            }
        }
        if (f10 && !f10_was) {
            net::capture_set_sink({});
            if (!net::puppet_remove()) log::warn("F10: nothing to remove");
        }
        f9_was = f9;
        f10_was = f10;
        f11_was = f11;
    }
    net::capture_set_sink({});
}

// With NVIDIA Streamline (DLSS / frame generation) in the game, the overlay's
// probe device + swap chain went in at the title screen and Streamline faulted
// at once on the game's render thread (sl.interposer.dll+0x29D8D reading 0,
// machiats 12-04 21:56, 86 ms after; the run before installed fine: a race
// with its start-up). There it waits until the player has been in the world
// for a few seconds, when Streamline is settled.
// 12-09: the probe device is on the software adapter (DARKL's NVIDIA driver faulted on a graphics-card one).
// 0.5.59: it finds the very same functions as a graphics-card probe (Azero273: Present at dxgi+0x?A830, vtable
// +0x?94A8 in 40 sessions either way), so a slow first frame is no reason to go back to the graphics card
// (0.5.56-0.5.58 did, with a flag file; that file is now ignored). Some setups (frame generation) send no frame
// through DXGI's Present for many minutes - only noted.
// 0.5.65 (bruno 12-11, twice in a row on game 1.0.0.4014): the overlay's probe swap chain failed and the game
// crashed 2 ms later in D3D12Core. The overlay is a nicety, so on that PC it stays off for later runs:
// cdmp_overlay_probe.txt is written before the probe and removed when it returns (if a run dies inside the probe,
// the next run finds it); a failed probe writes cdmp_overlay_off.txt. Deleting that file tries again.
std::wstring g_overlay_dir;
// 0.5.77 (Furkan 12-12, twice in a row on 0.5.76 with Streamline): the overlay went in fine and drew ~430 frames,
// then the game crashed 16-18 s later with no fault of ours caught. cdmp_overlay_armed.txt is written when the
// overlay goes in and removed after 3 minutes of running; found at the next start after an UNCLEAN exit = an early
// crash with the overlay on. Two such runs in a row (cdmp_overlay_early_crashes.txt) turn the overlay off on that PC.
bool g_prev_unclean = false;
// 0.5.102: when the overlay went in (GetTickCount64, 0 = not yet) and where the crash handler leaves its note -
// a fixed buffer, filled before the overlay goes in, so the handler allocates nothing.
std::atomic<uint64_t> g_overlay_in_ms{0};
wchar_t g_overlay_fault_path[MAX_PATH] = L"";

void overlay_fault_hook(const char* site) {
    const uint64_t in = g_overlay_in_ms.load(std::memory_order_relaxed);
    if (!in || !g_overlay_fault_path[0] || !overlay_guard::fault_suspect(site, GetTickCount64() - in)) return;
    const HANDLE h = CreateFileW(g_overlay_fault_path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL,
                                 nullptr);
    if (h == INVALID_HANDLE_VALUE) return;
    char text[160];
    const int n = std::snprintf(text, sizeof text, "fault at %s right after the overlay went in\n", site);
    DWORD wrote = 0;
    if (n > 0) WriteFile(h, text, static_cast<DWORD>(n < static_cast<int>(sizeof text) ? n : sizeof text - 1), &wrote, nullptr);
    CloseHandle(h);
}

void write_text_file(const std::wstring& path, const std::string& text) {
    if (FILE* f = _wfopen(path.c_str(), L"w")) {
        std::fputs(text.c_str(), f);
        std::fclose(f);
    }
}

bool file_exists(const std::wstring& path) { return GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES; }

// 0.5.133: the off file names the version that wrote it (see overlay_guard::retry_off_for_new_version).
void write_off(const std::wstring& off, const std::string& text) {
    write_text_file(off, text + "mod " CDMP_VERSION "\n");
}

std::string read_small_text(const std::wstring& path) {
    std::string text;
    if (FILE* f = _wfopen(path.c_str(), L"r")) {
        char buf[512];
        size_t n = 0;
        while ((n = std::fread(buf, 1, sizeof buf, f)) > 0 && text.size() < 4096) text.append(buf, n);
        std::fclose(f);
    }
    return text;
}

// 0.5.107 (Codfish 12-13): the early-crash rule below turned the overlay off on his PC after two crashes that were
// the game's own code (exe+0xA02681, the horse-join copy), nothing to do with the overlay. When the game's crash
// handler speaks ("[Crash]", seen by the game-error sink) and our last Fault line was in the exe within 3 s, that
// crash is noted in cdmp_crash_in_game_code.txt; the next start reads it (g_prev_crash_in_game) and that run is not
// counted against the overlay. A Streamline crash faults in a DLL (or not where we catch it): still counted.
std::string g_prev_crash_in_game;
// 0.5.111 (TexasDog 12-14): was the overlay in, under 3 min, in the run right before this one? Read and deleted once at
// start. A run that quit cleanly before 3 min left cdmp_overlay_armed.txt; the next run was closed at the menu before the
// overlay went in, and the run after that counted that unclean exit as an overlay crash.
bool g_prev_armed = false;
void note_crash_cause() {
    static std::atomic<bool> done{false};
    if (g_overlay_dir.empty() || done.exchange(true)) return;
    const std::string site = crash_log_last_site();
    const unsigned long long at = crash_log_last_ms();
    if (site.rfind("exe+", 0) != 0 || site.find("another mod") != std::string::npos || !at ||
        GetTickCount64() - at > 3000) {
        return;
    }
    write_text_file(g_overlay_dir + L"cdmp_crash_in_game_code.txt", site + "\n");
}

void install_overlay_now() {
    const std::wstring off = g_overlay_dir + L"cdmp_overlay_off.txt";
    const std::wstring probe = g_overlay_dir + L"cdmp_overlay_probe.txt";
    if (!g_overlay_dir.empty() && file_exists(probe)) {
        DeleteFileW(probe.c_str());
        write_off(off, "The previous run ended while the overlay was being set up. The overlay (on-screen notices) "
                             "stays off on this PC. Delete this file to try it again.\n");
        log::warn("Overlay: the previous run ended while the overlay was being set up; it stays off on this PC");
    }
    // 0.5.102: the crash handler saw a graphics fault right after the overlay went in, and that run ended
    // uncleanly: that is the Streamline crash (clcg4, bruno) - off after ONE crash, not two.
    const std::wstring fault_note = g_overlay_dir + L"cdmp_overlay_fault.txt";
    if (!g_overlay_dir.empty() && file_exists(fault_note)) {
        std::string what;
        if (FILE* f = _wfopen(fault_note.c_str(), L"r")) {
            char buf[160] = {};
            if (std::fgets(buf, sizeof buf, f)) what = buf;
            std::fclose(f);
        }
        while (!what.empty() && (what.back() == '\n' || what.back() == '\r')) what.pop_back();
        DeleteFileW(fault_note.c_str());
        if (g_prev_unclean) {
            write_off(off, "The game crashed in the graphics stack right after the overlay went in (" + what +
                                 "). The overlay (on-screen notices) stays off on this PC. Delete this file to try it "
                                 "again.\n");
            log::warn("Overlay: the previous run crashed right after the overlay went in ({}); it stays off on this PC "
                      "(co-op works without it)", what);
        }
    }
    // 0.5.107: off files from the early-crash rule (0.5.77-0.5.106) may be game-code crashes (Codfish 12-13): one
    // more try under the rule above. A real Streamline PC is caught again by the fault note (0.5.102) at its next crash.
    const std::wstring retried_early = g_overlay_dir + L"cdmp_overlay_retried_early.txt";
    if (!g_overlay_dir.empty() && file_exists(off) && !file_exists(retried_early)) {
        std::string text;
        if (FILE* f = _wfopen(off.c_str(), L"r")) {
            char buf[160] = {};
            if (std::fgets(buf, sizeof(buf), f)) text = buf;
            std::fclose(f);
        }
        if (text.rfind("The game crashed within 3 minutes of the overlay going in", 0) == 0) {
            DeleteFileW(off.c_str());
            DeleteFileW((g_overlay_dir + L"cdmp_overlay_early_crashes.txt").c_str());
            write_text_file(retried_early, "The overlay was off after early crashes; it was tried again once (0.5.107).\n");
            log::info("Overlay: it was off after two early crashes (older rule, which also counted the game's own "
                      "crashes); trying it once more");
        }
    }
    const std::wstring armed = g_overlay_dir + L"cdmp_overlay_armed.txt";
    const std::wstring early = g_overlay_dir + L"cdmp_overlay_early_crashes.txt";
    if (!g_overlay_dir.empty() && g_prev_armed) {
        g_prev_armed = false;
        if (g_prev_unclean && !g_prev_crash_in_game.empty()) {
            log::info("Overlay: the previous run crashed in the game's own code ({}), not the overlay; not counted "
                      "against it", g_prev_crash_in_game);
        } else if (g_prev_unclean) {
            int n = 0;
            if (FILE* f = _wfopen(early.c_str(), L"r")) {
                if (std::fscanf(f, "%d", &n) != 1) n = 0;
                std::fclose(f);
            }
            ++n;
            write_text_file(early, std::to_string(n) + "\n");
            if (n >= 2) {
                write_off(off, "The game crashed within 3 minutes of the overlay going in, " + std::to_string(n) +
                                     " runs in a row. The overlay (on-screen notices) stays off on this PC. "
                                     "Delete this file to try it again.\n");
                log::warn("Overlay: the game crashed within 3 min of the overlay going in, {} runs in a row; it stays "
                          "off on this PC (co-op works without it)", n);
            } else {
                log::warn("Overlay: the previous run crashed within 3 min of the overlay going in (once; a second time "
                          "in a row turns it off on this PC)");
            }
        }
    }
    // 0.5.96 (Azero273 12-12): a failed probe used to turn the overlay off for good even when the game ran on
    // fine (his overlay had worked hours earlier). Now a failed probe only leaves cdmp_overlay_probe_failed.txt,
    // removed after 60 s of the game running on; found at the next start after an UNCLEAN exit = the game died
    // soon after a failed probe (bruno's crash 2 ms later) -> off on this PC. A clean exit just tries again.
    const std::wstring failed = g_overlay_dir + L"cdmp_overlay_probe_failed.txt";
    if (!g_overlay_dir.empty() && file_exists(failed)) {
        DeleteFileW(failed.c_str());
        if (g_prev_unclean) {
            write_off(off, "The overlay's probe swap chain failed on this PC and the game ended soon after. "
                                 "The overlay (on-screen notices) stays off here. Delete this file to try it again.\n");
            log::warn("Overlay: the previous run ended soon after the overlay's setup failed; it stays off on this PC");
        } else {
            log::info("Overlay: the previous run's setup failed but the game ran on; trying again");
        }
    }
    // Off files written by 0.5.65-0.5.95 for one failed probe alone get one more try under the rule above.
    const std::wstring retried = g_overlay_dir + L"cdmp_overlay_retried.txt";
    if (!g_overlay_dir.empty() && file_exists(off) && !file_exists(retried)) {
        std::string text;
        if (FILE* f = _wfopen(off.c_str(), L"r")) {
            char buf[160] = {};
            if (std::fgets(buf, sizeof(buf), f)) text = buf;
            std::fclose(f);
        }
        if (text.rfind("The overlay's probe swap chain failed on this PC (on one PC", 0) == 0) {
            DeleteFileW(off.c_str());
            write_text_file(retried, "The overlay was off after one failed setup; it was tried again once.\n");
            log::info("Overlay: it was off after one failed setup (older rule); trying it once more");
        }
    }
    // 0.5.133 (machiats 12-19): an off file from another mod version gets one fresh try on this one (at most
    // overlay_guard::kMaxVersionRetries times on a PC). One written by this version stays.
    const std::wstring version_retries = g_overlay_dir + L"cdmp_overlay_version_retries.txt";
    if (!g_overlay_dir.empty() && file_exists(off)) {
        const std::string text = read_small_text(off);
        int n = 0;
        if (FILE* f = _wfopen(version_retries.c_str(), L"r")) {
            if (std::fscanf(f, "%d", &n) != 1) n = 0;
            std::fclose(f);
        }
        if (overlay_guard::retry_off_for_new_version(text, CDMP_VERSION, n)) {
            std::string by = overlay_guard::off_file_version(text);
            if (by.empty()) by = "0.5.132 or older";
            DeleteFileW(off.c_str());
            write_text_file(version_retries, std::to_string(n + 1) + "\n");
            log::info("Overlay: it was turned off on this PC by {}; trying it once on {} (fresh try {} of {})", by,
                      CDMP_VERSION, n + 1, overlay_guard::kMaxVersionRetries);
        }
    }
    if (!g_overlay_dir.empty() && file_exists(off)) {
        log::warn("Overlay: off on this PC (its setup failed here before and the game crashed; delete "
                  "cdmp_overlay_off.txt in the game's bin64 folder to try again). Co-op works without it.");
        return;
    }
    if (!g_overlay_dir.empty()) {
        write_text_file(probe, "overlay probe running\n");
        if (fault_note.size() < MAX_PATH) {
            wcscpy_s(g_overlay_fault_path, fault_note.c_str());
            crash_log_on_fault(overlay_fault_hook);
            g_overlay_in_ms.store(GetTickCount64(), std::memory_order_relaxed);
        }
    }
    const bool installed = render::install(render::hud_draw, true);
    if (!g_overlay_dir.empty()) {
        DeleteFileW(probe.c_str());
        if (!installed && render::status().last_error == "dummy swap chain failed") {
            write_text_file(failed, "overlay probe failed; removed if the game runs on for 60 s\n");
            log::warn("Overlay: setup failed this run (co-op works without it); it is tried again next start unless "
                      "the game ends within a minute");
            CloseHandle(CreateThread(
                nullptr, 0,
                [](LPVOID) -> DWORD {
                    if (stop_requested(60000)) return 0;
                    DeleteFileW((g_overlay_dir + L"cdmp_overlay_probe_failed.txt").c_str());
                    // 0.5.103 (TexasDog 12-13, two starts in a row; Azero273's had drawn 1,000+ frames the run
                    // before his failed): the probe's 0x887A0005 comes and goes - one more try this run, a minute
                    // on, instead of no overlay until the next start. A second failure waits for the next start.
                    static std::atomic<bool> retried{false};
                    if (!retried.exchange(true)) {
                        log::info("Overlay: the game ran on for a minute after the failed setup; trying it once more");
                        install_overlay_now();
                    }
                    return 0;
                },
                nullptr, 0, nullptr));
        }
    }
    if (!installed) return;
    if (!g_overlay_dir.empty()) {
        // 0.5.77: armed until 3 minutes of running (or a normal stop of the mod); see g_prev_unclean
        write_text_file(g_overlay_dir + L"cdmp_overlay_armed.txt", "overlay in since this run's start\n");
        CloseHandle(CreateThread(
            nullptr, 0,
            [](LPVOID) -> DWORD {
                stop_requested(180000);
                DeleteFileW((g_overlay_dir + L"cdmp_overlay_armed.txt").c_str());
                DeleteFileW((g_overlay_dir + L"cdmp_overlay_early_crashes.txt").c_str());   // it ran fine: count again from 0
                DeleteFileW((g_overlay_dir + L"cdmp_overlay_fault.txt").c_str());           // 0.5.102: a fault it survived
                return 0;
            },
            nullptr, 0, nullptr));
    }
    if (g_freeze_watch) freeze_watch_start(g_stop);
    CloseHandle(CreateThread(
        nullptr, 0,
        [](LPVOID) -> DWORD {
            for (int i = 0; i < 120 && !stop_requested(500); ++i) {
                if (render::status().presents > 0) return 0;
            }
            if (!stop_requested())
                log::info("Overlay: no frame through its hooks yet after 60 s (some setups, e.g. frame generation, "
                          "start sending them later)");
            return 0;
        },
        nullptr, 0, nullptr));
}

void install_overlay_when_in_world() {
    constexpr uint64_t kSettledMs = 8000;
    game::PlayerReader reader;
    if (reader.init()) {
        uint64_t since = 0;
        while (!stop_requested(500)) {
            const uint64_t now = GetTickCount64();
            if (!reader.read()) {
                since = 0;
                continue;
            }
            if (!since) since = now;
            if (now - since >= kSettledMs) break;
        }
        if (stop_requested()) return;
    }
    log::info("Overlay: in the world for {} s, installing it now", kSettledMs / 1000);
    install_overlay_now();
}

// Hooks are installed only once the game is fully up: installing the overlay
// at process start (creating our probe D3D12 device while the game and
// Streamline initialise theirs) left the game stuck on a black window.
DWORD WINAPI late_init(LPVOID param) {
    std::unique_ptr<LateInit> init(static_cast<LateInit*>(param));
    if (init->in_game) {
        log::info("Late init: waiting for the game to finish starting up");
        const auto world_slot = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr)) +
                                game::build_4090::kWorldSystemSlot;
        // WorldSystem exists from the title screen on, i.e. after the game
        // created its device and swap chain and started presenting.
        while (!stop_requested(500)) {
            uintptr_t world = 0;
            game::safe_read(world_slot, &world, sizeof world);
            if (world != 0 && game_window_visible()) break;
        }
        if (stop_requested(5000)) return 0;
        log::info("Late init: game is up, installing hooks");
    }
    if (init->in_game) log_other_mods();
    // After the game's start-up (its own first faults there are not ours).
    if (init->in_game) crash_log_install();
    bool sniffer_ok = false;
    if (init->sniffer && init->in_game) sniffer_ok = net::sniffer_install(init->dir, g_stop, init->record);
    if (sniffer_ok) {
        // The game's "Actor unpackInformation failed" names the actor in one
        // of its values (karna 11-29: 3rd value = the copy 0xB01F0001..3).
        game::game_errors_set_sink([](const char* text, const unsigned long long (&values)[4]) {
            if (std::strncmp(text, "[Crash]", 7) == 0) note_crash_cause();   // 0.5.107
            if (!std::strstr(text, "unpackInformation")) return;
            for (const unsigned long long v : values) {
                const auto key = static_cast<uint32_t>(v);
                if (static_cast<unsigned long long>(key) == v) net::enemy_note_game_error_key(key);
            }
        });
        game::game_errors_install();  // drained by the sniffer's writer thread
    }
    g_overlay_dir = init->dir;
    if (init->overlay) {
        if (init->in_game && GetModuleHandleW(L"sl.interposer.dll")) {
            log::info("Overlay: NVIDIA Streamline (DLSS) is in the game; the overlay goes in once you are in "
                      "the world (at the title screen it could crash Streamline)");
            CloseHandle(CreateThread(
                nullptr, 0, [](LPVOID) -> DWORD { install_overlay_when_in_world(); return 0; }, nullptr, 0,
                nullptr));
        } else {
            install_overlay_now();
        }
    }
    if (init->combat_tests && sniffer_ok) {
        CloseHandle(CreateThread(
            nullptr, 0, [](LPVOID) -> DWORD { combat_test_loop(); return 0; }, nullptr, 0, nullptr));
    }
    // Templates and injection both live in the sniffer's hooks.
    if (init->two_friends) {
        net::two_friends_test_loop(g_stop, sniffer_ok, init->minimap_icon);
    } else if ((init->coop || init->clone_hotkeys) && !sniffer_ok) {
        log::warn("Co-op and the mirror need the sniffer ([sniffer] enabled=1); not active");
    } else if (init->coop) {
        // Combat values learnt in earlier sessions, and kept from now on
        // (cdmp_learnt.txt; learnt also while playing alone).
        net::learnt_load(init->dir);
        CloseHandle(CreateThread(
            nullptr, 0,
            [](LPVOID p) -> DWORD {
                std::unique_ptr<std::wstring> dir(static_cast<std::wstring*>(p));
                net::learnt_save_loop(*dir, g_stop);
                return 0;
            },
            new std::wstring(init->dir), 0, nullptr));
        // The co-op link sets the puppet offset (it depends on who is connected).
        net::puppet_set_horse_enabled(init->coop_horse);
        if (init->coop_horse) log::info("Co-op: the other player's horse copy is on ([coop] horse=1, test build)");
        net::puppet_set_equip_enabled(init->coop_equip);
        // The mirrored damage and the other player's hits on our enemies'
        // copies would both hurt the same enemy: hits win.
        if (init->coop_damage && init->guest_hits) log::info("Co-op: mirrored damage off ([coop] guest_hits=1)");
        net::capture_set_damage_enabled(init->coop_damage && !init->guest_hits);
        net::puppet_install_climb_fix();
        net::puppet_install_rope_bend();
        // Horse and enemy copies (the other player may send theirs at any
        // time) need the crash containment (docs/INFORME-CABALLO-CRASH.md)
        // and the action-layer guards; without them they are refused.
        const bool contained = net::horse_diag_install(/*contain=*/true);
        const bool guarded = contained && net::puppet_install_layer_guards();
        if (!contained) {
            net::puppet_set_horse_enabled(false);
            log::warn("Horse and enemy copies disabled: their crash containment could not be installed");
        } else if (!guarded) {
            log::warn("Enemy copies disabled: their crash guards could not be installed");
        }
        net::enemy_set_receive_enabled(guarded);
        // Sending OUR enemies (Ctrl+F6 / Ctrl+F7): the host only.
        if (init->enemy_relay && guarded) {
            CloseHandle(CreateThread(
                nullptr, 0, [](LPVOID) -> DWORD { net::enemy_test_loop(g_stop); return 0; }, nullptr, 0, nullptr));
        }
        net::capture_install_equip_hook();
        if (init->attack_probe) {
            CloseHandle(CreateThread(
                nullptr, 0, [](LPVOID) -> DWORD { net::attack_probe_loop(g_stop); return 0; }, nullptr, 0, nullptr));
        }
        if (init->piece4_test) {
            CloseHandle(CreateThread(
                nullptr, 0, [](LPVOID) -> DWORD { net::piece4_test_loop(g_stop); return 0; }, nullptr, 0, nullptr));
        }
        net::guest_hits_set_enabled(init->guest_hits, init->guest_hit_stagger);
        net::hits_set_react(init->player_hit_react, init->player_hit_lethal);
        net::puppet_map_pin_style(init->pin_shape, init->pin_colour);
        // Before any puppet loads: the game picks its icon when it spawns.
        const bool minimap = net::puppet_minimap_install(init->minimap_icon);
        if ((init->aggro_test || init->enemies_target_copy) && net::aggro_test_install()) {
            net::aggro_set_copy_targetable(init->enemies_target_copy);
            net::aggro_set_copy_attack_slots(init->enemies_target_copy ? init->copy_attack_slots : 0);
            net::hits_set_enabled(init->enemies_target_copy);
            if (init->aggro_test) {
                CloseHandle(CreateThread(
                    nullptr, 0, [](LPVOID) -> DWORD { net::aggro_test_loop(g_stop); return 0; }, nullptr, 0,
                    nullptr));
            }
        }
        net::coop_set_ready();
        if (minimap) {
            CloseHandle(CreateThread(
                nullptr, 0,
                [](LPVOID cycle) -> DWORD {
                    if (cycle) {
                        minimap_cycle_loop();
                    } else {
                        while (!stop_requested(1000)) net::puppet_minimap_tick();
                    }
                    return 0;
                },
                init->minimap_cycle ? reinterpret_cast<LPVOID>(1) : nullptr, 0, nullptr));
        }
        if (init->clone_hotkeys) log::info("Mirror hotkeys off while co-op is enabled");
    } else if (init->clone_hotkeys) {
        net::puppet_set_offset(init->mirror_offset_m);
        net::puppet_install_climb_fix();
        net::capture_install_equip_hook();
        mirror_hotkey_loop(init->mirror_delay_ms);
    }
    return 0;
}

DWORD WINAPI worker(LPVOID) {
    const std::wstring dir = dir_of(module_path(g_self));
    log::open(dir + L"cdmp.log");
    live_log::begin();
    log::info("=== Crimson Desert Multiplayer {} (build {:08X}{}, protocol {}) ===", CDMP_VERSION, kModBuild,
              CDMP_BUILD_DIRTY ? " + local changes" : "", proto::kVersion);
    log::info("Mod file: {}", narrow(module_path(g_self)));
    log_loader();
    handle_duplicate_copies(g_self);
    // Before anything else rewrites it: how did the previous run end?
    const std::string previous_exit = last_exit::begin(
        dir, std::format("{} (build {:08X}{})", CDMP_VERSION, kModBuild, CDMP_BUILD_DIRTY ? "+" : ""));
    if (!previous_exit.empty()) log::warn("Last exit: {}", previous_exit);
    g_prev_unclean = !previous_exit.empty();   // 0.5.77: an early crash with the overlay on (install_overlay_now)
    {   // 0.5.107: was the previous run's crash in the game's own code? (note_crash_cause) Read once, here, so a note
        // from an older run never excuses a later crash.
        const std::wstring note = dir + L"cdmp_crash_in_game_code.txt";
        if (FILE* f = _wfopen(note.c_str(), L"r")) {
            char buf[100] = {};
            if (std::fgets(buf, sizeof buf, f)) g_prev_crash_in_game = buf;
            std::fclose(f);
            while (!g_prev_crash_in_game.empty() &&
                   (g_prev_crash_in_game.back() == '\n' || g_prev_crash_in_game.back() == '\r')) {
                g_prev_crash_in_game.pop_back();
            }
            DeleteFileW(note.c_str());
            if (!g_prev_unclean) g_prev_crash_in_game.clear();
        }
    }
    {   // 0.5.111: the overlay's armed mark belongs to the previous run only (g_prev_armed)
        const std::wstring armed = dir + L"cdmp_overlay_armed.txt";
        g_prev_armed = file_exists(armed);
        if (g_prev_armed) DeleteFileW(armed.c_str());
    }
    check_prestart_crashes(dir, previous_exit);

    try {
        const bool in_game = log_process_info();
        Config cfg = load_config(dir + L"cdmp.ini");
        // The two-friends test (docs/PLAN-3-PLAYERS.md, stage 0): asked for with an empty file, for one start of
        // the game only (the file goes at once, so a crash never brings the test back by itself).
        bool two_friends = false;
        if (const std::wstring ask = dir + L"cdmp_test_two_friends.txt"; in_game && file_exists(ask)) {
            if (DeleteFileW(ask.c_str())) {
                two_friends = true;
                cfg.coop_enabled = cfg.net_enabled = cfg.dev_clone_hotkeys = false;
                cfg.sniffer_enabled = cfg.overlay_enabled = true;
                log::info("Two-friends test: ON for this start of the game; co-op is off meanwhile");
            } else {
                log::warn("Two-friends test: cdmp_test_two_friends.txt cannot be deleted (error {}); not started",
                          GetLastError());
            }
        }
        // 12-10 (LA Luka): two Crimson Desert processes started within a second of each other, both with the
        // mod and the same cdmp.ini: both joined the same room as the same player, and each saw the other's
        // marker as an unclean exit. The second game on this PC stays offline and says so.
        bool second_game = false;
        if (in_game) {
            static HANDLE s_instance = nullptr;
            // Kept as well: tells whether the mod is already in this very process (two loaders).
            static HANDLE s_here = CreateMutexW(
                nullptr, FALSE, std::format(L"Local\\CDMP-CrimsonDesert-Game-{}", GetCurrentProcessId()).c_str());
            const bool twice_here = s_here && GetLastError() == ERROR_ALREADY_EXISTS;
            const auto take = [] {
                HANDLE h = CreateMutexW(nullptr, FALSE, L"Local\\CDMP-CrimsonDesert-Game");
                if (h && GetLastError() == ERROR_ALREADY_EXISTS) {
                    CloseHandle(h);
                    return false;
                }
                s_instance = h;  // kept until this game's process ends
                return true;
            };
            bool told = false;
            const auto turn = single_game::wait_for_turn(take, [&](uint32_t ms) {
                if (!told) {
                    told = true;
                    log::info("Start-up: the last Crimson Desert is still closing; waiting for it (up to {} s)",
                              single_game::kWaitMs / 1000);
                }
                Sleep(ms);
            });
            second_game = !turn.ours;
            if (second_game) {
                // A game frozen while closing holds the place for good; it is no second player. The mod twice in
                // this one game is no reason to go on, though.
                const auto others = other_games();
                for (const auto& o : others) {
                    log::info("Start-up: other game process {}: running {} s, window {}", o.pid,
                              o.age_s ? std::to_string(*o.age_s) : "?", o.window ? "yes" : "no");
                }
                if (others.empty()) log::info("Start-up: no other game process found");
                if (!twice_here && !single_game::really_running(others)) {
                    second_game = false;
                    s_instance = CreateMutexW(nullptr, FALSE, L"Local\\CDMP-CrimsonDesert-Game");
                    log::warn("Start-up: the last Crimson Desert froze while closing (no window); going on as usual");
                }
            }
            if (turn.ours && turn.waited_ms) {
                log::info("Start-up: the last Crimson Desert is gone after {:.1f} s; going on as usual",
                          turn.waited_ms / 1000.0);
            }
            if (second_game) {
                log::warn("Start-up: Crimson Desert is already running on this PC with the mod; this second copy "
                          "stays offline (close one of them)");
                CloseHandle(CreateThread(
                    nullptr, 0,
                    [](LPVOID) -> DWORD {
                        MessageBoxW(nullptr,
                                    L"Crimson Desert is already running on this PC.\n\nThis second copy of the game "
                                    L"stays offline so the two do not get in each other's way.\n\nClose both, and start the game "
                                    L"again. If you only see one, open Task Manager and end the other "
                                    L"CrimsonDesert.exe there.",
                                    L"Crimson Desert Multiplayer", MB_OK | MB_ICONWARNING | MB_SETFOREGROUND | MB_TOPMOST);
                        return 0;
                    },
                    nullptr, 0, nullptr));
            }
        }
        {
            live_log::Settings ls;
            ls.enabled = cfg.report_live_log;
            ls.dir = dir;
            ls.version = std::format("{} (build {:08X}{})", CDMP_VERSION, kModBuild, CDMP_BUILD_DIRTY ? "+" : "");
            ls.name = cfg.player_name;
            ls.host = cfg.net_role_host;
            ls.previous_exit = previous_exit;
            live_log::start(ls);
            if (cfg.report_live_log && cfg.report_capture && in_game) {
                capture_upload::Settings cs;
                cs.dir = dir;
                cs.version = ls.version;
                cs.name = cfg.player_name;
                cs.role = cfg.net_role_host ? "host" : "guest";
                cs.build = std::format("{:08X}", game::build_4090::kPeTimestamp);
                cs.ask = cfg.sniffer_enabled;
                capture_upload::start(cs);
            }
        }
        {
            updater::Settings us;
            us.enabled = cfg.update_auto;
            us.asi_path = module_path(g_self);
            us.version = CDMP_VERSION;
            updater::start(us);
        }
        log::info("Config: player '{}', peer {}:{}, {} Hz, net {}, co-op {}", cfg.player_name,
                  cfg.peer_host, cfg.peer_port, cfg.send_rate_hz, cfg.net_enabled ? "on" : "off",
                  cfg.coop_enabled ? "on" : "off");
        // Everything that changes behaviour, so a log sent by the other player
        // says how their game was set up.
        log::info("Config: net {} {} | coop delay {} ms, offset {:.2f} m, horse {}, equip {}, damage mirror {}, "
                  "map pin {}, minimap icon {:#x}, enemies target copy {}, guest hits {}, stagger {}, player react {} lethal {}",
                  cfg.net_transport_steam ? "steam" : cfg.net_transport_relay ? "relay" : "udp", cfg.net_role_host ? "host" : "guest", cfg.coop_delay_ms,
                  cfg.coop_offset_m, cfg.coop_horse, cfg.coop_equip, cfg.coop_damage, cfg.coop_map_pin,
                  cfg.coop_minimap_icon, cfg.coop_enemies_target_copy, cfg.coop_guest_hits, cfg.coop_guest_hit_stagger,
                  cfg.coop_player_hit_react, cfg.coop_player_hit_lethal);
        log::info("Config: dev clone {} combat {} minimap cycle {} aggro {} enemy relay {} piece4 {} | sniffer {} "
                  "record {} | overlay {}",
                  cfg.dev_clone_hotkeys, cfg.dev_combat_tests, cfg.dev_minimap_cycle, cfg.dev_aggro_test,
                  cfg.dev_enemy_relay, cfg.dev_piece4_test, cfg.sniffer_enabled, cfg.sniffer_record,
                  cfg.overlay_enabled);
        log::info("Config: playout delay {}-{} ms ({}), save backup {}, debug no timeout {}", cfg.coop_delay_floor_ms,
                  cfg.coop_delay_ms, cfg.coop_delay_floor_ms < cfg.coop_delay_ms ? "adaptive" : "fixed",
                  cfg.coop_save_backup, cfg.net_debug_no_timeout);
        log::info("Config: time sync {}", cfg.coop_time_sync == 1   ? "send ours"
                                          : cfg.coop_time_sync == 2 ? "take the other player's"
                                                                    : "off");
        log::info("Config: enemy zone (guest) {} | {:.0f} m on, {:.0f} m off | restore {} state {} | fight wait {} s | "
                  "node events {} | lab {} ({:.0f} m)",
                  cfg.coop_suppress == 2 ? "ON" : cfg.coop_suppress == 1 ? "dry run" : "off",
                  cfg.coop_suppress_radius_m, cfg.coop_suppress_off_m, cfg.coop_suppress_restore,
                  cfg.coop_suppress_restore_state, cfg.coop_suppress_wait_fight_s, cfg.coop_suppress_node_events,
                  cfg.coop_suppress_lab, cfg.coop_suppress_lab_radius_m);
        if (in_game && cfg.coop_enabled) {
            // 0.5.124 (Friend 12-17, a guest with the host's cdmp.ini): over Steam or the relay the host takes
            // enemies and the time of day only from the host, so a guest set to send them only made copies the
            // host threw away (1000+ "only the other role sends" a session). A guest leaves both to the host.
            const bool guest_strict = !cfg.net_role_host && (cfg.net_transport_steam || cfg.net_transport_relay);
            if (guest_strict && (cfg.coop_enemy_auto || cfg.coop_time_sync == 1)) {
                log::info("Config: you join as guest, so the host's settings here are not used:{}{}",
                          cfg.coop_enemy_auto ? " enemy_auto=1 (the host sends the enemies)" : "",
                          cfg.coop_time_sync == 1 ? " time sync 'send ours' (the host's time of day is taken)" : "");
            }
            net::enemy_set_auto(cfg.coop_enemy_auto && !cfg.coop_suppress_lab && !guest_strict);
            net::guest_hits_set_finish_arrow(cfg.coop_finish_arrow);
            net::guest_hits_set_hp_scale(cfg.coop_enemy_hp_scale);
            if (cfg.coop_no_menu_pause) net::menu_pause_install();
            if (cfg.coop_shared_quests == 1 && !cfg.coop_save_backup) {
                log::warn("Shared quests: off, they need save_backup=1");
            } else {
                net::quest_link_install(static_cast<net::QuestMode>(cfg.coop_shared_quests));
            }
            net::puppet_set_rope_lookup(cfg.dev_rope_piece_lookup);
            net::loot_set_enabled(cfg.coop_guest_loot && !cfg.net_role_host);
            net::puppet_minimap_set_enemy_offset(cfg.coop_enemy_minimap_icon);
            net::puppet_want_rope_bend(cfg.dev_rope_bend);
            net::time_sync_set_mode(guest_strict && cfg.coop_time_sync == 1
                                        ? net::TimeSyncMode::Apply
                                        : static_cast<net::TimeSyncMode>(cfg.coop_time_sync));
            net::time_sync_set_dev_key(cfg.dev_time_sync_key);
            // Phase 5: only the guest hides its own enemies (the host relays them).
            if (!cfg.net_role_host && cfg.coop_suppress != 0) {
                net::SuppressSettings s;
                s.mode = cfg.coop_suppress == 2 ? net::SuppressMode::On : net::SuppressMode::DryRun;
                s.radius_m = cfg.coop_suppress_radius_m;
                s.off_m = cfg.coop_suppress_off_m;
                s.restore = cfg.coop_suppress_restore;
                s.restore_state = cfg.coop_suppress_restore_state;
                s.wait_fight_s = cfg.coop_suppress_wait_fight_s;
                s.respawn_grace_s = cfg.coop_suppress_respawn_grace_s;
                s.node_events = cfg.coop_suppress_node_events;
                s.lab = cfg.coop_suppress_lab;
                s.lab_radius_m = cfg.coop_suppress_lab_radius_m;
                s.english = cfg.overlay_english;
                net::suppress_configure(s);
                if (s.lab) log::info("Suppress lab: automatic enemy copies off (they would be hidden too)");
            }
        }

        if (cfg.startup_delay_ms > 0 && stop_requested(cfg.startup_delay_ms)) return 0;

        LocalSource local(in_game);

        // The overlay only makes sense inside the game; a test host would
        // otherwise keep patched DXGI vtables pointing into an unloaded DLL.
        // cdmp_dx12_test opts in explicitly (and never unloads the mod).
        const bool overlay_allowed =
            in_game || GetEnvironmentVariableW(L"CDMP_TEST_OVERLAY", nullptr, 0) > 0;
        const bool overlay = overlay_allowed && cfg.overlay_enabled;
        g_freeze_watch = cfg.report_freeze_watch;
        const bool sniffer = in_game && cfg.sniffer_enabled;
        if (in_game && !cfg.overlay_enabled) log::info("Overlay disabled in cdmp.ini");
        if (in_game && !cfg.sniffer_enabled) log::info("Sniffer disabled in cdmp.ini");
        net::puppet_set_ride_follow(cfg.coop_ride_follow);
        if (overlay || sniffer) {
            if (overlay) render::hud_configure({cfg.overlay_self_marker, cfg.overlay_english, cfg.voice_enabled ? cfg.voice_ptt_key : 0});
            g_late_thread = CreateThread(nullptr, 0, late_init,
                                         new LateInit{in_game, overlay, sniffer,
                                                      in_game && cfg.dev_clone_hotkeys,
                                                      cfg.dev_mirror_delay_ms, cfg.dev_mirror_offset_m,
                                                      in_game && cfg.coop_enabled, cfg.coop_offset_m,
                                                      cfg.coop_horse, cfg.coop_horse_wanted, cfg.coop_equip, cfg.coop_damage,
                                                      in_game && cfg.dev_combat_tests, cfg.sniffer_record,
                                                      dir, cfg.coop_minimap_icon, cfg.dev_minimap_cycle,
                                                      in_game && cfg.dev_aggro_test,
                                                      cfg.coop_enemies_target_copy,
                                                      in_game && cfg.dev_enemy_relay,
                                                      in_game && cfg.dev_piece4_test,
                                                      in_game && two_friends,
                                                      cfg.coop_guest_hits, cfg.coop_guest_hit_stagger,
                                                      cfg.coop_player_hit_react, cfg.coop_player_hit_lethal,
                                                      in_game && cfg.dev_attack_probe, cfg.coop_copy_attack_slots,
                                                      cfg.coop_map_pin_shape, cfg.coop_map_pin_colour},
                                         0, nullptr);
        }

        if (cfg.net_enabled && !second_game) run_network(cfg, local);
    } catch (const std::exception& e) {
        log::error("Unhandled exception in worker: {}", e.what());
    } catch (...) {
        log::error("Unhandled non-standard exception in worker");
    }

    log::info("Worker exiting");
    return 0;
}

}  // namespace

void on_process_exit() { last_exit::on_process_exit(); }

void start(HMODULE self) {
    g_self = self;
    g_stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    g_thread = CreateThread(nullptr, 0, worker, nullptr, 0, nullptr);
}

void stop() {
    if (!g_thread) return;
    SetEvent(g_stop);
    WaitForSingleObject(g_thread, 10000);
    CloseHandle(g_thread);
    if (g_late_thread) {
        WaitForSingleObject(g_late_thread, 10000);
        CloseHandle(g_late_thread);
        g_late_thread = nullptr;
    }
    CloseHandle(g_stop);
    g_thread = nullptr;
    g_stop = nullptr;
    last_exit::mark_clean();
    capture_upload::stop();
    live_log::stop();
    log::close();
}

}  // namespace cdmp
