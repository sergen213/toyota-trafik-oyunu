#include <gtest/gtest.h>

#include "game/clock.hpp"
#include "game/vehicle.hpp"

namespace tto {
namespace {

struct Solver {
    Backend backend;
    int hz;
    const char* name;
};
constexpr Solver solvers[] = {
    {Backend::Jolt, 60, "Jolt60"}, {Backend::Jolt, 120, "Jolt120"}, {Backend::Jolt, 240, "Jolt240"},
#ifdef TTO_WITH_ODE
    {Backend::Ode, 70, "Ode"},
#endif
};

class VehicleTest : public testing::TestWithParam<Solver> {
protected:
    std::unique_ptr<Physics> world = make_physics(GetParam().backend, GetParam().hz);
    std::unique_ptr<Vehicle> car = world->create_car({}, {0, 0.6f, 0}, {0, 0, 1});

    void SetUp() override { world->add_static_box({0, -0.5f, 0}, {400, 1, 400}, {0, 0, 1}); }

    void drive(int ticks, DriveInput input) {
        for (int i = 0; i < ticks; ++i) {
            apply_player_input(*car, input, TickClock::step, false);
            world->advance(TickClock::step, [&] { car->update_joints(); });
        }
    }
};

TEST_P(VehicleTest, PlayerInputRampsAndClamps) {
    for (int i = 0; i < 1000; ++i) apply_player_input(*car, {.up = true}, TickClock::step, false);
    EXPECT_FLOAT_EQ(car->speed, -35.05f) << "clamped before the last increment";
    for (int i = 0; i < 200; ++i) apply_player_input(*car, {.right = true}, TickClock::step, false);
    EXPECT_GT(car->steer, 0.9f);
    apply_player_input(*car, {}, TickClock::step, false);
    EXPECT_FLOAT_EQ(car->steer, 0.5f);
    for (int i = 0; i < 300; ++i) apply_player_input(*car, {.down = true}, TickClock::step, false);
    EXPECT_FLOAT_EQ(car->speed, 10.05f);
}

TEST_P(VehicleTest, DirectionChangeBrakesBeforeReversing) {
    car->speed = -2;
    apply_player_input(*car, {.down = true}, TickClock::step, false);
    EXPECT_FLOAT_EQ(car->speed, -1.75f);
    apply_player_input(*car, {.up = true, .left = true}, TickClock::step, true);
    EXPECT_FLOAT_EQ(car->speed, -1.75f);
    EXPECT_FLOAT_EQ(car->steer, 0);
    apply_player_input(*car, {.up = true, .handbrake = true}, TickClock::step, false);
    EXPECT_FALSE(car->motorRunning);
    EXPECT_FLOAT_EQ(car->speed, 0);
}

TEST_P(VehicleTest, AnalogSteeringAndOppositePedal) {
    car->speed = 2;
    apply_player_input(*car, {.joystick = true, .joyX = -100, .joyY = -1}, TickClock::step, false);
    EXPECT_FLOAT_EQ(car->steer, -1.0f / 3);
    EXPECT_FLOAT_EQ(car->speed, 1.96f) << "negative axis uses floor, not truncation; opposite input brakes 4x";
    apply_player_input(*car, {.joystick = true, .joyX = 50, .joyY = 100}, TickClock::step, false);
    EXPECT_FLOAT_EQ(car->steer, 1.0f / 12);
    EXPECT_FLOAT_EQ(car->speed, 2.06f);
}

TEST_P(VehicleTest, CarDrivesForwardOnGround) {
    drive(180, {.up = true});
    EXPECT_GT(car->kmh(), 5.0f);
    EXPECT_GT(car->position().z, 1.0f) << "forward is +Z";
    EXPECT_NEAR(car->position().y, 0.6f, 0.15f);
    for (int i = 0; i < 4; ++i) {
        const auto hub = glm::vec3(car->wheel_transform(i)[3]);
        EXPECT_NEAR(hub.y, car->params().radius, 0.05f);
        EXPECT_GT((hub.x - car->position().x) * (i % 2 ? -1 : 1), 0.3f);
    }
}

TEST_P(VehicleTest, PositiveSteerTurnsRight) {
    drive(240, {.up = true, .right = true});
    // Facing +Z with Y up, the driver's right is -X.
    EXPECT_LT(car->position().x, -1.0f);
}

TEST_P(VehicleTest, BrakeHoldsThenDownDrivesInReverse) {
    drive(180, {.up = true});
    ASSERT_GT(car->velocity().z, 0.5f);
    const float atBrake = car->position().z;
    drive(90, {.brake = true});
    EXPECT_GT(car->position().z, atBrake);
    EXPECT_LT(car->kmh(), 1.0f);
    const float stopped = car->position().z;
    drive(120, {.down = true});
    EXPECT_LT(car->position().z, stopped - 1.0f);
    EXPECT_LT(car->velocity().z, -0.5f);
}

TEST_P(VehicleTest, RecycledVehicleStartsAtRestWithNewHeading) {
    drive(120, {.up = true});
    ASSERT_GT(car->kmh(), 5.0f);
    car->set_enabled(false);
    car->place({10, 0.7f, 25}, {1, 0, 0});
    car->set_enabled(true);
    EXPECT_FLOAT_EQ(car->kmh(), 0);
    EXPECT_FLOAT_EQ(car->speed, 0);
    EXPECT_NEAR(car->forward().x, 1, 1e-5f);
    drive(120, {.up = true});
    EXPECT_GT(car->position().x, 11);
    EXPECT_NEAR(car->position().z, 25, 0.5f);
}

INSTANTIATE_TEST_SUITE_P(Solvers, VehicleTest, testing::ValuesIn(solvers),
                         [](const auto& info) { return info.param.name; });

}  // namespace
}  // namespace tto
