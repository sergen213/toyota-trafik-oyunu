// Sim-level checks of the map actors on the recovered map layouts (data/maps.json, no game files).
#include <algorithm>
#include <gtest/gtest.h>

#include "data/mapdata.hpp"
#include "game/traffic.hpp"

using namespace tto;

namespace {
const std::vector<MapData>& maps() {
    static const auto m = load_maps(std::filesystem::path(TTO_SOURCE_DIR) / "data" / "maps.json");
    return m;
}
Sim make(const MapData& map, unsigned seed = 7) {
    Sim::Config c;
    c.seed = seed;
    return Sim(map, std::vector<CarParams>(16), {}, c);
}
Sim make(int index, unsigned seed = 7) {
    return make(maps().at(static_cast<std::size_t>(index - 1)), seed);
}
Pedestrian walker(const MapData& map, int connection, float along) {
    Pedestrian p;
    p.active = true;
    p.walk = map.connIndex.at(static_cast<std::size_t>(connection));
    const auto& w = map.walks.at(static_cast<std::size_t>(p.walk));
    p.from = w.a;
    p.to = w.b;
    p.along = along;
    return p;
}
void run(Sim& s, double seconds) {
    for (int i = 0; i < static_cast<int>(seconds * 60); ++i) s.update(1.0 / 60.0, {});
}
int active_ai(Sim& s) {
    int n = 0;
    for (const auto& c : s.cars()) n += c.active && !c.player;
    return n;
}
}  // namespace

TEST(World, TrainClosesLevelCrossingsOnSehir) {
    Sim s = make(3);
    ASSERT_TRUE(s.has_train());
    ASSERT_EQ(s.crossings().size(), 10u) << "ten TDingDing on the railway approaches";
    const auto& x = s.crossings().back();  // first approach reached from node 22
    for (int i = 0; i < 60 * 40 && !x.closed; ++i) s.update(1.0 / 60.0, {});
    ASSERT_TRUE(s.train().running);
    ASSERT_TRUE(x.closed);
    const auto& light = s.lights().at(static_cast<std::size_t>(x.light));
    EXPECT_TRUE(light.red);
    EXPECT_TRUE(x.moving);
    EXPECT_EQ(x.block, 0u);
    for (int i = 0; i < 60 * 5 && !x.block; ++i) s.update(1.0 / 60.0, {});
    ASSERT_NE(x.block, 0u);
    EXPECT_FLOAT_EQ(x.boom, 0);
    for (int i = 0; i < 60 * 13 && (x.closed || x.boom != -70); ++i) s.update(1.0 / 60.0, {});
    EXPECT_TRUE(light.green);
    EXPECT_FALSE(light.red);
    EXPECT_EQ(x.block, 0u);
    EXPECT_FLOAT_EQ(x.boom, -70);
}

TEST(World, CitySpawnerKeepsTrafficUnderTheLimit) {
    Sim s = make(2);
    EXPECT_EQ(active_ai(s), 0) << "Kasaba starts with the player only";
    run(s, 0.25);
    EXPECT_EQ(active_ai(s), 0);
    run(s, 0.25);
    ASSERT_EQ(active_ai(s), 1);
    for (const auto& car : s.cars()) {
        if (!car.active || car.player) continue;
        const auto& r = s.map().roads.at(static_cast<std::size_t>(car.road));
        EXPECT_TRUE(car.from == r.a ? r.aToB : r.bToA);
        EXPECT_NE(car.road, s.player().road);
        EXPECT_TRUE(car.to == 22 || car.to == 17 || car.to == 12);
    }
    run(s, 7.5);
    const int n = active_ai(s);
    EXPECT_GT(n, 3);
    EXPECT_LE(n + 1, 11) << "EtkinArabaSayisi includes the player";
}

