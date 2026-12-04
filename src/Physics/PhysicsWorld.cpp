#include "pch.h"

#include <Engine/Physics/PhysicsSystemAPI.h>
#include <Engine/Core.h>
#include <Engine/Log.h>

#include <Jolt/Jolt.h>
#include <Jolt/RegisterTypes.h>
#include <Jolt/Core/Factory.h>
#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Physics/PhysicsSettings.h>
#include <Jolt/Physics/PhysicsSystem.h>
#include <Jolt/Physics/StateRecorderImpl.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/Collision/Shape/MeshShape.h>
#include <Jolt/Physics/Collision/Shape/StaticCompoundShape.h>
#include <Jolt/Physics/Collision/Shape/MutableCompoundShape.h>
#include <Jolt/Physics/Collision/Shape/Shape.h>
#include <Jolt/Physics/Collision/Shape/ScaleHelpers.h>
#include <Jolt/Physics/Collision/CollisionDispatch.h>
#include <Jolt/Physics/Collision/PhysicsMaterial.h>
#include <Jolt/Physics/Collision/RayCast.h>
#include <Jolt/Physics/Collision/ShapeCast.h>
#include <Jolt/Physics/Collision/CastResult.h>
#include <Jolt/Physics/Collision/CollidePointResult.h>
#include <Jolt/Physics/Collision/CollideShape.h>
#include <Jolt/Physics/Collision/TransformedShape.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Body/BodyLock.h>

#include "Physics/JoltJobSystemAdapter.h"

#include <algorithm>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <vector>

namespace Zero
{
#ifndef JPH_CROSS_PLATFORM_DETERMINISTIC
    #error "Jolt must be compiled with CROSS_PLATFORM_DETERMINISTIC ON"
#endif

    static_assert(sizeof(Zero::Real) == sizeof(JPH::Real),
        "Zero::Real precision must match JPH::Real precision");

    namespace
    {
        // Reference-counted Jolt global initialization

        void RegisterCustomVolumeShape();

        std::mutex g_joltGlobalMutex;
        uint32_t   g_joltRefCount = 0;

        void JoltTraceImpl(const char* inFMT, ...)
        {
            va_list list;
            va_start(list, inFMT);
            char buffer[1024];
            std::vsnprintf(buffer, sizeof(buffer), inFMT, list);
            va_end(list);
            ZERO_CORE_TRACE("[Jolt] {}", buffer);
        }

#ifdef JPH_ENABLE_ASSERTS
        bool JoltAssertFailedImpl(const char* inExpression,
                                  const char* inMessage,
                                  const char* inFile,
                                  JPH::uint inLine)
        {
            ZERO_CORE_ERROR("[Jolt Assert] {}:{}: ({}) {}",
                inFile ? inFile : "",
                inLine,
                inExpression ? inExpression : "",
                inMessage ? inMessage : "");
            return true;
        }
#endif

        void AcquireJoltGlobal()
        {
            std::lock_guard<std::mutex> lock(g_joltGlobalMutex);
            if (g_joltRefCount == 0)
            {
                JPH::RegisterDefaultAllocator();
                JPH::Trace = JoltTraceImpl;
                JPH_IF_ENABLE_ASSERTS(JPH::AssertFailed = JoltAssertFailedImpl;)

                JPH::Factory::sInstance = new JPH::Factory();
                JPH::RegisterTypes();
                RegisterCustomVolumeShape();
            }
            ++g_joltRefCount;
        }

        void ReleaseJoltGlobal()
        {
            std::lock_guard<std::mutex> lock(g_joltGlobalMutex);
            if (g_joltRefCount == 0)
                return;

            --g_joltRefCount;
            if (g_joltRefCount == 0)
            {
                JPH::UnregisterTypes();
                delete JPH::Factory::sInstance;
                JPH::Factory::sInstance = nullptr;
            }
        }

        // Math & enum conversions

        [[nodiscard]] inline JPH::Vec3 ToJolt(const Vec3& v) noexcept
        {
            return JPH::Vec3(v.x, v.y, v.z);
        }

        [[nodiscard]] inline JPH::RVec3 ToJoltR(const RVec3& v) noexcept
        {
            return JPH::RVec3(v.x, v.y, v.z);
        }

        [[nodiscard]] inline JPH::Quat ToJolt(const Quat& q) noexcept
        {
            const Quat n = q.Normalized();
            return JPH::Quat(n.x, n.y, n.z, n.w);
        }

        [[nodiscard]] inline Vec3 ToZero(const JPH::Vec3& v) noexcept
        {
            return Vec3{ v.GetX(), v.GetY(), v.GetZ() };
        }

        [[nodiscard]] inline RVec3 ToZeroR(const JPH::RVec3& v) noexcept
        {
            return RVec3{ v.GetX(), v.GetY(), v.GetZ() };
        }

        [[nodiscard]] inline Quat ToZero(const JPH::Quat& q) noexcept
        {
            return Quat{ q.GetX(), q.GetY(), q.GetZ(), q.GetW() };
        }

        class CustomVolumeShape final : public JPH::Shape
        {
        public:
            JPH_OVERRIDE_NEW_DELETE

            explicit CustomVolumeShape(const ICustomVolumeCollider* provider) noexcept
                : JPH::Shape(JPH::EShapeType::User1, JPH::EShapeSubType::User1)
                , m_provider(provider)
            {
            }

            bool MustBeStatic() const override { return true; }

            JPH::AABox GetLocalBounds() const override
            {
                if (!m_provider)
                    return JPH::AABox(JPH::Vec3::sZero(), JPH::Vec3::sZero());

                const AABB bounds = m_provider->GetLocalBounds();
                const JPH::Vec3 bMin(
                    std::min(bounds.min.x, bounds.max.x),
                    std::min(bounds.min.y, bounds.max.y),
                    std::min(bounds.min.z, bounds.max.z));
                const JPH::Vec3 bMax(
                    std::max(bounds.min.x, bounds.max.x),
                    std::max(bounds.min.y, bounds.max.y),
                    std::max(bounds.min.z, bounds.max.z));
                return JPH::AABox(bMin, bMax);
            }

            JPH::uint GetSubShapeIDBitsRecursive() const override
            {
                return kSubShapeBits;
            }

            float GetInnerRadius() const override
            {
                return 0.0f;
            }

            JPH::MassProperties GetMassProperties() const override
            {
                return JPH::MassProperties();
            }

            const JPH::PhysicsMaterial* GetMaterial(const JPH::SubShapeID&) const override
            {
                return JPH::PhysicsMaterial::sDefault;
            }

            JPH::Vec3 GetSurfaceNormal(const JPH::SubShapeID& inSubShapeID,
                                       JPH::Vec3Arg inLocalSurfacePosition) const override
            {
                if (!m_provider)
                    return JPH::Vec3::sAxisY();

                JPH::SubShapeID remainder;
                const uint32_t subId = inSubShapeID.PopID(kSubShapeBits, remainder);
                const Vec3 n = m_provider->GetSurfaceNormal(
                    subId,
                    ToZero(inLocalSurfacePosition));
                const float lenSq = n.LengthSquared();
                if (lenSq < 1e-12f)
                    return JPH::Vec3::sAxisY();
                return ToJolt(n / std::sqrt(lenSq));
            }

            void GetSubmergedVolume(JPH::Mat44Arg,
                                    JPH::Vec3Arg,
                                    const JPH::Plane&,
                                    float& outTotalVolume,
                                    float& outSubmergedVolume,
                                    JPH::Vec3& outCenterOfBuoyancy
#ifdef JPH_DEBUG_RENDERER
                                    , JPH::RVec3Arg
#endif
                                    ) const override
            {
                outTotalVolume      = 0.0f;
                outSubmergedVolume  = 0.0f;
                outCenterOfBuoyancy = JPH::Vec3::sZero();
            }

#ifdef JPH_DEBUG_RENDERER
            void Draw(JPH::DebugRenderer*,
                      JPH::RMat44Arg,
                      JPH::Vec3Arg,
                      JPH::ColorArg,
                      bool,
                      bool) const override
            {
            }
#endif

            bool CastRay(const JPH::RayCast& inRay,
                         const JPH::SubShapeIDCreator& inSubShapeIDCreator,
                         JPH::RayCastResult& ioHit) const override
            {
                if (!m_provider)
                    return false;

                VolumeRayHit hit;
                hit.fraction = ioHit.mFraction;
                if (!m_provider->CastRay(ToZero(inRay.mOrigin), ToZero(inRay.mDirection), hit))
                    return false;

                if (hit.fraction < ioHit.mFraction)
                {
                    ioHit.mFraction    = hit.fraction;
                    ioHit.mSubShapeID2 = PushSubID(inSubShapeIDCreator, hit.subId).GetID();
                    return true;
                }
                return false;
            }

            void CastRay(const JPH::RayCast& inRay,
                         const JPH::RayCastSettings& inRayCastSettings,
                         const JPH::SubShapeIDCreator& inSubShapeIDCreator,
                         JPH::CastRayCollector& ioCollector,
                         const JPH::ShapeFilter& inShapeFilter) const override
            {
                if (!m_provider || !inShapeFilter.ShouldCollide(this, inSubShapeIDCreator.GetID()))
                    return;

                const float maxFrac = ioCollector.GetPositiveEarlyOutFraction();
                VolumeRayHit hit;
                hit.fraction = std::min(maxFrac, 1.0f);
                if (!m_provider->CastRay(ToZero(inRay.mOrigin), ToZero(inRay.mDirection), hit))
                    return;

                if (!inRayCastSettings.mTreatConvexAsSolid && hit.fraction <= 0.0f)
                    return;

                if (hit.fraction < maxFrac)
                {
                    JPH::RayCastResult res;
                    res.mBodyID      = JPH::TransformedShape::sGetBodyID(ioCollector.GetContext());
                    res.mFraction    = std::max(0.0f, hit.fraction);
                    res.mSubShapeID2 = PushSubID(inSubShapeIDCreator, hit.subId).GetID();
                    ioCollector.AddHit(res);
                }
            }

            void CollidePoint(JPH::Vec3Arg inPoint,
                              const JPH::SubShapeIDCreator& inSubShapeIDCreator,
                              JPH::CollidePointCollector& ioCollector,
                              const JPH::ShapeFilter& inShapeFilter) const override
            {
                if (!m_provider || !inShapeFilter.ShouldCollide(this, inSubShapeIDCreator.GetID()))
                    return;

                const int32_t vx = static_cast<int32_t>(std::floor(inPoint.GetX()));
                const int32_t vy = static_cast<int32_t>(std::floor(inPoint.GetY()));
                const int32_t vz = static_cast<int32_t>(std::floor(inPoint.GetZ()));

                uint64_t col = 0;
                if (!m_provider->QueryOccupancy(vx, vy, vz, 1u, 1u, 1u, &col) || (col & 1ULL) == 0)
                    return;

                const JPH::SubShapeID subId = PushSubID(inSubShapeIDCreator, EncodeCellSubId(vx, vy, vz)).GetID();
                if (inShapeFilter.ShouldCollide(this, subId))
                {
                    ioCollector.AddHit({
                        JPH::TransformedShape::sGetBodyID(ioCollector.GetContext()),
                        subId
                    });
                }
            }

            void CollideSoftBodyVertices(JPH::Mat44Arg,
                                         JPH::Vec3Arg,
                                         const JPH::CollideSoftBodyVertexIterator&,
                                         JPH::uint,
                                         int) const override
            {
            }

            void GetTrianglesStart(GetTrianglesContext&,
                                   const JPH::AABox&,
                                   JPH::Vec3Arg,
                                   JPH::QuatArg,
                                   JPH::Vec3Arg) const override
            {
            }

            int GetTrianglesNext(GetTrianglesContext&,
                                 int,
                                 JPH::Float3*,
                                 const JPH::PhysicsMaterial**) const override
            {
                return 0;
            }

            Stats GetStats() const override
            {
                return Stats(sizeof(*this), 0);
            }

            float GetVolume() const override
            {
                return 0.0f;
            }

            bool IsValidScale(JPH::Vec3Arg inScale) const override
            {
                return !JPH::ScaleHelpers::IsZeroScale(inScale);
            }

            static void sRegister()
            {
                JPH::ShapeFunctions& f = JPH::ShapeFunctions::sGet(JPH::EShapeSubType::User1);
                f.mConstruct = nullptr;
                f.mColor     = JPH::Color::sGreen;

                for (JPH::EShapeSubType s : JPH::sConvexSubShapeTypes)
                {
                    JPH::CollisionDispatch::sRegisterCollideShape(
                        s, JPH::EShapeSubType::User1, &sCollideShapeVsVolume);
                    JPH::CollisionDispatch::sRegisterCollideShape(
                        JPH::EShapeSubType::User1, s, &JPH::CollisionDispatch::sReversedCollideShape);

                    JPH::CollisionDispatch::sRegisterCastShape(
                        s, JPH::EShapeSubType::User1, &sCastShapeVsVolume);
                    JPH::CollisionDispatch::sRegisterCastShape(
                        JPH::EShapeSubType::User1, s, &JPH::CollisionDispatch::sReversedCastShape);
                }

                JPH::CollisionDispatch::sRegisterCollideShape(
                    JPH::EShapeSubType::User1, JPH::EShapeSubType::User1, &sCollideNoOp);
                JPH::CollisionDispatch::sRegisterCastShape(
                    JPH::EShapeSubType::User1, JPH::EShapeSubType::User1, &sCastNoOp);
            }

        private:
            static constexpr JPH::uint kSubShapeBits = 24;

            static JPH::SubShapeIDCreator PushSubID(const JPH::SubShapeIDCreator& creator,
                                                    uint32_t subId) noexcept
            {
                const JPH::uint written = creator.GetNumBitsWritten();
                if (written >= JPH::SubShapeID::MaxBits)
                    return creator;
                const JPH::uint bits   = std::min<JPH::uint>(kSubShapeBits, JPH::SubShapeID::MaxBits - written);
                const JPH::uint masked = (bits == 32) ? subId : (subId & ((1u << bits) - 1u));
                return creator.PushID(masked, bits);
            }

            static void sCollideNoOp(const JPH::Shape*, const JPH::Shape*,
                                     JPH::Vec3Arg, JPH::Vec3Arg,
                                     JPH::Mat44Arg, JPH::Mat44Arg,
                                     const JPH::SubShapeIDCreator&, const JPH::SubShapeIDCreator&,
                                     const JPH::CollideShapeSettings&,
                                     JPH::CollideShapeCollector&,
                                     const JPH::ShapeFilter&)
            {
            }

            static void sCastNoOp(const JPH::ShapeCast&, const JPH::ShapeCastSettings&,
                                  const JPH::Shape*, JPH::Vec3Arg, const JPH::ShapeFilter&,
                                  JPH::Mat44Arg, const JPH::SubShapeIDCreator&,
                                  const JPH::SubShapeIDCreator&, JPH::CastShapeCollector&)
            {
            }

            static AABB UnscaleBox(const JPH::AABox& box, JPH::Vec3Arg scale) noexcept
            {
                const JPH::Vec3 invScale = JPH::Vec3::sReplicate(1.0f) / scale;
                const JPH::Vec3 a = box.mMin * invScale;
                const JPH::Vec3 b = box.mMax * invScale;
                const JPH::Vec3 lo = JPH::Vec3::sMin(a, b);
                const JPH::Vec3 hi = JPH::Vec3::sMax(a, b);
                return AABB{ ToZero(lo), ToZero(hi) };
            }

            static constexpr uint32_t kTileX = 16;
            static constexpr uint32_t kTileZ = 16;
            static constexpr uint32_t kTileY = 64;

