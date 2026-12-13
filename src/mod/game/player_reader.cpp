#include "mod/game/player_reader.h"

#include <windows.h>

#include <cmath>

#include <format>
#include <string>

#include "common/layout_search.h"
#include "common/math3d.h"
#include "mod/game/offsets.h"
#include "mod/game/safe_memory.h"
#include "mod/log.h"

namespace cdmp::game {
namespace off = build_4014;

namespace {

std::optional<proto::Vec3> read_vec3(uintptr_t addr) {
    float f[3];
    if (!safe_read(addr, f, sizeof f)) return std::nullopt;
    proto::Vec3 v{f[0], f[1], f[2]};
    if (!math::is_finite(v)) return std::nullopt;
    return v;
}

}  // namespace

bool PlayerReader::init() {
    base_ = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base_);
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base_ + dos->e_lfanew);
    enabled_ = base_ == off::kImageBase && nt->FileHeader.TimeDateStamp == off::kPeTimestamp;
    image_size_ = nt->OptionalHeader.SizeOfImage;
    if (!enabled_) last_failure_ = "unsupported game build";
    path_ = {false, {off::kControlInner_Physics}, off::kPhysics_Position};
    static_assert(off::kPhysics_Position - off::kPhysics_AxisX == layout::kAxisXFromPos);
    static_assert(off::kPhysics_AxisY == off::kPhysics_AxisX + 0x10 && off::kPhysics_AxisZ == off::kPhysics_AxisX + 0x20);
    return enabled_;
}

std::nullopt_t PlayerReader::fail(const char* why) {
    last_failure_ = why;
    return std::nullopt;
}

std::optional<uintptr_t> PlayerReader::resolve_actor() {
    auto world = read_ptr(base_ + off::kWorldSystemSlot);
    if (!world) return fail("WorldSystem not created");
    auto manager = read_ptr(*world + off::kWorldSystem_ActorManager);
    if (!manager || !has_vtable(*manager, base_ + off::kVtClientActorManager))
        return fail("ClientActorManager missing");
    auto actor = read_ptr(*manager + off::kActorManager_ControlledActor);
    if (!actor) return fail("no controlled actor (not in world)");
    if (!has_vtable(*actor, base_ + off::kVtControlledActor))
        return fail("controlled actor has unexpected type");
    return actor;
}

std::optional<uintptr_t> PlayerReader::character_control() {
    if (!enabled_) return fail("unsupported game build");
    auto actor = resolve_actor();
    if (!actor) return std::nullopt;
    auto components = read_ptr(*actor + off::kActor_ComponentTable);
    if (!components) return fail("component table missing");
    auto control = read_ptr(*components + off::kComponents_CharacterControl);
    if (!control || !has_vtable(*control, base_ + off::kVtCharacterControl))
        return fail("CharacterControl component missing");
    return control;
}

std::optional<uint32_t> PlayerReader::controlled_key() {
    if (!enabled_) return std::nullopt;
    auto actor = resolve_actor();
    if (!actor) return std::nullopt;
    auto key = game::read<uint32_t>(*actor + off::kActor_Key);
    if (!key || *key == 0) return std::nullopt;
    return key;
}

