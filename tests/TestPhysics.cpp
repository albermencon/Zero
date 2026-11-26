#include <doctest.h>

#include <Engine/Physics/PhysicsSystemAPI.h>
#include <Engine/Ecs/EcsRegistry.h>
#include <Engine/Ecs/EcsCommandQueue.h>
#include <Engine/Ecs/Scheduler.h>
#include <Engine/Ecs/Systems/PhysicsSyncSystem.h>
#include <Engine/Ecs/Components/TransformComponent.h>
#include <Engine/Ecs/Components/PreviousTransformComponent.h>
#include <Engine/Ecs/Components/RigidBodyComponent.h>
#include <Engine/Ecs/Components/ColliderComponent.h>

#include "JobSystem/BlockingThreadPool.h"

#include <array>
#include <cmath>
#include <vector>

#if defined(JPH_NAMESPACE_BEGIN) || defined(JPH_VERSION_ID) || defined(JPH_DOUBLE_PRECISION)
    #error "Public physics headers leaked Jolt macros!"
#endif

using namespace Zero;

namespace
{
    bool ApproxEq(double a, double b, double eps = 1e-3)
    {
        return std::fabs(a - b) <= eps;
    }

    struct ScopedPoolInit
    {
        explicit ScopedPoolInit(uint32_t threads = 2)
        {
            BlockingThreadPool::Get().Init(threads);
        }
        ~ScopedPoolInit()
        {
            BlockingThreadPool::Get().Shutdown();
        }
    };
}

// ---------------------------------------------------------------------------
// 1. Dynamic body gravity fall & static floor collision + ContactEvents
// ---------------------------------------------------------------------------
TEST_CASE("Physics: Dynamic body falls under gravity and collides with static floor")
{
    ScopedPoolInit poolGuard(2);

    PhysicsWorld world;
    REQUIRE(world.Init(PhysicsWorldConfig::Default()));

    EcsRegistry reg;
    EcsCommandQueue q;
    PhysicsSyncSystem physSync(world);

    std::vector<SystemDescriptor> descs = {
        physSync.TeardownDescriptor(SchedulePhase::PrePhysics),
        physSync.Descriptor(),
        physSync.TeardownDescriptor(SchedulePhase::RenderSync)
    };
    const PhaseSchedule schedule = BuildPhaseSchedule(descs);

    // Static floor at y = -0.5, half-extents (20, 0.5, 20) -> top surface at y = 0.0
    Entity floorEnt = reg.CreateEntity();
    reg.AddComponent(floorEnt, TransformComponent{
        RVec3{ 0.0f, -0.5f, 0.0f }, Quat::Identity(), Vec3{ 1.0f, 1.0f, 1.0f }
    }, q);
    reg.AddComponent(floorEnt, RigidBodyComponent{
        Vec3{ 0.0f, 0.0f, 0.0f }, 0.0f, Vec3{ 0.0f, 0.0f, 0.0f }, InvalidBodyID
    }, q);
    reg.AddComponent(floorEnt, ColliderComponent::Box(
        Vec3{ 20.0f, 0.5f, 20.0f }, MotionType::Static, PhysicsLayer::Static
    ), q);

    // Dynamic box falling from y = 3.0, half-extents (0.5, 0.5, 0.5) -> rests around y = 0.5
    Entity boxEnt = reg.CreateEntity();
    reg.AddComponent(boxEnt, TransformComponent{
        RVec3{ 0.0f, 3.0f, 0.0f }, Quat::Identity(), Vec3{ 1.0f, 1.0f, 1.0f }
    }, q);
    reg.AddComponent(boxEnt, RigidBodyComponent{
        Vec3{ 0.0f, 0.0f, 0.0f }, 1.0f, Vec3{ 0.0f, 0.0f, 0.0f }, InvalidBodyID
    }, q);
    reg.AddComponent(boxEnt, ColliderComponent::Box(
        Vec3{ 0.5f, 0.5f, 0.5f }, MotionType::Dynamic, PhysicsLayer::Dynamic
    ), q);

    reg.FlushCommands(q);

    constexpr float kDt = 1.0f / 60.0f;
    bool sawContactEvent = false;
    for (int step = 0; step < 120; ++step)
    {
        DispatchPhase(schedule, SchedulePhase::FixedStep, reg, q, BlockingThreadPool::Get(), kDt);
        reg.FlushCommands(q);
        for (const auto& ev : world.GetContactEvents())
        {
            if ((ev.entityA == boxEnt && ev.entityB == floorEnt) ||
                (ev.entityA == floorEnt && ev.entityB == boxEnt))
            {
                sawContactEvent = true;
            }
        }
    }

    const TransformComponent* boxTf = reg.Pool<TransformComponent>().Get(Index(boxEnt));
    const RigidBodyComponent* boxRb = reg.Pool<RigidBodyComponent>().Get(Index(boxEnt));
    REQUIRE(boxTf != nullptr);
    REQUIRE(boxRb != nullptr);
    CHECK(boxRb->bodyId.IsValid());
    CHECK(sawContactEvent);
    // Resting height should be near y = 0.5 (box half-extent above y=0 floor)
    CHECK(boxTf->position.y >= 0.45f);
    CHECK(boxTf->position.y <= 0.56f);
    CHECK(std::fabs(boxRb->linearVelocity.y) < 0.2f);
}

// ---------------------------------------------------------------------------
// 2. Kinematic body movement & collision response
// ---------------------------------------------------------------------------
TEST_CASE("Physics: Kinematic body moves via Gameplay transform and pushes dynamic body")
{
    ScopedPoolInit poolGuard(2);

    PhysicsWorld world;
    REQUIRE(world.Init(PhysicsWorldConfig::Default()));

    EcsRegistry reg;
    EcsCommandQueue q;
    PhysicsSyncSystem physSync(world);

    std::vector<SystemDescriptor> descs = { physSync.Descriptor() };
    const PhaseSchedule schedule = BuildPhaseSchedule(descs);

    // Kinematic pusher starting at x = -2.0
    Entity kinEnt = reg.CreateEntity();
    reg.AddComponent(kinEnt, TransformComponent{
        RVec3{ -2.0f, 0.5f, 0.0f }, Quat::Identity(), Vec3{ 1.0f, 1.0f, 1.0f }
    }, q);
    reg.AddComponent(kinEnt, RigidBodyComponent{
        Vec3{ 0.0f, 0.0f, 0.0f }, 0.0f, Vec3{ 0.0f, 0.0f, 0.0f }, InvalidBodyID
    }, q);
    reg.AddComponent(kinEnt, ColliderComponent::Box(
        Vec3{ 0.5f, 0.5f, 0.5f }, MotionType::Kinematic, PhysicsLayer::Kinematic
    ), q);

    // Dynamic target at x = 0.0 (zero gravity so it sits in place until struck)
    Entity dynEnt = reg.CreateEntity();
    reg.AddComponent(dynEnt, TransformComponent{
        RVec3{ 0.0f, 0.5f, 0.0f }, Quat::Identity(), Vec3{ 1.0f, 1.0f, 1.0f }
    }, q);
    reg.AddComponent(dynEnt, RigidBodyComponent{
        Vec3{ 0.0f, 0.0f, 0.0f }, 1.0f, Vec3{ 0.0f, 0.0f, 0.0f }, InvalidBodyID
    }, q);
    auto dynCol = ColliderComponent::Box(
        Vec3{ 0.5f, 0.5f, 0.5f }, MotionType::Dynamic, PhysicsLayer::Dynamic);
    dynCol.gravityFactor = 0.0f;
    reg.AddComponent(dynEnt, dynCol, q);

    reg.FlushCommands(q);

    constexpr float kDt = 1.0f / 60.0f;
    // Step 1 creates the Jolt bodies
    DispatchPhase(schedule, SchedulePhase::FixedStep, reg, q, BlockingThreadPool::Get(), kDt);
    reg.FlushCommands(q);

    // Drive kinematic body in +X across the dynamic box
    for (int step = 0; step < 30; ++step)
    {
        const uint64_t gpEpoch = reg.AdvanceEpoch();
        {
            auto tfRef = reg.Pool<TransformComponent>().GetMutable(Index(kinEnt), gpEpoch, WriteSource::Gameplay);
            tfRef->position.x += 0.15f;
        }
        DispatchPhase(schedule, SchedulePhase::FixedStep, reg, q, BlockingThreadPool::Get(), kDt);
        reg.FlushCommands(q);
    }

    const TransformComponent* dynTf = reg.Pool<TransformComponent>().Get(Index(dynEnt));
    REQUIRE(dynTf != nullptr);
    CHECK(dynTf->position.x > 0.5f);
}

