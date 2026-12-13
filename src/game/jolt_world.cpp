#include "game/jolt_world.hpp"
#include "data/mapdata.hpp"

#include <Jolt/Jolt.h>
#include <Jolt/RegisterTypes.h>
#include <Jolt/Core/Factory.h>
#include <Jolt/Core/JobSystemThreadPool.h>
#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Physics/PhysicsSystem.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Collision/BroadPhase/BroadPhaseLayerInterfaceTable.h>
#include <Jolt/Physics/Collision/BroadPhase/ObjectVsBroadPhaseLayerFilterTable.h>
#include <Jolt/Physics/Collision/CastResult.h>
#include <Jolt/Physics/Collision/CollisionCollectorImpl.h>
#include <Jolt/Physics/Collision/ObjectLayerPairFilterTable.h>
#include <Jolt/Physics/Collision/PhysicsMaterialSimple.h>
#include <Jolt/Physics/Collision/RayCast.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/MeshShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/Physics/Collision/Shape/StaticCompoundShape.h>
#include <Jolt/Physics/Collision/ShapeCast.h>

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <utility>

namespace tto {
namespace {
using namespace JPH;

void trace(const char* format, ...) {
    va_list args;
    va_start(args, format);
    std::vfprintf(stderr, format, args);
    va_end(args);
    std::fputc('\n', stderr);
}

struct Runtime {
    Runtime() {
        RegisterDefaultAllocator();
        Trace = trace;
        Factory::sInstance = new Factory;
        RegisterTypes();
    }
    ~Runtime() {
        UnregisterTypes();
        delete Factory::sInstance;
        Factory::sInstance = nullptr;
    }
};

constexpr ObjectLayer terrain = 0, vehicle = 1, trigger = 2;
constexpr BroadPhaseLayer fixed(0), moving(1);
struct Layers {
    BroadPhaseLayerInterfaceTable broad{3, 2};
    ObjectLayerPairFilterTable pairs{3};
    Layers() {
        broad.MapObjectToBroadPhaseLayer(terrain, fixed);
        broad.MapObjectToBroadPhaseLayer(vehicle, moving);
        broad.MapObjectToBroadPhaseLayer(trigger, moving);
        pairs.EnableCollision(vehicle, terrain);
        pairs.EnableCollision(vehicle, vehicle);
        pairs.EnableCollision(vehicle, trigger);
    }
};

Vec3 vector3(glm::vec3 v) {
    if (!std::isfinite(v.x) || !std::isfinite(v.y) || !std::isfinite(v.z))
        throw std::invalid_argument("Non-finite physics vector");
    return {v.x, v.y, v.z};
}

// Preserve Jolt's generation bits when a railway barrier's slot is recycled. Zero means no barrier.
StaticId handle(BodyID id) { return StaticId(id.GetIndexAndSequenceNumber()) + 1; }
BodyID body_id(StaticId id) { return BodyID(static_cast<uint32>(id - 1)); }

using Pair = std::pair<BodyID, BodyID>;
struct Impact {
    Pair bodies;
    float speed;
};

// Jolt calls these on worker threads with all bodies locked. Never call gameplay here.
struct Contacts final : ContactListener {
    std::mutex mutex;
    std::vector<Impact> impacts;
    std::vector<Pair> crossings;

    void record(const Body& a, const Body& b) {
        if (a.IsStatic() || b.IsStatic()) return;
        std::lock_guard lock(mutex);
        if (a.IsSensor() || b.IsSensor()) {
            const Pair pair = a.IsSensor() ? Pair{a.GetID(), b.GetID()} : Pair{b.GetID(), a.GetID()};
            if (std::find(crossings.begin(), crossings.end(), pair) == crossings.end()) crossings.push_back(pair);
            return;
        }
        const Pair pair{a.GetID(), b.GetID()}; // Jolt orders contacts by body ID
        const float speed = (a.GetLinearVelocity() - b.GetLinearVelocity()).Length();
        for (auto& impact : impacts) {
            if (impact.bodies != pair) continue;
            impact.speed = std::max(impact.speed, speed);
            return;
        }
        impacts.push_back({pair, speed});
    }
    void OnContactAdded(const Body& a, const Body& b, const ContactManifold&, ContactSettings&) override { record(a, b); }
    void OnContactPersisted(const Body& a, const Body& b, const ContactManifold&, ContactSettings&) override { record(a, b); }
};

class World final : public JoltWorld {
    const int hz_;
    const float step_;
    double ticks_ = 0;
    bool started_ = false;
    Layers layers_;
    ObjectVsBroadPhaseLayerFilterTable broadFilter_{layers_.broad, 2, layers_.pairs, 3};
    TempAllocatorImplWithMallocFallback temp_{4 * 1024 * 1024};
    JobSystemThreadPool jobs_{cMaxPhysicsJobs, cMaxPhysicsBarriers,
                              std::clamp(static_cast<int>(std::thread::hardware_concurrency()) - 1, 1, 3)};
    RefConst<PhysicsMaterial> road_ = new PhysicsMaterialSimple("Road", Color::sGrey);
    Contacts contacts_;
    PhysicsSystem system_;

