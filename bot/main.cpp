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
// In chat: "!seguime" makes it follow you, "!ven" moves its circle to you,
// "!caminar" / "!correr" / "!manejar" switch to the old circle modes. It also dresses like
// the first player whose look it receives ("!ropa" copies yours again), so
// the look sync can be tested alone.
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
    case Mode::Follow: return "seguir";
    case Mode::Walk: return "caminar";
    case Mode::Run: return "correr";
    case Mode::Drive: return "manejar";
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
        "vimp-bot [opciones]\n"
        "  --host IP        servidor (por defecto 127.0.0.1)\n"
        "  --port N         puerto (7777)\n"
        "  --lan            buscar el servidor en la LAN\n"
        "  --name TEXTO     nombre (Bot)\n"
        "  --mode M         follow | walk | run | drive (follow)\n"
        "  --delay S        segundos de atraso al seguir (2.5)\n"
        "  --radius M       radio del circulo en metros (6, o 25 manejando)\n"
        "  --center X Y Z   centro fijo del circulo (si no, sigue al primer jugador)\n"
        "  --vehicle 0xHASH modelo del auto para --mode drive\n"
        "  --seconds N      salir despues de N segundos (0 = nunca)");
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
        std::puts("buscando servidores en la LAN...");
        auto found = vimp::discover_lan_servers(1500);
        if (found.empty()) {
            std::puts("no se encontro ningun servidor en la LAN");
            return 1;
        }
        host = found.front().address;
        port = found.front().port;
        std::printf("encontrado '%s' en %s:%u\n", found.front().name.c_str(), host.c_str(), port);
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
    auto drop_car = [&] {
        if (my_vehicle != vimp::kNoVehicle)
            client.send(vimp::VehicleRemove{my_vehicle});
        my_vehicle = vimp::kNoVehicle;
        vehicle_requested = false;
    };
    auto follow = [&](uint16_t id) {
        leader = id;
        trail.clear();
        std::printf("sigo a %s\n", names[id].c_str());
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
        std::printf("me visto como %s (%zu piezas)\n", names[from].c_str(), a.items.size());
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
                std::printf("conectado como id %u a '%s'\n", my_id,
                            std::get<vimp::Welcome>(ev.msg).server_name.c_str());
                say(std::string("hola! soy un bot. modo: ") + mode_name(mode) +
                    ". escriban !seguime, !ven, !caminar, !correr, !manejar o !ropa");
            } else if (ev.kind == vimp::ClientEvent::Kind::Disconnected) {
                std::printf("desconectado: %s\n", ev.reason.c_str());
                return 1;
            } else if (auto* j = std::get_if<vimp::PlayerJoin>(&ev.msg)) {
                names[j->id] = j->name;
                std::printf("entro %s (id %u)\n", j->name.c_str(), j->id);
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
                    vimp::Vec3f rot{0.f, 0.f, s->heading};
                    if (auto r = vehicle_rots.find(s->vehicle); r != vehicle_rots.end())
                        rot = r->second;
                    trail.push_back({t, *s, rot});
                    while (!trail.empty() && t - trail.front().t > follow_delay_ms + 5000.0)
                        trail.pop_front();
                }
                if (!center) {
                    center = s->pos + vimp::Vec3f{4.f, 4.f, 0.f};
                    std::printf("doy vueltas cerca de %s (%.1f, %.1f, %.1f)\n", names[s->id].c_str(),
                                s->pos.x, s->pos.y, s->pos.z);
                }
            } else if (auto* ap = std::get_if<vimp::Appearance>(&ev.msg)) {
                looks[ap->id] = *ap;
                if (look_of == vimp::kNoPlayer || look_of == ap->id)
                    wear(ap->id);
            } else if (auto* bd = std::get_if<vimp::Body>(&ev.msg)) {
                bodies[bd->id] = *bd;
                if (look_of == vimp::kNoPlayer || look_of == bd->id) {
                    client.send(vimp::Body{vimp::kNoPlayer, ++body_rev, bd->text});
                    std::printf("copio el cuerpo de %s\n", names[bd->id].c_str());
                }
            } else if (auto* c = std::get_if<vimp::Chat>(&ev.msg)) {
                std::printf("[chat] %s: %s\n", c->from ? names[c->from].c_str() : "servidor", c->text.c_str());
                if (c->from == my_id)
                    continue;
                if (c->text == "!seguime" && names.count(c->from)) {
                    if (mode != Mode::Follow)
                        drop_car();
                    mode = Mode::Follow;
                    follow(c->from);
                    say("te sigo!");
                } else if (c->text == "!ropa") {
                    say(wear(c->from) ? "me pongo tu ropa" : "todavia no me llego tu ropa");
                } else if (c->text == "!ven" && states.count(c->from)) {
                    center = states[c->from].pos + vimp::Vec3f{4.f, 4.f, 0.f};
                    say("voy!");
                } else if (c->text == "!caminar" || c->text == "!correr" || c->text == "!manejar") {
                    const Mode nm = c->text == "!caminar" ? Mode::Walk : c->text == "!correr" ? Mode::Run : Mode::Drive;
                    if (nm != Mode::Drive)
                        drop_car();
                    mode = nm;
                    say(std::string("modo: ") + mode_name(mode));
                }
            } else if (auto* vst = std::get_if<vimp::VehicleState>(&ev.msg)) {
                vehicle_rots[vst->net_id] = vst->rot;
            } else if (auto* vs = std::get_if<vimp::VehicleSpawn>(&ev.msg)) {
                vehicle_models[vs->net_id] = vs->model;
                vehicle_rots[vs->net_id] = vs->rot;
                if (vs->owner == my_id && vs->local_key == vehicle_key) {
                    my_vehicle = vs->net_id;
                    std::printf("mi auto es el vehiculo %u\n", my_vehicle);
                }
            } else if (auto* vr = std::get_if<vimp::VehicleRemove>(&ev.msg)) {
                vehicle_models.erase(vr->net_id);
                vehicle_rots.erase(vr->net_id);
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
            // Replay the leader's own path follow_delay_ms late. It only goes
            // where a real player went, so it walks on the real ground and
            // drives on real roads.
            const double target = t - follow_delay_ms;
            if (trail.front().t <= target) {
                size_t i = 0;
                while (i + 1 < trail.size() && trail[i + 1].t <= target)
                    ++i;
                const TrailPoint& a = trail[i];
                const TrailPoint& b = i + 1 < trail.size() ? trail[i + 1] : trail[i];
                const double span = b.t - a.t;
                const float f = span > 1.0 ? static_cast<float>(std::clamp((target - a.t) / span, 0.0, 1.0)) : 0.f;
                const bool stale = i + 1 >= trail.size(); // the leader stopped sending
                pos = vimp::lerp(a.s.pos, b.s.pos, f);
                vel = stale ? vimp::Vec3f{} : b.s.vel;
                heading = vimp::lerp_angle_rad(a.s.heading, b.s.heading, f);
                flags = b.s.flags & (vimp::kPfRunning | vimp::kPfSprinting | vimp::kPfJumping | vimp::kPfDucking);
                in_car = b.s.vehicle != vimp::kNoVehicle && b.s.seat == -1;
                if (in_car) {
                    car_rot = vimp::lerp_rot_rad(a.car_rot, b.car_rot, f);
                    if (auto m = vehicle_models.find(b.s.vehicle); m != vehicle_models.end() && m->second)
                        car_model = m->second;
                } else {
                    // A step to the side so it doesn't stand inside your
                    // footprints. Right of forward (-sin h, cos h).
                    pos = pos + vimp::Vec3f{std::cos(heading) * 1.2f, std::sin(heading) * 1.2f, 0.f};
                }
                have_pos = true;
            }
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
            if (in_car && my_vehicle == vimp::kNoVehicle && !vehicle_requested) {
                client.send(vimp::VehicleClaim{vimp::kNoVehicle, vehicle_key, car_model, pos, car_rot, 0});
                vehicle_requested = true;
            } else if (!in_car && mode == Mode::Follow && (my_vehicle != vimp::kNoVehicle || vehicle_requested)) {
                drop_car(); // the leader got out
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
                std::printf("pos (%.1f, %.1f, %.1f) modo %s%s ping %u ms\n", pos.x, pos.y, pos.z, mode_name(mode),
                            in_car ? " (en auto)" : "", client.rtt_ms());
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    if (my_vehicle != vimp::kNoVehicle)
        client.send(vimp::VehicleRemove{my_vehicle});
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    client.disconnect();
    return 0;
}