// ---------------------------------------------------------------------------
// 3. Gameplay teleport updates Jolt without feedback loop on subsequent substeps
// ---------------------------------------------------------------------------
TEST_CASE("Physics: Gameplay teleport pushes to Jolt once with no dirty feedback loop")
{
    ScopedPoolInit poolGuard(2);

    PhysicsWorld world;
    auto cfg = PhysicsWorldConfig::Default();
    cfg.gravity = Vec3{ 0.0f, 0.0f, 0.0f };
    REQUIRE(world.Init(cfg));

    EcsRegistry reg;
    EcsCommandQueue q;
    PhysicsSyncSystem physSync(world);

    Entity e = reg.CreateEntity();
    reg.AddComponent(e, TransformComponent{
        RVec3{ 0.0f, 0.0f, 0.0f }, Quat::Identity(), Vec3{ 1.0f, 1.0f, 1.0f }
    }, q);
    reg.AddComponent(e, RigidBodyComponent{
        Vec3{ 1.0f, 0.0f, 0.0f }, 1.0f, Vec3{ 0.0f, 0.0f, 0.0f }, InvalidBodyID
    }, q);
    reg.AddComponent(e, ColliderComponent::Sphere(0.5f, MotionType::Dynamic, PhysicsLayer::Dynamic), q);
    reg.FlushCommands(q);

    constexpr float kDt = 1.0f / 60.0f;

    // Step 1: create body and advance once
    physSync.Execute(reg, q, kDt, reg.AdvanceEpoch());
    const BodyID bodyId = reg.Pool<RigidBodyComponent>().Get(Index(e))->bodyId;
    REQUIRE(bodyId.IsValid());

    // Gameplay teleports entity to x = 100.0
    {
        const uint64_t gpEpoch = reg.AdvanceEpoch();
        auto tfRef = reg.Pool<TransformComponent>().GetMutable(Index(e), gpEpoch, WriteSource::Gameplay);
        tfRef->position = RVec3{ 100.0f, 5.0f, 0.0f };
    }

    // Substep 1: Gameplay teleport is pushed to Jolt; body simulates forward from 100.0
    physSync.Execute(reg, q, kDt, reg.AdvanceEpoch());
    const Real posAfterSubstep1 = world.GetPosition(bodyId).x;
    CHECK(posAfterSubstep1 > Real(100.0));
    CHECK(reg.Pool<TransformComponent>().ModifiedSourceOf(Index(e)) == WriteSource::Physics);

    // Substep 2: No gameplay write happened. TransformComponent was written by Physics,
    // so PhysicsSyncSystem must NOT re-teleport the body back to posAfterSubstep1.
    const uint64_t prevSyncedEpoch = physSync.LastSyncedEpoch();
    CHECK(reg.Pool<TransformComponent>().ModifiedEpochOf(Index(e)) <= prevSyncedEpoch);

    physSync.Execute(reg, q, kDt, reg.AdvanceEpoch());
    const Real posAfterSubstep2 = world.GetPosition(bodyId).x;
    CHECK(posAfterSubstep2 > posAfterSubstep1);
    CHECK(ApproxEq(reg.Pool<TransformComponent>().Get(Index(e))->position.x, posAfterSubstep2, 1e-4));
}

// ---------------------------------------------------------------------------
// 4. DestroyEntity() and RemoveComponent<RigidBodyComponent>() teardown
// ---------------------------------------------------------------------------
TEST_CASE("Physics: DestroyEntity and RemoveComponent drain tombstones cleanly (GetBodyCount == 0)")
{
    ScopedPoolInit poolGuard(2);

    PhysicsWorld world;
    REQUIRE(world.Init(PhysicsWorldConfig::Default()));

    EcsRegistry reg;
    EcsCommandQueue q;
    PhysicsSyncSystem physSync(world);

    std::vector<SystemDescriptor> descs = {
        physSync.TeardownDescriptor(SchedulePhase::PrePhysics),
        physSync.Descriptor(),
        physSync.TeardownDescriptor(SchedulePhase::RenderSync)
    };
    const PhaseSchedule schedule = BuildPhaseSchedule(descs);

    Entity eDestroy = reg.CreateEntity();
    Entity eStrip   = reg.CreateEntity();

    for (Entity e : { eDestroy, eStrip })
    {
        reg.AddComponent(e, TransformComponent::Identity(), q);
        reg.AddComponent(e, RigidBodyComponent{
            Vec3{}, 1.0f, Vec3{}, InvalidBodyID
        }, q);
    }
    reg.FlushCommands(q);

    // Create bodies in FixedStep
    DispatchPhase(schedule, SchedulePhase::FixedStep, reg, q, BlockingThreadPool::Get(), 1.0f / 60.0f);
    reg.FlushCommands(q);
    reg.ClearTombstones();
    CHECK(world.GetBodyCount() == 2);

    // Destroy eDestroy & strip RigidBodyComponent from eStrip
    reg.DestroyEntity(eDestroy, q);
    reg.RemoveComponent<RigidBodyComponent>(eStrip, q);
    reg.FlushCommands(q);

    // Even on a 0-substep frame (only PrePhysics + RenderSync run, FixedStep skipped),
    // tombstones must be drained before ClearTombstones() clears them!
    DispatchPhase(schedule, SchedulePhase::PrePhysics, reg, q, BlockingThreadPool::Get(), 0.004f);
    reg.FlushCommands(q);
    DispatchPhase(schedule, SchedulePhase::RenderSync, reg, q, BlockingThreadPool::Get(), 0.004f);
    reg.FlushCommands(q);
    reg.ClearTombstones();

    CHECK(world.GetBodyCount() == 0);
}

