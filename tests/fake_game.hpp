// A tiny simulated world implementing IGame, for tests. Peds walk toward their
// task target, vehicles integrate their velocity, created entities appear a few
// ticks after being requested (like the real async create).
#pragma once

#include "vimp/game.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <map>
#include <string>
#include <vector>

namespace vimp::test {

class FakeGame : public IGame {
public:
    struct Ent {
        bool vehicle = false;
        uint64_t model = 0;
        Vec3f pos;
        Vec3f rot;
        float heading = 0.f;
        Vec3f vel;
        // ped task
        bool has_target = false;
        Vec3f target;
        float blend = 0.f;
        uint64_t in_vehicle = 0;
        int seat = -2;
        bool remote_setup = false;
        bool scripted = false;        // made by a script (mission entity), not traffic
        uint64_t driver_model = 0;    // traffic: who drives it
        bool ragdoll = false;
        bool dead = false;
        std::vector<uint64_t> outfit;
        VehicleLook look;             // vehicles: paint / parts / dirt
        bool hittable = false;
        int hits_pending = 0;         // the local player hit it (test sets this)
        uint64_t entering = 0;        // car this ped is heading for
        int entering_seat = -3;
    };

    std::string tag;
    bool verbose = false;
    // The local player's hands (tests set these).
    uint32_t my_weapon = 0;
    uint8_t my_action = 0;
    Vec3f my_aim;
    bool my_shot = false;   // one shot, read once
    std::map<uint64_t, Ent> ents;
    uint64_t next_id = 100;
    uint64_t player_id = 0;
    std::vector<std::pair<int, std::pair<uint64_t, Ent>>> pending; // ticks left, (id, ent)
    WorldState world{12, 0, 0x1111, 0x1111, 0.f};
    int deletes = 0;
    std::vector<std::string> logs;

    explicit FakeGame(std::string t, Vec3f start) : tag(std::move(t))
    {
        Ent me;
        me.model = 0x1234;
        me.pos = start;
        player_id = add(me);
    }

    uint64_t add(const Ent& e)
    {
        const uint64_t id = next_id++;
        ents[id] = e;
        return id;
    }
    static EntityRef ref(uint64_t id) { return {id, 0xABCD}; }
    static uint64_t id_of(EntityRef e) { return e.lo; }
    Ent* get(EntityRef e)
    {
        auto it = ents.find(id_of(e));
        return it == ents.end() ? nullptr : &it->second;
    }
    Ent& me() { return ents[player_id]; }

    // Advances the simulation.
    void step(float dt)
    {
        for (auto it = pending.begin(); it != pending.end();) {
            if (--it->first <= 0) {
                ents[it->second.first] = it->second.second;
                it = pending.erase(it);
            } else {
                ++it;
            }
        }
        for (auto& [id, e] : ents) {
            if (e.vehicle) {
                e.pos = e.pos + e.vel * dt;
                continue;
            }
            if (e.in_vehicle) {
                auto v = ents.find(e.in_vehicle);
                if (v != ents.end())
                    e.pos = v->second.pos;
                continue;
            }
            if (id == player_id)
                continue; // the test drives the local player directly
            if (e.has_target) {
                const Vec3f d = e.target - e.pos;
                const float len = length(d);
                const float sp = e.blend >= 3.f ? 7.f : e.blend >= 2.f ? 5.f : 1.4f;
                if (len < 0.05f) {
                    e.vel = {};
                } else {
                    const float step_len = std::min(len, sp * dt);
                    e.vel = d * (sp / len);
                    e.pos = e.pos + d * (step_len / len);
                }
            } else {
                e.vel = {};
            }
        }
    }

