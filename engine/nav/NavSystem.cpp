#include <algorithm>
#include <cmath>

#include "engine/assets/AssetLibrary.h"
#include "engine/core/CpuProfiler.h"
#include "engine/core/Log.h"
#include "engine/nav/Navigation.h"
#include "engine/core/Calc.h"

namespace orange {

void NavSystem::keep(State& out) const {
    if (copy_ == nullptr || copy_->version() != map.version()) copy_ = std::make_shared<const NavMap>(map);
    out = {waiting_, arrived_, picks_, updates_, copy_};
}

void NavSystem::putBack(const State& s) {
    waiting_ = s.waiting;
    arrived_ = s.arrived;
    picks_ = s.picks;
    updates_ = s.updates;
    if (map.version() != s.map->version()) map = *s.map;
    copy_ = s.map;
}

void NavSystem::stop() {
    map.clear();
    waiting_.clear();
    arrived_.clear();
    picks_ = 0;
    updates_ = 0;
}

void NavSystem::halt(Scene& scene, Entity e) {
    if (NavAgent* a = scene.get<NavAgent>(e)) a->state = NavAgent::Idle;
}

void NavSystem::rebuild(Scene& scene, AssetLibrary& assets, const Vec3& lo, const Vec3& hi) {
    scene.updateTransforms();
    map.rebuild(scene, assets, lo, hi);
    Pool<NavAgent>& pool = scene.pool<NavAgent>();
    for (std::size_t i = 0; i < pool.size(); ++i) {
        if (pool.data()[i].state != NavAgent::Walking) continue;
        pool.data()[i].state = NavAgent::Waiting;
        waiting_.push_back(pool.entities()[i]);
    }
}

void NavSystem::start(Scene& scene, AssetLibrary& assets) {
    stop();
    Pool<NavArea>& areas = scene.pool<NavArea>();
    if (areas.size() == 0) {
        if (scene.pool<NavAgent>().size() > 0) ORANGE_WARN("There are agents but no Navigation area, so they walk straight ahead");
        return;
    }
    scene.updateTransforms();
    const Mat4& w = scene.transform(areas.entities()[0]).world;
    map.build(scene, assets, areas.data()[0], Vec3{w.m[3][0], w.m[3][1], w.m[3][2]});
    ORANGE_INFO("Navigation: %zu cells in %.0f ms", map.spanCount(), map.buildMs());
}

bool NavSystem::send(Scene& scene, Entity e, const Vec3& target) {
    NavAgent* a = scene.get<NavAgent>(e);
    if (a == nullptr) return false;
    const bool same = a->state != NavAgent::Idle && distanceSquared(a->target, target) < 0.01f;
    a->target = target;
    if (same && a->state != NavAgent::Arrived) return true;
    a->state = NavAgent::Waiting;
    if (std::find(waiting_.begin(), waiting_.end(), e) == waiting_.end()) waiting_.push_back(e);
    return true;
}

void NavSystem::update(Scene& scene, PhysicsWorld& physics, float dt) {
    arrived_.clear();
    Pool<NavAgent>& pool = scene.pool<NavAgent>();
    if (pool.size() == 0) return;
    ORANGE_PROFILE("navigation");
    const auto placeOf = [&](Entity e) {
        const Mat4& w = scene.transform(e).world;
        return Vec3{w.m[3][0], w.m[3][1], w.m[3][2]};
    };
    scene.updateTransforms();

    // Paths, first come first served, and never more than a tick can afford.
    int spent = 0;
    std::size_t served = 0;
    for (; served < waiting_.size() && spent < kBudget; ++served) {
        const Entity e = waiting_[served];
        NavAgent* a = scene.valid(e) ? scene.get<NavAgent>(e) : nullptr;
        if (a == nullptr || a->state != NavAgent::Waiting) continue;
        const Vec3 from = placeOf(e);
        if (map.empty()) a->path = {from, a->target};
        else if (!map.path(from, a->target, a->path, &a->complete, &a->partial)) a->path = {from, a->target};
        if (map.empty()) a->complete = true;
        spent += map.lastExpanded() + 50;
        // The origin of a character is not always at its feet.
        Vec3 on;
        a->lift = map.nearest(from, 3, on) ? std::clamp(from.y - on.y, 0.0f, 3.0f) : 0.0f;
        a->corner = 1;
        a->state = NavAgent::Walking;
        a->stuck = 0;
    }
    waiting_.erase(waiting_.begin(), waiting_.begin() + static_cast<std::ptrdiff_t>(served));

    ++updates_;
    // Neighbours by square. Sorted, so that the order never depends on anything but the scene.
    struct Near {
        std::int64_t key;
        std::size_t index;
    };
    constexpr float kSquare = 2.5f;
    const auto keyOf = [](const Vec3& p, int dx, int dz) {
        return (static_cast<std::int64_t>(std::floor(p.x / kSquare)) + dx) * 1000003 + static_cast<std::int64_t>(std::floor(p.z / kSquare)) + dz;
    };
    std::vector<Near> grid;
    std::vector<Vec3> places(pool.size());
    std::vector<Vec3> velocities(pool.size());
    for (std::size_t i = 0; i < pool.size(); ++i) {
        const Entity e = pool.entities()[i];
        places[i] = placeOf(e);
        velocities[i] = pool.data()[i].velocity;
        if (scene.activeInHierarchy(e)) grid.push_back({keyOf(places[i], 0, 0), i});
    }
    std::sort(grid.begin(), grid.end(), [](const Near& a, const Near& b) { return a.key != b.key ? a.key < b.key : a.index < b.index; });

    for (const Near& item : grid) {
        const std::size_t i = item.index;
        const Entity e = pool.entities()[i];
        NavAgent& a = pool.data()[i];
        const Vec3 p = places[i];
        const Vec3 feet = p - Vec3{0, a.lift, 0};
        // Now and then: others may have pushed it to where a wall hides the next corner, or the one after is in sight.
        if (a.state == NavAgent::Walking && !map.empty() && (updates_ + i) % 12 == 0) {
            if (a.corner + 1 < a.path.size() && map.clear(feet, a.path[a.corner + 1])) {
                ++a.corner;
            } else if (a.complete && !map.clear(feet, a.path[a.corner])) {
                a.state = NavAgent::Waiting;
                waiting_.push_back(e);
            }
        }
        Vec3 wish{};
        if (a.state == NavAgent::Waiting) wish = Vec3{a.velocity.x, 0, a.velocity.z};
        if (a.state == NavAgent::Walking) {
            float left = 0;
            while (true) {
                const Vec3 to = a.path[a.corner] - p;
                left = calc::hypot(to.x, to.z);
                const bool last = a.corner + 1 >= a.path.size();
                if (last || left > std::max(0.15f, a.speed * dt * 1.5f)) break;
                ++a.corner;
            }
            const Vec3 to = a.path[a.corner] - p;
            const bool last = a.corner + 1 >= a.path.size() && !a.partial;
            if (a.partial && a.corner + 1 >= a.path.size() && left < a.speed * 2) {  // The next leg, without stopping.
                a.state = NavAgent::Waiting;
                waiting_.push_back(e);
            }
            if (last && left <= std::max(a.stopDistance, a.speed * dt)) {
                a.state = NavAgent::Arrived;
                arrived_.push_back(e);
            } else {
                // Slow down in time for the end.
                const float room = last ? left - a.stopDistance * 0.5f : 1e9f;
                const float speed = std::min(a.speed, std::sqrt(std::max(2 * a.acceleration * 0.6f * room, 0.04f)));
                wish = Vec3{to.x, 0, to.z} * (speed / std::max(left, 1e-4f));
            }
        }

        if (a.avoid) {
            struct Other {
                Vec3 away;
                Vec3 velocity;
                float touch;
                bool standing;
            };
            const bool standing = a.state == NavAgent::Arrived || a.state == NavAgent::Idle;
            bool aside = false;
            Other others[16];
            int count = 0;
            Vec3 push{};
            for (int dz = -1; dz <= 1; ++dz) {
                for (int dx = -1; dx <= 1; ++dx) {
                    const std::int64_t key = keyOf(p, dx, dz);
                    for (auto it = std::lower_bound(grid.begin(), grid.end(), key, [](const Near& n, std::int64_t k) { return n.key < k; }); it != grid.end() && it->key == key; ++it) {
                        const std::size_t k = it->index;
                        if (k == i || std::fabs(places[k].y - p.y) > 1.5f) continue;
                        const NavAgent& other = pool.data()[k];
                        const Vec3 d{places[k].x - p.x, 0, places[k].z - p.z};
                        const float touch = a.radius + other.radius + 0.05f;
                        const float gap = length(d);
                        if (gap < touch) push += (gap > 1e-3f ? d * (-1 / gap) : Vec3{i < k ? 1.0f : -1.0f, 0, 0}) * ((touch - gap) * 6);
                        const Vec3 theirs{velocities[k].x, 0, velocities[k].z};
                        const bool still = other.state == NavAgent::Arrived || other.state == NavAgent::Idle;
                        if (gap >= touch && count < 16) others[count++] = {d, theirs, touch, still && other.avoid};
                        // Whoever stands makes room for those who come through.
                        if (standing && !still) {
                            const float rate = lengthSquared(theirs);
                            const float when = rate > 0.04f ? -dot(d, theirs) / rate : -1.0f;
                            const Vec3 miss = d + theirs * when;
                            const float past = length(miss);
                            if (when > 0 && when < 1 && past < touch) {
                                const Vec3 side = past > 0.05f ? miss * (-1 / past) : Vec3{-theirs.z, 0, theirs.x} * (1 / std::sqrt(rate));
                                push += side * (a.speed * (1 - when) * (1 - 0.5f * past / touch));
                                aside = true;
                            }
                        }
                    }
                }
            }
            if (standing && a.state == NavAgent::Arrived && !aside) {  // And comes back afterwards.
                const Vec3 back{a.target.x - p.x, 0, a.target.z - p.z};
                const float away = length(back);
                if (a.complete && away > a.stopDistance + 0.1f && away < 4) wish = back * (std::min(a.speed * 0.5f, away * 2) / away);
            }
            // How soon a velocity leads into someone, if both change their way by half of what is needed.
            const auto collides = [&](const Vec3& v) {
                float first = 2;
                for (int o = 0; o < count; ++o) {
                    const Vec3 relative = lengthSquared(others[o].velocity) < 0.01f ? v : v * 2 - Vec3{velocities[i].x, 0, velocities[i].z} - others[o].velocity;
                    const float rate = lengthSquared(relative);
                    const float closing = dot(relative, others[o].away);
                    if (rate < 1e-4f || closing <= 0) continue;
                    const float inside = closing * closing - rate * (lengthSquared(others[o].away) - others[o].touch * others[o].touch);
                    // Those who stand will step aside, so they count for less.
                    if (inside > 0) first = std::min(first, std::max((closing - std::sqrt(inside)) / rate, 0.01f) + (others[o].standing && !standing ? 0.9f : 0.0f));
                }
                return first;
            };
            if (count > 0 && lengthSquared(wish) > 1e-4f && collides(wish) < 2) {
                // Of some directions and speeds, the one that is nearest to the wish and does not hit anyone soon.
                const float heading = calc::atan2(wish.z, wish.x);
                Vec3 best{};
                float least = 1e9f;
                for (int c = 0; c <= 36; ++c) {
                    const int turn = (c + 1) / 2 % 12;
                    // Right before left, so that two who meet head on do not mirror each other.
                    const float angle = heading + static_cast<float>(turn) * 0.2618f * (c % 2 == 0 ? -1.0f : 1.0f);
                    const float speed = c == 36 ? 0.0f : a.speed * (c < 24 ? 1.0f : 0.5f);
                    const Vec3 v = Vec3{calc::cos(angle), 0, calc::sin(angle)} * speed;
                    const float when = collides(v);
                    float cost = length(v - wish) + (when < 2 ? a.speed * 0.5f / when : 0.0f) + (c % 2 == 0 ? 0.1f : 0.0f);
                    if (cost >= least) continue;
                    if (speed > 0 && !map.empty() && !map.clear(feet, feet + v * 0.25f)) continue;
                    least = cost;
                    best = v;
                }
                wish = best;
            }
            wish += push;
            const float fast = length(wish);
            if (fast > a.speed) wish = wish * (a.speed / fast);
        }

        const Vec3 change = wish - Vec3{a.velocity.x, 0, a.velocity.z};
        const float limit = a.acceleration * dt;
        const float amount = length(change);
        Vec3 v = Vec3{a.velocity.x, 0, a.velocity.z} + (amount > limit ? change * (limit / amount) : change);
        if (a.state == NavAgent::Idle && lengthSquared(v) < 1e-6f && scene.get<CharacterController>(e) == nullptr) {
            a.velocity = Vec3{};
            continue;
        }

        Vec3 after = p;
        if (CharacterController* cc = scene.get<CharacterController>(e)) {
            cc->velocity.x = v.x;
            cc->velocity.z = v.z;
            physics.moveCharacter(scene, e, dt);
            after = placeOf(e);
        } else if (lengthSquared(v) > 0) {
            after = p + v * dt;
            Vec3 on;
            if (!map.empty() && map.nearest(feet, 1, on)) {
                Vec3 end;
                const Vec3 move = v * dt;
                if (!map.clear(on, on + move, &end)) {
                    // Slide along the edge: whatever part of the step is possible.
                    Vec3 x;
                    Vec3 z;
                    map.clear(on, on + Vec3{move.x, 0, 0}, &x);
                    map.clear(on, on + Vec3{0, 0, move.z}, &z);
                    end = std::fabs(x.x - on.x) > std::fabs(z.z - on.z) ? x : z;
                }
                after = Vec3{end.x, mathLerp(p.y, end.y + a.lift, std::min(1.0f, dt * 15)), end.z};
            }
            Vec3 wp;
            Quat wq;
            Vec3 ws;
            decomposeTransform(scene.transform(e).world, wp, wq, ws);
            scene.setWorldTransform(e, after, wq);
        }
        a.velocity = Vec3{(after.x - p.x) / dt, 0, (after.z - p.z) / dt};
        if (lengthSquared(a.velocity) > a.speed * a.speed * 4) a.velocity = v;

        if (a.turnSpeed > 0 && lengthSquared(wish) > 0.04f && lengthSquared(v) > 0.04f) {
            Vec3 wp;
            Quat wq;
            Vec3 ws;
            decomposeTransform(scene.transform(e).world, wp, wq, ws);
            const Vec3 forward = rotate(wq, Vec3{0, 0, -1});
            const float now = calc::atan2(-forward.x, -forward.z);
            float turn = std::remainder(calc::atan2(-v.x, -v.z) - now, 6.2831853f);
            const float most = radians(a.turnSpeed) * dt;
            turn = std::clamp(turn, -most, most);
            scene.setWorldTransform(e, after, axisAngle(Vec3{0, 1, 0}, now + turn));
        }

        // Pushed aside or held up for a while: look for a new way.
        if (a.state == NavAgent::Walking) {
            a.stuck = lengthSquared(a.velocity) < a.speed * a.speed * 0.02f ? a.stuck + dt : 0;
            if (a.stuck > 1) {
                a.stuck = 0;
                // Someone else has the place already: next to it is good enough.
                const Vec3 rest{a.target.x - after.x, 0, a.target.z - after.z};
                if (length(rest) < a.stopDistance + a.radius * 3) {
                    a.state = NavAgent::Arrived;
                    arrived_.push_back(e);
                } else {
                    a.state = NavAgent::Waiting;
                    waiting_.push_back(e);
                }
            }
        }
    }
    scene.updateTransforms();
}

}  // namespace orange
