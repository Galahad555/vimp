// Shared world, stage 2: people.
//
// Same scheme as world cars. The player in charge of an area shares the people
// of their world around them (pedestrians, shop staff...): PedClaim, then
// PedState a few times a second. Players following them hide their own people
// there and show copies that walk where the originals walk, fall when they fall
// and die when they die.
#include "vimp/session.hpp"

#include <algorithm>
#include <cmath>

namespace vimp {

namespace {
constexpr double kPedSpawnTimeoutMs = 6000;
constexpr float kPedTeleportDist = 6.f;

float distance(Vec3f a, Vec3f b) { return length(a - b); }
} // namespace

Session::WorldPed* Session::world_ped_by_entity(EntityRef e)
{
    if (!e.valid())
        return nullptr;
    for (auto& [id, p] : world_peds_)
        if (p.entity == e)
            return &p;
    return nullptr;
}

void Session::on_ped_message(IGame& game, const Message& msg, double now)
{
    (void)now;
    if (auto* m = std::get_if<PedSpawn>(&msg)) {
        WorldPed& p = world_peds_[m->net_id];
        p.net_id = m->net_id;
        p.owner = m->owner;
        p.model = m->model;
        p.latest.net_id = m->net_id;
        p.latest.pos = m->pos;
        p.latest.heading = m->heading;
        p.has_state = true;
        if (m->owner == my_id_ && m->local_key != 0) {
            auto pc = pending_peds_.find(m->local_key);
            if (pc != pending_peds_.end()) {
                p.entity = pc->second.entity;
                p.local_origin = true;
                p.spawn = WorldPed::Spawn::Ready;
                pending_peds_.erase(pc);
            }
        }
    } else if (auto* m = std::get_if<PedState>(&msg)) {
        auto it = world_peds_.find(m->net_id);
        if (it != world_peds_.end() && it->second.owner != my_id_) {
            it->second.latest = *m;
            it->second.has_state = true;
        }
    } else if (auto* m = std::get_if<PedRemove>(&msg)) {
        auto it = world_peds_.find(m->net_id);
        if (it != world_peds_.end()) {
            if (game.ready())
                despawn_world_ped(game, it->second);
            world_peds_.erase(it);
        }
    }
}

// Owner side: share the people around us, keep them updated, stop sharing the
// ones that went away.
void Session::share_world_peds(IGame& game, const LocalPlayer& me, double now, bool followers_near)
{
    for (auto it = pending_peds_.begin(); it != pending_peds_.end();)
        it = now - it->second.sent_ms > 5000 ? pending_peds_.erase(it) : std::next(it);
    if (!followers_near) {
        unshare_world_peds(me, true);
        return;
    }
    unshare_world_peds(me, false);

    // Updates of the ones we share: moving ones 5 times a second, still ones once.
    std::vector<uint16_t> gone;
    for (auto& [id, p] : world_peds_) {
        if (p.owner != my_id_ || !p.local_origin)
            continue;
        if (!p.entity.valid() || !game.entity_exists(p.entity)) {
            gone.push_back(id);
            continue;
        }
        if (now - p.last_sent_ms < (p.moving ? 200.0 : 1000.0))
            continue;
        p.last_sent_ms = now;
        // One read per shared person: nearby_peds is the batch read, but it is
        // cheaper to read just this one here.
        PedState s;
        s.net_id = id;
        s.time_ms = static_cast<uint32_t>(now);
        bool found = false;
        for (const auto& np : last_nearby_peds_)
            if (np.entity == p.entity) {
                s.pos = np.pos;
                s.heading = np.heading;
                s.vel = np.vel;
                s.flags = np.flags;
                if (length(np.vel) > 2.6f)
                    s.flags |= kPfRunning;
                s.health = np.health;
                found = true;
                break;
            }
        if (!found)
            s.pos = game.entity_pos(p.entity);
        if (!finite(s.pos))
            continue;
        p.moving = length(s.vel) > 0.3f;
        net_->send(s);
    }
    for (uint16_t id : gone) {
        net_->send(PedRemove{id});
        world_peds_.erase(id);
    }

    if (now < world_next_ped_scan_ms_)
        return;
    world_next_ped_scan_ms_ = now + 200.0;
    last_nearby_peds_ = game.nearby_peds(64);
    int shared = static_cast<int>(pending_peds_.size());
    for (const auto& [id, p] : world_peds_)
        if (p.owner == my_id_)
            ++shared;
    for (const auto& np : last_nearby_peds_) {
        if (shared >= cfg_.max_world_peds)
            break;
        if (np.mission || np.is_player || !np.human || np.in_vehicle || np.entity == me.ped)
            continue;
        if (distance(np.pos, me.pos) > cfg_.world_share_m || world_ped_by_entity(np.entity))
            continue;
        const bool pending = std::any_of(pending_peds_.begin(), pending_peds_.end(),
                                         [&](const auto& kv) { return kv.second.entity == np.entity; });
        if (pending)
            continue;
        bool is_copy = false;
        for (const auto& [rid, r] : remotes_)
            if (r.ped == np.entity)
                is_copy = true;
        if (is_copy)
            continue;
        const uint32_t key = next_claim_key_++;
        pending_peds_[key] = {np.entity, now};
        net_->send(PedClaim{key, np.model, np.pos, np.heading});
        ++shared;
    }
}

void Session::unshare_world_peds(const LocalPlayer& me, bool all)
{
    std::vector<uint16_t> gone;
    for (const auto& [id, p] : world_peds_) {
        if (p.owner != my_id_ || !p.local_origin)
            continue;
        if (all || !p.has_state || distance(p.latest.pos, me.pos) > cfg_.world_share_m + 30.f)
            gone.push_back(id);
    }
    for (uint16_t id : gone) {
        net_->send(PedRemove{id});
        world_peds_.erase(id);
    }
}

// Follower side: our own people near the player in charge go away.
void Session::cull_own_peds(IGame& game, const LocalPlayer& me)
{
    for (const auto& np : game.nearby_peds(64)) {
        if (np.mission || np.is_player || !np.human || np.entity == me.ped || world_ped_by_entity(np.entity))
            continue;
        bool keep = false;
        for (const auto& [rid, r] : remotes_)
            if (r.ped == np.entity)
                keep = true;
        for (const auto& [vid, v] : vehicles_)
            if (v.driver == np.entity)
                keep = true;
        if (keep)
            continue;
        EntityRef e = np.entity;
        game.delete_entity(e, false);
    }
}

void Session::despawn_world_ped(IGame& game, WorldPed& p)
{
    if (p.entity.valid() && !p.local_origin && game.entity_exists(p.entity))
        game.delete_entity(p.entity, false);
    p.entity = {};
    p.spawn = WorldPed::Spawn::None;
}

// Copies of other players' people: spawn near us, follow the original.
void Session::update_world_ped_copies(IGame& game, const LocalPlayer& me, double now)
{
    int busy = 0;
    for (const auto& [id, p] : world_peds_)
        if (p.spawn == WorldPed::Spawn::Requested)
            ++busy;
    for (auto& [id, p] : world_peds_) {
        if (p.owner == my_id_ || !p.has_state)
            continue;
        const PedState& s = p.latest;
        const float d = distance(s.pos, me.pos);
        if (p.spawn == WorldPed::Spawn::Ready && !game.entity_exists(p.entity)) {
            p.entity = {};
            p.spawn = WorldPed::Spawn::None;
        }
        if (d > cfg_.stream_out_m) {
            if (p.entity.valid())
                despawn_world_ped(game, p);
            continue;
        }
        switch (p.spawn) {
        case WorldPed::Spawn::None: {
            if (d > cfg_.stream_in_m || now < p.retry_after_ms || busy >= 3)
                continue;
            if (!game.model_valid(p.model)) {
                p.retry_after_ms = now + 60000;
                continue;
            }
            game.request_model(p.model);
            if (!game.model_loaded(p.model))
                continue;
            const int rc = game.request_ped(p.model, s.pos, s.heading);
            if (rc < 0) {
                p.retry_after_ms = now + 10000;
            } else if (rc > 0) {
                p.spawn = WorldPed::Spawn::Requested;
                p.spawn_requested_ms = now;
                ++busy;
            }
            continue;
        }
        case WorldPed::Spawn::Requested: {
            if (now - p.spawn_requested_ms > kPedSpawnTimeoutMs) {
                p.spawn = WorldPed::Spawn::None;
                p.retry_after_ms = now + 5000;
                game.release_model(p.model);
                continue;
            }
            std::vector<EntityRef> exclude;
            for (const auto& [rid, r] : remotes_)
                if (r.ped.valid())
                    exclude.push_back(r.ped);
            for (const auto& [oid, o] : world_peds_)
                if (o.entity.valid())
                    exclude.push_back(o.entity);
            for (const auto& [vid, v] : vehicles_)
                if (v.driver.valid())
                    exclude.push_back(v.driver);
            const EntityRef e = game.find_new_ped(p.model, s.pos, 6.f, exclude);
            if (!e.valid())
                continue;
            p.entity = e;
            p.spawn = WorldPed::Spawn::Ready;
            p.shown_ragdoll = p.shown_dead = false;
            game.setup_remote_ped(e);
            game.release_model(p.model);
            continue;
        }
        case WorldPed::Spawn::Ready:
            break;
        }

        // Dead and knocked down are shown once; otherwise walk where the original is.
        if (s.flags & kPfDead) {
            if (!p.shown_dead) {
                p.shown_dead = true;
                game.ped_kill(p.entity);
            }
            continue;
        }
        if (s.flags & kPfRagdoll) {
            if (!p.shown_ragdoll) {
                p.shown_ragdoll = true;
                game.ped_ragdoll(p.entity, 1500);
            }
            continue;
        }
        p.shown_ragdoll = false;
        if (now < p.next_move_ms)
            continue;
        p.next_move_ms = now + 250.0;
        const Vec3f cur = game.entity_pos(p.entity);
        const float err = finite(cur) ? distance(cur, s.pos) : 1e9f;
        const float speed = length(s.vel);
        if (err > kPedTeleportDist) {
            game.ped_teleport(p.entity, s.pos, s.heading);
        } else if (speed > 0.3f) {
            // Aim a little ahead of where it is, at its own pace.
            const Vec3f ahead = s.pos + s.vel * 0.5f;
            const float blend = (s.flags & kPfRunning) || speed > 2.6f ? 2.f : 1.f;
            game.ped_go_to(p.entity, ahead, blend, s.heading);
        } else if (err > 0.5f) {
            game.ped_go_to(p.entity, s.pos, 1.f, s.heading);
        } else {
            game.ped_stand_still(p.entity, s.heading);
        }
    }
}

} // namespace vimp
