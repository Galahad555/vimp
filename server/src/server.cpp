#include "vimp/server.hpp"

#include <enet/enet.h>

#include <algorithm>
#include <cmath>

namespace vimp {

namespace {
constexpr uint32_t kPingBroadcastMs = 2000;
constexpr uint32_t kWorldBroadcastMs = 5000;

std::string slot_name(uint16_t id) { return "Player " + std::to_string(id); }
} // namespace

Server::Server(ServerConfig cfg, LogFn log) : cfg_(std::move(cfg)), log_(std::move(log))
{
    cfg_.max_players = std::clamp<std::size_t>(cfg_.max_players, 1, kMaxPlayers);
}

Server::~Server()
{
    stop_async();
    stop();
}

void Server::log(const std::string& s) const
{
    if (log_)
        log_(s);
}

bool Server::start()
{
    if (host_)
        return true;
    lib_ = std::make_unique<NetLibrary>();
    if (!lib_->ok()) {
        error_ = "enet_initialize failed";
        return false;
    }
    ENetAddress addr{};
    addr.host = ENET_HOST_ANY;
    if (!cfg_.bind_address.empty() && enet_address_set_host(&addr, cfg_.bind_address.c_str()) != 0) {
        error_ = "invalid address: " + cfg_.bind_address;
        return false;
    }
    addr.port = cfg_.port;
    host_ = enet_host_create(&addr, cfg_.max_players + 2, kChannelCount, 0, 0);
    if (!host_) {
        error_ = "could not open UDP port " + std::to_string(cfg_.port) +
                 " (is another server already running?)";
        lib_.reset();
        return false;
    }
    log("server '" + cfg_.name + "' listening on UDP " + std::to_string(cfg_.port) +
        " (max " + std::to_string(cfg_.max_players) + " players, protocol v" +
        std::to_string(kProtocolVersion) + ")");
    if (cfg_.lan_discovery) {
        if (discovery_.open(cfg_.discovery_port))
            log("LAN discovery on (UDP " + std::to_string(cfg_.discovery_port) + ")");
        else
            log("warning: could not open LAN discovery on UDP " + std::to_string(cfg_.discovery_port) +
                "; players can still join by typing the IP");
    }
    return true;
}

void Server::stop()
{
    if (!host_)
        return;
    for (auto& [id, p] : players_) {
        if (p.peer)
            enet_peer_disconnect_now(p.peer, 0);
    }
    enet_host_flush(host_);
    enet_host_destroy(host_);
    host_ = nullptr;
    discovery_.close();
    {
        std::lock_guard<std::mutex> lk(mu_);
        players_.clear();
        vehicles_.clear();
    }
    lib_.reset();
    log("server stopped");
}

bool Server::start_async()
{
    if (!start())
        return false;
    thread_stop_ = false;
    thread_ = std::thread([this] {
        while (!thread_stop_)
            step(5);
    });
    return true;
}

void Server::stop_async()
{
    if (thread_.joinable()) {
        thread_stop_ = true;
        thread_.join();
    }
}

std::size_t Server::player_count() const
{
    std::lock_guard<std::mutex> lk(mu_);
    return static_cast<std::size_t>(
        std::count_if(players_.begin(), players_.end(), [](const auto& kv) { return kv.second.joined; }));
}

std::size_t Server::vehicle_count() const
{
    std::lock_guard<std::mutex> lk(mu_);
    return vehicles_.size();
}

void Server::broadcast_chat(const std::string& text)
{
    std::lock_guard<std::mutex> lk(chat_mu_);
    pending_chat_.push_back(text);
}

Server::PlayerSlot* Server::slot_for(ENetPeer* peer)
{
    if (!peer || !peer->data)
        return nullptr;
    const auto id = static_cast<uint16_t>(reinterpret_cast<uintptr_t>(peer->data));
    auto it = players_.find(id);
    return it == players_.end() ? nullptr : &it->second;
}

void Server::send_to(ENetPeer* peer, const Message& msg)
{
    if (!peer)
        return;
    const auto bytes = encode(msg);
    const bool state = is_state_message(msg);
    ENetPacket* pkt =
        enet_packet_create(bytes.data(), bytes.size(), state ? 0u : static_cast<enet_uint32>(ENET_PACKET_FLAG_RELIABLE));
    if (enet_peer_send(peer, state ? kChannelState : kChannelReliable, pkt) != 0)
        enet_packet_destroy(pkt);
}

void Server::broadcast(const Message& msg, uint16_t except)
{
    for (auto& [id, p] : players_) {
        if (p.joined && id != except)
            send_to(p.peer, msg);
    }
}

void Server::step(uint32_t timeout_ms)
{
    if (!host_)
        return;
    {
        std::vector<std::string> chat;
        {
            std::lock_guard<std::mutex> lk(chat_mu_);
            chat.swap(pending_chat_);
        }
        for (auto& c : chat)
            broadcast(Chat{kNoPlayer, sanitize_text(c, kMaxChatLen)});
    }

    ENetEvent ev;
    int rc = enet_host_service(host_, &ev, timeout_ms);
    while (rc > 0) {
        switch (ev.type) {
        case ENET_EVENT_TYPE_CONNECT:
            on_connect(ev.peer);
            break;
        case ENET_EVENT_TYPE_DISCONNECT:
            on_disconnect(ev.peer);
            break;
        case ENET_EVENT_TYPE_RECEIVE: {
            auto msg = decode(ev.packet->data, ev.packet->dataLength);
            enet_packet_destroy(ev.packet);
            PlayerSlot* slot = slot_for(ev.peer);
            if (slot && msg)
                on_message(*slot, *msg);
            break;
        }
        default:
            break;
        }
        rc = enet_host_check_events(host_, &ev);
    }
    periodic();
}

void Server::on_connect(ENetPeer* peer)
{
    uint16_t id = kNoPlayer;
    for (uint16_t candidate = 1; candidate <= cfg_.max_players; ++candidate) {
        if (!players_.count(candidate)) {
            id = candidate;
            break;
        }
    }
    if (id == kNoPlayer) {
        send_to(peer, Reject{"server full"});
        enet_host_flush(host_);
        enet_peer_disconnect_later(peer, 0);
        return;
    }
    enet_peer_timeout(peer, 0, 4000, 10000);
    peer->data = reinterpret_cast<void*>(static_cast<uintptr_t>(id));
    PlayerSlot slot;
    slot.id = id;
    slot.peer = peer;
    slot.connected_ms = now_ms();
    {
        std::lock_guard<std::mutex> lk(mu_);
        players_[id] = slot;
    }
    char ip[64] = {};
    enet_address_get_host_ip(&peer->address, ip, sizeof(ip));
    log("incoming connection from " + std::string(ip) + " (id " + std::to_string(id) + ")");
}

void Server::on_disconnect(ENetPeer* peer)
{
    PlayerSlot* slot = slot_for(peer);
    peer->data = nullptr;
    if (!slot)
        return;
    const uint16_t id = slot->id;
    const bool was_joined = slot->joined;
    const std::string name = slot->name;
    {
        std::lock_guard<std::mutex> lk(mu_);
        players_.erase(id);
    }
    if (!was_joined)
        return;
    log(name + " left (id " + std::to_string(id) + ")");
    broadcast(PlayerLeave{id});
    broadcast(Chat{kNoPlayer, name + " left the game"});
    drop_player_vehicles(id);
    drop_player_peds(id);
}

void Server::on_message(PlayerSlot& from, const Message& msg)
{
    if (auto* m = std::get_if<Hello>(&msg)) {
        handle_hello(from, *m);
        return;
    }
    if (!from.joined)
        return;
    if (auto* m = std::get_if<PlayerState>(&msg))
        handle_player_state(from, *m);
    else if (auto* m = std::get_if<VehicleClaim>(&msg))
        handle_vehicle_claim(from, *m);
    else if (auto* m = std::get_if<VehicleState>(&msg))
        handle_vehicle_state(from, *m);
    else if (auto* m = std::get_if<VehicleRemove>(&msg))
        handle_vehicle_remove(from, *m);
    else if (auto* m = std::get_if<WorldState>(&msg))
        handle_world_state(from, *m);
    else if (auto* m = std::get_if<Chat>(&msg))
        handle_chat(from, *m);
    else if (auto* m = std::get_if<Ping>(&msg))
        send_to(from.peer, Pong{m->time_ms});
    else if (auto* m = std::get_if<Appearance>(&msg)) {
        Appearance a = *m;
        a.id = from.id;
        if (a.items.size() > kMaxOutfitItems)
            a.items.resize(kMaxOutfitItems);
        from.appearance = a;
        broadcast(a, from.id);
    } else if (auto* m = std::get_if<Body>(&msg)) {
        Body b = *m;
        b.id = from.id;
        from.body = b;
        broadcast(b, from.id);
    } else if (std::holds_alternative<PedClaim>(msg) || std::holds_alternative<PedState>(msg) ||
               std::holds_alternative<PedRemove>(msg)) {
        handle_ped(from, msg);
    } else if (auto* m = std::get_if<VehicleLook>(&msg)) {
        handle_vehicle_look(from, *m);
    } else if (auto* m = std::get_if<PlayerHit>(&msg)) {
        handle_player_hit(from, *m);
    } else if (auto* m = std::get_if<PoseState>(&msg)) {
        if (m->bones.size() <= kMaxPoseBones) {
            PoseState p = *m;
            p.id = from.id;
            broadcast(p, from.id);
        }
    }
}

void Server::handle_vehicle_look(PlayerSlot& from, const VehicleLook& m)
{
    auto it = vehicles_.find(m.net_id);
    if (it == vehicles_.end() || it->second.owner != from.id)
        return;
    if (!std::isfinite(m.dirt) || m.items.size() > kMaxLookItems)
        return;
    it->second.look = m;
    broadcast(m, from.id);
}

void Server::handle_player_hit(PlayerSlot& from, const PlayerHit& m)
{
    if (m.target == from.id)
        return;
    auto it = players_.find(m.target);
    if (it == players_.end() || !it->second.joined || !it->second.peer)
        return;
    // Only hits from close by: a fist needs a few metres, a bullet ~150 m.
    const float max_dist = (m.flags & kHitShot) ? 200.f : 15.f;
    if (from.last_state && it->second.last_state &&
        length(from.last_state->pos - it->second.last_state->pos) > max_dist)
        return;
    PlayerHit h = m;
    h.attacker = from.id;
    h.damage = std::min<uint8_t>(h.damage, 100);
    if (!finite(h.from))
        h.from = from.last_state ? from.last_state->pos : Vec3f{};
    send_to(it->second.peer, h);
}

void Server::handle_ped(PlayerSlot& from, const Message& msg)
{
    if (auto* m = std::get_if<PedClaim>(&msg)) {
        if (!finite(m->pos) || !std::isfinite(m->heading) || m->model == 0)
            return;
        // Cap per player: the oldest shared person goes first.
        std::vector<std::pair<uint32_t, uint16_t>> owned;
        for (const auto& [id, p] : peds_)
            if (p.owner == from.id)
                owned.push_back({p.created_ms, id});
        std::sort(owned.begin(), owned.end());
        for (std::size_t i = 0; owned.size() - i >= cfg_.max_world_peds_per_player && i < owned.size(); ++i) {
            peds_.erase(owned[i].second);
            broadcast(PedRemove{owned[i].second});
        }
        uint16_t id = next_ped_id_;
        for (int guard = 0; guard < 65535 && (id == 0 || peds_.count(id)); ++guard)
            ++id;
        next_ped_id_ = static_cast<uint16_t>(id + 1);
        NetPed p;
        p.net_id = id;
        p.owner = from.id;
        p.model = m->model;
        p.pos = m->pos;
        p.heading = m->heading;
        p.created_ms = now_ms();
        peds_[id] = p;
        broadcast(PedSpawn{id, from.id, m->local_key, m->model, m->pos, m->heading});
    } else if (auto* m = std::get_if<PedState>(&msg)) {
        auto it = peds_.find(m->net_id);
        if (it == peds_.end() || it->second.owner != from.id || !finite(m->pos) || !finite(m->vel))
            return;
        it->second.pos = m->pos;
        it->second.heading = m->heading;
        broadcast(*m, from.id);
    } else if (auto* m = std::get_if<PedRemove>(&msg)) {
        auto it = peds_.find(m->net_id);
        if (it == peds_.end() || it->second.owner != from.id)
            return;
        peds_.erase(it);
        broadcast(PedRemove{m->net_id});
    }
}

void Server::drop_player_peds(uint16_t player_id)
{
    std::vector<uint16_t> gone;
    for (const auto& [id, p] : peds_)
        if (p.owner == player_id)
            gone.push_back(id);
    for (uint16_t id : gone) {
        peds_.erase(id);
        broadcast(PedRemove{id});
    }
}

void Server::handle_hello(PlayerSlot& from, const Hello& m)
{
    if (from.joined)
        return;
    if (m.protocol != kProtocolVersion) {
        send_to(from.peer, Reject{"different protocol version (server v" +
                                  std::to_string(kProtocolVersion) + ", client v" +
                                  std::to_string(m.protocol) + "). Update both to the same vimp version."});
        enet_host_flush(host_);
        enet_peer_disconnect_later(from.peer, 0);
        return;
    }
    std::string name = sanitize_text(m.name, kMaxNameLen);
    if (name.empty())
        name = slot_name(from.id);
    // Unique names make the chat readable.
    auto taken = [&](const std::string& n) {
        return std::any_of(players_.begin(), players_.end(), [&](const auto& kv) {
            return kv.second.joined && kv.second.name == n;
        });
    };
    if (taken(name)) {
        for (int i = 2; i < 100; ++i) {
            std::string candidate = name.substr(0, kMaxNameLen - 4) + " (" + std::to_string(i) + ")";
            if (!taken(candidate)) {
                name = candidate;
                break;
            }
        }
    }
    from.name = name;
    from.joined = true;

    send_to(from.peer, Welcome{from.id, 20, cfg_.name});
    for (const auto& [id, p] : players_) {
        if (id == from.id || !p.joined)
            continue;
        send_to(from.peer, PlayerJoin{id, p.name});
        if (p.last_state)
            send_to(from.peer, *p.last_state);
        if (p.appearance)
            send_to(from.peer, *p.appearance);
        if (p.body)
            send_to(from.peer, *p.body);
    }
    for (const auto& [id, p] : peds_)
        send_to(from.peer, PedSpawn{p.net_id, p.owner, 0, p.model, p.pos, p.heading});
    for (const auto& [id, v] : vehicles_)
    {
        send_to(from.peer, VehicleSpawn{v.net_id, v.owner, 0, v.model, v.pos, v.rot, v.kind, v.driver_model});
        if (v.look)
            send_to(from.peer, *v.look);
    }
    if (world_)
        send_to(from.peer, *world_);

    broadcast(PlayerJoin{from.id, name}, from.id);
    broadcast(Chat{kNoPlayer, name + " joined the game"});
    log(name + " joined (id " + std::to_string(from.id) + ", mod " + m.mod_version + ")");
}

void Server::handle_player_state(PlayerSlot& from, PlayerState m)
{
    if (!finite(m.pos) || !finite(m.vel) || !std::isfinite(m.heading))
        return;
    m.id = from.id;
    if (!finite(m.aim))
        m.aim = m.pos;
    const float speed = length(m.vel);
    const float limit = m.vehicle != kNoVehicle ? cfg_.max_speed_vehicle : cfg_.max_speed_on_foot;
    if (speed > limit)
        m.vel = m.vel * (limit / speed);
    if (m.vehicle != kNoVehicle && !vehicles_.count(m.vehicle)) {
        m.vehicle = kNoVehicle;
        m.seat = -2;
    }
    from.last_state = m;
    from.last_state_ms = now_ms();
    broadcast(m, from.id);
}

uint16_t Server::occupant_driver(uint16_t net_id) const
{
    for (const auto& [id, p] : players_) {
        if (p.joined && p.last_state && p.last_state->vehicle == net_id && p.last_state->seat == -1)
            return id;
    }
    return kNoPlayer;
}

void Server::handle_vehicle_claim(PlayerSlot& from, const VehicleClaim& m)
{
    if (!finite(m.pos) || !finite(m.rot) || m.model == 0)
        return;
    if (m.net_id == kNoVehicle) {
        // A car from this player's world becomes networked. Enforce a per-player cap by
        // dropping their oldest empty vehicle. Players' cars and shared traffic
        // have separate caps.
        const uint8_t kind = m.kind == kVehWorld ? kVehWorld : kVehPlayer;
        std::vector<uint16_t> owned;
        for (const auto& [id, v] : vehicles_)
            if (v.owner == from.id && v.kind == kind)
                owned.push_back(id);
        const std::size_t cap = kind == kVehWorld ? cfg_.max_world_vehicles_per_player : cfg_.max_vehicles_per_player;
        while (owned.size() >= cap) {
            auto victim = std::find_if(owned.begin(), owned.end(), [&](uint16_t id) {
                for (const auto& [pid, p] : players_)
                    if (p.last_state && p.last_state->vehicle == id)
                        return false;
                return true;
            });
            if (victim == owned.end())
                break;
            remove_vehicle(*victim);
            owned.erase(victim);
        }
        uint16_t id = next_vehicle_id_;
        for (int guard = 0; guard < 65535 && (id == kNoVehicle || vehicles_.count(id)); ++guard)
            ++id;
        next_vehicle_id_ = static_cast<uint16_t>(id + 1);
        NetVehicle v;
        v.net_id = id;
        v.owner = from.id;
        v.model = m.model;
        v.pos = m.pos;
        v.rot = m.rot;
        v.kind = kind;
        v.driver_model = kind == kVehWorld ? m.driver_model : 0;
        v.created_ms = v.last_update_ms = now_ms();
        {
            std::lock_guard<std::mutex> lk(mu_);
            vehicles_[id] = v;
        }
        broadcast(VehicleSpawn{id, from.id, m.local_key, m.model, m.pos, m.rot, v.kind, v.driver_model});
        log(from.name + " registered vehicle " + std::to_string(id));
        return;
    }

    auto it = vehicles_.find(m.net_id);
    if (it == vehicles_.end()) {
        send_to(from.peer, VehicleRemove{m.net_id});
        return;
    }
    NetVehicle& v = it->second;
    if (v.owner == from.id)
        return;
    const uint16_t driver = occupant_driver(v.net_id);
    if (driver != kNoPlayer && driver != from.id && driver == v.owner) {
        // Someone else is driving it: ownership stays. Remind the requester.
        send_to(from.peer, VehicleOwner{v.net_id, v.owner});
        return;
    }
    v.owner = from.id;
    v.pos = m.pos;
    v.rot = m.rot;
    broadcast(VehicleOwner{v.net_id, v.owner});
}

void Server::handle_vehicle_state(PlayerSlot& from, const VehicleState& m)
{
    auto it = vehicles_.find(m.net_id);
    if (it == vehicles_.end() || it->second.owner != from.id)
        return;
    if (!finite(m.pos) || !finite(m.rot) || !finite(m.vel) || !finite(m.ang_vel))
        return;
    VehicleState s = m;
    const float speed = length(s.vel);
    if (speed > cfg_.max_speed_vehicle)
        s.vel = s.vel * (cfg_.max_speed_vehicle / speed);
    it->second.pos = s.pos;
    it->second.rot = s.rot;
    it->second.last_update_ms = now_ms();
    broadcast(s, from.id);
}

void Server::handle_vehicle_remove(PlayerSlot& from, const VehicleRemove& m)
{
    auto it = vehicles_.find(m.net_id);
    if (it == vehicles_.end() || it->second.owner != from.id)
        return;
    remove_vehicle(m.net_id);
}

void Server::remove_vehicle(uint16_t net_id)
{
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (!vehicles_.erase(net_id))
            return;
    }
    broadcast(VehicleRemove{net_id});
    for (auto& [id, p] : players_) {
        if (p.last_state && p.last_state->vehicle == net_id) {
            p.last_state->vehicle = kNoVehicle;
            p.last_state->seat = -2;
        }
    }
}