// ---------------------------------------------------------------------------
// 5. Zero-allocation Raycast, RaycastAll, OverlapSphere, OverlapBox
// ---------------------------------------------------------------------------
TEST_CASE("Physics: Zero-allocation Raycast, RaycastAll, OverlapSphere, and OverlapBox")
{
    PhysicsWorld world;
    REQUIRE(world.Init(PhysicsWorldConfig::Default()));

    const ShapeID boxShape = world.CreateBoxShape(Vec3{ 0.5f, 0.5f, 0.5f });
    REQUIRE(boxShape.IsValid());

    BodyDesc d1;
    d1.motion   = MotionType::Static;
    d1.shape    = boxShape;
    d1.position = RVec3{ 0.0f, 0.0f, 5.0f };
    d1.layer    = PhysicsLayer::Static;
    d1.userData = Entity{ 1001 };

    BodyDesc d2 = d1;
    d2.position = RVec3{ 0.0f, 0.0f, 10.0f };
    d2.userData = Entity{ 1002 };

    BodyDesc d3 = d1;
    d3.motion   = MotionType::Dynamic;
    d3.layer    = PhysicsLayer::Dynamic;
    d3.position = RVec3{ 0.0f, 0.0f, 15.0f };
    d3.userData = Entity{ 1003 };

    const BodyID b1 = world.CreateBody(d1);
    const BodyID b2 = world.CreateBody(d2);
    const BodyID b3 = world.CreateBody(d3);
    world.OptimizeBroadPhase();

    // Raycast single closest hit
    HitResult hit{};
    const bool didHit = world.Raycast(
        RVec3{ 0.0f, 0.0f, 0.0f },
        Vec3{ 0.0f, 0.0f, 1.0f },
        50.0f,
        kAllLayersMask,
        hit);
    REQUIRE(didHit);
    CHECK(hit.bodyId == b1);
    CHECK(hit.entity == Entity{ 1001 });
    CHECK(ApproxEq(hit.distance, 4.5f, 1e-2f));

    // RaycastAll into stack-allocated array span (all layers)
    std::array<HitResult, 8> allHits{};
    const uint32_t allCount = world.RaycastAll(
        RVec3{ 0.0f, 0.0f, 0.0f },
        Vec3{ 0.0f, 0.0f, 1.0f },
        50.0f,
        kAllLayersMask,
        allHits);
    REQUIRE(allCount == 3);
    CHECK(allHits[0].bodyId == b1);
    CHECK(allHits[1].bodyId == b2);
    CHECK(allHits[2].bodyId == b3);

    // RaycastAll filtered to Dynamic layer only
    const uint32_t dynCount = world.RaycastAll(
        RVec3{ 0.0f, 0.0f, 0.0f },
        Vec3{ 0.0f, 0.0f, 1.0f },
        50.0f,
        MakeMask(PhysicsLayer::Dynamic),
        allHits);
    REQUIRE(dynCount == 1);
    CHECK(allHits[0].bodyId == b3);

    // OverlapSphere into stack span
    std::array<BodyID, 8> overlapBuf{};
    const uint32_t sphereCount = world.OverlapSphere(
        RVec3{ 0.0f, 0.0f, 7.5f },
        3.5f,
        kAllLayersMask,
        overlapBuf);
    CHECK(sphereCount == 2);

    // OverlapBox into stack span
    const uint32_t boxCount = world.OverlapBox(
        RVec3{ 0.0f, 0.0f, 15.0f },
        Vec3{ 1.0f, 1.0f, 1.0f },
        Quat::Identity(),
        MakeMask(PhysicsLayer::Dynamic),
        overlapBuf);
    REQUIRE(boxCount == 1);
    CHECK(overlapBuf[0] == b3);

    world.DestroyShape(boxShape);
}

// ---------------------------------------------------------------------------
// 6. PreviousTransformComponent interpolation across fixed substeps
// ---------------------------------------------------------------------------
TEST_CASE("Physics: PreviousTransformComponent snapshots before each FixedStep for interpolation")
{
    ScopedPoolInit poolGuard(2);

    PhysicsWorld world;
    auto cfg = PhysicsWorldConfig::Default();
    cfg.gravity = Vec3{ 0.0f, 0.0f, 0.0f };
    REQUIRE(world.Init(cfg));

    EcsRegistry reg;
    EcsCommandQueue q;
    PhysicsSyncSystem physSync(world);

    Entity e = reg.CreateEntity();
    reg.AddComponent(e, TransformComponent{
        RVec3{ 0.0f, 0.0f, 0.0f }, Quat::Identity(), Vec3{ 1.0f, 1.0f, 1.0f }
    }, q);
    reg.AddComponent(e, PreviousTransformComponent{
        RVec3{ 0.0f, 0.0f, 0.0f }, Quat::Identity(), Vec3{ 1.0f, 1.0f, 1.0f }
    }, q);
    // Moving at +6.0 units/sec in X (0.1 units per 1/60s step)
    reg.AddComponent(e, RigidBodyComponent{
        Vec3{ 6.0f, 0.0f, 0.0f }, 1.0f, Vec3{ 0.0f, 0.0f, 0.0f }, InvalidBodyID
    }, q);
    auto col = ColliderComponent::Sphere(0.5f, MotionType::Dynamic, PhysicsLayer::Dynamic);
    col.linearDamping = 0.0f;
    reg.AddComponent(e, col, q);
    reg.FlushCommands(q);

    constexpr float kDt = 1.0f / 60.0f;

    // Substep 1: prev = 0.0, curr ~= 0.1
    physSync.Execute(reg, q, kDt, reg.AdvanceEpoch());
    const Real prev1 = reg.Pool<PreviousTransformComponent>().Get(Index(e))->position.x;
    const Real curr1 = reg.Pool<TransformComponent>().Get(Index(e))->position.x;
    CHECK(ApproxEq(prev1, 0.0, 1e-4));
    CHECK(ApproxEq(curr1, 0.1, 1e-3));

    // Substep 2: prev == curr1, curr2 ~= 0.2
    physSync.Execute(reg, q, kDt, reg.AdvanceEpoch());
    const auto* prev2 = reg.Pool<PreviousTransformComponent>().Get(Index(e));
    const auto* curr2 = reg.Pool<TransformComponent>().Get(Index(e));
    CHECK(ApproxEq(prev2->position.x, curr1, 1e-4));
    CHECK(ApproxEq(curr2->position.x, 0.2, 1e-3));

    // Alpha = 0.5 interpolation produces midpoint ~= 0.15
    const TransformComponent mid = prev2->InterpolateTo(*curr2, 0.5f);
    CHECK(ApproxEq(mid.position.x, 0.15, 1e-3));
}

// ---------------------------------------------------------------------------
// 7. Batch CreateBodies/DestroyBodies, Mesh/Compound shapes, and Triggers
// ---------------------------------------------------------------------------
TEST_CASE("Physics: Batch streaming geometry, mesh/compound shapes, and trigger sensors")
{
    PhysicsWorld world;
    REQUIRE(world.Init(PhysicsWorldConfig::Default()));

    // Static triangle mesh floor (two triangles covering [-10, 10] in XZ at y = 0)
    const std::array<Vec3, 4> meshVerts = {
        Vec3{ -10.0f, 0.0f, -10.0f },
        Vec3{  10.0f, 0.0f, -10.0f },
        Vec3{  10.0f, 0.0f,  10.0f },
        Vec3{ -10.0f, 0.0f,  10.0f }
    };
    const std::array<uint32_t, 6> meshIndices = { 0, 2, 1, 0, 3, 2 };
    const ShapeID meshShape = world.CreateMeshShape(meshVerts, meshIndices);
    REQUIRE(meshShape.IsValid());

    // Compound shape built from two spheres
    const ShapeID sA = world.CreateSphereShape(0.4f);
    const std::array<CompoundSubShape, 2> subs = {
        CompoundSubShape{ sA, Vec3{ -0.5f, 0.0f, 0.0f }, Quat::Identity() },
        CompoundSubShape{ sA, Vec3{  0.5f, 0.0f, 0.0f }, Quat::Identity() }
    };
    const ShapeID compShape = world.CreateCompoundShape(subs);
    REQUIRE(compShape.IsValid());

    // Batch create mesh floor + sensor trigger + dynamic compound
    std::array<BodyDesc, 3> descs{};
    descs[0].motion   = MotionType::Static;
    descs[0].shape    = meshShape;
    descs[0].layer    = PhysicsLayer::Static;
    descs[0].userData = Entity{ 1 };

    descs[1].motion   = MotionType::Static;
    descs[1].shape    = sA;
    descs[1].position = RVec3{ 0.0f, 1.5f, 0.0f };
    descs[1].layer    = PhysicsLayer::Trigger;
    descs[1].isSensor = true;
    descs[1].userData = Entity{ 2 };

    descs[2].motion   = MotionType::Dynamic;
    descs[2].shape    = compShape;
    descs[2].position = RVec3{ 0.0f, 3.0f, 0.0f };
    descs[2].layer    = PhysicsLayer::Dynamic;
    descs[2].userData = Entity{ 3 };

    std::array<BodyID, 3> ids{};
    const uint32_t created = world.CreateBodies(descs, ids);
    REQUIRE(created == 3);
    CHECK(world.GetBodyCount() == 3);

    bool sawTriggerEnter = false;
    bool sawMeshContact  = false;
    for (int i = 0; i < 90; ++i)
    {
        world.Step(1.0f / 60.0f);
        for (const auto& ev : world.GetContactEvents())
        {
            if (ev.type == ContactType::TriggerEnter)
                sawTriggerEnter = true;
            if ((ev.entityA == Entity{ 1 } || ev.entityB == Entity{ 1 }) &&
                (ev.entityA == Entity{ 3 } || ev.entityB == Entity{ 3 }))
                sawMeshContact = true;
        }
    }

    CHECK(sawTriggerEnter);
    CHECK(sawMeshContact);
    CHECK(world.GetPosition(ids[2]).y > 0.0f);

    world.DestroyBodies(ids);
    CHECK(world.GetBodyCount() == 0);

    world.DestroyShape(compShape);
    world.DestroyShape(sA);
    world.DestroyShape(meshShape);
    CHECK_FALSE(world.IsShapeValid(meshShape));
}

