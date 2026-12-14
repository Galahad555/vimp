#include "vimp/session.hpp"
#include "vimp/i18n.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>

namespace vimp {

namespace {

constexpr double kSpawnModelTimeoutMs = 8000;
constexpr double kSpawnFindTimeoutMs = 6000;
constexpr double kRetaskIntervalMs = 250;
constexpr double kSeatRetryMs = 1000;
constexpr double kWorldSendMs = 5000;
constexpr double kDressTimeoutMs = 8000;
constexpr double kReconnectDelayMs = 3000;
constexpr int kMaxReconnects = 5;
constexpr float kPedTeleportDist = 6.f;
constexpr float kVehTeleportDist = 12.f;
constexpr double kPoseSendMs = 45;        // ~22 poses a second
constexpr double kPoseStaleMs = 500;      // no pose for this long: the copy animates itself
constexpr float kPoseRangeM = 150.f;      // send poses only with someone this close
constexpr float kNameTagRange = 80.f;
constexpr std::size_t kMaxChatLines = 50;

float dist(Vec3f a, Vec3f b) { return length(a - b); }

int minutes_of(const WorldState& w) { return w.hour * 60 + w.minute; }

int clock_diff_minutes(const WorldState& a, const WorldState& b)
{
    int d = std::abs(minutes_of(a) - minutes_of(b));
    return std::min(d, 24 * 60 - d);
}

} // namespace

Session::Session(SessionConfig cfg) : cfg_(std::move(cfg)) {}

Session::~Session()
{
    if (net_)
        net_->disconnect();
}

void Session::log(IGame& game, LogLevel lvl, const std::string& s) { game.log(lvl, s); }

void Session::add_chat(const std::string& from, const std::string& text, double now)
{
    chat_.push_back({from, text, now});
    while (chat_.size() > kMaxChatLines)
        chat_.pop_front();
}

void Session::connect(const std::string& host, uint16_t port)
{
    host_ = host;
    port_ = port;
    last_error_.clear();
    reconnect_attempts_ = 0;
    if (!net_)
        net_ = std::make_unique<NetClient>();
    net_->connect(host, port, Hello{kProtocolVersion, cfg_.name, cfg_.mod_version});
    state_ = SessionState::Connecting;
}

void Session::disconnect(IGame* game, const std::string& why)
{
    if (net_)
        net_->disconnect();
    if (state_ != SessionState::Offline)
        add_chat("", trs("Disconnected: ", "Desconectado: ") + localize(why), now_ms_);
    state_ = SessionState::Offline;
    clear_world(game);
    my_id_ = kNoPlayer;
}

void Session::clear_world(IGame* game)
{
    if (game && game->ready()) {
        for (auto& [id, r] : remotes_) {
            despawn_remote(*game, r);
            remove_blip(*game, r);
        }
        for (auto& [id, v] : vehicles_)
            despawn_vehicle(*game, v);
        for (auto& [id, p] : world_peds_)
            despawn_world_ped(*game, p);
    }
    remotes_.clear();
    vehicles_.clear();
    pending_claims_.clear();
    world_peds_.clear();
    pending_peds_.clear();
    last_nearby_peds_.clear();
    world_follower_ = false;
    name_tags_.clear();
    world_from_server_ = false;
    pending_world_.reset();
}

void Session::send_chat(const std::string& text)
{
    const std::string t = sanitize_text(text, kMaxChatLen);
    if (t.empty() || !net_ || state_ != SessionState::Online)
        return;
    // "/tp" takes you next to the host, "/tp NAME" next to that player.
    // Local only. "/goto" and "/ir" do the same.
    std::string cmd_arg;
    bool is_goto = false;
    for (const char* c : {"/tp", "/goto", "/ir"}) {
        const std::string c_s = c;
        if (t == c_s || t.rfind(c_s + " ", 0) == 0) {
            is_goto = true;
            cmd_arg = t.size() > c_s.size() + 1 ? t.substr(c_s.size() + 1) : std::string();
        }
    }
    if (is_goto) {
        const std::string who = cmd_arg;
        goto_id_ = kNoPlayer;
        goto_host_ = who.empty();
        auto lower = [](std::string x) {
            for (char& c : x)
                c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            return x;
        };
        for (const auto& [id, r] : remotes_)
            if (!who.empty() && lower(r.name).rfind(lower(who), 0) == 0) {
                goto_id_ = id;
                break;
            }
        goto_until_ms_ = now_ms_f() + 5000.0;
        return;
    }
    net_->send(Chat{kNoPlayer, t});
}

std::string Session::status_text() const
{
    switch (state_) {
    case SessionState::Offline:
        return last_error_.empty() ? trs("Disconnected", "Desconectado")
                                   : trs("Disconnected (", "Desconectado (") + localize(last_error_) + ")";
    case SessionState::Connecting:
        return trs("Connecting to ", "Conectando a ") + server_address() + "...";
    case SessionState::Online:
        return trs("Online: ", "En linea: ") + server_name_ + " (" + server_address() + "), ping " + std::to_string(rtt_ms()) + " ms";
    case SessionState::Reconnecting:
        return trs("Reconnecting (", "Reconectando (") + std::to_string(reconnect_attempts_) + "/" + std::to_string(kMaxReconnects) + ")...";
    }
    return {};
}

std::vector<PlayerInfo> Session::players() const
{
    std::vector<PlayerInfo> out;
    if (state_ == SessionState::Online)
        out.push_back({my_id_, cfg_.name + tr(" (you)", " (vos)"), static_cast<uint16_t>(rtt_ms()), true, 0.f, false});
    for (const auto& [id, r] : remotes_) {
        PlayerInfo p;
        p.id = id;
        p.name = r.name;
        p.ping_ms = r.ping_ms;
        p.spawned = r.spawn == Remote::Spawn::Ready;
        p.distance = r.distance;
        const auto* s = r.buf.latest();
        p.in_vehicle = s && s->vehicle != kNoVehicle;
        out.push_back(p);
    }
    return out;
}

std::optional<Session::RemoteDebug> Session::remote_debug(uint16_t id) const
{
    auto it = remotes_.find(id);
    if (it == remotes_.end())
        return std::nullopt;
    return RemoteDebug{it->second.spawn == Remote::Spawn::Ready, it->second.ped, it->second.last_target};
}

std::optional<EntityRef> Session::vehicle_entity(uint16_t net_id) const
{
    auto it = vehicles_.find(net_id);
    if (it == vehicles_.end() || !it->second.entity.valid())
        return std::nullopt;
    return it->second.entity;
}

std::optional<uint16_t> Session::vehicle_owner(uint16_t net_id) const
{
    auto it = vehicles_.find(net_id);
    if (it == vehicles_.end())
        return std::nullopt;
    return it->second.owner;
}

Session::NetVehicle* Session::vehicle_by_entity(EntityRef e)
{
    if (!e.valid())
        return nullptr;
    for (auto& [id, v] : vehicles_)
        if (v.entity == e)
            return &v;
    return nullptr;
}

std::vector<EntityRef> Session::known_entities(const LocalPlayer& me) const
{
    std::vector<EntityRef> out;
    if (me.ped.valid())
        out.push_back(me.ped);
    if (me.vehicle.valid())
        out.push_back(me.vehicle);
    for (const auto& [id, r] : remotes_)
        if (r.ped.valid())
            out.push_back(r.ped);
    for (const auto& [id, v] : vehicles_)
        if (v.entity.valid())
            out.push_back(v.entity);
    return out;
}

uint64_t Session::pick_ped_model(IGame& game)
{
    if (chosen_ped_model_ != 0)
        return chosen_ped_model_;
    if (game.model_valid(cfg_.remote_ped_model)) {
        chosen_ped_model_ = cfg_.remote_ped_model;
    } else {
        for (uint64_t m : cfg_.fallback_ped_models)
            if (game.model_valid(m)) {
                chosen_ped_model_ = m;
                break;
            }
        log(game, LogLevel::Warn, "the configured ped model is not valid; using a fallback");
    }
    return chosen_ped_model_;
}

// ---------------------------------------------------------------------------

void Session::tick(IGame& game, double now)
{
    now_ms_ = now;
    if (!net_) {
        return;
    }

    if (state_ == SessionState::Reconnecting && now >= reconnect_at_ms_ &&
        net_->status() != ClientStatus::Connecting && net_->status() != ClientStatus::Handshake) {
        ++reconnect_attempts_;
        log(game, LogLevel::Info, "retrying connection " + std::to_string(reconnect_attempts_));
        net_->connect(host_, port_, Hello{kProtocolVersion, cfg_.name, cfg_.mod_version});
        reconnect_at_ms_ = now + kReconnectDelayMs + 8000; // the connect attempt itself takes up to 8 s
    }

    handle_events(game, now);

    if (state_ != SessionState::Online || !game.ready())
        return;

    const LocalPlayer me = game.read_local();
    if (!me.valid)
        return;
    if (me.shot)
        ++shots_fired_;

    ++perf_ticks_;
    look_reads_this_tick_ = 0;
    look_applies_this_tick_ = 0;
    auto timed = [&](const char* what, auto&& fn) {
        const double t0 = now_ms_f();
        fn();
        perf_add(what, now_ms_f() - t0);
    };
    timed("own vehicle", [&] { manage_local_vehicle(game, me, now); });
    timed("send state", [&] { send_local_state(game, me, now); });
    timed("read outfit", [&] { send_local_outfit(game, me, now); });
    timed("read body", [&] { send_local_body(game, now); });
    timed("shared world", [&] { update_world_share(game, me, now); });
    timed("vehicles", [&] { update_vehicles(game, me, now); });
    timed("people", [&] { update_world_ped_copies(game, me, now); });
    timed("players", [&] { update_remotes(game, me, now); });
    update_passenger_entry(game, me, now);
    timed("pose", [&] { send_local_pose(game, now); });
    update_goto(game, me, now);
    timed("world", [&] { sync_world(game, now); });
    timed("names", [&] { build_name_tags(game, me); });
}

void Session::update_goto(IGame& game, const LocalPlayer& me, double now)
{
    if (!goto_host_ && goto_id_ == kNoPlayer)
        return;
    if (now > goto_until_ms_) {
        goto_host_ = false;
        goto_id_ = kNoPlayer;
        return;
    }
    uint16_t target = goto_id_;
    if (goto_host_) {
        // The host is the one who was there first: the lowest id. If that's
        // me, I am the host and stay where I am.
        target = kNoPlayer;
        for (const auto& [id, r] : remotes_)
            if (id < my_id_ && (target == kNoPlayer || id < target))
                target = id;
        if (target == kNoPlayer) {
            if (!remotes_.empty() || now > goto_until_ms_ - 12000.0) {
                goto_host_ = false;
            }
            return;
        }
    }
    auto it = remotes_.find(target);
    if (it == remotes_.end() || me.vehicle.valid() || !me.ped.valid())
        return;
    const PlayerState* s = it->second.buf.latest();
    if (!s)
        return;   // their position hasn't arrived yet
    // Beside them, a little more room if they sit in a car.
    const float side = s->vehicle != kNoVehicle ? 4.f : 2.f;
    Vec3f at = s->pos + Vec3f{std::cos(s->heading) * side, std::sin(s->heading) * side, 0.f};
    if (auto gz = game.ground_z(at + Vec3f{0.f, 0.f, 1.5f}); gz && std::fabs(*gz - at.z) < 5.f)
        at.z = *gz;
    game.ped_teleport(me.ped, at, s->heading);
    log(game, LogLevel::Info, "moved next to " + it->second.name);
    goto_host_ = false;
    goto_id_ = kNoPlayer;
}

// ---------------------------------------------------------------------------
// Shared world (stage 1: cars)
//
// Near each other, the player who was there first (lowest id) is in charge of
// the area. They share their traffic and parked cars as world vehicles; the
// others stop their own traffic there and show those copies. Far from anyone,
// every player has their own world as usual.

void Session::update_world_share(IGame& game, const LocalPlayer& me, double now)
{
    if (!cfg_.share_world || state_ != SessionState::Online) {
        world_follower_ = false;
        return;
    }
    // Who is in charge here: the lowest id nearby that isn't following someone
    // else itself.
    uint16_t leader = kNoPlayer;
    bool followers_near = false;
    const float keep = world_follower_ ? cfg_.world_follow_leave_m : cfg_.world_follow_enter_m;
    for (const auto& [id, r] : remotes_) {
        const PlayerState* s = r.buf.latest();
        if (!s)
            continue;
        const float d = dist(s->pos, me.pos);
        if (id < my_id_ && !(s->flags & kPfWorldFollower) && d < keep && (leader == kNoPlayer || id < leader))
            leader = id;
        if ((s->flags & kPfWorldFollower) && d < cfg_.world_follow_leave_m)
            followers_near = true;
    }
    const bool was = world_follower_;
    world_follower_ = leader != kNoPlayer;

    if (world_follower_) {
        if (!was) {
            unshare_world_vehicles(me, true);
            unshare_world_peds(me, true);
            game.clear_ambient_vehicles();
            game.clear_ambient_peds();
            auto it = remotes_.find(leader);
            log(game, LogLevel::Info, "shared world: following " + (it != remotes_.end() ? it->second.name : "?") + "'s traffic");
        }
        game.suppress_ambient_vehicles();
        game.suppress_ambient_peds();
        if (now >= world_next_cull_ms_) {
            cull_own_peds(game, me);
            // What the game still made on its own (or had before) goes away.
            world_next_cull_ms_ = now + 1500.0;
            for (auto& nv : game.nearby_vehicles(64)) {
                if (nv.mission || nv.driver_is_player || nv.entity == me.vehicle || vehicle_by_entity(nv.entity))
                    continue;
                EntityRef e = nv.entity;
                game.delete_entity(e, true);
            }
        }
        return;
    }
    if (was)
        log(game, LogLevel::Info, "shared world: back to my own traffic");

    share_world_peds(game, me, now, followers_near);
    if (!followers_near) {
        unshare_world_vehicles(me, true);
        return;
    }
    unshare_world_vehicles(me, false);
    if (now < world_next_scan_ms_)
        return;
    world_next_scan_ms_ = now + 500.0;
    int shared = 0;
    for (const auto& [id, v] : vehicles_)
        if (v.owner == my_id_ && v.kind == kVehWorld)
            ++shared;
    for (const auto& [key, c] : pending_claims_)
        if (c.world)
            ++shared;
    for (auto& nv : game.nearby_vehicles(64)) {
        if (shared >= cfg_.max_world_vehicles)
            break;
        if (nv.mission || nv.driver_is_player || nv.entity == me.vehicle || vehicle_by_entity(nv.entity))
            continue;
        if (dist(nv.pos, me.pos) > cfg_.world_share_m)
            continue;
        const bool pending = std::any_of(pending_claims_.begin(), pending_claims_.end(),
                                         [&](const auto& kv) { return kv.second.entity == nv.entity; });
        if (pending)
            continue;
        const uint32_t key = next_claim_key_++;
        pending_claims_[key] = {nv.entity, nv.model, now, true};
        VehicleClaim c{kNoVehicle, key, nv.model, nv.pos, nv.rot, 0};
        c.kind = kVehWorld;
        c.driver_model = nv.driver_model;
        net_->send(c);
        ++shared;
    }
}

// Stops sharing our world cars: all of them, or the ones too far from us.
// The cars stay in our world; the others' copies go away.
void Session::unshare_world_vehicles(const LocalPlayer& me, bool all)
{
    std::vector<uint16_t> gone;
    for (const auto& [id, v] : vehicles_) {
        if (v.owner != my_id_ || v.kind != kVehWorld || v.used_by_player || me.vehicle == v.entity)
            continue;
        if (all || dist(v.pos, me.pos) > cfg_.world_share_m + 30.f)
            gone.push_back(id);
    }
    for (uint16_t id : gone) {
        net_->send(VehicleRemove{id});
        vehicles_.erase(id);
    }
}

// Our copy of someone's world car gets a person at the wheel, like theirs.
void Session::update_world_driver(IGame& game, NetVehicle& v, double now)
{
    // A player drives it now: no made-up driver.
    bool player_drives = false;
    for (const auto& [id, r] : remotes_)
        if (const PlayerState* s = r.buf.latest(); s && s->vehicle == v.net_id && s->seat == -1)
            player_drives = true;
    if (player_drives || v.driver_model == 0 || v.used_by_player) {
        if (v.driver.valid()) {
            if (game.entity_exists(v.driver))
                game.delete_entity(v.driver, false);
            v.driver = {};
        }
        if (player_drives || v.used_by_player)
            v.driver_spawn = NetVehicle::DriverSpawn::Failed; // for good
        return;
    }
    switch (v.driver_spawn) {
    case NetVehicle::DriverSpawn::None: {
        if (!game.model_valid(v.driver_model)) {
            v.driver_spawn = NetVehicle::DriverSpawn::Failed;
            return;
        }
        game.request_model(v.driver_model);
        if (!game.model_loaded(v.driver_model))
            return;
        const Vec3f at = game.entity_pos(v.entity) + Vec3f{0.f, 0.f, 3.f};
        const int rc = game.request_ped(v.driver_model, at, 0.f);
        if (rc < 0)
            v.driver_spawn = NetVehicle::DriverSpawn::Failed;
        else if (rc > 0) {
            v.driver_spawn = NetVehicle::DriverSpawn::Requested;
            v.driver_requested_ms = now;
        }
        return;
    }
    case NetVehicle::DriverSpawn::Requested: {
        if (now - v.driver_requested_ms > kSpawnFindTimeoutMs) {
            v.driver_spawn = NetVehicle::DriverSpawn::Failed;
            game.release_model(v.driver_model);
            return;
        }
        std::vector<EntityRef> exclude;
        for (const auto& [id, r] : remotes_)
            if (r.ped.valid())
                exclude.push_back(r.ped);
        for (const auto& [id, o] : vehicles_)
            if (o.driver.valid())
                exclude.push_back(o.driver);
        const EntityRef p = game.find_new_ped(v.driver_model, game.entity_pos(v.entity) + Vec3f{0.f, 0.f, 3.f}, 10.f, exclude);
        if (!p.valid())
            return;
        v.driver = p;
        v.driver_spawn = NetVehicle::DriverSpawn::Ready;
        game.setup_remote_ped(p);
        game.release_model(v.driver_model);
        game.ped_put_in_vehicle(p, v.entity, -1);
        return;
    }
    case NetVehicle::DriverSpawn::Ready:
        if (!game.entity_exists(v.driver)) {
            v.driver = {};
            v.driver_spawn = NetVehicle::DriverSpawn::None;
        } else if (game.ped_vehicle(v.driver) != v.entity && now - v.driver_requested_ms > 1000.0) {
            v.driver_requested_ms = now;
            game.ped_put_in_vehicle(v.driver, v.entity, -1);
        }
        return;
    case NetVehicle::DriverSpawn::Failed:
        return;
    }
}

void Session::perf_add(const char* what, double ms)
{
    PerfSlot& p = perf_[what];
    p.total_ms += ms;
    p.max_ms = std::max(p.max_ms, ms);
    ++p.calls;
}

std::string Session::take_perf_report()
{
    std::string out;
    if (perf_ticks_ == 0)
        return out;
    char buf[160];
    double total = 0;
    for (const auto& [name, p] : perf_)
        total += p.total_ms;
    std::snprintf(buf, sizeof(buf), "perf (%d ticks): total %.2f ms/tick", perf_ticks_, total / perf_ticks_);
    out = buf;
    for (const auto& [name, p] : perf_) {
        if (p.total_ms / perf_ticks_ < 0.05 && p.max_ms < 2.0)
            continue;
        std::snprintf(buf, sizeof(buf), " | %s %.2f ms (max %.1f)", name.c_str(), p.total_ms / perf_ticks_, p.max_ms);
        out += buf;
    }
    perf_.clear();
    perf_ticks_ = 0;
    return out;
}

void Session::handle_events(IGame& game, double now)
{
    for (auto& ev : net_->poll()) {
        switch (ev.kind) {
        case ClientEvent::Kind::Connected: {
            const auto& w = std::get<Welcome>(ev.msg);
            my_id_ = w.your_id;
            server_name_ = w.server_name;
            const bool was_reconnect = state_ == SessionState::Reconnecting;
            state_ = SessionState::Online;
            reconnect_attempts_ = 0;
            if (!was_reconnect && cfg_.join_near_host) {
                goto_host_ = true;         // appear next to the host (if it isn't me)
                goto_id_ = kNoPlayer;
                goto_until_ms_ = now + 15000.0;
            }
            outfit_sent_ = false;          // the (new) server needs my look again
            body_sent_ = false;
            next_outfit_read_ms_ = 0;
            last_error_.clear();
            add_chat("", (was_reconnect ? trs("Reconnected to ", "Reconectado a ") : trs("Connected to ", "Conectado a ")) + server_name_, now);
            log(game, LogLevel::Info, "connected as id " + std::to_string(my_id_) + " to '" + server_name_ + "'");
            break;
        }
        case ClientEvent::Kind::Disconnected: {
            log(game, LogLevel::Warn, "network: " + ev.reason);
            const bool rejected = ev.reason.rfind("rejected", 0) == 0;
            if ((state_ == SessionState::Online || state_ == SessionState::Reconnecting) && !rejected &&
                reconnect_attempts_ < kMaxReconnects) {
                if (state_ == SessionState::Online)
                    add_chat("", tr("Connection lost. Retrying...", "Se perdio la conexion. Reintentando..."), now);
                clear_world(&game);
                state_ = SessionState::Reconnecting;
                reconnect_at_ms_ = now + kReconnectDelayMs;
            } else {
                last_error_ = ev.reason;
                clear_world(&game);
                if (state_ != SessionState::Offline)
                    add_chat("", trs("Disconnected: ", "Desconectado: ") + localize(ev.reason), now);
                state_ = SessionState::Offline;
                my_id_ = kNoPlayer;
            }
            break;
        }
        case ClientEvent::Kind::Message:
            on_message(game, ev.msg, now);
            break;
        }
    }
}

void Session::on_message(IGame& game, const Message& msg, double now)
{
    if (auto* m = std::get_if<PlayerJoin>(&msg)) {
        Remote& r = remotes_[m->id];
        r.id = m->id;
        r.name = m->name;
        r.buf = InterpBuffer<PlayerState>(InterpConfig{cfg_.interp_delay_ms, 250.0, 32});
        log(game, LogLevel::Info, "player " + m->name + " (id " + std::to_string(m->id) + ")");
    } else if (auto* m = std::get_if<PlayerLeave>(&msg)) {
        auto it = remotes_.find(m->id);
        if (it != remotes_.end()) {
            if (game.ready()) {
                despawn_remote(game, it->second);
                remove_blip(game, it->second);
            }
            remotes_.erase(it);
        }
    } else if (auto* m = std::get_if<PlayerState>(&msg)) {
        auto it = remotes_.find(m->id);
        if (it != remotes_.end())
            it->second.buf.push(*m, now);
    } else if (auto* m = std::get_if<Appearance>(&msg)) {
        auto it = remotes_.find(m->id);
        if (it != remotes_.end()) {
            Remote& r = it->second;
            r.outfit = m->items;
            r.outfit_rev = m->revision;
            r.has_outfit = !m->items.empty();
            r.dressed = false;           // dress again with the new look
            r.dress_failures = 0;
            r.dress_retry_ms = 0;
            log(game, LogLevel::Info,
                "outfit of " + r.name + ": " + std::to_string(m->items.size()) + " items (version " +
                    std::to_string(m->revision) + ")");
        }
    } else if (auto* m = std::get_if<Body>(&msg)) {
        auto it = remotes_.find(m->id);
        if (it != remotes_.end()) {
            it->second.body = m->text;
            it->second.body_next_ms = 0;
            log(game, LogLevel::Info, "body of " + it->second.name + " received (" + std::to_string(m->text.size()) + " bytes)");
        }
    } else if (auto* m = std::get_if<PlayerPing>(&msg)) {
        auto it = remotes_.find(m->id);
        if (it != remotes_.end())
            it->second.ping_ms = m->ping_ms;
    } else if (auto* m = std::get_if<VehicleSpawn>(&msg)) {
        NetVehicle& v = vehicles_[m->net_id];
        v.net_id = m->net_id;
        v.owner = m->owner;
        v.model = m->model;
        v.pos = m->pos;
        v.rot = m->rot;
        v.buf = InterpBuffer<VehicleState>(InterpConfig{cfg_.interp_delay_ms, 300.0, 32});
        v.kind = m->kind;
        v.driver_model = m->kind == kVehWorld ? m->driver_model : 0;
        if (m->owner == my_id_ && m->local_key != 0) {
            auto pc = pending_claims_.find(m->local_key);
            if (pc != pending_claims_.end()) {
                v.entity = pc->second.entity;
                v.local_origin = true;
                v.spawn = NetVehicle::Spawn::Ready;
                pending_claims_.erase(pc);
                log(game, LogLevel::Info, "my vehicle is now shared (id " + std::to_string(v.net_id) + ")");
            }
        }
    } else if (auto* m = std::get_if<VehicleState>(&msg)) {
        auto it = vehicles_.find(m->net_id);
        if (it != vehicles_.end() && it->second.owner != my_id_) {
            it->second.buf.push(*m, now);
            it->second.pos = m->pos;
            it->second.rot = m->rot;
        }
    } else if (auto* m = std::get_if<VehicleOwner>(&msg)) {
        auto it = vehicles_.find(m->net_id);
        if (it != vehicles_.end()) {
            NetVehicle& v = it->second;
            if (v.owner != m->owner) {
                v.owner = m->owner;
                v.buf.clear();
                if (m->owner == my_id_)
                    log(game, LogLevel::Info, "now driving vehicle " + std::to_string(v.net_id));
            }
        }
    } else if (auto* m = std::get_if<VehicleRemove>(&msg)) {
        auto it = vehicles_.find(m->net_id);
        if (it != vehicles_.end()) {
            if (game.ready())
                despawn_vehicle(game, it->second);
            vehicles_.erase(it);
        }
    } else if (auto* m = std::get_if<VehicleLook>(&msg)) {
        auto it = vehicles_.find(m->net_id);
        if (it != vehicles_.end() && it->second.owner != my_id_) {
            IGame::VehicleLook look;
            look.dirt = m->dirt;
            look.items = m->items;
            it->second.look = std::move(look);
            it->second.look_rounds = 3;
            it->second.look_next_ms = 0;
        }
    } else if (auto* m = std::get_if<PoseState>(&msg)) {
        auto it = remotes_.find(m->id);
        if (it != remotes_.end()) {
            Remote& r = it->second;
            r.pose_prev = std::move(r.pose_last);
            r.pose_prev_ms = r.pose_last_ms;
            r.pose_last = IGame::Pose{m->rig, m->bones};
            r.pose_last_ms = now;
        }
    } else if (auto* m = std::get_if<PlayerHit>(&msg)) {
        if (game.ready())
            on_player_hit(game, *m);
    } else if (auto* m = std::get_if<WorldState>(&msg)) {
        pending_world_ = *m;
        world_from_server_ = true;
    } else if (auto* m = std::get_if<Chat>(&msg)) {
        std::string from;
        if (m->from == my_id_)
            from = cfg_.name;
        else if (m->from != kNoPlayer) {
            auto it = remotes_.find(m->from);
            from = it != remotes_.end() ? it->second.name : "?";
        }
        add_chat(from, m->from == kNoPlayer ? localize(m->text) : m->text, now);
    } else if (std::holds_alternative<PedSpawn>(msg) || std::holds_alternative<PedState>(msg) ||
               std::holds_alternative<PedRemove>(msg)) {
        on_ped_message(game, msg, now);
    } else if (auto* m = std::get_if<Reject>(&msg)) {
        last_error_ = m->reason;
        add_chat("", trs("The server refused the connection: ", "El servidor rechazo la conexion: ") + localize(m->reason), now);
    }
}

// ---------------------------------------------------------------------------
// Local player

void Session::send_local_state(IGame&, const LocalPlayer& me, double now)
{
    if (now - last_send_ms_ < cfg_.send_interval_ms)
        return;
    last_send_ms_ = now;
    PlayerState s;
    s.time_ms = static_cast<uint32_t>(now);
    s.pos = me.pos;
    s.heading = me.heading;
    s.vel = me.vel;
    s.flags = static_cast<uint8_t>((me.flags & ~kPfWorldFollower) | (world_follower_ ? kPfWorldFollower : 0));
    s.model = me.model;
    s.health = me.health;
    s.weapon = me.weapon;
    s.action = me.action;
    // Fists: only while we really hit another player (being hit by a copy
    // must not make our copy swing back on their screen).
    if (now - last_melee_hit_ms_ < 1200 && !(me.action & kActArmed))
        s.action |= kActMelee;
    s.aim = finite(me.aim) ? me.aim : me.pos;
    s.shots = shots_fired_;
    if (me.vehicle.valid()) {
        if (const NetVehicle* v = vehicle_by_entity(me.vehicle)) {
            s.vehicle = v->net_id;
            s.seat = static_cast<int8_t>(me.seat);
        }
    }
    net_->send(s);
}

void Session::manage_local_vehicle(IGame& game, const LocalPlayer& me, double now)
{
    // Forget claims the server never answered.
    for (auto it = pending_claims_.begin(); it != pending_claims_.end();) {
        if (now - it->second.sent_ms > 5000)
            it = pending_claims_.erase(it);
        else
            ++it;
    }
    if (!me.vehicle.valid() || me.seat != -1)
        return;
    NetVehicle* v = vehicle_by_entity(me.vehicle);
    if (!v) {
        const bool pending = std::any_of(pending_claims_.begin(), pending_claims_.end(),
                                         [&](const auto& kv) { return kv.second.entity == me.vehicle; });
        if (pending)
            return;
        const VehicleRead vr = game.read_vehicle(me.vehicle);
        if (!vr.ok || me.vehicle_model == 0)
            return;
        const uint32_t key = next_claim_key_++;
        pending_claims_[key] = {me.vehicle, me.vehicle_model, now};
        net_->send(VehicleClaim{kNoVehicle, key, me.vehicle_model, vr.pos, vr.rot, 0});
        return;
    }
    if (v->owner != my_id_ && now - v->last_claim_ms > 1000) {
        v->last_claim_ms = now;
        const VehicleRead vr = game.read_vehicle(me.vehicle);
        net_->send(VehicleClaim{v->net_id, 0, v->model, vr.ok ? vr.pos : v->pos, vr.ok ? vr.rot : v->rot, 0});
    }
}

// ---------------------------------------------------------------------------
// Vehicles

void Session::update_vehicles(IGame& game, const LocalPlayer& me, double now)
{
    std::vector<uint16_t> removed;
    for (auto& [id, v] : vehicles_) {
        if (v.owner == my_id_) {
            if (!v.entity.valid() || !game.entity_exists(v.entity)) {
                // Our car is gone from our world (destroyed, cleaned up): drop it for everyone.
                net_->send(VehicleRemove{v.net_id});
                v.entity = {};
                removed.push_back(id);
                continue;
            }
            const bool driving = me.vehicle == v.entity && me.seat == -1;
            if (me.vehicle == v.entity)
                v.used_by_player = true;
            // Its look: once when shared, then every 10 s while we sit in it
            // (a paint shop, mud...). One car read per tick.
            const bool look_due = !v.look_sent || (me.vehicle == v.entity && now - v.look_sent_ms > 10000);
            if (look_due && look_reads_this_tick_ < 1) {
                ++look_reads_this_tick_;
                v.look_sent_ms = now;
                if (auto look = game.read_vehicle_look(v.entity)) {
                    const bool changed = !v.look_sent || v.look_sent->items != look->items ||
                                         std::fabs(v.look_sent->dirt - look->dirt) > 0.05f;
                    if (changed) {
                        net_->send(VehicleLook{v.net_id, look->dirt, look->items});
                        v.look_sent = std::move(*look);
                    }
                } else if (!v.look_sent) {
                    v.look_sent = IGame::VehicleLook{}; // unreadable: do not retry every tick
                    v.look_sent->dirt = -1.f;
                }
            }
            // Moving cars often, parked ones rarely.
            const double interval = driving ? cfg_.send_interval_ms : v.moving ? 100.0 : 1000.0;
            if (now - v.last_state_sent_ms < interval)
                continue;
            const VehicleRead vr = game.read_vehicle(v.entity);
            if (!vr.ok)
                continue;
            VehicleState s;
            s.net_id = v.net_id;
            s.time_ms = static_cast<uint32_t>(now);
            s.pos = vr.pos;
            s.rot = vr.rot;
            s.vel = vr.vel;
            const double dt = (now - v.prev_rot_ms) / 1000.0;
            if (v.prev_rot_ms > 0 && dt > 0.001 && dt < 1.0) {
                s.ang_vel = {wrap_angle_rad(vr.rot.x - v.prev_rot.x) / static_cast<float>(dt),
                             wrap_angle_rad(vr.rot.y - v.prev_rot.y) / static_cast<float>(dt),
                             wrap_angle_rad(vr.rot.z - v.prev_rot.z) / static_cast<float>(dt)};
            }
            v.prev_rot = vr.rot;
            v.prev_rot_ms = now;
            s.flags = vr.engine_on ? 1 : 0;
            v.moving = length(vr.vel) > 0.5f;
            s.health = vr.health;
            v.pos = vr.pos;
            v.rot = vr.rot;
            v.last_state_sent_ms = now;
            net_->send(s);
            continue;
        }

        // Someone else's car.
        const auto* latest = v.buf.latest();
        const Vec3f where = latest ? latest->pos : v.pos;
        const float d = dist(where, me.pos);
        if (v.spawn == NetVehicle::Spawn::Ready && v.entity.valid() && !game.entity_exists(v.entity)) {
            v.entity = {};
            v.spawn = NetVehicle::Spawn::None;
        }
        if (d > cfg_.stream_out_m && v.entity.valid() && me.vehicle != v.entity) {
            despawn_vehicle(game, v);
            continue;
        }
        if (d < cfg_.stream_in_m && v.spawn != NetVehicle::Spawn::Ready) {
            update_vehicle_spawn(game, v, now);
            continue;
        }
        if (v.spawn != NetVehicle::Spawn::Ready || !v.entity.valid())
            continue;
        if (v.kind == kVehWorld)
            update_world_driver(game, v, now);
        if (v.look) {
            if (v.look_entity != v.entity) {        // a new copy: dress it again
                v.look_entity = v.entity;
                v.look_rounds = 3;
                v.look_next_ms = 0;
            }
            if (v.look_rounds > 0 && now >= v.look_next_ms && look_applies_this_tick_ < 2) {
                ++look_applies_this_tick_;
                const int differed = game.apply_vehicle_look(v.entity, *v.look);
                v.look_rounds = differed == 0 ? 0 : v.look_rounds - 1;
                v.look_next_ms = now + 1500;
            }
        }
        // We just took the wheel and wait for the server to confirm: leave the car alone.
        if (me.vehicle == v.entity && me.seat == -1)
            continue;

        const VehicleRead cur = game.read_vehicle(v.entity);
        if (!cur.ok)
            continue;
        auto sample = v.buf.sample(now);
        if (!sample) {
            // Parked car with no updates yet: keep it where the server says.
            if (dist(cur.pos, v.pos) > 1.5f)
                game.drive_vehicle(v.entity, v.pos, v.rot, {}, true);
            continue;
        }
        const Vec3f err = sample->pos - cur.pos;
        const float e = length(err);
        if (e > kVehTeleportDist) {
            game.drive_vehicle(v.entity, sample->pos, sample->rot, sample->vel, true);
        } else {
            Vec3f corr = err * 2.5f;
            const float c = length(corr);
            if (c > 10.f)
                corr = corr * (10.f / c);
            game.drive_vehicle(v.entity, sample->pos, sample->rot, sample->vel + corr, false);
        }
    }
    for (uint16_t id : removed)
        vehicles_.erase(id);
}

void Session::update_vehicle_spawn(IGame& game, NetVehicle& v, double now)
{
    if (now < v.retry_after_ms)
        return;
    const auto* latest = v.buf.latest();
    const Vec3f pos = latest ? latest->pos : v.pos;
    const Vec3f rot = latest ? latest->rot : v.rot;
    // Every car of ours, and the one we sit in, is never taken for this one.
    auto taken = [&] {
        std::vector<EntityRef> exclude;
        for (const auto& [id, o] : vehicles_)
            if (o.entity.valid())
                exclude.push_back(o.entity);
        for (const auto& [key, c] : pending_claims_)
            exclude.push_back(c.entity);
        const LocalPlayer me = game.read_local();
        if (me.vehicle.valid())
            exclude.push_back(me.vehicle);
        return exclude;
    };
    // The copy may already be standing there: one we asked for that showed up
    // late, or ours whose handle we lost. Take it instead of making another,
    // so a car is never stacked on top of its own copy.
    auto adopt = [&](float radius) {
        const EntityRef e = game.find_new_vehicle(v.model, pos, radius, taken());
        if (!e.valid())
            return false;
        v.entity = e;
        v.spawn = NetVehicle::Spawn::Ready;
        v.spawn_failures = 0;
        game.setup_remote_vehicle(e);
        game.release_model(v.model);
        game.drive_vehicle(e, pos, rot, latest ? latest->vel : Vec3f{}, true);
        return true;
    };
    auto fail = [&](const std::string& why) {
        ++v.spawn_failures;
        v.spawn = NetVehicle::Spawn::None;
        v.retry_after_ms = now + 3000.0 * std::min(v.spawn_failures, 5);
        game.release_model(v.model);
        log(game, LogLevel::Warn, "could not create vehicle " + std::to_string(v.net_id) + ": " + why);
    };
    switch (v.spawn) {
    case NetVehicle::Spawn::None: {
        // A few at a time, so a street full of shared traffic doesn't stall the game.
        int busy = 0;
        for (const auto& [id, o] : vehicles_)
            if (o.spawn == NetVehicle::Spawn::WaitModel || o.spawn == NetVehicle::Spawn::Requested)
                ++busy;
        if (busy >= 3)
            return;
    }
        if (v.created_count > 0 && adopt(6.f)) {
            log(game, LogLevel::Info, "vehicle " + std::to_string(v.net_id) + " taken back (it was already there)");
            return;
        }
        // Safety net: never keep making copies of the same car.
        if (v.created_count >= 3 && now - v.first_created_ms < 60000.0) {
            v.retry_after_ms = v.first_created_ms + 60000.0;
            log(game, LogLevel::Warn, "vehicle " + std::to_string(v.net_id) + ": too many copies, waiting 1 minute");
            return;
        }
        if (!game.model_valid(v.model)) {
            v.retry_after_ms = now + 60000;
            log(game, LogLevel::Warn, "vehicle model unknown in this game");
            return;
        }
        game.request_model(v.model);
        v.spawn = NetVehicle::Spawn::WaitModel;
        v.spawn_started_ms = now;
        break;
    case NetVehicle::Spawn::WaitModel: {
        if (now - v.spawn_started_ms > kSpawnModelTimeoutMs)
            return fail("the model did not load");
        if (!game.model_loaded(v.model))
            return;
        const Vec3f at = pos + Vec3f{0.f, 0.f, 0.5f};
        const int rc = game.request_vehicle(v.model, at, rot.z);
        if (rc == 0)
            return;
        if (rc < 0)
            return fail("the game refused the request");
        if (v.created_count == 0 || now - v.first_created_ms >= 60000.0) {
            v.created_count = 0;
            v.first_created_ms = now;
        }
        ++v.created_count;
        v.spawn = NetVehicle::Spawn::Requested;
        v.spawn_requested_ms = now;
        break;
    }
    case NetVehicle::Spawn::Requested: {
        if (now - v.spawn_requested_ms > kSpawnFindTimeoutMs) {
            if (adopt(15.f)) // it did appear, a bit further away
                return;
            return fail("it did not appear");
        }
        const EntityRef e = game.find_new_vehicle(v.model, pos, 8.f, taken());
        if (!e.valid())
            return;
        v.entity = e;
        v.spawn = NetVehicle::Spawn::Ready;
        v.spawn_failures = 0;
        game.setup_remote_vehicle(e);
        game.release_model(v.model);
        game.drive_vehicle(e, pos, rot, latest ? latest->vel : Vec3f{}, true);
        log(game, LogLevel::Info, "vehicle " + std::to_string(v.net_id) + " created");
        break;
    }
    case NetVehicle::Spawn::Ready:
        break;
    }
}

void Session::despawn_vehicle(IGame& game, NetVehicle& v)
{
    if (v.driver.valid()) {
        if (game.entity_exists(v.driver))
            game.delete_entity(v.driver, false);
        v.driver = {};
    }
    v.driver_spawn = NetVehicle::DriverSpawn::None;
    if (v.entity.valid() && !v.local_origin && game.entity_exists(v.entity)) {
        const LocalPlayer me = game.read_local();
        if (me.vehicle == v.entity) {
            // We sit in it: keep the car, just stop syncing it.
        } else {
            for (auto& [id, r] : remotes_)
                if (r.ped.valid() && game.ped_vehicle(r.ped) == v.entity)
                    game.ped_leave_vehicle_now(r.ped);
            game.delete_entity(v.entity, true);
        }
    }
    v.entity = {};
    v.spawn = NetVehicle::Spawn::None;
}

// ---------------------------------------------------------------------------
// Remote players

void Session::update_remotes(IGame& game, const LocalPlayer& me, double now)
{
    for (auto& [id, r] : remotes_) {
        auto sample = r.buf.sample(now);
        if (!sample) {
            r.distance = -1.f;
            continue;
        }
        r.distance = dist(sample->pos, me.pos);
        if (r.spawn == Remote::Spawn::Ready && (!r.ped.valid() || !game.entity_exists(r.ped))) {
            log(game, LogLevel::Warn, "the ped of " + r.name + " disappeared; creating it again");
            if (r.pose_on)
                game.set_copy_pose(r.ped, nullptr);
            r.pose_on = false;
            r.ped = {};
            r.spawn = Remote::Spawn::None;
        }
        if (cfg_.map_blips && !blips_disabled_slow_) {
            Vec3f at = sample->pos;
            if (r.spawn == Remote::Spawn::Ready && r.ped.valid()) {
                const Vec3f p = game.entity_pos(r.ped);
                if (finite(p))
                    at = p;
            }
            update_blip(game, r, at, now);
        } else if (r.blip != 0) {
            remove_blip(game, r);
        }
        if (r.distance > cfg_.stream_out_m) {
            if (r.ped.valid())
                despawn_remote(game, r);
            continue;
        }
        if (r.spawn != Remote::Spawn::Ready) {
            if (r.distance < cfg_.stream_in_m)
                update_remote_spawn(game, r, *sample, now);
            continue;
        }
        update_remote_motion(game, r, *sample, now);
        update_fight(game, r, *sample, now);
        update_hands(game, r, *sample, me, now);
        update_pose(game, r, now);
        update_dress(game, r, now);
        update_body(game, r, now);
    }
}

void Session::update_remote_spawn(IGame& game, Remote& r, const PlayerState& s, double now)
{
    if (now < r.retry_after_ms)
        return;
    auto fail = [&](const std::string& why) {
        ++r.spawn_failures;
        if (r.model == s.model && r.model != chosen_ped_model_)
            ++r.player_model_failures;   // after two, back to the placeholder model
        r.spawn = Remote::Spawn::None;
        r.retry_after_ms = now + 3000.0 * std::min(r.spawn_failures, 5);
        if (r.model)
            game.release_model(r.model);
        if (r.spawn_failures >= 3 && r.model == chosen_ped_model_) {
            // Try another placeholder next time.
            auto& fb = cfg_.fallback_ped_models;
            auto it = std::find(fb.begin(), fb.end(), chosen_ped_model_);
            const std::size_t idx = it == fb.end() ? 0 : static_cast<std::size_t>(it - fb.begin()) + 1;
            if (idx < fb.size())
                chosen_ped_model_ = fb[idx];
        }
        log(game, LogLevel::Warn, "could not create the ped of " + r.name + ": " + why);
    };
    switch (r.spawn) {
    case Remote::Spawn::None:
        r.model = 0;
        if (cfg_.use_player_model && s.model != 0 && r.player_model_failures < 2 && game.model_valid(s.model))
            r.model = s.model;
        if (r.model == 0)
            r.model = copy_model_for(game, r);
        if (r.model == 0)
            r.model = pick_ped_model(game);
        if (r.model == 0) {
            r.retry_after_ms = now + 30000;
            return;
        }
        game.request_model(r.model);
        r.spawn = Remote::Spawn::WaitModel;
        r.spawn_started_ms = now;
        break;
    case Remote::Spawn::WaitModel: {
        if (now - r.spawn_started_ms > kSpawnModelTimeoutMs)
            return fail("the model did not load");
        if (!game.model_loaded(r.model))
            return;
        Vec3f at = s.pos;
        if (s.vehicle == kNoVehicle)
            at.z += ground_fix(game, r, s, now);
        const int rc = game.request_ped(r.model, at, s.heading);
        if (rc == 0)
            return;
        if (rc < 0)
            return fail("the game refused the request");
        r.spawn = Remote::Spawn::Requested;
        r.spawn_requested_ms = now;
        r.spawn_pos = at;
        break;
    }
    case Remote::Spawn::Requested: {
        if (now - r.spawn_requested_ms > kSpawnFindTimeoutMs)
            return fail("it did not appear");
        const LocalPlayer me = game.read_local();
        const EntityRef ped = game.find_new_ped(r.model, r.spawn_pos, 4.f, known_entities(me));
        if (!ped.valid())
            return;
        r.ped = ped;
        r.spawn = Remote::Spawn::Ready;
        r.spawn_failures = 0;
        r.standing = false;
        r.last_task_ms = -1e9;
        r.last_blend = -1.f;
        game.setup_remote_ped(ped);
        r.hittable = false;
        r.was_ragdoll = false;
        game.release_model(r.model);
        game.ped_teleport(ped, r.spawn_pos, s.heading);
        log(game, LogLevel::Info, "ped of " + r.name + " created");
        break;
    }
    case Remote::Spawn::Ready:
        break;
    }
}

// The height a player reports can be off on our side: another build of the
// map streamed in, a test bot walking a flat circle over hills... A copy put
// under the ground falls forever (and drags the frame rate down), one put in
// the air floats. On foot, the copy's target height is moved onto our ground
// when they differ by more than a little. Checked twice a second.
float Session::ground_fix(IGame& game, Remote& r, const PlayerState& s, double now)
{
    if ((s.flags & (kPfJumping | kPfRagdoll)) || std::fabs(s.vel.z) > 2.0f) {
        r.ground_dz = 0.f;
        return 0.f;
    }
    if (now < r.ground_next_ms)
        return r.ground_dz;
    r.ground_next_ms = now + 500;
    // Ground under the feet (from just above the head: a ceiling is not ground).
    auto g = game.ground_z(s.pos + Vec3f{0.f, 0.f, 1.5f});
    if (!g || s.pos.z - *g > 30.f) {
        // Nothing below: the reported spot is under our ground. Look from high up.
        g = game.ground_z(s.pos + Vec3f{0.f, 0.f, 80.f});
        if (!g || *g < s.pos.z)
            g.reset();
    }
    float dz = 0.f;
    if (g) {
        dz = *g - s.pos.z;
        if (std::fabs(dz) < 0.7f)   // close enough: stairs, slopes, the ped's own feet
            dz = 0.f;
    }
    r.ground_dz = dz;
    return dz;
}

void Session::update_remote_motion(IGame& game, Remote& r, const PlayerState& s_in, double now)
{
    PlayerState s = s_in;
    if (s.vehicle == kNoVehicle)
        s.pos.z += ground_fix(game, r, s_in, now);
    // In a vehicle: seat the ped in our copy of that vehicle.
    if (s.vehicle != kNoVehicle) {
        auto vit = vehicles_.find(s.vehicle);
        if (vit != vehicles_.end() && vit->second.entity.valid() &&
            vit->second.spawn == NetVehicle::Spawn::Ready) {
            if (game.ped_vehicle(r.ped) != vit->second.entity && now - r.last_seat_try_ms > kSeatRetryMs) {
                r.last_seat_try_ms = now;
                game.ped_put_in_vehicle(r.ped, vit->second.entity, s.seat);
            }
            r.standing = false;
            r.last_target = s.pos;
            return;
        }
        // The car is not here yet: keep the ped close to where the player is.
    }
    if (game.ped_vehicle(r.ped).valid()) {
        game.ped_leave_vehicle_now(r.ped);
        game.ped_teleport(r.ped, s.pos, s.heading);
        r.standing = false;
        r.last_task_ms = -1e9;
        return;
    }

    const Vec3f cur = game.entity_pos(r.ped);
    const float err = length(s.pos - cur);
    if (s.flags & kPfRagdoll) {
        // Knocked down: let the copy fall on its own, unless it drifted far.
        if (finite(cur) && err <= kPedTeleportDist) {
            r.standing = false;
            r.last_task_ms = -1e9;
            return;
        }
    }
    if (!finite(cur) || err > kPedTeleportDist) {
        game.ped_teleport(r.ped, s.pos, s.heading);
        r.standing = false;
        r.last_task_ms = -1e9;
        r.last_target = s.pos;
        return;
    }

    if (r.fighting && err < 3.f)
        return;     // the fight task moves it
    const float speed = length2d(s.vel);
    if (speed > 0.3f) {
        float blend = 1.f;
        if ((s.flags & kPfSprinting) || speed > 6.0f)
            blend = 3.f;
        else if ((s.flags & kPfRunning) || speed > 2.6f)
            blend = 2.f;
        // Aim a bit ahead so the ped does not stop between updates.
        const Vec3f target = s.pos + s.vel * 0.6f;
        const bool retarget = dist(target, r.last_target) > 0.75f || blend != r.last_blend;
        if (r.standing || (retarget && now - r.last_task_ms >= kRetaskIntervalMs)) {
            game.ped_go_to(r.ped, target, blend, s.heading);
            r.last_task_ms = now;
            r.last_target = target;
            r.last_blend = blend;
            r.standing = false;
        }
    } else if (err > 0.6f) {
        if (r.standing || dist(s.pos, r.last_target) > 0.3f || now - r.last_task_ms > 1000) {
            game.ped_go_to(r.ped, s.pos, 1.f, s.heading);
            r.last_task_ms = now;
            r.last_target = s.pos;
            r.last_blend = 1.f;
            r.standing = false;
        }
    } else if (!r.standing) {
        game.ped_stand_still(r.ped, s.heading);
        r.standing = true;
        r.last_target = s.pos;
    }
}

// ---------------------------------------------------------------------------
// Fights and passengers

void Session::update_fight(IGame& game, Remote& r, const PlayerState& s, double now)
{
    if (!r.ped.valid())
        return;
    // They were knocked down on their PC: knock our copy down too.
    const bool ragdoll = (s.flags & kPfRagdoll) != 0;
    if (ragdoll && !r.was_ragdoll && s.vehicle == kNoVehicle)
        game.ped_ragdoll(r.ped, 1500);
    r.was_ragdoll = ragdoll;

    if (!r.hittable) {
        game.make_hittable(r.ped);
        r.hittable = true;
        return;
    }
    const int dmg = game.hit_by_local_player(r.ped);
    if (dmg <= 0 || (s.flags & kPfDead))
        return;
    if (now - r.last_hit_sent_ms < 200)
        return;
    const LocalPlayer me = game.read_local();
    // Running them over already works by itself (the copy is pushed, their
    // PC sees the car): only shots count from inside a car.
    if (me.valid && me.vehicle.valid() && dmg < 25)
        return;
    if (dmg < 25)
        last_melee_hit_ms_ = now;
    r.hit_combo = now - r.last_hit_sent_ms < 2500 ? r.hit_combo + 1 : 1;
    r.last_hit_sent_ms = now;
    PlayerHit h;
    h.target = r.id;
    h.damage = static_cast<uint8_t>(std::clamp(dmg, 1, 100));
    const bool shot = dmg >= 25;
    if (shot)
        h.flags |= kHitShot;
    // Every third punch in a row, or a heavy blow, puts them on the floor.
    if (dmg >= 20 || (!shot && r.hit_combo % 3 == 0))
        h.flags |= kHitKnockDown;
    h.from = me.valid ? me.pos : Vec3f{};
    net_->send(h);
}

// What the other player does with their hands, on their copy: the weapon in
// hand, facing where they aim, their shots (seen, harmless here), and a fist
// fight against us while they hit us.
void Session::update_hands(IGame& game, Remote& r, const PlayerState& s, const LocalPlayer& me, double now)
{
    if (!r.ped.valid() || s.vehicle != kNoVehicle || (s.flags & (kPfDead | kPfRagdoll)))
        return;
    if ((!r.weapon_known || s.weapon != r.weapon_held) && now >= r.weapon_retry_ms) {
        const int res = game.ped_hold_weapon(r.ped, s.weapon);
        if (res > 0) {
            r.weapon_held = s.weapon;
            r.weapon_known = true;
        } else {
            r.weapon_retry_ms = now + (res < 0 ? 10000 : 700);
        }
    }
    // Shots: the count went up since the last look.
    if (!r.shots_init) {
        r.shots_seen = s.shots;
        r.shots_init = true;
    }
    const uint8_t fired = static_cast<uint8_t>(s.shots - r.shots_seen);
    r.shots_seen = s.shots;
    for (int i = 0; i < std::min<int>(fired, 3); ++i)
        game.ped_show_shot(r.ped, s.aim, s.weapon);
    // Fists against us.
    const bool melee = !r.pose_on && (s.action & kActMelee) && me.ped.valid() && r.distance >= 0.f && r.distance < 6.f;
    if (melee) {
        if (!r.fighting)
            game.ped_fight(r.ped, me.ped, true);
        r.fighting = true;
        r.fight_until_ms = now + 1500;
    } else if (r.fighting && now > r.fight_until_ms) {
        game.ped_fight(r.ped, me.ped, false);
        r.fighting = false;
        r.standing = false;
        r.last_task_ms = -1e9;
    }
    // Aiming while standing: turn to where they aim.
    if (!r.fighting && (s.action & (kActAiming | kActShooting)) && length2d(s.vel) < 0.3f && now - r.last_face_ms > 250) {
        const Vec3f d = s.aim - s.pos;
        if (length2d(d) > 0.5f) {
            game.ped_stand_still(r.ped, std::atan2(-d.x, d.y));
            r.standing = true;
            r.last_face_ms = now;
        }
    }
}

// Our body pose, ~22 times a second, only while someone is near enough to see it.
void Session::send_local_pose(IGame& game, double now)
{
    if (!game.pose_supported())
        return;
    auto pose = game.read_local_pose();   // also keeps the capture going
    if (!pose || now - last_pose_sent_ms_ < kPoseSendMs)
        return;
    const bool someone_near = std::any_of(remotes_.begin(), remotes_.end(), [](const auto& kv) {
        return kv.second.distance >= 0.f && kv.second.distance < kPoseRangeM;
    });
    if (!someone_near)
        return;
    last_pose_sent_ms_ = now;
    PoseState p;
    p.time_ms = static_cast<uint32_t>(now);
    p.rig = pose->rig;
    p.bones = std::move(pose->bones);
    if (p.bones.size() > kMaxPoseBones)
        p.bones.resize(kMaxPoseBones);
    net_->send(p);
}

// Their pose on our copy: between the two latest poses, one step behind,
// so it moves smoothly between packets.
void Session::update_pose(IGame& game, Remote& r, double now)
{
    const bool fresh = r.pose_last && now - r.pose_last_ms < kPoseStaleMs;
    if (!fresh || !r.ped.valid()) {
        if (r.pose_on && r.ped.valid())
            game.set_copy_pose(r.ped, nullptr);
        r.pose_on = false;
        return;
    }
    IGame::Pose out = *r.pose_last;
    if (r.pose_prev && r.pose_prev->rig == r.pose_last->rig && r.pose_last_ms > r.pose_prev_ms) {
        const double span = std::max(10.0, r.pose_last_ms - r.pose_prev_ms);
        const float t = static_cast<float>(std::clamp((now - r.pose_last_ms) / span, 0.0, 1.0));
        const auto& prev = r.pose_prev->bones;
        std::size_t j = 0;
        for (auto& b : out.bones) {
            // both lists are in bone order: walk them together
            while (j < prev.size() && prev[j].index < b.index)
                ++j;
            if (j >= prev.size() || prev[j].index != b.index)
                continue;
            const PoseBone& a = prev[j];
            float dot = 0.f;
            for (int k = 0; k < 4; ++k)
                dot += a.q[k] * b.q[k];
            const float sgn = dot < 0.f ? -1.f : 1.f;
            float q[4], n = 0.f;
            for (int k = 0; k < 4; ++k) {
                q[k] = a.q[k] * sgn + (b.q[k] - a.q[k] * sgn) * t;
                n += q[k] * q[k];
            }
            n = std::sqrt(n);
            if (n > 1e-6f)
                for (int k = 0; k < 4; ++k)
                    b.q[k] = q[k] / n;
            if (a.has_pos && b.has_pos)
                for (int k = 0; k < 3; ++k)
                    b.p[k] = a.p[k] + (b.p[k] - a.p[k]) * t;
        }
    }
    game.set_copy_pose(r.ped, &out);
    r.pose_on = true;
}

void Session::on_player_hit(IGame& game, const PlayerHit& h)
{
    if (h.target != my_id_)
        return;
    EntityRef attacker;
    std::string who = "?";
    if (auto it = remotes_.find(h.attacker); it != remotes_.end()) {
        attacker = it->second.ped;
        who = it->second.name;
    }
    game.take_hit(h.damage, attacker, (h.flags & kHitKnockDown) != 0);
    log(game, LogLevel::Info, "hit by " + who + " (" + std::to_string(h.damage) +
                                  ((h.flags & kHitKnockDown) ? ", knocked down)" : ")"));
}

// The game would pull the other player's copy out of the driver seat (or do
// nothing): when we head for the wheel of a car another player drives, go
// for a free passenger seat instead.
void Session::update_passenger_entry(IGame& game, const LocalPlayer& me, double now)
{
    if (me.vehicle.valid() || !me.ped.valid())
        return;
    if (now - last_seat_redirect_ms_ < 3000)
        return;
    const EntityRef target = game.vehicle_ped_is_entering(me.ped);
    if (!target.valid())
        return;
    const NetVehicle* v = vehicle_by_entity(target);
    if (!v || v->owner == my_id_)
        return;
    const int seat = game.seat_ped_is_entering(me.ped);
    if (seat >= 0)
        return;     // already going for a passenger seat
    bool driven = false;
    uint32_t taken = 0;  // passenger seats other players use
    for (const auto& [id, r] : remotes_) {
        const PlayerState* s = r.buf.latest();
        if (!s || s->vehicle != v->net_id)
            continue;
        if (s->seat == -1)
            driven = true;
        else if (s->seat >= 0 && s->seat < 32)
            taken |= 1u << s->seat;
    }
    if (!driven)
        return;     // nobody at the wheel: take it (the car becomes ours)
    int free_seat = 0;
    while (free_seat < 3 && (taken & (1u << free_seat)))
        ++free_seat;
    last_seat_redirect_ms_ = now;
    game.ped_enter_vehicle(me.ped, target, free_seat);
    log(game, LogLevel::Info, "getting in vehicle " + std::to_string(v->net_id) + " as a passenger (seat " +
                                  std::to_string(free_seat) + ")");
}

void Session::despawn_remote(IGame& game, Remote& r)
{
    if (r.pose_on && r.ped.valid())
        game.set_copy_pose(r.ped, nullptr);
    r.pose_on = false;
    stop_dress(game, r);
    clear_body(game, r);
    r.dressed = false;
    if (r.ped.valid() && game.entity_exists(r.ped)) {
        if (game.ped_vehicle(r.ped).valid())
            game.ped_leave_vehicle_now(r.ped);
        game.delete_entity(r.ped, false);
    }
    r.ped = {};
    r.spawn = Remote::Spawn::None;
}

// ---------------------------------------------------------------------------
// Bodies (Modmee)

uint64_t Session::copy_model_for(IGame& game, Remote& r)
{
    if (cfg_.copy_models.empty() || r.spawn_failures >= 2)   // that model would not spawn: the usual one instead
        return 0;
    const int n = static_cast<int>(std::min<std::size_t>(cfg_.copy_models.size(), 32));
    auto usable = [&](int i) { return !(r.copy_bad & (1u << i)) && game.model_valid(cfg_.copy_models[static_cast<std::size_t>(i)]); };
    if (r.copy_slot < 0 || r.copy_slot >= n || !usable(r.copy_slot)) {
        // The first free model, counted on this PC: the first player you see
        // gets the first one, whatever their id on the server.
        r.copy_slot = -1;
        for (int pass = 0; pass < 2 && r.copy_slot < 0; ++pass)
            for (int i = 0; i < n && r.copy_slot < 0; ++i) {
                if (!usable(i))
                    continue;
                const bool used = std::any_of(remotes_.begin(), remotes_.end(), [&](const auto& kv) {
                    return kv.second.id != r.id && kv.second.copy_slot == i;
                });
                if (!used || pass == 1) // all taken: share one
                    r.copy_slot = i;
            }
    }
    return r.copy_slot >= 0 ? cfg_.copy_models[static_cast<std::size_t>(r.copy_slot)] : 0;
}

void Session::send_local_body(IGame& game, double now)
{
    if (!cfg_.sync_bodies || now < next_body_read_ms_)
        return;
    next_body_read_ms_ = now + 2000;
    auto text = game.read_body();
    if (!modmee_logged_) {
        modmee_logged_ = true;
        log(game, LogLevel::Info, text ? "Modmee for vimp found: bodies are synced"
                                       : "Modmee for vimp not found: only outfits are synced");
    }
    if (!text)
        return;
    if (*text != my_body_candidate_) {   // two reads in a row must agree (a slider being dragged)
        my_body_candidate_ = *text;
        next_body_read_ms_ = now + 700;
        return;
    }
    if (body_sent_ && *text == my_body_)
        return;
    my_body_ = *text;
    body_sent_ = true;
    net_->send(Body{kNoPlayer, ++my_body_rev_, my_body_});
    log(game, LogLevel::Info, "my body sent (" + std::to_string(my_body_.size()) + " bytes)");
}

void Session::update_body(IGame& game, Remote& r, double now)
{
    if (!cfg_.sync_bodies || r.body.empty() || r.spawn != Remote::Spawn::Ready || !r.ped.valid() || now < r.body_next_ms)
        return;
    r.body_next_ms = now + 5000;   // Modmee keeps it 15 s per call
    if (r.body_model && r.body_model != r.model)
        game.clear_model_body(r.body_model);
    if (game.set_model_body(r.model, r.body))
        r.body_model = r.model;
}

void Session::clear_body(IGame& game, Remote& r)
{
    if (r.body_model)
        game.clear_model_body(r.body_model);
    r.body_model = 0;
    r.body_next_ms = 0;
}

// ---------------------------------------------------------------------------
// Looks (outfits)

void Session::send_local_outfit(IGame& game, const LocalPlayer& me, double now)
{
    if (!cfg_.sync_outfits || now < next_outfit_read_ms_ || !game.outfit_supported())
        return;
    next_outfit_read_ms_ = now + outfit_read_interval_ms_;
    const double t0 = now_ms_f();
    auto items = game.read_outfit(me.ped);
    const double read_ms = now_ms_f() - t0;
    if (read_ms > 15.0 && outfit_read_interval_ms_ < 15000) {
        outfit_read_interval_ms_ = 15000;
        log(game, LogLevel::Warn, "reading the outfit took " + std::to_string(static_cast<int>(read_ms)) +
                                      " ms: reading it every 15 s instead of every 2 s");
    }
    if (!items || items->empty())
        return;
    std::sort(items->begin(), items->end());
    if (items->size() > kMaxOutfitItems)
        items->resize(kMaxOutfitItems);
    // Send a look only once two reads in a row agree, so a change in progress
    // (the game swaps pieces over a few frames) is not sent half done.
    if (*items != my_outfit_candidate_) {
        my_outfit_candidate_ = *items;
        next_outfit_read_ms_ = now + 500;
        return;
    }
    if (outfit_sent_ && *items == my_outfit_)
        return;
    my_outfit_ = *items;
    outfit_sent_ = true;
    ++my_outfit_rev_;
    net_->send(Appearance{kNoPlayer, my_outfit_rev_, me.model, my_outfit_});
    log(game, LogLevel::Info,
        "my outfit: " + std::to_string(my_outfit_.size()) + " items sent (version " +
            std::to_string(my_outfit_rev_) + ")");
}

void Session::update_dress(IGame& game, Remote& r, double now)
{
    if (!cfg_.sync_outfits || !r.has_outfit || !r.ped.valid())
        return;
    if (r.dress_job < 0) {
        if (r.dressed && r.dressed_rev == r.outfit_rev)
            return;
        if (now < r.dress_retry_ms || r.dress_failures >= 4)
            return;
        int refused = 0;
        r.dress_job = game.outfit_begin(r.outfit, refused);
        r.dress_started_ms = now;
        r.dressed_rev = r.outfit_rev;
        if (refused > 0)
            log(game, LogLevel::Warn,
                "outfit of " + r.name + ": the game refused " + std::to_string(refused) + " of " +
                    std::to_string(r.outfit.size()) + " items");
        if (r.dress_job < 0) {
            ++r.dress_failures;
            r.dress_retry_ms = now + 3000.0 * r.dress_failures;
            log(game, LogLevel::Warn, "could not start dressing " + r.name);
        }
        return;
    }
    const int st = game.outfit_poll(r.dress_job, r.ped);
    if (st == 0 && now - r.dress_started_ms < kDressTimeoutMs)
        return;
    game.outfit_end(r.dress_job);
    r.dress_job = -1;
    if (st == 1) {
        r.dressed = true;
        r.dress_failures = 0;
        log(game, LogLevel::Info, "copy of " + r.name + " dressed in their outfit");
    } else {
        ++r.dress_failures;
        r.dress_retry_ms = now + 3000.0 * r.dress_failures;
        log(game, LogLevel::Warn,
            std::string("could not dress ") + r.name + (st == 0 ? " (took too long)" : " (the game refused)"));
        if (r.dress_failures >= 4 && r.copy_slot >= 0 &&
            r.model == cfg_.copy_models[static_cast<std::size_t>(r.copy_slot)]) {
            // This model won't wear it: build the copy again from the next one.
            r.copy_bad |= 1u << r.copy_slot;
            r.copy_slot = -1;
            r.dress_failures = 0;
            r.dress_retry_ms = 0;
            log(game, LogLevel::Warn, "the copy of " + r.name + " can't be dressed: trying another model");
            despawn_remote(game, r);
        }
    }
}

void Session::stop_dress(IGame& game, Remote& r)
{
    if (r.dress_job >= 0)
        game.outfit_end(r.dress_job);
    r.dress_job = -1;
}

void Session::update_blip(IGame& game, Remote& r, Vec3f pos, double now)
{
    if (!finite(pos))
        return;
    if (r.blip == 0) {
        if (now < r.blip_retry_ms)
            return;
        const double t0 = now_ms_f();
        r.blip = game.blip_create(pos);
        const double ms = now_ms_f() - t0;
        perf_add("create blip", ms);
        r.blip_pos = pos;
        r.blip_next_move_ms = now + 250;
        if (ms > 50.0)
            log(game, LogLevel::Warn, "creating the map blip took " + std::to_string(static_cast<int>(ms)) + " ms");
        if (r.blip == 0) {
            r.blip_retry_ms = now + 5000;
            log(game, LogLevel::Warn, "could not create the map blip for " + r.name);
        } else {
            log(game, LogLevel::Info, "map blip for " + r.name);
        }
        return;
    }
    // Move the dot at most 4 times a second and only when it really moved.
    if (now < r.blip_next_move_ms || dist(pos, r.blip_pos) < 1.5f)
        return;
    r.blip_next_move_ms = now + 250;
    r.blip_pos = pos;
    const double t0 = now_ms_f();
    game.blip_move(r.blip, pos);
    const double ms = now_ms_f() - t0;
    perf_add("map blip", ms);
    if (ms > 20.0) {
        // The game took too long to move a map dot: turn the dots off instead of
        // dropping frames (seen as 1-3 fps with 0.2.0 on some setups).
        blips_disabled_slow_ = true;
        for (auto& [id, other] : remotes_)
            remove_blip(game, other);
        log(game, LogLevel::Warn,
            "moving the map blip took " + std::to_string(static_cast<int>(ms)) +
                " ms: turning map blips off so the game doesn't stutter");
    }
}

void Session::remove_blip(IGame& game, Remote& r)
{
    if (r.blip != 0)
        game.blip_remove(r.blip);
    r.blip = 0;
}

// ---------------------------------------------------------------------------
// World, name tags

void Session::sync_world(IGame& game, double now)
{
    if (!cfg_.sync_world)
        return;
    if (pending_world_) {
        const WorldState target = *pending_world_;
        pending_world_.reset();
        if (auto cur = game.read_world()) {
            const bool clock = clock_diff_minutes(*cur, target) > 2;
            const bool weather = cur->weather_next != target.weather_next && target.weather_next != 0;
            if (clock || weather)
                game.apply_world(target, clock, weather);
        } else {
            game.apply_world(target, true, target.weather_next != 0);
        }
    }
    // Everyone reports; the server only keeps the world authority's (the first player, usually the host).
    if (now - last_world_send_ms_ >= kWorldSendMs) {
        last_world_send_ms_ = now;
        if (auto w = game.read_world())
            net_->send(*w);
    }
}

void Session::build_name_tags(IGame& game, const LocalPlayer& me)
{
    name_tags_.clear();
    for (const auto& [id, r] : remotes_) {
        if (r.spawn != Remote::Spawn::Ready || !r.ped.valid())
            continue;
        const Vec3f p = game.entity_pos(r.ped);
        const float d = dist(p, me.pos);
        if (!finite(p) || d > kNameTagRange)
            continue;
        if (auto sp = game.world_to_screen(p + Vec3f{0.f, 0.f, 1.1f}))
            name_tags_.push_back({*sp, r.name, d});
    }
}

} // namespace vimp