void Server::drop_player_vehicles(uint16_t player_id)
{
    std::vector<uint16_t> owned;
    for (const auto& [id, v] : vehicles_)
        if (v.owner == player_id)
            owned.push_back(id);
    for (uint16_t vid : owned) {
        // Hand the car to whoever sits in it (driver first), otherwise remove it.
        uint16_t heir = occupant_driver(vid);
        if (heir == kNoPlayer) {
            for (const auto& [pid, p] : players_)
                if (p.joined && p.last_state && p.last_state->vehicle == vid) {
                    heir = pid;
                    break;
                }
        }
        if (heir != kNoPlayer) {
            vehicles_[vid].owner = heir;
            broadcast(VehicleOwner{vid, heir});
        } else {
            remove_vehicle(vid);
        }
    }
}

uint16_t Server::world_authority() const
{
    for (const auto& [id, p] : players_)
        if (p.joined)
            return id; // std::map: lowest id = the first player still here (normally the host)
    return kNoPlayer;
}

void Server::handle_world_state(PlayerSlot& from, const WorldState& m)
{
    if (from.id != world_authority())
        return;
    WorldState s = m;
    s.hour = static_cast<uint8_t>(std::min<int>(s.hour, 23));
    s.minute = static_cast<uint8_t>(std::min<int>(s.minute, 59));
    if (!std::isfinite(s.weather_blend))
        s.weather_blend = 0.f;
    world_ = s;
    broadcast(s, from.id);
}

