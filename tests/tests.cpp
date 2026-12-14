// vimp tests: protocol, interpolation, LAN discovery, and a full two-client
// session against a real server over loopback with simulated game worlds.
#include "fake_game.hpp"

#include "vimp/discovery.hpp"
#include "vimp/interp.hpp"
#include "vimp/net.hpp"
#include "vimp/proto.hpp"
#include "vimp/server.hpp"
#include "vimp/i18n.hpp"
#include "vimp/session.hpp"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <string>
#include <thread>

using namespace vimp;
using vimp::test::FakeGame;

static int g_failures = 0;

#define CHECK(cond)                                                                    \
    do {                                                                               \
        if (!(cond)) {                                                                 \
            std::printf("  FAILED %s:%d: %s\n", __FILE__, __LINE__, #cond);             \
            ++g_failures;                                                              \
        }                                                                              \
    } while (0)

#define CHECK_MSG(cond, ...)                                                           \
    do {                                                                               \
        if (!(cond)) {                                                                 \
            std::printf("  FAILED %s:%d: %s -- ", __FILE__, __LINE__, #cond);           \
            std::printf(__VA_ARGS__);                                                  \
            std::printf("\n");                                                         \
            ++g_failures;                                                              \
        }                                                                              \
    } while (0)

static uint16_t test_port()
{
    const char* env = std::getenv("VIMP_TEST_PORT");
    if (env)
        return static_cast<uint16_t>(std::atoi(env));
    return static_cast<uint16_t>(27000 + (std::chrono::steady_clock::now().time_since_epoch().count() % 2000) * 2);
}

// ---------------------------------------------------------------------------

static void test_proto()
{
    PlayerState ps;
    ps.id = 7;
    ps.time_ms = 123456;
    ps.pos = {1.5f, -2.25f, 30.f};
    ps.heading = 1.2f;
    ps.vel = {3.f, 4.f, 0.f};
    ps.flags = kPfRunning | kPfJumping;
    ps.vehicle = 42;
    ps.seat = -1;
    ps.model = 0x6CDD53B4F85A54FCULL;
    ps.health = 77;
    auto bytes = encode(ps);
    auto back = decode(bytes);
    CHECK(back.has_value());
    auto* p = back ? std::get_if<PlayerState>(&*back) : nullptr;
    CHECK(p != nullptr);
    if (p) {
        CHECK(p->id == 7 && p->time_ms == 123456 && p->pos == ps.pos && p->heading == 1.2f);
        CHECK(p->vel == ps.vel && p->flags == ps.flags && p->vehicle == 42 && p->seat == -1);
        CHECK(p->model == ps.model && p->health == 77);
    }

    // Every message type survives a round trip.
    std::vector<Message> all = {
        Hello{1, "Player", "0.1.0"}, Welcome{3, 20, "Server"}, Reject{"full"}, PlayerJoin{2, "Friend"},
        PlayerLeave{2}, ps, VehicleClaim{0, 9, 0xBF0A70C52349C98FULL, {1, 2, 3}, {0, 0, 1}, 0},
        VehicleSpawn{5, 1, 9, 0xBF0A70C52349C98FULL, {1, 2, 3}, {0, 0, 1}},
        VehicleState{5, 99, {1, 2, 3}, {0.1f, 0.2f, 0.3f}, {10, 0, 0}, {0, 0, 0.5f}, 0.3f, 1, 90},
        VehicleOwner{5, 2}, VehicleRemove{5}, WorldState{18, 30, 0xAAAA, 0xBBBB, 0.5f}, Chat{1, "hola che"},
        Ping{5}, Pong{5}, PlayerPing{1, 33}, Appearance{2, 7, 0x1234, {0x44E21C9003B49E0Full, 0x1E2F08344EFA7DCEull}}, Body{2, 3, "size 1.1000\nctl 0000abcd 0.5000\n"}};
    for (const auto& m : all) {
        auto enc = encode(m);
        auto dec = decode(enc);
        CHECK(dec.has_value());
        if (dec) {
            CHECK(dec->index() == m.index());
            CHECK(encode(*dec) == enc);
        }
        // Truncated packets are refused, never read past the end.
        if (enc.size() > 2) {
            auto cut = decode(enc.data(), enc.size() - 1);
            const bool string_tail = std::holds_alternative<Reject>(m) || std::holds_alternative<Chat>(m) ||
                                     std::holds_alternative<Hello>(m) || std::holds_alternative<Welcome>(m) ||
                                     std::holds_alternative<PlayerJoin>(m);
            if (!string_tail)
                CHECK(!cut.has_value());
        }
    }
    CHECK(!decode(nullptr, 0).has_value());
    const uint8_t junk[] = {200, 1, 2, 3};
    CHECK(!decode(junk, sizeof(junk)).has_value());

    // Long names are cut, control characters stripped.
    CHECK(sanitize_text("  hello\x01 world  ", 50) == "hello world");
    Hello h{1, std::string(100, 'x'), "v"};
    auto hd = decode(encode(h));
    CHECK(hd && std::get<Hello>(*hd).name.size() == kMaxNameLen);
}

static void test_interp()
{
    InterpBuffer<PlayerState> buf(InterpConfig{100.0, 250.0, 32});
    // Sender moves along x at 5 m/s, sends at 20 Hz; packets arrive 30 ms later.
    for (int i = 0; i <= 20; ++i) {
        PlayerState s;
        s.time_ms = static_cast<uint32_t>(1000 + i * 50);
        s.pos = {i * 0.25f, 0, 0};
        s.vel = {5, 0, 0};
        buf.push(s, 5000.0 + i * 50 + 30);
    }
    // Local 6030 corresponds to sender 2000; drawn 100 ms behind => sender 1900 => x = 4.5
    auto at = buf.sample(6030.0);
    CHECK(at.has_value());
    if (at)
        CHECK_MSG(std::fabs(at->pos.x - 4.5f) < 0.01f, "x=%f", at->pos.x);
    // Past the last packet: extrapolates, but at most 250 ms.
    auto late = buf.sample(6030.0 + 1000.0);
    CHECK(late.has_value());
    if (late)
        CHECK_MSG(std::fabs(late->pos.x - (5.0f + 1.25f)) < 0.01f, "x=%f", late->pos.x);

    // Angles wrap the short way.
    CHECK(std::fabs(lerp_angle_rad(3.0f, -3.0f, 0.5f) - 3.1415926f) < 0.01f ||
          std::fabs(lerp_angle_rad(3.0f, -3.0f, 0.5f) + 3.1415926f) < 0.01f);

    // Out-of-order packets are ignored.
    InterpBuffer<PlayerState> b2;
    PlayerState a;
    a.time_ms = 100;
    PlayerState b;
    b.time_ms = 50;
    b2.push(a, 0);
    b2.push(b, 1);
    CHECK(b2.latest()->time_ms == 100);
}

static void test_discovery(uint16_t port)
{
    CHECK(classify_address("26.10.20.30", "Radmin VPN | Famatech Radmin VPN Ethernet Adapter") == "Radmin VPN");
    CHECK(classify_address("25.1.2.3", "Hamachi | LogMeIn Hamachi Virtual Ethernet Adapter") == "Hamachi");
    CHECK(classify_address("192.168.56.1", "Ethernet 2 | VirtualBox Host-Only Ethernet Adapter") == "virtual");
    CHECK(classify_address("172.24.160.1", "vEthernet (WSL) | Hyper-V Virtual Ethernet Adapter") == "virtual");
    CHECK(classify_address("192.168.100.4", "Wi-Fi | Intel(R) Wi-Fi 6 AX201") == "LAN");
    LanServerInfo info{"", 7777, "My server", 2, 8, kProtocolVersion};
    auto enc = encode_discovery_reply(info);
    LanServerInfo back;
    CHECK(decode_discovery_reply(enc.data(), enc.size(), back));
    CHECK(back.name == "My server" && back.port == 7777 && back.players == 2 && back.max_players == 8);
    auto q = encode_discovery_query();
    CHECK(is_discovery_query(q.data(), q.size()));

    ServerConfig cfg;
    cfg.port = port;
    cfg.discovery_port = static_cast<uint16_t>(port + 1);
    cfg.name = "Test server";
    Server server(cfg);
    CHECK(server.start_async());
    auto found = discover_lan_servers(800, cfg.discovery_port);
    bool ok = false;
    for (const auto& f : found)
        if (f.port == port && f.name == "Test server")
            ok = true;
    CHECK_MSG(ok, "found %zu", found.size());
    std::printf("  broadcast: ");
    for (const auto& b : local_broadcast_addresses())
        std::printf("%s ", b.c_str());
    std::printf("\n");
    server.stop_async();
    server.stop();
}

static void test_reject(uint16_t port)
{
    ServerConfig cfg;
    cfg.port = port;
    cfg.lan_discovery = false;
    cfg.max_players = 1;
    Server server(cfg);
    CHECK(server.start_async());

    NetClient bad;
    bad.connect("127.0.0.1", port, Hello{99, "viejo", "x"});
    std::string reason;
    for (int i = 0; i < 300 && reason.empty(); ++i) {
        for (auto& ev : bad.poll())
            if (ev.kind == ClientEvent::Kind::Disconnected)
                reason = ev.reason;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK_MSG(reason.find("version") != std::string::npos, "reason: %s", reason.c_str());

    // Full server.
    NetClient one, two;
    one.connect("127.0.0.1", port, Hello{kProtocolVersion, "uno", "x"});
    bool one_ok = false;
    for (int i = 0; i < 300 && !one_ok; ++i) {
        for (auto& ev : one.poll())
            if (ev.kind == ClientEvent::Kind::Connected)
                one_ok = true;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK(one_ok);
    two.connect("127.0.0.1", port, Hello{kProtocolVersion, "dos", "x"});
    reason.clear();
    for (int i = 0; i < 300 && reason.empty(); ++i) {
        for (auto& ev : two.poll())
            if (ev.kind == ClientEvent::Kind::Disconnected)
                reason = ev.reason;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK_MSG(reason.find("full") != std::string::npos, "reason: %s", reason.c_str());
    one.disconnect();
    server.stop_async();
    server.stop();
}

// ---------------------------------------------------------------------------
// Full session test

struct Rig {
    FakeGame ga{"A", {0, 0, 10}};
    FakeGame gb{"B", {20, 0, 10}};
    Session a;
    Session b;
    Rig(SessionConfig ca, SessionConfig cb) : a(std::move(ca)), b(std::move(cb)) {}

    // Runs both clients in real time for ms, calling each_frame before ticking.
    void run(double ms, const std::function<void(float)>& each_frame = {})
    {
        const double end = now_ms_f() + ms;
        double last = now_ms_f();
        while (now_ms_f() < end) {
            const double t = now_ms_f();
            const float dt = static_cast<float>((t - last) / 1000.0);
            last = t;
            if (each_frame)
                each_frame(dt);
            ga.step(dt);
            gb.step(dt);
            a.tick(ga, t);
            b.tick(gb, t);
            std::this_thread::sleep_for(std::chrono::milliseconds(16));
        }
    }
    bool wait(double ms, const std::function<bool()>& cond, const std::function<void(float)>& each = {})
    {
        const double end = now_ms_f() + ms;
        while (now_ms_f() < end) {
            run(50, each);
            if (cond())
                return true;
        }
        return cond();
    }
};

static void test_session(uint16_t port, bool verbose)
{
    ServerConfig scfg;
    scfg.port = port;
    scfg.lan_discovery = false;
    scfg.name = "Test";
    Server server(scfg, verbose ? LogFn([](const std::string& s) { std::printf("  [server] %s\n", s.c_str()); })
                                : LogFn{});
    CHECK(server.start_async());

    SessionConfig ca;
    ca.name = "Ann";
    SessionConfig cb;
    cb.name = "Bob";
    ca.copy_models = cb.copy_models = {ca.remote_ped_model};
    Rig rig(ca, cb);
    rig.ga.verbose = rig.gb.verbose = verbose;
    const uint64_t placeholder = ca.remote_ped_model;

    // --- connect
    rig.a.connect("127.0.0.1", port);
    CHECK(rig.wait(3000, [&] { return rig.a.state() == SessionState::Online; }));
    rig.b.connect("127.0.0.1", port);
    CHECK(rig.wait(3000, [&] {
        return rig.b.state() == SessionState::Online && rig.a.players().size() == 2 && rig.b.players().size() == 2;
    }));
    std::printf("  connected: A id %u, B id %u\n", rig.a.my_id(), rig.b.my_id());

    // --- B joined A's game: it appears next to A (the host), A stays put.
    CHECK(rig.wait(3000, [&] { return length(rig.gb.me().pos - rig.ga.me().pos) < 3.f; }));
    CHECK_MSG(length(rig.ga.me().pos - Vec3f{0, 0, 10}) < 0.01f, "A moved");

    // --- A walks east at 5 m/s; B must create a ped for A and follow it.
    auto walk = [&](float dt) {
        auto& me = rig.ga.me();
        me.vel = {5.f, 0.f, 0.f};
        me.pos = me.pos + me.vel * dt;
        me.heading = std::atan2(-me.vel.x, me.vel.y);
    };
    CHECK(rig.wait(3000, [&] { return rig.gb.peds_with_model(placeholder).size() == 1; }, walk));
    rig.run(2500, walk);
    {
        auto peds = rig.gb.peds_with_model(placeholder);
        CHECK(peds.size() == 1);
        if (!peds.empty()) {
            const auto& remote = rig.gb.ents[peds[0]];
            const float err = length(remote.pos - rig.ga.me().pos);
            std::printf("  on foot: A at x=%.2f, copy of A on B at x=%.2f (error %.2f m)\n", rig.ga.me().pos.x,
                        remote.pos.x, err);
            CHECK_MSG(err < 3.0f, "error %.2f m", err);
            CHECK(remote.remote_setup);
            CHECK(remote.blend >= 2.f); // running animation at 5 m/s
        }
    }
    // A stops: the copy settles near A.
    rig.ga.me().vel = {};
    rig.run(1500);
    {
        auto peds = rig.gb.peds_with_model(placeholder);
        if (!peds.empty()) {
            const float err = length(rig.gb.ents[peds[0]].pos - rig.ga.me().pos);
            CHECK_MSG(err < 0.8f, "error standing %.2f m", err);
        }
    }

    // --- Vehicles: A gets in a car and drives at 15 m/s.
    const uint64_t car_model = 0xBF0A70C52349C98FULL;
    FakeGame::Ent car;
    car.vehicle = true;
    car.model = car_model;
    car.pos = rig.ga.me().pos + Vec3f{2, 0, 0};
    const uint64_t car_id = rig.ga.add(car);
    rig.ga.me().in_vehicle = car_id;
    rig.ga.me().seat = -1;
    auto drive = [&](float) { rig.ga.ents[car_id].vel = {0.f, 15.f, 0.f}; };
    CHECK(rig.wait(4000, [&] { return rig.gb.vehicles_with_model(car_model).size() == 1; }, drive));
    rig.run(2500, drive);
    uint64_t replica_id = 0;
    {
        auto cars = rig.gb.vehicles_with_model(car_model);
        CHECK(cars.size() == 1);
        if (!cars.empty()) {
            replica_id = cars[0];
            const float err = length(rig.gb.ents[replica_id].pos - rig.ga.ents[car_id].pos);
            std::printf("  car: original y=%.1f, copy y=%.1f (error %.2f m)\n", rig.ga.ents[car_id].pos.y,
                        rig.gb.ents[replica_id].pos.y, err);
            CHECK_MSG(err < 4.0f, "error %.2f m", err);
        }
        auto peds = rig.gb.peds_with_model(placeholder);
        CHECK(!peds.empty() && rig.gb.ents[peds[0]].in_vehicle == replica_id);
        CHECK(rig.gb.ents[peds[0]].seat == -1);
    }

    // --- A gets out, B takes the wheel of its copy: ownership moves to B.
    rig.ga.ents[car_id].vel = {};
    rig.ga.me().in_vehicle = 0;
    rig.run(1500);

    // --- B loses its handle to the copy (the car is still there): it must take
    // the same car back, not stack a new copy on top of it every few seconds.
    if (replica_id) {
        const uint64_t moved = rig.gb.next_id++;
        rig.gb.ents[moved] = rig.gb.ents[replica_id];
        rig.gb.ents.erase(replica_id);
        for (auto& [id, e] : rig.gb.ents)
            if (e.in_vehicle == replica_id)
                e.in_vehicle = moved;
        replica_id = moved;
        rig.run(8000);
        const auto cars = rig.gb.vehicles_with_model(car_model);
        CHECK_MSG(cars.size() == 1, "copies of the car on B: %zu", cars.size());
        if (cars.size() == 1)
            replica_id = cars[0];
    }
    rig.ga.me().seat = -2;
    rig.ga.me().pos = rig.ga.ents[car_id].pos + Vec3f{3, 0, 0};
    rig.run(1000);
    rig.gb.me().in_vehicle = replica_id;
    rig.gb.me().seat = -1;
    auto drive_b = [&](float) {
        if (rig.gb.ents.count(replica_id))
            rig.gb.ents[replica_id].vel = {10.f, 0.f, 0.f};
    };
    const uint16_t bid = rig.b.my_id();
    uint16_t net_id = 0;
    for (uint16_t id = 1; id < 20; ++id)
        if (rig.a.vehicle_owner(id))
            net_id = id;
    CHECK(net_id != 0);
    CHECK(rig.wait(3000, [&] { return rig.a.vehicle_owner(net_id) == bid && rig.b.vehicle_owner(net_id) == bid; },
                   drive_b));
    rig.run(2000, drive_b);
    if (rig.gb.ents.count(replica_id) && rig.ga.ents.count(car_id)) {
        const float err = length(rig.gb.ents[replica_id].pos - rig.ga.ents[car_id].pos);
        std::printf("  driver change: A's car follows B (error %.2f m)\n", err);
        CHECK_MSG(err < 4.0f, "error %.2f m", err);
    }

    // --- World: A (first player = authority) sets 18:30 and other weather.
    rig.ga.world = WorldState{18, 30, 0x2222, 0x2222, 0.f};
    CHECK(rig.wait(7000, [&] { return rig.gb.world.hour == 18 && rig.gb.world.weather_next == 0x2222; }));
    std::printf("  world: B ended at %02d:%02d\n", rig.gb.world.hour, rig.gb.world.minute);
    // B's own clock must not overwrite A's.
    CHECK(rig.ga.world.hour == 18);

    // --- Chat
    rig.a.send_chat("hi Bob");
    CHECK(rig.wait(2000, [&] {
        for (const auto& c : rig.b.chat())
            if (c.text == "hi Bob" && c.from == "Ann")
                return true;
        return false;
    }));
    CHECK(!rig.b.name_tags().empty());

    // --- Looks: A changes clothes; B's copy of A ends up wearing the same pieces.
    {
        std::vector<uint64_t> look = {0x44E21C90000000A1ull, 0x44E21C90000000B2ull, 0x00000000000000C3ull};
        rig.ga.ents[rig.ga.player_id].outfit = look;
        std::sort(look.begin(), look.end());
        auto copy_dressed = [&] {
            for (auto id : rig.gb.peds_with_model(placeholder)) {
                auto o = rig.gb.ents[id].outfit;
                std::sort(o.begin(), o.end());
                if (o == look)
                    return true;
            }
            return false;
        };
        CHECK(rig.wait(9000, copy_dressed));
        std::printf("  outfit: the copy of A on B wears %zu items\n", look.size());
        // B's own look is read and sent too, but B has none set: nothing to dress.
        CHECK(rig.ga.jobs.empty());
    }

    // --- Bodies (Modmee): A's body reaches B and goes on the model of A's copy.
    rig.ga.body = std::string("size 1.1000\nskin 20\nctl 0000abcd 0.5000\n");
    CHECK(rig.wait(8000, [&] { return rig.gb.model_bodies.count(placeholder) && rig.gb.model_bodies[placeholder] == *rig.ga.body; }));
    std::printf("  body: B put A's body on its copy's model\n");

    // --- Map dots: each sees the other as one blip near the other's position.
    CHECK(rig.ga.blips.size() == 1 && rig.gb.blips.size() == 1);
    if (rig.gb.blips.size() == 1) {
        const float err = length(rig.gb.blips.begin()->second - rig.ga.me().pos);
        std::printf("  map blip on B: %.2f m from A\n", err);
        CHECK_MSG(err < 5.0f, "error %.2f m", err);
    }

    // --- A leaves: B removes A's ped; the car B drives stays.
    rig.a.disconnect(&rig.ga, "prueba");
    CHECK(rig.wait(3000, [&] { return rig.b.players().size() == 1; }));
    rig.run(300);
    CHECK(rig.gb.peds_with_model(placeholder).empty());
    CHECK(rig.gb.ents.count(replica_id) == 1);
    CHECK(rig.gb.blips.empty());
    CHECK(rig.gb.model_bodies.empty());   // A left: its body came off
    CHECK(rig.ga.blips.empty());
    // A cleaned its own world: no copies left behind.
    CHECK(rig.ga.peds_with_model(placeholder).empty());

    // --- Lost connection: server goes away, B reconnects when it is back.
    server.stop_async();
    server.stop();
    CHECK(rig.wait(15000, [&] { return rig.b.state() == SessionState::Reconnecting; }));
    Server server2(scfg);
    CHECK(server2.start_async());
    CHECK(rig.wait(20000, [&] { return rig.b.state() == SessionState::Online; }));
    std::printf("  reconnect: %s\n", rig.b.status_text().c_str());
    rig.b.disconnect(&rig.gb);
    server2.stop_async();
    server2.stop();
}

// Shared world: B joins next to A, so A (there first) is in charge. B hides its
// own traffic and shows A's cars, driver included; far apart, each has their own.
static void test_world_share(uint16_t port, bool verbose)
{
    ServerConfig scfg;
    scfg.port = port;
    scfg.lan_discovery = false;
    scfg.name = "World";
    Server server(scfg, verbose ? LogFn([](const std::string& s) { std::printf("  [server] %s\n", s.c_str()); })
                                : LogFn{});
    CHECK(server.start_async());
    SessionConfig ca;
    ca.name = "Ann";
    SessionConfig cb;
    cb.name = "Bob";
    Rig rig(ca, cb);
    rig.ga.verbose = rig.gb.verbose = verbose;

    const uint64_t taxi = 0x7A71, cabbie = 0x0CAB, b_traffic = 0xB0B;
    FakeGame::Ent t;
    t.vehicle = true;
    t.model = taxi;
    t.driver_model = cabbie;
    t.pos = rig.ga.me().pos + Vec3f{12, 0, 0};
    const uint64_t taxi_id = rig.ga.add(t);
    FakeGame::Ent own;
    own.vehicle = true;
    own.model = b_traffic;
    own.pos = rig.gb.me().pos + Vec3f{5, 5, 0};
    rig.gb.add(own);
    // People: a walker and a shop clerk in A's world, a local of B's world.
    const uint64_t walker_model = 0x5EED, clerk_model = 0xC1E4, b_local = 0xB0B0;
    FakeGame::Ent walker;
    walker.model = walker_model;
    walker.pos = rig.ga.me().pos + Vec3f{0, 8, 0};
    walker.has_target = true;
    walker.target = walker.pos + Vec3f{0, 40, 0};
    walker.blend = 1.f;
    const uint64_t walker_id = rig.ga.add(walker);
    FakeGame::Ent clerk;
    clerk.model = clerk_model;
    clerk.pos = rig.ga.me().pos + Vec3f{-6, 3, 0};
    const uint64_t clerk_id = rig.ga.add(clerk);
    FakeGame::Ent local;
    local.model = b_local;
    local.pos = rig.gb.me().pos + Vec3f{3, -3, 0};
    rig.gb.add(local);

    rig.a.connect("127.0.0.1", port);
    CHECK(rig.wait(3000, [&] { return rig.a.state() == SessionState::Online; }));
    rig.b.connect("127.0.0.1", port);
    // B follows A: its own traffic goes, A's taxi shows up with its driver in it.
    CHECK(rig.wait(8000, [&] {
        const auto cars = rig.gb.vehicles_with_model(taxi);
        const auto drivers = rig.gb.peds_with_model(cabbie);
        return cars.size() == 1 && drivers.size() == 1 && rig.gb.ents[drivers[0]].in_vehicle == cars[0];
    }));
    CHECK_MSG(rig.gb.vehicles_with_model(b_traffic).empty(), "B still has its own traffic");
    CHECK(rig.gb.suppressed_frames > 0);
    CHECK(rig.ga.suppressed_frames == 0);
    CHECK_MSG(rig.ga.vehicles_with_model(taxi).size() == 1, "A has %zu taxis", rig.ga.vehicles_with_model(taxi).size());
    std::printf("  B shows A's taxi with its driver; B's own traffic is gone\n");

    // People: B shows A's walker and clerk, and not its own local.
    CHECK(rig.wait(6000, [&] {
        return rig.gb.peds_with_model(walker_model).size() == 1 && rig.gb.peds_with_model(clerk_model).size() == 1;
    }));
    CHECK_MSG(rig.gb.peds_with_model(b_local).empty(), "B still has its own people");
    CHECK(rig.gb.suppressed_ped_frames > 0);
    rig.run(3000);
    {
        const auto w = rig.gb.peds_with_model(walker_model);
        if (!w.empty()) {
            const float err = length(rig.gb.ents[w[0]].pos - rig.ga.ents[walker_id].pos);
            std::printf("  walker: A y=%.1f, copy on B y=%.1f (error %.2f m)\n", rig.ga.ents[walker_id].pos.y,
                        rig.gb.ents[w[0]].pos.y, err);
            CHECK_MSG(err < 3.f, "walker error %.2f m", err);
        }
    }
    // The clerk is knocked down, then dies: B sees both.
    rig.ga.ents[clerk_id].ragdoll = true;
    CHECK(rig.wait(3000, [&] {
        const auto c = rig.gb.peds_with_model(clerk_model);
        return !c.empty() && rig.gb.ents[c[0]].ragdoll;
    }));
    rig.ga.ents[clerk_id].dead = true;
    CHECK(rig.wait(3000, [&] {
        const auto c = rig.gb.peds_with_model(clerk_model);
        return !c.empty() && rig.gb.ents[c[0]].dead;
    }));
    std::printf("  people: B sees A's walker walk and A's clerk fall and die\n");

    // B goes far away: back to its own world, the copy goes, A keeps its taxi.
    rig.gb.me().pos = Vec3f{1500, 0, 10};
    CHECK(rig.wait(6000, [&] {
        return rig.gb.vehicles_with_model(taxi).empty() && rig.gb.peds_with_model(cabbie).empty() &&
               rig.gb.peds_with_model(walker_model).empty() && rig.gb.peds_with_model(clerk_model).empty();
    }));
    const int frames = rig.gb.suppressed_frames;
    rig.run(500);
    CHECK_MSG(rig.gb.suppressed_frames == frames, "B still hides its traffic far away");
    CHECK(rig.ga.ents.count(taxi_id) == 1);
    std::printf("  far apart: each has their own traffic again\n");

    rig.a.disconnect(&rig.ga, "end");
    rig.b.disconnect(&rig.gb, "end");
    server.stop_async();
    server.stop();
}

// Car paint, getting in as a passenger, and fists between players.
static void test_players_interact(uint16_t port, bool verbose)
{
    ServerConfig scfg;
    scfg.port = port;
    scfg.lan_discovery = false;
    scfg.name = "Fight";
    Server server(scfg, verbose ? LogFn([](const std::string& s) { std::printf("  [server] %s\n", s.c_str()); })
                                : LogFn{});
    CHECK(server.start_async());
    SessionConfig ca;
    ca.name = "Ann";
    ca.share_world = false;
    SessionConfig cb;
    cb.name = "Bob";
    cb.share_world = false;
    Rig rig(ca, cb);
    rig.ga.verbose = rig.gb.verbose = verbose;

    // A sits at the wheel of a red car with a spoiler.
    const uint64_t car_model = 0xCA7;
    FakeGame::Ent car;
    car.vehicle = true;
    car.model = car_model;
    car.scripted = true;
    car.pos = rig.ga.me().pos;
    car.look.dirt = 0.4f;
    car.look.items = {0x111, 0x222, 0x333};
    const uint64_t car_id = rig.ga.add(car);
    rig.ga.me().in_vehicle = car_id;
    rig.ga.me().seat = -1;
    rig.gb.me().pos = rig.ga.me().pos + Vec3f{4, 0, 0};

    rig.a.connect("127.0.0.1", port);
    CHECK(rig.wait(3000, [&] { return rig.a.state() == SessionState::Online; }));
    rig.b.connect("127.0.0.1", port);
    CHECK(rig.wait(3000, [&] { return rig.b.state() == SessionState::Online; }));
    const uint16_t aid = rig.a.my_id(), bid = rig.b.my_id();

    // B's copy of the car gets A's paint and parts.
    CHECK(rig.wait(8000, [&] {
        const auto cars = rig.gb.vehicles_with_model(car_model);
        return cars.size() == 1 && rig.gb.ents[cars[0]].look.items == car.look.items;
    }));
    {
        const auto cars = rig.gb.vehicles_with_model(car_model);
        CHECK(!cars.empty() && std::fabs(rig.gb.ents[cars[0]].look.dirt - 0.4f) < 0.01f);
    }
    // A repaints the car: B follows within the 10 s refresh.
    rig.ga.ents[car_id].look.items = {0x111, 0x999};
    CHECK(rig.wait(13000, [&] {
        const auto cars = rig.gb.vehicles_with_model(car_model);
        return cars.size() == 1 && rig.gb.ents[cars[0]].look.items == rig.ga.ents[car_id].look.items;
    }));
    std::printf("  B's copy of A's car has A's paint, also after a repaint\n");

    // B walks to the driver door of the car A drives: B goes for a passenger seat.
    CHECK(rig.wait(5000, [&] {
        auto d = rig.b.remote_debug(aid);
        return d && d->spawned && rig.gb.get(d->ped) && rig.gb.get(d->ped)->in_vehicle != 0;
    }));
    const uint64_t b_copy_car = rig.gb.vehicles_with_model(car_model).at(0);
    rig.gb.me().entering = b_copy_car;
    rig.gb.me().entering_seat = -1;
    CHECK(rig.wait(2000, [&] { return !rig.gb.enter_orders.empty(); }));
    if (!rig.gb.enter_orders.empty()) {
        CHECK(rig.gb.enter_orders[0].first == b_copy_car);
        CHECK_MSG(rig.gb.enter_orders[0].second == 0, "seat %d", rig.gb.enter_orders[0].second);
    }
    // B sits there: A sees B's copy in the passenger seat of the real car.
    rig.gb.me().entering = 0;
    rig.gb.me().in_vehicle = b_copy_car;
    rig.gb.me().seat = 0;
    CHECK(rig.wait(4000, [&] {
        auto d = rig.a.remote_debug(bid);
        const auto* e = d ? rig.ga.get(d->ped) : nullptr;
        return e && e->in_vehicle == car_id && e->seat == 0;
    }));
    CHECK_MSG(rig.ga.ents[car_id].in_vehicle == 0 && rig.ga.me().in_vehicle == car_id, "A lost the wheel");
    std::printf("  B gets in A's car as a passenger; A keeps driving\n");

    // Both get out. B punches A's copy three times: A takes three hits from
    // B's copy, the third one knocks A down; A's copy falls on B's screen.
    rig.ga.me().in_vehicle = 0;
    rig.ga.me().seat = -2;
    rig.ga.me().pos = rig.ga.me().pos + Vec3f{0, 3, 0};
    rig.gb.me().in_vehicle = 0;
    rig.gb.me().seat = -2;
    rig.gb.me().pos = rig.ga.me().pos + Vec3f{1.5f, 0, 0};
    std::optional<Session::RemoteDebug> a_on_b;
    CHECK(rig.wait(4000, [&] {
        a_on_b = rig.b.remote_debug(aid);
        const auto* e = a_on_b ? rig.gb.get(a_on_b->ped) : nullptr;
        return e && e->in_vehicle == 0 && e->hittable;
    }));
    for (int i = 0; i < 3 && a_on_b; ++i) {
        rig.gb.get(a_on_b->ped)->hits_pending = 1;
        const std::size_t before = rig.ga.hits_taken.size();
        CHECK(rig.wait(2000, [&] { return rig.ga.hits_taken.size() > before; }));
        rig.run(250);
    }
    CHECK_MSG(rig.ga.hits_taken.size() == 3, "A took %zu hits", rig.ga.hits_taken.size());
    if (rig.ga.hits_taken.size() == 3) {
        auto bd = rig.a.remote_debug(bid);
        CHECK(bd && rig.ga.hits_taken[0].attacker == FakeGame::id_of(bd->ped));
        CHECK(!rig.ga.hits_taken[0].knock_down && !rig.ga.hits_taken[1].knock_down);
        CHECK(rig.ga.hits_taken[2].knock_down);
    }
    // A goes down (ragdoll flag): B's copy of A falls too.
    rig.ga.me().ragdoll = true;
    CHECK(rig.wait(3000, [&] { return a_on_b && rig.gb.get(a_on_b->ped) && rig.gb.get(a_on_b->ped)->ragdoll; }));
    std::printf("  B's punches reach A (third one knocks A down); B sees A fall\n");

    // A's body pose reaches B's copy of A (same bones, rotations within a
    // fraction of a degree after packing), and stops when A stops sending.
    rig.ga.me().ragdoll = false;
    IGame::Pose pose;
    pose.rig = 0xAB12CD34;
    for (uint16_t i = 0; i < 80; ++i) {
        PoseBone b;
        b.index = static_cast<uint16_t>(i * 3);
        const float ang = 0.01f * i;
        b.q[0] = std::sin(ang);
        b.q[1] = 0.f;
        b.q[2] = 0.f;
        b.q[3] = std::cos(ang);
        if (i == 0) {
            b.has_pos = true;
            b.p[2] = 0.97f;
        }
        pose.bones.push_back(b);
    }
    rig.ga.my_pose = pose;
    CHECK(rig.wait(3000, [&] { return a_on_b && rig.gb.copy_poses.count(FakeGame::id_of(a_on_b->ped)); }));
    if (a_on_b && rig.gb.copy_poses.count(FakeGame::id_of(a_on_b->ped))) {
        const auto& got = rig.gb.copy_poses[FakeGame::id_of(a_on_b->ped)];
        CHECK(got.rig == pose.rig && got.bones.size() == pose.bones.size());
        float worst = 0.f;
        for (std::size_t i = 0; i < got.bones.size() && i < pose.bones.size(); ++i) {
            float dot = 0.f;
            for (int k = 0; k < 4; ++k)
                dot += got.bones[i].q[k] * pose.bones[i].q[k];
            worst = std::max(worst, 2.f * std::acos(std::min(1.f, std::fabs(dot))) * 57.2958f);
        }
        CHECK_MSG(worst < 0.5f, "pose error %.2f degrees", worst);
        CHECK(got.bones[0].has_pos && std::fabs(got.bones[0].p[2] - 0.97f) < 0.002f);
        std::printf("  B's copy of A follows A's pose (worst bone %.2f degrees)\n", worst);
    }
    rig.ga.my_pose.reset();
    CHECK(rig.wait(2000, [&] { return a_on_b && !rig.gb.copy_poses.count(FakeGame::id_of(a_on_b->ped)); }));

    rig.a.disconnect(&rig.ga, "end");
    rig.b.disconnect(&rig.gb, "end");
    server.stop_async();
    server.stop();
}

int main(int argc, char** argv)
{
    const std::string which = argc > 1 ? argv[1] : "all";
    const bool verbose = std::getenv("VIMP_VERBOSE") != nullptr;
    const uint16_t port = test_port();
    NetLibrary lib;
    auto run = [&](const char* name, const std::function<void()>& fn) {
        if (which != "all" && which != name)
            return;
        std::printf("[%s]\n", name);
        const int before = g_failures;
        fn();
        std::printf("  %s\n", g_failures == before ? "OK" : "FAILED");
    };
    run("i18n", [] {
        CHECK(std::string(tr("Players", "Jugadores")) == "Players");
        CHECK(localize("rejected: server full") == "rejected: server full");
        set_ui_lang(Lang::Es);
        CHECK(std::string(tr("Players", "Jugadores")) == "Jugadores");
        CHECK(localize("rejected: server full") == "rechazado: servidor lleno");
        CHECK(localize("Bob joined the game") == "Bob se unio a la partida");
        CHECK(localize("10.0.0.2 (your network, Wi-Fi)") == "10.0.0.2 (tu red, Wi-Fi)");
        CHECK(localize("disconnected") == "desconectado");
        set_ui_lang(Lang::En);
    });
    run("proto", test_proto);
    run("interp", test_interp);
    run("discovery", [&] { test_discovery(port); });
    run("reject", [&] { test_reject(static_cast<uint16_t>(port + 10)); });
    run("session", [&] { test_session(static_cast<uint16_t>(port + 20), verbose); });
    run("world", [&] { test_world_share(static_cast<uint16_t>(port + 30), verbose); });
    run("players", [&] { test_players_interact(static_cast<uint16_t>(port + 40), verbose); });
    std::printf(g_failures ? "%d failures\n" : "all OK\n", g_failures);
    return g_failures ? 1 : 0;
}
