// vimp-bot: a fake player for testing with a single PC. It connects like the game
// plugin does and follows you along your own path, or walks, runs or drives
// in circles.
//
//   vimp-bot --host 127.0.0.1 --mode walk
//   vimp-bot --lan                 (finds the server on the LAN by itself)
//
// By default it follows the first real player it sees, replaying that
// player's own movement a couple of seconds late (on foot or by car), so it
// only goes where a real player went: no walking through walls or floating.
// In chat: "!follow" makes it follow you, "!come" moves its circle to you,
// "!walk" / "!run" / "!drive" switch to the circle modes. It also dresses
// like the first player whose look it receives ("!outfit" copies yours
// again), so the look sync can be tested alone. Every command also has a
// Spanish spelling (!seguime, !ven, !caminar, !correr, !manejar, !ropa), and
// the bot answers in the language of the command.
#include "vimp/discovery.hpp"
#include "vimp/interp.hpp"
#include "vimp/net.hpp"
#include "vimp/proto.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <csignal>
#include <deque>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <numbers>
#include <optional>
#include <string>
#include <thread>

namespace {

std::atomic<bool> g_quit{false};
void on_signal(int) { g_quit = true; }

enum class Mode { Follow, Walk, Run, Drive };

const char* mode_name(Mode m)
{
    switch (m) {
    case Mode::Follow: return "follow";
    case Mode::Walk: return "walk";
    case Mode::Run: return "run";
    case Mode::Drive: return "drive";
    }
    return "?";
}

float speed_for(Mode m)
{
    switch (m) {
    case Mode::Follow:
    case Mode::Walk: return 1.4f;
    case Mode::Run: return 5.0f;
    case Mode::Drive: return 14.0f;
    }
    return 1.f;
}

// Game convention: forward = (-sin h, cos h).
float heading_from_dir(float dx, float dy) { return std::atan2(-dx, dy); }

void usage()
{
    std::puts(
        "vimp-bot [options]\n"
        "  --host IP        server (default 127.0.0.1)\n"
        "  --port N         port (7777)\n"
        "  --lan            find the server on the LAN\n"
        "  --name TEXT      name (Bot)\n"
        "  --mode M         follow | walk | run | drive (follow)\n"
        "  --delay S        seconds behind when following (2.5)\n"
        "  --radius M       circle radius in metres (6, or 25 when driving)\n"
        "  --center X Y Z   fixed circle centre (otherwise near the first player)\n"
        "  --vehicle 0xHASH car model for --mode drive\n"
        "  --seconds N      quit after N seconds (0 = never)");
}

} // namespace

