// vimp protocol v1: messages shared by the client plugin, the server and the bot.
//
// Wire format: little-endian, one message per ENet packet, first byte = MsgType.
// Everything here is plain C++20 with no game or network dependency so it can be
// unit-tested on any platform.
#pragma once

#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <optional>
#include <string>
#include <string_view>
#include <algorithm>
#include <variant>
#include <vector>

namespace vimp {

inline constexpr uint16_t kProtocolVersion = 7;
inline constexpr uint16_t kDefaultPort = 7777;
inline constexpr std::size_t kMaxNameLen = 24;
inline constexpr std::size_t kMaxChatLen = 160;
inline constexpr std::size_t kMaxPlayers = 32;
inline constexpr std::size_t kMaxOutfitItems = 160;
inline constexpr std::size_t kMaxBodyText = 32 * 1024;
inline constexpr uint16_t kNoVehicle = 0;
inline constexpr uint16_t kNoPlayer = 0;

// ENet channels.
enum Channel : uint8_t {
    kChannelReliable = 0,   // handshake, join/leave, chat, ownership, spawns
    kChannelState = 1,      // unreliable sequenced player/vehicle states
    kChannelCount = 2,
};

struct Vec3f {
    float x = 0.f, y = 0.f, z = 0.f;
    constexpr bool operator==(const Vec3f&) const = default;
};

inline Vec3f operator+(Vec3f a, Vec3f b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline Vec3f operator-(Vec3f a, Vec3f b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline Vec3f operator*(Vec3f a, float s) { return {a.x * s, a.y * s, a.z * s}; }
inline float length(Vec3f a) { return std::sqrt(a.x * a.x + a.y * a.y + a.z * a.z); }
inline float length2d(Vec3f a) { return std::sqrt(a.x * a.x + a.y * a.y); }
inline bool finite(Vec3f a) { return std::isfinite(a.x) && std::isfinite(a.y) && std::isfinite(a.z); }

enum class MsgType : uint8_t {
    Hello = 1,
    Welcome = 2,
    Reject = 3,
    PlayerJoin = 4,
    PlayerLeave = 5,
    PlayerState = 6,
    VehicleClaim = 7,
    VehicleSpawn = 8,
    VehicleState = 9,
    VehicleOwner = 10,
    VehicleRemove = 11,
    WorldState = 12,
    Chat = 13,
    Ping = 14,
    Pong = 15,
    PlayerPing = 16,
    Appearance = 17,
    Body = 18,
    PedClaim = 19,
    PedSpawn = 20,
    PedState = 21,
    PedRemove = 22,
    VehicleLook = 23,
    PlayerHit = 24,
    PoseState = 25,
};

// Movement flags carried in PlayerState::flags.
enum PlayerFlags : uint8_t {
    kPfRunning = 1 << 0,
    kPfSprinting = 1 << 1,
    kPfJumping = 1 << 2,
    kPfRagdoll = 1 << 3,
    kPfDucking = 1 << 4,
    kPfDead = 1 << 5,
    kPfEnteringVehicle = 1 << 6,
    // Another player nearby is in charge of the world here: this player hides
    // their own traffic and shows that player's cars instead.
    kPfWorldFollower = 1 << 7,
};

// What a networked vehicle is.
enum VehicleKind : uint8_t {
    kVehPlayer = 0,  // a car a player drives or drove
    kVehWorld = 1,   // traffic or a parked car shared by the player in charge of the area
};

// Client -> server. First message after connecting.
struct Hello {
    uint16_t protocol = kProtocolVersion;
    std::string name;
    std::string mod_version;
};

// Server -> client. Accepts the connection.
struct Welcome {
    uint16_t your_id = kNoPlayer;
    uint16_t tick_rate_hz = 20;
    std::string server_name;
};

// Server -> client. Refuses the connection; the server disconnects right after.
struct Reject {
    std::string reason;
};

struct PlayerJoin {
    uint16_t id = kNoPlayer;
    std::string name;
};

struct PlayerLeave {
    uint16_t id = kNoPlayer;
};

// Both directions. The client leaves id = 0; the server fills in the sender id.
struct PlayerState {
    uint16_t id = kNoPlayer;
    uint32_t time_ms = 0;        // sender clock, used for interpolation
    Vec3f pos;
    float heading = 0.f;         // radians, game convention
    Vec3f vel;
    uint8_t flags = 0;
    uint16_t vehicle = kNoVehicle; // network vehicle id the player sits in
    int8_t seat = -2;              // -1 driver, 0.. passengers, -2 none
    uint64_t model = 0;            // player's ped model (64-bit key), informational in v1
    uint8_t health = 100;          // 0..100
    // Hands: the weapon held (game hash, 0 = unknown), what the player does
    // with it (ActionFlags), where they aim, and a count of shots fired.
    uint32_t weapon = 0;
    uint8_t action = 0;
    Vec3f aim;
    uint8_t shots = 0;
};

// PlayerState::action bits.
enum ActionFlags : uint8_t {
    kActAiming = 1 << 0,
    kActShooting = 1 << 1,
    kActMelee = 1 << 2,        // in a fist fight / swinging a melee weapon
    kActArmed = 1 << 3,        // holds a gun (not fists or a melee weapon)
};

// Client -> server. "I am driving this car; make it networked or give it to me".
// net_id = 0 means a new vehicle from the local world (local_key identifies it in the reply).
struct VehicleClaim {
    uint16_t net_id = kNoVehicle;
    uint32_t local_key = 0;
    uint64_t model = 0;
    Vec3f pos;
    Vec3f rot;                     // radians, rotation order 2 (game default); z = heading
    uint8_t color_primary = 0;     // reserved for later
    uint8_t kind = kVehPlayer;
    uint64_t driver_model = 0;     // world cars: the model of the person driving it (0 = empty)
};

// Server -> clients. A networked vehicle exists. Sent to everyone, including the owner;
// the owner matches local_key to bind it to the car it already has.
struct VehicleSpawn {
    uint16_t net_id = kNoVehicle;
    uint16_t owner = kNoPlayer;
    uint32_t local_key = 0;
    uint64_t model = 0;
    Vec3f pos;
    Vec3f rot;
    uint8_t kind = kVehPlayer;
    uint64_t driver_model = 0;
};

// Owner -> server -> others.
struct VehicleState {
    uint16_t net_id = kNoVehicle;
    uint32_t time_ms = 0;
    Vec3f pos;
    Vec3f rot;                     // radians, z = heading
    Vec3f vel;
    Vec3f ang_vel;                 // rad/s of rot, measured by the owner
    float steer = 0.f;
    uint8_t flags = 0;             // bit0 engine on, bit1 lights
    uint8_t health = 100;
};

struct VehicleOwner {
    uint16_t net_id = kNoVehicle;
    uint16_t owner = kNoPlayer;
};

struct VehicleRemove {
    uint16_t net_id = kNoVehicle;
};

// World authority -> server -> others (and server -> new players).
struct WorldState {
    uint8_t hour = 12;
    uint8_t minute = 0;
    uint32_t weather_prev = 0;
    uint32_t weather_next = 0;
    float weather_blend = 0.f;
};

struct Chat {
    uint16_t from = kNoPlayer;     // 0 = server message
    std::string text;
};

struct Ping {
    uint32_t time_ms = 0;
};

struct Pong {
    uint32_t time_ms = 0;
};

struct PlayerPing {
    uint16_t id = kNoPlayer;
    uint16_t ping_ms = 0;
};

// The look of a player: the outfit items (clothes, hair, head, body...) the
// game keeps for the player's ped, each as (variant << 32 | item hash), the form
// MISC::_INSERT_OUTFIT_COLLECTION_ITEM takes. Client -> server with id 0; the
// server relays it with the sender's id and gives the latest one to new players.
struct Appearance {
    uint16_t id = kNoPlayer;
    uint16_t revision = 0;
    uint64_t model = 0;                 // the player's ped model (informative)
    std::vector<uint64_t> items;
};

// The body made in Modmee (size, skin tone, body sliders) as Modmee's own text
// lines. Relayed like Appearance. Empty text = the game's own body.
struct Body {
    uint16_t id = kNoPlayer;
    uint16_t revision = 0;
    std::string text;
};

// Shared world, people: the player in charge of an area shares the people
// around them (pedestrians, shop staff...). Same scheme as world cars.
// Client -> server: "this person of my world is shared now".
struct PedClaim {
    uint32_t local_key = 0;
    uint64_t model = 0;
    Vec3f pos;
    float heading = 0.f;
};

// Server -> clients. A shared person exists; the owner matches local_key.
struct PedSpawn {
    uint16_t net_id = 0;
    uint16_t owner = kNoPlayer;
    uint32_t local_key = 0;
    uint64_t model = 0;
    Vec3f pos;
    float heading = 0.f;
};

// Owner -> server -> others. flags: PlayerFlags (running, ragdoll, dead...).
struct PedState {
    uint16_t net_id = 0;
    uint32_t time_ms = 0;
    Vec3f pos;
    float heading = 0.f;
    Vec3f vel;
    uint8_t flags = 0;
    uint8_t health = 100;
};

// Owner -> server -> everyone: no longer shared.
struct PedRemove {
    uint16_t net_id = 0;
};

// A networked car's look: its mod items (paint, livery, wheels, parts...) and
// dirt. Owner -> server -> others; the server keeps the latest for new players.
inline constexpr std::size_t kMaxLookItems = 512;
struct VehicleLook {
    uint16_t net_id = 0;
    float dirt = 0.f;
    std::vector<uint32_t> items;
};

// A player hit another one (fist, kick, bullet...). Attacker -> server -> target.
// The attacker leaves attacker = 0; the server fills in the sender id.
struct PlayerHit {
    uint16_t target = kNoPlayer;
    uint16_t attacker = kNoPlayer;
    uint8_t damage = 0;          // health points on a 0..100 scale
    uint8_t flags = 0;           // kHitKnockDown...
    Vec3f from;                  // attacker position
};
enum HitFlags : uint8_t {
    kHitKnockDown = 1 << 0,
    kHitShot = 1 << 1,
};

// A player's body pose: the bones their animation sets this frame, as
// rotations (and, for a few root bones, positions) relative to the parent.
// Client -> server (id 0) -> others, unreliable, ~20 per second.
inline constexpr std::size_t kMaxPoseBones = 160;
struct PoseBone {
    uint16_t index = 0;          // bone index in the rig
    float q[4] = {0, 0, 0, 1};   // x y z w
    bool has_pos = false;
    float p[3] = {0, 0, 0};
};
struct PoseState {
    uint16_t id = kNoPlayer;
    uint32_t time_ms = 0;
    uint32_t rig = 0;            // hash of the skeleton layout: copies with another rig skip it
    std::vector<PoseBone> bones;
};

// Quaternion in 6 bytes: drop the largest component (it follows from the
// others), keep the three others at 15 bits each, and which one was dropped.
inline void pack_quat(const float in[4], uint8_t out[6])
{
    float q[4] = {in[0], in[1], in[2], in[3]};
    float n = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
    if (!(n > 1e-6f) || !std::isfinite(n)) {
        q[0] = q[1] = q[2] = 0.f;
        q[3] = n = 1.f;
    }
    int big = 0;
    for (int i = 1; i < 4; ++i)
        if (std::fabs(q[i]) > std::fabs(q[big]))
            big = i;
    const float sign = q[big] < 0.f ? -1.f : 1.f;
    uint64_t bits = static_cast<uint64_t>(big);
    int shift = 2;
    for (int i = 0; i < 4; ++i) {
        if (i == big)
            continue;
        // the three small ones lie in [-1/sqrt2, 1/sqrt2]
        const float v = std::clamp(q[i] * sign / n * 1.41421356f, -1.f, 1.f);
        const auto u = static_cast<uint64_t>(std::lround((v + 1.f) * 0.5f * 32767.f));
        bits |= (u & 0x7FFF) << shift;
        shift += 15;
    }
    for (int i = 0; i < 6; ++i)
        out[i] = static_cast<uint8_t>(bits >> (8 * i));
}
inline void unpack_quat(const uint8_t in[6], float q[4])
{
    uint64_t bits = 0;
    for (int i = 0; i < 6; ++i)
        bits |= static_cast<uint64_t>(in[i]) << (8 * i);
    const int big = static_cast<int>(bits & 3);
    int shift = 2;
    float sum = 0.f;
    for (int i = 0; i < 4; ++i) {
        if (i == big)
            continue;
        const float u = static_cast<float>((bits >> shift) & 0x7FFF) / 32767.f;
        q[i] = (u * 2.f - 1.f) * 0.70710678f;
        sum += q[i] * q[i];
        shift += 15;
    }
    q[big] = std::sqrt(std::max(0.f, 1.f - sum));
}

using Message = std::variant<Hello, Welcome, Reject, PlayerJoin, PlayerLeave, PlayerState,
                             VehicleClaim, VehicleSpawn, VehicleState, VehicleOwner, VehicleRemove,
                             WorldState, Chat, Ping, Pong, PlayerPing, Appearance, Body,
                             PedClaim, PedSpawn, PedState, PedRemove, VehicleLook, PlayerHit, PoseState>;

// ---------------------------------------------------------------------------
// Serialization

class Writer {
public:
    void u8(uint8_t v) { buf_.push_back(v); }
    void i8(int8_t v) { u8(static_cast<uint8_t>(v)); }
    void u16(uint16_t v) { raw(&v, 2); }
    void u32(uint32_t v) { raw(&v, 4); }
    void u64(uint64_t v) { raw(&v, 8); }
    void f32(float v) { raw(&v, 4); }
    void vec(Vec3f v) { f32(v.x); f32(v.y); f32(v.z); }
    void str(std::string_view s, std::size_t max_len)
    {
        if (s.size() > max_len)
            s = s.substr(0, max_len);
        u8(static_cast<uint8_t>(s.size()));
        raw(s.data(), s.size());
    }
    void lstr(std::string_view s, std::size_t max_len)
    {
        if (s.size() > max_len)
            s = s.substr(0, max_len);
        u16(static_cast<uint16_t>(s.size()));
        raw(s.data(), s.size());
    }
    const std::vector<uint8_t>& data() const { return buf_; }
    std::vector<uint8_t>&& take() { return std::move(buf_); }

private:
    void raw(const void* p, std::size_t n)
    {
        // Little-endian hosts only (x86-64 / ARM64), which is everything we target.
        const auto* b = static_cast<const uint8_t*>(p);
        buf_.insert(buf_.end(), b, b + n);
    }
    std::vector<uint8_t> buf_;
};

class Reader {
public:
    Reader(const uint8_t* data, std::size_t size) : p_(data), end_(data + size) {}
    bool ok() const { return ok_; }
    bool at_end() const { return p_ == end_; }
    void fail() { ok_ = false; }
    uint8_t u8() { uint8_t v = 0; raw(&v, 1); return v; }
    int8_t i8() { return static_cast<int8_t>(u8()); }
    uint16_t u16() { uint16_t v = 0; raw(&v, 2); return v; }
    uint32_t u32() { uint32_t v = 0; raw(&v, 4); return v; }
    uint64_t u64() { uint64_t v = 0; raw(&v, 8); return v; }
    float f32() { float v = 0; raw(&v, 4); return v; }
    Vec3f vec() { Vec3f v; v.x = f32(); v.y = f32(); v.z = f32(); return v; }
    std::string str(std::size_t max_len)
    {
        const std::size_t n = u8();
        if (n > max_len || static_cast<std::size_t>(end_ - p_) < n) {
            ok_ = false;
            return {};
        }
        std::string s(reinterpret_cast<const char*>(p_), n);
        p_ += n;
        return s;
    }

    std::string lstr(std::size_t max_len)
    {
        const std::size_t n = u16();
        if (n > max_len || static_cast<std::size_t>(end_ - p_) < n) {
            ok_ = false;
            return {};
        }
        std::string s(reinterpret_cast<const char*>(p_), n);
        p_ += n;
        return s;
    }

private:
    void raw(void* out, std::size_t n)
    {
        if (!ok_ || static_cast<std::size_t>(end_ - p_) < n) {
            ok_ = false;
            std::memset(out, 0, n);
            return;
        }
        std::memcpy(out, p_, n);
        p_ += n;
    }
    const uint8_t* p_;
    const uint8_t* end_;
    bool ok_ = true;
};

namespace detail {

inline void write_body(Writer& w, const Hello& m)
{
    w.u16(m.protocol);
    w.str(m.name, kMaxNameLen);
    w.str(m.mod_version, 32);
}
inline void read_body(Reader& r, Hello& m)
{
    m.protocol = r.u16();
    m.name = r.str(255);
    m.mod_version = r.str(255);
}
inline void write_body(Writer& w, const Welcome& m)
{
    w.u16(m.your_id);
    w.u16(m.tick_rate_hz);
    w.str(m.server_name, 64);
}
inline void read_body(Reader& r, Welcome& m)
{
    m.your_id = r.u16();
    m.tick_rate_hz = r.u16();
    m.server_name = r.str(255);
}
inline void write_body(Writer& w, const Reject& m) { w.str(m.reason, 200); }
inline void read_body(Reader& r, Reject& m) { m.reason = r.str(255); }
inline void write_body(Writer& w, const PlayerJoin& m)
{
    w.u16(m.id);
    w.str(m.name, kMaxNameLen);
}
inline void read_body(Reader& r, PlayerJoin& m)
{
    m.id = r.u16();
    m.name = r.str(255);
}
inline void write_body(Writer& w, const PlayerLeave& m) { w.u16(m.id); }
inline void read_body(Reader& r, PlayerLeave& m) { m.id = r.u16(); }
inline void write_body(Writer& w, const PlayerState& m)
{
    w.u16(m.id);
    w.u32(m.time_ms);
    w.vec(m.pos);
    w.f32(m.heading);
    w.vec(m.vel);
    w.u8(m.flags);
    w.u16(m.vehicle);
    w.i8(m.seat);
    w.u64(m.model);
    w.u8(m.health);
    w.u32(m.weapon);
    w.u8(m.action);
    w.vec(m.aim);
    w.u8(m.shots);
}
inline void read_body(Reader& r, PlayerState& m)
{
    m.id = r.u16();
    m.time_ms = r.u32();
    m.pos = r.vec();
    m.heading = r.f32();
    m.vel = r.vec();
    m.flags = r.u8();
    m.vehicle = r.u16();
    m.seat = r.i8();
    m.model = r.u64();
    m.health = r.u8();
    m.weapon = r.u32();
    m.action = r.u8();
    m.aim = r.vec();
    m.shots = r.u8();
}
inline void write_body(Writer& w, const VehicleClaim& m)
{
    w.u16(m.net_id);
    w.u32(m.local_key);
    w.u64(m.model);
    w.vec(m.pos);
    w.vec(m.rot);
    w.u8(m.color_primary);
    w.u8(m.kind);
    w.u64(m.driver_model);
}
inline void read_body(Reader& r, VehicleClaim& m)
{
    m.net_id = r.u16();
    m.local_key = r.u32();
    m.model = r.u64();
    m.pos = r.vec();
    m.rot = r.vec();
    m.color_primary = r.u8();
    m.kind = r.u8();
    m.driver_model = r.u64();
}
inline void write_body(Writer& w, const VehicleSpawn& m)
{
    w.u16(m.net_id);
    w.u16(m.owner);
    w.u32(m.local_key);
    w.u64(m.model);
    w.vec(m.pos);
    w.vec(m.rot);
    w.u8(m.kind);
    w.u64(m.driver_model);
}
inline void read_body(Reader& r, VehicleSpawn& m)
{
    m.net_id = r.u16();
    m.owner = r.u16();
    m.local_key = r.u32();
    m.model = r.u64();
    m.pos = r.vec();
    m.rot = r.vec();
    m.kind = r.u8();
    m.driver_model = r.u64();
}
inline void write_body(Writer& w, const VehicleState& m)
{
    w.u16(m.net_id);
    w.u32(m.time_ms);
    w.vec(m.pos);
    w.vec(m.rot);
    w.vec(m.vel);
    w.vec(m.ang_vel);
    w.f32(m.steer);
    w.u8(m.flags);
    w.u8(m.health);
}
inline void read_body(Reader& r, VehicleState& m)
{
    m.net_id = r.u16();
    m.time_ms = r.u32();
    m.pos = r.vec();
    m.rot = r.vec();
    m.vel = r.vec();
    m.ang_vel = r.vec();
    m.steer = r.f32();
    m.flags = r.u8();
    m.health = r.u8();
}
inline void write_body(Writer& w, const VehicleOwner& m)
{
    w.u16(m.net_id);
    w.u16(m.owner);
}
inline void read_body(Reader& r, VehicleOwner& m)
{
    m.net_id = r.u16();
    m.owner = r.u16();
}
inline void write_body(Writer& w, const VehicleRemove& m) { w.u16(m.net_id); }
inline void read_body(Reader& r, VehicleRemove& m) { m.net_id = r.u16(); }
inline void write_body(Writer& w, const WorldState& m)
{
    w.u8(m.hour);
    w.u8(m.minute);
    w.u32(m.weather_prev);
    w.u32(m.weather_next);
    w.f32(m.weather_blend);
}
inline void read_body(Reader& r, WorldState& m)
{
    m.hour = r.u8();
    m.minute = r.u8();
    m.weather_prev = r.u32();
    m.weather_next = r.u32();
    m.weather_blend = r.f32();
}
inline void write_body(Writer& w, const Chat& m)
{
    w.u16(m.from);
    w.str(m.text, kMaxChatLen);
}
inline void read_body(Reader& r, Chat& m)
{
    m.from = r.u16();
    m.text = r.str(255);
}
inline void write_body(Writer& w, const Ping& m) { w.u32(m.time_ms); }
inline void read_body(Reader& r, Ping& m) { m.time_ms = r.u32(); }
inline void write_body(Writer& w, const Pong& m) { w.u32(m.time_ms); }
inline void read_body(Reader& r, Pong& m) { m.time_ms = r.u32(); }
inline void write_body(Writer& w, const PlayerPing& m)
{
    w.u16(m.id);
    w.u16(m.ping_ms);
}
inline void read_body(Reader& r, PlayerPing& m)
{
    m.id = r.u16();
    m.ping_ms = r.u16();
}

inline void write_body(Writer& w, const Appearance& m)
{
    w.u16(m.id);
    w.u16(m.revision);
    w.u64(m.model);
    const std::size_t n = std::min(m.items.size(), kMaxOutfitItems);
    w.u16(static_cast<uint16_t>(n));
    for (std::size_t i = 0; i < n; ++i)
        w.u64(m.items[i]);
}
inline void read_body(Reader& r, Appearance& m)
{
    m.id = r.u16();
    m.revision = r.u16();
    m.model = r.u64();
    const std::size_t n = r.u16();
    if (n > kMaxOutfitItems) {
        r.fail();
        return;
    }
    m.items.resize(n);
    for (auto& it : m.items)
        it = r.u64();
}

inline void write_body(Writer& w, const Body& m)
{
    w.u16(m.id);
    w.u16(m.revision);
    w.lstr(m.text, kMaxBodyText);
}
inline void read_body(Reader& r, Body& m)
{
    m.id = r.u16();
    m.revision = r.u16();
    m.text = r.lstr(kMaxBodyText);
}

inline void write_body(Writer& w, const PedClaim& m)
{
    w.u32(m.local_key);
    w.u64(m.model);
    w.vec(m.pos);
    w.f32(m.heading);
}
inline void read_body(Reader& r, PedClaim& m)
{
    m.local_key = r.u32();
    m.model = r.u64();
    m.pos = r.vec();
    m.heading = r.f32();
}
inline void write_body(Writer& w, const PedSpawn& m)
{
    w.u16(m.net_id);
    w.u16(m.owner);
    w.u32(m.local_key);
    w.u64(m.model);
    w.vec(m.pos);
    w.f32(m.heading);
}
inline void read_body(Reader& r, PedSpawn& m)
{
    m.net_id = r.u16();
    m.owner = r.u16();
    m.local_key = r.u32();
    m.model = r.u64();
    m.pos = r.vec();
    m.heading = r.f32();
}
inline void write_body(Writer& w, const PedState& m)
{
    w.u16(m.net_id);
    w.u32(m.time_ms);
    w.vec(m.pos);
    w.f32(m.heading);
    w.vec(m.vel);
    w.u8(m.flags);
    w.u8(m.health);
}
inline void read_body(Reader& r, PedState& m)
{
    m.net_id = r.u16();
    m.time_ms = r.u32();
    m.pos = r.vec();
    m.heading = r.f32();
    m.vel = r.vec();
    m.flags = r.u8();
    m.health = r.u8();
}
inline void write_body(Writer& w, const PedRemove& m) { w.u16(m.net_id); }
inline void read_body(Reader& r, PedRemove& m) { m.net_id = r.u16(); }
inline void write_body(Writer& w, const VehicleLook& m)
{
    w.u16(m.net_id);
    w.f32(m.dirt);
    const std::size_t n = std::min(m.items.size(), kMaxLookItems);
    w.u16(static_cast<uint16_t>(n));
    for (std::size_t i = 0; i < n; ++i)
        w.u32(m.items[i]);
}
inline void read_body(Reader& r, VehicleLook& m)
{
    m.net_id = r.u16();
    m.dirt = r.f32();
    const std::size_t n = r.u16();
    if (n > kMaxLookItems) {
        r.fail();
        return;
    }
    m.items.resize(n);
    for (auto& it : m.items)
        it = r.u32();
}
inline void write_body(Writer& w, const PoseState& m)
{
    w.u16(m.id);
    w.u32(m.time_ms);
    w.u32(m.rig);
    const std::size_t n = std::min(m.bones.size(), kMaxPoseBones);
    w.u8(static_cast<uint8_t>(n));
    for (std::size_t i = 0; i < n; ++i) {
        const PoseBone& b = m.bones[i];
        w.u16(static_cast<uint16_t>((b.index & 0x7FFF) | (b.has_pos ? 0x8000 : 0)));
        uint8_t q[6];
        pack_quat(b.q, q);
        for (uint8_t c : q)
            w.u8(c);
        if (b.has_pos) {
            for (float f : b.p) {   // millimetres, +-32 m
                const float mm = std::clamp(f * 1000.f, -32767.f, 32767.f);
                w.u16(static_cast<uint16_t>(static_cast<int16_t>(std::lround(std::isfinite(mm) ? mm : 0.f))));
            }
        }
    }
}
inline void read_body(Reader& r, PoseState& m)
{
    m.id = r.u16();
    m.time_ms = r.u32();
    m.rig = r.u32();
    const std::size_t n = r.u8();
    if (n > kMaxPoseBones) {
        r.fail();
        return;
    }
    m.bones.resize(n);
    for (auto& b : m.bones) {
        const uint16_t ix = r.u16();
        b.index = ix & 0x7FFF;
        b.has_pos = (ix & 0x8000) != 0;
        uint8_t q[6];
        for (auto& c : q)
            c = r.u8();
        unpack_quat(q, b.q);
        if (b.has_pos)
            for (float& f : b.p)
                f = static_cast<float>(static_cast<int16_t>(r.u16())) / 1000.f;
    }
}
inline void write_body(Writer& w, const PlayerHit& m)
{
    w.u16(m.target);
    w.u16(m.attacker);
    w.u8(m.damage);
    w.u8(m.flags);
    w.vec(m.from);
}
inline void read_body(Reader& r, PlayerHit& m)
{
    m.target = r.u16();
    m.attacker = r.u16();
    m.damage = r.u8();
    m.flags = r.u8();
    m.from = r.vec();
}

template <class T> struct TypeOf;
template <> struct TypeOf<Hello> { static constexpr MsgType v = MsgType::Hello; };
template <> struct TypeOf<Welcome> { static constexpr MsgType v = MsgType::Welcome; };
template <> struct TypeOf<Reject> { static constexpr MsgType v = MsgType::Reject; };
template <> struct TypeOf<PlayerJoin> { static constexpr MsgType v = MsgType::PlayerJoin; };
template <> struct TypeOf<PlayerLeave> { static constexpr MsgType v = MsgType::PlayerLeave; };
template <> struct TypeOf<PlayerState> { static constexpr MsgType v = MsgType::PlayerState; };
template <> struct TypeOf<VehicleClaim> { static constexpr MsgType v = MsgType::VehicleClaim; };
template <> struct TypeOf<VehicleSpawn> { static constexpr MsgType v = MsgType::VehicleSpawn; };
template <> struct TypeOf<VehicleState> { static constexpr MsgType v = MsgType::VehicleState; };
template <> struct TypeOf<VehicleOwner> { static constexpr MsgType v = MsgType::VehicleOwner; };
template <> struct TypeOf<VehicleRemove> { static constexpr MsgType v = MsgType::VehicleRemove; };
template <> struct TypeOf<WorldState> { static constexpr MsgType v = MsgType::WorldState; };
template <> struct TypeOf<Chat> { static constexpr MsgType v = MsgType::Chat; };
template <> struct TypeOf<Ping> { static constexpr MsgType v = MsgType::Ping; };
template <> struct TypeOf<Pong> { static constexpr MsgType v = MsgType::Pong; };
template <> struct TypeOf<PlayerPing> { static constexpr MsgType v = MsgType::PlayerPing; };
template <> struct TypeOf<Appearance> { static constexpr MsgType v = MsgType::Appearance; };
template <> struct TypeOf<Body> { static constexpr MsgType v = MsgType::Body; };
template <> struct TypeOf<PedClaim> { static constexpr MsgType v = MsgType::PedClaim; };
template <> struct TypeOf<PedSpawn> { static constexpr MsgType v = MsgType::PedSpawn; };
template <> struct TypeOf<PedState> { static constexpr MsgType v = MsgType::PedState; };
template <> struct TypeOf<PedRemove> { static constexpr MsgType v = MsgType::PedRemove; };
template <> struct TypeOf<VehicleLook> { static constexpr MsgType v = MsgType::VehicleLook; };
template <> struct TypeOf<PlayerHit> { static constexpr MsgType v = MsgType::PlayerHit; };
template <> struct TypeOf<PoseState> { static constexpr MsgType v = MsgType::PoseState; };

template <class T>
std::optional<Message> read_as(Reader& r)
{
    T m{};
    read_body(r, m);
    if (!r.ok())
        return std::nullopt;
    return Message{std::move(m)};
}

} // namespace detail

template <class T>
std::vector<uint8_t> encode(const T& msg)
{
    Writer w;
    w.u8(static_cast<uint8_t>(detail::TypeOf<T>::v));
    detail::write_body(w, msg);
    return w.take();
}

inline std::vector<uint8_t> encode(const Message& msg)
{
    return std::visit([](const auto& m) { return encode(m); }, msg);
}

// Returns nullopt for unknown types or truncated packets. Trailing bytes are
// accepted so that later protocol minor additions stay readable.
inline std::optional<Message> decode(const uint8_t* data, std::size_t size)
{
    if (size < 1)
        return std::nullopt;
    Reader r(data + 1, size - 1);
    switch (static_cast<MsgType>(data[0])) {
    case MsgType::Hello: return detail::read_as<Hello>(r);
    case MsgType::Welcome: return detail::read_as<Welcome>(r);
    case MsgType::Reject: return detail::read_as<Reject>(r);
    case MsgType::PlayerJoin: return detail::read_as<PlayerJoin>(r);
    case MsgType::PlayerLeave: return detail::read_as<PlayerLeave>(r);
    case MsgType::PlayerState: return detail::read_as<PlayerState>(r);
    case MsgType::VehicleClaim: return detail::read_as<VehicleClaim>(r);
    case MsgType::VehicleSpawn: return detail::read_as<VehicleSpawn>(r);
    case MsgType::VehicleState: return detail::read_as<VehicleState>(r);
    case MsgType::VehicleOwner: return detail::read_as<VehicleOwner>(r);
    case MsgType::VehicleRemove: return detail::read_as<VehicleRemove>(r);
    case MsgType::WorldState: return detail::read_as<WorldState>(r);
    case MsgType::Chat: return detail::read_as<Chat>(r);
    case MsgType::Ping: return detail::read_as<Ping>(r);
    case MsgType::Pong: return detail::read_as<Pong>(r);
    case MsgType::PlayerPing: return detail::read_as<PlayerPing>(r);
    case MsgType::Appearance: return detail::read_as<Appearance>(r);
    case MsgType::Body: return detail::read_as<Body>(r);
    case MsgType::PedClaim: return detail::read_as<PedClaim>(r);
    case MsgType::PedSpawn: return detail::read_as<PedSpawn>(r);
    case MsgType::PedState: return detail::read_as<PedState>(r);
    case MsgType::PedRemove: return detail::read_as<PedRemove>(r);
    case MsgType::VehicleLook: return detail::read_as<VehicleLook>(r);
    case MsgType::PlayerHit: return detail::read_as<PlayerHit>(r);
    case MsgType::PoseState: return detail::read_as<PoseState>(r);
    }
    return std::nullopt;
}

inline std::optional<Message> decode(const std::vector<uint8_t>& bytes)
{
    return decode(bytes.data(), bytes.size());
}

// Reliable messages go on channel 0; states on channel 1, unreliable.
inline bool is_state_message(const Message& m)
{
    return std::holds_alternative<PlayerState>(m) || std::holds_alternative<VehicleState>(m) ||
           std::holds_alternative<PedState>(m) || std::holds_alternative<PoseState>(m);
}

// Keeps printable ASCII and common UTF-8 bytes, strips control characters.
inline std::string sanitize_text(std::string_view in, std::size_t max_len)
{
    std::string out;
    out.reserve(in.size());
    for (unsigned char c : in) {
        if (c < 0x20 || c == 0x7F)
            continue;
        out.push_back(static_cast<char>(c));
        if (out.size() >= max_len)
            break;
    }
    while (!out.empty() && out.back() == ' ')
        out.pop_back();
    std::size_t start = 0;
    while (start < out.size() && out[start] == ' ')
        ++start;
    return out.substr(start);
}

} // namespace vimp
