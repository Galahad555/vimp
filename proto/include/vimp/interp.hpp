// Snapshot interpolation used to draw remote players and vehicles smoothly.
//
// Each snapshot carries the sender's own clock (time_ms). The receiver keeps an
// estimate of (local clock - sender clock) and draws the remote entity at
//   render_time = local_now - offset - delay
// in the sender's time line, interpolating between the two snapshots around it
// and extrapolating a little from the last velocity when packets are late.
#pragma once

#include "vimp/proto.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <deque>
#include <numbers>

namespace vimp {

inline float wrap_angle_rad(float a)
{
    constexpr float kPi = std::numbers::pi_v<float>;
    while (a > kPi)
        a -= 2.f * kPi;
    while (a < -kPi)
        a += 2.f * kPi;
    return a;
}

inline float lerp_angle_rad(float a, float b, float t)
{
    return wrap_angle_rad(a + wrap_angle_rad(b - a) * t);
}

inline float wrap_angle_deg(float a)
{
    while (a > 180.f)
        a -= 360.f;
    while (a < -180.f)
        a += 360.f;
    return a;
}

inline float lerp_angle_deg(float a, float b, float t)
{
    return wrap_angle_deg(a + wrap_angle_deg(b - a) * t);
}

inline Vec3f lerp(Vec3f a, Vec3f b, float t) { return a + (b - a) * t; }

inline Vec3f lerp_rot_rad(Vec3f a, Vec3f b, float t)
{
    return {lerp_angle_rad(a.x, b.x, t), lerp_angle_rad(a.y, b.y, t), lerp_angle_rad(a.z, b.z, t)};
}

// Blends two samples. Specialised for the two state types below.
inline PlayerState blend(const PlayerState& a, const PlayerState& b, float t)
{
    PlayerState out = t < 0.5f ? a : b;
    out.pos = lerp(a.pos, b.pos, t);
    out.vel = lerp(a.vel, b.vel, t);
    out.heading = lerp_angle_rad(a.heading, b.heading, t);
    out.aim = lerp(a.aim, b.aim, t);
    // Shots counted up to the later sample are fired once it is reached.
    out.shots = a.shots;
    return out;
}

inline VehicleState blend(const VehicleState& a, const VehicleState& b, float t)
{
    VehicleState out = t < 0.5f ? a : b;
    out.pos = lerp(a.pos, b.pos, t);
    out.vel = lerp(a.vel, b.vel, t);
    out.ang_vel = lerp(a.ang_vel, b.ang_vel, t);
    out.rot = lerp_rot_rad(a.rot, b.rot, t);
    out.steer = a.steer + (b.steer - a.steer) * t;
    return out;
}

inline PlayerState extrapolate(const PlayerState& s, float seconds)
{
    PlayerState out = s;
    out.pos = s.pos + s.vel * seconds;
    return out;
}

inline VehicleState extrapolate(const VehicleState& s, float seconds)
{
    VehicleState out = s;
    out.pos = s.pos + s.vel * seconds;
    // ang_vel is the rate of change of rot (rad/s), measured by the owner.
    out.rot = {wrap_angle_rad(s.rot.x + s.ang_vel.x * seconds),
               wrap_angle_rad(s.rot.y + s.ang_vel.y * seconds),
               wrap_angle_rad(s.rot.z + s.ang_vel.z * seconds)};
    return out;
}

struct InterpConfig {
    double delay_ms = 100.0;          // how far behind real time we draw
    double max_extrapolate_ms = 250.0;
    std::size_t max_snapshots = 32;
};

template <class State>
class InterpBuffer {
public:
    explicit InterpBuffer(InterpConfig cfg = {}) : cfg_(cfg) {}

    // local_now_ms: receiver clock when the packet arrived.
    void push(const State& s, double local_now_ms)
    {
        const double offset = local_now_ms - static_cast<double>(s.time_ms);
        if (!have_offset_) {
            offset_ = offset;
            have_offset_ = true;
        } else if (offset < offset_) {
            // A faster packet: the true offset is at most this.
            offset_ = offset;
        } else {
            // Slowly let the estimate drift up so clock drift and route changes recover.
            offset_ += std::min(offset - offset_, 0.02 * std::max(0.0, local_now_ms - last_push_local_));
        }
        last_push_local_ = local_now_ms;

        // Drop out-of-order or duplicate snapshots.
        if (!snaps_.empty() && s.time_ms <= snaps_.back().time_ms) {
            // time went backwards a lot = sender restarted its clock; start over.
            if (snaps_.back().time_ms - s.time_ms > 5000u) {
                snaps_.clear();
                offset_ = offset;
            } else {
                return;
            }
        }
        snaps_.push_back(s);
        while (snaps_.size() > cfg_.max_snapshots)
            snaps_.pop_front();
    }

    bool empty() const { return snaps_.empty(); }
    const State* latest() const { return snaps_.empty() ? nullptr : &snaps_.back(); }
    void clear()
    {
        snaps_.clear();
        have_offset_ = false;
    }

    // Returns the state to draw at local_now_ms.
    std::optional<State> sample(double local_now_ms) const
    {
        if (snaps_.empty())
            return std::nullopt;
        const double render = local_now_ms - offset_ - cfg_.delay_ms;
        if (snaps_.size() == 1 || render <= static_cast<double>(snaps_.front().time_ms))
            return render <= static_cast<double>(snaps_.front().time_ms) ? snaps_.front()
                                                                         : extrapolated(render);
        for (std::size_t i = snaps_.size() - 1; i > 0; --i) {
            const State& a = snaps_[i - 1];
            const State& b = snaps_[i];
            if (render >= static_cast<double>(a.time_ms) && render <= static_cast<double>(b.time_ms)) {
                const double span = static_cast<double>(b.time_ms - a.time_ms);
                const float t = span > 0.0 ? static_cast<float>((render - a.time_ms) / span) : 1.f;
                return blend(a, b, std::clamp(t, 0.f, 1.f));
            }
        }
        return extrapolated(render);
    }

    double offset_ms() const { return offset_; }

private:
    State extrapolated(double render) const
    {
        const State& last = snaps_.back();
        double ahead = render - static_cast<double>(last.time_ms);
        ahead = std::clamp(ahead, 0.0, cfg_.max_extrapolate_ms);
        return extrapolate(last, static_cast<float>(ahead / 1000.0));
    }

    InterpConfig cfg_;
    std::deque<State> snaps_;
    double offset_ = 0.0;
    bool have_offset_ = false;
    double last_push_local_ = 0.0;
};

} // namespace vimp
