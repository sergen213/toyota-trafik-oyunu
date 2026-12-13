#include "game/traffic.hpp"

#include <algorithm>
#include <cmath>
#include <glm/gtx/norm.hpp>

namespace tto {

const VehicleType kVehicleTypes[16] = {
    {"Rav4", "Gezgin"},       {"CAMRY", "Bilgin"},          {"YARIS", "Afacan"},     {"SEDAN", "Dost"},
    {"01_minnos", "Minnoş"},  {"02_osman", "Haylaz"},       {"03_kaptan", "Kaptan"}, {"04_katil", "Katil"},
    {"05_mba", "Düzenli Amca"}, {"06_neseli", "Neşeli"},    {"07_yorgun", "Yorgun"}, {"12_ambulans", "Ambulans"},
    {"Polis", "Polis"},       {"OkulTasiti", "Okul Taşıtı"}, {"13_albay", "Albay"},  {"CiftTeker", "Çift Teker"},
};

namespace {

// TCisim.Create / 0x53b138: default driver byte +0x95 is 25.
constexpr float kGap = 3.0f - 25.0f / 14 * 0.1f;
constexpr float kJunctionSpeed = 15.0f + 25 * 25.0f / 255;
constexpr float kLimitOffset = 30 * 25.0f / 255;
constexpr double kViolationEvery = 15.0;  // Canlilar.Progress 0x53d294
constexpr float kRideHeight = 0.72f;

float approach(float cur, float target, float step) {
    if (cur < target) return std::min(cur + step, target);
    return std::max(cur - step, target);
}

glm::vec3 flat(glm::vec3 v) { return {v.x, 0, v.z}; }
glm::vec3 right_of(glm::vec3 f) { return glm::normalize(glm::cross(glm::normalize(flat(f)), glm::vec3(0, 1, 0))); }

// Horizontal projection of the original oriented actor / probe boxes (0x5363ac).
bool overlaps(glm::vec3 center, glm::vec3 forward, float length, float width, const Vehicle& car) {
    const glm::vec3 d = flat(car.position() - center), f = glm::normalize(flat(car.forward()));
    const glm::vec3 side = right_of(forward), otherSide = right_of(f);
    const float l = car.params().length, w = car.params().width;
    for (const auto axis : {forward, side, f, otherSide}) {
        const float extent = length * std::abs(glm::dot(forward, axis)) + width * std::abs(glm::dot(side, axis)) +
                             l * std::abs(glm::dot(f, axis)) + w * std::abs(glm::dot(otherSide, axis));
        if (2 * std::abs(glm::dot(d, axis)) > extent) return false;
    }
    return true;
}

bool pedestrian_blocked_by(const Pedestrian& p, const Car& car) {
    return overlaps(p.pos + p.dir * 0.75f, p.dir, 1.5f, 0.37f, *car.body);
}

bool on_road(const Pedestrian& p, const MapWalk& w) {
    return w.crossing && p.along > 2.8f && w.len - p.along > 2.8f;
}

}  // namespace

Sim::Sim(const MapData& map, const std::vector<CarParams>& carParams, const std::vector<glm::vec3>& carColors, Config cfg)
    : map_(map), cfg_(std::move(cfg)), phys_(make_physics(cfg_.backend, cfg_.physicsHz)), rng_(cfg_.seed),
      view_(map.roads.size()), zebras_(map.roads.size()), crossedRoad_(map.walks.size(), -1) {
    // TEtkiKesisme has two records per crossing in the shared connection namespace.
    for (const auto& x : map_.crossings) {
        const auto owner = static_cast<std::size_t>(x.onConn), other = static_cast<std::size_t>(x.walk);
        const int a = map_.connIndex.at(owner), b = map_.connIndex.at(other);
        if (map_.connKind.at(owner) == 0 && map_.connKind.at(other) == 1)
            zebras_.at(static_cast<std::size_t>(a)).push_back({b, x.toward, x.dist});
        else if (map_.connKind.at(owner) == 1 && map_.connKind.at(other) == 0)
            crossedRoad_.at(static_cast<std::size_t>(a)) = b;
    }
    phys_->load_boxes(map_.boxes);
    cars_.resize(16);
    for (int i = 0; i < 16; ++i) {
        Car& c = cars_[static_cast<std::size_t>(i)];
        c.type = i + 1;
        c.player = c.type == kPlayerType;
        c.color = carColors.size() > static_cast<std::size_t>(i) ? carColors[static_cast<std::size_t>(i)] : glm::vec3(0.7f);
    }
    playerIdx_ = kPlayerType - 1;
    // All 16 TAraba objects exist for the whole map (factory 0x4fe0f0); idle ones are parked far away.
    for (int i = 0; i < 16; ++i) {
        Car& c = cars_[static_cast<std::size_t>(i)];
        auto params = carParams.at(static_cast<std::size_t>(i));
        params.tuning = cfg_.tuning;
        c.body = phys_->create_car(params, {static_cast<float>(i) * 20.0f, -500.0f, -3000.0f}, {0, 0, 1});
        c.body->set_enabled(false);
    }
    int activeAi = 0;
    for (const auto& s : map_.cars) {
        if (s.car < 0 || s.car >= 16) continue;
        Car& c = cars_[static_cast<std::size_t>(s.car)];
        if (!c.player && activeAi + 1 >= cfg_.activeCarLimit) continue;
        // AI cruise speed = Random(50)+25 at the Talim placement (0x52d430).
        const float cruise = c.player ? s.speed : static_cast<float>(std::uniform_int_distribution<int>(0, 49)(rng_) + 25);
        activate(c);
        place(c, s.a, s.b, s.dist, cruise);
        if (!c.player) ++activeAi;
    }
    // Hospital zones: the roads carrying a TLHastahane sign (flag +0x148).
    for (const auto& sg : map_.signs) {
        if (sg.kind != "TLHastahane") continue;
        int road = -1;
        if (sg.onConnection && sg.on >= 0 && sg.on < static_cast<int>(map_.connKind.size()) && map_.connKind[static_cast<std::size_t>(sg.on)] == 0)
            road = map_.connIndex[static_cast<std::size_t>(sg.on)];
        else if (!sg.onConnection)
            road = map_.road_between(sg.on, sg.toward);
        if (road >= 0) hospitalRoads_.push_back(road);
    }
    // Map 3 railway: a light group without phase strings; the train drives it (0x508afc).
    if (map_.index == 3) {
        int railGroup = -1;
        for (std::size_t g = 0; g < map_.lightGroups.size(); ++g)
            if (map_.lightGroups[g].phases.empty()) railGroup = static_cast<int>(g);
        for (std::size_t i = 0; i < map_.lights.size() && railGroup >= 0; ++i) {
            const auto& L = map_.lights[i];
            if (L.group != railGroup || map_.road_between(L.on, L.toward) < 0) continue;  // vehicle approaches only
            const auto& rd = map_.roads[static_cast<std::size_t>(map_.road_between(L.on, L.toward))];
            if (!rd.aToB && !rd.bToA) continue;
            LevelCrossing x;
            x.light = static_cast<int>(i);
            const glm::vec3 N = node(L.on), f = glm::normalize(flat(N - node(L.toward)));
            x.pos = N - f * 3.2f + right_of(f) * 3.2f;  // TDingDing.Place 0x509fd0
            x.facing = -f;
            crossings_.push_back(x);
        }
        hasTrain_ = !crossings_.empty() && map_.nodes.size() > 22;
        if (hasTrain_) train_.x = node(22).x;
    }
    phys_->onDynamicContact = [this](const Vehicle* a, const Vehicle* b, float dv) {
        const Vehicle* controlled = player().body.get();
        if (!a || !b || a == b || (a != controlled && b != controlled) || dv < 0.5f) return;
        ++crashSounds;
        if (wall_ > lastCrashPenalty_ + 1.0) {
            lastCrashPenalty_ = wall_;
            rules_.event(Rules::Event::CarCollision, wall_);
        }
    };
    // Up to 10 active pedestrians (spawner 0x53c780); maps without sidewalks (Talim, Otoban) have none.
    if (!map_.walks.empty()) {
        peds_.resize(15);
        for (std::size_t i = 0; i < peds_.size(); ++i) {
            Pedestrian& p = peds_[i];
            p.model = static_cast<int>(i);
            // Clothes tint: Insanlar-<type>-Renkler entry [idx-1], else a random entry (0x5467af).
            const auto type = static_cast<std::size_t>(p.model / 5);
            if (type < cfg_.pedColors.size() && !cfg_.pedColors[type].empty()) {
                const auto& list = cfg_.pedColors[type];
                const auto idx = static_cast<std::size_t>(p.model % 5);
                p.tint = idx < list.size() ? list[idx] : list[std::uniform_int_distribution<std::size_t>(0, list.size() - 1)(rng_)];
            }
        }
        update_view(1000);
        spawn_pedestrians(true);
    }
    lightState_.resize(map_.lights.size());
    groupPhase_.assign(map_.lightGroups.size(), 0);
    groupStart_.assign(map_.lightGroups.size(), -1.0);
    update_lights();
}

void Sim::activate(Car& c) {
    c.active = true;
    c.nearPlayer = false;
    c.violation = 0;
    c.runsRed = c.parked = c.unloading = c.waitingLight = false;
    c.siren = false;
    c.priority = 0;
    c.overtaking = -1;
    c.passedAt = -100;
    c.unloadRoad = -1;
    c.signalLeft = c.signalRight = c.reverseLights = c.brakeLights = false;
    c.body->handbrake = c.body->brake = false;
    // PlaceOnRoad 0x544f5a calls 0x544644(true) for every non-parked vehicle.
    if (c.type == 12 || c.type == 13) {
        c.siren = true;
        c.priority = c.type == 12 ? 101 : 100;
    }
}

void Sim::deactivate(Car& c) {
    // vmt+0x8c 0x54484c: unlink and return to the inactive pool.
    c.active = false;
    c.parked = c.unloading = c.siren = false;
    c.violation = 0;
    for (auto& other : cars_)
        if (other.overtaking == c.type - 1) other.overtaking = -1;
    c.body->place(glm::vec3(static_cast<float>(c.type) * 20.0f, -500.0f, -3000.0f), glm::vec3(0, 0, 1));
    c.body->set_enabled(false);
}

void Sim::place(Car& c, int a, int b, float dist, float cruise) {
    const int r = map_.road_between(a, b);
    const glm::vec3 A = node(a), B = node(b);
    const glm::vec3 f = glm::normalize(flat(B - A));
    const float w = r >= 0 ? map_.roads[static_cast<std::size_t>(r)].width : 6.0f;
    const glm::vec3 pos = A + f * dist + right_of(f) * (w / 4) + glm::vec3(0, kRideHeight, 0);
    c.body->place(pos, f);
    c.body->set_enabled(true);
    c.road = r;
    c.from = a;
    c.to = b;
    c.route.clear();
    c.cruise = cruise;
    c.cmd = 0;
    c.lateral = w / 4;
}

float Sim::half_extent(const Car& c) const {
    const glm::vec3 axis = glm::normalize(flat(node(c.to) - node(c.from)));
    const glm::vec3 fw = glm::normalize(flat(c.body->forward()));
    const auto& p = c.body->params();
    return (std::abs(glm::dot(axis, fw)) * p.length + std::abs(glm::cross(axis, fw).y) * p.width) / 2;
}

float Sim::remaining(const Car& c) const {
    if (c.to < 0 || !c.body) return 0;
    const glm::vec3 A = node(c.from), B = node(c.to), P = c.body->position();
    const glm::vec3 d = flat(B - A);
    const float len = glm::length(d);
    if (len < 1e-3f) return 0;
    const float along = glm::dot(flat(P - A), d / len);
    return len - along - half_extent(c);  // 0x53b068 measures from the leading edge
}

int Sim::slot_of(int n, int neighbour) const {
    const auto& nb = map_.nodes[static_cast<std::size_t>(n)].nb;
    for (int k = 0; k < 4; ++k)
        if (nb[static_cast<std::size_t>(k)] == neighbour) return k;
    return -1;
}

void Sim::set_paused(bool p) {
    if (p == paused_) return;
    // 0x5081a8 rolls once, then assigns the same cruise to the entire fleet.
    const float cruise = p ? 0.0f : static_cast<float>(map_.index == 5 ? std::uniform_int_distribution<int>(90, 99)(rng_)
                                                                      : std::uniform_int_distribution<int>(25, 89)(rng_));
    for (auto& c : cars_) {
        if (!c.active) continue;
        c.cruise = cruise;
        if (p) {
            c.body->set_kmh(0);
            c.cmd = 0;
        }
    }
    for (auto& walker : peds_)
        if (walker.active) walker.cruise = p ? 0.0f : 3.0f;
    paused_ = p;
    phys_->set_paused(p);
}

void Sim::toggle_signal(bool left) {
    Car& c = player();
    bool& on = left ? c.signalLeft : c.signalRight;
    on = !on;
    (left ? c.signalLeftEarly : c.signalRightEarly) = on && remaining(c) >= 3.0f;
    (left ? c.signalLeftRoad : c.signalRightRoad) = on ? c.road : -1;
}

void Sim::sound_horn(const Car& c) {
    ++hornSounds;
    if (onHorn) onHorn(c);
}

void Sim::horn() {
    Car& c = player();
    sound_horn(c);
    if (wall_ < c.lastHorn + 5.0) rules_.event(Rules::Event::HornSpam, wall_);
    c.lastHorn = wall_;
    if (c.inHospitalZone) {  // 0x547266: the flag is cleared after the penalty
        c.inHospitalZone = false;
        rules_.event(Rules::Event::HornHospital, wall_);
    }
}

void Sim::update_lights() {
    for (std::size_t g = 0; g < map_.lightGroups.size(); ++g) {
        const auto& ph = map_.lightGroups[g].phases;
        if (ph.empty()) continue;
        bool apply = false;
        if (groupStart_[g] < 0) {
            groupStart_[g] = wall_;
            apply = true;
        } else if (ph[static_cast<std::size_t>(groupPhase_[g])].ms < std::lround((wall_ - groupStart_[g]) * 1000.0)) {
            groupPhase_[g] = groupPhase_[g] + 1 >= static_cast<int>(ph.size()) ? 0 : groupPhase_[g] + 1;
            groupStart_[g] = wall_;
            apply = true;
        }
        if (!apply) continue;
        const auto& p = ph[static_cast<std::size_t>(groupPhase_[g])];
        for (std::size_t i = 0; i < map_.lights.size(); ++i) {
            if (map_.lights[i].group != static_cast<int>(g)) continue;
            LightState& s = lightState_[i];
            if (p.red && !s.red) s.redOn = wall_;
            if (p.yellow && !s.yellow) s.yellowOn = wall_;
            if (p.green && !s.green) s.greenOn = wall_;
            s.red = p.red;
            s.yellow = p.yellow;
            s.green = p.green;
        }
    }
}

int Sim::car_ahead(const Car& me, float* gap) const {
    int best = -1;
    float bestGap = 1e9f;
    const float mine = remaining(me);
    const float half = half_extent(me);
    for (std::size_t i = 0; i < cars_.size(); ++i) {
        const Car& o = cars_[i];
        if (&o == &me || !o.active || o.road != me.road || o.to != me.to) continue;
        const float extent = half_extent(o);
        const float g = mine - remaining(o) - 2 * extent;
        if (g + extent + half > 0 && g < bestGap) {
            bestGap = g;
            best = static_cast<int>(i);
        }
    }
    if (gap) *gap = bestGap;
    return best;
}

bool Sim::in_probe(const Car& car, const Car& other, float speed) const {
    // 0x54093c: projected speed probe, aligned to the steering pivot.
    const float len = car.player ? std::clamp(speed / 8, 1.5f, 30.0f) : std::clamp(speed / 3, kGap + 1, 30.0f);
    const glm::vec3 fw = glm::normalize(flat(car.body->forward()));
    const glm::vec3 axis = fw * std::cos(car.body->steer) + right_of(fw) * std::sin(car.body->steer);
    const glm::vec3 front = car.body->position() + fw * (car.body->params().length / 2);
    return overlaps(front + axis * (len / 2), axis, len, 2, *other.body);
}

void Sim::choose_route(Car& c) {
    // 0x538444/0x53833c: random legal exit at the last queued node, no U-turn,
    // no same node, respect one-way roads.
    while (c.route.size() < 3) {
        const int prev = c.route.empty() ? c.from : (c.route.size() >= 2 ? c.route[c.route.size() - 2] : c.to);
        const int cur = c.route.empty() ? c.to : c.route.back();
        int chosen = -1, count = 0;
        for (std::size_t r = 0; r < map_.roads.size(); ++r) {
            const auto& rd = map_.roads[r];
            int other = -1;
            if (rd.a == cur && rd.aToB) other = rd.b;
            else if (rd.b == cur && rd.bToA) other = rd.a;
            if (other < 0 || other == prev || other == cur) continue;
            if (std::uniform_int_distribution<int>(1, ++count)(rng_) == 1) chosen = other;
        }
        if (chosen < 0) break;
        c.route.push_back(chosen);
    }
}

void Sim::advance_link(Car& c) {
    if (c.route.empty()) {
        deactivate(c);
        c.road = c.from = c.to = -1;
        return;
    }
    const int next = c.route.front();
    c.route.erase(c.route.begin());
    c.from = c.to;
    c.to = next;
    c.road = map_.road_between(c.from, c.to);
    c.overtaking = -1;
    choose_route(c);
}

void Sim::ai_control(Car& c, double dtd) {
    const float dt = static_cast<float>(dtd);
    if (c.parked) {  // wrong-parked car: static, no lights (0x4e4a4c)
        c.body->set_kmh(0);
        c.cmd = 0;
        c.brakeLights = false;
        return;
    }
    choose_route(c);
    float handoff = 1;
    if (!c.route.empty()) {
        const int in = slot_of(c.to, c.from), out = slot_of(c.to, c.route.front());
        if (in >= 0 && out >= 0 && (out - in + 4) % 4 == 3) {
            const int next = map_.road_between(c.to, c.route.front());
            handoff = map_.roads[static_cast<std::size_t>(next)].width / 2;  // turn 10, 0x53afa0
        }
    }
    if (remaining(c) < handoff) advance_link(c);
    if (c.road < 0 || c.to < 0) return;
    const float w = map_.roads[static_cast<std::size_t>(c.road)].width;
    const float kmh = c.body->kmh();
    c.target = c.cruise;
    const float r = remaining(c);
    // Lane function 0x545cbc with the turn bias toward the next node.
    float lane = w / 4;
    if (!c.route.empty() && map_.index != 5) {
        const int sIn = slot_of(c.to, c.from), sOut = slot_of(c.to, c.route.front());
        if (sIn >= 0 && sOut >= 0) {
            const int d = ((sOut - sIn) % 4 + 4) % 4;  // 1 = left turn, 3 = right turn (right-hand traffic)
            const float dd = std::clamp(r, 10.0f, 21.0f);
            float k = (d == 1 || d == 3) && dd < 20 ? (20 - dd) / 27 : 0;
            if (d == 3) k = -2 * k;
            lane += k;
        }
    }
    if (c.body->params().width / 2 > lane) lane = 2 * lane - c.body->params().width / 2;
    if (c.type == 14) school_bus(c);
    if (c.unloading) lane = 2.1f;
    float gap = 0;
    const int ahead = car_ahead(c, &gap);
    const bool blocked = ahead >= 0 && in_probe(c, cars_[static_cast<std::size_t>(ahead)], kmh);
    // 0x5398f8 / 0x539a50: only start when the next 40 m are clear apart from the candidate.
    auto clear_to_pass = [&](int candidate, bool starting) {
        for (const auto& other : cars_) {
            if (!other.active || &other == &c || other.type - 1 == candidate || other.road != c.road || (starting && other.parked)) continue;
            const float next = other.to == c.to ? remaining(other) + half_extent(other)
                                                 : map_.roads[static_cast<std::size_t>(c.road)].len - remaining(other) - half_extent(other);
            const float delta = r + half_extent(c) - next;
            if (delta > 0 && delta <= 40) return false;
        }
        return true;
    };
    if (map_.index != 5 && blocked && c.overtaking < 0 && !c.unloading) {
        const Car& o = cars_[static_cast<std::size_t>(ahead)];
        const float driven = map_.roads[static_cast<std::size_t>(c.road)].len - r - 2 * half_extent(c);
        if (!o.unloading && (o.parked || (remaining(o) > 40 && o.body->kmh() + 10 < c.cruise && driven > 4)) &&
            clear_to_pass(ahead, true)) {
            c.overtaking = ahead;
            sound_horn(c);
        }
    }
    if (c.overtaking >= 0) {
        const Car& other = cars_[static_cast<std::size_t>(c.overtaking)];
        const float rear = r + 2 * half_extent(c);
        if (!other.active || other.road != c.road || rear + c.body->params().length / 2 < remaining(other) ||
            r < 20 || !clear_to_pass(c.overtaking, false)) {
            c.overtaking = -1;
            c.passedAt = wall_;
            c.signalLeft = false;
        } else {
            c.signalLeft = remaining(other) <= rear;
            c.signalRight = !c.signalLeft;
            if (c.signalLeft) {
                // 0x5433cd: assign the opposing lane target immediately. Only the
                // return uses Approach; easing out makes the bumper reach the car first.
                c.lateral = lane = -w / 4;
            }
        }
    }
    const bool overtake = c.overtaking >= 0;
    c.lateral = approach(c.lateral, lane, (c.unloading ? 1.0f : 2.0f) * dt);
    crossing_rules(c, r, kmh);
    // Traffic lights: TEtkiIsik.Etkile 0x53b6d8; emergency cars with the siren on ignore them.
    c.waitingLight = false;
    for (std::size_t i = 0; i < map_.lights.size() && !c.siren; ++i) {
        const auto& L = map_.lights[i];
        if (L.on != c.to || L.toward != c.from) continue;
        const auto& s = lightState_[i];
        if (!(s.red || s.yellow)) continue;
        const float d = r - L.dist;
        if (d <= 0 || d >= kmh + 1) continue;
        if (c.runsRed) {
            if (d < 1) c.violation = 1;
            continue;
        }
        c.waitingLight = true;
        c.target = d < 1 ? 0 : std::min(c.target, d);
    }
    // Following: blocked by the car ahead; stop behind an unloading school bus within 25 m (0x539bfc).
    if (ahead >= 0 && !overtake) {
        const Car& o = cars_[static_cast<std::size_t>(ahead)];
        if (o.unloading && gap < 25) c.target = std::min(c.target, std::max(gap - 1, 0.0f));
        if (blocked) {
            const float limit = kmh < 10 && gap > 2 ? o.body->kmh() : std::max(gap - kGap, 0.0f);
            c.target = std::min(c.target, limit);
        }
    }
    if (c.unloadStopped >= 0 && c.unloading) c.target = std::min(c.target, approach(kmh, 0, 10 * dt));
    if (kmh > map_.speedLimit * 1.1f) c.target = std::min(c.target, map_.speedLimit - 5 + kLimitOffset);
    if (c.target > 0) junction_rules(c, r, kmh);
    // 0x53a940 follows the active link, looking ahead half a length plus the car's +0x18.
    const glm::vec3 P = c.body->position();
    const glm::vec3 A = node(c.from), B = node(c.to);
    const glm::vec3 f = glm::normalize(flat(B - A));
    const float look = c.body->params().length / 2 + 2.0f;
    const glm::vec3 tp = A + f * (glm::dot(P - A, f) + look) + right_of(f) * c.lateral;
    if (!c.route.empty()) {
        const int next = map_.road_between(c.to, c.route.front());
        const float nextWidth = map_.roads[static_cast<std::size_t>(next)].width;
        const bool junction = slot_of(c.to, c.from) >= 0;
        if (r - nextWidth < kmh && (junction || glm::dot(f, glm::normalize(flat(node(c.route.front()) - B))) < 0.8660254f))
            c.target = std::min(c.target, std::max(kJunctionSpeed, r));
    }
    const glm::vec3 fw = glm::normalize(flat(c.body->forward()));
    const glm::vec3 to = glm::normalize(flat(tp - P) + glm::vec3(1e-4f, 0, 0));
    const float ang = std::atan2(-glm::cross(fw, to).y, glm::dot(fw, to));  // + = target to the right
    c.body->steer = std::clamp(ang * 1.5f, -1.0f, 1.0f);
    // Curve slow-down (0x5429a4).
    if (c.target > 5 && !overtake) c.target = std::min(c.target, std::max(10.0f, c.target - std::abs(c.body->steer) * (c.target - 1.5f)));
    float accel = kmh > c.target ? (map_.index == 5 ? 100.0f : 50.0f) : 25.0f;
    if (blocked && !overtake && (kmh >= 10 || gap <= 2)) accel = std::max(accel, 2 * kmh);
    c.cmd = approach(kmh, c.target, accel * dt);
    c.body->set_kmh(c.cmd);
    c.body->motorRunning = true;
    c.brakeLights = kmh < 2 || (kmh > 0 && (kmh - c.target) / kmh > 0.0025f);
    // Turn signals within 30 m of the node, toward the next route node (0x542958/0x542874).
    if (!overtake && wall_ - c.passedAt < 2) {
        c.signalRight = true;
    } else if (!overtake && !c.unloading && !c.route.empty()) {
        const int sIn = slot_of(c.to, c.from), sOut = slot_of(c.to, c.route.front());
        const int d = sIn >= 0 && sOut >= 0 ? ((sOut - sIn) % 4 + 4) % 4 : 2;
        c.signalLeft = r < 30 && d == 1;
        c.signalRight = r < 30 && d == 3;
    }
}

void Sim::update_player_road(Car& c) {
    if (c.to < 0 || c.road < 0) return;
    const glm::vec3 P = flat(c.body->position());
    const glm::vec3 T = flat(node(c.to));
    if (glm::length(P - T) < 5.0f) return;  // still inside the junction
    // A near-side turn can leave the junction without ever crossing the old road's end plane.
    if (remaining(c) > map_.roads[static_cast<std::size_t>(c.road)].width / 2) return;
    // Left the node: pick the road out of `to` best matching the heading.
    const glm::vec3 fw = glm::normalize(flat(c.body->forward()));
    int bestRoad = -1, bestOther = -1;
    float best = 0.3f;
    for (std::size_t r = 0; r < map_.roads.size(); ++r) {
        const auto& rd = map_.roads[r];
        int other = rd.a == c.to ? rd.b : rd.b == c.to ? rd.a : -1;
        if (other < 0) continue;
        const auto direction = glm::normalize(flat(node(other) - T));
        if (glm::dot(P - T, direction) <= 0) continue;
        const float d = glm::dot(fw, direction);
        if (d > best) {
            best = d;
            bestRoad = static_cast<int>(r);
            bestOther = other;
        }
    }
    if (bestRoad < 0) return;
    const int prevFrom = c.from, node0 = c.to;
    // Signal rule (0x5450d4 / 0x545020), evaluated at junctions only.
    int degree = 0;
    for (const auto& rd : map_.roads) degree += rd.a == node0 || rd.b == node0;
    if (degree >= 3 && c.body->kmh() > 5.0f) {
        const glm::vec3 in = glm::normalize(flat(T - node(prevFrom)));
        const glm::vec3 out = glm::normalize(flat(node(bestOther) - T));
        const float cr = glm::cross(in, out).y;  // > 0: left turn (counter-clockwise from above)
        const bool straight = glm::dot(in, out) > 0.7f;
        if (straight) {
            if ((c.signalLeft && c.signalLeftRoad != c.road) || (c.signalRight && c.signalRightRoad != c.road))
                rules_.event(Rules::Event::SignalError, wall_);
        } else {
            const bool left = cr > 0;
            const bool ok = left ? (c.signalLeft && c.signalLeftEarly && !c.signalRight)
                                 : (c.signalRight && c.signalRightEarly && !c.signalLeft);
            rules_.event(ok ? Rules::Event::SignalOk : Rules::Event::SignalError, wall_);
            if (ok) c.signalLeft = c.signalRight = false;
        }
    }
    c.from = node0;
    c.to = bestOther;
    c.road = bestRoad;
}

void Sim::player_rules(Car& c) {
    const float kmh = c.body->kmh();
    const float rem = remaining(c);
    // Off-road (more than a road width from the centreline): no road rules.
    if (c.road >= 0) {
        const glm::vec3 A = flat(node(c.from)), B = flat(node(c.to)), P = flat(c.body->position());
        const glm::vec3 d = glm::normalize(B - A);
        const float off = std::abs(glm::dot(P - A, right_of(d)));
        const auto& road = map_.roads[static_cast<std::size_t>(c.road)];
        if (off > road.width) return;
        // 0x53b1c8 measures the rear's distance from the origin, not speed.
        const bool allowed = road.a == c.from ? road.aToB : road.bToA;
        if (!c.siren && !allowed && c.wrongWayRoad != c.road && road.len - rem - 2 * half_extent(c) > 5) {
            c.wrongWayRoad = c.road;
            rules_.event(Rules::Event::WrongWay, wall_);
        }
        crossing_rules(c, rem, kmh);
    }
    for (std::size_t i = 0; i < map_.lights.size(); ++i) {
        const auto& L = map_.lights[i];
        if (L.on != c.to || L.toward != c.from) continue;
        const auto& s = lightState_[i];
        const int id = static_cast<int>(i);
        if (!c.siren && (s.red || s.yellow) && rem > L.dist - 1.0f && rem < L.dist && wall_ > c.lastLightPenalty + 2.0) {
            if (s.red) {
                rules_.event(Rules::Event::RedLight, wall_);
                c.lastLightPenalty = wall_;
                c.lightPenalised = id;
            } else if (s.yellow && s.yellowOn + 1.0 < wall_) {
                rules_.event(Rules::Event::YellowLight, wall_);
                c.lastLightPenalty = wall_;
                c.lightPenalised = id;
            }
        }
        if (s.green && rem < L.dist && c.lightGreenCredited != id && c.lightPenalised != id) {
            c.lightGreenCredited = id;
            rules_.event(Rules::Event::GreenPass, wall_);
        }
    }
    // Speeding (0x5464a2): above limit + limit/10, repeats every 3 s.
    if (kmh > map_.speedLimit * 1.1f && kmh > c.cruise && wall_ > c.lastSpeeding + 3.0) {
        c.lastSpeeding = wall_;
        rules_.event(Rules::Event::Speeding, wall_);
    }
    // Entering a junction too fast (0x53c1c4): speed - 30 > remaining distance.
    if (!c.siren && kmh - 30.0f > rem && slot_of(c.to, c.from) >= 0 && wall_ > c.lastJunction + 4.0) {
        c.lastJunction = wall_;
        rules_.event(Rules::Event::JunctionFast, wall_);
    }
    junction_rules(c, rem, kmh);
    // 0x546128 tests the forward probe, not a fixed following distance.
    const int ahead = car_ahead(c, nullptr);
    if (!c.siren && ahead >= 0 && wall_ > c.lastTailgate + 3 && in_probe(c, cars_[static_cast<std::size_t>(ahead)], kmh)) {
        c.lastTailgate = wall_;
        rules_.event(Rules::Event::Tailgating, wall_);
    }
}

void Sim::junction_rules(Car& c, float rem, float kmh) {
    const int entry = slot_of(c.to, c.from);
    if (entry < 0) return;
    const auto& nb = map_.nodes[static_cast<std::size_t>(c.to)].nb;
    const int left = nb[static_cast<std::size_t>((entry + 1) % 4)];
    const int ahead = nb[static_cast<std::size_t>((entry + 2) % 4)];
    const int right = nb[static_cast<std::size_t>((entry + 3) % 4)];
    // 0x5397c8 uses the greater half-width of the two perpendicular roads.
    float edge = 0;
    for (int side : {left, right}) {
        if (side < 0) continue;
        const int road = map_.road_between(c.to, side);
        if (road >= 0) edge = std::max(edge, map_.roads[static_cast<std::size_t>(road)].width / 2);
    }
    // 0x539110 releases AI already inside the box. The player scoring site
    // 0x54630a tests inside it; the exact interaction still needs a runtime trace.
    if (edge == 0 || rem - edge - 1 >= kmh || (!c.player && rem < edge)) return;
    const auto next = [](const Car& car) { return car.route.empty() ? -1 : car.route.front(); };
    const int exit = next(c);
    // 0x538abc: only the closest vehicle on each incoming link, within 15 m.
    std::array<const Car*, 3> incoming{};
    std::array<float, 3> distances{15, 15, 15};
    const auto junction = node(c.to);
    const auto f = glm::normalize(flat(junction - node(c.from)));
    const auto side = right_of(f);
    bool occupied = c.waitingLight;
    for (const auto& o : cars_) {
        if (&o == &c || !o.active || (o.to != c.to && o.from != c.to)) continue;
        const auto delta = flat(o.body->position() - junction);
        if (glm::length2(delta) > 225) continue;
        // 0x538ea0 uses one, two or three quadrants depending on the queued exit.
        const auto in_quadrant = [&](float across, float along) {
            return overlaps(junction + (side * across + f * along) * (edge / 2), f, edge, edge, *o.body);
        };
        if (exit < 0 ? overlaps(junction, f, 2 * edge, 2 * edge, *o.body)
                     : in_quadrant(1, -1) || (exit != right && in_quadrant(1, 1)) || (exit == left && in_quadrant(-1, 1)))
            occupied = true;
        if (o.to != c.to || o.from == c.from) continue;
        // A vehicle yielding at a zebra cannot enter the junction. Its actual
        // footprint still blocks the occupied quadrants above.
        if (o.yieldingToWalker) continue;
        const auto index = o.from == right ? 0u : o.from == ahead ? 1u : 2u;
        const float distance = remaining(o) + half_extent(o);
        if (distance < distances[index]) {
            distances[index] = distance;
            incoming[index] = &o;
        }
    }
    int code = 0;
    const bool turning = exit >= 0 && exit != ahead;
    for (std::size_t i = 0; !occupied && i < incoming.size(); ++i) {
        const auto* other = incoming[i];
        if (!other || c.priority > other->priority) continue;
        if (c.priority < other->priority) {
            occupied = true;
            break;
        }
        if (other->waitingLight) continue;
        const int out = next(*other);
        if (i == 0) {
            if (exit == right || (out != left && !turning)) continue;
        } else if (i == 1) {
            if (!turning || (exit == right && out != right)) continue;
            if ((out == left || out == right) && remaining(*other) > rem) continue;
        } else {
            if (!turning || out == c.from || out != right) continue;
        }
        code = static_cast<int>(i) + 2;
        break;
    }
    if (!occupied && !code) return;
    if (!c.player) {
        c.target = std::min(c.target, std::max(rem - edge - 1, 0.0f));
    } else if (code > 1 && rem < edge && wall_ > c.lastRowPenalty + 2) {
        c.lastRowPenalty = wall_;
        rules_.event(code == 2 ? Rules::Event::RightOfWayRight : code == 3 ? Rules::Event::RightOfWayAhead : Rules::Event::RightOfWayLeft, wall_);
    }
}

void Sim::violation_generator() {
    if (wall_ <= lastViolationRoll + kViolationEvery) return;
    const int r = std::uniform_int_distribution<int>(0, 2)(rng_);
    if (r == 2) {  // arms a wrong-parking car for the next placement; Talim never re-places cars
        if (map_.index != 5) armParking_ = true;  // Canlilar+0x30; the 15 s timer is not restarted
        return;
    }
    float gap = 0;
    const int a = car_ahead(player(), &gap);
    if (a < 0) return;
    Car& c = cars_[static_cast<std::size_t>(a)];
    if (c.violation || c.parked || c.type == 12 || c.type == 13 || c.type == 14) return;
    lastViolationRoll = wall_;
    if (r == 0) {
        c.runsRed = true;
    } else {
        litter_.push_back({c.body->position() - c.body->forward() * (c.body->params().length / 2)});
        c.violation = 2;
    }
}

void Sim::crossing_rules(Car& c, float rem, float speed) {
    c.yieldingToWalker = false;
    for (const auto& x : zebras_[static_cast<std::size_t>(c.road)]) {
        // 0x53a4dc dispatches to 0x53a438 for a crossing measured from the origin.
        const auto& w = map_.walks[static_cast<std::size_t>(x.walk)];
        const float distance = x.toward == c.to ? rem - (map_.roads[static_cast<std::size_t>(c.road)].len - x.dist) : rem - x.dist;
        if (distance <= 0 || distance >= speed + w.width / 2 + 2) continue;
        for (const auto& p : peds_) {
            if (!p.active || p.walk != x.walk || !on_road(p, w)) continue;
            if (!c.player) {
                // If already across this walker's path, clear it. Stopping here
                // makes the walker and the driver wait for each other forever.
                if (pedestrian_blocked_by(p, c)) continue;
                c.yieldingToWalker = true;
                c.target = std::min(c.target, std::max(distance - 2, 0.0f));
            } else if (rules_.messages().empty()) {
                rules_.notice("Dikkat Yayaya Öncelik Tanı", wall_);
                if (yieldCount_++ % 5 == 0) ++pedYieldSounds;  // 0x546e5f checks before incrementing
            }
            break;
        }
    }
}

void Sim::position_pedestrian(Pedestrian& p) {
    const auto& w = map_.walks[static_cast<std::size_t>(p.walk)];
    p.dir = glm::normalize(flat(node(p.to) - node(p.from)));
    p.pos = node(p.from) + p.dir * p.along + right_of(p.dir) * 0.8f;
    // The renderer bakes the actor's 0.6 m origin down to the feet.
    if (!on_road(p, w)) p.pos.y += 0.1f;
}

void Sim::spawn_pedestrians(bool initial) {
    if (peds_.empty() || (!initial && wall_ <= lastPedSpawn_ + 0.2)) return;
    std::array<Pedestrian*, 15> pool;
    int count = 0, active = 0;
    for (auto& p : peds_) {
        if (p.active) ++active;
        else pool[static_cast<std::size_t>(count++)] = &p;
    }
    if (active >= 10 || !count) return;
    for (std::size_t i = 0; i < map_.walks.size(); ++i) {
        const auto& w = map_.walks[i];
        if (w.crossing || w.road < 0) continue;
        const auto road = static_cast<std::size_t>(map_.connIndex[static_cast<std::size_t>(w.road)]);
        const auto& v = view_[road];
        if (initial ? !v.visible : !v.spawnWalkers) continue;
        int from = w.a, to = w.b;
        if (!initial) {
            int occupants = 0;
            for (const auto& p : peds_) occupants += p.active && p.walk == static_cast<int>(i);
            if (occupants >= std::uniform_int_distribution<int>(1, 3)(rng_)) continue;
            const auto junction = node(v.toward);
            if (glm::length2(node(from) - junction) < glm::length2(node(to) - junction)) std::swap(from, to);
        }
        const auto slot = static_cast<std::size_t>(std::uniform_int_distribution<int>(0, count - 1)(rng_));
        auto& p = *pool[slot];
        pool[slot] = pool[static_cast<std::size_t>(--count)];
        p.walk = static_cast<int>(i);
        p.from = from;
        p.to = to;
        p.waitingLight = p.latchedLight = -1;
        p.cruise = initial ? 3.0f : 4.0f;
        p.speed = p.animTime = 0;
        p.along = initial ? static_cast<float>(std::uniform_int_distribution<int>(10, 49)(rng_))
                          : std::max(0.0f, static_cast<float>(std::uniform_int_distribution<int>(0, static_cast<int>(std::round(w.len)) - 1)(rng_)) - w.len / 5);
        p.active = true;
        position_pedestrian(p);
        lastPedSpawn_ = wall_;
        if (!initial || ++active >= 10 || !count) break;
    }
}

void Sim::update_pedestrians(double dtd) {
    const float dt = static_cast<float>(dtd);
    for (auto& p : peds_) {
        if (!p.active) continue;
        const auto& w = map_.walks[static_cast<std::size_t>(p.walk)];
        if (w.road >= 0 && !w.crossing) {
            const auto& view = view_[static_cast<std::size_t>(map_.connIndex[static_cast<std::size_t>(w.road)])];
            if (!view.visible && !view.spawnWalkers) {
                p.active = false;
                continue;
            }
        }
        float target = p.cruise;
        p.waitingLight = -1;
        const int road = crossedRoad_[static_cast<std::size_t>(p.walk)];
        if (road >= 0) {
            position_pedestrian(p);
            // 0x5457a8: point already inside the car -> move to the far kerb. The
            // separate 1.5 m forward probe (0x5456d4) only stops the pedestrian.
            for (const auto& c : cars_) {
                if (!c.active || c.road != road) continue;
                if (overlaps(p.pos, p.dir, 0, 0, *c.body)) {
                    if (c.player) rules_.event(Rules::Event::PedestrianHit, wall_);
                    p.along = w.len;
                    break;
                }
                if (pedestrian_blocked_by(p, c)) target = 0;
            }
        }
        for (std::size_t i = 0; i < map_.lights.size(); ++i) {
            const auto& l = map_.lights[i];
            if (l.on != p.to || l.toward != p.from) continue;
            const auto& state = lightState_[i];
            const float d = w.len - p.along - l.dist;
            if ((state.red || state.yellow) && d > 0 && d < p.speed + 1) {
                p.waitingLight = static_cast<int>(i);
                if (d < 1) target = 0;
            }
        }
        for (const auto& ahead : peds_) {
            if (ahead.active && ahead.walk == p.walk && ahead.to == p.to && ahead.along > p.along && ahead.along - p.along < 0.7f) {
                target = 0;
                break;
            }
        }
        p.speed = approach(p.speed, target, 10 * dt);
        p.along += p.speed * dt * (32.0f / 115);  // 0x545bd4 -> 0x5080ac
        if (p.speed > 0) {
            const float interval = std::max(30.0f, std::round(1.2f / dt / p.speed));
            p.animTime += dt * 30 / interval;
        } else {
            p.animTime = 0;
        }
        if (p.along >= w.len) {
            int next = -1, count = 0;
            for (std::size_t i = 0; i < map_.walks.size(); ++i) {
                const auto& o = map_.walks[i];
                if (static_cast<int>(i) == p.walk || (o.a != p.to && o.b != p.to)) continue;
                if (std::uniform_int_distribution<int>(1, ++count)(rng_) == 1) next = static_cast<int>(i);
            }
            if (next < 0) {
                p.active = false;
                continue;
            }
            p.walk = next;
            const auto& o = map_.walks[static_cast<std::size_t>(next)];
            p.from = p.to;
            p.to = o.a == p.from ? o.b : o.a;
            p.along -= w.len;
            p.waitingLight = -1;
        }
        position_pedestrian(p);
    }
}

void Sim::update(double dt, const DriveInput& input) {
    wall_ += dt;
    if (paused_) return;
    update_lights();
    rules_.expire(wall_);
    if (map_.index >= 2 && map_.index <= 4) {
        update_view(cameraMode_ >= 2 && cameraMode_ <= 4 ? 1000.0f : 170.0f);
        spawner();
        spawn_pedestrians(false);
        update_pedestrians(dt);
    }
    for (auto& c : cars_) {
        if (!c.active) continue;
        if (c.player) {
            apply_player_input(*c.body, input, dt, false);
            const bool fwdKey = input.up, backKey = input.down;
            c.brakeLights = input.handbrake || input.brake || (fwdKey && c.body->speed > 0) || (backKey && c.body->speed < 0);
            c.reverseLights = (backKey && c.body->speed >= 0) || (fwdKey && c.body->speed > 0);
        } else {
            ai_control(c, dt);
        }
    }
    phys_->advance(dt, [this] {
        for (auto& c : cars_)
            if (c.active) c.body->update_joints();
    });
    time_ += dt;
    Car& p = player();
    update_player_road(p);
    p.inHospitalZone = std::find(hospitalRoads_.begin(), hospitalRoads_.end(), p.road) != hospitalRoads_.end() &&
                       (p.inHospitalZone || p.road != p.prevRoad);
    p.prevRoad = p.road;
    player_rules(p);
    bus_rules(p);
    violation_generator();
    if (map_.index == 5) spawner();
    if (hasTrain_) update_train(dt);
}

}  // namespace tto