            [[nodiscard]] static inline uint32_t EncodeCellSubId(int32_t x, int32_t y, int32_t z) noexcept
            {
                return 6u
                     | ((static_cast<uint32_t>(x) & 0x7Fu) << 3)
                     | ((static_cast<uint32_t>(z) & 0x7Fu) << 10)
                     | ((static_cast<uint32_t>(y) & 0x7Fu) << 17);
            }

            [[nodiscard]] static inline bool HasOccupancyBit(const uint64_t* cols,
                                                             uint32_t sizeX,
                                                             uint32_t sizeY,
                                                             uint32_t sizeZ,
                                                             int32_t dx,
                                                             int32_t dy,
                                                             int32_t dz) noexcept
            {
                if (dx < 0 || dy < 0 || dz < 0)
                    return false;
                const uint32_t ux = static_cast<uint32_t>(dx);
                const uint32_t uy = static_cast<uint32_t>(dy);
                const uint32_t uz = static_cast<uint32_t>(dz);
                if (ux >= sizeX || uy >= sizeY || uz >= sizeZ)
                    return false;
                return (cols[uz * sizeX + ux] & (1ULL << uy)) != 0;
            }

            static void PopulateVoxelSupportingFace(int32_t vx,
                                                    int32_t vy,
                                                    int32_t vz,
                                                    const JPH::Vec3& localNormal,
                                                    JPH::Mat44Arg t2,
                                                    JPH::CollideShapeResult::Face& outFace) noexcept
            {
                const float x0 = static_cast<float>(vx);
                const float x1 = static_cast<float>(vx + 1);
                const float y0 = static_cast<float>(vy);
                const float y1 = static_cast<float>(vy + 1);
                const float z0 = static_cast<float>(vz);
                const float z1 = static_cast<float>(vz + 1);

                const float ax = std::fabs(localNormal.GetX());
                const float ay = std::fabs(localNormal.GetY());
                const float az = std::fabs(localNormal.GetZ());

                outFace.resize(4);
                if (ay >= ax && ay >= az)
                {
                    const float fy = (localNormal.GetY() >= 0.0f) ? y1 : y0;
                    outFace[0] = t2 * JPH::Vec3(x0, fy, z0);
                    outFace[1] = t2 * JPH::Vec3(x0, fy, z1);
                    outFace[2] = t2 * JPH::Vec3(x1, fy, z1);
                    outFace[3] = t2 * JPH::Vec3(x1, fy, z0);
                }
                else if (ax >= az)
                {
                    const float fx = (localNormal.GetX() >= 0.0f) ? x1 : x0;
                    outFace[0] = t2 * JPH::Vec3(fx, y0, z0);
                    outFace[1] = t2 * JPH::Vec3(fx, y1, z0);
                    outFace[2] = t2 * JPH::Vec3(fx, y1, z1);
                    outFace[3] = t2 * JPH::Vec3(fx, y0, z1);
                }
                else
                {
                    const float fz = (localNormal.GetZ() >= 0.0f) ? z1 : z0;
                    outFace[0] = t2 * JPH::Vec3(x0, y0, fz);
                    outFace[1] = t2 * JPH::Vec3(x1, y0, fz);
                    outFace[2] = t2 * JPH::Vec3(x1, y1, fz);
                    outFace[3] = t2 * JPH::Vec3(x0, y1, fz);
                }
            }

            static void EmitSphereOrCapsuleVoxelHit(const CustomVolumeShape* volShape,
                                                    const JPH::Shape* shape1,
                                                    JPH::Vec3Arg scale1,
                                                    JPH::Mat44Arg t1,
                                                    JPH::Mat44Arg t2,
                                                    const JPH::SubShapeIDCreator& creator1,
                                                    const JPH::SubShapeIDCreator& creator2,
                                                    const JPH::CollideShapeSettings& settings,
                                                    JPH::CollideShapeCollector& collector,
                                                    const JPH::ShapeFilter& filter,
                                                    const uint64_t* cols,
                                                    uint32_t sizeX,
                                                    uint32_t sizeY,
                                                    uint32_t sizeZ,
                                                    int32_t tileMinX,
                                                    int32_t tileMinY,
                                                    int32_t tileMinZ,
                                                    int32_t dx,
                                                    int32_t dy,
                                                    int32_t dz,
                                                    float refX,
                                                    float refY,
                                                    float refZ,
                                                    float boxX,
                                                    float boxY,
                                                    float boxZ,
                                                    float radius,
                                                    float maxDistSq) noexcept
            {
                float ddx = refX - boxX;
                float ddy = refY - boxY;
                float ddz = refZ - boxZ;

                const int32_t vx = tileMinX + dx;
                const int32_t vy = tileMinY + dy;
                const int32_t vz = tileMinZ + dz;

                const float rawDistSq = ddx * ddx + ddy * ddy + ddz * ddz;
                JPH::Vec3 localNormal;
                JPH::Vec3 pOn2(boxX, boxY, boxZ);
                float dist = 0.0f;

                if (rawDistSq > 1e-12f)
                {
                    // Active-edge suppression against solid neighbors sharing an internal face
                    if ((ddx > 0.0f && HasOccupancyBit(cols, sizeX, sizeY, sizeZ, dx + 1, dy, dz)) ||
                        (ddx < 0.0f && HasOccupancyBit(cols, sizeX, sizeY, sizeZ, dx - 1, dy, dz)))
                    {
                        ddx = 0.0f;
                    }
                    if ((ddy > 0.0f && HasOccupancyBit(cols, sizeX, sizeY, sizeZ, dx, dy + 1, dz)) ||
                        (ddy < 0.0f && HasOccupancyBit(cols, sizeX, sizeY, sizeZ, dx, dy - 1, dz)))
                    {
                        ddy = 0.0f;
                    }
                    if ((ddz > 0.0f && HasOccupancyBit(cols, sizeX, sizeY, sizeZ, dx, dy, dz + 1)) ||
                        (ddz < 0.0f && HasOccupancyBit(cols, sizeX, sizeY, sizeZ, dx, dy, dz - 1)))
                    {
                        ddz = 0.0f;
                    }

                    const float distSq = ddx * ddx + ddy * ddy + ddz * ddz;
                    if (distSq <= 1e-12f || distSq > maxDistSq)
                        return;

                    dist = std::sqrt(distSq);
                    const float invD = 1.0f / dist;
                    localNormal = JPH::Vec3(ddx * invD, ddy * invD, ddz * invD);
                }
                else
                {
                    // Reference center lies inside voxel: resolve out through nearest exposed face
                    const float x0 = static_cast<float>(vx);
                    const float y0 = static_cast<float>(vy);
                    const float z0 = static_cast<float>(vz);
                    const float cand[6] = {
                        (x0 + 1.0f) - refX,
                        refX - x0,
                        (y0 + 1.0f) - refY,
                        refY - y0,
                        (z0 + 1.0f) - refZ,
                        refZ - z0
                    };
                    const bool blocked[6] = {
                        HasOccupancyBit(cols, sizeX, sizeY, sizeZ, dx + 1, dy, dz),
                        HasOccupancyBit(cols, sizeX, sizeY, sizeZ, dx - 1, dy, dz),
                        HasOccupancyBit(cols, sizeX, sizeY, sizeZ, dx, dy + 1, dz),
                        HasOccupancyBit(cols, sizeX, sizeY, sizeZ, dx, dy - 1, dz),
                        HasOccupancyBit(cols, sizeX, sizeY, sizeZ, dx, dy, dz + 1),
                        HasOccupancyBit(cols, sizeX, sizeY, sizeZ, dx, dy, dz - 1)
                    };

                    int bestAxis = -1;
                    float bestPen = 1e9f;
                    for (int a = 0; a < 6; ++a)
                    {
                        if (!blocked[a] && cand[a] < bestPen)
                        {
                            bestPen = cand[a];
                            bestAxis = a;
                        }
                    }
                    if (bestAxis < 0)
                    {
                        for (int a = 0; a < 6; ++a)
                        {
                            if (cand[a] < bestPen)
                            {
                                bestPen = cand[a];
                                bestAxis = a;
                            }
                        }
                    }

                    dist = -bestPen;
                    static constexpr float kAxisNormals[6][3] = {
                        {  1.0f,  0.0f,  0.0f },
                        { -1.0f,  0.0f,  0.0f },
                        {  0.0f,  1.0f,  0.0f },
                        {  0.0f, -1.0f,  0.0f },
                        {  0.0f,  0.0f,  1.0f },
                        {  0.0f,  0.0f, -1.0f }
                    };
                    localNormal = JPH::Vec3(kAxisNormals[bestAxis][0], kAxisNormals[bestAxis][1], kAxisNormals[bestAxis][2]);
                    pOn2 = JPH::Vec3(refX, refY, refZ) + localNormal * bestPen;
                }

                const float penDepth = radius - dist;
                if (penDepth < -settings.mMaxSeparationDistance)
                    return;

                const JPH::SubShapeID subId2 = PushSubID(creator2, EncodeCellSubId(vx, vy, vz)).GetID();
                if (!filter.ShouldCollide(volShape, subId2))
                    return;

                const JPH::Vec3 pOn1Local(refX - localNormal.GetX() * radius,
                                          refY - localNormal.GetY() * radius,
                                          refZ - localNormal.GetZ() * radius);
                const JPH::Vec3 penAxisLocal = -localNormal;

                const JPH::Vec3 wP1 = t2 * pOn1Local;
                const JPH::Vec3 wP2 = t2 * pOn2;
                const JPH::Vec3 wPenAxis = t2.Multiply3x3(penAxisLocal);

                JPH::CollideShapeResult result(
                    wP1,
                    wP2,
                    wPenAxis,
                    penDepth,
                    creator1.GetID(),
                    subId2,
                    JPH::TransformedShape::sGetBodyID(collector.GetContext()));

                if (settings.mCollectFacesMode == JPH::ECollectFacesMode::CollectFaces)
                {
                    if (shape1->GetSubType() != JPH::EShapeSubType::Sphere)
                    {
                        const JPH::Vec3 dirInShape1 = t1.Multiply3x3Transposed(-wPenAxis) / scale1;
                        shape1->GetSupportingFace(JPH::SubShapeID(), dirInShape1, scale1, t1, result.mShape1Face);
                    }
                    PopulateVoxelSupportingFace(vx, vy, vz, localNormal, t2, result.mShape2Face);
                }

                collector.AddHit(result);
            }

            static void CollideAxisAlignedBoxVsOccupancy(const CustomVolumeShape* volShape,
                                                         const JPH::BoxShape* boxShape,
                                                         JPH::Vec3Arg scale1,
                                                         JPH::Mat44Arg t1,
                                                         JPH::Mat44Arg t2,
                                                         const JPH::SubShapeIDCreator& creator1,
                                                         const JPH::SubShapeIDCreator& creator2,
                                                         const JPH::CollideShapeSettings& settings,
                                                         JPH::CollideShapeCollector& collector,
                                                         const JPH::ShapeFilter& filter,
                                                         const uint64_t* cols,
                                                         uint32_t sizeX,
                                                         uint32_t sizeY,
                                                         uint32_t sizeZ,
                                                         int32_t tileMinX,
                                                         int32_t tileMinY,
                                                         int32_t tileMinZ,
                                                         const JPH::Vec3& bMin,
                                                         const JPH::Vec3& bMax) noexcept
            {
                const float sep = settings.mMaxSeparationDistance;
                const bool collectFaces = (settings.mCollectFacesMode == JPH::ECollectFacesMode::CollectFaces);

                for (uint32_t dz = 0; dz < sizeZ && !collector.ShouldEarlyOut(); ++dz)
                {
                    const int32_t vz = tileMinZ + static_cast<int32_t>(dz);
                    const float z0 = static_cast<float>(vz);
                    const float z1 = z0 + 1.0f;
                    const float penPosZ = z1 - bMin.GetZ();
                    const float penNegZ = bMax.GetZ() - z0;
                    if (penPosZ < -sep || penNegZ < -sep)
                        continue;

                    for (uint32_t dx = 0; dx < sizeX && !collector.ShouldEarlyOut(); ++dx)
                    {
                        uint64_t c = cols[dz * sizeX + dx];
                        if (c == 0)
                            continue;

                        const int32_t vx = tileMinX + static_cast<int32_t>(dx);
                        const float x0 = static_cast<float>(vx);
                        const float x1 = x0 + 1.0f;
                        const float penPosX = x1 - bMin.GetX();
                        const float penNegX = bMax.GetX() - x0;
                        if (penPosX < -sep || penNegX < -sep)
                            continue;

                        while (c != 0 && !collector.ShouldEarlyOut())
                        {
                            const uint32_t dy = static_cast<uint32_t>(std::countr_zero(c));
                            c &= c - 1ULL;

                            const int32_t vy = tileMinY + static_cast<int32_t>(dy);
                            const float y0 = static_cast<float>(vy);
                            const float y1 = y0 + 1.0f;
                            const float penPosY = y1 - bMin.GetY();
                            const float penNegY = bMax.GetY() - y0;
                            if (penPosY < -sep || penNegY < -sep)
                                continue;

                            const float pens[6] = { penPosX, penNegX, penPosY, penNegY, penPosZ, penNegZ };
                            const bool blocked[6] = {
                                HasOccupancyBit(cols, sizeX, sizeY, sizeZ, static_cast<int32_t>(dx) + 1, static_cast<int32_t>(dy), static_cast<int32_t>(dz)),
                                HasOccupancyBit(cols, sizeX, sizeY, sizeZ, static_cast<int32_t>(dx) - 1, static_cast<int32_t>(dy), static_cast<int32_t>(dz)),
                                HasOccupancyBit(cols, sizeX, sizeY, sizeZ, static_cast<int32_t>(dx), static_cast<int32_t>(dy) + 1, static_cast<int32_t>(dz)),
                                HasOccupancyBit(cols, sizeX, sizeY, sizeZ, static_cast<int32_t>(dx), static_cast<int32_t>(dy) - 1, static_cast<int32_t>(dz)),
                                HasOccupancyBit(cols, sizeX, sizeY, sizeZ, static_cast<int32_t>(dx), static_cast<int32_t>(dy), static_cast<int32_t>(dz) + 1),
                                HasOccupancyBit(cols, sizeX, sizeY, sizeZ, static_cast<int32_t>(dx), static_cast<int32_t>(dy), static_cast<int32_t>(dz) - 1)
                            };

                            int bestAxis = -1;
                            float bestPen = 1e9f;
                            for (int a = 0; a < 6; ++a)
                            {
                                if (!blocked[a] && pens[a] < bestPen)
                                {
                                    bestPen = pens[a];
                                    bestAxis = a;
                                }
                            }
                            if (bestAxis < 0 || bestPen < -sep)
                                continue;

                            const JPH::SubShapeID subId2 = PushSubID(creator2, EncodeCellSubId(vx, vy, vz)).GetID();
                            if (!filter.ShouldCollide(volShape, subId2))
                                continue;

                            static constexpr float kAxisNormals[6][3] = {
                                {  1.0f,  0.0f,  0.0f },
                                { -1.0f,  0.0f,  0.0f },
                                {  0.0f,  1.0f,  0.0f },
                                {  0.0f, -1.0f,  0.0f },
                                {  0.0f,  0.0f,  1.0f },
                                {  0.0f,  0.0f, -1.0f }
                            };
                            const JPH::Vec3 localNormal(kAxisNormals[bestAxis][0], kAxisNormals[bestAxis][1], kAxisNormals[bestAxis][2]);

                            const float cx = 0.5f * (std::max(bMin.GetX(), x0) + std::min(bMax.GetX(), x1));
                            const float cy = 0.5f * (std::max(bMin.GetY(), y0) + std::min(bMax.GetY(), y1));
                            const float cz = 0.5f * (std::max(bMin.GetZ(), z0) + std::min(bMax.GetZ(), z1));

                            JPH::Vec3 p1(cx, cy, cz);
                            JPH::Vec3 p2(cx, cy, cz);
                            switch (bestAxis)
                            {
                                case 0: p1.SetX(bMin.GetX()); p2.SetX(x1); break;
                                case 1: p1.SetX(bMax.GetX()); p2.SetX(x0); break;
                                case 2: p1.SetY(bMin.GetY()); p2.SetY(y1); break;
                                case 3: p1.SetY(bMax.GetY()); p2.SetY(y0); break;
                                case 4: p1.SetZ(bMin.GetZ()); p2.SetZ(z1); break;
                                case 5: p1.SetZ(bMax.GetZ()); p2.SetZ(z0); break;
                            }

                            const JPH::Vec3 wP1 = t2 * p1;
                            const JPH::Vec3 wP2 = t2 * p2;
                            const JPH::Vec3 wPenAxis = t2.Multiply3x3(-localNormal);

                            JPH::CollideShapeResult result(
                                wP1,
                                wP2,
                                wPenAxis,
                                bestPen,
                                creator1.GetID(),
                                subId2,
                                JPH::TransformedShape::sGetBodyID(collector.GetContext()));

                            if (collectFaces)
                            {
                                const JPH::Vec3 dirInShape1 = t1.Multiply3x3Transposed(-wPenAxis) / scale1;
                                boxShape->GetSupportingFace(JPH::SubShapeID(), dirInShape1, scale1, t1, result.mShape1Face);
                                PopulateVoxelSupportingFace(vx, vy, vz, localNormal, t2, result.mShape2Face);
                            }

                            collector.AddHit(result);
                        }
                    }
                }
            }

