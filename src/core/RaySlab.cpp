#include "core/RaySlab.h"
#include <algorithm>
#include <cmath>

namespace sp::core
{
    std::optional<RaySlabHit> IntersectRayObb(
        const Obb& box,
        const XMFLOAT3& origin,
        const XMFLOAT3& direction,
        float tMin,
        float tMax) noexcept
    {
        const XMFLOAT3 localOrigin = box.ToLocal(origin);
        const XMFLOAT3 localDir = box.ToLocalDirection(direction);

        float tEnter = tMin;
        float tExit = tMax;

        const float originArr[3] = { localOrigin.x, localOrigin.y, localOrigin.z };
        const float dirArr[3] = { localDir.x, localDir.y, localDir.z };
        const float extentArr[3] = { box.halfExtent.x, box.halfExtent.y, box.halfExtent.z };

        for (int axis = 0; axis < 3; ++axis)
        {
            const float d = dirArr[axis];
            const float o = originArr[axis];
            const float e = extentArr[axis];

            if (std::abs(d) < 1e-8f)
            {
                // Ray parallel to this pair of planes: no intersection if the origin is
                // already outside the slab on this axis.
                if (o < -e || o > e)
                {
                    return std::nullopt;
                }
                continue;
            }

            float t1 = (-e - o) / d;
            float t2 = (e - o) / d;
            if (t1 > t2)
            {
                std::swap(t1, t2);
            }
            tEnter = std::max(tEnter, t1);
            tExit = std::min(tExit, t2);
            if (tEnter > tExit)
            {
                return std::nullopt;
            }
        }

        return RaySlabHit{ tEnter, tExit };
    }

    bool ContainsPoint(const Obb& box, const XMFLOAT3& worldPoint) noexcept
    {
        const XMFLOAT3 p = box.ToLocal(worldPoint);
        return std::abs(p.x) <= box.halfExtent.x
            && std::abs(p.y) <= box.halfExtent.y
            && std::abs(p.z) <= box.halfExtent.z;
    }

    float OccluderVisibility(
        const Obb& box,
        const XMFLOAT3& lightPos,
        const XMFLOAT3& pixelPos,
        float softness,
        float surfaceBias) noexcept
    {
        const XMFLOAT3 dir{
            pixelPos.x - lightPos.x,
            pixelPos.y - lightPos.y,
            pixelPos.z - lightPos.z
        };
        const float length = std::sqrt(dir.x * dir.x + dir.y * dir.y + dir.z * dir.z);
        if (length < 1e-6f || ContainsPoint(box, lightPos) || ContainsPoint(box, pixelPos))
        {
            return 1.f;
        }

        const float tMax = 1.f - std::max(surfaceBias, 0.f) / length;
        if (tMax <= 0.f)
        {
            return 1.f;
        }

        const auto hit = IntersectRayObb(box, lightPos, dir, 0.f, tMax);
        if (!hit || hit->tExit <= hit->tEnter)
        {
            return 1.f;
        }

        // Midpoint of the chord, in the local space of the box.
        const float tMid = 0.5f * (hit->tEnter + hit->tExit);
        const XMFLOAT3 mid{
            lightPos.x + dir.x * tMid,
            lightPos.y + dir.y * tMid,
            lightPos.z + dir.z * tMid
        };
        const XMFLOAT3 p = box.ToLocal(mid);

        // SDF of the box (negative inside): max_i(|p_i| - e_i).
        const float sd = std::max({ std::abs(p.x) - box.halfExtent.x,
                                    std::abs(p.y) - box.halfExtent.y,
                                    std::abs(p.z) - box.halfExtent.z });
        const float depth = std::max(-sd, 0.f);

        const float minHalf = std::min({ box.halfExtent.x, box.halfExtent.y, box.halfExtent.z });
        const float width = std::clamp(softness, 0.f, 1.f) * minHalf;
        if (width <= 1e-6f)
        {
            return 0.f;  // hard shadow
        }

        const float t = std::clamp(depth / width, 0.f, 1.f);
        const float occlusion = t * t * (3.f - 2.f * t);
        return 1.f - occlusion;
    }

    bool SegmentOccludedByObb(
        const Obb& box,
        const XMFLOAT3& lightPos,
        const XMFLOAT3& pixelPos,
        float surfaceBias) noexcept
    {
        const XMFLOAT3 dir{
            pixelPos.x - lightPos.x,
            pixelPos.y - lightPos.y,
            pixelPos.z - lightPos.z
        };
        const float length = std::sqrt(dir.x * dir.x + dir.y * dir.y + dir.z * dir.z);
        if (length < 1e-6f)
        {
            return false;
        }

        // Light or receiver inside the bounds itself: no shadow from this box.
        if (ContainsPoint(box, lightPos) || ContainsPoint(box, pixelPos))
        {
            return false;
        }

        // Shortens the segment near the pixel (bias in world units).
        // If the bias takes the whole segment, there is nothing to occlude.
        const float tMax = 1.f - std::max(surfaceBias, 0.f) / length;
        if (tMax <= 0.f)
        {
            return false;
        }

        const auto hit = IntersectRayObb(box, lightPos, dir, 0.f, tMax);
        if (!hit)
        {
            return false;
        }
        return hit->tExit > hit->tEnter;
    }
}  // namespace sp::core