#ifdef ZERO_DOUBLE_PRECISION
// ---------------------------------------------------------------------------
// 8. Large-world 64-bit precision at 100 km (100,000.0 m) from origin
// ---------------------------------------------------------------------------
TEST_CASE("Physics (Double Precision): Sub-millimeter resting contact and Raycast at 100 km")
{
    ScopedPoolInit poolGuard(2);

    PhysicsWorld world;
    REQUIRE(world.Init(PhysicsWorldConfig::Default()));

    EcsRegistry reg;
    EcsCommandQueue q;
    PhysicsSyncSystem physSync(world);

    constexpr double kOrigin = 100'000.0;

    // Static floor centered at (100000, 99999.5, 100000), half-extents (20, 0.5, 20)
    // -> top surface at exact y = 100000.0 m
    Entity floorEnt = reg.CreateEntity();
    reg.AddComponent(floorEnt, TransformComponent{
        DVec3{ kOrigin, kOrigin - 0.5, kOrigin }, Quat::Identity(), Vec3{ 1.0f, 1.0f, 1.0f }
    }, q);
    reg.AddComponent(floorEnt, RigidBodyComponent{
        Vec3{ 0.0f, 0.0f, 0.0f }, 0.0f, Vec3{ 0.0f, 0.0f, 0.0f }, InvalidBodyID
    }, q);
    reg.AddComponent(floorEnt, ColliderComponent::Box(
        Vec3{ 20.0f, 0.5f, 20.0f }, MotionType::Static, PhysicsLayer::Static
    ), q);

    // Dynamic box half-extents (0.5, 0.5, 0.5) falling from y = 100002.0 -> rests at y = 100000.5
    Entity boxEnt = reg.CreateEntity();
    reg.AddComponent(boxEnt, TransformComponent{
        DVec3{ kOrigin, kOrigin + 2.0, kOrigin }, Quat::Identity(), Vec3{ 1.0f, 1.0f, 1.0f }
    }, q);
    reg.AddComponent(boxEnt, RigidBodyComponent{
        Vec3{ 0.0f, 0.0f, 0.0f }, 1.0f, Vec3{ 0.0f, 0.0f, 0.0f }, InvalidBodyID
    }, q);
    reg.AddComponent(boxEnt, ColliderComponent::Box(
        Vec3{ 0.5f, 0.5f, 0.5f }, MotionType::Dynamic, PhysicsLayer::Dynamic
    ), q);

    reg.FlushCommands(q);

    constexpr float kDt = 1.0f / 60.0f;
    bool sawContact = false;
    DVec3 contactPoint{};
    for (int step = 0; step < 180; ++step)
    {
        world.ClearContactEvents();
        physSync.Execute(reg, q, kDt, reg.AdvanceEpoch());
        reg.FlushCommands(q);

        for (const auto& ev : world.GetContactEvents())
        {
            if ((ev.entityA == boxEnt && ev.entityB == floorEnt) ||
                (ev.entityA == floorEnt && ev.entityB == boxEnt))
            {
                if (ev.type == ContactType::Added || ev.type == ContactType::Persisted)
                {
                    sawContact   = true;
                    contactPoint = ev.point;
                }
            }
        }
    }

    const TransformComponent* boxTf = reg.Pool<TransformComponent>().Get(Index(boxEnt));
    const RigidBodyComponent* boxRb = reg.Pool<RigidBodyComponent>().Get(Index(boxEnt));
    REQUIRE(boxTf != nullptr);
    REQUIRE(boxRb != nullptr);
    REQUIRE(boxRb->bodyId.IsValid());

    CHECK(sawContact);
    // Sub-millimeter resting contact point accuracy at 100 km
    CHECK(ApproxEq(contactPoint.y, kOrigin, 1e-3));

    // Compare resting position at 100 km against an identical origin-local simulation
    // (Jolt's default mPenetrationSlop is 0.02 m, so resting y differs slightly from 0.5,
    //  but 64-bit world precision matches origin-local resting y to sub-millimeter!)
    PhysicsWorld refWorld;
    REQUIRE(refWorld.Init(PhysicsWorldConfig::Default()));
    const ShapeID refFloorShape = refWorld.CreateBoxShape(Vec3{ 20.0f, 0.5f, 20.0f });
    const ShapeID refBoxShape   = refWorld.CreateBoxShape(Vec3{ 0.5f, 0.5f, 0.5f });
    BodyDesc refFloor{};
    refFloor.motion   = MotionType::Static;
    refFloor.shape    = refFloorShape;
    refFloor.position = DVec3{ 0.0, -0.5, 0.0 };
    refFloor.layer    = PhysicsLayer::Static;
    (void)refWorld.CreateBody(refFloor);
    BodyDesc refBox{};
    refBox.motion   = MotionType::Dynamic;
    refBox.shape    = refBoxShape;
    refBox.position = DVec3{ 0.0, 2.0, 0.0 };
    refBox.layer    = PhysicsLayer::Dynamic;
    const BodyID refBoxId = refWorld.CreateBody(refBox);
    for (int step = 0; step < 180; ++step)
    {
        refWorld.ClearContactEvents();
        refWorld.Step(kDt, 1);
    }
    const DVec3 refPos = refWorld.GetPosition(refBoxId);

    const DVec3 worldPos = world.GetPosition(boxRb->bodyId);
    CHECK(ApproxEq(worldPos.x, kOrigin, 1e-4));
    CHECK(ApproxEq(worldPos.z, kOrigin, 1e-4));
    CHECK(ApproxEq(worldPos.y - kOrigin, refPos.y, 1e-4));
    CHECK(ApproxEq(boxTf->position.x, worldPos.x, 1e-6));
    CHECK(ApproxEq(boxTf->position.y, worldPos.y, 1e-6));
    CHECK(ApproxEq(boxTf->position.z, worldPos.z, 1e-6));
    CHECK(std::fabs(boxRb->linearVelocity.y) < 1e-2f);

    // Raycast from 10 m above down onto the resting box's top face (y = worldPos.y + 0.5)
    HitResult hit{};
    const bool didHit = world.Raycast(
        DVec3{ kOrigin, kOrigin + 10.0, kOrigin },
        Vec3{ 0.0f, -1.0f, 0.0f },
        20.0f,
        MakeMask(PhysicsLayer::Dynamic),
        hit);
    REQUIRE(didHit);
    CHECK(hit.entity == boxEnt);
    CHECK(ApproxEq(hit.position.x, kOrigin, 1e-4));
    CHECK(ApproxEq(hit.position.z, kOrigin, 1e-4));
    CHECK(ApproxEq(hit.position.y, worldPos.y + 0.5, 1e-3));
}
#endif

namespace
{
    class MockFloorVolume final : public ICustomVolumeCollider
    {
    public:
        [[nodiscard]] AABB GetLocalBounds() const noexcept override
        {
            return AABB{ Vec3{ -50.0f, -10.0f, -50.0f }, Vec3{ 50.0f, 50.0f, 50.0f } };
        }