    // IGame
    bool ready() override { return true; }
    LocalPlayer read_local() override
    {
        LocalPlayer lp;
        Ent& e = me();
        lp.valid = true;
        lp.ped = ref(player_id);
        lp.pos = e.pos;
        lp.heading = e.heading;
        lp.vel = e.vel;
        lp.model = e.model;
        lp.flags = static_cast<uint8_t>((e.ragdoll ? kPfRagdoll : 0) | (e.dead ? kPfDead : 0));
        lp.weapon = my_weapon;
        lp.action = my_action;
        lp.aim = my_aim;
        lp.shot = my_shot;
        my_shot = false;
        if (e.in_vehicle && ents.count(e.in_vehicle)) {
            lp.vehicle = ref(e.in_vehicle);
            lp.seat = e.seat;
            lp.vehicle_model = ents[e.in_vehicle].model;
            lp.vel = ents[e.in_vehicle].vel;
        }
        return lp;
    }
    bool entity_exists(EntityRef e) override { return get(e) != nullptr; }
    Vec3f entity_pos(EntityRef e) override
    {
        auto* p = get(e);
        return p ? p->pos : Vec3f{NAN, NAN, NAN};
    }
    void delete_entity(EntityRef& e, bool) override
    {
        ents.erase(id_of(e));
        e = {};
        ++deletes;
    }
    bool model_valid(uint64_t m) override { return m != 0; }
    void request_model(uint64_t) override {}
    bool model_loaded(uint64_t) override { return true; }
    void release_model(uint64_t) override {}
    int request_ped(uint64_t model, Vec3f pos, float heading) override
    {
        Ent e;
        e.model = model;
        e.pos = pos;
        e.heading = heading;
        e.scripted = true;
        pending.push_back({3, {next_id++, e}});
        return 1;
    }
    EntityRef find_new(bool vehicle, uint64_t model, Vec3f pos, float radius, const std::vector<EntityRef>& exclude)
    {
        for (auto& [id, e] : ents) {
            if (e.vehicle != vehicle || e.model != model || length(e.pos - pos) > radius)
                continue;
            bool excluded = false;
            for (auto& x : exclude)
                if (id_of(x) == id)
                    excluded = true;
            if (!excluded)
                return ref(id);
        }
        return {};
    }
    EntityRef find_new_ped(uint64_t model, Vec3f pos, float radius, const std::vector<EntityRef>& exclude) override
    {
        return find_new(false, model, pos, radius, exclude);
    }
    void setup_remote_ped(EntityRef ped) override
    {
        if (auto* e = get(ped))
            e->remote_setup = true;
    }
    void ped_go_to(EntityRef ped, Vec3f target, float blend, float) override
    {
        if (auto* e = get(ped)) {
            e->has_target = true;
            e->target = target;
            e->blend = blend;
        }
    }
    void ped_stand_still(EntityRef ped, float heading) override
    {
        if (auto* e = get(ped)) {
            e->has_target = false;
            e->heading = heading;
        }
    }
    void ped_teleport(EntityRef ped, Vec3f pos, float heading) override
    {
        if (auto* e = get(ped)) {
            e->pos = pos;
            e->heading = heading;
            e->has_target = false;
        }
    }
    EntityRef ped_vehicle(EntityRef ped) override
    {
        auto* e = get(ped);
        return e && e->in_vehicle && ents.count(e->in_vehicle) ? ref(e->in_vehicle) : EntityRef{};
    }
    void ped_put_in_vehicle(EntityRef ped, EntityRef veh, int seat) override
    {
        if (auto* e = get(ped)) {
            e->in_vehicle = id_of(veh);
            e->seat = seat;
        }
    }
    void ped_leave_vehicle_now(EntityRef ped) override
    {
        if (auto* e = get(ped)) {
            e->in_vehicle = 0;
            e->seat = -2;
        }
    }
    int request_vehicle(uint64_t model, Vec3f pos, float heading) override
    {
        Ent e;
        e.vehicle = true;
        e.model = model;
        e.pos = pos;
        e.rot = {0, 0, heading};
        e.scripted = true;
        pending.push_back({2, {next_id++, e}});
        return 1;
    }
    int suppressed_frames = 0;
    int ambient_clears = 0;
    std::vector<NearbyVehicle> nearby_vehicles(int max) override
    {
        std::vector<NearbyVehicle> out;
        for (auto& [id, e] : ents) {
            if (!e.vehicle || length(e.pos - me().pos) > 150.f || static_cast<int>(out.size()) >= max)
                continue;
            NearbyVehicle n;
            n.entity = ref(id);
            n.model = e.model;
            n.pos = e.pos;
            n.rot = e.rot;
            n.mission = e.scripted || e.remote_setup;
            n.driver_model = e.driver_model;
            n.driver_is_player = me().in_vehicle == id && me().seat == -1;
            out.push_back(n);
        }
        return out;
    }
    void suppress_ambient_vehicles() override { ++suppressed_frames; }
    int suppressed_ped_frames = 0;
    std::vector<NearbyPed> nearby_peds(int max) override
    {
        std::vector<NearbyPed> out;
        for (auto& [id, e] : ents) {
            if (e.vehicle || id == player_id || length(e.pos - me().pos) > 150.f || static_cast<int>(out.size()) >= max)
                continue;
            NearbyPed n;
            n.entity = ref(id);
            n.model = e.model;
            n.pos = e.pos;
            n.heading = e.heading;
            n.vel = e.vel;
            n.mission = e.scripted || e.remote_setup;
            n.in_vehicle = e.in_vehicle != 0;
            n.flags = static_cast<uint8_t>((e.ragdoll ? kPfRagdoll : 0) | (e.dead ? kPfDead : 0));
            n.health = e.dead ? 0 : 100;
            out.push_back(n);
        }
        return out;
    }
    void suppress_ambient_peds() override { ++suppressed_ped_frames; }
    void clear_ambient_peds() override
    {
        for (auto it = ents.begin(); it != ents.end();) {
            if (!it->second.vehicle && it->first != player_id && !it->second.scripted && !it->second.remote_setup)
                it = ents.erase(it);
            else
                ++it;
        }
    }
    void ped_ragdoll(EntityRef p, int) override
    {
        if (auto* e = get(p))
            e->ragdoll = true;
    }
    void ped_kill(EntityRef p) override
    {
        if (auto* e = get(p))
            e->dead = true;
    }