std::optional<PlayerSnapshot> PlayerReader::read() {
    if (!enabled_) return fail("unsupported game build");

    auto actor = resolve_actor();
    if (!actor) return std::nullopt;

    auto components = read_ptr(*actor + off::kActor_ComponentTable);
    if (!components) return fail("component table missing");
    auto control = read_ptr(*components + off::kComponents_CharacterControl);
    if (!control || !has_vtable(*control, base_ + off::kVtCharacterControl))
        return fail("CharacterControl component missing");
    const uintptr_t inner = read_ptr(*control + off::kControl_Inner).value_or(0);
    auto origin = read_vec3(base_ + off::kChunkOrigin);
    auto world = read_vec3(base_ + off::kStaticPlayerPos);
    if (!origin) return fail("chunk origin unreadable");

    auto t = read_transform(*control, inner);
    // A wrong path either reads garbage or a transform that isn't ours: both
    // send us looking for the real one (throttled inside).
    // The world copy lags a fast travel by a moment, so "far off" has to last
    // a few seconds before it counts (else a stale copy could be matched).
    const bool far_off = t && world && math::length(math::sub(math::add(t->local, *origin), *world)) > kRelocateDistance;
    const uint64_t now = GetTickCount64();
    if (!far_off) far_since_ms_ = 0;
    else if (!far_since_ms_) far_since_ms_ = now;
    const bool wrong = !t || (far_off && now - far_since_ms_ > kFarOffMs);
    if (wrong && relocate(*control, inner, *origin, world)) t = read_transform(*control, inner);
    if (!t) {
        // 0.5.81: the physics read fails (object gone after a load, or a wrong match) but the game's own
        // world position is there: send it with our last rotation, not nothing (YintaVi 12-12: 20 min
        // "physics object missing", the other player saw a frozen copy).
        if (!world || !last_rot_ || !use_world_copy(*world)) return std::nullopt;  // last_failure_ set
        if (!world_only_) {
            world_only_ = true;
            world_only_since_ = now;
            world_only_told_ = false;
        }
        // 0.5.96: 30 of 30 such lines on 12-12 (5 players) were a single 40-110 ms blip that recovered by itself;
        // warn only when it lasts a second.
        if (!world_only_told_ && now - world_only_since_ >= 1000) {
            world_only_told_ = true;
            if (++world_only_logs_ <= 3)
                log::warn("Player reader: physics read failing for 1 s ({}); sending the game's own position meanwhile",
                          last_failure_);
        }
        PlayerSnapshot snap;
        snap.position = *world;
        snap.local_position = math::sub(*world, *origin);
        snap.chunk_origin = *origin;
        snap.rotation = *last_rot_;
        read_stats(*components, snap);
        return snap;
    }
    if (world_only_) {
        world_only_ = false;
        if (world_only_told_) {
            if (world_only_logs_ <= 3)
                log::info("Player reader: physics read works again after {} ms", now - world_only_since_);
        } else if (++world_only_blips_ == 1 || world_only_blips_ % 100 == 0) {
            log::info("Player reader: physics read missed one moment and came back ({} ms; {} so far, the game's "
                      "position stood in)", now - world_only_since_, world_only_blips_);
        }
    }

    PlayerSnapshot snap;
    snap.position = math::add(t->local, *origin);
    snap.local_position = t->local;
    snap.chunk_origin = *origin;
    snap.rotation = math::quat_from_axes(t->ax, t->ay, t->az);

    // The game keeps its own world-space copy; a large mismatch means our
    // chunk-origin math or chain is off (it lags by a frame, so allow some).
    if (world) snap.static_pos_error = math::length(math::sub(snap.position, *world));

    // 0.5.79: still far off after the search (YintaVi 12-12 10:30: a fast travel + loading screen left
    // the path on the old physics object; it read a valid, frozen place 2-3 km away for 46 min, and that
    // went to the other player 20 times a second). The game's own world copy is right: use it.
    const bool still_far = world && snap.static_pos_error > kRelocateDistance && far_since_ms_ &&
                           now - far_since_ms_ > kFarOffMs && use_world_copy(*world);
    if (still_far) {
        snap.position = *world;
        snap.local_position = math::sub(*world, *origin);
        if (!using_world_) {
            using_world_ = true;
            log::warn("Player reader: our physics read is {:.0f} m from the game's own position and no other "
                      "object matches: sending the game's position until it is found again", snap.static_pos_error);
        }
    } else if (using_world_ && !far_off) {
        using_world_ = false;
        log::info("Player reader: physics read matches the game's position again ({:.1f} m)", snap.static_pos_error);
    }

    // While a save loads, the game parks the actor at (0, 1000, 0) for tens
    // of seconds before placing it. Don't broadcast that as a real position.
    if (std::fabs(snap.position.x) < off::kLoadingParkRadius &&
        std::fabs(snap.position.z) < off::kLoadingParkRadius &&
        std::fabs(snap.position.y - off::kLoadingParkHeight) < off::kLoadingParkRadius) {
        return fail("loading (actor parked at 0,1000,0)");
    }

    read_stats(*components, snap);
    last_failure_.clear();
    last_rot_ = snap.rotation;
    return snap;
}

