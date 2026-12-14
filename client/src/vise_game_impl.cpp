#include "vise_game_impl.hpp"
#include "pose_hook.hpp"

#include <chrono>

#ifdef _WIN32
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#  include <psapi.h>
#endif

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iterator>
#include <string_view>

#ifdef _WIN32
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#endif

namespace vimp {

namespace N = vise::natives;
using vise::NativeHandle;

namespace {

NativeHandle H(EntityRef e) { return {e.lo, e.hi}; }
EntityRef R(NativeHandle h) { return {h.lo, h.hi}; }
vise::Vec3 V(Vec3f v) { return {v.x, v.y, v.z}; }
Vec3f F(vise::Vec3 v) { return {v.x, v.y, v.z}; }

std::string hex32(uint32_t v)
{
    char b[16];
    std::snprintf(b, sizeof b, "0x%08X", v);
    return b;
}
std::string hex64(uint64_t v)
{
    char b[24];
    std::snprintf(b, sizeof b, "0x%llX", static_cast<unsigned long long>(v));
    return b;
}

// Copies code bytes for the log; 0 when the memory can't be read.
int read_code_bytes(uint64_t addr, uint8_t* out, int n)
{
#if defined(_MSC_VER)
    __try {
        std::memcpy(out, reinterpret_cast<const void*>(addr), static_cast<size_t>(n));
        return n;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
#else
    (void)addr;
    (void)out;
    (void)n;
    return 0;
#endif
}

bool contains(const std::vector<EntityRef>& v, EntityRef e) { return std::find(v.begin(), v.end(), e) != v.end(); }

// Reads the script array that PED::GET_PED_NEARBY_PEDS / _VEHICLES write a pointer
// to (VISE entity-lifecycle notes, in-game verified on 1.0.2.1): u32 count at +0x08,
// u32 element size 0x10 at +0x10, 16-byte references from +0x28.
#if defined(_MSC_VER)
int read_entity_array_seh(const uint8_t* arr, NativeHandle* out, int max_out)
{
    __try {
        const uint32_t count = *reinterpret_cast<const uint32_t*>(arr + 0x08);
        const uint32_t elem = *reinterpret_cast<const uint32_t*>(arr + 0x10);
        if (elem != 0x10 || count > 128)
            return -1;
        const int n = static_cast<int>(std::min<uint32_t>(count, static_cast<uint32_t>(max_out)));
        for (int i = 0; i < n; ++i)
            std::memcpy(&out[i], arr + 0x28 + static_cast<size_t>(i) * 0x10, 16);
        return n;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
}
#endif

int read_entity_array(uint64_t ptr, NativeHandle* out, int max_out)
{
#if defined(_MSC_VER)
    if (ptr < 0x10000)
        return -1;
    return read_entity_array_seh(reinterpret_cast<const uint8_t*>(ptr), out, max_out);
#else
    (void)ptr;
    (void)out;
    (void)max_out;
    return -1; // only trusted with structured exception handling (MSVC builds)
#endif
}

} // namespace

ViseGame::ViseGame(vise::Host host, LogSink sink) : host_(host), inv_(host), sink_(std::move(sink)) {}

void ViseGame::log(LogLevel level, const std::string& text)
{
    if (sink_)
        sink_(level, text);
}

void ViseGame::warn_once(const std::string& key, const std::string& text)
{
    if (warned_[key]++ == 0)
        log(LogLevel::Warn, text);
}

void ViseGame::resolve_custom_natives()
{
    if (resolved_)
        return;
    resolved_ = true;
    uint64_t h = 0;
    if (host_.resolve_native_name("VISE::_CREATE_PED", &h) == VISE_OK)
        create_ped_hash_ = h;
    h = 0;
    if (host_.resolve_native_name("VISE::_CREATE_VEHICLE", &h) == VISE_OK)
        create_vehicle_hash_ = h;
    h = 0;
    if (host_.resolve_native_name("VISE::_GET_OUTFIT_COLLECTION_ITEM", &h) == VISE_OK)
        outfit_item_hash_ = h;
    h = 0;
    if (host_.resolve_native_name("VISE::_LOAD_OUTFIT_COLLECTION", &h) == VISE_OK)
        outfit_load_hash_ = h;
    h = 0;
    if (host_.resolve_native_name("WEAPON::_GIVE_WEAPON_ITEM_TO_PED", &h) == VISE_OK)
        give_weapon_item_hash_ = h;
    log_pose_probe();
    log(LogLevel::Info, std::string("VISE::_CREATE_PED ") + (create_ped_hash_ ? "available" : "NOT available") +
                            ", VISE::_CREATE_VEHICLE " + (create_vehicle_hash_ ? "available" : "NOT available") +
                            ", outfits (_GET_OUTFIT_COLLECTION_ITEM / _LOAD_OUTFIT_COLLECTION) " +
                            (outfit_item_hash_ && outfit_load_hash_ ? "available" : "NOT available"));
}

bool ViseGame::ready()
{
    if (!inv_.ready())
        return false;
    resolve_custom_natives();
    const auto ped = inv_.call<NativeHandle>(N::PLAYER::PLAYER_PED_ID);
    return ped.valid() && inv_.call<bool>(N::ENTITY::DOES_ENTITY_EXIST, ped);
}

LocalPlayer ViseGame::read_local()
{
    LocalPlayer lp;
    const auto ped = inv_.call<NativeHandle>(N::PLAYER::PLAYER_PED_ID);
    if (!ped.valid())
        return lp;
    lp.ped = R(ped);
    lp.pos = F(inv_.call<vise::Vec3>(N::ENTITY::GET_ENTITY_COORDS, ped, true));
    if (!finite(lp.pos))
        return lp;
    lp.heading = inv_.call<float>(N::ENTITY::GET_ENTITY_HEADING, ped);
    if (!std::isfinite(lp.heading))
        lp.heading = 0.f;
    lp.vel = F(inv_.call<vise::Vec3>(N::ENTITY::GET_ENTITY_VELOCITY, ped, int32_t{-1}));
    if (!finite(lp.vel))
        lp.vel = {};
    lp.model = inv_.call<uint64_t>(N::ENTITY::GET_ENTITY_MODEL, ped);
    const int32_t hp = inv_.call<int32_t>(N::ENTITY::GET_ENTITY_HEALTH, ped);
    const int32_t max_hp = inv_.call<int32_t>(N::ENTITY::GET_ENTITY_MAX_HEALTH, ped);
    if (max_hp > 0)
        lp.health = static_cast<uint8_t>(std::clamp(hp * 100 / max_hp, 0, 100));

    const float speed = length2d(lp.vel);
    if (speed > 2.6f)
        lp.flags |= kPfRunning;
    if (speed > 6.0f)
        lp.flags |= kPfSprinting;
    if (inv_.call<bool>(N::PED::IS_PED_JUMPING, ped))
        lp.flags |= kPfJumping;
    if (inv_.call<bool>(N::PED::IS_PED_RAGDOLL, ped))
        lp.flags |= kPfRagdoll;
    if (inv_.call<bool>(N::ENTITY::IS_ENTITY_DEAD, ped))
        lp.flags |= kPfDead;

    const auto veh = inv_.call<NativeHandle>(N::PED::GET_VEHICLE_PED_IS_USING, ped, false);
    if (veh.valid() && inv_.call<bool>(N::ENTITY::DOES_ENTITY_EXIST, veh)) {
        int32_t max_pass = inv_.call<int32_t>(N::VEHICLE::GET_VEHICLE_MAX_NUMBER_OF_PASSENGERS, veh);
        max_pass = std::clamp(max_pass, 0, 15);
        for (int32_t seat = -1; seat < max_pass; ++seat) {
            const auto who = inv_.call<NativeHandle>(N::VEHICLE::GET_PED_IN_VEHICLE_SEAT, veh, seat);
            if (who == ped) {
                lp.vehicle = R(veh);
                lp.seat = seat;
                break;
            }
        }
        if (lp.vehicle.valid()) {
            lp.vehicle_model = inv_.call<uint64_t>(N::ENTITY::GET_ENTITY_MODEL, veh);
            const auto vv = F(inv_.call<vise::Vec3>(N::ENTITY::GET_ENTITY_VELOCITY, veh, int32_t{-1}));
            if (finite(vv))
                lp.vel = vv;
        } else {
            lp.flags |= kPfEnteringVehicle;
        }
    }
    read_hands(ped, lp);
    lp.valid = true;
    return lp;
}

namespace {
constexpr uint32_t kWeaponUnarmed = 0xA2719263u;   // WEAPON_UNARMED (VISE weapon notes)
constexpr uint32_t kSlotNone = 0xA1212100u;        // SLOTID_NONE
}

// What the player does with their hands: weapon, aiming, shooting, where.
void ViseGame::read_hands(NativeHandle ped, LocalPlayer& lp)
{
    alignas(16) uint64_t w[2] = {};
    if (inv_.call<bool>(N::WEAPON::GET_CURRENT_PED_WEAPON, ped, reinterpret_cast<uint64_t>(&w[0]), int32_t{0}, false))
        lp.weapon = static_cast<uint32_t>(w[0]);
    if (inv_.call<bool>(N::WEAPON::IS_PED_ARMED, ped, int32_t{4}))   // 4 = guns
        lp.action |= kActArmed;
    const auto player = inv_.call<uint64_t>(N::PLAYER::PLAYER_ID);
    if (inv_.call<bool>(N::PED::_IS_PED_AIMING, ped) ||
        inv_.call<bool>(N::PLAYER::IS_PLAYER_FREE_AIMING, static_cast<int32_t>(player & 0xFF)))
        lp.action |= kActAiming;
    lp.shot = inv_.call<bool>(N::PED::IS_PED_SHOOTING, ped);
    if (lp.shot)
        lp.action |= kActShooting;
    // Aim point: 40 m along the camera, or where the last bullet landed.
    const Vec3f cam = F(inv_.call<vise::Vec3>(N::CAMERA::GET_GAMEPLAY_CAM_COORD));
    const Vec3f rot = F(inv_.call<vise::Vec3>(N::CAMERA::GET_GAMEPLAY_CAM_ROT, int32_t{2}));   // radians
    if (finite(cam) && finite(rot)) {
        const Vec3f dir{-std::sin(rot.z) * std::cos(rot.x), std::cos(rot.z) * std::cos(rot.x), std::sin(rot.x)};
        lp.aim = cam + dir * 40.f;
    } else {
        lp.aim = lp.pos;
    }
    if (lp.shot) {
        alignas(16) vise::Vec3 impact{};
        if (inv_.call<bool>(N::WEAPON::GET_PED_LAST_WEAPON_IMPACT_COORD, ped, reinterpret_cast<uint64_t>(&impact))) {
            const Vec3f im = F(impact);
            if (finite(im) && length(im - lp.pos) < 300.f && length(im) > 1.f)
                lp.aim = im;
        }
    }
}

int ViseGame::ped_hold_weapon(EntityRef ped, uint32_t weapon)
{
    const auto h = H(ped);
    const uint32_t want = weapon ? weapon : kWeaponUnarmed;
    inv_.call<void>(N::WEAPON::SET_CURRENT_PED_WEAPON, h, want, true, int32_t{0}, false, false, int32_t{0});
    alignas(16) uint64_t w[2] = {};
    inv_.call<bool>(N::WEAPON::GET_CURRENT_PED_WEAPON, h, reinterpret_cast<uint64_t>(&w[0]), int32_t{0}, false);
    if (static_cast<uint32_t>(w[0]) == want || want == kWeaponUnarmed)
        return 1;
    // Not in its inventory: hand it over, then equip it on a later call.
    int& tries = weapon_gives_[{ped.lo, want}];
    if (tries >= 3 || !give_weapon_item_hash_) {
        if (tries == 3) {
            ++tries;
            log(LogLevel::Warn, "copy could not get weapon " + hex32(want) + " (holds " +
                                    hex32(static_cast<uint32_t>(w[0])) + ")");
        }
        return -1;
    }
    ++tries;
    log(LogLevel::Info, "giving weapon " + hex32(want) + " to a player copy (try " + std::to_string(tries) + ")");
    // (ped, weapon hash, slot, u64, i32) per the VISE verified list.
    (void)inv_.try_call<uint64_t>(give_weapon_item_hash_, h, want, kSlotNone, uint64_t{0}, int32_t{0});
    return 0;
}

void ViseGame::ped_show_shot(EntityRef ped, Vec3f target, uint32_t weapon)
{
    // A bullet owned by nobody, with no damage, from just in front of the copy:
    // it is seen and heard but hurts nobody (VISE notes); the real damage
    // comes from the shooter's PC.
    const auto h = H(ped);
    const Vec3f p = F(inv_.call<vise::Vec3>(N::ENTITY::GET_ENTITY_COORDS, h, true));
    if (!finite(p) || !finite(target))
        return;
    const Vec3f chest = p + Vec3f{0.f, 0.f, 0.45f};
    Vec3f dir = target - chest;
    const float len = length(dir);
    if (len < 1.f)
        return;
    dir = dir * (1.f / len);
    const Vec3f from = chest + dir * 0.9f;
    inv_.call<void>(N::MISC::SHOOT_SINGLE_BULLET_BETWEEN_COORDS, V(from), V(target), int32_t{0}, true,
                    weapon ? weapon : kWeaponUnarmed, NativeHandle{}, true, -1.f, false);
}

void ViseGame::ped_fight(EntityRef ped, EntityRef target, bool on)
{
    const auto h = H(ped);
    if (!on) {
        inv_.call<void>(N::TASK::CLEAR_PED_TASKS, h, false, false);
        return;
    }
    if (!no_damage_peds_[ped.lo]) {
        // Its blows do nothing here: the other PC sends the real hits.
        for (int32_t t = 0; t <= 18; ++t)
            inv_.call<void>(N::PED::_SET_DAMAGE_MODIFIER_FOR_DAMAGE_TYPE, h, t, 0.f);
        no_damage_peds_[ped.lo] = true;
    }
    // (ped, target, combat flags, threat flags, duration ms, p5): 8 cells.
    inv_.call<void>(N::TASK::TASK_COMBAT_PED, h, H(target), uint32_t{0}, int32_t{16}, int32_t{4000}, int32_t{0});
}

// The animation copy hooks the game's pose pass. Before writing any hook,
// log the first bytes of the functions it needs (from the VISE skeleton
// notes for 1.0.2.1), so the hook can be checked against the real code.
void ViseGame::log_pose_probe()
{
    vise_target_image_info_v1 info{};
    info.size = sizeof(info);
    if (host_.target_image(&info) != VISE_OK || info.base_address == 0) {
        log(LogLevel::Info, "pose probe: no game image info");
        return;
    }
    log(LogLevel::Info, "pose probe: image base " + hex64(info.base_address) + " size " + hex64(info.image_size) +
                            " stamp " + hex32(info.coff_timestamp) + " build " +
                            std::string(info.build.data ? info.build.data : "", info.build.data ? info.build.len : 0));
    struct Probe {
        const char* name;
        uint64_t rva;
    };
    static constexpr Probe probes[] = {
        {"eval_pose", 0x04DA5740}, {"bone_local", 0x04DA5A80}, {"ped_skeleton_of", 0x04E258A0},
        {"ped_skeleton_inner", 0x04E258F0}, {"cloth_job", 0x048B0590}, {"drivers_job", 0x048B3530},
        {"handle_to_ped", 0x0526E340},
    };
    for (const auto& p : probes) {
        if (p.rva + 64 > info.image_size)
            continue;
        uint8_t bytes[64];
        const int n = read_code_bytes(info.base_address + p.rva, bytes, 64);
        std::string hex;
        for (int i = 0; i < n; ++i) {
            static const char* d = "0123456789abcdef";
            hex += d[bytes[i] >> 4];
            hex += d[bytes[i] & 15];
            hex += ' ';
        }
        log(LogLevel::Info, std::string("pose probe ") + p.name + " +" + hex32(static_cast<uint32_t>(p.rva)) + ": " +
                                (n > 0 ? hex : std::string("unreadable")));
    }
    std::string err;
    if (pose::install(info.base_address, info.image_size, err))
        log(LogLevel::Info, "pose copy: hook in");
    else
        log(LogLevel::Warn, "pose copy off: " + err);
}

namespace {
double mono_ms()
{
    using namespace std::chrono;
    return duration<double, std::milli>(steady_clock::now().time_since_epoch()).count();
}
}

bool ViseGame::pose_supported() { return pose::installed(); }

std::optional<IGame::Pose> ViseGame::read_local_pose()
{
    if (!pose::installed())
        return std::nullopt;
    const double now = mono_ms();
    if (now - local_checked_ms_ > 500) {
        local_checked_ms_ = now;
        const auto ped = inv_.call<NativeHandle>(N::PLAYER::PLAYER_PED_ID);
        void* skel = pose::skeleton_of(R(ped));
        if (skel != local_skel_) {
            local_skel_ = skel;
            local_rig_ = pose::rig_of(skel);
            log(LogLevel::Info, "pose copy: my skeleton " + hex64(reinterpret_cast<uint64_t>(skel)) + " rig " +
                                    hex32(local_rig_));
        }
        pose::set_local(local_skel_, local_rig_);
    }
    if (now - pose_stats_ms_ > 15000) {
        pose_stats_ms_ = now;
        log(LogLevel::Debug, pose::stats());
    }
    Pose p;
    if (!pose::take_local(p))
        return std::nullopt;
    return p;
}

void ViseGame::set_copy_pose(EntityRef ped, const Pose* pose)
{
    if (!pose::installed())
        return;
    CopySkel& c = copy_skels_[ped.lo];
    const double now = mono_ms();
    if (now - c.checked_ms > 1000) {
        c.checked_ms = now;
        void* skel = pose::skeleton_of(ped);
        if (skel != c.skel) {
            pose::clear_copy(c.skel);
            c.skel = skel;
            c.rig = pose::rig_of(skel);
            c.warned = false;
        }
    }
    if (!pose || !c.skel) {
        pose::clear_copy(c.skel);
        if (!pose)
            copy_skels_.erase(ped.lo);
        return;
    }
    if (pose->rig != c.rig) {
        if (!c.warned) {
            c.warned = true;
            log(LogLevel::Warn, "pose copy: the copy's skeleton (rig " + hex32(c.rig) +
                                    ") differs from the player's (rig " + hex32(pose->rig) + "); not copying");
        }
        pose::clear_copy(c.skel);
        return;
    }
    pose::set_copy(c.skel, *pose);
}

void ViseGame::shutdown_pose() { pose::uninstall(); }


bool ViseGame::entity_exists(EntityRef e)
{
    return e.valid() && inv_.call<bool>(N::ENTITY::DOES_ENTITY_EXIST, H(e));
}

Vec3f ViseGame::entity_pos(EntityRef e)
{
    if (!e.valid())
        return {NAN, NAN, NAN};
    return F(inv_.call<vise::Vec3>(N::ENTITY::GET_ENTITY_COORDS, H(e), true));
}

void ViseGame::delete_entity(EntityRef& e, bool)
{
    if (!e.valid())
        return;
    NativeHandle h = H(e);
    vise::game::Entity::delete_entity_safe(inv_, h, true);
    e = {};
}

bool ViseGame::model_valid(uint64_t model)
{
    if (model == 0)
        return false;
    auto it = model_valid_cache_.find(model);
    if (it != model_valid_cache_.end())
        return it->second;
    const bool ok = inv_.call<bool>(N::STREAMING::IS_MODEL_VALID, model);
    model_valid_cache_[model] = ok;
    return ok;
}

void ViseGame::request_model(uint64_t model) { inv_.call<void>(N::STREAMING::REQUEST_MODEL, model); }

bool ViseGame::model_loaded(uint64_t model) { return inv_.call<bool>(N::STREAMING::HAS_MODEL_LOADED, model); }

void ViseGame::release_model(uint64_t model)
{
    inv_.call<void>(N::STREAMING::SET_MODEL_AS_NO_LONGER_NEEDED, model);
}

int ViseGame::request_ped(uint64_t model, Vec3f pos, float heading)
{
    if (!create_ped_hash_) {
        warn_once("create_ped", "this VISE has no VISE::_CREATE_PED (needs VISE 0.5.0+ and game 1.0.2.1): "
                                "other players cannot be shown");
        return -1;
    }
    const auto r = inv_.try_call<int32_t>(create_ped_hash_, model, V(pos), heading);
    if (!r) {
        warn_once("create_ped_call", "VISE::_CREATE_PED failed when called");
        return -1;
    }
    return *r == 1 ? 1 : (*r == 0 ? 0 : -1);
}

EntityRef ViseGame::find_new_ped(uint64_t model, Vec3f pos, float radius, const std::vector<EntityRef>& exclude)
{
    alignas(16) NativeHandle out{};
    const bool found = inv_.call<bool>(N::PED::GET_CLOSEST_PED, V(pos), radius, true, true, &out, false, false,
                                       false, false);
    if (found && out.valid() && !contains(exclude, R(out)) &&
        inv_.call<uint64_t>(N::ENTITY::GET_ENTITY_MODEL, out) == model)
        return R(out);

    // The closest ped may be someone else: scan the peds near the player.
    const auto me = inv_.call<NativeHandle>(N::PLAYER::PLAYER_PED_ID);
    alignas(16) uint64_t arr[4] = {};
    inv_.call<void>(N::PED::GET_PED_NEARBY_PEDS, me, &arr[0], int32_t{-1});
    NativeHandle list[64];
    const int n = read_entity_array(arr[0], list, 64);
    for (int i = 0; i < n; ++i) {
        const auto& h = list[i];
        if (!h.valid() || contains(exclude, R(h)))
            continue;
        if (inv_.call<uint64_t>(N::ENTITY::GET_ENTITY_MODEL, h) != model)
            continue;
        const Vec3f p = F(inv_.call<vise::Vec3>(N::ENTITY::GET_ENTITY_COORDS, h, true));
        if (length(p - pos) <= radius)
            return R(h);
    }
    return {};
}

void ViseGame::setup_remote_ped(EntityRef e)
{
    const auto h = H(e);
    // A ped made by the async create arrives hidden: both calls are needed (VISE notes).
    inv_.call<void>(N::ENTITY::SET_ENTITY_VISIBLE, h, true);
    inv_.call<void>(N::ENTITY::SET_ENTITY_ALPHA, h, int32_t{255}, false);
    inv_.call<void>(N::ENTITY::SET_ENTITY_AS_MISSION_ENTITY, h, true, true);
    inv_.call<void>(N::ENTITY::SET_ENTITY_INVINCIBLE, h, true);
    inv_.call<void>(N::PED::SET_BLOCKING_OF_NON_TEMPORARY_EVENTS, h, true);
    inv_.call<void>(N::PED::SET_PED_KEEP_TASK, h, true);
    inv_.call<void>(N::PED::SET_PED_CAN_RAGDOLL, h, false);
}

void ViseGame::ped_go_to(EntityRef e, Vec3f target, float move_blend, float final_heading)
{
    // TASK_GO_STRAIGHT_TO_COORD takes the ped and then an 80-byte struct by value in
    // 10 cells (VISE ped-flags-anims-tasks notes, section 5.3).
    struct alignas(16) Params {
        float x, y, z, pad0;
        float move_blend;
        int32_t timeout_ms;
        uint8_t stop_at_end;
        uint8_t pad1[3];
        float distance_to_slide;
        float target_heading;
        uint8_t look_at_entity[16];
        uint8_t pad2[12];
        float look_x, look_y, look_z, pad3;
    };
    static_assert(sizeof(Params) == 0x50);
    Params p{};
    p.x = target.x;
    p.y = target.y;
    p.z = target.z;
    p.move_blend = std::clamp(move_blend, 1.f, 3.f);
    p.timeout_ms = 20000;
    p.stop_at_end = 0;
    p.distance_to_slide = 0.f;
    p.target_heading = std::isfinite(final_heading) ? final_heading : 40000.f;
    uint64_t cells[10];
    std::memcpy(cells, &p, sizeof(cells));
    vise::NativeCall nc{};
    nc.push_handle(H(e));
    for (uint64_t c : cells)
        nc.push_u64(c);
    if (!inv_.call_raw(N::TASK::TASK_GO_STRAIGHT_TO_COORD, nc))
        warn_once("go_straight", "TASK_GO_STRAIGHT_TO_COORD failed");
}

void ViseGame::ped_stand_still(EntityRef e, float heading)
{
    inv_.call<void>(N::TASK::TASK_STAND_STILL, H(e), int32_t{-1});
    if (std::isfinite(heading))
        inv_.call<void>(N::ENTITY::SET_ENTITY_HEADING, H(e), heading);
}

void ViseGame::ped_teleport(EntityRef e, Vec3f pos, float heading)
{
    vise::game::Entity ent(inv_, H(e));
    if (!ent.set_coords_and_heading(V(pos), std::isfinite(heading) ? heading : 0.f, false, true, 0.f)) {
        ent.set_coords(V(pos));
        ent.set_heading_rad(heading);
    }
}

EntityRef ViseGame::ped_vehicle(EntityRef ped)
{
    if (!ped.valid())
        return {};
    const auto v = inv_.call<NativeHandle>(N::PED::GET_VEHICLE_PED_IS_USING, H(ped), false);
    return R(v);
}

void ViseGame::ped_put_in_vehicle(EntityRef ped, EntityRef vehicle, int seat)
{
    inv_.call<void>(N::PED::SET_PED_INTO_VEHICLE, H(ped), H(vehicle), static_cast<int32_t>(seat));
}

void ViseGame::ped_leave_vehicle_now(EntityRef ped)
{
    // CLEAR_PED_TASKS_IMMEDIATELY(ped, false, false) takes a ped out of a car (VISE notes).
    vise::game::Task(inv_).clear_ped_tasks_immediately(H(ped), false, false);
}

int ViseGame::request_vehicle(uint64_t model, Vec3f pos, float heading)
{
    if (!create_vehicle_hash_) {
        warn_once("create_vehicle", "this VISE has no VISE::_CREATE_VEHICLE: other players' cars cannot be shown");
        return -1;
    }
    const auto r = inv_.try_call<int32_t>(create_vehicle_hash_, model, V(pos), heading);
    if (!r) {
        warn_once("create_vehicle_call", "VISE::_CREATE_VEHICLE failed when called");
        return -1;
    }
    return *r == 1 ? 1 : (*r == 0 ? 0 : -1);
}

EntityRef ViseGame::find_new_vehicle(uint64_t model, Vec3f pos, float radius, const std::vector<EntityRef>& exclude)
{
    for (int32_t flags : {70, 0, 127}) {
        const auto h = inv_.call<NativeHandle>(N::VEHICLE::GET_CLOSEST_VEHICLE, V(pos), radius, model, flags);
        if (h.valid() && !contains(exclude, R(h)) && inv_.call<uint64_t>(N::ENTITY::GET_ENTITY_MODEL, h) == model)
            return R(h);
    }
    const auto me = inv_.call<NativeHandle>(N::PLAYER::PLAYER_PED_ID);
    alignas(16) uint64_t arr[4] = {};
    inv_.call<void>(N::PED::GET_PED_NEARBY_VEHICLES, me, &arr[0]);
    NativeHandle list[64];
    const int n = read_entity_array(arr[0], list, 64);
    for (int i = 0; i < n; ++i) {
        const auto& h = list[i];
        if (!h.valid() || contains(exclude, R(h)))
            continue;
        if (inv_.call<uint64_t>(N::ENTITY::GET_ENTITY_MODEL, h) != model)
            continue;
        const Vec3f p = F(inv_.call<vise::Vec3>(N::ENTITY::GET_ENTITY_COORDS, h, true));
        if (length(p - pos) <= radius)
            return R(h);
    }
    return {};
}

void ViseGame::setup_remote_vehicle(EntityRef e)
{
    const auto h = H(e);
    inv_.call<void>(N::ENTITY::SET_ENTITY_AS_MISSION_ENTITY, h, true, true);
    inv_.call<void>(N::ENTITY::SET_ENTITY_VISIBLE, h, true);
    inv_.call<void>(N::ENTITY::SET_ENTITY_ALPHA, h, int32_t{255}, false);
    inv_.call<void>(N::ENTITY::SET_ENTITY_INVINCIBLE, h, true);
}

std::vector<NearbyVehicle> ViseGame::nearby_vehicles(int max)
{
    std::vector<NearbyVehicle> out;
    const auto me = inv_.call<NativeHandle>(N::PLAYER::PLAYER_PED_ID);
    alignas(16) uint64_t arr[4] = {};
    inv_.call<void>(N::PED::GET_PED_NEARBY_VEHICLES, me, &arr[0]);
    NativeHandle list[128];
    const int n = read_entity_array(arr[0], list, 128);
    for (int i = 0; i < n && static_cast<int>(out.size()) < max; ++i) {
        const auto& h = list[i];
        if (!h.valid() || !inv_.call<bool>(N::ENTITY::DOES_ENTITY_EXIST, h))
            continue;
        NearbyVehicle v;
        v.entity = R(h);
        v.model = inv_.call<uint64_t>(N::ENTITY::GET_ENTITY_MODEL, h);
        v.pos = F(inv_.call<vise::Vec3>(N::ENTITY::GET_ENTITY_COORDS, h, true));
        v.rot = F(inv_.call<vise::Vec3>(N::ENTITY::GET_ENTITY_ROTATION, h, int32_t{2}));
        if (!finite(v.pos) || !finite(v.rot) || v.model == 0)
            continue;
        v.mission = inv_.call<bool>(N::ENTITY::IS_ENTITY_A_MISSION_ENTITY, h);
        const auto driver = inv_.call<NativeHandle>(N::VEHICLE::GET_PED_IN_VEHICLE_SEAT, h, int32_t{-1});
        if (driver.valid() && inv_.call<bool>(N::ENTITY::DOES_ENTITY_EXIST, driver)) {
            v.driver_is_player = inv_.call<bool>(N::PED::IS_PED_A_PLAYER, driver);
            v.driver_model = inv_.call<uint64_t>(N::ENTITY::GET_ENTITY_MODEL, driver);
        }
        out.push_back(v);
    }
    return out;
}

void ViseGame::suppress_ambient_vehicles()
{
    vise::game::Population pop(inv_);
    pop.set_vehicle_density_this_frame(0.f);
    pop.set_random_vehicle_density_this_frame(0.f);
    pop.set_parked_vehicle_density_this_frame(0.f);
}

void ViseGame::clear_ambient_vehicles()
{
    vise::game::Population(inv_).clear_ambient_vehicle_population();
}

std::vector<NearbyPed> ViseGame::nearby_peds(int max)
{
    std::vector<NearbyPed> out;
    const auto me = inv_.call<NativeHandle>(N::PLAYER::PLAYER_PED_ID);
    alignas(16) uint64_t arr[4] = {};
    inv_.call<void>(N::PED::GET_PED_NEARBY_PEDS, me, &arr[0], int32_t{-1});
    NativeHandle list[128];
    const int n = read_entity_array(arr[0], list, 128);
    for (int i = 0; i < n && static_cast<int>(out.size()) < max; ++i) {
        const auto& h = list[i];
        if (!h.valid() || !inv_.call<bool>(N::ENTITY::DOES_ENTITY_EXIST, h))
            continue;
        NearbyPed p;
        p.entity = R(h);
        p.model = inv_.call<uint64_t>(N::ENTITY::GET_ENTITY_MODEL, h);
        p.pos = F(inv_.call<vise::Vec3>(N::ENTITY::GET_ENTITY_COORDS, h, true));
        p.heading = inv_.call<float>(N::ENTITY::GET_ENTITY_HEADING, h);
        if (!std::isfinite(p.heading))
            p.heading = 0.f;
        p.vel = F(inv_.call<vise::Vec3>(N::ENTITY::GET_ENTITY_VELOCITY, h, int32_t{-1}));
        if (!finite(p.pos) || p.model == 0)
            continue;
        if (!finite(p.vel))
            p.vel = {};
        p.mission = inv_.call<bool>(N::ENTITY::IS_ENTITY_A_MISSION_ENTITY, h);
        p.is_player = inv_.call<bool>(N::PED::IS_PED_A_PLAYER, h);
        p.human = inv_.call<bool>(N::PED::IS_PED_HUMAN, h);
        p.in_vehicle = inv_.call<bool>(N::PED::IS_PED_IN_ANY_VEHICLE, h, false);
        const bool dead = inv_.call<bool>(N::PED::IS_PED_DEAD_OR_DYING, h, true);
        const bool ragdoll = vise::game::Ragdoll(inv_).is_ragdoll(h);
        p.flags = static_cast<uint8_t>((dead ? kPfDead : 0) | (ragdoll ? kPfRagdoll : 0));
        const int32_t hp = inv_.call<int32_t>(N::ENTITY::GET_ENTITY_HEALTH, h);
        const int32_t max_hp = inv_.call<int32_t>(N::ENTITY::GET_ENTITY_MAX_HEALTH, h);
        p.health = dead ? 0 : static_cast<uint8_t>(max_hp > 0 ? std::clamp(hp * 100 / max_hp, 0, 100) : 100);
        out.push_back(p);
    }
    return out;
}

void ViseGame::suppress_ambient_peds()
{
    vise::game::Population pop(inv_);
    pop.set_ped_density_this_frame(0.f);
}

void ViseGame::clear_ambient_peds()
{
    vise::game::Population(inv_).clear_all_ped_population(true, true, true);
}

void ViseGame::ped_ragdoll(EntityRef ped, int ms)
{
    // Copies are made with ragdoll off (setup_remote_ped): allow it first.
    inv_.call<void>(N::PED::SET_PED_CAN_RAGDOLL, H(ped), true);
    (void)vise::game::Ragdoll(inv_).request_script(H(ped), ms, ms + 500);
}

namespace {
// Reads a script array of mod items (VISE notes: count at +0x08, element size
// at +0x10, elements from +0x28, the item hash in the low 4 bytes).
int read_item_array(uint64_t ptr, uint32_t* out, int max_out)
{
#if defined(_MSC_VER)
    if (ptr < 0x10000)
        return -1;
    __try {
        const auto* arr = reinterpret_cast<const uint8_t*>(ptr);
        const uint32_t count = *reinterpret_cast<const uint32_t*>(arr + 0x08);
        const uint32_t elem = *reinterpret_cast<const uint32_t*>(arr + 0x10);
        if (elem < 4 || elem > 0x40 || count > 1024)
            return -1;
        const int n = static_cast<int>(std::min<uint32_t>(count, static_cast<uint32_t>(max_out)));
        for (int i = 0; i < n; ++i)
            out[i] = *reinterpret_cast<const uint32_t*>(arr + 0x28 + static_cast<size_t>(i) * elem);
        return n;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
#else
    (void)ptr;
    (void)out;
    (void)max_out;
    return -1;
#endif
}
} // namespace

std::optional<IGame::VehicleLook> ViseGame::read_vehicle_look(EntityRef vehicle)
{
    alignas(16) uint64_t arr[4] = {};
    inv_.call<void>(N::VEHICLE::_GET_MOD_ITEMS_ON_VEHICLE, H(vehicle), &arr[0]);
    uint32_t items[512];
    const int n = read_item_array(arr[0], items, 512);
    if (n < 0)
        return std::nullopt;
    VehicleLook look;
    look.items.assign(items, items + n);
    std::sort(look.items.begin(), look.items.end());
    look.items.erase(std::unique(look.items.begin(), look.items.end()), look.items.end());
    look.dirt = inv_.call<float>(N::VEHICLE::GET_VEHICLE_DIRT_LEVEL, H(vehicle));
    if (!std::isfinite(look.dirt))
        look.dirt = 0.f;
    return look;
}

int ViseGame::apply_vehicle_look(EntityRef vehicle, const VehicleLook& look)
{
    // VISE recipe: take off what the source lacks, put on what it has, set the
    // dirt; call again a moment later for whatever didn't take.
    const auto cur = read_vehicle_look(vehicle);
    if (!cur)
        return -1;
    int differ = 0;
    const auto h = H(vehicle);
    for (uint32_t it : cur->items)
        if (!std::binary_search(look.items.begin(), look.items.end(), it)) {
            inv_.call<void>(N::VEHICLE::_REMOVE_MOD_ITEM_FROM_VEHICLE, h, it);
            ++differ;
        }
    for (uint32_t it : look.items)
        if (!std::binary_search(cur->items.begin(), cur->items.end(), it)) {
            inv_.call<void>(N::VEHICLE::_ADD_MOD_ITEM_TO_VEHICLE, h, it, false);
            ++differ;
        }
    if (std::fabs(cur->dirt - look.dirt) > 0.05f)   // dirt is 0..1
        inv_.call<void>(N::VEHICLE::SET_VEHICLE_DIRT_LEVEL, h, look.dirt);
    return differ;
}

EntityRef ViseGame::vehicle_ped_is_entering(EntityRef ped)
{
    const auto v = inv_.call<NativeHandle>(N::PED::GET_VEHICLE_PED_IS_ENTERING, H(ped), false);
    return v.valid() ? R(v) : EntityRef{};
}

int ViseGame::seat_ped_is_entering(EntityRef ped)
{
    return inv_.call<int32_t>(N::PED::GET_SEAT_PED_IS_TRYING_TO_ENTER, H(ped));
}

void ViseGame::ped_enter_vehicle(EntityRef ped, EntityRef vehicle, int seat)
{
    // (ped, vehicle, timeout ms, seat, speed, flags); a timeout of 0 aborts (VISE notes).
    inv_.call<void>(N::TASK::TASK_ENTER_VEHICLE, H(ped), H(vehicle), int32_t{5000}, int32_t{seat}, 1.0f, int32_t{0});
}

void ViseGame::make_hittable(EntityRef ped)
{
    // Not invincible, so the game records hits on it, but it loses only a
    // tenth of the damage: the real health lives on the other player's PC.
    const auto h = H(ped);
    inv_.call<void>(N::ENTITY::SET_ENTITY_INVINCIBLE, h, false);
    inv_.call<void>(N::ENTITY::SET_ENTITY_MAX_HEALTH, h, int32_t{1000});
    vise::game::Entity(inv_, h).set_health(1000);
    inv_.call<void>(N::PED::_SET_TOTAL_PED_DAMAGE_MODIFIER, h, 0.1f);
    inv_.call<void>(N::ENTITY::CLEAR_ENTITY_LAST_DAMAGE_ENTITY, h);
}

int ViseGame::hit_by_local_player(EntityRef ped)
{
    const auto h = H(ped);
    const auto me = inv_.call<NativeHandle>(N::PLAYER::PLAYER_PED_ID);
    const bool by_me = inv_.call<bool>(N::ENTITY::HAS_ENTITY_BEEN_DAMAGED_BY_ENTITY, h, me, true, true);
    const int32_t hp = inv_.call<int32_t>(N::ENTITY::GET_ENTITY_HEALTH, h);
    const bool hurt = hp > 0 && hp < 1000;
    if (!by_me && !hurt)
        return 0;
    const bool shooting = inv_.call<bool>(N::PED::IS_PED_SHOOTING, me);
    if (!by_me) {
        // The damage record may miss melee: take a health drop as our hit when
        // we stand right next to it (or are shooting).
        const Vec3f a = F(inv_.call<vise::Vec3>(N::ENTITY::GET_ENTITY_COORDS, h, true));
        const Vec3f b = F(inv_.call<vise::Vec3>(N::ENTITY::GET_ENTITY_COORDS, me, true));
        if (!shooting && length(a - b) > 3.5f) {
            vise::game::Entity(inv_, h).set_health(1000);
            return 0;
        }
    }
    inv_.call<void>(N::ENTITY::CLEAR_ENTITY_LAST_DAMAGE_ENTITY, h);
    vise::game::Entity(inv_, h).set_health(1000);
    // How hard: the copy lost a tenth of the real damage; on a player's ~200
    // health that is lost * 5 percent. With a floor: a punch 8, a shot 25.
    const int lost = hurt ? (1000 - hp) : 0;
    int dmg = shooting ? 25 : 8;
    dmg = std::max(dmg, std::min(lost * 5, 80));
    return dmg;
}

void ViseGame::take_hit(int damage, EntityRef attacker, bool knock_down)
{
    const auto me = inv_.call<NativeHandle>(N::PLAYER::PLAYER_PED_ID);
    // damage is on a 0..100 scale: turn it into the player's own health points.
    const int32_t max_hp = inv_.call<int32_t>(N::ENTITY::GET_ENTITY_MAX_HEALTH, me);
    const int32_t hp_dmg = std::max<int32_t>(1, damage * (max_hp > 0 ? max_hp : 200) / 100);
    // (ped, damage, flags, instigator, bool, weapon hash) per the VISE verified list.
    inv_.call<void>(N::PED::APPLY_DAMAGE_TO_PED, me, hp_dmg, int32_t{0},
                    attacker.valid() ? H(attacker) : NativeHandle{}, false, uint32_t{0});
    if (knock_down)
        (void)vise::game::Ragdoll(inv_).request_script(me, 1200, 2000);
}

void ViseGame::ped_kill(EntityRef ped)
{
    const auto h = H(ped);
    inv_.call<void>(N::ENTITY::SET_ENTITY_INVINCIBLE, h, false);
    vise::game::Entity(inv_, h).set_health(0);
}

VehicleRead ViseGame::read_vehicle(EntityRef e)
{
    VehicleRead r;
    if (!e.valid())
        return r;
    const auto h = H(e);
    r.pos = F(inv_.call<vise::Vec3>(N::ENTITY::GET_ENTITY_COORDS, h, true));
    r.rot = F(inv_.call<vise::Vec3>(N::ENTITY::GET_ENTITY_ROTATION, h, int32_t{2}));
    r.vel = F(inv_.call<vise::Vec3>(N::ENTITY::GET_ENTITY_VELOCITY, h, int32_t{-1}));
    if (!finite(r.pos) || !finite(r.rot))
        return r;
    if (!finite(r.vel))
        r.vel = {};
    const int32_t hp = inv_.call<int32_t>(N::ENTITY::GET_ENTITY_HEALTH, h);
    const int32_t max_hp = inv_.call<int32_t>(N::ENTITY::GET_ENTITY_MAX_HEALTH, h);
    if (max_hp > 0)
        r.health = static_cast<uint8_t>(std::clamp(hp * 100 / max_hp, 0, 100));
    r.engine_on = true;
    r.ok = true;
    return r;
}

void ViseGame::drive_vehicle(EntityRef e, Vec3f pos, Vec3f rot, Vec3f vel, bool teleport)
{
    vise::game::Entity ent(inv_, H(e));
    if (teleport)
        ent.set_coords(V(pos));
    ent.set_rotation_rad(V(rot), 2, true);
    ent.set_velocity(V(vel));
}

std::optional<WorldState> ViseGame::read_world()
{
    vise::game::Clock clock(inv_);
    vise::game::World world(inv_);
    WorldState w;
    const auto t = clock.time();
    if (t.hours < 0 || t.hours > 23 || t.minutes < 0 || t.minutes > 59)
        return std::nullopt;
    w.hour = static_cast<uint8_t>(t.hours);
    w.minute = static_cast<uint8_t>(t.minutes);
    if (auto ws = world.weather_state()) {
        w.weather_prev = ws->prev_hash;
        w.weather_next = ws->next_hash;
        w.weather_blend = std::isfinite(ws->blend) ? ws->blend : 0.f;
    }
    return w;
}

void ViseGame::apply_world(const WorldState& w, bool set_clock, bool set_weather)
{
    if (set_clock)
        vise::game::Clock(inv_).set_time(w.hour, w.minute, 0, false);
    if (set_weather && w.weather_next != 0)
        vise::game::World(inv_).set_curr_weather_state(w.weather_prev ? w.weather_prev : w.weather_next,
                                                       w.weather_next, w.weather_blend, false);
}

std::optional<ScreenPoint> ViseGame::world_to_screen(Vec3f pos)
{
    const auto sp = vise::game::Hud(inv_).screen_position_from_world(V(pos));
    if (!sp || !std::isfinite(sp->x) || !std::isfinite(sp->y))
        return std::nullopt;
    if (sp->x < 0.f || sp->x > 1.f || sp->y < 0.f || sp->y > 1.f)
        return std::nullopt;
    return ScreenPoint{sp->x, sp->y};
}

// ---------------------------------------------------------------------------
// Map markers. Handles are 4-byte ints. Coordinate blips are used (not entity
// blips) so a player keeps a dot even when their ped is not streamed in here.

namespace {
constexpr uint64_t kBlipAddForCoords = 0x09692FFDAAB262ACULL;  // (u32 style, v3) -> i32
constexpr uint64_t kSetBlipCoords = 0x1DC2B631B0098B0AULL;     // (i32, v3) -> b
constexpr uint64_t kRemoveBlip = 0xB8555AB50D3C3625ULL;        // (i32*) -> void, zeroes it
constexpr uint64_t kBlipOverrideColour = 0xB8122E322D15FD34ULL; // (i32, b, u32 colour) -> b
constexpr uint64_t kSetBlipScale = 0x84D05DA82C78BBE9ULL;      // (i32, f32) -> b
constexpr uint64_t kDisableControlAction = 0xF863094301664992ULL; // (i32 group, u32 action, b) -> void

constexpr uint32_t joaat32(std::string_view text)
{
    uint32_t h = 0;
    for (unsigned char ch : text) {
        if (ch >= 'A' && ch <= 'Z')
            ch = static_cast<unsigned char>(ch + ('a' - 'A'));
        h += ch;
        h += (h << 10);
        h ^= (h >> 6);
    }
    h += (h << 3);
    h ^= (h >> 11);
    h += (h << 15);
    return h;
}

// Everything the player can do with keys, except looking around with the mouse
// and pausing. Blocked every frame while the vimp menu or chat is open.
constexpr std::string_view kBlockedControls[] = {
    "INPUT_MOVE_LR", "INPUT_MOVE_UD", "INPUT_MOVE_UP_ONLY", "INPUT_MOVE_DOWN_ONLY", "INPUT_MOVE_LEFT_ONLY",
    "INPUT_MOVE_RIGHT_ONLY", "INPUT_SPRINT", "INPUT_JUMP", "INPUT_ENTER", "INPUT_VEH_EXIT", "INPUT_DUCK",
    "INPUT_ATTACK", "INPUT_AIM", "INPUT_ATTACK2", "INPUT_MELEE_ATTACK_LIGHT", "INPUT_MELEE_ATTACK_HEAVY",
    "INPUT_MELEE_ATTACK_ALTERNATE", "INPUT_MELEE_BLOCK", "INPUT_RELOAD", "INPUT_COVER", "INPUT_CONTEXT",
    "INPUT_CONTEXT_Y", "INPUT_PHONE", "INPUT_CELLPHONE_CANCEL", "INPUT_OPEN_WHEEL_MENU", "INPUT_SELECT_WEAPON",
    "INPUT_WEAPON_WHEEL_NEXT", "INPUT_WEAPON_WHEEL_PREV", "INPUT_NEXT_WEAPON", "INPUT_PREV_WEAPON",
    "INPUT_SPECIAL_ABILITY", "INPUT_HUD_SPECIAL", "INPUT_CHARACTER_WHEEL", "INPUT_INTERACTION_MENU",
    "INPUT_MAP", "INPUT_MAP_POI", "INPUT_DETONATE", "INPUT_TALK", "INPUT_PICKUP", "INPUT_ARREST",
    "INPUT_GAME_MENU_UP", "INPUT_GAME_MENU_DOWN", "INPUT_GAME_MENU_LEFT", "INPUT_GAME_MENU_RIGHT",
    "INPUT_GAME_MENU_ACCEPT", "INPUT_GAME_MENU_CANCEL", "INPUT_GAME_MENU_OPTION", "INPUT_GAME_MENU_TAB_LEFT",
    "INPUT_GAME_MENU_TAB_RIGHT", "INPUT_FRONTEND_UP", "INPUT_FRONTEND_DOWN", "INPUT_FRONTEND_LEFT",
    "INPUT_FRONTEND_RIGHT", "INPUT_FRONTEND_ACCEPT", "INPUT_FRONTEND_CANCEL", "INPUT_FRONTEND_X",
    "INPUT_FRONTEND_Y", "INPUT_VEH_ACCELERATE", "INPUT_VEH_BRAKE", "INPUT_VEH_MOVE_LR", "INPUT_VEH_MOVE_UD",
    "INPUT_VEH_HANDBRAKE", "INPUT_VEH_HORN", "INPUT_VEH_ATTACK", "INPUT_VEH_AIM", "INPUT_VEH_HEADLIGHT",
    "INPUT_VEH_NEXT_RADIO", "INPUT_VEH_PREV_RADIO", "INPUT_VEH_RADIO_WHEEL", "INPUT_VEH_DUCK",
    "INPUT_VEH_LOOK_BEHIND", "INPUT_VEH_CIN_CAM", "INPUT_NEXT_CAMERA", "INPUT_LOOK_BEHIND",
};

struct BlockedHashes {
    uint32_t h[std::size(kBlockedControls)];
    constexpr BlockedHashes() : h{}
    {
        for (std::size_t i = 0; i < std::size(kBlockedControls); ++i)
            h[i] = joaat32(kBlockedControls[i]);
    }
};
constexpr BlockedHashes kBlockedHashes{};
} // namespace

// ---------------------------------------------------------------------------
// Outfits. Read: copy the ped's outfit into a collection and list it with
// VISE::_GET_OUTFIT_COLLECTION_ITEM. Dress: fill a collection with the items,
// VISE::_LOAD_OUTFIT_COLLECTION, wait for its appearance request to stream in,
// then apply it to the ped (VISE docs, luau-cookbook "Dressing a Ped From an
// Outfit Collection", tested by VISE in game 1.0.2.1).

namespace {
constexpr uint64_t kRequestOutfitCollection = 0xF3C87E2F9F2FF6B1ULL;   // () -> i32
constexpr uint64_t kReleaseOutfitCollection = 0x8D7FC24751107432ULL;   // (i32) -> void
constexpr uint64_t kCopyPedOutfitToCollection = 0xB50C7619AE6B8700ULL; // (ped, i32) -> b
constexpr uint64_t kCopyAppearanceOfPedToCollection = 0xC4A66B60B1AB2291ULL; // (ped, i32) -> b
constexpr uint64_t kInsertOutfitCollectionItem = 0x702229C7017811F7ULL; // (i32, u64) -> b
constexpr uint64_t kGetAppearanceOfOutfitCollection = 0xAFA09F8BEEEE7FB7ULL; // (i32) -> h
constexpr uint64_t kHasOutfitRequestLoaded = 0xFCB8DFE9665755DBULL;    // (h) -> b
constexpr uint64_t kApplyInventoryItemToPed = 0x33E80177B03DA5B6ULL;   // (ped, h, b) -> b
constexpr uint32_t kOutfitStateBase = 0x44E21C90u;                     // joaat("base")

bool collection_valid(uint32_t c) { return (c & 0xFFFFu) != 0xFFFFu && c != 0; }
} // namespace

std::optional<std::vector<uint64_t>> ViseGame::read_outfit(EntityRef ped)
{
    if (!outfit_supported() || !ped.valid())
        return std::nullopt;
    std::vector<uint64_t> items;
    // Two copies: what the ped wears (clothes and the managed kits), then its
    // appearance (head, skin, hair, tattoos, piercings...): in 0.4.0 the hair did
    // not always come with the first one.
    const uint64_t copies[2] = {kCopyPedOutfitToCollection, kCopyAppearanceOfPedToCollection};
    for (const uint64_t copy : copies) {
        const uint32_t coll = static_cast<uint32_t>(inv_.call<int32_t>(kRequestOutfitCollection));
        if (!collection_valid(coll)) {
            warn_once("outfit_read", "no free outfit collections to read the player's outfit");
            break;
        }
        if (inv_.call<bool>(copy, H(ped), static_cast<int32_t>(coll))) {
            for (int32_t i = 0; i < static_cast<int32_t>(kMaxOutfitItems); ++i) {
                const uint64_t it = inv_.call<uint64_t>(outfit_item_hash_, static_cast<int32_t>(coll), i);
                if (it == 0)
                    break;
                const uint32_t item = static_cast<uint32_t>(it);
                const bool have = std::any_of(items.begin(), items.end(),
                                              [&](uint64_t x) { return static_cast<uint32_t>(x) == item; });
                if (!have && items.size() < kMaxOutfitItems)
                    items.push_back(it);
            }
        } else {
            warn_once(copy == kCopyPedOutfitToCollection ? "outfit_copy" : "appearance_copy",
                      copy == kCopyPedOutfitToCollection ? "_COPY_PED_OUTFIT_TO_COLLECTION failed on the player"
                                                         : "_COPY_APPEARANCE_OF_PED_TO_COLL failed on the player");
        }
        inv_.call<void>(kReleaseOutfitCollection, static_cast<int32_t>(coll));
    }
    if (items.empty())
        return std::nullopt;
    return items;
}

int32_t ViseGame::outfit_begin(const std::vector<uint64_t>& items, int& refused)
{
    refused = 0;
    if (!outfit_supported() || items.empty())
        return -1;
    const uint32_t coll = static_cast<uint32_t>(inv_.call<int32_t>(kRequestOutfitCollection));
    if (!collection_valid(coll))
        return -1;
    const auto c = static_cast<int32_t>(coll);
    int taken = 0;
    for (const uint64_t it : items) {
        const uint32_t item = static_cast<uint32_t>(it);
        // As sent; then with the base state; then with none (Modmee does the same).
        if (inv_.call<bool>(kInsertOutfitCollectionItem, c, it) ||
            inv_.call<bool>(kInsertOutfitCollectionItem, c, (static_cast<uint64_t>(kOutfitStateBase) << 32) | item) ||
            inv_.call<bool>(kInsertOutfitCollectionItem, c, static_cast<uint64_t>(item)))
            ++taken;
        else
            ++refused;
    }
    // Missing body or head pieces would leave the copy half dressed; only go on
    // when most of the look went in.
    if (taken == 0 || refused * 4 > static_cast<int>(items.size())) {
        inv_.call<void>(kReleaseOutfitCollection, c);
        return -1;
    }
    if (!inv_.call<bool>(outfit_load_hash_, c)) {
        warn_once("outfit_load", "VISE::_LOAD_OUTFIT_COLLECTION did not accept the outfit");
        inv_.call<void>(kReleaseOutfitCollection, c);
        return -1;
    }
    const int32_t job = next_dress_job_++;
    dress_jobs_[job] = DressJob{coll, false, {}};
    return job;
}

int ViseGame::outfit_poll(int32_t job, EntityRef ped)
{
    auto it = dress_jobs_.find(job);
    if (it == dress_jobs_.end() || !ped.valid())
        return -1;
    DressJob& d = it->second;
    if (!d.have_request) {
        d.request = inv_.call<NativeHandle>(kGetAppearanceOfOutfitCollection, static_cast<int32_t>(d.collection));
        d.have_request = true;
    }
    if (!inv_.call<bool>(kHasOutfitRequestLoaded, d.request))
        return 0;
    return inv_.call<bool>(kApplyInventoryItemToPed, H(ped), d.request, false) ? 1 : -1;
}

void ViseGame::outfit_end(int32_t job)
{
    auto it = dress_jobs_.find(job);
    if (it == dress_jobs_.end())
        return;
    inv_.call<void>(kReleaseOutfitCollection, static_cast<int32_t>(it->second.collection));
    dress_jobs_.erase(it);
}

// ---------------------------------------------------------------------------
// Modmee (the vimp build): its core DLL exports modmee_ext. The core is loaded
// from a copy with a changing name (live_<n>.dll) and can be swapped while the
// game runs, so it is looked up again on every use.

namespace {
struct ModmeeExtV1 {
    uint32_t size, version;
    uint32_t (*get_player_body)(char* out, uint32_t cap);
    int32_t (*set_model_body)(uint64_t model, const char* text, uint32_t len);
    void (*clear_model_body)(uint64_t model);
};

const ModmeeExtV1* find_modmee()
{
#ifdef _WIN32
    HMODULE mods[1024];
    DWORD needed = 0;
    if (!EnumProcessModules(GetCurrentProcess(), mods, sizeof(mods), &needed))
        return nullptr;
    const DWORD n = std::min<DWORD>(needed / sizeof(HMODULE), 1024);
    using GetFn = const ModmeeExtV1* (*)();
    for (DWORD i = 0; i < n; ++i) {
        if (auto get = reinterpret_cast<GetFn>(reinterpret_cast<void*>(GetProcAddress(mods[i], "modmee_ext")))) {
            const ModmeeExtV1* e = get();
            if (e && e->version >= 1 && e->size >= sizeof(ModmeeExtV1) && e->get_player_body && e->set_model_body &&
                e->clear_model_body)
                return e;
        }
    }
#endif
    return nullptr;
}
} // namespace

std::optional<std::string> ViseGame::read_body()
{
    const ModmeeExtV1* e = find_modmee();
    if (!e)
        return std::nullopt;
    std::string text(4096, '\0');
    uint32_t n = e->get_player_body(text.data(), static_cast<uint32_t>(text.size()));
    if (n >= text.size() && n < kMaxBodyText) {
        text.assign(n + 1, '\0');
        n = e->get_player_body(text.data(), static_cast<uint32_t>(text.size()));
    }
    text.resize(std::min<std::size_t>(n, text.size() - 1));
    return text;
}

bool ViseGame::set_model_body(uint64_t model, const std::string& text)
{
    const ModmeeExtV1* e = find_modmee();
    return e && e->set_model_body(model, text.data(), static_cast<uint32_t>(text.size())) == 0;
}

void ViseGame::clear_model_body(uint64_t model)
{
    if (const ModmeeExtV1* e = find_modmee())
        e->clear_model_body(model);
}

std::optional<float> ViseGame::ground_z(Vec3f probe)
{
    auto z = vise::game::World(inv_).get_ground_z(V(probe));
    if (z && !std::isfinite(*z))
        return std::nullopt;
    return z;
}

int32_t ViseGame::blip_create(Vec3f pos)
{
    int32_t blip = inv_.call<int32_t>(kBlipAddForCoords, blip_style_, V(pos));
    if (blip == 0) {
        warn_once("blip", "BLIP_ADD_FOR_COORDS returned no map blip");
        return 0;
    }
    if (blip_colour_ != 0)
        (void)inv_.call<bool>(kBlipOverrideColour, blip, true, blip_colour_);
    if (blip_scale_ > 0.f)
        (void)inv_.call<bool>(kSetBlipScale, blip, blip_scale_);
    return blip;
}

void ViseGame::blip_move(int32_t blip, Vec3f pos)
{
    if (blip != 0)
        (void)inv_.call<bool>(kSetBlipCoords, blip, V(pos));
}

void ViseGame::blip_remove(int32_t& blip)
{
    if (blip == 0)
        return;
    // No DOES_BLIP_EXIST check first: it answered false for our coordinate blips
    // and the dot stayed on the map after the player left (0.4.0).
    alignas(16) int32_t handle[4] = {blip, 0, 0, 0};
    inv_.call<void>(kRemoveBlip, &handle[0]);
    if (handle[0] != 0)
        log(LogLevel::Warn, "REMOVE_BLIP did not remove blip " + std::to_string(blip));
    blip = 0;
}

void ViseGame::block_controls()
{
    for (const int32_t group : {0, 2})
        for (const uint32_t action : kBlockedHashes.h)
            inv_.call<void>(kDisableControlAction, group, action, true);
}

} // namespace vimp
