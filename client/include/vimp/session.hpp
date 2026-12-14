// Client-side multiplayer session: talks to the server through NetClient and keeps
// the game world in sync through IGame. Game-independent so it runs in tests.
#pragma once

#include "vimp/game.hpp"
#include "vimp/interp.hpp"
#include "vimp/net.hpp"
#include "vimp/proto.hpp"

#include <deque>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace vimp {

#ifndef VIMP_SESSION_VERSION
#define VIMP_SESSION_VERSION "0.2.0"
#endif

struct SessionConfig {
    std::string name = "Jugador";
    // Placeholder ped for remote players (Navy Pilot: rare in the streets, so the
    // spawn search does not grab an ambient ped by mistake).
    uint64_t remote_ped_model = 0x6CDD53B4F85A54FCULL;
    std::vector<uint64_t> fallback_ped_models = {0xA5624D7F943BF2D0ULL /* park ranger */,
                                                 0x903978ED51A7B94AULL /* EMT */};
    float stream_in_m = 300.f;      // create remote entities closer than this
    float stream_out_m = 350.f;     // delete them farther than this
    double interp_delay_ms = 100.0;
    double send_interval_ms = 50.0; // 20 Hz
    bool sync_world = true;
    bool join_near_host = true;     // when joining, appear next to the host
    bool map_blips = true;          // other players as dots on the map / minimap
    bool sync_outfits = true;       // send my look and dress the others' copies in theirs
    bool use_player_model = false;  // build each copy from that player's own model (experimental)
    bool sync_bodies = true;        // Modmee bodies (size, skin, sliders)
    // Shared world: near another player, the one who was there first is in
    // charge of the area. They share their traffic and parked cars; the others
    // hide their own and show those.
    bool share_world = true;
    float world_follow_enter_m = 80.f;   // closer than this to the player in charge: follow
    float world_follow_leave_m = 140.f;  // further than this: back to your own world
    float world_share_m = 150.f;         // cars this close to the player in charge are shared
    int max_world_vehicles = 32;
    int max_world_peds = 32;
    // One model per player for the copies, so a body put on "every ped of a model"
    // (Modmee) lands on one player's copy only. Rare adult models. The first
    // player you see gets the first one (the one tested most), and a model the
    // game won't dress is dropped for the next.
    std::vector<uint64_t> copy_models = {0xBE4BEFBBA7BE8A4DULL /* coast guard */, 0x6CDD53B4F85A54FCULL /* navy pilot */,
                                         0x49CBEA11ECC603FCULL /* firefighter */, 0x903978ED51A7B94AULL /* EMT */,
                                         0xA5624D7F943BF2D0ULL /* park ranger */, 0xE30935864A8FDB5AULL /* armored SWAT */};
    std::string mod_version = VIMP_SESSION_VERSION;
};

struct ChatLine {
    std::string from;   // empty = server
    std::string text;
    double time_ms = 0;
};

struct PlayerInfo {
    uint16_t id = 0;
    std::string name;
    uint16_t ping_ms = 0;
    bool spawned = false;
    float distance = -1.f;
    bool in_vehicle = false;
};

struct NameTag {
    ScreenPoint at;
    std::string name;
    float distance = 0.f;
};

enum class SessionState { Offline, Connecting, Online, Reconnecting };

class Session {
public:
    explicit Session(SessionConfig cfg);
    ~Session();

    void connect(const std::string& host, uint16_t port);
    void disconnect(IGame* game, const std::string& why = "desconectado");
    // Call every game tick from the script thread.
    void tick(IGame& game, double now_ms);
    void send_chat(const std::string& text);

