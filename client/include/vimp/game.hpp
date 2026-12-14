// What the multiplayer session needs from the game. The real implementation calls
// VISE natives (vise_game_impl.cpp); tests use a fake world (tests/fake_game.hpp).
//
// Every method is called from the game's script thread (the VISE tick), never
// from the network thread.
#pragma once

#include "vimp/proto.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace vimp {

// A game entity reference (16 bytes in GTA VI; all zero = none).
struct EntityRef {
    uint64_t lo = 0;
    uint64_t hi = 0;
    bool valid() const { return lo != 0 || hi != 0; }
    bool operator==(const EntityRef&) const = default;
};

struct LocalPlayer {
    bool valid = false;
    EntityRef ped;
    Vec3f pos;
    float heading = 0.f;          // radians
    Vec3f vel;
    uint8_t flags = 0;            // PlayerFlags
    uint64_t model = 0;
    uint8_t health = 100;

    EntityRef vehicle;            // invalid when on foot
    int seat = -2;                // -1 driver, 0.. passenger, -2 none
    uint64_t vehicle_model = 0;

    // Hands.
    uint32_t weapon = 0;          // weapon held (game hash; 0 = unknown)
    uint8_t action = 0;           // ActionFlags: aiming, shooting, armed (melee is set by the session)
    Vec3f aim;                    // the point aimed / shot at
    bool shot = false;            // fired this frame
};

struct VehicleRead {
    bool ok = false;
    Vec3f pos;
    Vec3f rot;                    // radians
    Vec3f vel;
    uint8_t health = 100;
    bool engine_on = false;
};

struct ScreenPoint {
    float x = 0.f;                // 0..1 of the screen width
    float y = 0.f;                // 0..1 of the screen height
};

enum class LogLevel { Debug, Info, Warn, Error };

// A vehicle of the local world near the player.
struct NearbyVehicle {
    EntityRef entity;
    uint64_t model = 0;
    Vec3f pos;
    Vec3f rot;
    bool mission = false;        // created by a script (ours or the game's), not traffic
    uint64_t driver_model = 0;   // 0 = nobody at the wheel
    bool driver_is_player = false;
};

// A person of the local world near the player.
struct NearbyPed {
    EntityRef entity;
    uint64_t model = 0;
    Vec3f pos;
    float heading = 0.f;
    Vec3f vel;
    bool mission = false;     // made by a script (ours or the game's)
    bool is_player = false;
    bool human = true;        // not an animal
    bool in_vehicle = false;
    uint8_t flags = 0;        // PlayerFlags: ragdoll, dead
    uint8_t health = 100;     // 0..100
};

class IGame {
public:
    virtual ~IGame() = default;

    // False while loading screens, menus without a player, etc.
    virtual bool ready() = 0;
    virtual LocalPlayer read_local() = 0;

    virtual bool entity_exists(EntityRef e) = 0;
    virtual Vec3f entity_pos(EntityRef e) = 0;
    // Claims the entity for our script and deletes it; e is cleared.
    virtual void delete_entity(EntityRef& e, bool is_vehicle) = 0;

    // Models (64-bit keys).
    virtual bool model_valid(uint64_t model) = 0;
    virtual void request_model(uint64_t model) = 0;
    virtual bool model_loaded(uint64_t model) = 0;
    virtual void release_model(uint64_t model) = 0;

    // Peds. request_ped: 1 accepted, 0 busy (retry next tick), -1 refused / unsupported.
    // The ped appears some ticks later; find_new_ped finds it near pos.
    virtual int request_ped(uint64_t model, Vec3f pos, float heading) = 0;
    virtual EntityRef find_new_ped(uint64_t model, Vec3f pos, float radius,
                                   const std::vector<EntityRef>& exclude) = 0;
    // Visible, kept by our script, invincible, ignores the world (no fleeing / fighting).
    virtual void setup_remote_ped(EntityRef ped) = 0;
    // Walk (blend 1), run (2) or sprint (3) straight to target.
    virtual void ped_go_to(EntityRef ped, Vec3f target, float move_blend, float final_heading) = 0;
    virtual void ped_stand_still(EntityRef ped, float heading) = 0;
    virtual void ped_teleport(EntityRef ped, Vec3f pos, float heading) = 0;
    virtual EntityRef ped_vehicle(EntityRef ped) = 0;
    virtual void ped_put_in_vehicle(EntityRef ped, EntityRef vehicle, int seat) = 0;
    virtual void ped_leave_vehicle_now(EntityRef ped) = 0;

    // Vehicles. Same request / find scheme as peds.
    virtual int request_vehicle(uint64_t model, Vec3f pos, float heading) = 0;
    virtual EntityRef find_new_vehicle(uint64_t model, Vec3f pos, float radius,
                                       const std::vector<EntityRef>& exclude) = 0;
    virtual void setup_remote_vehicle(EntityRef vehicle) = 0;
    virtual VehicleRead read_vehicle(EntityRef vehicle) = 0;
    // Moves a vehicle we do not own: velocity every frame, position only when teleport.
    virtual void drive_vehicle(EntityRef vehicle, Vec3f pos, Vec3f rot, Vec3f vel, bool teleport) = 0;

