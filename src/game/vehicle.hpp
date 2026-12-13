#pragma once
#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <vector>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

namespace tto {

enum class Backend { Jolt, Ode };
struct MapBox;
inline constexpr int defaultPhysicsHz = 60; // closest measured Yaris acceleration and braking; four Jolt collision substeps
inline constexpr Backend defaultBackend = Backend::Jolt;

struct VehicleTuning {
    float torqueScale = 1, springScale = 1, dampingScale = 1, gripScale = 1, steeringScale = 1;
};

// TMotorlu.Create (0x540a64). Car-local +X left, +Y up, +Z forward.
struct CarParams {
    static constexpr float chassisMass = 5, wheelMass = 1, totalMass = chassisMass + 4 * wheelMass;
    glm::vec3 center_of_mass() const;
    float length = 2.8f, width = 0.95f, height = 0.7f, radius = 0.25f;
    glm::vec3 wheelA{0.1f, -0.05f, -0.4f}, wheelC{0.1f, -0.05f, 0.5f};
    bool frontTraction = false;
    VehicleTuning tuning;
    std::array<glm::vec3, 4> centers() const;
};

struct WheelState {
    glm::vec3 point{}, normal{};
    float compression = 0, longitudinalSlip = 0, lateralSlip = 0;
    bool contact = false;
};
struct Drivetrain {
    float rpm = 0, torque = 0;
    int gear = 0;
    std::array<WheelState, 4> wheels{};
};

class Vehicle {
public:
    explicit Vehicle(const CarParams& p) : p_(p) {}
    virtual ~Vehicle() = default;
    virtual void place(glm::vec3 pos, glm::vec3 forward) = 0;
    virtual void update_joints() = 0;
    virtual glm::vec3 position() const = 0;
    virtual glm::quat rotation() const = 0;
    virtual glm::vec3 velocity() const = 0;
    virtual glm::mat4 wheel_transform(int i) const = 0;
    virtual glm::vec2 wheel_angles(int i) const = 0;
    virtual void set_enabled(bool on) = 0;
    virtual Drivetrain drivetrain() const = 0;
    float kmh() const { return glm::length(velocity()) * 10.8f; }
    void set_kmh(float v) { speed = -v / p_.radius / 3.6f / 3.0f; }
    glm::vec3 forward() const { return rotation() * glm::vec3(0, 0, 1); }
    glm::mat4 transform() const;
    const CarParams& params() const { return p_; }
    float steer = 0, speed = 0; // positive steer = right; negative wheel target = forward
    bool motorRunning = false, brake = false, handbrake = false;
    float brakeAmount = 1;
protected:
    CarParams p_;
};

using StaticId = std::uintptr_t; // zero denotes no obstacle
struct PhysicsStats { unsigned active = 0, sleeping = 0; };
class Physics {
public:
    virtual ~Physics() = default;
    virtual std::unique_ptr<Vehicle> create_car(const CarParams&, glm::vec3 pos, glm::vec3 forward) = 0;
    virtual StaticId add_static_box(glm::vec3 center, glm::vec3 size, glm::vec3 facing) = 0;
    virtual void load_boxes(std::span<const MapBox> boxes);
    virtual void remove_static(StaticId id) = 0;
    virtual void add_static_trimesh(std::vector<glm::vec3> verts, std::vector<int> indices) = 0;
    virtual void advance(double realDt, const std::function<void()>& updateMotors) = 0;
    virtual PhysicsStats stats() const = 0;
    void set_paused(bool p) { paused_ = p; }
    std::function<void(const Vehicle*, const Vehicle*, float)> onDynamicContact;
protected:
    bool paused_ = false;
};
std::unique_ptr<Physics> make_physics(Backend backend, int hz = defaultPhysicsHz);
std::unique_ptr<Physics> make_jolt(int hz);
#ifdef TTO_WITH_ODE
std::unique_ptr<Physics> make_ode();
#endif

struct DriveInput {
    bool up = false, down = false, left = false, right = false, brake = false, handbrake = false;
    bool joystick = false;
    float joyX = 0, joyY = 0;
    float brakeAmount = 1;
};
void apply_player_input(Vehicle& car, const DriveInput& in, double dt, bool frozen);
}  // namespace tto
