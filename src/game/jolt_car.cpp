#include <Jolt/Jolt.h>
#include "game/jolt_world.hpp"

#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/OffsetCenterOfMassShape.h>
#include <Jolt/Physics/PhysicsSystem.h>
#include <Jolt/Physics/Vehicle/WheeledVehicleController.h>

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace tto {
namespace {

// TGLOXDynCar.Init / UpdateJoints (0x4deb58 / 0x4e06cc), in simulation units.
constexpr float wheelMass = CarParams::wheelMass, totalMass = CarParams::totalMass;
constexpr float runTorque = 50, idleTorque = 10, turnGain = 5;
constexpr float erp = 0.5f, cfm = 0.03f, originalStep = 0.05f;
constexpr JPH::ObjectLayer carLayer = 1;

JPH::Vec3 to_jolt(glm::vec3 v) { return {v.x, v.y, v.z}; }
glm::vec3 from_jolt(JPH::Vec3 v) { return {v.GetX(), v.GetY(), v.GetZ()}; }
JPH::Quat heading(glm::vec3 f) { return JPH::Quat::sRotation(JPH::Vec3::sAxisY(), std::atan2(f.x, f.z)); }
float wheel_inertia(float radius) { return 0.4f * wheelMass * radius * radius; }

JPH::BodyCreationSettings chassis(const CarParams& p, glm::vec3 pos, glm::vec3 fwd) {
    if (!(p.width > 0 && p.height > 0 && p.length > 0 && p.radius > 0 &&
          p.tuning.springScale > 0 && p.tuning.torqueScale > 0))
        throw std::invalid_argument("Invalid Jolt vehicle geometry or tuning");
    // Jolt's suspended wheels have no body mass. Fold the four original spheres into
    // the box about their common COM, leaving spin about X to the wheel controller.
    const auto centers = p.centers();
    const auto com = to_jolt(p.center_of_mass());
    const JPH::Vec3 size(p.width, p.height, p.length);
    auto* shape = new JPH::OffsetCenterOfMassShape(new JPH::BoxShape(0.5f * size), com);
    JPH::BodyCreationSettings b(shape, to_jolt(pos), heading(fwd), JPH::EMotionType::Dynamic, carLayer);
    b.mOverrideMassProperties = JPH::EOverrideMassProperties::MassAndInertiaProvided;
    auto& mass = b.mMassPropertiesOverride;
    mass.SetMassAndInertiaOfSolidBox(size, 1);
    mass.ScaleToMass(CarParams::chassisMass);
    mass.Translate(-com);
    const float spin = wheel_inertia(p.radius);
    for (auto c : centers) {
        JPH::MassProperties wheel;
        wheel.mMass = wheelMass;
        wheel.mInertia = JPH::Mat44::sScale(JPH::Vec3(0, spin, spin));
        wheel.Translate(to_jolt(c) - com);
        mass.mInertia += wheel.mInertia;
    }
    mass.mInertia(3, 3) = 1;
    mass.mMass = totalMass;
    b.mMotionQuality = JPH::EMotionQuality::LinearCast;
    b.mEnhancedInternalEdgeRemoval = true;
    b.mLinearDamping = 0; // The game's target already includes coasting decay.
    b.mFriction = 1;
    return b;
}

JPH::Ref<JPH::VehicleConstraint> suspension(JPH::Body& body, const CarParams& p) {
    JPH::VehicleConstraintSettings settings;
    const float stiffness = erp / (originalStep * cfm) * p.tuning.springScale;
    const float damping = (1 - erp) / cfm * p.tuning.dampingScale;
    const auto centers = p.centers();
    const int driven = p.frontTraction ? 2 : 4;
    const float inertia = wheel_inertia(p.radius);
    const float torque = runTorque * p.tuning.torqueScale;
    settings.mWheels.reserve(4);
    for (int i = 0; i < 4; ++i) {
        auto* wheel = new JPH::WheelSettingsWV;
        settings.mWheels.push_back(wheel);
        wheel->mRadius = p.radius;
        wheel->mWidth = 2 * p.radius; // Original collision geometry is spherical.
        wheel->mInertia = inertia;
        wheel->mMaxSteerAngle = i < 2 ? std::min(p.tuning.steeringScale, 0.5f * JPH::JPH_PI) : 0;
        wheel->mMaxBrakeTorque = i < driven ? torque : 0;
        wheel->mMaxHandBrakeTorque = i < driven ? idleTorque : 0;

        // Derived travel: full droop at the HG anchor, with preload carrying the
        // unsprung weight now counted in the chassis. Original gravity is 10.
        wheel->mPosition = to_jolt(centers[i]) + JPH::Vec3::sAxisY() * p.radius;
        wheel->mSuspensionMaxLength = p.radius;
        wheel->mSuspensionMinLength = 0.3f * p.radius;
        wheel->mSuspensionPreloadLength = wheelMass * 10 / stiffness;
        wheel->mSuspensionSpring = {JPH::ESpringMode::StiffnessAndDamping, stiffness, damping};

        // Derived tire model: ODE without Approx1 caps tangential force, whereas
        // Jolt mixes coefficients geometrically. Convert 30 at nominal wheel load.
        const float grip = p.tuning.gripScale;
        const float mu = 30 / (totalMass * 10 / 4) * grip;
        wheel->mAngularDamping = 0.02f;
        wheel->mLongitudinalFriction.Clear();
        wheel->mLongitudinalFriction.AddPoint(0, mu * mu);
        wheel->mLongitudinalFriction.AddPoint(1, grip * grip);
        wheel->mLateralFriction.Clear();
        wheel->mLateralFriction.AddPoint(0, grip * grip);
        wheel->mLateralFriction.AddPoint(30, 0.64f * grip * grip);
    }
    settings.mAntiRollBars.resize(2);
    for (int axle = 0; axle < 2; ++axle) {
        auto& bar = settings.mAntiRollBars[axle];
        bar.mLeftWheel = axle * 2;
        bar.mRightWheel = axle * 2 + 1;
        bar.mStiffness = 0.25f * stiffness; // Derived roll coupling, not an original joint.
    }

    // The exe has wheel velocity motors, not a combustion gearbox. Use direct
    // forward/reverse drive, a flat FMax envelope and report shaft RPM, not sound bands.
    auto* drive = new JPH::WheeledVehicleControllerSettings;
    settings.mController = drive;
    drive->mEngine.mMaxTorque = driven * torque;
    drive->mEngine.mMinRPM = 0;
    drive->mEngine.mMaxRPM = 35 * JPH::VehicleEngine::cAngularVelocityToRPM;
    drive->mEngine.mNormalizedTorque.Clear();
    drive->mEngine.mNormalizedTorque.AddPoint(0, 1);
    drive->mEngine.mInertia = inertia; // Derived: one wheel-equivalent rotor.
    drive->mEngine.mAngularDamping = 0.02f;
    drive->mTransmission.mMode = JPH::ETransmissionMode::Manual;
    drive->mTransmission.mGearRatios = {1};
    drive->mTransmission.mReverseGearRatios = {-1};
    drive->mTransmission.mClutchStrength = inertia / 0.001f;
    drive->mDifferentials.resize(driven / 2);
    for (int axle = 0; axle < driven / 2; ++axle) {
        auto& diff = drive->mDifferentials[axle];
        diff.mLeftWheel = axle * 2;
        diff.mRightWheel = axle * 2 + 1;
        diff.mDifferentialRatio = 1;
        diff.mEngineTorqueRatio = 2.0f / driven;
    }
    JPH::Ref<JPH::VehicleConstraint> result = new JPH::VehicleConstraint(body, settings);
    result->SetVehicleCollisionTester(new JPH::VehicleCollisionTesterCastSphere(carLayer, p.radius));
    result->SetNumStepsBetweenCollisionTestInactive(8);
    return result;
}

class JoltCar final : public Vehicle {
public:
    JoltCar(JPH::PhysicsSystem& world, const CarParams& p, glm::vec3 pos, glm::vec3 fwd, float step)
        : Vehicle(p), world_(world), steerResponse_(1 - std::pow(1 - turnGain * originalStep, step / originalStep)) {
        auto b = chassis(p, pos, fwd);
        b.mUserData = reinterpret_cast<std::uintptr_t>(static_cast<Vehicle*>(this));
        body_ = world_.GetBodyInterface().CreateBody(b);
        if (!body_) throw std::runtime_error("Cannot allocate Jolt vehicle body");
        reset_constraint();
        set_enabled(true);
    }

    ~JoltCar() override {
        set_enabled(false);
        constraint_ = nullptr;
        world_.GetBodyInterface().DestroyBody(body_->GetID());
    }

    void set_enabled(bool on) override {
        if (on == body_->IsInBroadPhase()) return;
        if (on) {
            world_.GetBodyInterface().AddBody(body_->GetID(), JPH::EActivation::Activate);
            world_.AddConstraint(constraint_);
            world_.AddStepListener(constraint_);
        } else {
            world_.RemoveStepListener(constraint_);
            world_.RemoveConstraint(constraint_);
            world_.GetBodyInterface().RemoveBody(body_->GetID());
        }
    }

    void place(glm::vec3 pos, glm::vec3 fwd) override {
        const bool enabled = body_->IsInBroadPhase();
        set_enabled(false);
        world_.GetBodyInterface().SetPositionRotationAndVelocity(body_->GetID(), to_jolt(pos), heading(fwd),
                                                                 JPH::Vec3::sZero(), JPH::Vec3::sZero());
        steer = speed = target_ = 0;
        brake = handbrake = motorRunning = false;
        brakeLimit_ = brakeAmount = 1;
        reset_constraint(); // Discard old surface IDs, spring impulses, wheel angles and clutch state.
        set_enabled(enabled);
    }

    void update_joints() override {
        if (!body_->IsInBroadPhase()) return;
        auto& drive = controller();
        const float right = drive.GetRightInput();
        drive.SetRightInput(right + (std::clamp(steer, -1.0f, 1.0f) - right) * steerResponse_);
        target_ = motorRunning && !handbrake ? -speed : 0;
        brakeLimit_ = brake ? std::clamp(brakeAmount, 0.0f, 1.0f) : 1;
        drive.SetHandBrakeInput(handbrake || !motorRunning ? 1 : 0);
        if (!body_->IsActive() && (target_ != 0 || std::abs(drive.GetRightInput() - right) > 1e-5f))
            world_.GetBodyInterface().ActivateBody(body_->GetID());
    }

    glm::vec3 position() const override { return from_jolt(body_->GetPosition()); }
    glm::vec3 velocity() const override { return from_jolt(body_->GetPointVelocity(body_->GetPosition())); }
    glm::quat rotation() const override {
        const auto q = body_->GetRotation();
        return {q.GetW(), q.GetX(), q.GetY(), q.GetZ()};
    }
    glm::mat4 wheel_transform(int i) const override {
        const auto m = constraint_->GetWheelWorldTransform(i, -JPH::Vec3::sAxisX(), JPH::Vec3::sAxisY());
        return {glm::vec4(from_jolt(m.GetAxisX()), 0), glm::vec4(from_jolt(m.GetAxisY()), 0),
                glm::vec4(from_jolt(m.GetAxisZ()), 0), glm::vec4(from_jolt(m.GetTranslation()), 1)};
    }
    glm::vec2 wheel_angles(int i) const override {
        const auto* wheel = constraint_->GetWheel(i);
        return {wheel->GetSteerAngle(), wheel->GetRotationAngle()};
    }
    Drivetrain drivetrain() const override {
        Drivetrain state;
        const auto& drive = controller();
        state.gear = drive.GetTransmission().GetCurrentGear();
        state.rpm = drive.GetEngine().GetCurrentRPM();
        state.torque = drive.GetEngine().GetTorque(drive.GetForwardInput());
        for (int i = 0; i < 4; ++i) {
            const auto* wheel = static_cast<const JPH::WheelWV*>(constraint_->GetWheel(i));
            if (!body_->IsInBroadPhase() || !wheel->HasContact()) continue;
            auto& w = state.wheels[i];
            w.contact = true;
            w.point = from_jolt(wheel->GetContactPosition());
            w.normal = from_jolt(wheel->GetContactNormal());
            w.compression = wheel->GetSettings()->mSuspensionMaxLength - wheel->GetSuspensionLength();
            w.longitudinalSlip = wheel->mLongitudinalSlip;
            w.lateralSlip = wheel->mLateralSlip;
        }
        return state;
    }

private:
    JPH::WheeledVehicleController& controller() const {
        return *static_cast<JPH::WheeledVehicleController*>(constraint_->GetController());
    }
    void reset_constraint() {
        constraint_ = suspension(*body_, p_);
        controller().SetHandBrakeInput(1);
        constraint_->SetPreStepCallback([this](JPH::VehicleConstraint&, const JPH::PhysicsStepListenerContext& ctx) {
            // Close the velocity loop at the actual solver rate. The same signed
            // error drives acceleration, coasting and braking in either direction.
            auto& drive = controller();
            const int gear = target_ > 0 ? 1 : target_ < 0 ? -1 : 0;
            drive.GetTransmission().Set(gear, gear ? 1 : 0);
            if (!gear) {
                drive.GetEngine().SetCurrentRPM(0);
                drive.SetForwardInput(0);
                drive.SetBrakeInput(drive.GetHandBrakeInput() ? 0 : brakeLimit_);
                return;
            }
            const float omega = drive.GetWheelSpeedAtClutch() / JPH::VehicleEngine::cAngularVelocityToRPM;
            float error = std::abs(target_) - omega;
            // Reflect the chassis load at the axles only while the tires can
            // transmit it. In the air only the wheel inertia needs acceleration.
            const int driven = p_.frontTraction ? 2 : 4;
            float normalImpulse = 0;
            for (int i = 0; i < driven; ++i) {
                const auto* wheel = constraint_->GetWheel(i);
                if (wheel->HasContact()) normalImpulse += wheel->GetSuspensionLambda();
            }
            // A slipping wheel can slow below the velocity command during braking.
            // Don't reapply throttle while the chassis still exceeds that command.
            if (normalImpulse > 0) {
                const float rolling = gear * glm::dot(velocity(), forward()) / p_.radius;
                if (rolling > std::abs(target_)) error = std::min(error, std::abs(target_) - rolling);
            }
            const float gripImpulse = normalImpulse * p_.tuning.gripScale;
            const float load = std::clamp(totalMass * p_.radius * error, -gripImpulse, gripImpulse);
            const float impulse = error * driven * wheel_inertia(p_.radius) + load * p_.radius;
            const float demand = impulse / (ctx.mDeltaTime * drive.GetEngine().mMaxTorque);
            drive.SetForwardInput(std::clamp(demand, 0.0f, 1.0f));
            drive.SetBrakeInput(std::clamp(-demand, 0.0f, brakeLimit_));
        });
    }

    JPH::PhysicsSystem& world_;
    JPH::Body* body_;
    JPH::Ref<JPH::VehicleConstraint> constraint_;
    const float steerResponse_;
    float target_ = 0, brakeLimit_ = 1;
};

}  // namespace

std::unique_ptr<Vehicle> make_jolt_car(JPH::PhysicsSystem& world, const CarParams& params, glm::vec3 pos,
                                       glm::vec3 forward, float step) {
    return std::make_unique<JoltCar>(world, params, pos, forward, step);
}
}  // namespace tto