    SessionState state() const { return state_; }
    std::string status_text() const;
    // Time spent in each part of the last ~10 s of ticks, for the log
    // ("perf: ..."); resets on read.
    std::string take_perf_report();
    const std::string& last_error() const { return last_error_; }
    uint16_t my_id() const { return my_id_; }
    const std::string& server_name() const { return server_name_; }
    std::string server_address() const { return host_ + ":" + std::to_string(port_); }
    uint32_t rtt_ms() const { return net_ ? net_->rtt_ms() : 0; }
    std::vector<PlayerInfo> players() const;
    const std::deque<ChatLine>& chat() const { return chat_; }
    const std::vector<NameTag>& name_tags() const { return name_tags_; }
    std::size_t networked_vehicle_count() const { return vehicles_.size(); }
    SessionConfig& config() { return cfg_; }

    // For tests and diagnostics.
    struct RemoteDebug {
        bool spawned;
        EntityRef ped;
        Vec3f target;
    };
    std::optional<RemoteDebug> remote_debug(uint16_t id) const;
    std::optional<EntityRef> vehicle_entity(uint16_t net_id) const;
    std::optional<uint16_t> vehicle_owner(uint16_t net_id) const;

private:
    struct Remote {
        uint16_t id = 0;
        std::string name;
        uint16_t ping_ms = 0;
        InterpBuffer<PlayerState> buf;
        EntityRef ped;
        // spawn state
        enum class Spawn { None, WaitModel, Requested, Ready } spawn = Spawn::None;
        uint64_t model = 0;
        double spawn_started_ms = 0;
        double spawn_requested_ms = 0;
        Vec3f spawn_pos;
        int spawn_failures = 0;
        int player_model_failures = 0;
        double retry_after_ms = 0;
        // movement state
        Vec3f last_target;
        double last_task_ms = -1e9;
        float last_blend = -1.f;
        bool standing = false;
        double last_seat_try_ms = -1e9;
        float distance = -1.f;
        // body (Modmee)
        std::string body;
        uint64_t body_model = 0;      // model it was put on
        double body_next_ms = 0;
        // look
        std::vector<uint64_t> outfit;
        uint16_t outfit_rev = 0;
        bool has_outfit = false;
        uint16_t dressed_rev = 0;
        bool dressed = false;
        int32_t dress_job = -1;
        double dress_started_ms = 0;
        double dress_retry_ms = 0;
        int dress_failures = 0;
        // which of cfg.copy_models this copy uses (-1 = none yet), and the ones
        // the game would not dress
        int copy_slot = -1;
        uint32_t copy_bad = 0;
        // ground fix: what to add to the reported height so the copy stands on our ground
        float ground_dz = 0.f;
        double ground_next_ms = 0;
        // map marker
        int32_t blip = 0;
        double blip_retry_ms = 0;
        double blip_next_move_ms = 0;
        Vec3f blip_pos;
        // fights
        bool hittable = false;        // the copy records our hits (make_hittable done)
        double last_hit_sent_ms = -1e9;
        int hit_combo = 0;            // our hits in a row (every 3rd knocks down)
        bool was_ragdoll = false;     // their kPfRagdoll last tick
        // hands
        uint32_t weapon_held = 0;
        bool weapon_known = false;
        double weapon_retry_ms = 0;
        uint8_t shots_seen = 0;
        bool shots_init = false;
        bool fighting = false;
        double fight_until_ms = 0;
        double last_face_ms = 0;
        // body pose (bones) from their PC: the two latest, by arrival time
        std::optional<IGame::Pose> pose_prev, pose_last;
        double pose_prev_ms = 0, pose_last_ms = 0;
        bool pose_on = false;           // our copy is drawn with their pose
    };
    struct NetVehicle {
        uint16_t net_id = 0;
        uint16_t owner = 0;
        uint64_t model = 0;
        Vec3f pos;
        Vec3f rot;
        EntityRef entity;
        bool local_origin = false;   // this car came from our own world (we claimed it)
        uint8_t kind = kVehPlayer;
        uint64_t driver_model = 0;   // world cars: who drives it in the owner's world
        bool used_by_player = false; // someone drove it: it stays shared like a player's car
        bool moving = false;
        // world cars of others: the person at the wheel of our copy
        EntityRef driver;
        enum class DriverSpawn { None, Requested, Ready, Failed } driver_spawn = DriverSpawn::None;
        double driver_requested_ms = 0;
        InterpBuffer<VehicleState> buf;
        enum class Spawn { None, WaitModel, Requested, Ready } spawn = Spawn::None;
        double spawn_started_ms = 0;
        double spawn_requested_ms = 0;
        int spawn_failures = 0;
        double retry_after_ms = 0;
        int created_count = 0;       // copies we asked the game for (in the last minute)
        double first_created_ms = 0;
        double last_state_sent_ms = -1e9;
        double last_claim_ms = -1e9;
        Vec3f prev_rot;
        double prev_rot_ms = 0;
        // look (paint, parts, dirt): the owner's latest, put on our copy in a
        // few rounds; for our own cars, what we sent last
        std::optional<IGame::VehicleLook> look;
        EntityRef look_entity;       // the copy the look was put on
        int look_rounds = 0;
        double look_next_ms = 0;
        double look_sent_ms = -1e9;
        std::optional<IGame::VehicleLook> look_sent;
    };

