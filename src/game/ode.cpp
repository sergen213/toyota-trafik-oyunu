#include "game/vehicle.hpp"
#include <ode/ode.h>

#include <algorithm>
#include <cmath>
#include <memory>
#include <glm/gtc/matrix_transform.hpp>

namespace tto {
namespace {

struct OdeInit {
    OdeInit() { dInitODE2(0); }
    ~OdeInit() { dCloseODE(); }
};
void ensure_ode() { static OdeInit once; }

glm::mat3 basis_from_forward(glm::vec3 fwd) {
    fwd = glm::normalize(glm::vec3(fwd.x, 0, fwd.z));
    const glm::vec3 up(0, 1, 0);
    const glm::vec3 left = glm::normalize(glm::cross(up, fwd));  // car-local +X (GLScene: Up x Dir)
    return glm::mat3(left, up, fwd);
}

void set_rot(dBodyID b, const glm::mat3& m) {
    dMatrix3 R;
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) R[r * 4 + c] = m[c][r];
        R[r * 4 + 3] = 0;
    }
    dBodySetRotation(b, R);
}

// oxGLODE.dll 0x1001b900: both rear stops are zero. Correct only excess
// steering about axis 1; resetting the axes also discards the spin reference.
void correct_hinge2(dJointID j, dBodyID wheel) {
    const dReal excess = dJointGetHinge2Angle1(j);
    if (excess == 0) return;
    dVector3 axis;
    dJointGetHinge2Axis1(j, axis);
    dMatrix3 delta, corrected;
    dRFromAxisAndAngle(delta, axis[0], axis[1], axis[2], excess);
    dMultiply0_333(corrected, delta, dBodyGetRotation(wheel));
    dBodySetRotation(wheel, corrected);
}

class OdeWorld final : public Physics {
public:
    OdeWorld();
    ~OdeWorld() override;
    dWorldID world() const { return world_; }
    dSpaceID space() const { return space_; }
    StaticId add_static_box(glm::vec3, glm::vec3, glm::vec3) override;
    void remove_static(StaticId) override;
    void add_static_trimesh(std::vector<glm::vec3>, std::vector<int>) override;
    std::unique_ptr<Vehicle> create_car(const CarParams&, glm::vec3, glm::vec3) override;
    void advance(double, const std::function<void()>&) override;
    PhysicsStats stats() const override;
private:
    static void near_cb(void*, dGeomID, dGeomID);
    dWorldID world_;
    dSpaceID space_;
    dJointGroupID contacts_;
    double acc_ = 0;
    struct Tri {
        dTriMeshDataID data;
        std::vector<float> v;
        std::vector<dTriIndex> i;
    };
    std::vector<std::unique_ptr<Tri>> tris_;
};

class OdeCar final : public Vehicle {
public:
    static constexpr float kRunForce = 50, kAltForce = 10, kFMax = 100,
                           kFrontLimit = 2, kTurnGain = 5, kBackUp = 0.25f, kSuspErp = 0.5f, kSuspCfm = 0.03f,
                           kFrontLoHi = 3;
    OdeCar(OdeWorld&, const CarParams&, glm::vec3, glm::vec3);
    ~OdeCar() override;
    void place(glm::vec3, glm::vec3) override;
    void update_joints() override;
    glm::vec3 position() const override;
    glm::quat rotation() const override;
    glm::vec3 velocity() const override;
    glm::mat4 wheel_transform(int) const override;
    glm::vec2 wheel_angles(int) const override;
    void set_enabled(bool) override;
    Drivetrain drivetrain() const override;
private:
    dBodyID chassis_;
    std::array<dBodyID, 4> wheels_{};
    std::array<dJointID, 4> joints_{};
    std::vector<dGeomID> geoms_;
    std::array<glm::vec3, 4> wheelLocal_;
};

std::unique_ptr<Vehicle> OdeWorld::create_car(const CarParams& p, glm::vec3 pos, glm::vec3 fwd) {
    return std::make_unique<OdeCar>(*this, p, pos, fwd);
}

