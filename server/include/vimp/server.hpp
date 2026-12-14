// vimp server core. Used by vimp-server.exe and embedded in the plugin when a
// player chooses "Hostear".
#pragma once

#include "vimp/discovery.hpp"
#include "vimp/net.hpp"
#include "vimp/proto.hpp"

#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

struct _ENetHost;
struct _ENetPeer;

namespace vimp {

struct ServerConfig {
    uint16_t port = kDefaultPort;
    std::string bind_address;        // empty = all interfaces
    std::string name = "Servidor vimp";
    std::size_t max_players = 8;
    float max_speed_on_foot = 60.f;  // m/s, anything above is treated as a teleport
    float max_speed_vehicle = 160.f; // m/s
    std::size_t max_vehicles_per_player = 6;
    std::size_t max_world_vehicles_per_player = 48;
    std::size_t max_world_peds_per_player = 48;      // people shared by the player in charge of an area  // traffic shared by the player in charge of an area
    bool lan_discovery = true;       // answer LAN searches
    uint16_t discovery_port = kDiscoveryPort;
};

using LogFn = std::function<void(const std::string&)>;

class Server {
public:
    explicit Server(ServerConfig cfg, LogFn log = {});
    ~Server();
    Server(const Server&) = delete;
    Server& operator=(const Server&) = delete;

    // Opens the UDP socket. Returns false with error() set on failure.
    bool start();
    // Processes network events for up to timeout_ms. Call in a loop.
    void step(uint32_t timeout_ms);
    void stop();

    // Runs step() on a background thread until stop_async() (used by the plugin).
    bool start_async();
    void stop_async();
    bool running() const { return host_ != nullptr; }

    const std::string& error() const { return error_; }
    std::size_t player_count() const;
    std::size_t vehicle_count() const;

    // Sends a server chat message to everyone.
    void broadcast_chat(const std::string& text);

private:
    struct PlayerSlot {
        uint16_t id = kNoPlayer;
        _ENetPeer* peer = nullptr;
        bool joined = false;
        std::string name;
        std::optional<PlayerState> last_state;
        std::optional<Appearance> appearance;
        std::optional<Body> body;
        uint32_t last_state_ms = 0;
        uint32_t connected_ms = 0;
    };
    struct NetVehicle {
        uint16_t net_id = kNoVehicle;
        uint16_t owner = kNoPlayer;
        uint64_t model = 0;
        Vec3f pos;
        Vec3f rot;
        uint8_t kind = kVehPlayer;
        uint64_t driver_model = 0;
        std::optional<VehicleLook> look;
        uint32_t created_ms = 0;
        uint32_t last_update_ms = 0;
    };

    void on_connect(_ENetPeer* peer);
    void on_disconnect(_ENetPeer* peer);
    void on_message(PlayerSlot& from, const Message& msg);
    void handle_vehicle_look(PlayerSlot& from, const VehicleLook& m);
    void handle_player_hit(PlayerSlot& from, const PlayerHit& m);
    void handle_hello(PlayerSlot& from, const Hello& m);
    void handle_player_state(PlayerSlot& from, PlayerState m);
    void handle_vehicle_claim(PlayerSlot& from, const VehicleClaim& m);
    void handle_vehicle_state(PlayerSlot& from, const VehicleState& m);
    void handle_vehicle_remove(PlayerSlot& from, const VehicleRemove& m);
    void handle_world_state(PlayerSlot& from, const WorldState& m);
    void handle_chat(PlayerSlot& from, const Chat& m);
    void remove_vehicle(uint16_t net_id);
    void drop_player_vehicles(uint16_t player_id);
    void handle_ped(PlayerSlot& from, const Message& msg);
    void drop_player_peds(uint16_t player_id);
    void periodic();
    uint16_t world_authority() const;
    uint16_t occupant_driver(uint16_t net_id) const;

    void send_to(_ENetPeer* peer, const Message& msg);
    void broadcast(const Message& msg, uint16_t except = kNoPlayer);
    void log(const std::string& s) const;
    PlayerSlot* slot_for(_ENetPeer* peer);

    ServerConfig cfg_;
    LogFn log_;
    std::string error_;
    std::unique_ptr<NetLibrary> lib_;
    _ENetHost* host_ = nullptr;

    mutable std::mutex mu_; // guards players_/vehicles_ for the count getters
    std::map<uint16_t, PlayerSlot> players_;
    std::map<uint16_t, NetVehicle> vehicles_;
    struct NetPed {
        uint16_t net_id = 0;
        uint16_t owner = kNoPlayer;
        uint64_t model = 0;
        Vec3f pos;
        float heading = 0.f;
        uint32_t created_ms = 0;
    };
    std::map<uint16_t, NetPed> peds_;
    uint16_t next_ped_id_ = 1;
    uint16_t next_vehicle_id_ = 1;
    std::optional<WorldState> world_;
    uint32_t last_world_broadcast_ms_ = 0;
    uint32_t last_ping_broadcast_ms_ = 0;

    DiscoveryResponder discovery_;
    std::thread thread_;
    std::atomic<bool> thread_stop_{false};
    std::mutex chat_mu_;
    std::vector<std::string> pending_chat_;
};

} // namespace vimp