            static void CollideOccupancyMergedBoxes(uint64_t* cols,
                                                    uint32_t sizeX,
                                                    uint32_t sizeY,
                                                    uint32_t sizeZ,
                                                    int32_t tileMinX,
                                                    int32_t tileMinY,
                                                    int32_t tileMinZ,
                                                    const JPH::Shape* shape1,
                                                    JPH::Vec3Arg scale1,
                                                    JPH::Vec3Arg scale2,
                                                    JPH::Vec3Arg absScale2,
                                                    JPH::Mat44Arg t1,
                                                    JPH::Mat44Arg t2,
                                                    const JPH::SubShapeIDCreator& creator1,
                                                    const JPH::SubShapeIDCreator& creator2,
                                                    const JPH::CollideShapeSettings& settings,
                                                    JPH::CollideShapeCollector& collector,
                                                    const JPH::ShapeFilter& filter) noexcept
            {
                (void)sizeY;
                for (uint32_t dz = 0; dz < sizeZ && !collector.ShouldEarlyOut(); ++dz)
                {
                    for (uint32_t dx = 0; dx < sizeX && !collector.ShouldEarlyOut(); ++dx)
                    {
                        uint64_t c = cols[dz * sizeX + dx];
                        while (c != 0)
                        {
                            const uint32_t y0 = static_cast<uint32_t>(std::countr_zero(c));
                            const uint32_t h  = static_cast<uint32_t>(std::countr_one(c >> y0));
                            const uint64_t yMask = (h == 64u) ? ~0ULL : (((1ULL << h) - 1ULL) << y0);

                            uint32_t dx1 = dx + 1u;
                            while (dx1 < sizeX && (cols[dz * sizeX + dx1] & yMask) == yMask)
                            {
                                cols[dz * sizeX + dx1] &= ~yMask;
                                ++dx1;
                            }

                            c &= ~yMask;

                            const float hx = std::max(0.5f * static_cast<float>(dx1 - dx) * absScale2.GetX(), 1e-4f);
                            const float hy = std::max(0.5f * static_cast<float>(h) * absScale2.GetY(), 1e-4f);
                            const float hz = std::max(0.5f * absScale2.GetZ(), 1e-4f);
                            const float minExt = std::min({ hx, hy, hz });
                            const float convexRadius = std::min(JPH::cDefaultConvexRadius, minExt * 0.25f);

                            JPH::BoxShape voxelBox(JPH::Vec3(hx, hy, hz), convexRadius);
                            voxelBox.SetEmbedded();

                            const JPH::Vec3 localCenter(
                                static_cast<float>(tileMinX) + 0.5f * static_cast<float>(dx + dx1),
                                static_cast<float>(tileMinY) + static_cast<float>(y0) + 0.5f * static_cast<float>(h),
                                static_cast<float>(tileMinZ) + static_cast<float>(dz) + 0.5f);
                            const JPH::Vec3 localPos = localCenter * scale2;
                            const JPH::Mat44 boxTransform = t2 * JPH::Mat44::sTranslation(localPos);
                            const JPH::SubShapeIDCreator subCreator2 = PushSubID(
                                creator2, EncodeCellSubId(tileMinX + static_cast<int32_t>(dx),
                                                          tileMinY + static_cast<int32_t>(y0),
                                                          tileMinZ + static_cast<int32_t>(dz)));

                            JPH::CollisionDispatch::sCollideShapeVsShape(
                                shape1,
                                &voxelBox,
                                scale1,
                                JPH::Vec3::sReplicate(1.0f),
                                t1,
                                boxTransform,
                                creator1,
                                subCreator2,
                                settings,
                                collector,
                                filter);
                        }
                    }
                }
            }

            static void sCollideShapeVsVolume(const JPH::Shape* inShape1,
                                              const JPH::Shape* inShape2,
                                              JPH::Vec3Arg inScale1,
                                              JPH::Vec3Arg inScale2,
                                              JPH::Mat44Arg inCenterOfMassTransform1,
                                              JPH::Mat44Arg inCenterOfMassTransform2,
                                              const JPH::SubShapeIDCreator& inSubShapeIDCreator1,
                                              const JPH::SubShapeIDCreator& inSubShapeIDCreator2,
                                              const JPH::CollideShapeSettings& inCollideShapeSettings,
                                              JPH::CollideShapeCollector& ioCollector,
                                              const JPH::ShapeFilter& inShapeFilter)
            {
                JPH_ASSERT(inShape2->GetSubType() == JPH::EShapeSubType::User1);
                const auto* volShape = static_cast<const CustomVolumeShape*>(inShape2);
                if (!volShape->m_provider || ioCollector.ShouldEarlyOut())
                    return;

                const JPH::Mat44 invT2 = inCenterOfMassTransform2.InversedRotationTranslation();
                const JPH::Mat44 t1In2 = invT2 * inCenterOfMassTransform1;
                JPH::AABox bounds1In2  = inShape1->GetWorldSpaceBounds(t1In2, inScale1);
                bounds1In2.ExpandBy(JPH::Vec3::sReplicate(inCollideShapeSettings.mMaxSeparationDistance + 1e-3f));

                const AABB queryBox = UnscaleBox(bounds1In2, inScale2);
                const int32_t minX = static_cast<int32_t>(std::floor(queryBox.min.x));
                const int32_t minY = static_cast<int32_t>(std::floor(queryBox.min.y));
                const int32_t minZ = static_cast<int32_t>(std::floor(queryBox.min.z));
                const int32_t maxX = static_cast<int32_t>(std::floor(queryBox.max.x));
                const int32_t maxY = static_cast<int32_t>(std::floor(queryBox.max.y));
                const int32_t maxZ = static_cast<int32_t>(std::floor(queryBox.max.z));
                if (maxX < minX || maxY < minY || maxZ < minZ)
                    return;

                const JPH::Vec3 absScale2 = inScale2.Abs();
                const bool unitVolumeScale = (std::fabs(inScale2.GetX() - 1.0f) < 1e-5f) &&
                                             (std::fabs(inScale2.GetY() - 1.0f) < 1e-5f) &&
                                             (std::fabs(inScale2.GetZ() - 1.0f) < 1e-5f);

                const JPH::EShapeSubType sub1 = inShape1->GetSubType();
                const bool isSphere = unitVolumeScale && (sub1 == JPH::EShapeSubType::Sphere);
                bool isUprightCapsule = false;
                bool isAlignedBox = false;
                float capRadius = 0.0f;
                float segMinY = 0.0f;
                float segMaxY = 0.0f;
                JPH::Vec3 aabbMin = JPH::Vec3::sZero();
                JPH::Vec3 aabbMax = JPH::Vec3::sZero();
                JPH::Vec3 center1In2 = t1In2.GetTranslation();

                if (unitVolumeScale && sub1 == JPH::EShapeSubType::Capsule)
                {
                    const auto* cap = static_cast<const JPH::CapsuleShape*>(inShape1);
                    const float uScale = std::fabs(inScale1.GetX());
                    const JPH::Vec3 halfCyl = t1In2.GetAxisY() * (cap->GetHalfHeightOfCylinder() * uScale);
                    if (std::fabs(halfCyl.GetX()) + std::fabs(halfCyl.GetZ()) < 1e-4f)
                    {
                        isUprightCapsule = true;
                        capRadius = cap->GetRadius() * uScale;
                        segMinY = center1In2.GetY() - std::fabs(halfCyl.GetY());
                        segMaxY = center1In2.GetY() + std::fabs(halfCyl.GetY());
                    }
                }
                else if (unitVolumeScale && sub1 == JPH::EShapeSubType::Box)
                {
                    const float rotDelta = std::fabs(t1In2(0, 0) - 1.0f)
                                         + std::fabs(t1In2(1, 1) - 1.0f)
                                         + std::fabs(t1In2(2, 2) - 1.0f);
                    if (rotDelta < 1e-4f)
                    {
                        const auto* boxShape = static_cast<const JPH::BoxShape*>(inShape1);
                        const JPH::Vec3 halfExt = boxShape->GetHalfExtent() * inScale1.Abs();
                        isAlignedBox = true;
                        aabbMin = center1In2 - halfExt;
                        aabbMax = center1In2 + halfExt;
                    }
                }

                uint64_t cols[kTileX * kTileZ];
                for (int32_t ty = minY; ty <= maxY && !ioCollector.ShouldEarlyOut(); ty += static_cast<int32_t>(kTileY))
                {
                    const uint32_t sizeY = static_cast<uint32_t>(std::min<int32_t>(static_cast<int32_t>(kTileY), maxY - ty + 1));
                    for (int32_t tz = minZ; tz <= maxZ && !ioCollector.ShouldEarlyOut(); tz += static_cast<int32_t>(kTileZ))
                    {
                        const uint32_t sizeZ = static_cast<uint32_t>(std::min<int32_t>(static_cast<int32_t>(kTileZ), maxZ - tz + 1));
                        for (int32_t tx = minX; tx <= maxX && !ioCollector.ShouldEarlyOut(); tx += static_cast<int32_t>(kTileX))
                        {
                            const uint32_t sizeX = static_cast<uint32_t>(std::min<int32_t>(static_cast<int32_t>(kTileX), maxX - tx + 1));
                            std::memset(cols, 0, static_cast<size_t>(sizeX) * sizeZ * sizeof(uint64_t));
                            if (!volShape->m_provider->QueryOccupancy(tx, ty, tz, sizeX, sizeY, sizeZ, cols))
                                continue;

                            if (isSphere)
                            {
                                const auto* sphere = static_cast<const JPH::SphereShape*>(inShape1);
                                const float r = sphere->GetRadius() * std::fabs(inScale1.GetX());
                                const float maxDist = r + inCollideShapeSettings.mMaxSeparationDistance;
                                const float maxDistSq = maxDist * maxDist;
                                const float cx = center1In2.GetX();
                                const float cy = center1In2.GetY();
                                const float cz = center1In2.GetZ();

                                for (uint32_t dz = 0; dz < sizeZ && !ioCollector.ShouldEarlyOut(); ++dz)
                                {
                                    const int32_t vz = tz + static_cast<int32_t>(dz);
                                    const float bz = std::clamp(cz, static_cast<float>(vz), static_cast<float>(vz + 1));
                                    const float ddz = cz - bz;
                                    const float ddz2 = ddz * ddz;
                                    if (ddz2 > maxDistSq)
                                        continue;

                                    for (uint32_t dx = 0; dx < sizeX && !ioCollector.ShouldEarlyOut(); ++dx)
                                    {
                                        uint64_t c = cols[dz * sizeX + dx];
                                        if (c == 0)
                                            continue;

                                        const int32_t vx = tx + static_cast<int32_t>(dx);
                                        const float bx = std::clamp(cx, static_cast<float>(vx), static_cast<float>(vx + 1));
                                        const float ddx = cx - bx;
                                        if (ddx * ddx + ddz2 > maxDistSq)
                                            continue;

                                        while (c != 0 && !ioCollector.ShouldEarlyOut())
                                        {
                                            const uint32_t dy = static_cast<uint32_t>(std::countr_zero(c));
                                            c &= c - 1ULL;
                                            const int32_t vy = ty + static_cast<int32_t>(dy);
                                            const float by = std::clamp(cy, static_cast<float>(vy), static_cast<float>(vy + 1));

                                            EmitSphereOrCapsuleVoxelHit(
                                                volShape, inShape1, inScale1,
                                                inCenterOfMassTransform1, inCenterOfMassTransform2,
                                                inSubShapeIDCreator1, inSubShapeIDCreator2,
                                                inCollideShapeSettings, ioCollector, inShapeFilter,
                                                cols, sizeX, sizeY, sizeZ,
                                                tx, ty, tz,
                                                static_cast<int32_t>(dx), static_cast<int32_t>(dy), static_cast<int32_t>(dz),
                                                cx, cy, cz,
                                                bx, by, bz,
                                                r, maxDistSq);
                                        }
                                    }
                                }
                            }
                            else if (isUprightCapsule)
                            {
                                const float maxDist = capRadius + inCollideShapeSettings.mMaxSeparationDistance;
                                const float maxDistSq = maxDist * maxDist;
                                const float cx = center1In2.GetX();
                                const float cz = center1In2.GetZ();

                                for (uint32_t dz = 0; dz < sizeZ && !ioCollector.ShouldEarlyOut(); ++dz)
                                {
                                    const int32_t vz = tz + static_cast<int32_t>(dz);
                                    const float bz = std::clamp(cz, static_cast<float>(vz), static_cast<float>(vz + 1));
                                    const float ddz = cz - bz;
                                    const float ddz2 = ddz * ddz;
                                    if (ddz2 > maxDistSq)
                                        continue;

                                    for (uint32_t dx = 0; dx < sizeX && !ioCollector.ShouldEarlyOut(); ++dx)
                                    {
                                        uint64_t c = cols[dz * sizeX + dx];
                                        if (c == 0)
                                            continue;

                                        const int32_t vx = tx + static_cast<int32_t>(dx);
                                        const float bx = std::clamp(cx, static_cast<float>(vx), static_cast<float>(vx + 1));
                                        const float ddx = cx - bx;
                                        if (ddx * ddx + ddz2 > maxDistSq)
                                            continue;

                                        while (c != 0 && !ioCollector.ShouldEarlyOut())
                                        {
                                            const uint32_t dy = static_cast<uint32_t>(std::countr_zero(c));
                                            c &= c - 1ULL;
                                            const int32_t vy = ty + static_cast<int32_t>(dy);
                                            const float vy0 = static_cast<float>(vy);
                                            const float vy1 = static_cast<float>(vy + 1);
                                            float sy, by;
                                            if (segMaxY < vy0)
                                            {
                                                sy = segMaxY;
                                                by = vy0;
                                            }
                                            else if (segMinY > vy1)
                                            {
                                                sy = segMinY;
                                                by = vy1;
                                            }
                                            else
                                            {
                                                sy = by = 0.5f * (std::max(segMinY, vy0) + std::min(segMaxY, vy1));
                                            }

                                            EmitSphereOrCapsuleVoxelHit(
                                                volShape, inShape1, inScale1,
                                                inCenterOfMassTransform1, inCenterOfMassTransform2,
                                                inSubShapeIDCreator1, inSubShapeIDCreator2,
                                                inCollideShapeSettings, ioCollector, inShapeFilter,
                                                cols, sizeX, sizeY, sizeZ,
                                                tx, ty, tz,
                                                static_cast<int32_t>(dx), static_cast<int32_t>(dy), static_cast<int32_t>(dz),
                                                cx, sy, cz,
                                                bx, by, bz,
                                                capRadius, maxDistSq);
                                        }
                                    }
                                }
                            }
                            else if (isAlignedBox)
                            {
                                CollideAxisAlignedBoxVsOccupancy(
                                    volShape,
                                    static_cast<const JPH::BoxShape*>(inShape1),
                                    inScale1,
                                    inCenterOfMassTransform1,
                                    inCenterOfMassTransform2,
                                    inSubShapeIDCreator1,
                                    inSubShapeIDCreator2,
                                    inCollideShapeSettings,
                                    ioCollector,
                                    inShapeFilter,
                                    cols, sizeX, sizeY, sizeZ,
                                    tx, ty, tz,
                                    aabbMin, aabbMax);
                            }
                            else
                            {
                                CollideOccupancyMergedBoxes(
                                    cols, sizeX, sizeY, sizeZ,
                                    tx, ty, tz,
                                    inShape1, inScale1, inScale2, absScale2,
                                    inCenterOfMassTransform1, inCenterOfMassTransform2,
                                    inSubShapeIDCreator1, inSubShapeIDCreator2,
                                    inCollideShapeSettings, ioCollector, inShapeFilter);
                            }
                        }
                    }
                }
            }