std::optional<PlayerReader::Transform> PlayerReader::read_transform(uintptr_t control, uintptr_t inner) {
    uintptr_t obj = path_.from_control ? control : inner;
    if (!obj) return fail("control inner missing");
    for (uint32_t off : path_.chain) {
        auto next = read_ptr(obj + off);
        if (!next) return fail("physics object missing");
        obj = *next;
    }
    // kVtPhysicsObject was ported offline (no RTTI) and is not verified in game
    // yet: a mismatch is logged once and the orthonormal basis check below is
    // then the only type check. 0 = not known for this build.
    if (!relocated_ && off::kVtPhysicsObject && !has_vtable(obj, base_ + off::kVtPhysicsObject)) {
        static bool warned = false;
        if (!warned) {
            warned = true;
            uintptr_t vt = 0;
            safe_read(obj, &vt, sizeof vt);
            log::warn("Player reader: physics vtable exe+0x{:X}, expected exe+0x{:X} (please report)",
                      vt - base_, off::kVtPhysicsObject);
        }
    }
    const uintptr_t pos = obj + path_.pos_off;
    auto local = read_vec3(pos);
    auto ax = read_vec3(pos - layout::kAxisXFromPos);
    auto ay = read_vec3(pos - layout::kAxisXFromPos + 0x10);
    auto az = read_vec3(pos - layout::kAxisXFromPos + 0x20);
    if (!local || !ax || !ay || !az) return fail("physics data unreadable");
    if (!math::is_orthonormal(*ax, *ay, *az)) return fail("physics basis not a rotation");
    return Transform{*local, *ax, *ay, *az};
}

std::string PlayerReader::describe(const PhysicsPath& p) {
    std::string s = p.from_control ? "control" : std::format("control+0x{:X}", off::kControl_Inner);
    for (uint32_t off : p.chain) s += std::format(" -> +0x{:X}", off);
    return s + std::format(", position +0x{:X}", p.pos_off);
}

bool PlayerReader::use_world_copy(const proto::Vec3& world) {
    // Not the zero vector, not the loading park (every object of the actor sits there while loading).
    if (math::length(world) < 1.0f) return false;
    return !(std::fabs(world.x) < off::kLoadingParkRadius && std::fabs(world.z) < off::kLoadingParkRadius);
}