        [[nodiscard]] bool QueryOccupancy(int32_t minX,
                                          int32_t minY,
                                          int32_t minZ,
                                          uint32_t sizeX,
                                          uint32_t sizeY,
                                          uint32_t sizeZ,
                                          uint64_t* outColumns) const noexcept override
        {
            // Solid floor cells spanning y in [-2, -1] (world y in [-2.0, 0.0)), x/z in [-50, 49]
            const int32_t x0 = std::max(minX, -50);
            const int32_t x1 = std::min(minX + static_cast<int32_t>(sizeX), 50);
            const int32_t y0 = std::max(minY, -2);
            const int32_t y1 = std::min(minY + static_cast<int32_t>(sizeY), 0);
            const int32_t z0 = std::max(minZ, -50);
            const int32_t z1 = std::min(minZ + static_cast<int32_t>(sizeZ), 50);
            if (x0 >= x1 || y0 >= y1 || z0 >= z1)
                return false;

            const uint32_t countY = static_cast<uint32_t>(y1 - y0);
            const uint64_t yMask  = ((countY == 64u) ? ~0ULL : ((1ULL << countY) - 1ULL))
                                  << static_cast<uint32_t>(y0 - minY);
            for (int32_t z = z0; z < z1; ++z)
            {
                const uint32_t dz = static_cast<uint32_t>(z - minZ);
                uint64_t* row = outColumns + dz * sizeX;
                for (int32_t x = x0; x < x1; ++x)
                    row[static_cast<uint32_t>(x - minX)] |= yMask;
            }
            return true;
        }

        [[nodiscard]] bool CastRay(const Vec3& origin,
                                   const Vec3& dir,
                                   VolumeRayHit& ioHit) const noexcept override
        {
            // Intersect ray with top plane y = 0.0 from above
            if (std::fabs(dir.y) < 1e-6f)
                return false;

            const float t = (0.0f - origin.y) / dir.y;
            if (t < 0.0f || t >= ioHit.fraction)
                return false;

            const float hx = origin.x + dir.x * t;
            const float hz = origin.z + dir.z * t;
            if (hx < -50.0f || hx > 50.0f || hz < -50.0f || hz > 50.0f)
                return false;

            ioHit.fraction = t;
            ioHit.normal   = (dir.y < 0.0f) ? Vec3{ 0.0f, 1.0f, 0.0f } : Vec3{ 0.0f, -1.0f, 0.0f };
            ioHit.subId    = (dir.y < 0.0f) ? 0u : 1u;
            return true;
        }

        [[nodiscard]] Vec3 GetSurfaceNormal(uint32_t subId, const Vec3&) const noexcept override
        {
            return (subId == 0u) ? Vec3{ 0.0f, 1.0f, 0.0f } : Vec3{ 0.0f, -1.0f, 0.0f };
        }
    };
}

TEST_CASE("Physics: CustomVolumeShape collision, raycast, and overlap")
{
    ScopedPoolInit poolGuard(2);

    PhysicsWorld world;
    REQUIRE(world.Init(PhysicsWorldConfig::Default()));

    MockFloorVolume volume;
    const ShapeID volShape = world.CreateCustomVolumeShape(&volume);
    REQUIRE(volShape.IsValid());

    BodyDesc floorDesc;
    floorDesc.motion   = MotionType::Static;
    floorDesc.shape    = volShape;
    floorDesc.position = RVec3{ Real(0.0), Real(0.0), Real(0.0) };
    floorDesc.layer    = PhysicsLayer::Static;
    floorDesc.userData = Entity{ 500 };
    const BodyID floorBody = world.CreateBody(floorDesc);
    REQUIRE(floorBody.IsValid());

    const ShapeID boxShape = world.CreateBoxShape(Vec3{ 0.5f, 0.5f, 0.5f });
    BodyDesc boxDesc;
    boxDesc.motion   = MotionType::Dynamic;
    boxDesc.shape    = boxShape;
    boxDesc.position = RVec3{ Real(0.0), Real(3.0), Real(0.0) };
    boxDesc.layer    = PhysicsLayer::Dynamic;
    boxDesc.userData = Entity{ 501 };
    const BodyID boxBody = world.CreateBody(boxDesc);
    REQUIRE(boxBody.IsValid());

    bool sawContact = false;
    for (int i = 0; i < 120; ++i)
    {
        world.ClearContactEvents();
        world.Step(1.0f / 60.0f, 1);
        for (const auto& ev : world.GetContactEvents())
        {
            if ((ev.entityA == Entity{ 500 } && ev.entityB == Entity{ 501 }) ||
                (ev.entityA == Entity{ 501 } && ev.entityB == Entity{ 500 }))
            {
                sawContact = true;
            }
        }
    }

    CHECK(sawContact);
    const RVec3 boxPos = world.GetPosition(boxBody);
    CHECK(boxPos.y >= Real(0.45));
    CHECK(boxPos.y <= Real(0.56));

    // Raycast against CustomVolumeShape
    HitResult hit{};
    const bool didHit = world.Raycast(
        RVec3{ Real(5.0), Real(5.0), Real(5.0) },
        Vec3{ 0.0f, -1.0f, 0.0f },
        20.0f,
        MakeMask(PhysicsLayer::Static),
        hit);
    REQUIRE(didHit);
    CHECK(hit.bodyId == floorBody);
    CHECK(hit.entity == Entity{ 500 });
    CHECK(ApproxEq(hit.position.y, 0.0, 1e-3));
    CHECK(ApproxEq(hit.normal.y, 1.0, 1e-3));

    // OverlapBox against CustomVolumeShape
    std::array<BodyID, 4> overlaps{};
    const uint32_t ovCount = world.OverlapBox(
        RVec3{ Real(5.0), Real(0.1), Real(5.0) },
        Vec3{ 0.5f, 0.5f, 0.5f },
        Quat::Identity(),
        MakeMask(PhysicsLayer::Static),
        overlaps);
    REQUIRE(ovCount == 1);
    CHECK(overlaps[0] == floorBody);

    world.DestroyBody(boxBody);
    world.DestroyBody(floorBody);
    world.DestroyShape(boxShape);
    world.DestroyShape(volShape);
}

TEST_CASE("Physics: AllowedDOFs::TranslationOnly and SetGravityFactor")
{
    ScopedPoolInit poolGuard(2);

    PhysicsWorld world;
    REQUIRE(world.Init(PhysicsWorldConfig::Default()));

    const ShapeID floorShape = world.CreateBoxShape(Vec3{ 20.0f, 0.5f, 20.0f });
    BodyDesc floorDesc;
    floorDesc.motion   = MotionType::Static;
    floorDesc.shape    = floorShape;
    floorDesc.position = RVec3{ Real(0.0), Real(-0.5), Real(0.0) };
    floorDesc.layer    = PhysicsLayer::Static;
    const BodyID floorBody = world.CreateBody(floorDesc);
    REQUIRE(floorBody.IsValid());

    const ShapeID capShape = world.CreateCapsuleShape(0.55f, 0.35f);
    BodyDesc capDesc;
    capDesc.motion      = MotionType::Dynamic;
    capDesc.shape       = capShape;
    capDesc.position    = RVec3{ Real(0.0), Real(2.0), Real(0.0) };
    capDesc.layer       = PhysicsLayer::Dynamic;
    capDesc.allowedDOFs = AllowedDOFs::TranslationOnly;
    const BodyID capBody = world.CreateBody(capDesc);
    REQUIRE(capBody.IsValid());

    // Zero gravity keeps capsule hovering
    world.SetGravityFactor(capBody, 0.0f);
    for (int i = 0; i < 30; ++i)
        world.Step(1.0f / 60.0f, 1);
    CHECK(ApproxEq(static_cast<double>(world.GetPosition(capBody).y), 2.0, 1e-4));

    // Re-enable gravity and apply horizontal push; rotation must remain identity
    world.SetGravityFactor(capBody, 1.0f);
    world.SetLinearVelocity(capBody, Vec3{ 3.0f, 0.0f, 0.0f });
    for (int i = 0; i < 90; ++i)
        world.Step(1.0f / 60.0f, 1);

    const RVec3 pos = world.GetPosition(capBody);
    const Quat  rot = world.GetRotation(capBody);
    CHECK(pos.x > Real(1.0));
    CHECK(pos.y >= Real(0.85));
    CHECK(pos.y <= Real(0.95));
    CHECK(ApproxEq(rot.x, 0.0, 1e-4));
    CHECK(ApproxEq(rot.y, 0.0, 1e-4));
    CHECK(ApproxEq(rot.z, 0.0, 1e-4));
    CHECK(ApproxEq(std::fabs(rot.w), 1.0, 1e-4));

    world.DestroyBody(capBody);
    world.DestroyBody(floorBody);
    world.DestroyShape(capShape);
    world.DestroyShape(floorShape);
}

