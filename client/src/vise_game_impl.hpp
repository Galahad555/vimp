// IGame implemented with VISE natives (GTA VI 1.0.2.1 conventions: 16-byte entity
// references, radians, 64-bit model keys). Only natives that VISE documents as
// verified are used; the ped / vehicle creation goes through VISE's own
// VISE::_CREATE_PED and VISE::_CREATE_VEHICLE.
#pragma once

#include "vimp/game.hpp"

#include <vise.hpp>
#include <vise_game.hpp>

#include <functional>
#include <map>
#include <string>

namespace vimp {

class ViseGame : public IGame {
public:
    using LogSink = std::function<void(LogLevel, const std::string&)>;

    ViseGame(vise::Host host, LogSink sink);

    // Diagnostics for the log / overlay.
    bool can_create_peds() const { return create_ped_hash_ != 0; }
    bool can_create_vehicles() const { return create_vehicle_hash_ != 0; }
    void resolve_custom_natives();

    bool ready() override;
    LocalPlayer read_local() override;
    bool entity_exists(EntityRef e) override;
    Vec3f entity_pos(EntityRef e) override;
    void delete_entity(EntityRef& e, bool is_vehicle) override;
    bool model_valid(uint64_t model) override;
    void request_model(uint64_t model) override;
    bool model_loaded(uint64_t model) override;
    void release_model(uint64_t model) override;
    int request_ped(uint64_t model, Vec3f pos, float heading) override;
    EntityRef find_new_ped(uint64_t model, Vec3f pos, float radius, const std::vector<EntityRef>& exclude) override;
    void setup_remote_ped(EntityRef ped) override;
    void ped_go_to(EntityRef ped, Vec3f target, float move_blend, float final_heading) override;
    void ped_stand_still(EntityRef ped, float heading) override;
    void ped_teleport(EntityRef ped, Vec3f pos, float heading) override;
    EntityRef ped_vehicle(EntityRef ped) override;
    void ped_put_in_vehicle(EntityRef ped, EntityRef vehicle, int seat) override;
    void ped_leave_vehicle_now(EntityRef ped) override;
    int request_vehicle(uint64_t model, Vec3f pos, float heading) override;
    EntityRef find_new_vehicle(uint64_t model, Vec3f pos, float radius,
                               const std::vector<EntityRef>& exclude) override;
    void setup_remote_vehicle(EntityRef vehicle) override;
    VehicleRead read_vehicle(EntityRef vehicle) override;
    std::vector<NearbyVehicle> nearby_vehicles(int max) override;
    void suppress_ambient_vehicles() override;
    void clear_ambient_vehicles() override;
    std::vector<NearbyPed> nearby_peds(int max) override;
    void suppress_ambient_peds() override;
    void clear_ambient_peds() override;
    void ped_ragdoll(EntityRef ped, int ms) override;
    void ped_kill(EntityRef ped) override;
    std::optional<VehicleLook> read_vehicle_look(EntityRef vehicle) override;
    int apply_vehicle_look(EntityRef vehicle, const VehicleLook& look) override;
    EntityRef vehicle_ped_is_entering(EntityRef ped) override;
    int seat_ped_is_entering(EntityRef ped) override;
    void ped_enter_vehicle(EntityRef ped, EntityRef vehicle, int seat) override;
    void make_hittable(EntityRef ped) override;
    int ped_hold_weapon(EntityRef ped, uint32_t weapon) override;
    void ped_show_shot(EntityRef ped, Vec3f target, uint32_t weapon) override;
    void ped_fight(EntityRef ped, EntityRef target, bool on) override;
    // Logs the bytes the animation copy will hook (read only).
    void log_pose_probe();
    bool pose_supported() override;
    std::optional<Pose> read_local_pose() override;
    void set_copy_pose(EntityRef ped, const Pose* pose) override;
    void shutdown_pose();
    void read_hands(vise::NativeHandle ped, LocalPlayer& lp);
    int hit_by_local_player(EntityRef ped) override;
    void take_hit(int damage, EntityRef attacker, bool knock_down) override;
    void drive_vehicle(EntityRef vehicle, Vec3f pos, Vec3f rot, Vec3f vel, bool teleport) override;
    std::optional<WorldState> read_world() override;
    void apply_world(const WorldState& w, bool set_clock, bool set_weather) override;
    std::optional<ScreenPoint> world_to_screen(Vec3f pos) override;
    std::optional<float> ground_z(Vec3f probe) override;
    int32_t blip_create(Vec3f pos) override;
    void blip_move(int32_t blip, Vec3f pos) override;
    void blip_remove(int32_t& blip) override;
    void block_controls() override;
    bool outfit_supported() override { return outfit_item_hash_ != 0 && outfit_load_hash_ != 0; }
    std::optional<std::vector<uint64_t>> read_outfit(EntityRef ped) override;
    int32_t outfit_begin(const std::vector<uint64_t>& items, int& refused) override;
    int outfit_poll(int32_t job, EntityRef ped) override;
    void outfit_end(int32_t job) override;
    std::optional<std::string> read_body() override;
    bool set_model_body(uint64_t model, const std::string& text) override;
    void clear_model_body(uint64_t model) override;
    // Blip look (from vimp.ini, so it can be tuned without a new build).
    void set_blip_look(uint32_t style, uint32_t colour, float scale)
    {
        blip_style_ = style;
        blip_colour_ = colour;
        blip_scale_ = scale;
    }
    void log(LogLevel level, const std::string& text) override;

private:
    vise::Host host_;
    vise::game::NativeInvoker inv_;
    LogSink sink_;
    uint64_t create_ped_hash_ = 0;
    uint64_t give_weapon_item_hash_ = 0;
    // pose copy
    struct CopySkel {
        void* skel = nullptr;
        uint32_t rig = 0;
        double checked_ms = -1e9;
        bool warned = false;
    };
    std::map<uint64_t, CopySkel> copy_skels_;
    void* local_skel_ = nullptr;
    uint32_t local_rig_ = 0;
    double local_checked_ms_ = -1e9;
    double pose_stats_ms_ = 0;
    std::map<std::pair<uint64_t, uint32_t>, int> weapon_gives_; // (ped, weapon) -> tries
    std::map<uint64_t, bool> no_damage_peds_;
    uint64_t create_vehicle_hash_ = 0;
    uint64_t outfit_item_hash_ = 0;    // VISE::_GET_OUTFIT_COLLECTION_ITEM
    uint64_t outfit_load_hash_ = 0;    // VISE::_LOAD_OUTFIT_COLLECTION
    struct DressJob {
        uint32_t collection = 0;
        bool have_request = false;
        vise::NativeHandle request{};
    };
    std::map<int32_t, DressJob> dress_jobs_;
    int32_t next_dress_job_ = 1;
    bool resolved_ = false;
    uint32_t blip_style_ = 0x1857A152u;   // blip_style_objective (draws on 1.0.2.1)
    uint32_t blip_colour_ = 0x20D8288Eu;  // joaat("COLOR_BLUE")
    float blip_scale_ = 0.9f;
    std::map<uint64_t, bool> model_valid_cache_;
    // Log each failing native only once to keep the log readable.
    std::map<std::string, int> warned_;
    void warn_once(const std::string& key, const std::string& text);
};

} // namespace vimp