    void wake_near(BodyID id) {
        // Wheel casts extend below the chassis AABB. A sleeping car must notice support changes.
        AABox bounds = system_.GetBodyInterface().GetTransformedShape(id).GetWorldSpaceBounds();
        bounds.ExpandBy(Vec3::sReplicate(1.0f));
        system_.GetBodyInterface().ActivateBodiesInAABox(bounds, SpecifiedBroadPhaseLayerFilter(moving),
                                                        SpecifiedObjectLayerFilter(vehicle));
    }

    StaticId add(BodyCreationSettings& body) {
        // Unit road grip leaves the Jolt tire curves in control of longitudinal and lateral traction.
        body.mFriction = 1.0f;
        body.mRestitution = 0;
        const auto id = system_.GetBodyInterface().CreateAndAddBody(body, body.mIsSensor ? EActivation::Activate
                                                                                       : EActivation::DontActivate);
        if (id.IsInvalid()) throw std::runtime_error("Jolt world body limit exceeded");
        if (started_ && !body.mIsSensor) wake_near(id);
        return handle(id);
    }

    StaticId box(glm::vec3 center, glm::vec3 size, glm::vec3 facing, bool sensor,
                 StaticCompoundShapeSettings* compound = nullptr) {
        // Extrude the five zero-height road planes downwards; keep thin authored walls at their real width.
        if (!sensor && size.y == 0) {
            size.y = 0.01f;
            center.y -= size.y * 0.5f;
        }
        if (!(size.x > 0 && size.y > 0 && size.z > 0)) throw std::invalid_argument("Invalid Jolt box size");
        const auto position = vector3(center);
        const auto direction = vector3(facing);
        const auto rotation = Quat::sRotation(Vec3::sAxisY(), std::atan2(direction.GetX(), direction.GetZ()));
        const auto half = vector3(size) * 0.5f;
        auto* shape = new BoxShape(half, 0, road_);
        if (compound) {
            compound->AddShape(position, rotation, shape);
            return 0;
        }
        BodyCreationSettings body(shape, position, rotation, sensor ? EMotionType::Kinematic : EMotionType::Static,
                                  sensor ? trigger : terrain);
        body.mIsSensor = sensor;
        body.mAllowSleeping = !sensor; // active kinematic sensors also see sleeping cars
        return add(body);
    }

    const Vehicle* car(BodyID id) const {
        const auto* body = system_.GetBodyLockInterfaceNoLock().TryGetBody(id);
        if (!body || !body->IsInBroadPhase()) return nullptr;
        return reinterpret_cast<const Vehicle*>(body->GetUserData());
    }

public:
    explicit World(int hz) : hz_(hz), step_(3.5f / hz) {
        system_.Init(4096, 0, 4096, 1024, layers_.broad, broadFilter_, layers_.pairs);
        system_.SetGravity(Vec3(0, -10, 0));
        system_.SetContactListener(&contacts_);
        auto settings = system_.GetPhysicsSettings();
        settings.mNumVelocitySteps = 20;
        settings.mStepListenersBatchSize = 4;
        system_.SetPhysicsSettings(settings);
    }