PhysicsStats OdeWorld::stats() const {
    PhysicsStats result;
    for (int i = 0; i < dSpaceGetNumGeoms(space_); ++i)
        if (auto b = dGeomGetBody(dSpaceGetGeom(space_, i)))
            ++(dBodyIsEnabled(b) ? result.active : result.sleeping);
    return result;
}

OdeWorld::OdeWorld() {
    ensure_ode();
    dRandSetSeed(0); // QuickStep shuffles constraints using ODE's process-global RNG.
    world_ = dWorldCreate();
    space_ = dHashSpaceCreate(nullptr);
    contacts_ = dJointGroupCreate(0);
    dWorldSetGravity(world_, 0, -10, 0);
    dWorldSetCFM(world_, 1e-5);
    dWorldSetQuickStepNumIterations(world_, 20);
}

OdeWorld::~OdeWorld() {
    dJointGroupDestroy(contacts_);
    dSpaceDestroy(space_);  // destroys contained geoms
    dWorldDestroy(world_);
    for (auto& t : tris_) dGeomTriMeshDataDestroy(t->data);
}

StaticId OdeWorld::add_static_box(glm::vec3 c, glm::vec3 s, glm::vec3 facing) {
    dGeomID g = dCreateBox(space_, std::max(s.x, 0.01f), std::max(s.y, 0.01f), std::max(s.z, 0.01f));
    dGeomSetPosition(g, c.x, c.y, c.z);
    const glm::mat3 m = basis_from_forward(glm::length(facing) > 0 ? facing : glm::vec3(0, 0, 1));
    dMatrix3 R;
    for (int r = 0; r < 3; ++r) {
        for (int k = 0; k < 3; ++k) R[r * 4 + k] = m[k][r];
        R[r * 4 + 3] = 0;
    }
    dGeomSetRotation(g, R);
    return reinterpret_cast<StaticId>(g);
}

void OdeWorld::remove_static(StaticId id) {
    if (id) dGeomDestroy(reinterpret_cast<dGeomID>(id));
}

void OdeWorld::add_static_trimesh(std::vector<glm::vec3> verts, std::vector<int> indices) {
    auto t = std::make_unique<Tri>();
    for (const auto& v : verts) t->v.insert(t->v.end(), {v.x, v.y, v.z});
    for (int i : indices) t->i.push_back(static_cast<dTriIndex>(i));
    t->data = dGeomTriMeshDataCreate();
    dGeomTriMeshDataBuildSingle(t->data, t->v.data(), 3 * sizeof(float), static_cast<int>(verts.size()), t->i.data(),
                                static_cast<int>(t->i.size()), 3 * sizeof(dTriIndex));
    dCreateTriMesh(space_, t->data, nullptr, nullptr, nullptr);
    tris_.push_back(std::move(t));
}

void OdeWorld::near_cb(void* data, dGeomID a, dGeomID b) {
    auto* self = static_cast<OdeWorld*>(data);
    dBodyID ba = dGeomGetBody(a), bb = dGeomGetBody(b);
    if (!ba && !bb) return;
    if (ba && bb && dAreConnectedExcluding(ba, bb, dJointTypeContact)) return;
    if (ba && bb && !dBodyIsEnabled(ba) && !dBodyIsEnabled(bb)) return;
    constexpr int kMax = 12;  // ContactNum
    dContact c[kMax];
    const int n = dCollide(a, b, kMax, &c[0].geom, sizeof(dContact));
    if (!n) return;
    // All dynamic bodies in the reference backend are car parts.
    for (int i = 0; i < n; ++i) {
        c[i].surface.mode = dContactSoftERP;
        c[i].surface.mu = 30;
        c[i].surface.soft_erp = 0.5;
        dJointID j = dJointCreateContact(self->world_, self->contacts_, &c[i]);
        dJointAttach(j, ba, bb);
    }
    if (ba && bb && self->onDynamicContact) {
        const dReal* va = dBodyGetLinearVel(ba);
        const dReal* vb = dBodyGetLinearVel(bb);
        const float dv = static_cast<float>(std::sqrt((va[0] - vb[0]) * (va[0] - vb[0]) + (va[1] - vb[1]) * (va[1] - vb[1]) +
                                                      (va[2] - vb[2]) * (va[2] - vb[2])));
        self->onDynamicContact(static_cast<Vehicle*>(dBodyGetData(ba)), static_cast<Vehicle*>(dBodyGetData(bb)), dv);
    }
}