TEST(World, CityJunctionKeepsNearbyTrafficUntilItFallsBehind) {
    auto map = maps()[1];
    // Six metres past junction 17, the previous road 22->17 leaves the spawn list.
    map.cars = {{2, 17, 12, 6, 60}, {0, 22, 17, 98, 40}, {1, 22, 17, 39, 40}};
    Sim s = make(map);
    s.set_camera_mode(5);
    s.update(1.0 / 60, {});
    ASSERT_TRUE(s.cars()[0].active) << "following 16 m behind";
    EXPECT_FALSE(s.cars()[1].active) << "distant traffic still returns to the pool";

    // At the same 75 m gap as the second car, the close follower has a release margin.
    s.set_camera_mode(1);
    s.player().body->place({1.5f, 0.72f, 43}, {0, 0, -1});
    s.update(1.0 / 60, {});
    EXPECT_TRUE(s.cars()[0].active);
    s.player().body->place({1.5f, 0.72f, 18}, {0, 0, -1});
    s.update(1.0 / 60, {});
    EXPECT_FALSE(s.cars()[0].active);
}

TEST(World, PassingStationaryPlayerClearsTheLaneWithoutContact) {
    MapData road;
    road.index = 1;
    road.nodes = {{{0, 0, 0}, {-1, -1, 1, -1}}, {{0, 0, 100}, {0, -1, -1, -1}}};
    road.roads.push_back({0, 1, 6, 100});
    road.boxes.push_back({{0, -0.5f, 50}, {100, 1, 200}, {0, 0, 1}});
    road.cars = {{2, 0, 1, 40, 60}, {5, 0, 1, 20, 50}};
    for (int hz : {60, 120, 240}) {
        SCOPED_TRACE(hz);
        Sim::Config cfg;
        cfg.physicsHz = hz;
        Sim sim(road, std::vector<CarParams>(16), {}, cfg);
        auto& passing = sim.cars()[5];
        passing.cruise = 42;
        for (int i = 0; i < 600 && passing.body->position().z < 45; ++i)
            sim.update(1.0 / 60, {});
        EXPECT_GT(passing.body->position().z, 45);
        EXPECT_EQ(sim.crashSounds, 0);
        EXPECT_NEAR(sim.player().body->position().z, 40, 0.1f);

        auto queue = road;
        queue.cars[0].dist = 75; // Too close to the junction to pass.
        Sim stopped(queue, std::vector<CarParams>(16), {}, cfg);
        stopped.cars()[5].cruise = 42;
        for (int i = 0; i < 900; ++i) stopped.update(1.0 / 60, {});
        EXPECT_GT(stopped.cars()[5].body->position().z, 65);
        EXPECT_LT(stopped.cars()[5].body->position().z, 72);
        EXPECT_LT(stopped.cars()[5].body->kmh(), 0.5f);
        EXPECT_EQ(stopped.crashSounds, 0);
    }
}

TEST(World, OtobanSpawnsOncomingTraffic) {
    Sim s = make(5);
    s.update(1.0 / 60.0, {});
    ASSERT_EQ(active_ai(s), 1);
    s.set_paused(true);
    s.set_paused(false);
    for (const auto& car : s.cars()) {
        if (!car.active || car.player) continue;
        EXPECT_EQ(car.from, 8);
        EXPECT_EQ(car.to, 7);
        EXPECT_GE(car.cruise, 90);
        EXPECT_LE(car.cruise, 99);
    }
}

TEST(World, EmergencyVehiclesUseSirenAndPriority) {
    auto map = maps()[0];
    map.cars[1].car = 11;
    map.cars[2].car = 12;
    Sim s = make(map);
    for (int type : {12, 13}) {
        const Car& c = s.cars().at(static_cast<std::size_t>(type - 1));
        ASSERT_TRUE(c.active);
        EXPECT_TRUE(c.siren);
        EXPECT_EQ(c.priority, type == 12 ? 101 : 100);
    }
}

TEST(World, TalimHasNoDynamicTraffic) {
    Sim s = make(1);
    const int n = active_ai(s);
    run(s, 5);
    EXPECT_EQ(active_ai(s), n) << "Talim never re-places cars (Canlilar+0x6c = 0)";
    EXPECT_FALSE(s.has_train());
}

TEST(World, TakeOverMovesControlAndBack) {
    Sim s = make(1);
    int other = -1;
    for (std::size_t i = 0; i < s.cars().size(); ++i)
        if (s.cars()[i].active && !s.cars()[i].player) other = static_cast<int>(i);
    ASSERT_GE(other, 0);
    s.take_over(other);
    EXPECT_EQ(&s.player(), &s.cars()[static_cast<std::size_t>(other)]);
    s.take_over(kPlayerType - 1);
    EXPECT_EQ(s.player().type, kPlayerType);
}