// ---------------------------------------------------------------------------
// 7. Option 2: ColliderComponent layout, Scheduler order, PhysicsWorld counters,
//    Custom / CustomWithProxy sync, runtime switching, and RaycastCombined
// ---------------------------------------------------------------------------
TEST_CASE("Physics: ColliderComponent PhysicsSolver layout and factory defaults")
{
    static_assert(sizeof(ColliderComponent) == 56);
    static_assert(alignof(ColliderComponent) == 4);

    constexpr ColliderComponent defBox = ColliderComponent::Box(Vec3{ 1.0f, 1.0f, 1.0f });
    CHECK(defBox.solver == PhysicsSolver::Default);

    constexpr ColliderComponent cusCap = ColliderComponent::Capsule(
        0.55f, 0.35f, MotionType::Dynamic, PhysicsLayer::Dynamic, PhysicsSolver::Custom);
    CHECK(cusCap.solver == PhysicsSolver::Custom);

    constexpr ColliderComponent proxySph = ColliderComponent::Sphere(
        0.5f, MotionType::Kinematic, PhysicsLayer::Kinematic, PhysicsSolver::CustomWithProxy);
    CHECK(proxySph.solver == PhysicsSolver::CustomWithProxy);

    constexpr ColliderComponent cusShape = ColliderComponent::FromShape(
        InvalidShapeID, MotionType::Dynamic, PhysicsLayer::Dynamic, PhysicsSolver::Custom);
    CHECK(cusShape.solver == PhysicsSolver::Custom);
}

TEST_CASE("Physics: Scheduler orders FixedStep systems by SystemDescriptor::order")
{
    ScopedPoolInit poolGuard(2);

    std::vector<int> trace;

    // Intentionally register PostStep (+100), Custom (0), PreStep (-100) out of order
    SystemDescriptor postDesc;
    postDesc.name                  = "Post";
    postDesc.phase                 = SchedulePhase::FixedStep;
    postDesc.affinity              = ThreadAffinity::MainThread;
    postDesc.order                 = ScheduleOrder::PostPhysicsSync;
    postDesc.access.reads          = MaskOf<TransformComponent, RigidBodyComponent>();
    postDesc.access.writes         = MaskOf<TransformComponent, RigidBodyComponent>();
    postDesc.access.resourceWrites = ResourceBit::PhysicsWorld;
    postDesc.execute               = [&](EcsRegistry&, EcsCommandQueue&, float, uint64_t) {
        trace.push_back(100);
    };

    SystemDescriptor customA;
    customA.name          = "CustomA";
    customA.phase         = SchedulePhase::FixedStep;
    customA.affinity      = ThreadAffinity::MainThread;
    customA.order         = ScheduleOrder::CustomSolver;
    customA.access.reads  = MaskOf<TransformComponent, RigidBodyComponent>();
    customA.access.writes = MaskOf<TransformComponent, RigidBodyComponent>();
    customA.execute       = [&](EcsRegistry&, EcsCommandQueue&, float, uint64_t) {
        trace.push_back(1);
    };

    SystemDescriptor customB;
    customB.name          = "CustomB";
    customB.phase         = SchedulePhase::FixedStep;
    customB.affinity      = ThreadAffinity::MainThread;
    customB.order         = ScheduleOrder::CustomSolver;
    customB.access.reads  = MaskOf<TransformComponent, RigidBodyComponent>();
    customB.access.writes = MaskOf<TransformComponent, RigidBodyComponent>();
    customB.execute       = [&](EcsRegistry&, EcsCommandQueue&, float, uint64_t) {
        trace.push_back(2);
    };

    SystemDescriptor preDesc;
    preDesc.name                  = "Pre";
    preDesc.phase                 = SchedulePhase::FixedStep;
    preDesc.affinity              = ThreadAffinity::MainThread;
    preDesc.order                 = ScheduleOrder::PrePhysicsSync;
    preDesc.access.reads          = MaskOf<TransformComponent, RigidBodyComponent>();
    preDesc.access.writes         = MaskOf<PreviousTransformComponent, RigidBodyComponent>();
    preDesc.access.resourceWrites = ResourceBit::PhysicsWorld;
    preDesc.execute               = [&](EcsRegistry&, EcsCommandQueue&, float, uint64_t) {
        trace.push_back(-100);
    };

    std::vector<SystemDescriptor> descs = { postDesc, customA, customB, preDesc };
    const PhaseSchedule schedule = BuildPhaseSchedule(descs);
    const auto& fixedLayers = schedule.LayersFor(SchedulePhase::FixedStep);
    REQUIRE(fixedLayers.size() == 4);

    EcsRegistry reg;
    EcsCommandQueue q;
    DispatchPhase(schedule, SchedulePhase::FixedStep, reg, q, BlockingThreadPool::Get(), 1.0f / 60.0f);

    REQUIRE(trace.size() == 4);
    CHECK(trace[0] == -100);
    CHECK(trace[1] == 1);
    CHECK(trace[2] == 2);
    CHECK(trace[3] == 100);
}

TEST_CASE("Physics: PhysicsWorld simulatable body counts and broadphase dirty tracking")
{
    ScopedPoolInit poolGuard(2);

    PhysicsWorld world;
    REQUIRE(world.Init(PhysicsWorldConfig::Default()));
    CHECK(world.GetSimulatableBodyCount() == 0);
    CHECK(!world.IsBroadPhaseDirty());

    const ShapeID boxShape = world.CreateBoxShape(Vec3{ 0.5f, 0.5f, 0.5f });

    BodyDesc staticDesc;
    staticDesc.motion = MotionType::Static;
    staticDesc.shape  = boxShape;
    staticDesc.layer  = PhysicsLayer::Static;
    const BodyID staticId = world.CreateBody(staticDesc, true);
    REQUIRE(staticId.IsValid());
    CHECK(world.GetBodyCount() == 1);
    CHECK(world.GetSimulatableBodyCount() == 0);
    CHECK(world.IsBroadPhaseDirty());
    CHECK(world.GetBodyMotionType(staticId) == MotionType::Static);

    world.OptimizeBroadPhase();
    CHECK(!world.IsBroadPhaseDirty());

    world.SetPositionAndRotation(staticId, RVec3{ Real(1.0), Real(0.0), Real(0.0) }, Quat::Identity(), false);
    CHECK(world.IsBroadPhaseDirty());
    world.OptimizeBroadPhase();
    CHECK(!world.IsBroadPhaseDirty());

    BodyDesc dynDesc;
    dynDesc.motion = MotionType::Dynamic;
    dynDesc.shape  = boxShape;
    dynDesc.layer  = PhysicsLayer::Dynamic;
    const BodyID unaddedDyn = world.CreateBody(dynDesc, false);
    CHECK(world.GetSimulatableBodyCount() == 0);
    CHECK(world.GetBodyMotionType(unaddedDyn) == MotionType::Dynamic);

    world.AddBody(unaddedDyn, true);
    CHECK(world.GetSimulatableBodyCount() == 1);
    CHECK(world.IsBroadPhaseDirty());

    world.Step(1.0f / 60.0f, 1);
    CHECK(!world.IsBroadPhaseDirty());

    world.RemoveBody(unaddedDyn);
    CHECK(world.GetSimulatableBodyCount() == 0);
    CHECK(world.IsBroadPhaseDirty()); // staticId is still in world

    world.DestroyBody(unaddedDyn);
    world.DestroyBody(staticId);
    CHECK(world.GetBodyCount() == 0);
    CHECK(world.GetSimulatableBodyCount() == 0);
    CHECK(!world.IsBroadPhaseDirty());

    // Batch helpers
    std::array<BodyDesc, 3> batchDescs{};
    for (auto& d : batchDescs)
    {
        d.motion = MotionType::Kinematic;
        d.shape  = boxShape;
        d.layer  = PhysicsLayer::Kinematic;
    }
    std::array<BodyID, 3> batchIds{};
    REQUIRE(world.CreateBodies(batchDescs, batchIds) == 3);
    CHECK(world.GetSimulatableBodyCount() == 3);
    world.RemoveBodies(std::span<const BodyID>(batchIds.data(), 2));
    CHECK(world.GetSimulatableBodyCount() == 1);
    world.AddBodies(std::span<const BodyID>(batchIds.data(), 2));
    CHECK(world.GetSimulatableBodyCount() == 3);
    world.DestroyBodies(batchIds);
    CHECK(world.GetSimulatableBodyCount() == 0);
    CHECK(!world.IsBroadPhaseDirty());

    world.DestroyShape(boxShape);
}