void OdeWorld::advance(double realDt, const std::function<void()>& updateMotors) {
    constexpr double kStep = 0.05, kMultiply = 7.0, kAccStep = 0.1, kMaxDt = 0.04;
    if (paused_) return;  // StepTime is 0 while paused (0x52fb47)
    acc_ += std::min(realDt, kMaxDt) * kMultiply;
    while (acc_ >= kAccStep) {
        acc_ -= kAccStep;
        dSpaceCollide(space_, this, &OdeWorld::near_cb);
        dWorldQuickStep(world_, kStep);
        dJointGroupEmpty(contacts_);
        if (updateMotors) updateMotors();  // 0x4d5eb0, after QuickStep
    }
}

// ---------------------------------------------------------------- OdeCar

OdeCar::OdeCar(OdeWorld& ph, const CarParams& p, glm::vec3 pos, glm::vec3 fwd) : Vehicle(p), wheelLocal_(p.centers()) {
    const float W = p.width, H = p.height, L = p.length, R = p.radius;
    dMass m;
    chassis_ = dBodyCreate(ph.world());
    dMassSetBox(&m, 1, W, H, L);
    dMassAdjust(&m, CarParams::chassisMass);  // dSetPoids
    dBodySetMass(chassis_, &m);
    dGeomID cg = dCreateBox(ph.space(), W, H, L);
    dGeomSetBody(cg, chassis_);
    geoms_.push_back(cg);
    for (int i = 0; i < 4; ++i) {
        wheels_[static_cast<std::size_t>(i)] = dBodyCreate(ph.world());
        dMassSetSphere(&m, 1, R);
        dMassAdjust(&m, CarParams::wheelMass);
        dBodySetMass(wheels_[static_cast<std::size_t>(i)], &m);
        dGeomID g = dCreateSphere(ph.space(), R);
        dGeomSetBody(g, wheels_[static_cast<std::size_t>(i)]);
        geoms_.push_back(g);
    }
    for (auto g : geoms_) dBodySetData(dGeomGetBody(g), static_cast<Vehicle*>(this));
    for (int i = 0; i < 4; ++i) {
        dJointID j = dJointCreateHinge2(ph.world(), nullptr);
        dJointAttach(j, chassis_, wheels_[static_cast<std::size_t>(i)]);
        joints_[static_cast<std::size_t>(i)] = j;
    }
    place(pos, fwd);
}

OdeCar::~OdeCar() {
    for (auto j : joints_) dJointDestroy(j);
    for (auto g : geoms_) dGeomDestroy(g);
    for (auto w : wheels_) dBodyDestroy(w);
    dBodyDestroy(chassis_);
}

void OdeCar::place(glm::vec3 pos, glm::vec3 fwd) {
    const glm::mat3 B = basis_from_forward(fwd);
    auto reset = [&](dBodyID b, glm::vec3 p) {
        dBodySetPosition(b, p.x, p.y, p.z);
        set_rot(b, B);
        dBodySetLinearVel(b, 0, 0, 0);
        dBodySetAngularVel(b, 0, 0, 0);
    };
    reset(chassis_, pos);
    for (int i = 0; i < 4; ++i) reset(wheels_[static_cast<std::size_t>(i)], pos + B * wheelLocal_[static_cast<std::size_t>(i)]);
    const glm::vec3 up = B[1], right = -B[0];
    for (int i = 0; i < 4; ++i) {
        dJointID j = joints_[static_cast<std::size_t>(i)];
        const glm::vec3 a = pos + B * wheelLocal_[static_cast<std::size_t>(i)];
        dJointSetHinge2Anchor(j, a.x, a.y, a.z);
        // Axis signs chosen so that, as in the original, positive Steer turns right and
        // negative wheel velocity drives forward (0x4e451c); checked by tests/test_vehicle.cpp.
        const dReal a1[3] = {up.x, up.y, up.z}, a2[3] = {-right.x, -right.y, -right.z};
        dJointSetHinge2Axes(j, a1, a2);
        dJointSetHinge2Param(j, dParamFMax, kFMax);
        dJointSetHinge2Param(j, dParamSuspensionERP, kSuspErp);
        dJointSetHinge2Param(j, dParamSuspensionCFM, kSuspCfm);
        const float lim = i < 2 ? kFrontLoHi : 0;
        dJointSetHinge2Param(j, dParamLoStop, -lim);
        dJointSetHinge2Param(j, dParamHiStop, lim);
    }
    steer = 0;
    speed = 0;
}