    // Traffic and parked cars around the local player (at most max).
    virtual std::vector<NearbyVehicle> nearby_vehicles(int max) = 0;
    // This frame the game makes no new traffic or parked cars (call every tick).
    virtual void suppress_ambient_vehicles() = 0;
    // Removes the traffic the game made so far (not mission / script cars).
    virtual void clear_ambient_vehicles() = 0;

    // People around the local player (at most max), and the same switches as
    // for traffic.
    virtual std::vector<NearbyPed> nearby_peds(int max) = 0;
    virtual void suppress_ambient_peds() = 0;
    virtual void clear_ambient_peds() = 0;
    // Copies of shared people: knocked down for a while, or dead.
    virtual void ped_ragdoll(EntityRef ped, int ms) = 0;
    virtual void ped_kill(EntityRef ped) = 0;

    // A car's look: its mod items (paint, livery, wheels, parts...) and dirt.
    // apply returns how many items still differed before this round (0 = same).
    struct VehicleLook {
        float dirt = 0.f;
        std::vector<uint32_t> items;
    };
    virtual std::optional<VehicleLook> read_vehicle_look(EntityRef vehicle) = 0;
    virtual int apply_vehicle_look(EntityRef vehicle, const VehicleLook& look) = 0;

    // Getting in: which car and seat the ped is heading for (invalid / -3 when
    // none), and the order to get in a given seat (-1 driver, 0.. passengers).
    virtual EntityRef vehicle_ped_is_entering(EntityRef ped) = 0;
    virtual int seat_ped_is_entering(EntityRef ped) = 0;
    virtual void ped_enter_vehicle(EntityRef ped, EntityRef vehicle, int seat) = 0;

    // Fights. A player's copy that can be hit (it keeps its health), whether
    // the local player hit it since the last call (0 = no; else a damage
    // guess), and a hit taken by the local player from another player's copy.
    virtual void make_hittable(EntityRef ped) = 0;
    // Another player's copy: hold a weapon (1 = holding it, 0 = on its way,
    // -1 = this game won't give it), show one shot toward target (a bullet
    // that hurts nobody), and fight target with fists (no damage: the real
    // damage comes from the other PC) or stop fighting.
    virtual int ped_hold_weapon(EntityRef ped, uint32_t weapon) = 0;
    virtual void ped_show_shot(EntityRef ped, Vec3f target, uint32_t weapon) = 0;
    virtual void ped_fight(EntityRef ped, EntityRef target, bool on) = 0;

    // Body pose copy (bones). pose_supported: the hook into the game's
    // animation is in. read_local_pose: the local player's latest pose (bones
    // the animation set; none yet = nullopt). set_copy_pose: from now on draw
    // that ped with this pose (nullptr = its own animation again). Call
    // set_copy_pose each tick for every copy that should follow a pose.
    struct Pose {
        uint32_t rig = 0;
        std::vector<PoseBone> bones;
    };
    virtual bool pose_supported() = 0;
    virtual std::optional<Pose> read_local_pose() = 0;
    virtual void set_copy_pose(EntityRef ped, const Pose* pose) = 0;
    virtual int hit_by_local_player(EntityRef ped) = 0;
    virtual void take_hit(int damage, EntityRef attacker, bool knock_down) = 0;

    // World.
    virtual std::optional<WorldState> read_world() = 0;
    virtual void apply_world(const WorldState& w, bool set_clock, bool set_weather) = 0;
    virtual std::optional<ScreenPoint> world_to_screen(Vec3f pos) = 0;

    // Height of the ground under probe (looking down from probe.z); nullopt when none.
    virtual std::optional<float> ground_z(Vec3f probe) = 0;

    // Map / minimap markers (blip handles are 4-byte ints; 0 = none).
    virtual int32_t blip_create(Vec3f pos) = 0;
    virtual void blip_move(int32_t blip, Vec3f pos) = 0;
    virtual void blip_remove(int32_t& blip) = 0;

    // Outfits ("the look": clothes, hair, head, body...). Items are
    // (variant << 32 | item hash). read_outfit gives nullopt when it cannot read.
    virtual bool outfit_supported() = 0;
    virtual std::optional<std::vector<uint64_t>> read_outfit(EntityRef ped) = 0;
    // Starts dressing: returns a job id (>= 0) or -1. refused = items the game did not take.
    virtual int32_t outfit_begin(const std::vector<uint64_t>& items, int& refused) = 0;
    // 1 = the ped wears it now, 0 = still loading, -1 = failed.
    virtual int outfit_poll(int32_t job, EntityRef ped) = 0;
    virtual void outfit_end(int32_t job) = 0;

    // Body made in Modmee (needs the vimp build of Modmee). read_body: nullopt when
    // Modmee is not there. set_model_body puts a body on every ped of a model for
    // ~15 s (call again to keep it); clear takes it off.
    virtual std::optional<std::string> read_body() = 0;
    virtual bool set_model_body(uint64_t model, const std::string& text) = 0;
    virtual void clear_model_body(uint64_t model) = 0;

    // Keeps the player from acting this frame (call every tick while our UI takes the keys).
    virtual void block_controls() = 0;

    virtual void log(LogLevel level, const std::string& text) = 0;
};

} // namespace vimp
