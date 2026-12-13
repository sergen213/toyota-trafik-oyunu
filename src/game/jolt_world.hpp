#pragma once

#include "game/vehicle.hpp"

#include <optional>

namespace JPH { class PhysicsSystem; }

namespace tto {

// Access from the game thread between solves. Vehicles must be destroyed before their world.
class JoltWorld : public Physics {
public:
    // Kinematic, non-solid boxes; remove with remove_static. A crossing counts even if
    // it lasted only one substep of the last advance that simulated any time.
    virtual StaticId add_trigger(glm::vec3 center, glm::vec3 size, glm::vec3 facing) = 0;
    virtual void move_trigger(StaticId id, glm::vec3 center) = 0;
    virtual bool triggered(StaticId id, const Vehicle& car) const = 0;

    // Segment fraction to the first map surface. A positive radius sweeps a sphere.
    virtual std::optional<float> cast_static(glm::vec3 origin, glm::vec3 delta, float radius = 0) const = 0;
};

std::unique_ptr<Vehicle> make_jolt_car(JPH::PhysicsSystem&, const CarParams&, glm::vec3 pos, glm::vec3 forward,
                                       float step);

}  // namespace tto