    void handle_events(IGame& game, double now);
    void on_message(IGame& game, const Message& msg, double now);
    void send_local_state(IGame& game, const LocalPlayer& me, double now);
    void manage_local_vehicle(IGame& game, const LocalPlayer& me, double now);
    void update_remotes(IGame& game, const LocalPlayer& me, double now);
    void update_goto(IGame& game, const LocalPlayer& me, double now);
    void update_remote_spawn(IGame& game, Remote& r, const PlayerState& s, double now);
    void update_remote_motion(IGame& game, Remote& r, const PlayerState& s, double now);
    void update_vehicles(IGame& game, const LocalPlayer& me, double now);
    void update_vehicle_spawn(IGame& game, NetVehicle& v, double now);
    void despawn_remote(IGame& game, Remote& r);
    void update_blip(IGame& game, Remote& r, Vec3f pos, double now);
    void update_dress(IGame& game, Remote& r, double now);
    float ground_fix(IGame& game, Remote& r, const PlayerState& s, double now);
    void stop_dress(IGame& game, Remote& r);
    void send_local_outfit(IGame& game, const LocalPlayer& me, double now);
    void send_local_body(IGame& game, double now);
    void update_body(IGame& game, Remote& r, double now);
    void clear_body(IGame& game, Remote& r);
    uint64_t copy_model_for(IGame& game, Remote& r);
    void remove_blip(IGame& game, Remote& r);
    void despawn_vehicle(IGame& game, NetVehicle& v);
    void clear_world(IGame* game);
    void sync_world(IGame& game, double now);
    void build_name_tags(IGame& game, const LocalPlayer& me);
    std::vector<EntityRef> known_entities(const LocalPlayer& me) const;
    uint64_t pick_ped_model(IGame& game);
    NetVehicle* vehicle_by_entity(EntityRef e);
    void add_chat(const std::string& from, const std::string& text, double now);
    void log(IGame& game, LogLevel lvl, const std::string& s);

    SessionConfig cfg_;
    std::unique_ptr<NetClient> net_;
    SessionState state_ = SessionState::Offline;
    std::string host_;
    uint16_t port_ = 0;
    std::string last_error_;
    std::string server_name_;
    uint16_t my_id_ = kNoPlayer;
    // "go next to this player": kNoPlayer = nothing; goto_host_ = the host
    // (the player who was there first), resolved once their position arrives
    uint16_t goto_id_ = kNoPlayer;
    bool goto_host_ = false;
    double goto_until_ms_ = 0;
    int reconnect_attempts_ = 0;
    double reconnect_at_ms_ = 0;