            static void sCastShapeVsVolume(const JPH::ShapeCast& inShapeCast,
                                           const JPH::ShapeCastSettings& inShapeCastSettings,
                                           const JPH::Shape* inShape,
                                           JPH::Vec3Arg inScale,
                                           const JPH::ShapeFilter& inShapeFilter,
                                           JPH::Mat44Arg inCenterOfMassTransform2,
                                           const JPH::SubShapeIDCreator& inSubShapeIDCreator1,
                                           const JPH::SubShapeIDCreator& inSubShapeIDCreator2,
                                           JPH::CastShapeCollector& ioCollector)
            {
                JPH_ASSERT(inShape->GetSubType() == JPH::EShapeSubType::User1);
                const auto* volShape = static_cast<const CustomVolumeShape*>(inShape);
                if (!volShape->m_provider || ioCollector.ShouldEarlyOut())
                    return;

                JPH::AABox sweptBounds = inShapeCast.mShapeWorldBounds;
                sweptBounds.Encapsulate(JPH::AABox(
                    inShapeCast.mShapeWorldBounds.mMin + inShapeCast.mDirection,
                    inShapeCast.mShapeWorldBounds.mMax + inShapeCast.mDirection));
                sweptBounds.ExpandBy(JPH::Vec3::sReplicate(1e-3f));

                const AABB queryBox = UnscaleBox(sweptBounds, inScale);
                const int32_t minX = static_cast<int32_t>(std::floor(queryBox.min.x));
                const int32_t minY = static_cast<int32_t>(std::floor(queryBox.min.y));
                const int32_t minZ = static_cast<int32_t>(std::floor(queryBox.min.z));
                const int32_t maxX = static_cast<int32_t>(std::floor(queryBox.max.x));
                const int32_t maxY = static_cast<int32_t>(std::floor(queryBox.max.y));
                const int32_t maxZ = static_cast<int32_t>(std::floor(queryBox.max.z));
                if (maxX < minX || maxY < minY || maxZ < minZ)
                    return;

                const JPH::Vec3 absScale2 = inScale.Abs();
                uint64_t cols[kTileX * kTileZ];
                for (int32_t ty = minY; ty <= maxY && !ioCollector.ShouldEarlyOut(); ty += static_cast<int32_t>(kTileY))
                {
                    const uint32_t sizeY = static_cast<uint32_t>(std::min<int32_t>(static_cast<int32_t>(kTileY), maxY - ty + 1));
                    for (int32_t tz = minZ; tz <= maxZ && !ioCollector.ShouldEarlyOut(); tz += static_cast<int32_t>(kTileZ))
                    {
                        const uint32_t sizeZ = static_cast<uint32_t>(std::min<int32_t>(static_cast<int32_t>(kTileZ), maxZ - tz + 1));
                        for (int32_t tx = minX; tx <= maxX && !ioCollector.ShouldEarlyOut(); tx += static_cast<int32_t>(kTileX))
                        {
                            const uint32_t sizeX = static_cast<uint32_t>(std::min<int32_t>(static_cast<int32_t>(kTileX), maxX - tx + 1));
                            std::memset(cols, 0, static_cast<size_t>(sizeX) * sizeZ * sizeof(uint64_t));
                            if (!volShape->m_provider->QueryOccupancy(tx, ty, tz, sizeX, sizeY, sizeZ, cols))
                                continue;

                            for (uint32_t dz = 0; dz < sizeZ && !ioCollector.ShouldEarlyOut(); ++dz)
                            {
                                for (uint32_t dx = 0; dx < sizeX && !ioCollector.ShouldEarlyOut(); ++dx)
                                {
                                    uint64_t c = cols[dz * sizeX + dx];
                                    while (c != 0 && !ioCollector.ShouldEarlyOut())
                                    {
                                        const uint32_t y0 = static_cast<uint32_t>(std::countr_zero(c));
                                        const uint32_t h  = static_cast<uint32_t>(std::countr_one(c >> y0));
                                        const uint64_t yMask = (h == 64u) ? ~0ULL : (((1ULL << h) - 1ULL) << y0);
                                        uint32_t dx1 = dx + 1u;
                                        while (dx1 < sizeX && (cols[dz * sizeX + dx1] & yMask) == yMask)
                                            ++dx1;
                                        uint32_t dz1 = dz + 1u;
                                        while (dz1 < sizeZ)
                                        {
                                            bool fullRow = true;
                                            for (uint32_t x = dx; x < dx1; ++x)
                                            {
                                                if ((cols[dz1 * sizeX + x] & yMask) != yMask) { fullRow = false; break; }
                                            }
                                            if (!fullRow) break;
                                            ++dz1;
                                        }
                                        for (uint32_t z = dz; z < dz1; ++z)
                                            for (uint32_t x = dx; x < dx1; ++x)
                                                cols[z * sizeX + x] &= ~yMask;
                                        c &= ~yMask;

                                        const float hx = std::max(0.5f * static_cast<float>(dx1 - dx) * absScale2.GetX(), 1e-4f);
                                        const float hy = std::max(0.5f * static_cast<float>(h) * absScale2.GetY(), 1e-4f);
                                        const float hz = std::max(0.5f * static_cast<float>(dz1 - dz) * absScale2.GetZ(), 1e-4f);
                                        const float convexRadius = std::min(JPH::cDefaultConvexRadius, std::min({ hx, hy, hz }) * 0.25f);

                                        JPH::BoxShape voxelBox(JPH::Vec3(hx, hy, hz), convexRadius);
                                        voxelBox.SetEmbedded();

                                        const JPH::Vec3 localCenter(
                                            static_cast<float>(tx) + 0.5f * static_cast<float>(dx + dx1),
                                            static_cast<float>(ty) + static_cast<float>(y0) + 0.5f * static_cast<float>(h),
                                            static_cast<float>(tz) + 0.5f * static_cast<float>(dz + dz1));
                                        const JPH::Vec3 localPos = localCenter * inScale;
                                        const JPH::ShapeCast localCast = inShapeCast.PostTranslated(-localPos);
                                        const JPH::Mat44 boxTransform = inCenterOfMassTransform2 * JPH::Mat44::sTranslation(localPos);
                                        const JPH::SubShapeIDCreator subCreator2 = PushSubID(
                                            inSubShapeIDCreator2,
                                            EncodeCellSubId(tx + static_cast<int32_t>(dx),
                                                            ty + static_cast<int32_t>(y0),
                                                            tz + static_cast<int32_t>(dz)));

                                        JPH::CollisionDispatch::sCastShapeVsShapeLocalSpace(
                                            localCast,
                                            inShapeCastSettings,
                                            &voxelBox,
                                            JPH::Vec3::sReplicate(1.0f),
                                            inShapeFilter,
                                            boxTransform,
                                            inSubShapeIDCreator1,
                                            subCreator2,
                                            ioCollector);
                                    }
                                }
                            }
                        }
                    }
                }
            }

            const ICustomVolumeCollider* m_provider = nullptr;
        };

        void RegisterCustomVolumeShape()
        {
            CustomVolumeShape::sRegister();
        }

        [[nodiscard]] inline JPH::BodyID ToJolt(BodyID id) noexcept
        {
            return JPH::BodyID(id.value);
        }

        [[nodiscard]] inline BodyID ToZero(const JPH::BodyID& id) noexcept
        {
            return BodyID{ id.GetIndexAndSequenceNumber() };
        }

        [[nodiscard]] inline JPH::EMotionType ToJolt(MotionType m) noexcept
        {
            switch (m)
            {
            case MotionType::Static:    return JPH::EMotionType::Static;
            case MotionType::Kinematic: return JPH::EMotionType::Kinematic;
            case MotionType::Dynamic:   return JPH::EMotionType::Dynamic;
            }
            return JPH::EMotionType::Dynamic;
        }

        [[nodiscard]] inline MotionType ToZero(JPH::EMotionType m) noexcept
        {
            switch (m)
            {
            case JPH::EMotionType::Static:    return MotionType::Static;
            case JPH::EMotionType::Kinematic: return MotionType::Kinematic;
            case JPH::EMotionType::Dynamic:   return MotionType::Dynamic;
            }
            return MotionType::Dynamic;
        }

        [[nodiscard]] inline JPH::ObjectLayer ToJoltLayer(PhysicsLayer layer) noexcept
        {
            const uint8_t idx = static_cast<uint8_t>(layer);
            if (idx < kMaxObjectLayers)
                return static_cast<JPH::ObjectLayer>(idx);
            return static_cast<JPH::ObjectLayer>(ObjectLayer::DYNAMIC);
        }

        // Broadphase & Object Layer Filters

        namespace BPLayers
        {
            inline constexpr JPH::BroadPhaseLayer NON_MOVING(0);
            inline constexpr JPH::BroadPhaseLayer MOVING(1);
            inline constexpr JPH::BroadPhaseLayer TRIGGER(2);
            inline constexpr JPH::uint            NUM_LAYERS = 3;
        }

        [[nodiscard]] constexpr LayerMask BroadPhaseBucketMask(JPH::BroadPhaseLayer bpLayer) noexcept
        {
            if (bpLayer == BPLayers::NON_MOVING)
                return MakeMask(ObjectLayer::STATIC);
            if (bpLayer == BPLayers::TRIGGER)
                return MakeMask(ObjectLayer::TRIGGER);
            return MakeMask(ObjectLayer::DYNAMIC,
                            ObjectLayer::KINEMATIC,
                            ObjectLayer::PROJECTILE,
                            ObjectLayer::RAGDOLL);
        }

        class ZeroBPLayerInterface final : public JPH::BroadPhaseLayerInterface
        {
        public:
            ZeroBPLayerInterface()
            {
                m_objectToBP[static_cast<size_t>(ObjectLayer::STATIC)]     = BPLayers::NON_MOVING;
                m_objectToBP[static_cast<size_t>(ObjectLayer::DYNAMIC)]    = BPLayers::MOVING;
                m_objectToBP[static_cast<size_t>(ObjectLayer::KINEMATIC)]  = BPLayers::MOVING;
                m_objectToBP[static_cast<size_t>(ObjectLayer::PROJECTILE)] = BPLayers::MOVING;
                m_objectToBP[static_cast<size_t>(ObjectLayer::TRIGGER)]    = BPLayers::TRIGGER;
                m_objectToBP[static_cast<size_t>(ObjectLayer::RAGDOLL)]    = BPLayers::MOVING;
            }

            JPH::uint GetNumBroadPhaseLayers() const override
            {
                return BPLayers::NUM_LAYERS;
            }

            JPH::BroadPhaseLayer GetBroadPhaseLayer(JPH::ObjectLayer inLayer) const override
            {
                const size_t idx = static_cast<size_t>(inLayer);
                if (idx < kMaxObjectLayers)
                    return m_objectToBP[idx];
                return BPLayers::MOVING;
            }

#if defined(JPH_EXTERNAL_PROFILE) || defined(JPH_PROFILE_ENABLED)
            const char* GetBroadPhaseLayerName(JPH::BroadPhaseLayer inLayer) const override
            {
                switch (static_cast<JPH::BroadPhaseLayer::Type>(inLayer))
                {
                case 0:  return "NON_MOVING";
                case 1:  return "MOVING";
                case 2:  return "TRIGGER";
                default: return "UNKNOWN";
                }
            }
#endif

        private:
            std::array<JPH::BroadPhaseLayer, kMaxObjectLayers> m_objectToBP{};
        };

        class ZeroObjectLayerPairFilter final : public JPH::ObjectLayerPairFilter
        {
        public:
            void Configure(const std::array<LayerConfig, kMaxObjectLayers>& layers) noexcept
            {
                for (size_t i = 0; i < kMaxObjectLayers; ++i)
                    m_collisionMasks[i] = layers[i].collidesWith;
            }

            bool ShouldCollide(JPH::ObjectLayer inObject1, JPH::ObjectLayer inObject2) const override
            {
                const size_t i1 = static_cast<size_t>(inObject1);
                const size_t i2 = static_cast<size_t>(inObject2);
                if (i1 >= kMaxObjectLayers || i2 >= kMaxObjectLayers)
                    return false;

                return (m_collisionMasks[i1] & (1u << i2)) != 0 ||
                       (m_collisionMasks[i2] & (1u << i1)) != 0;
            }

        private:
            std::array<LayerMask, kMaxObjectLayers> m_collisionMasks{};
        };

        class ZeroObjectVsBPLayerFilter final : public JPH::ObjectVsBroadPhaseLayerFilter
        {
        public:
            void Configure(const std::array<LayerConfig, kMaxObjectLayers>& layers) noexcept
            {
                for (size_t i = 0; i < kMaxObjectLayers; ++i)
                    m_collisionMasks[i] = layers[i].collidesWith;
            }

            bool ShouldCollide(JPH::ObjectLayer inLayer1, JPH::BroadPhaseLayer inLayer2) const override
            {
                const size_t idx = static_cast<size_t>(inLayer1);
                if (idx >= kMaxObjectLayers)
                    return false;

                return (m_collisionMasks[idx] & BroadPhaseBucketMask(inLayer2)) != 0;
            }

        private:
            std::array<LayerMask, kMaxObjectLayers> m_collisionMasks{};
        };

        // Spatial query filters (stack-allocated, zero heap allocations)
        class LayerMaskBPFilter final : public JPH::BroadPhaseLayerFilter
        {
        public:
            explicit LayerMaskBPFilter(LayerMask mask) noexcept : m_mask(mask) {}

            bool ShouldCollide(JPH::BroadPhaseLayer inLayer) const override
            {
                return (m_mask & BroadPhaseBucketMask(inLayer)) != 0;
            }

        private:
            LayerMask m_mask;
        };

        class LayerMaskObjectFilter final : public JPH::ObjectLayerFilter
        {
        public:
            explicit LayerMaskObjectFilter(LayerMask mask) noexcept : m_mask(mask) {}

            bool ShouldCollide(JPH::ObjectLayer inLayer) const override
            {
                const uint32_t idx = static_cast<uint32_t>(inLayer);
                if (idx >= kMaxObjectLayers)
                    return false;
                return (m_mask & (1u << idx)) != 0;
            }

        private:
            LayerMask m_mask;
        };

        // Generational ShapeID storage

