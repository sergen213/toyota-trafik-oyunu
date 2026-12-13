#include <gtest/gtest.h>

#include "game/jolt_world.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <thread>

namespace tto {
namespace {
constexpr glm::vec3 forward(0, 0, 1);

TEST(JoltWorld, WallClockRatePauseAndCatchUp) {
    EXPECT_THROW(make_jolt(0), std::invalid_argument);
    for (int hz : {60, 120, 240}) {
        SCOPED_TRACE(hz);
        auto world = make_jolt(hz);
        auto car = world->create_car({}, {0, 20, 0}, forward);
        int updates = 0;
        auto motors = [&] { ++updates; car->update_joints(); };
        world->advance(0.5 / hz, motors);
        world->set_paused(true);
        world->advance(1, motors);
        world->set_paused(false);
        EXPECT_EQ(updates, 0);
        EXPECT_FLOAT_EQ(car->position().y, 20);
        world->advance(0.5 / hz, motors);
        EXPECT_EQ(updates, 1);
        for (int i = 1; i < hz / 10; ++i) world->advance(1.0 / hz, motors);
        EXPECT_NEAR(car->velocity().y, -3.5f, 0.05f); // -10 m/s², 0.1 s wall = 0.35 s simulated
        EXPECT_EQ(updates, hz / 10);
        world->advance(10, motors);
        EXPECT_EQ(updates, hz / 10 + static_cast<int>(0.04 * hz));
    }
}

TEST(JoltWorld, RotatedBarrierClearanceAndRemovalAreWorldLocal) {
    auto world = make_jolt(120);
    auto& query = static_cast<JoltWorld&>(*world);
    const auto barrier = world->add_static_box({0, 1, 5}, {2, 2, 6}, {1, 0, 0});
    const glm::vec3 start(2, 1, 0), across(0, 0, 10);
    auto ray = query.cast_static(start, across);
    auto swept = query.cast_static(start, across, 0.5f);
    ASSERT_TRUE(ray);
    ASSERT_TRUE(swept);
    EXPECT_NEAR(*ray, 0.4f, 1e-4f);
    EXPECT_NEAR(*swept, 0.35f, 1e-4f);
    {
        auto other = make_jolt(60);
        EXPECT_FALSE(static_cast<JoltWorld&>(*other).cast_static(start, across));
    }
    world->remove_static(barrier);
    EXPECT_FALSE(query.cast_static(start, across));
    world->add_static_box({0, 1, 5}, {2, 2, 6}, {1, 0, 0});
    world->remove_static(barrier); // stale handle after a body slot was reused
    EXPECT_TRUE(query.cast_static(start, across));
}

TEST(JoltWorld, RoadMeshSupportsWheelsAndRejectsInvalidIndices) {
    auto world = make_jolt(120);
    const std::vector<glm::vec3> road{{-10, 0, -10}, {-10, 0, 10}, {10, 0, 10}, {10, 0, -10}};
    EXPECT_THROW(world->add_static_trimesh(road, {0, 1, -1}), std::invalid_argument);
    EXPECT_THROW(world->add_static_trimesh(road, {0, 1, 2, 3}), std::invalid_argument);
    world->add_static_trimesh(road, {0, 1, 2, 0, 2, 3});
    auto car = world->create_car({}, {0, 1, 0}, forward);
    for (int i = 0; i < 90; ++i) world->advance(1.0 / 120, [&] { car->update_joints(); });
    EXPECT_NEAR(car->position().y, 0.65f, 0.2f);
    for (const auto& wheel : car->drivetrain().wheels) EXPECT_TRUE(wheel.contact);
}

TEST(JoltWorld, FastFallCannotTunnelThroughZeroHeightMapSlab) {
    auto world = make_jolt(60);
    world->add_static_box({0, 0, 0}, {100, 0, 100}, forward);
    const auto hit = static_cast<JoltWorld&>(*world).cast_static({0, 1, 0}, {0, -2, 0});
    ASSERT_TRUE(hit);
    EXPECT_NEAR(*hit, 0.5f, 1e-5f);
    auto car = world->create_car({}, {0, 200, 0}, forward);
    float fastest = 0;
    for (int i = 0; i < 135; ++i) {
        world->advance(1.0 / 60, [&] { car->update_joints(); });
        fastest = std::max(fastest, -car->velocity().y);
        ASSERT_GT(car->position().y, 0.0f);
    }
    EXPECT_GT(fastest, 50.0f); // over a chassis height per solver substep
}

TEST(JoltWorld, MovingTriggerSeesRestingCarWithoutBlockingOrReportingCrashes) {
    auto world = make_jolt(120);
    auto& query = static_cast<JoltWorld&>(*world);
    const auto road = world->add_static_box({0, -0.5f, 0}, {100, 1, 100}, forward);
    auto car = world->create_car({}, {0, 0.7f, 0}, forward);
    world->onDynamicContact = [](const Vehicle*, const Vehicle*, float) { ADD_FAILURE() << "non-car contact"; };
    auto tick = [&] { world->advance(1.0 / 120, [&] { car->update_joints(); }); };
    for (int i = 0; i < 180; ++i) tick();
    EXPECT_EQ(world->stats().sleeping, 1u);
    const glm::vec3 at = car->position();
    const auto crossing = query.add_trigger({10, 1, 0}, {1, 2, 1}, forward);
    tick();
    EXPECT_FALSE(query.triggered(crossing, *car));
    query.move_trigger(crossing, at);
    tick();
    EXPECT_TRUE(query.triggered(crossing, *car));
    EXPECT_NEAR(glm::length(car->position() - at), 0, 1e-3f);
    EXPECT_FALSE(query.cast_static(at, {0, 0, 5}, 0.1f)); // neither trigger nor car is part of the road
    query.move_trigger(crossing, {10, 1, 0});
    tick();
    EXPECT_FALSE(query.triggered(crossing, *car));
    world->remove_static(crossing);
    world->remove_static(road);
    for (int i = 0; i < 20; ++i) tick();
    EXPECT_LT(car->position().y, 0);
    car->set_enabled(false);
    tick();
    EXPECT_EQ(world->stats().active + world->stats().sleeping, 0u);
    car->set_enabled(true);
    tick();
    EXPECT_EQ(world->stats().active, 1u);
}

TEST(JoltWorld, DeferredContactAllowsVehicleDespawnOnGameThread) {
    auto world = make_jolt(60);
    auto a = world->create_car({}, {0, 2, 0}, forward);
    auto b = world->create_car({}, {0, 2, 2.5f}, forward);
    const auto caller = std::this_thread::get_id();
    int contacts = 0;
    world->onDynamicContact = [&](const Vehicle* x, const Vehicle* y, float speed) {
        EXPECT_EQ(std::this_thread::get_id(), caller);
        EXPECT_TRUE((x == a.get() && y == b.get()) || (x == b.get() && y == a.get()));
        EXPECT_TRUE(std::isfinite(speed));
        ++contacts;
        b.reset(); // requires released physics locks and no dangling queued callbacks
    };
    world->advance(1.0 / 60, {});
    world->advance(1.0 / 60, {});
    EXPECT_EQ(contacts, 1);
    EXPECT_EQ(world->stats().active, 1u);
}
}  // namespace
}  // namespace tto
