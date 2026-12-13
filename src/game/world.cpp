// Map-specific actors of the Sim: AI spawner/culling, school bus, emergency priority,
// wrong parking, right of way, train and level crossings (docs/re/WORLD.md §2, §5.1).
#include <algorithm>
#include <cmath>

#include "game/traffic.hpp"

namespace tto {
namespace {
float approach(float cur, float target, float step) { return cur < target ? std::min(cur + step, target) : std::max(cur - step, target); }
glm::vec3 flat(glm::vec3 v) { return {v.x, 0, v.z}; }
glm::vec3 right_of(glm::vec3 f) { return glm::normalize(glm::cross(glm::normalize(flat(f)), glm::vec3(0, 1, 0))); }
}  // namespace

void Sim::park(Car& c) {
    // 0x544cc4 offsets the placement slot from its normal lane, not the road centre.
    const auto& rd = map_.roads[static_cast<std::size_t>(c.road)];
    const glm::vec3 f = glm::normalize(flat(node(c.to) - node(c.from)));
    const glm::vec3 pos = c.body->position();
    const float along = glm::dot(pos - node(c.from), f);
    float offset = 2.7f;
    if (std::uniform_int_distribution<int>(0, 99)(rng_) > 50) {
        const auto slot = std::lround(rd.len / along);
        if (slot < 1 || slot > 3) return;
        for (const auto& parked : cars_) {
            if (!parked.parked || parked.road != c.road) continue;
            const auto axis = glm::normalize(flat(node(parked.to) - node(parked.from)));
            if (std::lround(rd.len / glm::dot(parked.body->position() - node(parked.from), axis)) == slot) return;
        }
    } else {
        const bool forbidden = std::any_of(map_.signs.begin(), map_.signs.end(), [&](const MapSign& s) {
            return s.kind == "TLParkYasak" && !s.onConnection && s.on == c.to && s.toward == c.from;
        });
        if (!forbidden) return;
        offset = 0.5f;
    }
    const glm::vec3 at = pos + right_of(f) * offset;
    for (const auto& s : map_.signs) {
        const auto delta = at - glm::vec3(s.pos[0], s.pos[1], s.pos[2]);
        if (std::abs(glm::dot(delta, f)) < c.body->params().length / 2 &&
            std::abs(glm::dot(delta, right_of(f))) < c.body->params().width / 2) return;
    }
    c.body->place(at, f);
    c.body->handbrake = true;
    c.lateral += offset;
    c.parked = true;
    c.violation = 3;
    armParking_ = false;
    lastViolationRoll = wall_;
}

void Sim::update_view(float distance) {
    // 0x53971c: follow the road under the camera, accepting bends of at most 10 degrees.
    std::fill(view_.begin(), view_.end(), RoadView{});
    visibleRoads_.clear();
    const Car& pl = player();
    const auto mark = [&](int road) {
        view_[static_cast<std::size_t>(road)].visible = true;
        visibleRoads_.push_back(road);
    };
    const auto extend = [&](int from, int to) {
        const glm::vec3 f = glm::normalize(flat(node(to) - node(from)));
        for (std::size_t i = 0; i < map_.roads.size(); ++i) {
            const auto& r = map_.roads[i];
            const int next = r.a == to ? r.b : r.b == to ? r.a : -1;
            if (next < 0 || next == from || view_[i].visible) continue;
            if (glm::dot(f, glm::normalize(flat(node(next) - node(to)))) >= 0.98480775f) {
                mark(static_cast<int>(i));
                return next;
            }
        }
        return -1;
    };
    const float center = remaining(pl) + half_extent(pl);
    if (map_.roads[static_cast<std::size_t>(pl.road)].len - center < 5) extend(pl.to, pl.from);
    mark(pl.road);
    distance -= center;
    int from = pl.from, to = pl.to;
    while (distance > 0) {
        const int next = extend(from, to);
        if (next < 0) break;
        distance -= map_.roads[static_cast<std::size_t>(visibleRoads_.back())].len;
        from = to;
        to = next;
    }
    // 0x53ccd4: spawn only from side streets feeding this chain, never on a visible road.
    for (std::size_t i = 0; i < visibleRoads_.size(); ++i) {
        const int id = visibleRoads_[i];
        const auto& rd = map_.roads[static_cast<std::size_t>(id)];
        for (int junction : {rd.a, rd.b}) {
            const int entry = slot_of(junction, junction == rd.a ? rd.b : rd.a);
            if (entry < 0) continue;
            for (int offset : {1, 3}) {
                const int n = map_.nodes[static_cast<std::size_t>(junction)].nb[static_cast<std::size_t>((entry + offset) % 4)];
                if (n < 0) continue;
                const int side = map_.road_between(junction, n);
                if (side < 0) continue;
                auto& road = view_[static_cast<std::size_t>(side)];
                if (road.visible) continue;
                road.toward = junction;
                road.spawnWalkers |= (id == pl.road && junction == pl.to) || (i > 0 && i < 3);
            }
        }
    }
}

void Sim::spawner() {
    const Car& pl = player();
    const auto playerPos = pl.body->position();
    const bool highway = map_.index == 5;
    int active = 0, count = 0;
    std::array<Car*, 16> pool;
    for (auto& c : cars_) {
        if (c.active && !c.player && c.type != kPlayerType) {
            if (highway) {
                const bool behind = pl.to < pl.from ? c.to > pl.to : c.to < pl.to;
                if (behind && glm::length(flat(c.body->position() - playerPos)) > 300) deactivate(c);
            } else {
                // A junction can drop the previous road while its cars are still beside us.
                // Protect one short city block, with a wider release radius for cars already close.
                const auto delta = flat(c.body->position() - playerPos);
                const float radius = c.nearPlayer ? 90.f : 66.f;
                c.nearPlayer = glm::dot(delta, delta) <= radius * radius;
                const auto& v = view_[static_cast<std::size_t>(c.road)];
                if (!c.nearPlayer && !v.visible && v.toward < 0) deactivate(c);
            }
        }
        if (c.active) ++active;
        else if (c.type != kPlayerType) pool[static_cast<std::size_t>(count++)] = &c;
    }
    if (count == 0 || active >= cfg_.activeCarLimit) return;
    const auto pick = [&]() -> Car& {
        return *pool[static_cast<std::size_t>(std::uniform_int_distribution<int>(0, count - 1)(rng_))];
    };
    if (highway) {
        const int dir = pl.to < pl.from ? -1 : 1;
        const int a = pl.to + dir * 6, b = pl.to + dir * 5;
        const int r = map_.road_between(a, b);
        if (r < 0) return;
        for (const auto& c : cars_)
            if (c.active && c.road == r) return;
        Car& c = pick();
        activate(c);
        place(c, a, b, 0, static_cast<float>(std::uniform_int_distribution<int>(90, 99)(rng_)));
        return;
    }
    if (wall_ <= lastSpawn_ + 0.3) return;
    for (std::size_t i = 0; i < view_.size(); ++i) {
        const int b = view_[i].toward;
        if (b < 0) continue;
        const auto& rd = map_.roads[i];
        if (!(rd.b == b ? rd.aToB : rd.bToA)) continue;
        int occupants = 0;
        bool passing = false;
        for (const auto& c : cars_) {
            // Kerb parking is not a lane queue. Counting it here eventually seals every
            // approach when the player stays put. Still test its footprint at spawn.
            if (!c.active || c.parked || c.road != static_cast<int>(i)) continue;
            ++occupants;
            passing |= c.overtaking >= 0;
        }
        if (passing || occupants * 4 * static_cast<int>(visibleRoads_.size()) >= cfg_.activeCarLimit) continue;
        const int a = rd.a == b ? rd.b : rd.a;
        const auto f = glm::normalize(flat(node(b) - node(a)));
        // 0x53ca73 sizes the test box to a quarter of the road, not a car length.
        const float slot = rd.len / 4;
        for (int k = 2; k <= 4; ++k) {
            const float along = rd.len - (static_cast<float>(k) - 0.5f) * slot;
            const glm::vec3 at = node(a) + f * along + right_of(f) * (rd.width / 4);
            const bool blocked = std::any_of(cars_.begin(), cars_.end(), [&](const Car& c) {
                if (!c.active || c.road != static_cast<int>(i)) return false;
                const auto delta = c.body->position() - at;
                return std::abs(glm::dot(delta, f)) < (slot + c.body->params().length) / 2 &&
                       std::abs(glm::dot(delta, right_of(f))) < rd.width / 4 + c.body->params().width / 2;
            });
            if (blocked) continue;
            Car& c = pick();
            activate(c);
            place(c, a, b, along, static_cast<float>(std::uniform_int_distribution<int>(25, 89)(rng_)));
            // Reserve the last slot for moving traffic.
            if (armParking_ && active + 1 < cfg_.activeCarLimit && c.type != 12 && c.type != 13 && c.type != 14)
                park(c);
            lastSpawn_ = wall_;
            return;
        }
    }
}

void Sim::school_bus(Car& c) {
    const float r = remaining(c);
    if (!c.unloading) {
        const float driven = map_.roads[static_cast<std::size_t>(c.road)].len - r - 2 * half_extent(c);
        if (map_.index != 5 && c.overtaking < 0 && c.road != c.unloadRoad && r > 40 && driven > 10 &&
            std::uniform_int_distribution<int>(0, 99)(rng_) == 50) {
            c.unloading = true;
            c.unloadRoad = c.road;
            c.unloadStopped = -1;
        }
        return;
    }
    if (c.unloadStopped < 0 && c.lateral >= 2.0f) c.unloadStopped = wall_;
    if ((c.unloadStopped >= 0 && wall_ > c.unloadStopped + 8) || r < 8 || c.road != c.unloadRoad)
        c.unloading = false;
}

void Sim::bus_rules(Car& p) {
    // 0x542a5b: crossing the bus's rear with our front is the violation.
    float gap = 0;
    const int ahead = car_ahead(p, &gap);
    if (ahead < 0 || !cars_[static_cast<std::size_t>(ahead)].unloading || gap >= 25) {
        p.busPenalised = -1;
        return;
    }
    if (p.busPenalised == ahead) return;
    if (gap < 0) {
        p.busPenalised = ahead;
        rules_.event(Rules::Event::SchoolBus, wall_);
    } else if (wall_ > p.lastBusWarn + Rules::kMessageSeconds) {
        p.lastBusWarn = wall_;
        rules_.notice("Dikkat okul taşıtı öğrenci indirirken sollanamaz!", wall_);
    }
}

void Sim::update_train(double dtd) {
    // Train movement and both boom rotations use 0x5080ac, not raw cadencer time.
    const float dt = static_cast<float>(dtd) * (32.0f / 115);
    Train& t = train_;
    if (!t.running) {
        if (wall_ > t.lastEnd + 20.0) {  // >= 20 s after the last run (0x508afc)
            t.running = true;
            t.z = node(22).z + 208.0f;  // 0x508cdf: −208 along node 22 -> node 17
            t.v = static_cast<float>(std::uniform_int_distribution<int>(0, 59)(rng_) + 60);
        }
    } else {
        t.z -= t.v * dt;
        if (t.z - 28 < node(2).z - 150) {
            t.running = false;
            t.lastEnd = wall_;
        }
    }
    Car& pl = player();
    int railGroup = -1;
    for (const auto& x : crossings_) railGroup = map_.lights[static_cast<std::size_t>(x.light)].group;
    for (auto& x : crossings_) {
        const auto& L = map_.lights[static_cast<std::size_t>(x.light)];
        const float zc = node(L.on).z;
        x.closed = t.running && t.z - 28 - 2 * t.v < zc && zc <= t.z + 28;
        const float before = x.boom;
        x.boom = x.closed ? approach(x.boom, 0, 60 * dt) : approach(x.boom, -70, 50 * dt);
        x.moving = x.boom != before;
        LightState& s = lightState_[static_cast<std::size_t>(x.light)];
        const bool red = x.closed || x.boom > -70;  // 0x509ba6: release lights only when fully raised
        if (red && !s.red) s.redOn = wall_;
        if (!red && !s.green) s.greenOn = wall_;
        s.red = red;
        s.yellow = false;
        s.green = !red;
        const glm::vec3 N = node(L.on), f = glm::normalize(flat(N - node(L.toward)));
        if (x.closed && x.boom == 0 && !x.block) {
            x.block = phys_->add_static_box(N - f * 3.2f + glm::vec3(0, 1, 0), {6, 3, 0.01f}, f);
            // 0x509ce0 tests the rail node, not the boom, and resets a trapped player.
            const glm::vec3 d = flat(pl.body->position() - N);
            const auto fw = glm::normalize(flat(pl.body->forward()));
            if ((pl.from == L.on || pl.to == L.on) && std::abs(glm::dot(d, fw)) <= pl.body->params().length / 2 &&
                std::abs(glm::dot(d, right_of(fw))) <= pl.body->params().width / 2) {
                place(pl, 0, 1, 10, static_cast<float>(std::uniform_int_distribution<int>(25, 94)(rng_)));
                rules_.notice("Bunu Tekrarlama !!!", wall_);
            }
        } else if (!x.closed && x.block) {
            phys_->remove_static(x.block);
            x.block = 0;
        }
    }
    // Railway pedestrian heads follow the nearest crossing.
    for (std::size_t i = 0; i < map_.lights.size(); ++i) {
        const auto& L = map_.lights[i];
        if (L.group != railGroup || std::any_of(crossings_.begin(), crossings_.end(), [&](const LevelCrossing& x) { return x.light == static_cast<int>(i); }))
            continue;
        bool closed = false;
        for (const auto& x : crossings_)
            closed |= lightState_[static_cast<std::size_t>(x.light)].red && std::abs(node(map_.lights[static_cast<std::size_t>(x.light)].on).z - L.pos[2]) < 20;
        lightState_[i].red = closed;
        lightState_[i].green = !closed;
    }
}

void Sim::take_over(int idx) {
    if (idx < 0 || idx >= static_cast<int>(cars_.size()) || idx == playerIdx_ || !cars_[static_cast<std::size_t>(idx)].active) return;
    Car& old = player();
    old.player = false;
    old.nearPlayer = false;
    old.route.clear();
    old.cruise = static_cast<float>(std::uniform_int_distribution<int>(0, 64)(rng_) + 25);
    old.cmd = old.body->kmh();
    old.body->brake = old.body->handbrake = false;
    Car& n = cars_[static_cast<std::size_t>(idx)];
    n.player = true;
    n.parked = n.unloading = n.waitingLight = n.runsRed = false;
    n.overtaking = -1;
    n.body->brake = n.body->handbrake = false;
    n.violation = 0;
    n.route.clear();
    n.signalLeft = n.signalRight = false;
    n.body->set_kmh(n.body->kmh());  // keep rolling
    playerIdx_ = idx;
}

void Sim::take_over_ahead() {
    float gap = 0;
    const int a = car_ahead(player(), &gap);
    if (a < 0) return;
    const int t = cars_[static_cast<std::size_t>(a)].type;
    if (t == 12 || t == 13) return;
    take_over(a);
}

int Sim::pedestrian_violation(int i) {
    // 0x539c78: a pedestrian governed by a red/yellow head it is not waiting at (already on the crossing).
    if (i < 0 || i >= static_cast<int>(peds_.size())) return -1;
    const Pedestrian& p = peds_[static_cast<std::size_t>(i)];
    if (!p.active || p.waitingLight >= 0) return -1;
    for (std::size_t k = 0; k < map_.lights.size(); ++k) {
        const auto& L = map_.lights[k];
        if (L.on != p.to || L.toward != p.from) continue;
        const auto& s = lightState_[k];
        if (s.red || s.yellow) return static_cast<int>(k);
    }
    return -1;
}

}  // namespace tto