    std::unique_ptr<Vehicle> create_car(const CarParams& p, glm::vec3 pos, glm::vec3 forward) override {
        return make_jolt_car(system_, p, pos, forward, step_);
    }
    void load_boxes(std::span<const MapBox> boxes) override {
        if (boxes.size() < 2) return Physics::load_boxes(boxes);
        StaticCompoundShapeSettings compound;
        for (const auto& b : boxes)
            box({b.center[0], b.center[1], b.center[2]}, {b.size[0], b.size[1], b.size[2]},
                {b.facing[0], b.facing[1], b.facing[2]}, false, &compound);
        const auto result = compound.Create(temp_);
        if (result.HasError()) throw std::runtime_error(result.GetError().c_str());
        BodyCreationSettings body(result.Get(), RVec3::sZero(), Quat::sIdentity(), EMotionType::Static, terrain);
        add(body);
    }
    StaticId add_static_box(glm::vec3 center, glm::vec3 size, glm::vec3 facing) override {
        return box(center, size, facing, false);
    }
    StaticId add_trigger(glm::vec3 center, glm::vec3 size, glm::vec3 facing) override {
        return box(center, size, facing, true);
    }
    void move_trigger(StaticId id, glm::vec3 center) override {
        auto& bodies = system_.GetBodyInterface();
        if (!id || bodies.GetObjectLayer(body_id(id)) != trigger) throw std::invalid_argument("Invalid Jolt trigger");
        bodies.SetPosition(body_id(id), vector3(center), EActivation::Activate);
    }
    bool triggered(StaticId id, const Vehicle& target) const override {
        for (const auto& [sensor, other] : contacts_.crossings)
            if (handle(sensor) == id && car(other) == &target) return true;
        return false;
    }
    void remove_static(StaticId id) override {
        if (!id) return;
        const auto body = body_id(id);
        auto& bodies = system_.GetBodyInterface();
        const auto layer = bodies.GetObjectLayer(body);
        if (layer == terrain) wake_near(body);
        else if (layer == trigger) std::erase_if(contacts_.crossings, [&](auto pair) { return pair.first == body; });
        else return;
        bodies.RemoveBody(body);
        bodies.DestroyBody(body);
    }
    void add_static_trimesh(std::vector<glm::vec3> verts, std::vector<int> indices) override {
        if (indices.empty() || indices.size() % 3 != 0) throw std::invalid_argument("Incomplete collision mesh");
        VertexList vertices;
        vertices.reserve(verts.size());
        for (auto v : verts) vector3(v).StoreFloat3(&vertices.emplace_back());
        IndexedTriangleList faces;
        faces.reserve(indices.size() / 3);
        for (std::size_t i = 0; i < indices.size(); i += 3) {
            for (int k = 0; k < 3; ++k)
                if (static_cast<std::size_t>(indices[i + k]) >= verts.size())
                    throw std::invalid_argument("Collision mesh index out of bounds");
            faces.emplace_back(indices[i], indices[i + 1], indices[i + 2], 0);
        }
        MeshShapeSettings mesh(std::move(vertices), std::move(faces), {road_});
        const auto result = mesh.Create();
        if (result.HasError()) throw std::runtime_error(result.GetError().c_str());
        BodyCreationSettings body(result.Get(), RVec3::sZero(), Quat::sIdentity(), EMotionType::Static, terrain);
        add(body);
    }
    std::optional<float> cast_static(glm::vec3 origin, glm::vec3 delta, float radius) const override {
        if (!std::isfinite(radius) || radius < 0) throw std::invalid_argument("Invalid sweep radius");
        const auto& query = system_.GetNarrowPhaseQuery();
        const SpecifiedBroadPhaseLayerFilter filter(fixed);
        const RVec3 start(vector3(origin));
        const auto direction = vector3(delta);
        if (radius == 0) {
            RayCastResult hit;
            if (query.CastRay(RRayCast(start, direction), hit, filter)) return hit.mFraction;
        } else {
            SphereShape sphere(radius);
            sphere.SetEmbedded();
            const RShapeCast sweep(&sphere, Vec3::sReplicate(1), RMat44::sTranslation(start), direction);
            ClosestHitCollisionCollector<CastShapeCollector> hit;
            query.CastShape(sweep, {}, start, hit, filter);
            if (hit.HadHit()) return hit.mHit.mFraction;
        }
        return std::nullopt;
    }

    void advance(double dt, const std::function<void()>& updateMotors) override {
        if (paused_ || !(dt > 0)) return;
        // 0x4d5cf8: cap a frame at 40 ms, simulate 7 * 0.05 / 0.1 times wall time.
        ticks_ += std::min(dt, 0.04) * hz_;
        const int count = static_cast<int>(ticks_ + 1e-10);
        if (!count) return;
        ticks_ -= count;
        if (!started_) {
            system_.OptimizeBroadPhase();
            started_ = true;
        }
        contacts_.crossings.clear();
        for (int i = 0; i < count && !paused_; ++i) {
            contacts_.impacts.clear();
            // Keep suspension integration below 15 ms even at 60 Hz. Update joins the worker jobs.
            const auto error = system_.Update(step_, 240 / hz_, &temp_, &jobs_);
            if (error != EPhysicsUpdateError::None) throw std::runtime_error("Jolt collision capacity exceeded");
            if (onDynamicContact) {
                std::sort(contacts_.impacts.begin(), contacts_.impacts.end(),
                          [](const Impact& a, const Impact& b) { return a.bodies < b.bodies; });
                for (const auto& impact : contacts_.impacts) {
                    if (!onDynamicContact) break;
                    const auto* a = car(impact.bodies.first);
                    const auto* b = car(impact.bodies.second);
                    if (a && b) onDynamicContact(a, b, impact.speed);
                }
            }
            if (updateMotors) updateMotors();
        }
    }

    PhysicsStats stats() const override {
        // BodyManager totals also include cars removed from the broadphase by the spawner.
        struct Count final : CollideShapeBodyCollector {
            explicit Count(const BodyInterface& bodies) : bodies(bodies) {}
            const BodyInterface& bodies;
            PhysicsStats result;
            void AddHit(const BodyID& id) override {
                if (bodies.IsActive(id)) ++result.active;
                else ++result.sleeping;
            }
        } count(system_.GetBodyInterfaceNoLock());
        system_.GetBroadPhaseQuery().CollideAABox(AABox::sBiggest(), count, SpecifiedBroadPhaseLayerFilter(moving),
                                                  SpecifiedObjectLayerFilter(vehicle));
        return count.result;
    }
};
}  // namespace

std::unique_ptr<Physics> make_jolt(int hz) {
    if (hz != 60 && hz != 120 && hz != 240) throw std::invalid_argument("Jolt rate must be 60, 120 or 240 Hz");
    static Runtime runtime;
    return std::make_unique<World>(hz);
}

}  // namespace tto