void Server::handle_chat(PlayerSlot& from, const Chat& m)
{
    std::string text = sanitize_text(m.text, kMaxChatLen);
    if (text.empty())
        return;
    if (text == "/jugadores" || text == "/players") {
        std::string list;
        for (const auto& [id, p] : players_)
            if (p.joined)
                list += (list.empty() ? "" : ", ") + p.name;
        send_to(from.peer, Chat{kNoPlayer, "Online: " + list});
        return;
    }
    log("[chat] " + from.name + ": " + text);
    broadcast(Chat{from.id, text});
}

void Server::periodic()
{
    const uint32_t t = now_ms();
    if (discovery_.is_open()) {
        LanServerInfo info;
        info.port = cfg_.port;
        info.name = cfg_.name;
        info.max_players = static_cast<uint8_t>(cfg_.max_players);
        info.players = static_cast<uint8_t>(std::count_if(players_.begin(), players_.end(),
                                                          [](const auto& kv) { return kv.second.joined; }));
        discovery_.poll(info);
    }
    if (t - last_ping_broadcast_ms_ >= kPingBroadcastMs) {
        last_ping_broadcast_ms_ = t;
        for (const auto& [id, p] : players_)
            if (p.joined && p.peer)
                broadcast(PlayerPing{id, static_cast<uint16_t>(std::min<uint32_t>(p.peer->roundTripTime, 65535u))});
    }
    if (world_ && t - last_world_broadcast_ms_ >= kWorldBroadcastMs) {
        last_world_broadcast_ms_ = t;
        broadcast(*world_, world_authority());
    }
}

} // namespace vimp