        constexpr uint32_t kShapeIndexBits = 20;
        constexpr uint32_t kShapeIndexMask = (1u << kShapeIndexBits) - 1u;
        constexpr uint32_t kShapeGenMask   = 0xFFFu; // 12 bits; 0xFFF reserved with UINT32_MAX

        struct ShapeSlot
        {
            JPH::RefConst<JPH::Shape> shape;
            uint32_t                  generation = 1;
            uint32_t                  nextFree   = UINT32_MAX;
        };

        [[nodiscard]] constexpr ShapeID PackShapeID(uint32_t idx, uint32_t gen) noexcept
        {
            return ShapeID{ ((gen & kShapeGenMask) << kShapeIndexBits) | (idx & kShapeIndexMask) };
        }

        [[nodiscard]] constexpr uint32_t ShapeSlotIndex(ShapeID id) noexcept
        {
            return id.value & kShapeIndexMask;
        }

        [[nodiscard]] constexpr uint32_t ShapeSlotGen(ShapeID id) noexcept
        {
            return (id.value >> kShapeIndexBits) & kShapeGenMask;
        }

        // Fast body index -> Entity & sensor cache for O(1) ContactRemoved resolution
        // without touching body locks during callbacks.
        struct BodyEntityEntry
        {
            uint32_t   bodyIdRaw = UINT32_MAX;
            Entity     entity    = Invalid;
            bool       isSensor  = false;
            MotionType motion    = MotionType::Static;
            bool       isAdded   = false;
        };
        static_assert(sizeof(BodyEntityEntry) == 24);

        // Lock-free atomic-indexed ContactListener

        class ZeroContactListener final : public JPH::ContactListener
        {
        public:
            void Reserve(uint32_t capacity, bool assertOnOverflow = true)
            {
                m_events.resize(capacity);
                m_assertOnOverflow = assertOnOverflow;
                m_writeIndex.store(0, std::memory_order_relaxed);
                m_dropped.store(0, std::memory_order_relaxed);
                m_committedCount = 0;
            }

            void EndStep() noexcept
            {
                const uint32_t written = m_writeIndex.load(std::memory_order_acquire);
                m_committedCount = std::min<uint32_t>(written, static_cast<uint32_t>(m_events.size()));
            }

            void Clear() noexcept
            {
                m_writeIndex.store(0, std::memory_order_relaxed);
                m_dropped.store(0, std::memory_order_relaxed);
                m_committedCount = 0;
            }

            void SetBodyEntityCache(const std::vector<BodyEntityEntry>* cache) noexcept
            {
                m_bodyCache = cache;
            }

            [[nodiscard]] std::span<const ContactEvent> Events() const noexcept
            {
                return { m_events.data(), m_committedCount };
            }

            [[nodiscard]] uint32_t DroppedCount() const noexcept
            {
                return m_dropped.load(std::memory_order_relaxed);
            }

            void OnContactAdded(const JPH::Body& inBody1,
                                const JPH::Body& inBody2,
                                const JPH::ContactManifold& inManifold,
                                JPH::ContactSettings& /*ioSettings*/) override
            {
                const bool isTrigger = inBody1.IsSensor() || inBody2.IsSensor();
                RecordManifoldEvent(inBody1, inBody2, inManifold,
                    isTrigger ? ContactType::TriggerEnter : ContactType::Added);
            }

            void OnContactPersisted(const JPH::Body& inBody1,
                                    const JPH::Body& inBody2,
                                    const JPH::ContactManifold& inManifold,
                                    JPH::ContactSettings& /*ioSettings*/) override
            {
                RecordManifoldEvent(inBody1, inBody2, inManifold, ContactType::Persisted);
            }

            void OnContactRemoved(const JPH::SubShapeIDPair& inSubShapePair) override
            {
                ContactEvent ev;
                ev.a = ToZero(inSubShapePair.GetBody1ID());
                ev.b = ToZero(inSubShapePair.GetBody2ID());

                bool isTrigger = false;
                if (m_bodyCache)
                {
                    const uint32_t idx1 = inSubShapePair.GetBody1ID().GetIndex();
                    const uint32_t idx2 = inSubShapePair.GetBody2ID().GetIndex();
                    if (idx1 < m_bodyCache->size())
                    {
                        const BodyEntityEntry& e1 = (*m_bodyCache)[idx1];
                        if (e1.bodyIdRaw == ev.a.value)
                        {
                            ev.entityA = e1.entity;
                            isTrigger = isTrigger || e1.isSensor;
                        }
                    }
                    if (idx2 < m_bodyCache->size())
                    {
                        const BodyEntityEntry& e2 = (*m_bodyCache)[idx2];
                        if (e2.bodyIdRaw == ev.b.value)
                        {
                            ev.entityB = e2.entity;
                            isTrigger = isTrigger || e2.isSensor;
                        }
                    }
                }

                ev.type = isTrigger ? ContactType::TriggerExit : ContactType::Removed;
                PushEvent(ev);
            }

        private:
            void RecordManifoldEvent(const JPH::Body& inBody1,
                                     const JPH::Body& inBody2,
                                     const JPH::ContactManifold& inManifold,
                                     ContactType type) noexcept
            {
                ContactEvent ev;
                ev.a           = ToZero(inBody1.GetID());
                ev.b           = ToZero(inBody2.GetID());
                ev.entityA     = static_cast<Entity>(inBody1.GetUserData());
                ev.entityB     = static_cast<Entity>(inBody2.GetUserData());
                ev.normal      = ToZero(inManifold.mWorldSpaceNormal);
                ev.penetration = inManifold.mPenetrationDepth;
                ev.type        = type;

                if (!inManifold.mRelativeContactPointsOn1.empty())
                    ev.point = ToZeroR(inManifold.GetWorldSpaceContactPointOn1(0));
                else
                    ev.point = ToZeroR(inManifold.mBaseOffset);

                PushEvent(ev);
            }

            void PushEvent(const ContactEvent& ev) noexcept
            {
                const uint32_t idx = m_writeIndex.fetch_add(1, std::memory_order_relaxed);
                if (idx >= static_cast<uint32_t>(m_events.size()))
                {
                    m_dropped.fetch_add(1, std::memory_order_relaxed);
                    if (m_assertOnOverflow)
                    {
                        ZERO_CORE_ASSERT(false, "PhysicsWorld ContactEvent buffer overflow");
                    }
                    return;
                }
                m_events[idx] = ev;
            }

            std::vector<ContactEvent>           m_events;
            std::atomic<uint32_t>               m_writeIndex{ 0 };
            std::atomic<uint32_t>               m_dropped{ 0 };
            uint32_t                            m_committedCount   = 0;
            bool                                m_assertOnOverflow = true;
            const std::vector<BodyEntityEntry>* m_bodyCache        = nullptr;
        };

        // Zero-allocation Spatial Query Collectors

        class ZeroCastRayAllCollector final : public JPH::CastRayCollector
        {
        public:
            explicit ZeroCastRayAllCollector(std::span<HitResult> outHits) noexcept
                : m_hits(outHits)
            {
            }

            void AddHit(const JPH::RayCastResult& inResult) override
            {
                const uint32_t cap = static_cast<uint32_t>(m_hits.size());
                if (cap == 0)
                {
                    ForceEarlyOut();
                    return;
                }

                if (m_count < cap)
                {
                    HitResult& dst = m_hits[m_count++];
                    dst.bodyId     = ToZero(inResult.mBodyID);
                    dst.fraction   = inResult.mFraction;
                    dst.subShapeId = inResult.mSubShapeID2.GetValue();

                    if (m_count == cap)
                    {
                        float maxFrac = 0.0f;
                        for (uint32_t i = 0; i < cap; ++i)
                            maxFrac = std::max(maxFrac, m_hits[i].fraction);
                        UpdateEarlyOutFraction(maxFrac);
                    }
                    return;
                }

                // Buffer full: replace furthest hit if this hit is closer
                uint32_t maxIdx  = 0;
                float    maxFrac = m_hits[0].fraction;
                for (uint32_t i = 1; i < cap; ++i)
                {
                    if (m_hits[i].fraction > maxFrac)
                    {
                        maxFrac = m_hits[i].fraction;
                        maxIdx  = i;
                    }
                }

                if (inResult.mFraction < maxFrac)
                {
                    m_hits[maxIdx].bodyId     = ToZero(inResult.mBodyID);
                    m_hits[maxIdx].fraction   = inResult.mFraction;
                    m_hits[maxIdx].subShapeId = inResult.mSubShapeID2.GetValue();

                    float newMax = 0.0f;
                    for (uint32_t i = 0; i < cap; ++i)
                        newMax = std::max(newMax, m_hits[i].fraction);
                    UpdateEarlyOutFraction(newMax);
                }
            }

            [[nodiscard]] uint32_t Count() const noexcept { return m_count; }

        private:
            std::span<HitResult> m_hits;
            uint32_t             m_count = 0;
        };

        class ZeroOverlapCollector final : public JPH::CollideShapeCollector
        {
        public:
            explicit ZeroOverlapCollector(std::span<BodyID> outBodies) noexcept
                : m_out(outBodies)
            {
            }

            void AddHit(const JPH::CollideShapeResult& inResult) override
            {
                const BodyID id = ToZero(inResult.mBodyID2);
                for (uint32_t i = 0; i < m_count; ++i)
                {
                    if (m_out[i] == id)
                        return;
                }

                if (m_count < static_cast<uint32_t>(m_out.size()))
                {
                    m_out[m_count++] = id;
                    if (m_count >= static_cast<uint32_t>(m_out.size()))
                        ForceEarlyOut();
                }
                else
                {
                    ForceEarlyOut();
                }
            }

            [[nodiscard]] uint32_t Count() const noexcept { return m_count; }

        private:
            std::span<BodyID> m_out;
            uint32_t          m_count = 0;
        };
    }


    struct PhysicsWorld::Impl
    {
        bool initialized = false;
        bool joltAcquired = false;

        PhysicsWorldConfig config{};

        ZeroBPLayerInterface        bpInterface;
        ZeroObjectVsBPLayerFilter   objVsBpFilter;
        ZeroObjectLayerPairFilter   objPairFilter;
        ZeroContactListener         contactListener;

        std::unique_ptr<JPH::TempAllocatorImpl> tempAllocator;
        std::unique_ptr<JoltJobSystemAdapter>   jobSystem;
        JPH::PhysicsSystem                      physicsSystem;

        // Pre-allocated shape slot table (generational)
        std::vector<ShapeSlot>                  shapes;
        uint32_t                                freeShapeHead = UINT32_MAX;

        // Cached default 1x1x1 unit box shape (half-extents 0.5)
        JPH::RefConst<JPH::Shape>               defaultBoxShape;

        // Pre-allocated body index -> Entity/Sensor cache
        std::vector<BodyEntityEntry>            bodyEntityCache;

        uint32_t                                addedStaticCount             = 0;
        uint32_t                                addedDynamicOrKinematicCount = 0;
        bool                                    broadPhaseDirty              = false;
        const ICustomSpatialProvider*           customSpatialProvider        = nullptr;

        ~Impl()
        {
            Shutdown();
        }

        bool Init(const PhysicsWorldConfig& cfg)
        {
            if (initialized)
                Shutdown();

            AcquireJoltGlobal();
            joltAcquired = true;

            config = cfg;
            if (config.maxBodies == 0) config.maxBodies = 1024;
            if (config.maxBodyPairs == 0) config.maxBodyPairs = 1024;
            if (config.maxContactConstraints == 0) config.maxContactConstraints = 1024;
            if (config.tempAllocatorBytes == 0) config.tempAllocatorBytes = 4u * 1024u * 1024u;
            if (config.maxContactEvents == 0) config.maxContactEvents = 1024;
            if (config.maxJobs == 0) config.maxJobs = 2048;
            if (config.maxJobBarriers == 0) config.maxJobBarriers = 16;

            objPairFilter.Configure(config.layers);
            objVsBpFilter.Configure(config.layers);

            tempAllocator = std::make_unique<JPH::TempAllocatorImpl>(config.tempAllocatorBytes);
            jobSystem     = std::make_unique<JoltJobSystemAdapter>(
                BlockingThreadPool::Get(),
                config.maxJobs,
                config.maxJobBarriers);

            physicsSystem.Init(
                config.maxBodies,
                config.numBodyMutexes,
                config.maxBodyPairs,
                config.maxContactConstraints,
                bpInterface,
                objVsBpFilter,
                objPairFilter);

            physicsSystem.SetGravity(ToJolt(config.gravity));

            bodyEntityCache.assign(config.maxBodies, BodyEntityEntry{});
            addedStaticCount             = 0;
            addedDynamicOrKinematicCount = 0;
            broadPhaseDirty              = false;
            contactListener.Reserve(config.maxContactEvents, config.assertOnContactOverflow);
            contactListener.SetBodyEntityCache(&bodyEntityCache);
            physicsSystem.SetContactListener(&contactListener);

            shapes.clear();
            shapes.reserve(config.maxShapes);
            freeShapeHead = UINT32_MAX;

            // Pre-build a reusable default unit box shape
            {
                JPH::BoxShapeSettings boxSettings(JPH::Vec3(0.5f, 0.5f, 0.5f), 0.05f);
                JPH::ShapeSettings::ShapeResult res = boxSettings.Create();
                if (res.IsValid())
                    defaultBoxShape = res.Get();
            }

            initialized = true;
            return true;
        }

        void Shutdown()
        {
            if (!initialized && !joltAcquired)
                return;

            if (initialized)
            {
                physicsSystem.SetContactListener(nullptr);

                // Destroy any remaining bodies in Jolt
                const uint32_t bodyCount = physicsSystem.GetNumBodies();
                if (bodyCount > 0)
                {
                    JPH::BodyIDVector allBodies;
                    physicsSystem.GetBodies(allBodies);
                    if (!allBodies.empty())
                    {
                        auto& bi = physicsSystem.GetBodyInterfaceNoLock();
                        constexpr size_t kBatch = 128;
                        JPH::BodyID toRemove[kBatch];
                        size_t i = 0;
                        while (i < allBodies.size())
                        {
                            size_t remCount = 0;
                            const size_t end = std::min(allBodies.size(), i + kBatch);
                            for (size_t k = i; k < end; ++k)
                            {
                                if (bi.IsAdded(allBodies[k]))
                                    toRemove[remCount++] = allBodies[k];
                            }
                            if (remCount > 0)
                                bi.RemoveBodies(toRemove, static_cast<int>(remCount));
                            bi.DestroyBodies(allBodies.data() + i, static_cast<int>(end - i));
                            i = end;
                        }
                    }
                }

                defaultBoxShape = nullptr;
                shapes.clear();
                freeShapeHead = UINT32_MAX;
                bodyEntityCache.clear();
                addedStaticCount             = 0;
                addedDynamicOrKinematicCount = 0;
                broadPhaseDirty              = false;
                customSpatialProvider        = nullptr;
                contactListener.SetBodyEntityCache(nullptr);
                contactListener.Clear();

                jobSystem.reset();
                tempAllocator.reset();
                initialized = false;
            }

            if (joltAcquired)
            {
                ReleaseJoltGlobal();
                joltAcquired = false;
            }
        }

        ShapeID RegisterShape(JPH::RefConst<JPH::Shape> shape)
        {
            if (!shape)
                return InvalidShapeID;

            if (freeShapeHead != UINT32_MAX)
            {
                const uint32_t idx = freeShapeHead;
                ShapeSlot& slot = shapes[idx];
                freeShapeHead = slot.nextFree;
                slot.nextFree = UINT32_MAX;
                slot.shape    = std::move(shape);
                return PackShapeID(idx, slot.generation);
            }

            if (shapes.size() >= kShapeIndexMask)
                return InvalidShapeID;

            const uint32_t idx = static_cast<uint32_t>(shapes.size());
            shapes.push_back(ShapeSlot{ std::move(shape), 1u, UINT32_MAX });
            return PackShapeID(idx, 1u);
        }