int main(int argc, char** argv)
{
    std::string host = "127.0.0.1";
    uint16_t port = vimp::kDefaultPort;
    bool lan = false;
    std::string name = "Bot";
    Mode mode = Mode::Follow;
    double follow_delay_ms = 2500.0;
    float radius = -1.f;
    std::optional<vimp::Vec3f> fixed_center;
    uint64_t vehicle_model = 0xBF0A70C52349C98FULL; // four-door sedan (VISE cookbook example)
    double run_seconds = 0;

    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        auto next = [&]() -> std::string { return i + 1 < argc ? argv[++i] : std::string(); };
        if (a == "--host")
            host = next();
        else if (a == "--port")
            port = static_cast<uint16_t>(std::atoi(next().c_str()));
        else if (a == "--lan")
            lan = true;
        else if (a == "--name")
            name = next();
        else if (a == "--mode") {
            const auto m = next();
            mode = m == "run"     ? Mode::Run
                   : m == "drive" ? Mode::Drive
                   : m == "walk"  ? Mode::Walk
                                  : Mode::Follow;
        } else if (a == "--radius")
            radius = static_cast<float>(std::atof(next().c_str()));
        else if (a == "--center") {
            vimp::Vec3f c;
            c.x = static_cast<float>(std::atof(next().c_str()));
            c.y = static_cast<float>(std::atof(next().c_str()));
            c.z = static_cast<float>(std::atof(next().c_str()));
            fixed_center = c;
        } else if (a == "--vehicle")
            vehicle_model = std::strtoull(next().c_str(), nullptr, 0);
        else if (a == "--delay")
            follow_delay_ms = std::atof(next().c_str()) * 1000.0;
        else if (a == "--seconds")
            run_seconds = std::atof(next().c_str());
        else {
            usage();
            return a == "--help" || a == "-h" ? 0 : 2;
        }
    }

    std::signal(SIGINT, on_signal);
    std::signal(SIGTERM, on_signal);

    if (lan) {
        std::puts("searching for servers on the LAN...");
        auto found = vimp::discover_lan_servers(1500);
        if (found.empty()) {
            std::puts("no server found on the LAN");
            return 1;
        }
        host = found.front().address;
        port = found.front().port;
        std::printf("found '%s' at %s:%u\n", found.front().name.c_str(), host.c_str(), port);
    }

    vimp::NetClient client;
    client.connect(host, port, vimp::Hello{vimp::kProtocolVersion, name, "vimp-bot"});

    uint16_t my_id = vimp::kNoPlayer;
    std::map<uint16_t, std::string> names;
    std::map<uint16_t, vimp::PlayerState> states;
    std::optional<vimp::Vec3f> center = fixed_center;
    uint16_t my_vehicle = vimp::kNoVehicle;
    bool vehicle_requested = false;
    const uint32_t vehicle_key = 0xB07u;
    float angle = 0.f;
    float prev_heading = 0.f;
    const double t_start = vimp::now_ms_f();
    double last_send = 0, last_log = 0;
    double last_tick = t_start;

    auto say = [&](const std::string& s) { client.send(vimp::Chat{0, s}); };

    // Follow mode: the leader's movement as received, replayed later.
    struct TrailPoint {
        double t;               // local receive time
        vimp::PlayerState s;
        vimp::Vec3f car_rot;    // rotation of the leader's car, if any
    };
    uint16_t leader = vimp::kNoPlayer;
    std::deque<TrailPoint> trail;
    std::map<uint16_t, uint64_t> vehicle_models;
    std::map<uint16_t, vimp::Vec3f> vehicle_rots;
    std::map<uint16_t, vimp::Vec3f> vehicle_pos;
    uint16_t leader_car = vimp::kNoVehicle;   // the car the leader last sat in
    // A short straight walk from where the bot left its car to where the
    // leader got out, so its car doesn't drive into the leader's.
    struct Walk {
        vimp::Vec3f from, to;
        double t0 = 0, dur = 0, resume_t = 0;
    };
    std::optional<Walk> walk;
    vimp::Vec3f bot_pos;
    // On foot it walks a step to the side of the leader's footprints: to the
    // right, or to the left when a car stands on the right (the leader just
    // got out of it).
    auto beside = [&](vimp::Vec3f p, float h) {
        const vimp::Vec3f right{std::cos(h) * 1.2f, std::sin(h) * 1.2f, 0.f};
        auto clearance = [&](vimp::Vec3f q) {
            float best = 1e9f;
            for (const auto& [vid, vp] : vehicle_pos) {
                const vimp::Vec3f d = q - vp;
                best = std::min(best, std::sqrt(d.x * d.x + d.y * d.y));
            }
            return best;
        };
        const vimp::Vec3f r = p + right, l = p - right;
        return clearance(r) < 3.f && clearance(l) > clearance(r) ? l : r;
    };
    double play_t = 0;                     // trail time being replayed; 0 = not started
    uint16_t parked = vimp::kNoVehicle;    // car left behind when the leader got out
    vimp::Vec3f last_car_pos, last_car_rot;
    auto drop_car = [&] {
        if (my_vehicle != vimp::kNoVehicle)
            client.send(vimp::VehicleRemove{my_vehicle});
        if (parked != vimp::kNoVehicle)
            client.send(vimp::VehicleRemove{parked});
        my_vehicle = parked = vimp::kNoVehicle;
        vehicle_requested = false;
    };
    // The leader got out: leave the car standing where it is and walk on.
    auto park_car = [&] {
        if (parked != vimp::kNoVehicle)
            client.send(vimp::VehicleRemove{parked});
        parked = my_vehicle;
        vimp::VehicleState vs;
        vs.net_id = parked;
        vs.time_ms = static_cast<uint32_t>(vimp::now_ms_f());
        vs.pos = last_car_pos;
        vs.rot = last_car_rot;
        client.send(vs); // stopped, engine off
        my_vehicle = vimp::kNoVehicle;
        vehicle_requested = false;
    };
    auto follow = [&](uint16_t id) {
        leader = id;
        trail.clear();
        play_t = 0;
        walk.reset();
        leader_car = vimp::kNoVehicle;
        std::printf("following %s\n", names[id].c_str());
    };
    std::map<uint16_t, vimp::Appearance> looks;
    std::map<uint16_t, vimp::Body> bodies;
    uint16_t body_rev = 0;
    uint16_t look_of = vimp::kNoPlayer;   // whose look the bot wears
    uint16_t look_rev = 0;
    auto wear = [&](uint16_t from) {
        auto it = looks.find(from);
        if (it == looks.end())
            return false;
        look_of = from;
        vimp::Appearance a = it->second;
        a.id = vimp::kNoPlayer;
        a.revision = ++look_rev;
        client.send(a);
        std::printf("dressing like %s (%zu items)\n", names[from].c_str(), a.items.size());
        if (auto b = bodies.find(from); b != bodies.end())
            client.send(vimp::Body{vimp::kNoPlayer, ++body_rev, b->second.text});
        return true;
    };

    while (!g_quit) {
        const double t = vimp::now_ms_f();
        if (run_seconds > 0 && (t - t_start) / 1000.0 > run_seconds)
            break;

        for (auto& ev : client.poll()) {
            if (ev.kind == vimp::ClientEvent::Kind::Connected) {
                my_id = std::get<vimp::Welcome>(ev.msg).your_id;
                std::printf("connected as id %u to '%s'\n", my_id,
                            std::get<vimp::Welcome>(ev.msg).server_name.c_str());
                say(std::string("hi! I'm a bot. mode: ") + mode_name(mode) +
                    ". commands: !follow, !come, !walk, !run, !drive, !outfit "
                    "(en espanol: !seguime, !ven, !caminar, !correr, !manejar, !ropa)");
            } else if (ev.kind == vimp::ClientEvent::Kind::Disconnected) {
                std::printf("disconnected: %s\n", ev.reason.c_str());
                return 1;
            } else if (auto* j = std::get_if<vimp::PlayerJoin>(&ev.msg)) {
                names[j->id] = j->name;
                std::printf("%s joined (id %u)\n", j->name.c_str(), j->id);
            } else if (auto* l = std::get_if<vimp::PlayerLeave>(&ev.msg)) {
                names.erase(l->id);
                states.erase(l->id);
                if (l->id == leader) {
                    leader = vimp::kNoPlayer; // the next player that moves becomes the leader
                    trail.clear();
                }
            } else if (auto* s = std::get_if<vimp::PlayerState>(&ev.msg)) {
                states[s->id] = *s;
                if (leader == vimp::kNoPlayer && s->id != my_id)
                    follow(s->id);
                if (s->id == leader) {
                    if (s->vehicle != vimp::kNoVehicle)
                        leader_car = s->vehicle;
                    vimp::Vec3f rot{0.f, 0.f, s->heading};
                    if (auto r = vehicle_rots.find(s->vehicle); r != vehicle_rots.end())
                        rot = r->second;
                    trail.push_back({t, *s, rot});
                    // Keep what the replay still needs (it can fall behind
                    // while it waits at a distance from the leader).
                    const double keep_from = play_t > 0 ? std::min(play_t, t - follow_delay_ms) : t - follow_delay_ms;
                    while (trail.size() > 2 && trail[1].t < keep_from - 1000.0)
                        trail.pop_front();
                    if (trail.size() > 20 * 120) { // two minutes behind: give up and catch up
                        trail.erase(trail.begin(), trail.end() - 20 * 5);
                        play_t = trail.front().t;
                    }
                }
                if (!center) {
                    center = s->pos + vimp::Vec3f{4.f, 4.f, 0.f};
                    std::printf("circling near %s (%.1f, %.1f, %.1f)\n", names[s->id].c_str(),
                                s->pos.x, s->pos.y, s->pos.z);
                }
            } else if (auto* ap = std::get_if<vimp::Appearance>(&ev.msg)) {
                looks[ap->id] = *ap;
                if (look_of == vimp::kNoPlayer || look_of == ap->id)
                    wear(ap->id);
            } else if (auto* ps = std::get_if<vimp::PoseState>(&ev.msg)) {
                // Mirror the body pose of the player we copy: their own
                // animation, played back on our copy on their screen.
                if (look_of == vimp::kNoPlayer || look_of == ps->id) {
                    vimp::PoseState mine = *ps;
                    mine.id = 0;
                    client.send(mine);
                }
            } else if (auto* bd = std::get_if<vimp::Body>(&ev.msg)) {
                bodies[bd->id] = *bd;
                if (look_of == vimp::kNoPlayer || look_of == bd->id) {
                    client.send(vimp::Body{vimp::kNoPlayer, ++body_rev, bd->text});
                    std::printf("copying the body of %s\n", names[bd->id].c_str());
                }
            } else if (auto* c = std::get_if<vimp::Chat>(&ev.msg)) {
                std::printf("[chat] %s: %s\n", c->from ? names[c->from].c_str() : "server", c->text.c_str());
                if (c->from == my_id)
                    continue;
                // English command, or its Spanish spelling (then it answers in Spanish).
                struct Cmd {
                    const char* en;
                    const char* es;
                };
                static const Cmd kCmds[] = {{"!follow", "!seguime"}, {"!outfit", "!ropa"}, {"!come", "!ven"},
                                            {"!walk", "!caminar"},   {"!run", "!correr"},  {"!drive", "!manejar"}};
                std::string cmd;
                bool es = false;
                for (const auto& k : kCmds)
                    if (c->text == k.en || c->text == k.es) {
                        cmd = k.en;
                        es = c->text == k.es;
                    }
                auto reply = [&](const char* en_text, const char* es_text) { say(es ? es_text : en_text); };
                if (cmd == "!follow" && names.count(c->from)) {
                    if (mode != Mode::Follow)
                        drop_car();
                    mode = Mode::Follow;
                    follow(c->from);
                    reply("following you!", "te sigo!");
                } else if (cmd == "!outfit") {
                    if (wear(c->from))
                        reply("putting on your clothes", "me pongo tu ropa");
                    else
                        reply("your clothes haven't reached me yet", "todavia no me llego tu ropa");
                } else if (cmd == "!come" && states.count(c->from)) {
                    center = states[c->from].pos + vimp::Vec3f{4.f, 4.f, 0.f};
                    reply("coming!", "voy!");
                } else if (cmd == "!walk" || cmd == "!run" || cmd == "!drive") {
                    const Mode nm = cmd == "!walk" ? Mode::Walk : cmd == "!run" ? Mode::Run : Mode::Drive;
                    if (nm != Mode::Drive)
                        drop_car();
                    mode = nm;
                    say((es ? std::string("modo: ") : std::string("mode: ")) + c->text.substr(1));
                }
            } else if (auto* vst = std::get_if<vimp::VehicleState>(&ev.msg)) {
                vehicle_rots[vst->net_id] = vst->rot;
                vehicle_pos[vst->net_id] = vst->pos;
            } else if (auto* vs = std::get_if<vimp::VehicleSpawn>(&ev.msg)) {
                vehicle_models[vs->net_id] = vs->model;
                vehicle_rots[vs->net_id] = vs->rot;
                vehicle_pos[vs->net_id] = vs->pos;
                if (vs->owner == my_id && vs->local_key == vehicle_key) {
                    if (my_vehicle != vimp::kNoVehicle && my_vehicle != vs->net_id) {
                        client.send(vimp::VehicleRemove{vs->net_id}); // late answer to an old request
                        continue;
                    }
                    my_vehicle = vs->net_id;
                    std::printf("my car is vehicle %u\n", my_vehicle);
                }
            } else if (auto* vr = std::get_if<vimp::VehicleRemove>(&ev.msg)) {
                vehicle_models.erase(vr->net_id);
                vehicle_rots.erase(vr->net_id);
                vehicle_pos.erase(vr->net_id);
                if (vr->net_id == my_vehicle) {
                    my_vehicle = vimp::kNoVehicle;
                    vehicle_requested = false;
                }
            } else if (auto* vo = std::get_if<vimp::VehicleOwner>(&ev.msg)) {
                if (vo->net_id == my_vehicle && vo->owner != my_id) {
                    my_vehicle = vimp::kNoVehicle; // someone took it
                    vehicle_requested = false;
                }
            }
        }

        const float dt = static_cast<float>((t - last_tick) / 1000.0);
        last_tick = t;
        // Where the bot is this frame.
        bool have_pos = false;
        bool in_car = false;
        uint64_t car_model = vehicle_model;
        uint8_t flags = 0;
        vimp::Vec3f pos, vel, car_rot;
        float heading = 0.f;
        if (my_id != vimp::kNoPlayer && mode == Mode::Follow && !trail.empty()) {
            // Replay the leader's own path about follow_delay_ms late. It only
            // goes where a real player went, so it walks on the real ground
            // and drives on real roads. It never closes in on the leader: it
            // waits a few metres away (more in a car) and catches up a bit
            // faster once the leader moves on.
            struct Sample {
                vimp::Vec3f pos, vel, car_rot;
                float heading;
                uint8_t flags;
                bool in_car;
                uint64_t car_model;
            };
            auto sample = [&](double when) {
                size_t i = 0;
                while (i + 1 < trail.size() && trail[i + 1].t <= when)
                    ++i;
                const TrailPoint& a = trail[i];
                const TrailPoint& b = i + 1 < trail.size() ? trail[i + 1] : trail[i];
                const double span = b.t - a.t;
                const float f = span > 1.0 ? static_cast<float>(std::clamp((when - a.t) / span, 0.0, 1.0)) : 0.f;
                Sample o;
                o.pos = vimp::lerp(a.s.pos, b.s.pos, f);
                o.vel = b.s.vel;
                o.heading = vimp::lerp_angle_rad(a.s.heading, b.s.heading, f);
                o.flags = b.s.flags & (vimp::kPfRunning | vimp::kPfSprinting | vimp::kPfJumping | vimp::kPfDucking);
                // Driver or passenger: either way the bot drives its own car.
                o.in_car = b.s.vehicle != vimp::kNoVehicle;
                o.car_rot = vimp::lerp_rot_rad(a.car_rot, b.car_rot, f);
                o.car_model = vehicle_model;
                if (auto m = vehicle_models.find(b.s.vehicle); m != vehicle_models.end() && m->second)
                    o.car_model = m->second;
                return o;
            };
            const double target = t - follow_delay_ms;
            if (play_t == 0 && trail.front().t <= target)
                play_t = target;
            auto dist = [](vimp::Vec3f a, vimp::Vec3f b) {
                const vimp::Vec3f d = a - b;
                return std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
            };
            if (walk) {
                // Hold the walk while the leader stands close to the bot.
                if (dist(bot_pos, trail.back().s.pos) < 3.f)
                    walk->t0 += dt * 1000.0;
                const double k = std::clamp((t - walk->t0) / std::max(walk->dur, 1.0), 0.0, 1.0);
                const vimp::Vec3f dir = walk->to - walk->from;
                pos = vimp::lerp(walk->from, walk->to, static_cast<float>(k));
                heading = heading_from_dir(dir.x, dir.y);
                const float len = dist(walk->to, walk->from);
                vel = len > 0.01f ? dir * (1.6f / len) : vimp::Vec3f{};
                flags = 0;
                in_car = false;
                have_pos = true;
                if (k >= 1.0) {
                    play_t = walk->resume_t;
                    walk.reset();
                }
            } else if (play_t > 0) {
                // Behind (it waited, or walked): catch up a bit faster, and
                // skip quickly over moments when the leader stood still so
                // the bot doesn't stand there too.
                const bool behind = play_t < target - 100.0;
                double rate = behind ? 1.3 : 1.0;
                if (behind) {
                    const Sample here = sample(play_t);
                    const Sample ahead = sample(std::min(play_t + 500.0, target));
                    const vimp::Vec3f mv = ahead.pos - here.pos;
                    if (std::sqrt(mv.x * mv.x + mv.y * mv.y + mv.z * mv.z) < 0.1f && here.in_car == ahead.in_car)
                        rate = 20.0;
                }
                const double step = dt * 1000.0 * rate;
                const double next_t = std::min(play_t + step, target);
                const Sample cand = sample(next_t);
                const vimp::PlayerState& now = trail.back().s;
                const bool leader_in_car = now.vehicle != vimp::kNoVehicle;
                const float min_dist = cand.in_car || leader_in_car ? 8.f : 3.f;
                const vimp::Vec3f d = cand.pos - now.pos;
                const bool too_close = std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z) < min_dist;
                // Never make its car appear on top of another one: if the spot
                // where it would get its car is taken, it waits on foot.
                bool spot_taken = false;
                if (cand.in_car && my_vehicle == vimp::kNoVehicle)
                    for (const auto& [vid, vp] : vehicle_pos)
                        if (vid != parked && dist(cand.pos, vp) < 6.f)
                            spot_taken = true;
                const bool waiting = too_close || spot_taken;
                // The leader got out and left the car standing: don't drive
                // into it. Get out here and walk to where the leader got out.
                const auto lc = vehicle_pos.find(leader_car);
                if (cand.in_car && now.vehicle != leader_car && lc != vehicle_pos.end() &&
                    dist(cand.pos, lc->second) < 8.f) {
                    size_t j = 0;
                    while (j < trail.size() && (trail[j].t <= play_t || trail[j].s.vehicle != vimp::kNoVehicle))
                        ++j;
                    if (j < trail.size()) {
                        const TrailPoint& out = trail[j];
                        const float h = out.s.heading;
                        Walk w;
                        w.from = bot_pos;
                        w.to = beside(out.s.pos, h);
                        w.t0 = t;
                        w.dur = dist(w.to, w.from) / 1.6f * 1000.0;
                        w.resume_t = out.t;
                        walk = w;
                        // This frame: standing next to the car, on foot.
                        pos = bot_pos;
                        heading = heading_from_dir(w.to.x - w.from.x, w.to.y - w.from.y);
                        vel = {};
                        flags = 0;
                        in_car = false;
                        have_pos = true;
                        goto sampled;
                    }
                }
                if (!waiting)
                    play_t = next_t;
                Sample cur = waiting ? sample(play_t) : cand;
                if (spot_taken)
                    cur.in_car = false;
                if (waiting || next_t >= trail.back().t)
                    cur.vel = {}; // standing still
                if (waiting)
                    cur.flags &= ~(vimp::kPfRunning | vimp::kPfSprinting | vimp::kPfJumping);
                pos = cur.pos;
                vel = cur.vel;
                heading = cur.heading;
                flags = cur.flags;
                in_car = cur.in_car;
                car_rot = cur.car_rot;
                car_model = cur.car_model;
                if (!in_car) {
                    // A step to the side so it doesn't stand inside your
                    // footprints. Right of forward (-sin h, cos h).
                    pos = beside(pos, heading);
                }
                have_pos = true;
            }
        sampled:;
        } else if (my_id != vimp::kNoPlayer && mode != Mode::Follow && center) {
            const float r = radius > 0 ? radius : (mode == Mode::Drive ? 25.f : 6.f);
            const float v = speed_for(mode);
            angle += (v / r) * dt;
            if (angle > 2.f * std::numbers::pi_v<float>)
                angle -= 2.f * std::numbers::pi_v<float>;
            pos = *center + vimp::Vec3f{r * std::cos(angle), r * std::sin(angle), 0.f};
            // Tangent of the circle, counter-clockwise.
            vel = {-std::sin(angle) * v, std::cos(angle) * v, 0.f};
            heading = heading_from_dir(vel.x, vel.y);
            flags = mode == Mode::Run ? vimp::kPfRunning : 0;
            in_car = mode == Mode::Drive;
            car_rot = {0.f, 0.f, heading};
            have_pos = true;
        }

        if (have_pos) {
            bot_pos = pos;
            if (in_car && my_vehicle == vimp::kNoVehicle && !vehicle_requested) {
                if (parked != vimp::kNoVehicle) { // a new car for the new trip
                    client.send(vimp::VehicleRemove{parked});
                    parked = vimp::kNoVehicle;
                }
                client.send(vimp::VehicleClaim{vimp::kNoVehicle, vehicle_key, car_model, pos, car_rot, 0});
                vehicle_requested = true;
            } else if (!in_car && mode == Mode::Follow && my_vehicle != vimp::kNoVehicle) {
                park_car(); // the leader got out
            }
            if (in_car) {
                last_car_pos = pos;
                last_car_rot = car_rot;
            }

            if (t - last_send >= 50.0) { // 20 Hz
                const float send_dt = static_cast<float>((t - last_send) / 1000.0);
                last_send = t;
                vimp::PlayerState ps;
                ps.time_ms = static_cast<uint32_t>(t);
                ps.pos = pos;
                ps.vel = vel;
                ps.heading = heading;
                ps.flags = flags;
                if (in_car && my_vehicle != vimp::kNoVehicle) {
                    ps.vehicle = my_vehicle;
                    ps.seat = -1;
                    vimp::VehicleState vs;
                    vs.net_id = my_vehicle;
                    vs.time_ms = ps.time_ms;
                    vs.pos = pos;
                    vs.rot = car_rot;
                    vs.vel = vel;
                    vs.ang_vel = {0.f, 0.f, vimp::wrap_angle_rad(car_rot.z - prev_heading) / std::max(send_dt, 0.001f)};
                    vs.flags = 1;
                    client.send(vs);
                }
                prev_heading = in_car ? car_rot.z : heading;
                client.send(ps);
            }
            if (t - last_log >= 5000.0) {
                last_log = t;
                std::printf("pos (%.1f, %.1f, %.1f) mode %s%s ping %u ms\n", pos.x, pos.y, pos.z, mode_name(mode),
                            in_car ? " (in a car)" : "", client.rtt_ms());
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    drop_car();
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    client.disconnect();
    return 0;
}