TEST(World, RedCrossingDistinguishesWaitingFromPassing) {
    const auto& map = maps()[1];
    Sim s = make(map);
    // Group 2 starts red, group 3 green. Both heads are 8 m from the far kerb.
    const auto head = std::ranges::find_if(map.lights, [](const auto& l) { return l.on == 29 && l.toward == 26; });
    ASSERT_NE(head, map.lights.end());
    ASSERT_TRUE(s.lights().at(head - map.lights.begin()).red);
    s.pedestrians() = {walker(map, 104, 3.4f), walker(map, 152, 3.4f)};
    run(s, 0.1);
    const auto& p = s.pedestrians().front();
    EXPECT_FLOAT_EQ(p.along, 3.4f);
    EXPECT_GT(s.pedestrians()[1].along, 3.4f);
    EXPECT_EQ(s.pedestrian_violation(1), -1);
    EXPECT_EQ(s.pedestrian_violation(0), -1);
    s.pedestrians().front().along = 6;
    s.update(1.0 / 60.0, {});
    EXPECT_GE(s.pedestrian_violation(0), 0);
}

TEST(World, SameDirectionPedestrianSpacingAndWalkSpeed) {
    const auto& map = maps()[1];
    Sim s = make(map);
    s.pedestrians() = {walker(map, 93, 12), walker(map, 93, 12.6f)};
    s.update(1.0 / 60.0, {});
    EXPECT_FLOAT_EQ(s.pedestrians()[0].along, 12);
    EXPECT_GT(s.pedestrians()[1].along, 12.6f);
    std::swap(s.pedestrians()[1].from, s.pedestrians()[1].to);
    s.update(1.0 / 60.0, {});
    EXPECT_GT(s.pedestrians()[0].along, 12);
    s.pedestrians()[0].speed = 4;
    const float before = s.pedestrians()[0].along;
    run(s, 1);
    EXPECT_NEAR(s.pedestrians()[0].along - before, 4 * 32.0f / 115, 0.0001f);
}

TEST(World, CarAlreadyBlockingWalkerClearsTheCrossing) {
    auto map = maps()[2];
    map.lights.clear();
    map.cars = {{2, 14, 13, 20, 60}, {0, 11, 12, 4.32f, 40}};
    Sim s = make(map);
    const auto p = walker(map, 125, 5.65f);
    s.pedestrians() = {p};
    s.update(1.0 / 60, {});
    EXPECT_FLOAT_EQ(s.pedestrians().front().along, p.along);
    EXPECT_GT(s.cars()[0].target, 0);
    run(s, 2);
    EXPECT_GT(s.pedestrians().front().along, p.along);
}

TEST(World, CrossingYieldUsesLinkedRoadAndBothKerbs) {
    auto map = maps()[1];
    map.lights.clear();
    map.cars = {{2, 0, 1, 12, 60}};
    map.cars.push_back({0, 0, 1, 57.6f, 40});
    Sim s = make(map);
    const Car& ai = s.cars()[0];
    for (const float along : {2.7f, 9.3f, 6.0f}) {
        s.pedestrians() = {walker(map, 153, along)};
        s.update(1.0 / 60.0, {});
        if (along == 6) {
            EXPECT_FLOAT_EQ(ai.target, 0);
        } else {
            EXPECT_GT(ai.target, 0);
        }
    }
    EXPECT_EQ(s.rules().pedHit, 0);
    EXPECT_TRUE(s.rules().messages().empty());
}

TEST(World, YieldWarningIsNotAnImpactOrARecurringSound) {
    auto map = maps()[1];
    map.lights.clear();
    map.cars = {{2, 0, 1, 57.6f, 60}};
    Sim s = make(map);
    s.pedestrians() = {walker(map, 153, 5)};
    run(s, 0.1);
    ASSERT_EQ(s.rules().messages().size(), 1u);
    EXPECT_EQ(s.rules().messages().front().text, "Dikkat Yayaya Öncelik Tanı");
    EXPECT_EQ(s.pedYieldSounds, 1);
    EXPECT_EQ(s.rules().score(), 0);
}

