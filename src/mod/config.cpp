#include "mod/config.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cwchar>

namespace cdmp {
namespace {

constexpr wchar_t kDefaultIni[] =
    L"; Crimson Desert Multiplayer (cdmp) settings\r\n"
    L"[general]\r\n"
    L"player_name=Player\r\n"
    L"; Wait before starting, in milliseconds\r\n"
    L"startup_delay_ms=0\r\n"
    L"\r\n"
    L"[net]\r\n"
    L"enabled=1\r\n"
    L"; steam = play with a Steam friend; relay = anyone with the room code ([relay]);\r\n"
    L"; udp = tests on this PC only (cdmp_peer.exe)\r\n"
    L"transport=udp\r\n"
    L"; guest connects to the host or to cdmp_peer; host waits for one player\r\n"
    L"role=guest\r\n"
    L"; UDP: address of the host or of cdmp_peer.exe (a UDP host listens on peer_port)\r\n"
    L"peer_host=127.0.0.1\r\n"
    L"peer_port=37015\r\n"
    L"send_rate_hz=20\r\n"
    L"; Host: players to refuse, in a text file next to this one (one SteamID64 or player name\r\n"
    L"; per line, # comments), e.g. ban_list=cdmp_bans.txt. Empty = off.\r\n"
    L"ban_list=\r\n"
    L"; 1 = wait 1 hour (not 5 s) before a silent peer counts as gone; only for debugging\r\n"
    L"debug_no_timeout=0\r\n"
    L"\r\n"
    L"[steam]\r\n"
    L"; Guest: the host's SteamID64 (empty = the only friend playing Crimson Desert)\r\n"
    L"; Host: accept only this friend (empty = any friend playing)\r\n"
    L"peer_steamid=\r\n"
    L"\r\n"
    L"[relay]\r\n"
    L"; transport=relay: address of the relay, host:port\r\n"
    L"server=\r\n"
    L"; Host: leave empty and a room code is made (written in cdmp.log); give it to your friend.\r\n"
    L"; Guest: the host's room code.\r\n"
    L"room=\r\n"
    L"; Host: 1 lists your room (code, name, players) on the public room list, so anyone can join. 0 = private.\r\n"
    L"public=0\r\n"
    L"; The name shown in that list (empty = your player name)\r\n"
    L"public_name=\r\n"
    L"\r\n"
    L"[overlay]\r\n"
    L"; 0 turns off the in-game overlay completely (no graphics hooks)\r\n"
    L"enabled=1\r\n"
    L"; Draw a cross on your own character (to check the projection)\r\n"
    L"self_marker=1\r\n"
    L"; Language of the panel's texts: en | es\r\n"
    L"language=en\r\n"
    L"\r\n"
    L"[sniffer]\r\n"
    L"; Needed for co-op (reads and sends the game's internal messages)\r\n"
    L"enabled=1\r\n"
    L"; 1 also records them to cdmp_packets_* files (50-100 MB per session), to report a problem\r\n"
    L"record=0\r\n"
    L"\r\n"
    L"[coop]\r\n"
    L"; 1 shows the other player (through cdmp_peer) as a character in your world\r\n"
    L"enabled=0\r\n"
    L"; Playout delay in ms: it adapts to the connection between delay_floor_ms and delay_ms\r\n"
    L"; (longer = smoother climbing, more lag). delay_floor_ms=delay_ms = a fixed delay.\r\n"
    L"delay_ms=300\r\n"
    L"delay_floor_ms=200\r\n"
    L"; 1 = copy your save folder before the first co-op connection of each session (newest 5 kept,\r\n"
    L"; in %LOCALAPPDATA%\\Pearl Abyss\\CD\\save_cdmp_backups)\r\n"
    L"save_backup=1\r\n"
    L"; EXPERIMENTAL. 1 = share quest steps: when one of you finishes a step the other has in progress, it is\r\n"
    L"; finished there too, and when both fight the same boss, each their own, damage from both counts on both.\r\n"
    L"; Both players need 1, and save_backup=1. 2 = only log our own steps. 0 = off.\r\n"
    L"shared_quests=0\r\n"
    L"; Sideways offset of the other player in metres (0 = exact position)\r\n"
    L"offset_m=0\r\n"
    L"\r\n"
    L"[report]\r\n"
    L"; 1 (default) sends this log live to the CDMP developer while you play, to help fix bugs\r\n"
    L"; (it has your player name; room codes are removed). Also sends the last log after a crash. 0 = off.\r\n"
    L"live_log=1\r\n"
    L"; 1 (default): if the CDMP developer asks for your session's packet capture to fix a bug, it is\r\n"
    L"; recorded and sent at the next start (needs live_log=1). 0 = never.\r\n"
    L"capture=1\r\n"
    L"\r\n"
    L"[update]\r\n"
    L"; 1 (default): a newer mod for your game version is downloaded and used from the next start. 0 = off.\r\n"
    L"auto=1\r\n";

std::wstring read_string(const std::wstring& path, const wchar_t* section, const wchar_t* key,
                         const std::string& fallback) {
    wchar_t buf[256];
    const std::wstring def(fallback.begin(), fallback.end());
    GetPrivateProfileStringW(section, key, def.c_str(), buf, 256, path.c_str());
    return buf;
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

uint32_t read_uint(const std::wstring& path, const wchar_t* section, const wchar_t* key,
                   uint32_t fallback) {
    return GetPrivateProfileIntW(section, key, static_cast<INT>(fallback), path.c_str());
}

// A distance in metres, within +-50; anything else keeps the fallback.
float read_metres(const std::wstring& path, const wchar_t* section, const wchar_t* key,
                  float fallback) {
    const std::wstring s = read_string(path, section, key, "");
    if (s.empty()) return fallback;
    wchar_t* end = nullptr;
    const float v = std::wcstof(s.c_str(), &end);
    return end != s.c_str() && std::isfinite(v) && std::fabs(v) <= 50.0f ? v : fallback;
}

// A number within [lo, hi]; anything else keeps the fallback.
float read_float(const std::wstring& path, const wchar_t* section, const wchar_t* key, float fallback, float lo,
                 float hi) {
    const std::wstring s = read_string(path, section, key, "");
    if (s.empty()) return fallback;
    wchar_t* end = nullptr;
    const float v = std::wcstof(s.c_str(), &end);
    return end != s.c_str() && std::isfinite(v) && v >= lo && v <= hi ? v : fallback;
}

// [net] ban_list: a bare file name in the folder of cdmp.ini, read and parsed.
void load_ban_list(const std::wstring& ini_path, Config& c) {
    const std::wstring name = read_string(ini_path, L"net", L"ban_list", "");
    c.ban_list_file = narrow(name);
    if (name.empty()) return;
    if (name.find_first_of(L"/\\:") != std::wstring::npos || name.find(L"..") != std::wstring::npos) {
        c.ban_list_note = "[net] ban_list must be a file name next to cdmp.ini, not a path; no ban list";
        return;
    }
    const size_t slash = ini_path.find_last_of(L"\\/");
    const std::wstring path = (slash == std::wstring::npos ? std::wstring() : ini_path.substr(0, slash + 1)) + name;
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        c.ban_list_note = "ban list " + c.ban_list_file + " not found next to cdmp.ini; no ban list";
        return;
    }
    std::string text(256 * 1024, '\0');
    DWORD got = 0;
    const bool ok = ReadFile(h, text.data(), static_cast<DWORD>(text.size()), &got, nullptr) != 0;
    CloseHandle(h);
    if (!ok) {
        c.ban_list_note = "ban list " + c.ban_list_file + " could not be read; no ban list";
        return;
    }
    text.resize(got);
    size_t skipped = 0;
    c.ban_list = parse_refuse_list(text, &skipped);
    c.ban_list_note = "ban list " + c.ban_list_file + ": " + std::to_string(c.ban_list.steam_ids.size()) +
                      " SteamID(s), " + std::to_string(c.ban_list.names.size()) + " name(s)" +
                      (skipped ? ", " + std::to_string(skipped) + " line(s) skipped" : "");
}

}  // namespace

Config load_config(const std::wstring& ini_path) {
    if (GetFileAttributesW(ini_path.c_str()) == INVALID_FILE_ATTRIBUTES) {
        HANDLE h = CreateFileW(ini_path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                               FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h != INVALID_HANDLE_VALUE) {
            // UTF-16 BOM so GetPrivateProfileStringW reads it as Unicode.
            const wchar_t bom = 0xFEFF;
            DWORD written = 0;
            WriteFile(h, &bom, sizeof bom, &written, nullptr);
            WriteFile(h, kDefaultIni, sizeof kDefaultIni - sizeof(wchar_t), &written, nullptr);
            CloseHandle(h);
        }
    }

    Config c;
    c.player_name = narrow(read_string(ini_path, L"general", L"player_name", c.player_name));
    // 0.5.80: a folder path typed or pasted as the name (12-12: 'Q:\Steam\steamapps\commo', the game folder
    // sits right above the name box) went to the other player and the room list.
    if (c.player_name.find_first_of("\\/:") != std::string::npos) c.player_name = "Player";
    c.startup_delay_ms = read_uint(ini_path, L"general", L"startup_delay_ms", c.startup_delay_ms);
    c.net_enabled = read_uint(ini_path, L"net", L"enabled", 1) != 0;
    c.peer_host = narrow(read_string(ini_path, L"net", L"peer_host", c.peer_host));
    c.peer_port = static_cast<uint16_t>(read_uint(ini_path, L"net", L"peer_port", c.peer_port));
    c.send_rate_hz = std::clamp(read_uint(ini_path, L"net", L"send_rate_hz", c.send_rate_hz), 1u, 60u);
    const auto transport = read_string(ini_path, L"net", L"transport", "udp");
    c.net_transport_steam = transport == L"steam";
    c.net_transport_relay = transport == L"relay";
    c.relay_server = narrow(read_string(ini_path, L"relay", L"server", ""));
    c.relay_fallback = read_uint(ini_path, L"relay", L"fallback", 1) != 0;
    c.relay_room = narrow(read_string(ini_path, L"relay", L"room", ""));
    c.relay_three = read_uint(ini_path, L"relay", L"players", 2) == 3;
    c.relay_public = read_uint(ini_path, L"relay", L"public", 0) != 0;
    c.relay_public_name = narrow(read_string(ini_path, L"relay", L"public_name", ""));
    load_ban_list(ini_path, c);
    c.net_role_host = read_string(ini_path, L"net", L"role", "guest") == L"host";
    c.net_debug_no_timeout = read_uint(ini_path, L"net", L"debug_no_timeout", 0) != 0;
    c.steam_peer_id = _wcstoui64(read_string(ini_path, L"steam", L"peer_steamid", "").c_str(), nullptr, 10);
    c.steam_route = read_uint(ini_path, L"net", L"steam_route", 0) != 0;
    c.steam_channel = static_cast<int>(read_uint(ini_path, L"steam", L"channel", 67));
    c.overlay_enabled = read_uint(ini_path, L"overlay", L"enabled", 1) != 0;
    c.overlay_self_marker = read_uint(ini_path, L"overlay", L"self_marker", 1) != 0;
    c.overlay_english = read_string(ini_path, L"overlay", L"language", "en") != L"es";
    c.sniffer_enabled = read_uint(ini_path, L"sniffer", L"enabled", 1) != 0;
    c.sniffer_record = read_uint(ini_path, L"sniffer", L"record", 0) != 0;  // only when asked for
    c.dev_clone_hotkeys = read_uint(ini_path, L"dev", L"clone_hotkeys", 0) != 0;
    c.dev_mirror_delay_ms = std::min(read_uint(ini_path, L"dev", L"mirror_delay_ms", 300), 5000u);
    c.dev_mirror_offset_m = read_metres(ini_path, L"dev", L"mirror_offset_m", c.dev_mirror_offset_m);
    c.dev_combat_tests = read_uint(ini_path, L"dev", L"combat_tests", 0) != 0;
    c.dev_minimap_cycle = read_uint(ini_path, L"dev", L"minimap_cycle", 0) != 0;
    c.dev_aggro_test = read_uint(ini_path, L"dev", L"aggro_test", 0) != 0;
    c.dev_enemy_relay = read_uint(ini_path, L"dev", L"enemy_relay", 0) != 0;
    c.dev_piece4_test = read_uint(ini_path, L"dev", L"piece4_test", 0) != 0;
    c.dev_attack_probe = read_uint(ini_path, L"dev", L"attack_probe", 0) != 0;
    c.coop_enabled = read_uint(ini_path, L"coop", L"enabled", 0) != 0;
    c.coop_delay_ms = std::clamp(read_uint(ini_path, L"coop", L"delay_ms", c.coop_delay_ms), 50u, 5000u);
    c.coop_delay_floor_ms =
        std::min(read_uint(ini_path, L"coop", L"delay_floor_ms", c.coop_delay_floor_ms), c.coop_delay_ms);
    c.coop_save_backup = read_uint(ini_path, L"coop", L"save_backup", 1) != 0;
    c.coop_offset_m = read_metres(ini_path, L"coop", L"offset_m", c.coop_offset_m);
    // Game 3850+: the rider's Moves no longer carry the horse's world transform; since
    // 0.5.74 the horse copy's pose is worked out from the rider's seat (ride_math.h).
    // Still off by default until tested in game: horse=1 turns it on.
    c.coop_horse_wanted = read_uint(ini_path, L"coop", L"horse", 0) != 0;
    c.coop_horse = c.coop_horse_wanted;
    c.coop_equip = read_uint(ini_path, L"coop", L"equip", 1) != 0;
    c.coop_ride_follow = read_uint(ini_path, L"coop", L"ride_follow", 1) != 0;
    c.coop_damage = read_uint(ini_path, L"coop", L"damage", 0) != 0;
    c.coop_map_pin = read_uint(ini_path, L"coop", L"map_pin", 1) != 0;
    c.coop_quick_chat = read_uint(ini_path, L"coop", L"quick_chat", 1) != 0;
    c.coop_partner_revive = read_uint(ini_path, L"coop", L"partner_revive", 1) != 0;
    c.coop_shared_quests = read_uint(ini_path, L"coop", L"shared_quests", 0);
    if (c.coop_shared_quests > 2) c.coop_shared_quests = 0;
    c.voice_enabled = read_uint(ini_path, L"voice", L"enabled", 1) != 0;
    c.voice_ptt_key = static_cast<int>(read_uint(ini_path, L"voice", L"ptt_key", 0x05));
    if (c.voice_ptt_key <= 0 || c.voice_ptt_key > 0xFE) c.voice_ptt_key = 0x05;
    c.voice_volume = read_float(ini_path, L"voice", L"volume", 1.0f, 0.0f, 2.0f);
    c.coop_no_menu_pause = read_uint(ini_path, L"coop", L"no_menu_pause", 1) != 0;
    c.coop_enemies_target_copy = read_uint(ini_path, L"coop", L"enemies_target_copy", 0) != 0;
    c.coop_guest_hits = read_uint(ini_path, L"coop", L"guest_hits", 0) != 0;
    c.coop_guest_hit_stagger = read_uint(ini_path, L"coop", L"guest_hit_stagger", 0) != 0;
    c.coop_player_hit_react = read_uint(ini_path, L"coop", L"player_hit_react", 0) != 0;
    c.coop_player_hit_lethal = read_uint(ini_path, L"coop", L"player_hit_lethal", 0) != 0;
    c.coop_time_sync = static_cast<int>(std::min(read_uint(ini_path, L"coop", L"time_sync", 0), 2u));
    c.dev_time_sync_key = read_uint(ini_path, L"dev", L"time_sync_key", 0) != 0;
    c.coop_enemy_auto = read_uint(ini_path, L"coop", L"enemy_auto", 1) != 0;
    c.coop_finish_arrow = read_uint(ini_path, L"coop", L"finish_arrow", 1) != 0;
    c.coop_enemy_hp_scale = read_float(ini_path, L"coop", L"enemy_hp_scale", 1.5f, 1.0f, 4.0f);
    c.dev_rope_piece_lookup = read_uint(ini_path, L"dev", L"rope_piece_lookup", 0) != 0;
    c.coop_guest_loot = read_uint(ini_path, L"coop", L"guest_loot", 0) != 0;
    c.dev_rope_bend = read_uint(ini_path, L"dev", L"rope_bend", 0) != 0;
    {
        const std::wstring v = read_string(ini_path, L"coop", L"enemy_minimap_icon", "");
        if (!v.empty()) c.coop_enemy_minimap_icon = static_cast<int>(std::wcstol(v.c_str(), nullptr, 0));
    }
    c.coop_copy_attack_slots = static_cast<int>(std::min(read_uint(ini_path, L"coop", L"copy_attack_slots", 0), 8u));
    c.coop_map_pin_shape = static_cast<uint8_t>(std::min(read_uint(ini_path, L"coop", L"map_pin_shape", 4), 13u));
    c.coop_map_pin_colour = static_cast<uint8_t>(std::min(read_uint(ini_path, L"coop", L"map_pin_colour", 14), 14u));
    {
        // 0 / off, dry, 1 / on; anything else is the dry run.
        const std::wstring v = read_string(ini_path, L"coop", L"suppress", "dry");
        c.coop_suppress = (v == L"0" || v == L"off") ? 0 : (v == L"1" || v == L"on") ? 2 : 1;
        c.coop_suppress_radius_m = read_float(ini_path, L"coop", L"suppress_radius_m", 150.0f, 50.0f, 300.0f);
        c.coop_suppress_off_m = read_float(ini_path, L"coop", L"suppress_off_m", c.coop_suppress_radius_m + 100.0f,
                                           c.coop_suppress_radius_m + 5.0f, c.coop_suppress_radius_m + 100.0f);
        c.coop_suppress_restore = read_uint(ini_path, L"coop", L"suppress_restore", 1) != 0;
        c.coop_suppress_restore_state = read_uint(ini_path, L"coop", L"suppress_restore_state", 1) != 0;
        c.coop_suppress_wait_fight_s = std::min(read_uint(ini_path, L"coop", L"suppress_wait_fight_s", 60), 600u);
        c.coop_suppress_respawn_grace_s =
            std::min(read_uint(ini_path, L"coop", L"suppress_respawn_grace_s", 60), 180u);
        c.coop_suppress_node_events = read_uint(ini_path, L"coop", L"suppress_node_events", 0) != 0;
        c.coop_suppress_lab = read_uint(ini_path, L"coop", L"suppress_lab", 0) != 0;
        c.coop_suppress_lab_radius_m = read_float(ini_path, L"coop", L"suppress_lab_radius_m", 60.0f, 10.0f, 300.0f);
    }
    {
        // Decimal or 0x-hex; "-1" diagnostic.
        const std::wstring v = read_string(ini_path, L"coop", L"minimap_icon", "");
        if (!v.empty()) c.coop_minimap_icon = static_cast<int>(std::wcstol(v.c_str(), nullptr, 0));
    }
    c.report_live_log = read_uint(ini_path, L"report", L"live_log", 1) != 0;
    c.report_capture = read_uint(ini_path, L"report", L"capture", 1) != 0;
    c.report_freeze_watch = read_uint(ini_path, L"report", L"freeze_watch", 1) != 0;
    c.update_auto = read_uint(ini_path, L"update", L"auto", 1) != 0;
    return c;
}

}  // namespace cdmp