    int look_applies = 0;
    std::optional<VehicleLook> read_vehicle_look(EntityRef v) override
    {
        auto* e = get(v);
        if (!e || !e->vehicle)
            return std::nullopt;
        return e->look;
    }
    int apply_vehicle_look(EntityRef v, const VehicleLook& look) override
    {
        auto* e = get(v);
        if (!e)
            return 0;
        ++look_applies;
        int diff = 0;
        for (auto i : look.items)
            if (std::find(e->look.items.begin(), e->look.items.end(), i) == e->look.items.end())
                ++diff;
        for (auto i : e->look.items)
            if (std::find(look.items.begin(), look.items.end(), i) == look.items.end())
                ++diff;
        e->look = look;
        return diff;
    }
    EntityRef vehicle_ped_is_entering(EntityRef p) override
    {
        auto* e = get(p);
        return e && e->entering ? ref(e->entering) : EntityRef{};
    }
    int seat_ped_is_entering(EntityRef p) override
    {
        auto* e = get(p);
        return e && e->entering ? e->entering_seat : -3;
    }
    std::vector<std::pair<uint64_t, int>> enter_orders; // (car, seat)
    void ped_enter_vehicle(EntityRef p, EntityRef v, int seat) override
    {
        enter_orders.push_back({id_of(v), seat});
        if (auto* e = get(p)) {
            e->entering = id_of(v);
            e->entering_seat = seat;
        }
    }
    void make_hittable(EntityRef p) override
    {
        if (auto* e = get(p))
            e->hittable = true;
    }
    int hit_by_local_player(EntityRef p) override
    {
        auto* e = get(p);
        if (!e || !e->hittable || e->hits_pending <= 0)
            return 0;
        --e->hits_pending;
        return 10;
    }
    std::map<uint64_t, uint32_t> held;          // ped -> weapon
    std::vector<std::pair<uint64_t, Vec3f>> shots_shown;
    std::map<uint64_t, uint64_t> fighting;      // ped -> target
    int ped_hold_weapon(EntityRef p, uint32_t w) override
    {
        held[id_of(p)] = w;
        return 1;
    }
    void ped_show_shot(EntityRef p, Vec3f target, uint32_t) override { shots_shown.push_back({id_of(p), target}); }
    void ped_fight(EntityRef p, EntityRef target, bool on) override
    {
        if (on)
            fighting[id_of(p)] = id_of(target);
        else
            fighting.erase(id_of(p));
    }
    // pose copy
    std::optional<Pose> my_pose;                  // tests set this
    std::map<uint64_t, Pose> copy_poses;          // ped -> pose being drawn
    bool pose_supported() override { return true; }
    std::optional<Pose> read_local_pose() override { return my_pose; }
    void set_copy_pose(EntityRef p, const Pose* pose) override
    {
        if (pose)
            copy_poses[id_of(p)] = *pose;
        else
            copy_poses.erase(id_of(p));
    }
    struct TakenHit {
        int damage;
        uint64_t attacker;
        bool knock_down;
    };
    std::vector<TakenHit> hits_taken;
    void take_hit(int damage, EntityRef attacker, bool knock_down) override
    {
        hits_taken.push_back({damage, id_of(attacker), knock_down});
    }
    void clear_ambient_vehicles() override
    {
        ++ambient_clears;
        for (auto it = ents.begin(); it != ents.end();) {
            if (it->second.vehicle && !it->second.scripted && !it->second.remote_setup && me().in_vehicle != it->first)
                it = ents.erase(it);
            else
                ++it;
        }
    }
    EntityRef find_new_vehicle(uint64_t model, Vec3f pos, float radius, const std::vector<EntityRef>& exclude) override
    {
        return find_new(true, model, pos, radius, exclude);
    }
    void setup_remote_vehicle(EntityRef v) override
    {
        if (auto* e = get(v))
            e->remote_setup = true;
    }
    VehicleRead read_vehicle(EntityRef v) override
    {
        VehicleRead r;
        if (auto* e = get(v)) {
            r.ok = true;
            r.pos = e->pos;
            r.rot = e->rot;
            r.vel = e->vel;
            r.engine_on = true;
        }
        return r;
    }
    void drive_vehicle(EntityRef v, Vec3f pos, Vec3f rot, Vec3f vel, bool teleport) override
    {
        if (auto* e = get(v)) {
            if (teleport)
                e->pos = pos;
            e->rot = rot;
            e->vel = vel;
        }
    }
    std::optional<WorldState> read_world() override { return world; }
    void apply_world(const WorldState& w, bool clock, bool weather) override
    {
        if (clock) {
            world.hour = w.hour;
            world.minute = w.minute;
        }
        if (weather) {
            world.weather_prev = w.weather_prev;
            world.weather_next = w.weather_next;
        }
    }
    std::optional<ScreenPoint> world_to_screen(Vec3f) override { return ScreenPoint{0.5f, 0.5f}; }
    std::optional<float> ground_z(Vec3f probe) override
    {
        if (probe.z < ground)
            return std::nullopt;
        return ground;
    }
    float ground = -1000.f;   // flat ground height; far below by default (no fix)
    int32_t blip_create(Vec3f pos) override
    {
        const int32_t id = next_blip++;
        blips[id] = pos;
        return id;
    }
    void blip_move(int32_t blip, Vec3f pos) override
    {
        if (blips.count(blip))
            blips[blip] = pos;
    }
    void blip_remove(int32_t& blip) override
    {
        blips.erase(blip);
        blip = 0;
    }
    void block_controls() override { ++blocked_frames; }