        const JPH::Shape* ResolveShape(ShapeID id) const noexcept
        {
            if (id.IsInvalid())
                return nullptr;

            const uint32_t idx = ShapeSlotIndex(id);
            const uint32_t gen = ShapeSlotGen(id);
            if (idx >= shapes.size())
                return nullptr;

            const ShapeSlot& slot = shapes[idx];
            if (slot.generation != gen || !slot.shape)
                return nullptr;

            return slot.shape.GetPtr();
        }

        JPH::RefConst<JPH::Shape> ResolveOrCreateFallbackShape(const BodyDesc& desc) const
        {
            if (const JPH::Shape* s = ResolveShape(desc.shape))
                return JPH::RefConst<JPH::Shape>(s);

            const float hx = std::max(std::fabs(desc.fallbackHalfExtents.x * desc.scale.x), 1e-3f);
            const float hy = std::max(std::fabs(desc.fallbackHalfExtents.y * desc.scale.y), 1e-3f);
            const float hz = std::max(std::fabs(desc.fallbackHalfExtents.z * desc.scale.z), 1e-3f);

            if (std::fabs(hx - 0.5f) < 1e-5f &&
                std::fabs(hy - 0.5f) < 1e-5f &&
                std::fabs(hz - 0.5f) < 1e-5f &&
                defaultBoxShape)
            {
                return defaultBoxShape;
            }

            const float minExt = std::min({ hx, hy, hz });
            const float convex = std::min(0.05f, minExt * 0.5f);
            JPH::BoxShapeSettings settings(JPH::Vec3(hx, hy, hz), convex);
            JPH::ShapeSettings::ShapeResult res = settings.Create();
            return res.IsValid() ? res.Get() : defaultBoxShape;
        }

        bool BuildCreationSettings(const BodyDesc& desc, JPH::BodyCreationSettings& outSettings) const
        {
            JPH::RefConst<JPH::Shape> shape = ResolveOrCreateFallbackShape(desc);
            if (!shape)
                return false;

            outSettings = JPH::BodyCreationSettings(
                shape.GetPtr(),
                ToJoltR(desc.position),
                ToJolt(desc.rotation),
                ToJolt(desc.motion),
                ToJoltLayer(desc.layer));

            outSettings.mRestitution    = desc.restitution;
            outSettings.mFriction       = desc.friction;
            outSettings.mLinearDamping  = desc.linearDamping;
            outSettings.mAngularDamping = desc.angularDamping;
            outSettings.mGravityFactor  = desc.gravityFactor;
            outSettings.mIsSensor       = desc.isSensor;
            outSettings.mAllowSleeping  = desc.allowSleeping;
            outSettings.mUserData       = static_cast<JPH::uint64>(desc.userData);
            outSettings.mLinearVelocity = ToJolt(desc.linearVelocity);
            outSettings.mAngularVelocity = ToJolt(desc.angularVelocity);

            const uint8_t dofBits = static_cast<uint8_t>(desc.allowedDOFs) & 0x3Fu;
            outSettings.mAllowedDOFs = (dofBits != 0)
                ? static_cast<JPH::EAllowedDOFs>(dofBits)
                : JPH::EAllowedDOFs::All;

            if (desc.motion == MotionType::Dynamic && desc.mass > 0.0f)
            {
                outSettings.mOverrideMassProperties = JPH::EOverrideMassProperties::CalculateInertia;
                outSettings.mMassPropertiesOverride.mMass = desc.mass;
            }

            return true;
        }

        void RecordBodyCache(const JPH::BodyID& jphId,
                             Entity userData,
                             bool isSensor,
                             MotionType motion,
                             bool isAdded) noexcept
        {
            const uint32_t idx = jphId.GetIndex();
            if (idx < bodyEntityCache.size())
            {
                bodyEntityCache[idx].bodyIdRaw = jphId.GetIndexAndSequenceNumber();
                bodyEntityCache[idx].entity    = userData;
                bodyEntityCache[idx].isSensor  = isSensor;
                bodyEntityCache[idx].motion    = motion;
                bodyEntityCache[idx].isAdded   = isAdded;
            }
        }

        void OnBodyAddedToWorld(const JPH::BodyID& jphId) noexcept
        {
            const uint32_t idx = jphId.GetIndex();
            if (idx < bodyEntityCache.size() &&
                bodyEntityCache[idx].bodyIdRaw == jphId.GetIndexAndSequenceNumber() &&
                !bodyEntityCache[idx].isAdded)
            {
                bodyEntityCache[idx].isAdded = true;
                if (bodyEntityCache[idx].motion == MotionType::Static)
                    ++addedStaticCount;
                else
                    ++addedDynamicOrKinematicCount;
                broadPhaseDirty = true;
            }
        }

        void OnBodyRemovedFromWorld(const JPH::BodyID& jphId) noexcept
        {
            const uint32_t idx = jphId.GetIndex();
            if (idx < bodyEntityCache.size() &&
                bodyEntityCache[idx].bodyIdRaw == jphId.GetIndexAndSequenceNumber() &&
                bodyEntityCache[idx].isAdded)
            {
                bodyEntityCache[idx].isAdded = false;
                if (bodyEntityCache[idx].motion == MotionType::Static)
                {
                    ZERO_CORE_ASSERT(addedStaticCount > 0, "addedStaticCount underflow");
                    if (addedStaticCount > 0)
                        --addedStaticCount;
                }
                else
                {
                    ZERO_CORE_ASSERT(addedDynamicOrKinematicCount > 0, "addedDynamicOrKinematicCount underflow");
                    if (addedDynamicOrKinematicCount > 0)
                        --addedDynamicOrKinematicCount;
                }
                broadPhaseDirty = (addedStaticCount + addedDynamicOrKinematicCount) > 0;
            }
        }

        void ClearBodyCache(const JPH::BodyID& jphId) noexcept
        {
            const uint32_t idx = jphId.GetIndex();
            if (idx < bodyEntityCache.size() &&
                bodyEntityCache[idx].bodyIdRaw == jphId.GetIndexAndSequenceNumber())
            {
                bodyEntityCache[idx] = BodyEntityEntry{};
            }
        }
    };

    // PhysicsWorld Public API

    PhysicsWorld::PhysicsWorld()
        : m_impl(std::make_unique<Impl>())
    {
    }

    PhysicsWorld::~PhysicsWorld() = default;

    PhysicsWorld::PhysicsWorld(PhysicsWorld&&) noexcept = default;
    PhysicsWorld& PhysicsWorld::operator=(PhysicsWorld&&) noexcept = default;

    bool PhysicsWorld::Init(const PhysicsWorldConfig& config)
    {
        if (!m_impl)
            m_impl = std::make_unique<Impl>();
        return m_impl->Init(config);
    }

    void PhysicsWorld::Shutdown()
    {
        if (m_impl)
            m_impl->Shutdown();
    }

    bool PhysicsWorld::IsInitialized() const noexcept
    {
        return m_impl && m_impl->initialized;
    }

    void PhysicsWorld::Step(float fixedDt, int collisionSteps)
    {
        if (!IsInitialized() || fixedDt <= 0.0f || collisionSteps <= 0)
            return;

        m_impl->physicsSystem.Update(
            fixedDt,
            collisionSteps,
            m_impl->tempAllocator.get(),
            m_impl->jobSystem.get());
        m_impl->contactListener.EndStep();
        m_impl->broadPhaseDirty = false;
    }

    void PhysicsWorld::OptimizeBroadPhase()
    {
        if (!IsInitialized())
            return;
        m_impl->physicsSystem.OptimizeBroadPhase();
        m_impl->broadPhaseDirty = false;
    }

    void PhysicsWorld::SetGravity(const Vec3& gravity) noexcept
    {
        if (!IsInitialized())
            return;
        m_impl->config.gravity = gravity;
        m_impl->physicsSystem.SetGravity(ToJolt(gravity));
    }

    Vec3 PhysicsWorld::GetGravity() const noexcept
    {
        if (!IsInitialized())
            return Vec3{ 0.0f, -9.81f, 0.0f };
        return ToZero(m_impl->physicsSystem.GetGravity());
    }

    // Shape API

    ShapeID PhysicsWorld::CreateBoxShape(const Vec3& halfExtents, float convexRadius)
    {
        if (!IsInitialized())
            return InvalidShapeID;

        const float hx = std::max(std::fabs(halfExtents.x), 1e-3f);
        const float hy = std::max(std::fabs(halfExtents.y), 1e-3f);
        const float hz = std::max(std::fabs(halfExtents.z), 1e-3f);
        const float minExt = std::min({ hx, hy, hz });
        const float clampedRadius = std::clamp(convexRadius, 0.0f, minExt * 0.5f);

        JPH::BoxShapeSettings settings(JPH::Vec3(hx, hy, hz), clampedRadius);
        JPH::ShapeSettings::ShapeResult res = settings.Create();
        if (!res.IsValid())
        {
            ZERO_CORE_ERROR("CreateBoxShape failed: {}", res.GetError().c_str());
            return InvalidShapeID;
        }
        return m_impl->RegisterShape(res.Get());
    }

    ShapeID PhysicsWorld::CreateSphereShape(float radius)
    {
        if (!IsInitialized())
            return InvalidShapeID;

        const float r = std::max(radius, 1e-3f);
        JPH::SphereShapeSettings settings(r);
        JPH::ShapeSettings::ShapeResult res = settings.Create();
        if (!res.IsValid())
        {
            ZERO_CORE_ERROR("CreateSphereShape failed: {}", res.GetError().c_str());
            return InvalidShapeID;
        }
        return m_impl->RegisterShape(res.Get());
    }

    ShapeID PhysicsWorld::CreateCapsuleShape(float halfHeightOfCylinder, float radius)
    {
        if (!IsInitialized())
            return InvalidShapeID;

        const float hh = std::max(halfHeightOfCylinder, 1e-3f);
        const float r  = std::max(radius, 1e-3f);
        JPH::CapsuleShapeSettings settings(hh, r);
        JPH::ShapeSettings::ShapeResult res = settings.Create();
        if (!res.IsValid())
        {
            ZERO_CORE_ERROR("CreateCapsuleShape failed: {}", res.GetError().c_str());
            return InvalidShapeID;
        }
        return m_impl->RegisterShape(res.Get());
    }

    ShapeID PhysicsWorld::CreateMeshShape(std::span<const Vec3> vertices,
                                          std::span<const uint32_t> indices)
    {
        if (!IsInitialized() || vertices.empty() || indices.size() < 3 || (indices.size() % 3) != 0)
            return InvalidShapeID;

        JPH::VertexList jphVerts;
        jphVerts.reserve(vertices.size());
        for (const Vec3& v : vertices)
            jphVerts.emplace_back(v.x, v.y, v.z);

        JPH::IndexedTriangleList jphTris;
        const size_t triCount = indices.size() / 3;
        jphTris.reserve(triCount);
        for (size_t i = 0; i < triCount; ++i)
        {
            const uint32_t i0 = indices[i * 3 + 0];
            const uint32_t i1 = indices[i * 3 + 1];
            const uint32_t i2 = indices[i * 3 + 2];
            if (i0 >= vertices.size() || i1 >= vertices.size() || i2 >= vertices.size())
                return InvalidShapeID;
            jphTris.emplace_back(i0, i1, i2);
        }

        JPH::MeshShapeSettings settings(std::move(jphVerts), std::move(jphTris));
        JPH::ShapeSettings::ShapeResult res = settings.Create();
        if (!res.IsValid())
        {
            ZERO_CORE_ERROR("CreateMeshShape failed: {}", res.GetError().c_str());
            return InvalidShapeID;
        }
        return m_impl->RegisterShape(res.Get());
    }

    ShapeID PhysicsWorld::CreateCompoundShape(std::span<const CompoundSubShape> subShapes,
                                              bool mutableCompound)
    {
        if (!IsInitialized() || subShapes.empty())
            return InvalidShapeID;

        if (mutableCompound)
        {
            JPH::MutableCompoundShapeSettings settings;
            for (const auto& sub : subShapes)
            {
                const JPH::Shape* s = m_impl->ResolveShape(sub.shape);
                if (!s)
                    return InvalidShapeID;
                settings.AddShape(ToJolt(sub.position), ToJolt(sub.rotation), s);
            }
            JPH::ShapeSettings::ShapeResult res = settings.Create();
            if (!res.IsValid())
            {
                ZERO_CORE_ERROR("CreateCompoundShape (mutable) failed: {}", res.GetError().c_str());
                return InvalidShapeID;
            }
            return m_impl->RegisterShape(res.Get());
        }
        else
        {
            JPH::StaticCompoundShapeSettings settings;
            for (const auto& sub : subShapes)
            {
                const JPH::Shape* s = m_impl->ResolveShape(sub.shape);
                if (!s)
                    return InvalidShapeID;
                settings.AddShape(ToJolt(sub.position), ToJolt(sub.rotation), s);
            }
            JPH::ShapeSettings::ShapeResult res = settings.Create();
            if (!res.IsValid())
            {
                ZERO_CORE_ERROR("CreateCompoundShape (static) failed: {}", res.GetError().c_str());
                return InvalidShapeID;
            }
            return m_impl->RegisterShape(res.Get());
        }
    }

    ShapeID PhysicsWorld::CreateCustomVolumeShape(const ICustomVolumeCollider* provider)
    {
        if (!IsInitialized() || !provider)
            return InvalidShapeID;

        JPH::RefConst<JPH::Shape> shape = new CustomVolumeShape(provider);
        return m_impl->RegisterShape(std::move(shape));
    }

    void PhysicsWorld::DestroyShape(ShapeID shape)
    {
        if (!IsInitialized() || shape.IsInvalid())
            return;

        const uint32_t idx = ShapeSlotIndex(shape);
        const uint32_t gen = ShapeSlotGen(shape);
        if (idx >= m_impl->shapes.size())
            return;

        ShapeSlot& slot = m_impl->shapes[idx];
        if (slot.generation != gen || !slot.shape)
            return;

        slot.shape = nullptr;
        ++slot.generation;
        if (slot.generation == 0 || slot.generation >= kShapeGenMask)
            slot.generation = 1;
        slot.nextFree         = m_impl->freeShapeHead;
        m_impl->freeShapeHead = idx;
    }

    bool PhysicsWorld::IsShapeValid(ShapeID shape) const noexcept
    {
        return IsInitialized() && m_impl->ResolveShape(shape) != nullptr;
    }

    // -------------------------------------------------------------------------
    // Body Lifecycle & Batch Helpers
    // -------------------------------------------------------------------------

    BodyID PhysicsWorld::CreateBody(const BodyDesc& desc, bool addToWorld)
    {
        if (!IsInitialized())
            return InvalidBodyID;

        JPH::BodyCreationSettings settings;
        if (!m_impl->BuildCreationSettings(desc, settings))
            return InvalidBodyID;

        JPH::BodyInterface& bi = m_impl->physicsSystem.GetBodyInterface();
        JPH::Body* body = bi.CreateBody(settings);
        if (!body)
            return InvalidBodyID;

        const JPH::BodyID jphId = body->GetID();
        m_impl->RecordBodyCache(jphId, desc.userData, desc.isSensor, desc.motion, false);

        if (addToWorld)
        {
            const JPH::EActivation act =
                (desc.startActivated && desc.motion != MotionType::Static)
                    ? JPH::EActivation::Activate
                    : JPH::EActivation::DontActivate;
            bi.AddBody(jphId, act);
            m_impl->OnBodyAddedToWorld(jphId);
        }

        return ToZero(jphId);
    }