void OdeCar::update_joints() {
    // oxGLODE only narrows LoStop of J0 and HiStop of J1 (quirk kept).
    dJointSetHinge2Param(joints_[0], dParamLoStop, -kFrontLimit);
    dJointSetHinge2Param(joints_[1], dParamHiStop, kFrontLimit);
    for (int i = 0; i < 2; ++i) {
        dJointID j = joints_[static_cast<std::size_t>(i)];
        dJointSetHinge2Param(j, dParamVel, (steer - dJointGetHinge2Angle1(j)) * kTurnGain);
        dJointSetHinge2Param(j, dParamFudgeFactor, kBackUp);
    }
    const int first = 0, last = p_.frontTraction ? 2 : 4;
    for (int i = first; i < last; ++i) {
        dJointID j = joints_[static_cast<std::size_t>(i)];
        dJointSetHinge2Param(j, dParamVel2, motorRunning ? speed : 0.0f);
        dJointSetHinge2Param(j, dParamFMax2, motorRunning ? kRunForce : kAltForce);
    }
    if (motorRunning) {
        correct_hinge2(joints_[2], wheels_[2]);
        correct_hinge2(joints_[3], wheels_[3]);
    }
}

glm::vec3 OdeCar::position() const {
    const dReal* p = dBodyGetPosition(chassis_);
    return {p[0], p[1], p[2]};
}

glm::vec3 OdeCar::velocity() const {
    const dReal* v = dBodyGetLinearVel(chassis_);
    return {v[0], v[1], v[2]};
}

glm::quat OdeCar::rotation() const {
    const dReal* q = dBodyGetQuaternion(chassis_);
    return glm::quat(static_cast<float>(q[0]), static_cast<float>(q[1]), static_cast<float>(q[2]), static_cast<float>(q[3]));
}

glm::mat4 OdeCar::wheel_transform(int i) const {
    dBodyID w = wheels_[static_cast<std::size_t>(i)];
    const dReal* q = dBodyGetQuaternion(w);
    const dReal* p = dBodyGetPosition(w);
    glm::mat4 m = glm::mat4_cast(glm::quat(static_cast<float>(q[0]), static_cast<float>(q[1]), static_cast<float>(q[2]), static_cast<float>(q[3])));
    m[3] = glm::vec4(static_cast<float>(p[0]), static_cast<float>(p[1]), static_cast<float>(p[2]), 1);
    return m;
}

glm::vec2 OdeCar::wheel_angles(int i) const {
    // Wheel attitude relative to the chassis: ODE's Angle1 runs opposite to the wheel body's yaw about +Y (steering
    // left reads negative), Angle2 matches its spin about +X.
    dJointID j = joints_[static_cast<std::size_t>(i)];
    return {-static_cast<float>(dJointGetHinge2Angle1(j)), static_cast<float>(dJointGetHinge2Angle2(j))};
}

void OdeCar::set_enabled(bool on) {
    for (dBodyID b : {chassis_, wheels_[0], wheels_[1], wheels_[2], wheels_[3]}) on ? dBodyEnable(b) : dBodyDisable(b);
}

Drivetrain OdeCar::drivetrain() const {
    Drivetrain state; // oxGLODE has no engine RPM or transmission.
    const auto up = rotation() * glm::vec3(0, 1, 0);
    for (int i = 0; i < 4; ++i)
        state.wheels[i].compression = glm::dot(glm::vec3(wheel_transform(i)[3]) - position(), up) - wheelLocal_[i].y;
    return state;
}

}  // namespace

std::unique_ptr<Physics> make_ode() { return std::make_unique<OdeWorld>(); }
}  // namespace tto