bool PlayerReader::relocate(uintptr_t control, uintptr_t inner, const proto::Vec3& origin,
                            const std::optional<proto::Vec3>& world) {
    // Needs the game's own world-space copy to match against, and not the
    // loading park (every object of the actor sits there while loading).
    if (!world || math::length(*world) < 1.0f) return false;
    if (std::fabs(world->x) < off::kLoadingParkRadius && std::fabs(world->z) < off::kLoadingParkRadius) return false;
    const uint64_t now = GetTickCount64();
    auto same = [](const PhysicsPath& a, const PhysicsPath& b) {
        return a.from_control == b.from_control && a.chain == b.chain && a.pos_off == b.pos_off;
    };
    std::unique_lock lk(search_mu_);
    if (shared_gen_ != path_gen_) {
        // Another reader found it: take that (no search of our own).
        path_gen_ = shared_gen_;
        if (!same(shared_path_, path_)) {
            path_ = shared_path_;
            relocated_ = true;
            log::info("Player reader: using the physics object another reader found ({})", describe(path_));
            return true;
        }
    }
    if (!search_ || searching_ || now < shared_next_ms_) return false;
    searching_ = true;
    shared_next_ms_ = now + layout::physics_search_interval_ms(shared_searches_);
    const int n = ++shared_searches_;
    lk.unlock();

    auto read = [](uintptr_t a, void* out, size_t n) { return safe_read(a, out, n); };
    auto hit = layout::find_physics(read, {inner, control}, *world, origin);
    const uint64_t took = GetTickCount64() - now;

    lk.lock();
    searching_ = false;
    if (!hit) {
        if (n == 1 || n % 10 == 0)
            log::warn("Player reader: searched for the physics object ({} ms, try {}), not found (please report); "
                      "next search in {} s", took, n, layout::physics_search_interval_ms(n) / 1000);
        return false;
    }
    PhysicsPath found{hit->root == 1, hit->chain, hit->pos_off};
    if (same(found, path_)) return false;
    uintptr_t vt = 0;
    safe_read(hit->object, &vt, sizeof vt);
    if (!layout::vtable_in_image(vt, base_, image_size_)) {
        if (n == 1 || n % 10 == 0)
            log::info("Player reader: search matched data at {} that is not an object (first field 0x{:X}); "
                      "not used", describe(found), vt);
        return false;
    }
    log::info("Player reader: physics object found at {} (vtable exe+0x{:X}, {} ms); was {}. Please report this line.",
              describe(found), vt - base_, took, describe(path_));
    shared_path_ = found;
    path_gen_ = ++shared_gen_;
    shared_searches_ = 0;   // found: the next time it moves, search quickly again
    path_ = std::move(found);
    relocated_ = true;
    return true;
}

void PlayerReader::read_stats(uintptr_t components, PlayerSnapshot& out) {
    auto status = read_ptr(components + off::kComponents_Status);
    if (!status || !has_vtable(*status, base_ + off::kVtStatusComponent)) return;
    auto container = read_ptr(*status + off::kStatus_StatContainer);
    if (!container) return;
    auto entries = read_ptr(*container + off::kStatContainer_Entries);
    auto count = game::read<uint32_t>(*container + off::kStatContainer_Count);
    if (!entries || !count || *count > off::kMaxStatEntries) return;

    // Look stats up by id: the entry order changes between patches.
    bool stamina_seen = false;
    std::string listing;
    for (uint32_t i = 0; i < *count; ++i) {
        const uintptr_t e = *entries + static_cast<uintptr_t>(i) * off::kStatEntry_Size;
        auto id = game::read<uint64_t>(e + off::kStatEntry_Id);
        if (!id) continue;
        if (!stats_logged_) {
            auto c = game::read<int64_t>(e + off::kStatEntry_Current);
            auto m = game::read<int64_t>(e + off::kStatEntry_Max);
            listing += std::format(" {}={:.1f}/{:.1f}", *id, c ? *c / 1000.0 : -1.0, m ? *m / 1000.0 : -1.0);
        }
        if (*id == off::kStatId_Stamina) stamina_seen = true;
        float* cur_out = nullptr;
        float* max_out = nullptr;
        if (*id == off::kStatId_Health) {
            cur_out = &out.health;
            max_out = &out.health_max;
        } else if (*id == off::kStatId_Stamina) {
            cur_out = &out.stamina;
            max_out = &out.stamina_max;
        } else {
            continue;
        }
        auto cur = game::read<int64_t>(e + off::kStatEntry_Current);
        auto max = game::read<int64_t>(e + off::kStatEntry_Max);
        if (!cur || !max || *max <= 0 || *cur < 0 || *cur > *max) continue;
        *cur_out = static_cast<float>(*cur) / 1000.0f;
        *max_out = static_cast<float>(*max) / 1000.0f;
    }
    // Stat ids move between patches: if stamina is missing, list every stat
    // once so a tester's log shows the new id (sprint, then compare values).
    if (stamina_seen) stats_logged_ = true;  // nothing to report: stop building the list
    if (!stats_logged_ && !stamina_seen && !listing.empty()) {
        stats_logged_ = true;
        log::info("Player reader: stamina stat {} not found. Stats (id=current/max):{}. Please report this line.",
                  off::kStatId_Stamina, listing);
    }
}

}  // namespace cdmp::game
