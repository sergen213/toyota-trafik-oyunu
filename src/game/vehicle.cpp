#include "game/vehicle.hpp"
#include "data/mapdata.hpp"
#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace tto {

std::unique_ptr<Physics> make_physics(Backend backend, int hz) {
    if (backend == Backend::Jolt) return make_jolt(hz);
#ifdef TTO_WITH_ODE
    return make_ode();
#else
    throw std::invalid_argument("ODE comparison backend not built");
#endif
}

void Physics::load_boxes(std::span<const MapBox> boxes) {
    for (const auto& b : boxes)
        add_static_box({b.center[0], b.center[1], b.center[2]}, {b.size[0], b.size[1], b.size[2]},
                       {b.facing[0], b.facing[1], b.facing[2]});
}

std::array<glm::vec3, 4> CarParams::centers() const {
    const glm::vec3 a(width / 2 + wheelA.x, -height / 2 + wheelA.y, length / 2 + wheelA.z);
    const glm::vec3 c(width / 2 + wheelC.x, -height / 2 + wheelC.y, -length / 2 + wheelC.z);
    return {a, {-a.x, a.y, a.z}, c, {-c.x, c.y, c.z}};
}

glm::vec3 CarParams::center_of_mass() const {
    glm::vec3 sum(0);
    for (auto hub : centers()) sum += hub;
    return sum * (wheelMass / totalMass);
}

glm::mat4 Vehicle::transform() const {
    glm::mat4 m = glm::mat4_cast(rotation());
    m[3] = glm::vec4(position(), 1);
    return m;
}

void apply_player_input(Vehicle& car, const DriveInput& in, double dtd, bool frozen) {
    car.brake = in.brake && !frozen;
    car.brakeAmount = in.brakeAmount;
    car.handbrake = in.handbrake;
    const float dt = static_cast<float>(dtd);
    const float A = 3 * dt;
    const float turn = 0.8f * dt;
    // Original coast is per cadencer frame. The Wine release trace measured
    // 218 decay updates in 1.7 s. Apply that rate at fixed gameplay cadence.
    static const float coast = std::pow(0.993f, 218.f / (1.7f * 60));
    car.steer = std::clamp(car.steer, -1.0f, 1.0f);
    car.speed = std::clamp(car.speed, -35.0f, 10.0f);
    if (!frozen) {
        if (in.joystick) {
            const float x = std::clamp(in.joyX, -100.0f, 100.0f) / 10.0f;
            car.steer = (x < 0 ? -1.0f : 1.0f) * x * x / 300.0f;
        } else if (in.right) car.steer += car.steer < 0 ? 3 * turn : turn;
        else if (in.left) car.steer -= car.steer > 0 ? 3 * turn : turn;
        else car.steer *= 0.5f;
    }
    if (in.handbrake) {
        car.motorRunning = false;
        car.speed = 0;
    } else if (!frozen && in.joystick) {
        // Joystick drive (0x541410): k = floor(Y/10)/100, opposite direction brakes x4.
        car.motorRunning = true;
        const float steps = std::floor(std::clamp(in.joyY, -100.0f, 100.0f) / 10.0f);
        const float k = steps / 100.0f;
        car.speed += in.joyY * car.speed < 0 ? 4 * k : k;
        if (steps == 0) car.speed *= coast;
        if (in.brake) {
            const float amount = 5 * A * in.brakeAmount;
            car.speed -= std::clamp(car.speed, -amount, amount);
        }
    } else if (!frozen) {
        if (in.down || in.brake) {
            car.motorRunning = true;
            if (in.brake) {
                if (std::abs(car.speed) < 0.1f) car.speed = 0;
                else if (car.speed < 0) car.speed += 5 * A;
                else car.speed -= 5 * A;
            } else {
                car.speed += car.speed < 0 ? 5 * A : A;
            }
        } else if (in.up) {
            car.motorRunning = true;
            car.speed -= car.speed > 0 ? 5 * A : A;
        } else {
            car.speed *= coast;
            if (car.kmh() < 2) car.speed = 0;
        }
    }
}

}  // namespace tto