    void PhysicsWorld::DestroyBody(BodyID id)
    {
        if (!IsInitialized() || id.IsInvalid())
            return;

        const JPH::BodyID jphId = ToJolt(id);
        if (!IsBodyValid(id))
            return;

        JPH::BodyInterface& bi = m_impl->physicsSystem.GetBodyInterface();
        if (bi.IsAdded(jphId))
        {
            bi.RemoveBody(jphId);
            m_impl->OnBodyRemovedFromWorld(jphId);
        }

        m_impl->ClearBodyCache(jphId);
        bi.DestroyBody(jphId);
    }

    void PhysicsWorld::AddBody(BodyID id, bool activate)
    {
        if (!IsInitialized() || id.IsInvalid() || !IsBodyValid(id))
            return;

        const JPH::BodyID jphId = ToJolt(id);
        JPH::BodyInterface& bi  = m_impl->physicsSystem.GetBodyInterface();
        if (!bi.IsAdded(jphId))
        {
            bi.AddBody(jphId, activate ? JPH::EActivation::Activate : JPH::EActivation::DontActivate);
            m_impl->OnBodyAddedToWorld(jphId);
        }
    }

    void PhysicsWorld::RemoveBody(BodyID id)
    {
        if (!IsInitialized() || id.IsInvalid() || !IsBodyValid(id))
            return;

        const JPH::BodyID jphId = ToJolt(id);
        JPH::BodyInterface& bi  = m_impl->physicsSystem.GetBodyInterface();
        if (bi.IsAdded(jphId))
        {
            bi.RemoveBody(jphId);
            m_impl->OnBodyRemovedFromWorld(jphId);
        }
    }

    uint32_t PhysicsWorld::CreateBodies(std::span<const BodyDesc> descs,
                                        std::span<BodyID> outIds,
                                        bool activate)
    {
        if (!IsInitialized() || descs.empty() || outIds.size() < descs.size())
            return 0;

        constexpr size_t kBatchSize = 128;
        JPH::BodyID jphBatch[kBatchSize];

        JPH::BodyInterface& bi = m_impl->physicsSystem.GetBodyInterface();
        uint32_t totalCreated  = 0;

        size_t offset = 0;
        while (offset < descs.size())
        {
            const size_t chunkEnd = std::min(descs.size(), offset + kBatchSize);
            int validCount = 0;

            for (size_t i = offset; i < chunkEnd; ++i)
            {
                outIds[i] = InvalidBodyID;

                JPH::BodyCreationSettings settings;
                if (!m_impl->BuildCreationSettings(descs[i], settings))
                    continue;

                JPH::Body* body = bi.CreateBody(settings);
                if (!body)
                    continue;

                const JPH::BodyID jphId = body->GetID();
                m_impl->RecordBodyCache(jphId, descs[i].userData, descs[i].isSensor, descs[i].motion, false);

                outIds[i]              = ToZero(jphId);
                jphBatch[validCount++] = jphId;
            }

            if (validCount > 0)
            {
                const JPH::BroadPhase::AddState addState = bi.AddBodiesPrepare(jphBatch, validCount);
                bi.AddBodiesFinalize(
                    jphBatch,
                    validCount,
                    addState,
                    activate ? JPH::EActivation::Activate : JPH::EActivation::DontActivate);
                for (int k = 0; k < validCount; ++k)
                    m_impl->OnBodyAddedToWorld(jphBatch[k]);
                totalCreated += static_cast<uint32_t>(validCount);
            }

            offset = chunkEnd;
        }

        return totalCreated;
    }

    void PhysicsWorld::AddBodies(std::span<const BodyID> ids, bool activate)
    {
        if (!IsInitialized() || ids.empty())
            return;

        constexpr size_t kBatchSize = 128;
        JPH::BodyID jphBatch[kBatchSize];

        JPH::BodyInterface& bi = m_impl->physicsSystem.GetBodyInterface();
        size_t offset = 0;
        while (offset < ids.size())
        {
            const size_t chunkEnd = std::min(ids.size(), offset + kBatchSize);
            int validCount = 0;
            for (size_t i = offset; i < chunkEnd; ++i)
            {
                if (ids[i].IsInvalid()) continue;
                const JPH::BodyID jphId = ToJolt(ids[i]);
                if (IsBodyValid(ids[i]) && !bi.IsAdded(jphId))
                    jphBatch[validCount++] = jphId;
            }

            if (validCount > 0)
            {
                const JPH::BroadPhase::AddState addState = bi.AddBodiesPrepare(jphBatch, validCount);
                bi.AddBodiesFinalize(
                    jphBatch,
                    validCount,
                    addState,
                    activate ? JPH::EActivation::Activate : JPH::EActivation::DontActivate);
                for (int k = 0; k < validCount; ++k)
                    m_impl->OnBodyAddedToWorld(jphBatch[k]);
            }
            offset = chunkEnd;
        }
    }

    void PhysicsWorld::RemoveBodies(std::span<const BodyID> ids)
    {
        if (!IsInitialized() || ids.empty())
            return;

        constexpr size_t kBatchSize = 128;
        JPH::BodyID jphBatch[kBatchSize];

        JPH::BodyInterface& bi = m_impl->physicsSystem.GetBodyInterface();
        size_t offset = 0;
        while (offset < ids.size())
        {
            const size_t chunkEnd = std::min(ids.size(), offset + kBatchSize);
            int validCount = 0;
            for (size_t i = offset; i < chunkEnd; ++i)
            {
                if (ids[i].IsInvalid()) continue;
                const JPH::BodyID jphId = ToJolt(ids[i]);
                if (IsBodyValid(ids[i]) && bi.IsAdded(jphId))
                    jphBatch[validCount++] = jphId;
            }
            if (validCount > 0)
            {
                bi.RemoveBodies(jphBatch, validCount);
                for (int k = 0; k < validCount; ++k)
                    m_impl->OnBodyRemovedFromWorld(jphBatch[k]);
            }

            offset = chunkEnd;
        }
    }

    void PhysicsWorld::DestroyBodies(std::span<const BodyID> ids)
    {
        if (!IsInitialized() || ids.empty())
            return;

        constexpr size_t kBatchSize = 128;
        JPH::BodyID toRemove[kBatchSize];
        JPH::BodyID toDestroy[kBatchSize];

        JPH::BodyInterface& bi = m_impl->physicsSystem.GetBodyInterface();
        size_t offset = 0;
        while (offset < ids.size())
        {
            const size_t chunkEnd = std::min(ids.size(), offset + kBatchSize);
            int removeCount  = 0;
            int destroyCount = 0;

            for (size_t i = offset; i < chunkEnd; ++i)
            {
                if (ids[i].IsInvalid() || !IsBodyValid(ids[i]))
                    continue;

                const JPH::BodyID jphId = ToJolt(ids[i]);
                if (bi.IsAdded(jphId))
                {
                    toRemove[removeCount++] = jphId;
                    m_impl->OnBodyRemovedFromWorld(jphId);
                }

                m_impl->ClearBodyCache(jphId);
                toDestroy[destroyCount++] = jphId;
            }

            if (removeCount > 0)
                bi.RemoveBodies(toRemove, removeCount);
            if (destroyCount > 0)
                bi.DestroyBodies(toDestroy, destroyCount);

            offset = chunkEnd;
        }
    }

    // Body State & Manipulation
    
    void PhysicsWorld::SetPositionAndRotation(BodyID id,
                                              const RVec3& position,
                                              const Quat& rotation,
                                              bool activate)
    {
        if (!IsInitialized() || id.IsInvalid())
            return;

        const JPH::BodyID jphId = ToJolt(id);
        m_impl->physicsSystem.GetBodyInterface().SetPositionAndRotation(
            jphId,
            ToJoltR(position),
            ToJolt(rotation),
            activate ? JPH::EActivation::Activate : JPH::EActivation::DontActivate);

        const uint32_t idx = jphId.GetIndex();
        if (idx < m_impl->bodyEntityCache.size() &&
            m_impl->bodyEntityCache[idx].bodyIdRaw == id.value &&
            m_impl->bodyEntityCache[idx].isAdded)
        {
            m_impl->broadPhaseDirty = true;
        }
    }

    void PhysicsWorld::MoveKinematic(BodyID id,
                                     const RVec3& targetPosition,
                                     const Quat& targetRotation,
                                     float fixedDt)
    {
        if (!IsInitialized() || id.IsInvalid())
            return;

        if (fixedDt <= 0.0f)
        {
            SetPositionAndRotation(id, targetPosition, targetRotation, true);
            return;
        }

        m_impl->physicsSystem.GetBodyInterface().MoveKinematic(
            ToJolt(id),
            ToJoltR(targetPosition),
            ToJolt(targetRotation),
            fixedDt);
    }

    void PhysicsWorld::SetLinearVelocity(BodyID id, const Vec3& velocity)
    {
        if (!IsInitialized() || id.IsInvalid())
            return;
        m_impl->physicsSystem.GetBodyInterface().SetLinearVelocity(ToJolt(id), ToJolt(velocity));
    }

    void PhysicsWorld::SetAngularVelocity(BodyID id, const Vec3& angularVelocity)
    {
        if (!IsInitialized() || id.IsInvalid())
            return;
        m_impl->physicsSystem.GetBodyInterface().SetAngularVelocity(ToJolt(id), ToJolt(angularVelocity));
    }

    void PhysicsWorld::AddForce(BodyID id, const Vec3& force)
    {
        if (!IsInitialized() || id.IsInvalid())
            return;
        m_impl->physicsSystem.GetBodyInterface().AddForce(ToJolt(id), ToJolt(force));
    }

    void PhysicsWorld::AddImpulse(BodyID id, const Vec3& impulse)
    {
        if (!IsInitialized() || id.IsInvalid())
            return;
        m_impl->physicsSystem.GetBodyInterface().AddImpulse(ToJolt(id), ToJolt(impulse));
    }

    void PhysicsWorld::SetGravityFactor(BodyID id, float factor)
    {
        if (!IsInitialized() || id.IsInvalid())
            return;
        m_impl->physicsSystem.GetBodyInterface().SetGravityFactor(ToJolt(id), factor);
    }

    void PhysicsWorld::ActivateBody(BodyID id)
    {
        if (!IsInitialized() || id.IsInvalid())
            return;
        m_impl->physicsSystem.GetBodyInterface().ActivateBody(ToJolt(id));
    }

    bool PhysicsWorld::IsBodyValid(BodyID id) const noexcept
    {
        if (!IsInitialized() || id.IsInvalid())
            return false;

        const JPH::BodyID jphId = ToJolt(id);
        const uint32_t idx = jphId.GetIndex();
        if (idx >= m_impl->bodyEntityCache.size())
            return false;

        // Fast-path check against our tracked body cache before locking
        if (m_impl->bodyEntityCache[idx].bodyIdRaw != id.value)
            return false;

        JPH::BodyLockRead lock(m_impl->physicsSystem.GetBodyLockInterface(), jphId);
        return lock.Succeeded();
    }

    bool PhysicsWorld::IsBodyActive(BodyID id) const noexcept
    {
        if (!IsInitialized() || id.IsInvalid())
            return false;
        return m_impl->physicsSystem.GetBodyInterface().IsActive(ToJolt(id));
    }

    MotionType PhysicsWorld::GetMotionType(BodyID id) const noexcept
    {
        if (!IsInitialized() || id.IsInvalid())
            return MotionType::Static;
        return ToZero(m_impl->physicsSystem.GetBodyInterface().GetMotionType(ToJolt(id)));
    }

    RVec3 PhysicsWorld::GetPosition(BodyID id) const noexcept
    {
        if (!IsInitialized() || id.IsInvalid())
            return RVec3{};
        return ToZeroR(m_impl->physicsSystem.GetBodyInterface().GetPosition(ToJolt(id)));
    }

    Quat PhysicsWorld::GetRotation(BodyID id) const noexcept
    {
        if (!IsInitialized() || id.IsInvalid())
            return Quat::Identity();
        return ToZero(m_impl->physicsSystem.GetBodyInterface().GetRotation(ToJolt(id)));
    }

    Vec3 PhysicsWorld::GetLinearVelocity(BodyID id) const noexcept
    {
        if (!IsInitialized() || id.IsInvalid())
            return Vec3{};
        return ToZero(m_impl->physicsSystem.GetBodyInterface().GetLinearVelocity(ToJolt(id)));
    }

    Vec3 PhysicsWorld::GetAngularVelocity(BodyID id) const noexcept
    {
        if (!IsInitialized() || id.IsInvalid())
            return Vec3{};
        return ToZero(m_impl->physicsSystem.GetBodyInterface().GetAngularVelocity(ToJolt(id)));
    }

    Entity PhysicsWorld::GetUserData(BodyID id) const noexcept
    {
        if (!IsInitialized() || id.IsInvalid())
            return Invalid;
        return static_cast<Entity>(m_impl->physicsSystem.GetBodyInterface().GetUserData(ToJolt(id)));
    }

    void PhysicsWorld::SetUserData(BodyID id, Entity entity) noexcept
    {
        if (!IsInitialized() || id.IsInvalid())
            return;

        const JPH::BodyID jphId = ToJolt(id);
        m_impl->physicsSystem.GetBodyInterface().SetUserData(jphId, static_cast<JPH::uint64>(entity));
        const uint32_t idx = jphId.GetIndex();
        if (idx < m_impl->bodyEntityCache.size() &&
            m_impl->bodyEntityCache[idx].bodyIdRaw == id.value)
        {
            m_impl->bodyEntityCache[idx].entity = entity;
        }
    }

    uint32_t PhysicsWorld::GetBodyCount() const noexcept
    {
        if (!IsInitialized())
            return 0;
        return static_cast<uint32_t>(m_impl->physicsSystem.GetNumBodies());
    }

    uint32_t PhysicsWorld::GetActiveBodyCount() const noexcept
    {
        if (!IsInitialized())
            return 0;
        return m_impl->physicsSystem.GetNumActiveBodies(JPH::EBodyType::RigidBody);
    }

    uint32_t PhysicsWorld::GetSimulatableBodyCount() const noexcept
    {
        if (!IsInitialized())
            return 0;
        return m_impl->addedDynamicOrKinematicCount;
    }

    bool PhysicsWorld::IsBroadPhaseDirty() const noexcept
    {
        if (!IsInitialized())
            return false;
        return m_impl->broadPhaseDirty;
    }

    MotionType PhysicsWorld::GetBodyMotionType(BodyID id) const noexcept
    {
        if (!IsInitialized() || id.IsInvalid())
            return MotionType::Static;

        const uint32_t idx = ToJolt(id).GetIndex();
        if (idx < m_impl->bodyEntityCache.size() &&
            m_impl->bodyEntityCache[idx].bodyIdRaw == id.value)
        {
            return m_impl->bodyEntityCache[idx].motion;
        }
        return MotionType::Static;
    }

    void PhysicsWorld::SetCustomSpatialProvider(const ICustomSpatialProvider* provider) noexcept
    {
        if (m_impl)
            m_impl->customSpatialProvider = provider;
    }

    const ICustomSpatialProvider* PhysicsWorld::GetCustomSpatialProvider() const noexcept
    {
        return m_impl ? m_impl->customSpatialProvider : nullptr;
    }