TEST(World, CrossingProbeStopsBeforeEnteringVehicle) {
    auto map = maps()[1];
    map.lights.clear();
    map.cars = {{2, 0, 1, 59.2f, 60}};
    Sim s = make(map);
    s.pedestrians() = {walker(map, 153, 6.5f)};
    run(s, 0.1);
    EXPECT_FLOAT_EQ(s.pedestrians().front().along, 6.5f);
    EXPECT_EQ(s.rules().pedHit, 0);
}

TEST(World, PedestrianHitOnlyOnLinkedRoadMovesWalkerClear) {
    auto map = maps()[1];
    map.lights.clear();
    map.cars = {{2, 0, 1, 59.2f, 60}};
    Sim s = make(map);
    // Same physical overlap, wrong road link: no hit.
    s.pedestrians() = {walker(map, 153, 7.5f)};
    auto& car = s.player();
    car.road = map.road_between(0, 5);
    s.update(1.0 / 60.0, {});
    EXPECT_EQ(s.rules().pedHit, 0);
    car.road = map.road_between(0, 1);
    run(s, 0.1);
    EXPECT_EQ(s.rules().pedHit, 1);
    EXPECT_EQ(s.rules().score(), -17);
    EXPECT_NE(s.pedestrians().front().walk, map.connIndex[153]);
}

TEST(World, PauseFreezesActorsAndAdvancesAtMostOneLightPhase) {
    Sim s = make(2);
    const auto& map = s.map();
    const auto head = std::find_if(map.lights.begin(), map.lights.end(), [](const MapLight& l) { return l.group == 0; });
    ASSERT_NE(head, map.lights.end());
    const auto& light = s.lights().at(static_cast<std::size_t>(head - map.lights.begin()));
    ASSERT_TRUE(light.red && !light.yellow);
    s.pedestrians() = {walker(map, 93, 12)};
    s.set_paused(true);
    run(s, 19);
    EXPECT_TRUE(light.red && !light.yellow);
    EXPECT_DOUBLE_EQ(s.time(), 0);
    EXPECT_FLOAT_EQ(s.pedestrians().front().along, 12);
    s.set_paused(false);
    s.update(1.0 / 60.0, {});
    EXPECT_TRUE(light.red && light.yellow);
    EXPECT_GT(s.pedestrians().front().along, 12);
}

TEST(World, SchoolBusWarningThenSingleOvertakePenalty) {
    auto map = maps()[0];
    map.cars = {{2, 2, 5, 20, 60}, {13, 2, 5, 30, 0}};
    Sim s = make(map);
    auto& bus = s.cars().at(13);
    bus.unloading = true;
    bus.unloadRoad = bus.road;
    s.update(1.0 / 60.0, {});
    ASSERT_FALSE(s.rules().messages().empty());
    EXPECT_EQ(s.rules().messages().back().text, "Dikkat okul taşıtı öğrenci indirirken sollanamaz!");
    EXPECT_EQ(s.rules().schoolBus, 0);
    // Player passes on the opposite lane without physically contacting the bus.
    s.player().body->place({1.5f, 0.72f, 29}, {0, 0, 1});
    run(s, 0.1);
    EXPECT_EQ(s.rules().schoolBus, 1);
    EXPECT_EQ(s.rules().score(), -7);
}

TEST(World, RedPenaltyUsesLeadingEdgeAndTwoSecondCooldown) {
    auto map = maps()[0];
    map.cars = {{2, 1, 2, 56.8f, 60}};
    Sim s = make(map);
    run(s, 0.1);
    EXPECT_EQ(s.rules().red, 1);
    EXPECT_EQ(s.rules().score(), -10);
}

TEST(World, RouteDoesNotInventExitFromOneWayDeadEnd) {
    auto map = maps()[0];
    map.cars.resize(2);
    for (auto& r : map.roads) {
        if (r.a == 2) r.aToB = false;
        if (r.b == 2) r.bToA = false;
    }
    Sim s = make(map);
    s.update(1.0 / 60.0, {});
    EXPECT_TRUE(s.cars()[0].route.empty());
}