TEST_CASE("Physics: PhysicsSyncSystem PreStep/PostStep bypasses backend for PhysicsSolver::Custom")
{
    ScopedPoolInit poolGuard(2);

    PhysicsWorld world;
    REQUIRE(world.Init(PhysicsWorldConfig::Default()));

    // Static environment body still allowed in world for raycasts
    const ShapeID floorShape = world.CreateBoxShape(Vec3{ 20.0f, 0.5f, 20.0f });
    BodyDesc floorDesc;
    floorDesc.motion = MotionType::Static;
    floorDesc.shape  = floorShape;
    floorDesc.layer  = PhysicsLayer::Static;
    (void)world.CreateBody(floorDesc, true);

    EcsRegistry reg;
    EcsCommandQueue q;
    PhysicsSyncSystem physSync(world);

    bool customRan = false;
    SystemDescriptor customSolver;
    customSolver.name          = "TestCustomSolver";
    customSolver.phase         = SchedulePhase::FixedStep;
    customSolver.affinity      = ThreadAffinity::MainThread;
    customSolver.order         = ScheduleOrder::CustomSolver;
    customSolver.access.reads  = MaskOf<TransformComponent, RigidBodyComponent, ColliderComponent>();
    customSolver.access.writes = MaskOf<TransformComponent, RigidBodyComponent>();
    customSolver.execute       = [&](EcsRegistry& r, EcsCommandQueue&, float dt, uint64_t epoch) {
        customRan = true;
        auto tfWrite = r.Pool<TransformComponent>().WriteView(epoch, WriteSource::Physics);
        auto rbWrite = r.Pool<RigidBodyComponent>().WriteView(epoch, WriteSource::Physics);
        for (uint32_t i = 0; i < tfWrite.Count(); ++i)
        {
            tfWrite.data[i].position.x += static_cast<Real>(rbWrite.data[i].linearVelocity.x * dt);
            tfWrite.MarkDirty(i);
        }
    };

    std::vector<SystemDescriptor> descs = {
        physSync.PreStepDescriptor(),
        customSolver,
        physSync.PostStepDescriptor()
    };
    const PhaseSchedule schedule = BuildPhaseSchedule(descs);

    Entity e = reg.CreateEntity();
    const TransformComponent initTf{ RVec3{ Real(0.0), Real(2.0), Real(0.0) }, Quat::Identity(), Vec3{ 1.0f } };
    reg.AddComponent(e, initTf, q);
    reg.AddComponent(e, PreviousTransformComponent::FromTransform(initTf), q);
    reg.AddComponent(e, RigidBodyComponent{ Vec3{ 6.0f, 0.0f, 0.0f }, 1.0f, Vec3{}, kInvalidBodyID }, q);
    reg.AddComponent(e, ColliderComponent::Box(Vec3{ 0.5f }, MotionType::Dynamic, PhysicsLayer::Dynamic, PhysicsSolver::Custom), q);
    reg.FlushCommands(q);

    constexpr float kDt = 1.0f / 60.0f;
    DispatchPhase(schedule, SchedulePhase::FixedStep, reg, q, BlockingThreadPool::Get(), kDt);
    reg.FlushCommands(q);

    CHECK(customRan);
    CHECK(world.GetBodyCount() == 1);
    CHECK(world.GetSimulatableBodyCount() == 0);
    CHECK(!world.IsBroadPhaseDirty()); // PostStep called OptimizeBroadPhase() once

    const auto* rb   = reg.Pool<RigidBodyComponent>().Get(Index(e));
    const auto* tf   = reg.Pool<TransformComponent>().Get(Index(e));
    const auto* prev = reg.Pool<PreviousTransformComponent>().Get(Index(e));
    REQUIRE(rb != nullptr);
    REQUIRE(tf != nullptr);
    REQUIRE(prev != nullptr);
    CHECK(rb->bodyId.IsInvalid());
    CHECK(ApproxEq(prev->position.x, 0.0, 1e-5));
    CHECK(ApproxEq(tf->position.x, 0.1, 1e-4));
    CHECK(reg.Pool<TransformComponent>().ModifiedSourceOf(Index(e)) == WriteSource::Physics);

    world.DestroyShape(floorShape);
}