    std::map<uint16_t, Remote> remotes_;
    std::map<uint16_t, NetVehicle> vehicles_;
    struct PendingClaim {
        EntityRef entity;
        uint64_t model = 0;
        double sent_ms = 0;
        bool world = false;
    };
    std::map<uint32_t, PendingClaim> pending_claims_;
    // shared world
    bool world_follower_ = false;
    double world_next_scan_ms_ = 0;
    double world_next_cull_ms_ = 0;
    void update_world_share(IGame& game, const LocalPlayer& me, double now);
    void unshare_world_vehicles(const LocalPlayer& me, bool all);
    void update_world_driver(IGame& game, NetVehicle& v, double now);

    // shared people (stage 2)
    struct WorldPed {
        uint16_t net_id = 0;
        uint16_t owner = kNoPlayer;
        uint64_t model = 0;
        EntityRef entity;
        bool local_origin = false;     // a person of our own world that we share
        // owner side
        double last_sent_ms = -1e9;
        bool moving = false;
        // copy side
        PedState latest;
        bool has_state = false;
        enum class Spawn { None, Requested, Ready } spawn = Spawn::None;
        double spawn_requested_ms = 0;
        double retry_after_ms = 0;
        double next_move_ms = 0;
        bool shown_ragdoll = false;
        bool shown_dead = false;
    };
    std::map<uint16_t, WorldPed> world_peds_;
    struct PendingPed {
        EntityRef entity;
        double sent_ms = 0;
    };
    std::map<uint32_t, PendingPed> pending_peds_;
    double world_next_ped_scan_ms_ = 0;
    std::vector<NearbyPed> last_nearby_peds_;
    void on_ped_message(IGame& game, const Message& msg, double now);
    void share_world_peds(IGame& game, const LocalPlayer& me, double now, bool followers_near);
    void unshare_world_peds(const LocalPlayer& me, bool all);
    void cull_own_peds(IGame& game, const LocalPlayer& me);
    void update_world_ped_copies(IGame& game, const LocalPlayer& me, double now);
    // Getting in another player's car as a passenger, and fights between players.
    void update_passenger_entry(IGame& game, const LocalPlayer& me, double now);
    void update_fight(IGame& game, Remote& r, const PlayerState& s, double now);
    void on_player_hit(IGame& game, const PlayerHit& h);
    double last_seat_redirect_ms_ = -1e9;
    void update_hands(IGame& game, Remote& r, const PlayerState& s, const LocalPlayer& me, double now);
    uint8_t shots_fired_ = 0;          // our shots so far (wraps)
    void send_local_pose(IGame& game, double now);
    void update_pose(IGame& game, Remote& r, double now);
    double last_pose_sent_ms_ = -1e9;
    double last_melee_hit_ms_ = -1e9;  // we last hit another player with fists
    int look_reads_this_tick_ = 0;
    int look_applies_this_tick_ = 0;
    void despawn_world_ped(IGame& game, WorldPed& p);
    WorldPed* world_ped_by_entity(EntityRef e);
    uint32_t next_claim_key_ = 1;

    double last_send_ms_ = -1e9;
    double last_world_send_ms_ = -1e9;
    std::optional<WorldState> pending_world_;
    bool world_from_server_ = false;
    std::deque<ChatLine> chat_;
    std::vector<NameTag> name_tags_;
    struct PerfSlot {
        double total_ms = 0;
        double max_ms = 0;
        int calls = 0;
    };
    std::map<std::string, PerfSlot> perf_;
    int perf_ticks_ = 0;
    void perf_add(const char* what, double ms);
    bool blips_disabled_slow_ = false;
    double outfit_read_interval_ms_ = 2000;
    std::string my_body_;
    std::string my_body_candidate_;
    bool body_sent_ = false;
    uint16_t my_body_rev_ = 0;
    double next_body_read_ms_ = 0;
    bool modmee_logged_ = false;
    std::vector<uint64_t> my_outfit_;          // last sent
    std::vector<uint64_t> my_outfit_candidate_;
    uint16_t my_outfit_rev_ = 0;
    double next_outfit_read_ms_ = 0;
    bool outfit_sent_ = false;
    uint64_t chosen_ped_model_ = 0;
    double now_ms_ = 0;
};

} // namespace vimp