    uint32_t PhysicsWorld::ReadActiveDynamicBodies(uint32_t& inOutCursor,
                                                   std::span<ActiveBodyState> outStates) const noexcept
    {
        if (!IsInitialized() || outStates.empty())
            return 0;

        const uint32_t totalActive = m_impl->physicsSystem.GetNumActiveBodies(JPH::EBodyType::RigidBody);
        if (inOutCursor >= totalActive)
            return 0;

        const JPH::BodyID* activeIds =
            m_impl->physicsSystem.GetActiveBodiesUnsafe(JPH::EBodyType::RigidBody);
        if (!activeIds)
        {
            inOutCursor = totalActive;
            return 0;
        }

        const auto& lockInterface = m_impl->physicsSystem.GetBodyLockInterfaceNoLock();
        const uint32_t capacity   = static_cast<uint32_t>(outStates.size());
        uint32_t written          = 0;

        while (inOutCursor < totalActive && written < capacity)
        {
            const JPH::BodyID jphId = activeIds[inOutCursor++];
            JPH::BodyLockRead lock(lockInterface, jphId);
            if (!lock.Succeeded())
                continue;

            const JPH::Body& body = lock.GetBody();
            if (!body.IsDynamic())
                continue;

            ActiveBodyState& dst = outStates[written++];
            dst.bodyId           = ToZero(jphId);
            dst.entity           = static_cast<Entity>(body.GetUserData());
            dst.position         = ToZeroR(body.GetPosition());
            dst.rotation         = ToZero(body.GetRotation());
            dst.linearVelocity   = ToZero(body.GetLinearVelocity());
            dst.angularVelocity  = ToZero(body.GetAngularVelocity());
            dst.motion           = MotionType::Dynamic;
        }

        return written;
    }

    // Zero-Allocation Spatial Queries

    bool PhysicsWorld::Raycast(const RVec3& origin,
                               const Vec3& dir,
                               float maxDist,
                               LayerMask layerMask,
                               HitResult& outHit) const noexcept
    {
        if (!IsInitialized() || maxDist <= 0.0f)
            return false;

        const float lenSq = dir.LengthSquared();
        if (lenSq < 1e-12f)
            return false;

        const Vec3 normDir = dir / std::sqrt(lenSq);
        const JPH::RRayCast ray(ToJoltR(origin), ToJolt(normDir * maxDist));

        JPH::RayCastResult hit;
        const LayerMaskBPFilter     bpFilter(layerMask);
        const LayerMaskObjectFilter objFilter(layerMask);

        const auto& nq = m_impl->physicsSystem.GetNarrowPhaseQuery();
        if (!nq.CastRay(ray, hit, bpFilter, objFilter))
            return false;

        const JPH::RVec3 hitPos = ray.GetPointOnRay(hit.mFraction);
        outHit.bodyId     = ToZero(hit.mBodyID);
        outHit.fraction   = hit.mFraction;
        outHit.distance   = hit.mFraction * maxDist;
        outHit.position   = ToZeroR(hitPos);
        outHit.subShapeId = hit.mSubShapeID2.GetValue();
        outHit.entity     = Invalid;
        outHit.normal     = Vec3{ 0.0f, 1.0f, 0.0f };

        JPH::BodyLockRead lock(m_impl->physicsSystem.GetBodyLockInterface(), hit.mBodyID);
        if (lock.Succeeded())
        {
            const JPH::Body& body = lock.GetBody();
            outHit.entity = static_cast<Entity>(body.GetUserData());
            outHit.normal = ToZero(body.GetWorldSpaceSurfaceNormal(hit.mSubShapeID2, hitPos));
        }

        return true;
    }

    bool PhysicsWorld::RaycastCombined(const RVec3& origin,
                                       const Vec3& dir,
                                       float maxDist,
                                       LayerMask layerMask,
                                       HitResult& outHit) const noexcept
    {
        if (!IsInitialized() || maxDist <= 0.0f)
            return false;

        const float lenSq = dir.LengthSquared();
        if (lenSq < 1e-12f)
            return false;

        bool hasHit = Raycast(origin, dir, maxDist, layerMask, outHit);
        if (m_impl->customSpatialProvider)
        {
            const Vec3 normDir = dir / std::sqrt(lenSq);
            CustomSpatialHit customHit{};
            if (m_impl->customSpatialProvider->Raycast(origin, normDir, maxDist, layerMask, customHit))
            {
                if (!hasHit || customHit.fraction < outHit.fraction)
                {
                    outHit.bodyId     = InvalidBodyID;
                    outHit.entity     = customHit.entity;
                    outHit.position   = customHit.position;
                    outHit.normal     = customHit.normal;
                    outHit.fraction   = customHit.fraction;
                    outHit.distance   = (customHit.distance > 0.0f)
                        ? customHit.distance
                        : (customHit.fraction * maxDist);
                    outHit.subShapeId = customHit.subShapeId;
                    hasHit = true;
                }
            }
        }
        return hasHit;
    }

    uint32_t PhysicsWorld::RaycastAll(const RVec3& origin,
                                      const Vec3& dir,
                                      float maxDist,
                                      LayerMask layerMask,
                                      std::span<HitResult> outHits) const noexcept
    {
        if (!IsInitialized() || maxDist <= 0.0f || outHits.empty())
            return 0;

        const float lenSq = dir.LengthSquared();
        if (lenSq < 1e-12f)
            return 0;

        const Vec3 normDir = dir / std::sqrt(lenSq);
        const JPH::RRayCast ray(ToJoltR(origin), ToJolt(normDir * maxDist));

        JPH::RayCastSettings raySettings;
        ZeroCastRayAllCollector collector(outHits);
        const LayerMaskBPFilter     bpFilter(layerMask);
        const LayerMaskObjectFilter objFilter(layerMask);

        m_impl->physicsSystem.GetNarrowPhaseQuery().CastRay(
            ray, raySettings, collector, bpFilter, objFilter);

        const uint32_t hitCount = collector.Count();
        if (hitCount == 0)
            return 0;

        std::sort(outHits.begin(), outHits.begin() + hitCount,
            [](const HitResult& a, const HitResult& b) {
                return a.fraction < b.fraction;
            });

        const auto& lockInterface = m_impl->physicsSystem.GetBodyLockInterface();
        for (uint32_t i = 0; i < hitCount; ++i)
        {
            HitResult& h = outHits[i];
            const JPH::RVec3 hitPos = ray.GetPointOnRay(h.fraction);
            h.position = ToZeroR(hitPos);
            h.distance = h.fraction * maxDist;
            h.entity   = Invalid;
            h.normal   = Vec3{ 0.0f, 1.0f, 0.0f };

            const JPH::BodyID jphId = ToJolt(h.bodyId);
            JPH::BodyLockRead lock(lockInterface, jphId);
            if (lock.Succeeded())
            {
                const JPH::Body& body = lock.GetBody();
                h.entity = static_cast<Entity>(body.GetUserData());
                JPH::SubShapeID subId;
                subId.SetValue(h.subShapeId);
                h.normal = ToZero(body.GetWorldSpaceSurfaceNormal(subId, hitPos));
            }
        }

        return hitCount;
    }

    uint32_t PhysicsWorld::OverlapSphere(const RVec3& center,
                                         float radius,
                                         LayerMask layerMask,
                                         std::span<BodyID> outBodies) const noexcept
    {
        if (!IsInitialized() || radius <= 0.0f || outBodies.empty())
            return 0;

        JPH::SphereShape sphere(std::max(radius, 1e-4f));
        sphere.SetEmbedded();

        const JPH::RVec3 baseOffset = ToJoltR(center);
        const JPH::RMat44 transform = JPH::RMat44::sTranslation(baseOffset);

        JPH::CollideShapeSettings settings;
        ZeroOverlapCollector collector(outBodies);
        const LayerMaskBPFilter     bpFilter(layerMask);
        const LayerMaskObjectFilter objFilter(layerMask);

        m_impl->physicsSystem.GetNarrowPhaseQuery().CollideShape(
            &sphere,
            JPH::Vec3::sReplicate(1.0f),
            transform,
            settings,
            baseOffset,
            collector,
            bpFilter,
            objFilter);

        return collector.Count();
    }

    uint32_t PhysicsWorld::OverlapBox(const RVec3& center,
                                      const Vec3& halfExtents,
                                      const Quat& rotation,
                                      LayerMask layerMask,
                                      std::span<BodyID> outBodies) const noexcept
    {
        if (!IsInitialized() || outBodies.empty())
            return 0;

        const float hx = std::max(std::fabs(halfExtents.x), 1e-3f);
        const float hy = std::max(std::fabs(halfExtents.y), 1e-3f);
        const float hz = std::max(std::fabs(halfExtents.z), 1e-3f);
        const float minExt = std::min({ hx, hy, hz });
        const float convex = std::min(0.05f, minExt * 0.5f);

        JPH::BoxShape box(JPH::Vec3(hx, hy, hz), convex);
        box.SetEmbedded();

        const JPH::RVec3 baseOffset = ToJoltR(center);
        const JPH::RMat44 transform = JPH::RMat44::sRotationTranslation(ToJolt(rotation), baseOffset);

        JPH::CollideShapeSettings settings;
        ZeroOverlapCollector collector(outBodies);
        const LayerMaskBPFilter     bpFilter(layerMask);
        const LayerMaskObjectFilter objFilter(layerMask);

        m_impl->physicsSystem.GetNarrowPhaseQuery().CollideShape(
            &box,
            JPH::Vec3::sReplicate(1.0f),
            transform,
            settings,
            baseOffset,
            collector,
            bpFilter,
            objFilter);

        return collector.Count();
    }

    // Zero-Allocation Contact Events

    std::span<const ContactEvent> PhysicsWorld::GetContactEvents() const noexcept
    {
        if (!IsInitialized())
            return {};
        return m_impl->contactListener.Events();
    }

    uint32_t PhysicsWorld::GetDroppedContactEventCount() const noexcept
    {
        if (!IsInitialized())
            return 0;
        return m_impl->contactListener.DroppedCount();
    }

    void PhysicsWorld::ClearContactEvents() noexcept
    {
        if (!IsInitialized())
            return;
        m_impl->contactListener.Clear();
    }

    // Deterministic Rollback State / Restore (JPH::EStateRecorderState::All:
    // global state, bodies, contact cache / warm-starting impulses, constraints)
    
    namespace
    {
        class FixedBufferStateRecorder final : public JPH::StateRecorder
        {
        public:
            explicit FixedBufferStateRecorder(std::span<uint8_t> writeBuf) noexcept
                : m_writeBuf(writeBuf.data())
                , m_capacity(writeBuf.size())
            {
            }

            explicit FixedBufferStateRecorder(std::span<const uint8_t> readBuf) noexcept
                : m_readBuf(readBuf.data())
                , m_size(readBuf.size())
            {
            }

            void WriteBytes(const void* inData, size_t inNumBytes) override
            {
                if (inNumBytes == 0)
                    return;
                if (m_failed || !m_writeBuf || inNumBytes > (m_capacity - m_writePos))
                {
                    m_failed = true;
                    return;
                }
                std::memcpy(m_writeBuf + m_writePos, inData, inNumBytes);
                m_writePos += inNumBytes;
            }

            void ReadBytes(void* outData, size_t inNumBytes) override
            {
                if (inNumBytes == 0)
                    return;
                if (m_failed || !m_readBuf || inNumBytes > (m_size - m_readPos))
                {
                    m_eof    = true;
                    m_failed = true;
                    return;
                }
                if (IsValidating())
                {
                    if (std::memcmp(outData, m_readBuf + m_readPos, inNumBytes) != 0)
                    {
                        m_failed = true;
                    }
                }
                std::memcpy(outData, m_readBuf + m_readPos, inNumBytes);
                m_readPos += inNumBytes;
            }

            bool IsEOF() const override { return m_eof; }
            bool IsFailed() const override { return m_failed; }

            [[nodiscard]] size_t GetBytesWritten() const noexcept { return m_writePos; }

        private:
            uint8_t*       m_writeBuf{ nullptr };
            const uint8_t* m_readBuf{ nullptr };
            size_t         m_capacity{ 0 };
            size_t         m_size{ 0 };
            size_t         m_writePos{ 0 };
            size_t         m_readPos{ 0 };
            bool           m_eof{ false };
            bool           m_failed{ false };
        };
    }

    struct PhysicsStateRecorder::Impl
    {
        JPH::StateRecorderImpl recorder;
    };

    PhysicsStateRecorder::PhysicsStateRecorder()
        : m_impl(std::make_unique<Impl>())
    {
    }

    PhysicsStateRecorder::~PhysicsStateRecorder() = default;
    PhysicsStateRecorder::PhysicsStateRecorder(PhysicsStateRecorder&&) noexcept = default;
    PhysicsStateRecorder& PhysicsStateRecorder::operator=(PhysicsStateRecorder&&) noexcept = default;

    void PhysicsStateRecorder::Clear()
    {
        if (m_impl)
            m_impl->recorder.Clear();
    }

    void PhysicsStateRecorder::Rewind()
    {
        if (m_impl)
            m_impl->recorder.Rewind();
    }

    void PhysicsStateRecorder::SetValidating(bool validating) noexcept
    {
        if (m_impl)
            m_impl->recorder.SetValidating(validating);
    }

    bool PhysicsStateRecorder::IsValidating() const noexcept
    {
        return m_impl ? m_impl->recorder.IsValidating() : false;
    }

    bool PhysicsStateRecorder::IsFailed() const noexcept
    {
        return m_impl ? m_impl->recorder.IsFailed() : true;
    }

    size_t PhysicsStateRecorder::GetDataSize() const
    {
        return m_impl ? m_impl->recorder.GetDataSize() : 0;
    }

    uint64_t PhysicsStateRecorder::ComputeHash() const
    {
        if (!m_impl)
            return 0ULL;
        const std::string data = m_impl->recorder.GetData();
        return HashSnapshotBytes(std::span<const uint8_t>(
            reinterpret_cast<const uint8_t*>(data.data()), data.size()));
    }

    bool PhysicsStateRecorder::IsEqual(PhysicsStateRecorder& reference) const
    {
        if (!m_impl || !reference.m_impl)
            return false;
        return m_impl->recorder.IsEqual(reference.m_impl->recorder);
    }

    bool PhysicsWorld::SaveState(std::span<uint8_t> outBuffer, uint32_t& outBytesWritten) const noexcept
    {
        outBytesWritten = 0u;
        if (!IsInitialized() || outBuffer.empty())
            return false;

        FixedBufferStateRecorder recorder(outBuffer);
        m_impl->physicsSystem.SaveState(recorder, JPH::EStateRecorderState::All);
        if (recorder.IsFailed())
            return false;

        outBytesWritten = static_cast<uint32_t>(recorder.GetBytesWritten());
        return true;
    }

    bool PhysicsWorld::RestoreState(std::span<const uint8_t> inBuffer, bool validating) noexcept
    {
        if (!IsInitialized() || inBuffer.empty())
            return false;

        FixedBufferStateRecorder recorder(inBuffer);
        recorder.SetValidating(validating);
        const bool ok = m_impl->physicsSystem.RestoreState(recorder);
        if (!ok || recorder.IsFailed())
            return false;

        m_impl->config.gravity = ToZero(m_impl->physicsSystem.GetGravity());
        m_impl->contactListener.Clear();
        m_impl->broadPhaseDirty = false;
        return true;
    }

    bool PhysicsWorld::SaveState(PhysicsStateRecorder& recorder) const
    {
        if (!IsInitialized() || !recorder.GetImpl())
            return false;

        recorder.Clear();
        m_impl->physicsSystem.SaveState(recorder.GetImpl()->recorder, JPH::EStateRecorderState::All);
        return !recorder.IsFailed();
    }

    bool PhysicsWorld::RestoreState(PhysicsStateRecorder& recorder)
    {
        if (!IsInitialized() || !recorder.GetImpl())
            return false;

        recorder.Rewind();
        const bool ok = m_impl->physicsSystem.RestoreState(recorder.GetImpl()->recorder);
        if (!ok || recorder.IsFailed())
            return false;

        m_impl->config.gravity = ToZero(m_impl->physicsSystem.GetGravity());
        m_impl->contactListener.Clear();
        m_impl->broadPhaseDirty = false;
        return true;
    }
}