TEST_CASE("Physics: CustomWithProxy pushes Default dynamic body and triggers in same substep + runtime solver switch")
{
    ScopedPoolInit poolGuard(2);

    PhysicsWorld world;
    auto cfg = PhysicsWorldConfig::Default();
    cfg.gravity = Vec3{ 0.0f, 0.0f, 0.0f };
    REQUIRE(world.Init(cfg));

    EcsRegistry reg;
    EcsCommandQueue q;
    PhysicsSyncSystem physSync(world);

    bool moveCustomProxy = true;
    SystemDescriptor customSolver;
    customSolver.name          = "TestProxyCustomSolver";
    customSolver.phase         = SchedulePhase::FixedStep;
    customSolver.affinity      = ThreadAffinity::MainThread;
    customSolver.order         = ScheduleOrder::CustomSolver;
    customSolver.access.reads  = MaskOf<TransformComponent, ColliderComponent>();
    customSolver.access.writes = MaskOf<TransformComponent>();
    customSolver.execute       = [&](EcsRegistry& r, EcsCommandQueue&, float dt, uint64_t epoch) {
        if (!moveCustomProxy)
            return;
        auto tfWrite      = r.Pool<TransformComponent>().WriteView(epoch, WriteSource::Physics);
        const auto* cols  = r.TryPool<ColliderComponent>();
        for (uint32_t i = 0; i < tfWrite.Count(); ++i)
        {
            const ColliderComponent* col = cols ? cols->Get(tfWrite.entities[i]) : nullptr;
            if (col && col->solver == PhysicsSolver::CustomWithProxy)
            {
                tfWrite.data[i].position.x += static_cast<Real>(12.0f * dt);
                tfWrite.MarkDirty(i);
            }
        }
    };

    std::vector<SystemDescriptor> descs = {
        physSync.TeardownDescriptor(SchedulePhase::PrePhysics),
        physSync.PreStepDescriptor(),
        customSolver,
        physSync.PostStepDescriptor(),
        physSync.TeardownDescriptor(SchedulePhase::RenderSync)
    };
    const PhaseSchedule schedule = BuildPhaseSchedule(descs);

    // CustomWithProxy pusher starting at x = -1.2 (touches crate at x = 0.0 within a few steps)
    Entity proxyEnt = reg.CreateEntity();
    reg.AddComponent(proxyEnt, TransformComponent{
        RVec3{ Real(-1.2), Real(0.5), Real(0.0) }, Quat::Identity(), Vec3{ 1.0f }
    }, q);
    reg.AddComponent(proxyEnt, RigidBodyComponent{ Vec3{}, 1.0f, Vec3{}, kInvalidBodyID }, q);
    reg.AddComponent(proxyEnt, ColliderComponent::Box(
        Vec3{ 0.5f }, MotionType::Dynamic, PhysicsLayer::Kinematic, PhysicsSolver::CustomWithProxy), q);

    // Default dynamic crate at x = 0.0
    Entity crateEnt = reg.CreateEntity();
    reg.AddComponent(crateEnt, TransformComponent{
        RVec3{ Real(0.0), Real(0.5), Real(0.0) }, Quat::Identity(), Vec3{ 1.0f }
    }, q);
    reg.AddComponent(crateEnt, RigidBodyComponent{ Vec3{}, 1.0f, Vec3{}, kInvalidBodyID }, q);
    auto crateCol = ColliderComponent::Box(Vec3{ 0.5f }, MotionType::Dynamic, PhysicsLayer::Dynamic, PhysicsSolver::Default);
    crateCol.allowSleeping = false;
    reg.AddComponent(crateEnt, crateCol, q);

    // Static sensor trigger overlapping path at x = 0.5
    Entity sensorEnt = reg.CreateEntity();
    reg.AddComponent(sensorEnt, TransformComponent{
        RVec3{ Real(-0.3), Real(0.5), Real(0.0) }, Quat::Identity(), Vec3{ 1.0f }
    }, q);
    reg.AddComponent(sensorEnt, RigidBodyComponent{ Vec3{}, 0.0f, Vec3{}, kInvalidBodyID }, q);
    auto sensorCol = ColliderComponent::Box(Vec3{ 0.2f, 0.5f, 0.5f }, MotionType::Static, PhysicsLayer::Trigger, PhysicsSolver::Default);
    sensorCol.isSensor = true;
    reg.AddComponent(sensorEnt, sensorCol, q);

    reg.FlushCommands(q);

    constexpr float kDt = 1.0f / 60.0f;
    bool sawTriggerEnter = false;
    for (int step = 0; step < 15; ++step)
    {
        world.ClearContactEvents();
        DispatchPhase(schedule, SchedulePhase::FixedStep, reg, q, BlockingThreadPool::Get(), kDt);
        reg.FlushCommands(q);
        for (const auto& ev : world.GetContactEvents())
        {
            if (ev.type == ContactType::TriggerEnter &&
                ((ev.entityA == proxyEnt && ev.entityB == sensorEnt) ||
                 (ev.entityA == sensorEnt && ev.entityB == proxyEnt)))
            {
                sawTriggerEnter = true;
            }
        }
    }

    const BodyID proxyBodyId = reg.Pool<RigidBodyComponent>().Get(Index(proxyEnt))->bodyId;
    REQUIRE(proxyBodyId.IsValid());
    CHECK(world.GetBodyMotionType(proxyBodyId) == MotionType::Kinematic);
    CHECK(sawTriggerEnter);
    CHECK(reg.Pool<TransformComponent>().Get(Index(crateEnt))->position.x > Real(0.1));

    // Verify stationary CustomWithProxy does NOT drift due to stale kinematic velocity
    moveCustomProxy = false;
    const Real stoppedProxyX = reg.Pool<TransformComponent>().Get(Index(proxyEnt))->position.x;
    for (int step = 0; step < 5; ++step)
    {
        world.ClearContactEvents();
        DispatchPhase(schedule, SchedulePhase::FixedStep, reg, q, BlockingThreadPool::Get(), kDt);
        reg.FlushCommands(q);
    }
    CHECK(ApproxEq(world.GetPosition(proxyBodyId).x, stoppedProxyX, 1e-4));

    // Runtime solver switches: CustomWithProxy -> Custom -> Default (Dynamic)
    {
        const uint64_t gpEpoch = reg.AdvanceEpoch();
        auto colRef = reg.Pool<ColliderComponent>().GetMutable(Index(proxyEnt), gpEpoch, WriteSource::Gameplay);
        colRef->solver = PhysicsSolver::Custom;
    }
    DispatchPhase(schedule, SchedulePhase::FixedStep, reg, q, BlockingThreadPool::Get(), kDt);
    reg.FlushCommands(q);
    CHECK(reg.Pool<RigidBodyComponent>().Get(Index(proxyEnt))->bodyId.IsInvalid());

    {
        const uint64_t gpEpoch = reg.AdvanceEpoch();
        auto colRef = reg.Pool<ColliderComponent>().GetMutable(Index(proxyEnt), gpEpoch, WriteSource::Gameplay);
        colRef->solver = PhysicsSolver::Default;
        colRef->motion = MotionType::Dynamic;
        colRef->layer  = PhysicsLayer::Dynamic;
    }
    DispatchPhase(schedule, SchedulePhase::FixedStep, reg, q, BlockingThreadPool::Get(), kDt);
    reg.FlushCommands(q);
    const BodyID switchedDynId = reg.Pool<RigidBodyComponent>().Get(Index(proxyEnt))->bodyId;
    REQUIRE(switchedDynId.IsValid());
    CHECK(world.GetBodyMotionType(switchedDynId) == MotionType::Dynamic);
}

TEST_CASE("Physics: ICustomSpatialProvider + RaycastCombined picks closest hit across backend and custom entities")
{
    class MockSpatialProvider final : public ICustomSpatialProvider
    {
    public:
        Entity targetEntity = Entity{ 999 };
        float  hitDist      = 3.0f;

        [[nodiscard]] bool Raycast(const RVec3& origin,
                                   const Vec3& dir,
                                   float maxDist,
                                   LayerMask layerMask,
                                   CustomSpatialHit& outHit) const noexcept override
        {
            if ((layerMask & MakeMask(PhysicsLayer::Dynamic)) == 0 || maxDist < hitDist)
                return false;
            outHit.entity     = targetEntity;
            outHit.fraction   = hitDist / maxDist;
            outHit.distance   = hitDist;
            outHit.position   = origin + RVec3{
                static_cast<Real>(dir.x * hitDist),
                static_cast<Real>(dir.y * hitDist),
                static_cast<Real>(dir.z * hitDist)
            };
            outHit.normal     = Vec3{ 0.0f, 1.0f, 0.0f };
            outHit.subShapeId = 42u;
            return true;
        }

        [[nodiscard]] uint32_t OverlapSphere(const RVec3&, float, LayerMask, std::span<Entity>) const noexcept override
        {
            return 0;
        }

        [[nodiscard]] uint32_t OverlapBox(const RVec3&, const Vec3&, const Quat&, LayerMask, std::span<Entity>) const noexcept override
        {
            return 0;
        }
    };

    ScopedPoolInit poolGuard(2);

    PhysicsWorld world;
    REQUIRE(world.Init(PhysicsWorldConfig::Default()));

    const ShapeID boxShape = world.CreateBoxShape(Vec3{ 0.5f, 0.5f, 0.5f });
    BodyDesc boxDesc;
    boxDesc.motion   = MotionType::Static;
    boxDesc.shape    = boxShape;
    boxDesc.position = RVec3{ Real(0.0), Real(0.0), Real(10.0) };
    boxDesc.layer    = PhysicsLayer::Static;
    boxDesc.userData = Entity{ 111 };
    const BodyID boxId = world.CreateBody(boxDesc, true);

    MockSpatialProvider provider;
    world.SetCustomSpatialProvider(&provider);
    CHECK(world.GetCustomSpatialProvider() == &provider);

    // Custom hit at z=3.0 beats backend box at z=10.0 (9.5m away)
    HitResult hit{};
    REQUIRE(world.RaycastCombined(
        RVec3{ Real(0.0), Real(0.0), Real(0.0) },
        Vec3{ 0.0f, 0.0f, 1.0f },
        20.0f,
        kAllLayersMask,
        hit));
    CHECK(hit.bodyId == InvalidBodyID);
    CHECK(hit.entity == Entity{ 999 });
    CHECK(ApproxEq(hit.distance, 3.0, 1e-4));

    // When custom hit is farther (15m > 9.5m), backend body wins
    provider.hitDist = 15.0f;
    REQUIRE(world.RaycastCombined(
        RVec3{ Real(0.0), Real(0.0), Real(0.0) },
        Vec3{ 0.0f, 0.0f, 1.0f },
        20.0f,
        kAllLayersMask,
        hit));
    CHECK(hit.bodyId == boxId);
    CHECK(hit.entity == Entity{ 111 });

    world.SetCustomSpatialProvider(nullptr);
    world.DestroyBody(boxId);
    world.DestroyShape(boxShape);
}