    // Outfits: a job takes three polls to "stream in"; items with a zero hash are refused.
    bool outfit_supported() override { return true; }
    std::optional<std::vector<uint64_t>> read_outfit(EntityRef ped) override
    {
        auto it = ents.find(id_of(ped));
        if (it == ents.end())
            return std::nullopt;
        return it->second.outfit;
    }
    int32_t outfit_begin(const std::vector<uint64_t>& items, int& refused) override
    {
        refused = 0;
        std::vector<uint64_t> ok;
        for (auto i : items)
            if (static_cast<uint32_t>(i) != 0)
                ok.push_back(i);
            else
                ++refused;
        const int32_t id = next_job++;
        jobs[id] = {ok, 0};
        return id;
    }
    int outfit_poll(int32_t job, EntityRef ped) override
    {
        auto it = jobs.find(job);
        if (it == jobs.end())
            return -1;
        if (++it->second.second < 3)
            return 0;
        auto e = ents.find(id_of(ped));
        if (e == ents.end())
            return -1;
        e->second.outfit = it->second.first;
        return 1;
    }
    void outfit_end(int32_t job) override { jobs.erase(job); }

    std::optional<std::string> body;   // nullopt = no Modmee
    std::map<uint64_t, std::string> model_bodies;
    std::optional<std::string> read_body() override { return body; }
    bool set_model_body(uint64_t model, const std::string& text) override
    {
        model_bodies[model] = text;
        return true;
    }
    void clear_model_body(uint64_t model) override { model_bodies.erase(model); }
    std::map<int32_t, std::pair<std::vector<uint64_t>, int>> jobs;
    int32_t next_job = 1;
    std::map<int32_t, Vec3f> blips;
    int32_t next_blip = 1;
    int blocked_frames = 0;
    void log(LogLevel, const std::string& text) override
    {
        logs.push_back(text);
        if (verbose)
            std::printf("  [%s] %s\n", tag.c_str(), text.c_str());
    }

    // Helpers for tests
    std::vector<uint64_t> peds_with_model(uint64_t model)
    {
        std::vector<uint64_t> out;
        for (auto& [id, e] : ents)
            if (!e.vehicle && e.model == model && id != player_id)
                out.push_back(id);
        return out;
    }
    std::vector<uint64_t> vehicles_with_model(uint64_t model)
    {
        std::vector<uint64_t> out;
        for (auto& [id, e] : ents)
            if (e.vehicle && e.model == model)
                out.push_back(id);
        return out;
    }
};

} // namespace vimp::test
