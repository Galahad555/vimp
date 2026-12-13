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
    void drive_vehicle(EntityRef vehicle, Vec3f pos, Vec3f rot, Vec3f vel, bool teleport) override;
    std::optional<WorldState> read_world() override;
    void apply_world(const WorldState& w, bool set_clock, bool set_weather) override;
    std::optional<ScreenPoint> world_to_screen(Vec3f pos) override;
    void log(LogLevel level, const std::string& text) override;

private:
    vise::Host host_;
    vise::game::NativeInvoker inv_;
    LogSink sink_;
    uint64_t create_ped_hash_ = 0;
    uint64_t create_vehicle_hash_ = 0;
    bool resolved_ = false;
    std::map<uint64_t, bool> model_valid_cache_;
    // Log each failing native only once to keep the log readable.
    std::map<std::string, int> warned_;
    void warn_once(const std::string& key, const std::string& text);
};

} // namespace vimp
