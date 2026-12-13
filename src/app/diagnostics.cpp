#include "app/app.hpp"

#include <cmath>
#include <iomanip>
#include <limits>
#include <nlohmann/json.hpp>

namespace tto {

DriveInput App::replay_input(DriveInput in) {
    if (record_.is_open()) {
        record_ << mapIndex_ << ' ' << in.up << ' ' << in.down << ' ' << in.left << ' ' << in.right << ' '
                << in.brake << ' ' << in.handbrake << ' ' << in.joystick << ' '
                << std::setprecision(std::numeric_limits<float>::max_digits10) << in.joyX << ' ' << in.joyY << ' '
                << in.brakeAmount << '\n';
        if (!record_) throw std::runtime_error("input recording write failed");
    } else if (replay_.is_open()) {
        int map;
        if (!(replay_ >> map >> in.up >> in.down >> in.left >> in.right >> in.brake >> in.handbrake >> in.joystick
                      >> in.joyX >> in.joyY >> in.brakeAmount) || map != mapIndex_ ||
            !(std::abs(in.joyX) <= 101 && std::abs(in.joyY) <= 101 && in.brakeAmount >= 0 && in.brakeAmount <= 1))
            throw std::runtime_error("input replay ended, invalid or on a different map");
    }
    return in;
}

void App::write_telemetry(double tickMs) {
    using Json = nlohmann::json;
    auto vec = [](glm::vec3 v) { return std::array{v.x, v.y, v.z}; };
    const auto& vehicle = *sim_->player().body;
    const auto drive = vehicle.drivetrain();
    const auto stats = sim_->physics().stats();
    const auto& frames = r_->stats();
    const auto& params = vehicle.params();
    Json row{{"map", mapIndex_}, {"wall", sim_->wall()}, {"time", sim_->time()}, {"score", sim_->rules().score()},
             {"target", required_}, {"limit", timeLimit_}, {"paused", sim_->paused()}, {"position", vec(vehicle.position())},
             {"mass", params.totalMass}, {"nominalCenterOfMass", vec(params.center_of_mass())},
             {"physicsHz", opt_.backend == Backend::Jolt ? opt_.physicsHz : 70},
             {"velocity", vec(vehicle.velocity())}, {"forward", vec(vehicle.forward())}, {"kmh", vehicle.kmh()},
             {"steer", vehicle.steer}, {"box", {params.width, params.height, params.length}}, {"radius", params.radius},
             {"active", stats.active}, {"sleeping", stats.sleeping}, {"gameTickMs", tickMs}, {"realNs", SDL_GetTicksNS()},
             {"native", frames.nativePresented}, {"generated", frames.generatedPresented}, {"gpuSamples", frames.gpuSamples},
             {"gpuMs", frames.gpuMs}, {"backend", opt_.backend == Backend::Jolt ? "jolt" : "ode"}};
    if (opt_.backend == Backend::Jolt) {
        row["rpm"] = drive.rpm;
        row["gear"] = drive.gear;
        row["torque"] = drive.torque;
    }
    for (int i = 0; i < 4; ++i) {
        const auto& w = drive.wheels[i];
        const auto angles = vehicle.wheel_angles(i);
        Json wheel{{"center", vec(glm::vec3(vehicle.wheel_transform(i)[3]))}, {"yaw", angles.x}, {"spin", angles.y},
                   {"compression", w.compression}};
        if (opt_.backend == Backend::Jolt) {
            wheel["contact"] = w.contact;
            if (w.contact) {
                wheel["point"] = vec(w.point);
                wheel["normal"] = vec(w.normal);
                wheel["slip"] = {w.longitudinalSlip, w.lateralSlip};
            }
        }
        row["wheels"].push_back(std::move(wheel));
    }
    for (const auto& car : sim_->cars()) if (car.active)
        row["cars"].push_back({{"type", car.type}, {"road", car.road}, {"to", car.to}, {"route", car.route},
            {"position", vec(car.body->position())}, {"cruise", car.cruise}, {"target", car.target}, {"command", car.cmd},
            {"parked", car.parked}, {"unloading", car.unloading}, {"violation", car.violation}});
    std::string lamps;
    for (const auto& l : sim_->lights()) lamps += static_cast<char>('0' + l.red + 2 * l.yellow + 4 * l.green);
    row["lamps"] = std::move(lamps);
    telemetry_ << row.dump() << '\n';
    if (!telemetry_) throw std::runtime_error("telemetry write failed");
}
}  // namespace tto
