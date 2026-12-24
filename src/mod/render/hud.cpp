#include "mod/render/hud.h"

#include <windows.h>

#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <format>
#include <mutex>

#include "common/edge_arrow.h"
#include "common/math3d.h"
#include "common/relay.h"
#include "mod/game/camera_reader.h"
#include "mod/log.h"
#include "mod/render/dx12_hook.h"

namespace cdmp::render {
namespace {

constexpr float kHeadHeight = 2.1f;  // marker above the character's feet (m)
constexpr ImU32 kAccent = IM_COL32(230, 70, 60, 255);
constexpr ImU32 kShadow = IM_COL32(0, 0, 0, 200);

std::mutex g_mutex;
HudData g_data;
HudOptions g_options;

struct Notice {
    std::string text;
    bool warn = false;
    ULONGLONG since = 0;  // GetTickCount64 when set
    unsigned banner_ms = kNoticeBannerMs;
};
Notice g_notices[kNoticeSlots];

void text_shadowed(ImDrawList* dl, ImVec2 pos, ImU32 color, const char* text);

// Banner at the top centre of the screen for each notice younger than kNoticeBannerMs.
void draw_notice_banners(const Notice (&notices)[kNoticeSlots], float width) {
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    const ULONGLONG now = GetTickCount64();
    float y = 14;
    for (const auto& n : notices) {
        if (n.text.empty() || now - n.since > n.banner_ms) continue;
        const bool chat = &n == &notices[static_cast<int>(NoticeSlot::Chat)];
        const std::string line = chat ? n.text : "CDMP: " + n.text;
        const ImVec2 size = ImGui::CalcTextSize(line.c_str());
        const ImVec2 a((width - size.x) / 2 - 12, y), b((width + size.x) / 2 + 12, y + size.y + 10);
        dl->AddRectFilled(a, b, IM_COL32(15, 15, 15, 215), 4.0f);
        dl->AddRect(a, b, n.warn ? IM_COL32(240, 170, 60, 255) : IM_COL32(90, 200, 120, 255), 4.0f, 2.0f);
        text_shadowed(dl, ImVec2(a.x + 12, y + 5), IM_COL32_WHITE, line.c_str());
        y = b.y + 6;
    }
}

void text_shadowed(ImDrawList* dl, ImVec2 pos, ImU32 color, const char* text) {
    dl->AddText(ImVec2(pos.x + 1, pos.y + 1), kShadow, text);
    dl->AddText(pos, color, text);
}

void draw_bar(ImDrawList* dl, ImVec2 center, float width, float fraction, ImU32 color) {
    const ImVec2 a(center.x - width / 2, center.y);
    const ImVec2 b(center.x + width / 2, center.y + 5);
    dl->AddRectFilled(a, b, IM_COL32(0, 0, 0, 160));
    dl->AddRectFilled(a, ImVec2(a.x + width * std::clamp(fraction, 0.0f, 1.0f), b.y), color);
}

void draw_remote_marker(ImDrawList* dl, const game::ScreenPoint& p, const std::string& who,
                        const proto::PlayerState& state, float stamina, bool talking, float distance) {
    const ImVec2 c(p.x, p.y);
    dl->AddCircleFilled(c, 7.0f, kShadow);
    dl->AddCircleFilled(c, 5.0f, kAccent);
    std::string name = who.empty() ? (g_options.english ? "Player 2" : "Jugador 2") : who;
    if (talking) name += g_options.english ? "  (talking)" : "  (hablando)";
    const ImVec2 size = ImGui::CalcTextSize(name.c_str());
    text_shadowed(dl, ImVec2(c.x - size.x / 2, c.y - 28), IM_COL32_WHITE, name.c_str());
    if (state.health_max > 0) {
        draw_bar(dl, ImVec2(c.x, c.y - 12), 70, state.health / state.health_max,
                 IM_COL32(90, 200, 90, 255));
    }
    if (stamina >= 0.0f) draw_bar(dl, ImVec2(c.x, c.y - 6), 70, stamina, IM_COL32(230, 190, 60, 255));
    char dist[32];
    std::snprintf(dist, sizeof dist, "%.0f m", distance);
    const ImVec2 ds = ImGui::CalcTextSize(dist);
    text_shadowed(dl, ImVec2(c.x - ds.x / 2, c.y + 10), IM_COL32(220, 220, 220, 255), dist);
}

// 0.5.88: the other player off screen (behind us, far to a side): an arrow on the
// screen edge pointing their way, with the distance.
void draw_edge_arrow(ImDrawList* dl, const edge_arrow::Arrow& a, float distance) {
    const float c = std::cos(a.angle), s = std::sin(a.angle);
    auto at = [&](float fwd, float side) { return ImVec2(a.x + c * fwd - s * side, a.y + s * fwd + c * side); };
    const ImVec2 tip = at(16, 0), l = at(-10, -11), r = at(-10, 11);
    dl->AddTriangleFilled(at(18, 0), at(-12, -13), at(-12, 13), kShadow);
    dl->AddTriangleFilled(tip, l, r, kAccent);
    char dist[32];
    std::snprintf(dist, sizeof dist, "%.0f m", distance);
    const ImVec2 ds = ImGui::CalcTextSize(dist);
    const ImVec2 back = at(-30, 0);
    text_shadowed(dl, ImVec2(back.x - ds.x / 2, back.y - ds.y / 2), IM_COL32(220, 220, 220, 255), dist);
}

}  // namespace

void hud_configure(const HudOptions& options) {
    std::lock_guard lock(g_mutex);
    g_options = options;
}

void hud_update(HudData data) {
    std::lock_guard lock(g_mutex);
    g_data = std::move(data);
}

void hud_notice(NoticeSlot slot, std::string text, bool warn, unsigned banner_ms, bool force_banner) {
    std::lock_guard lock(g_mutex);
    auto& n = g_notices[static_cast<int>(slot)];
    if (!force_banner && n.text == text && n.warn == warn) return;  // same message: keep its banner time
    n.text = std::move(text);
    n.warn = warn;
    n.since = GetTickCount64();
    n.banner_ms = banner_ms;
}

void hud_draw(float width, float height) {
    static bool visible = true;
    static bool f8_was_down = false;
    static game::CameraReader camera;
    static bool camera_init = false;
    static ULONGLONG last_diag = 0;

    Notice notices[kNoticeSlots];
    {
        std::lock_guard lock(g_mutex);
        for (int i = 0; i < kNoticeSlots; ++i) notices[i] = g_notices[i];
    }
    draw_notice_banners(notices, width);

    const bool f8_down = (GetAsyncKeyState(VK_F8) & 0x8000) != 0;
    if (f8_down && !f8_was_down) visible = !visible;
    f8_was_down = f8_down;
    if (!visible) return;

    HudData d;
    HudOptions opt;
    {
        std::lock_guard lock(g_mutex);
        d = g_data;
        opt = g_options;
    }
    if (!camera_init) {
        camera.init();
        camera_init = true;
    }
    const auto cam = camera.read();

    // Is the camera position stored in world space or relative to the map
    // chunk like the player's physics position? Whichever is closer to us.
    std::optional<proto::Vec3> cam_world;
    bool cam_is_local = false;
    if (cam && d.local) {
        const float to_world = math::length(math::sub(cam->position, d.local->position));
        const float to_local = math::length(math::sub(cam->position, d.local->local_position));
        cam_is_local = to_local < to_world;
        cam_world = cam_is_local ? math::add(cam->position, d.local->chunk_origin) : cam->position;
    }

    // ---- status panel
    ImGui::SetNextWindowPos(ImVec2(20, 20));
    ImGui::SetNextWindowBgAlpha(0.55f);
    ImGui::Begin("cdmp", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs |
                     ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings |
                     ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav);
    ImGui::TextColored(ImVec4(0.9f, 0.3f, 0.25f, 1), "Crimson Desert Multiplayer %s", CDMP_VERSION);
    ImGui::SameLine();
    ImGui::TextDisabled("[F8]");
    const bool en = opt.english;
    {
        // Keys, grouped (0.5.74): one long line ran off the screen.
        const int vk = opt.voice_key;
        const std::string talk = vk == 0          ? std::string()
                                 : vk == VK_XBUTTON1 ? std::string(en ? ", hold Mouse 4 = talk" : ", Raton 4 = hablar")
                                 : vk == VK_XBUTTON2 ? std::string(en ? ", hold Mouse 5 = talk" : ", Raton 5 = hablar")
                                 : vk == VK_CAPITAL  ? std::string(en ? ", hold Caps Lock = talk" : ", Bloq Mayus = hablar")
                                                     : (en ? std::format(", hold key {} = talk", vk) : std::format(", tecla {} = hablar", vk));
        ImGui::TextDisabled("%s", (std::string(en ? "Chat: Ctrl+1..4 messages, Ctrl+5 ping" : "Chat: Ctrl+1..4 mensajes, Ctrl+5 marcar") + talk).c_str());
        ImGui::TextDisabled(en ? "Games: Ctrl+6 race, Ctrl+7 rock-paper-scissors, Ctrl+8 hunt, Ctrl+9 hide & seek"
                               : "Juegos: Ctrl+6 carrera, Ctrl+7 piedra-papel-tijera, Ctrl+8 caza, Ctrl+9 escondite");
        ImGui::TextDisabled(en ? "       Ctrl+- duel, Ctrl+= fishing, Ctrl+0 stop the game"
                               : "        Ctrl+- duelo, Ctrl+= pesca, Ctrl+0 parar el juego");
        ImGui::TextDisabled(en ? "Partner down: stand by them and hold E" : "Companero caido: junto a el, manten E");
    }
    for (const auto& n : notices) {
        if (n.text.empty()) continue;
        ImGui::TextColored(n.warn ? ImVec4(1, 0.7f, 0.25f, 1) : ImVec4(0.45f, 0.85f, 0.55f, 1), "%s", n.text.c_str());
    }
    if (d.connected) {
        ImGui::Text(en ? "Network: connected to '%s' (%.1f ms)" : "Red: conectado a '%s' (%.1f ms)",
                    d.peer_name.c_str(), d.rtt_ms);
    } else {
        ImGui::TextColored(ImVec4(1, 0.8f, 0.3f, 1),
                           en ? "Network: looking for the other player..." : "Red: buscando al otro jugador...");
        // 0.5.44: the relay's reason, so a guest in a room nobody hosts knows why it waits.
        const auto st = static_cast<net::relay::Status>(d.relay_status);
        const char* advice = st == net::relay::Status::NoHost && d.relay_other_guests > 0
                                 ? net::relay::waiting_guests_advice(en)
                                 : net::relay::status_advice(st, en);
        // 0.5.101: wrapped - the window auto-resizes, so a long advice line stretched it across the screen.
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + ImGui::GetFontSize() * 32.0f);
        if (advice[0]) ImGui::TextColored(ImVec4(1, 0.35f, 0.3f, 1), "%s", advice);
        if (st == net::relay::Status::NoHost && d.relay_other_guests == 0 &&
            d.relay_alone_min >= static_cast<int>(net::relay::kAloneAdviceMin)) {
            ImGui::TextColored(ImVec4(1, 0.8f, 0.3f, 1), "%s", net::relay::alone_guest_advice(en));
        }
        ImGui::PopTextWrapPos();
    }
    if (!d.peer_problem.empty()) {
        // In English from the session; the essential part is the instruction.
        if (!d.update_ready.empty()) {
            // The newer one is already here: only a restart is missing.
            ImGui::TextColored(ImVec4(1, 0.8f, 0.3f, 1),
                               en ? "Different mod versions: CDMP %s is downloaded - restart the game to use it"
                                  : "Versiones distintas del mod: CDMP %s ya descargado - reinicia el juego",
                               d.update_ready.c_str());
        } else if (d.we_are_newest) {
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + ImGui::GetFontSize() * 32.0f);
            // 0.5.134 (Kin + Admin 12-20): the host was up to date and was told "both of you update"; the guest's
            // old build could not reach the update server. Say who is behind and how they get it by hand.
            ImGui::TextColored(ImVec4(1, 0.35f, 0.3f, 1),
                               en ? "Different mod versions: yours is the newest. The other player needs to update - "
                                    "if theirs does not update itself, they download CDMP from "
                                    "cdmp.breakneckhosting.com and replace cdmp.asi in the game's bin64 folder"
                                  : "Versiones distintas del mod: la tuya es la más nueva. El otro jugador debe "
                                    "actualizar - si no se actualiza solo, que descargue CDMP de "
                                    "cdmp.breakneckhosting.com y cambie cdmp.asi en la carpeta bin64 del juego");
            ImGui::PopTextWrapPos();
        } else {
            ImGui::TextColored(ImVec4(1, 0.35f, 0.3f, 1), en ? "Different mod versions: both of you update"
                                                              : "Versiones distintas del mod: actualizad los dos");
        }
        ImGui::TextColored(ImVec4(1, 0.35f, 0.3f, 1), "%s", d.peer_problem.c_str());
    }
    if (d.local) {
        ImGui::Text(en ? "You: HP %.0f/%.0f  Stamina %.0f/%.0f" : "Tú: HP %.0f/%.0f  Stamina %.0f/%.0f",
                    d.local->health, d.local->health_max, d.local->stamina, d.local->stamina_max);
    } else {
        ImGui::TextDisabled(en ? "You: %s" : "Tú: %s", d.local_status.c_str());
    }
    float remote_distance = 0;
    if (d.remote && d.local) {
        remote_distance = math::length(math::sub(d.remote->pos, d.local->position));
        ImGui::Text(en ? "Other player: HP %.0f/%.0f  %.0f m away" : "Otro jugador: HP %.0f/%.0f  a %.0f m",
                    d.remote->health, d.remote->health_max, remote_distance);
    }
    float second_distance = 0;
    if (d.second && d.local) {
        second_distance = math::length(math::sub(d.second->pos, d.local->position));
        ImGui::Text(en ? "%s: HP %.0f/%.0f  %.0f m away" : "%s: HP %.0f/%.0f  a %.0f m", d.second_name.c_str(),
                    d.second->health, d.second->health_max, second_distance);
    } else if (!d.second_name.empty()) {
        ImGui::Text(en ? "%s is in the room" : "%s está en la sala", d.second_name.c_str());
    }
    if (!d.peer_loading.empty()) {
        ImGui::TextColored(ImVec4(1, 0.8f, 0.3f, 1), en ? "%s is loading..." : "%s está cargando...",
                           d.peer_loading.c_str());
    }
    if (!d.enemy_zone.empty()) ImGui::TextColored(ImVec4(0.75f, 0.85f, 1, 1), "%s", d.enemy_zone.c_str());
    if (!d.traffic.empty()) ImGui::TextDisabled("%s", d.traffic.c_str());
    for (const auto& line : d.traffic_top) ImGui::TextDisabled("  %s", line.c_str());
    if (!cam) ImGui::TextDisabled(en ? "Camera: %s" : "Cámara: %s", camera.last_failure().c_str());
    ImGui::End();

    // ---- world markers
    if (!cam || !cam_world) return;
    ImDrawList* dl = ImGui::GetBackgroundDrawList();

    const auto mark = [&](const proto::PlayerState& who, float distance, const auto& draw) {
        const proto::Vec3 head{who.pos.x, who.pos.y + kHeadHeight, who.pos.z};
        const proto::Vec3 rel = math::sub(head, *cam_world);
        const auto arrow = edge_arrow::place(math::dot(rel, cam->right), math::dot(rel, cam->up),
                                             math::dot(rel, cam->forward), cam->p00, cam->p11, width, height);
        if (d.hide_remote_marker) {
        } else if (arrow) {
            if (d.local && distance > 8.0f) draw_edge_arrow(dl, *arrow, distance);  // closer: right behind the camera
        } else if (auto p = game::project(*cam, *cam_world, head, width, height)) {
            draw(*p);
        }
    };
    if (d.remote) {
        mark(*d.remote, remote_distance, [&](const game::ScreenPoint& p) {
            draw_remote_marker(dl, p, d.peer_name, *d.remote, d.remote_stamina, d.remote_talking, remote_distance);
        });
    }
    if (d.second) {
        mark(*d.second, second_distance, [&](const game::ScreenPoint& p) {
            draw_remote_marker(dl, p, d.second_name, *d.second, -1.0f, false, second_distance);
        });
    }

    std::optional<game::ScreenPoint> self;
    if (d.local) {
        const proto::Vec3 chest{d.local->position.x, d.local->position.y + 1.2f,
                                d.local->position.z};
        self = game::project(*cam, *cam_world, chest, width, height);
        if (opt.self_marker && self) {
            const ImVec2 c(self->x, self->y);
            dl->AddLine(ImVec2(c.x - 8, c.y), ImVec2(c.x + 8, c.y), IM_COL32(80, 220, 255, 255), 2);
            dl->AddLine(ImVec2(c.x, c.y - 8), ImVec2(c.x, c.y + 8), IM_COL32(80, 220, 255, 255), 2);
        }
    }

    // Numbers that let us verify the projection from the log alone: in third
    // person our own chest should land near the horizontal centre.
    const ULONGLONG now = GetTickCount64();
    if (now - last_diag >= 5000 && d.local) {
        last_diag = now;
        const auto st = status();
        log::info("Overlay diag: frames {} | cam {} space, axes {} | cam->player {:.2f} m | "
                  "self on screen {} | fov {:.1f} deg",
                  st.frames_drawn, cam_is_local ? "chunk-local" : "world",
                  cam->axes_from_view ? "from view matrix" : "fallback (cross)",
                  math::length(math::sub(*cam_world, d.local->position)),
                  self ? std::format("({:.0f}, {:.0f}) of {:.0f}x{:.0f}, depth {:.2f}", self->x,
                                     self->y, width, height, self->depth)
                       : std::string("behind camera"),
                  2.0f * std::atan(1.0f / cam->p11) * 57.2958f);
    }
}

}  // namespace cdmp::render
