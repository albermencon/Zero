#pragma once
#include <cstdint>
#include <Engine/Export.h>
#include <Engine/Ecs/Scheduler.h>

namespace Zero
{
    class Application;
    class EcsRegistry;
    class PhysicsWorld;
    struct EcsCommandQueue;
    struct SystemDescriptor;
    template<typename T> struct EcsIntegration;

    class PhysicsSyncSystem
    {
    public:
        ZERO_API explicit PhysicsSyncSystem(PhysicsWorld& world) noexcept;

        // Drains RigidBodyComponent tombstones and destroys corresponding physics backend bodies.
        // Safe to run in PrePhysics / RenderSync so 0-substep frames never leak bodies.
        ZERO_API void TeardownTombstones(EcsRegistry& reg);

        // Pre-step FixedStep pass (ScheduleOrder::PrePhysicsSync):
        //   1. Tombstone teardown (drain RigidBodyComponent::Removed())
        //   2. Snapshot TransformComponent -> PreviousTransformComponent
        //   3. Backend body creation/teardown by PhysicsSolver (Default, Custom, CustomWithProxy)
        //   4. Gameplay transform/velocity push for existing Default and CustomWithProxy bodies
        ZERO_API void ExecutePreStep(EcsRegistry& reg,
                                     EcsCommandQueue& queue,
                                     float dt,
                                     uint64_t epoch);

        // Post-step FixedStep pass (ScheduleOrder::PostPhysicsSync):
        //   1. Sync CustomWithProxy kinematic poses written during this substep
        //   2. Step PhysicsWorld when GetSimulatableBodyCount() > 0 (or OptimizeBroadPhase if dirty)
        //   3. Active dynamic body write-back tagged WriteSource::Physics
        ZERO_API void ExecutePostStep(EcsRegistry& reg,
                                      EcsCommandQueue& queue,
                                      float dt,
                                      uint64_t epoch);

        // Combined FixedStep pass (ExecutePreStep + ExecutePostStep) retained for
        // standalone callers and single-system tests/benchmarks.
        ZERO_API void Execute(EcsRegistry& reg,
                              EcsCommandQueue& queue,
                              float dt,
                              uint64_t epoch);

        [[nodiscard]] ZERO_API SystemDescriptor Descriptor();
        [[nodiscard]] ZERO_API SystemDescriptor PreStepDescriptor();
        [[nodiscard]] ZERO_API SystemDescriptor PostStepDescriptor();
        [[nodiscard]] ZERO_API SystemDescriptor TeardownDescriptor(SchedulePhase phase = SchedulePhase::PrePhysics);

        [[nodiscard]] uint64_t LastSyncedEpoch() const noexcept { return m_lastSyncedEpoch; }
        [[nodiscard]] uint64_t PreStepEpoch() const noexcept { return m_preStepEpoch; }

    private:
        PhysicsWorld& m_world;
        uint64_t      m_lastSyncedEpoch = 0;
        uint64_t      m_preStepEpoch    = 0;
    };

    template<>
    struct EcsIntegration<PhysicsSyncSystem>
    {
        template<typename... Args>
        static void PushComponent(EcsRegistry&, Args&&...) noexcept {}

        ZERO_API static void PushSystem(Application& app, PhysicsWorld& world);
    };
}
