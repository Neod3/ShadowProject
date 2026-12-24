#pragma once
// Ray-OBB intersection (slab test) and the visibility derived from it.
//
// Pure library.

#include "core/Obb.h"
#include <optional>

namespace sp::core
{
    using namespace DirectX;

    struct RaySlabHit
    {
        float tEnter = 0.f;  // entry into the slab, in the ray parameter
        float tExit = 0.f;   // exit from the slab
    };

    // Ray defined by origin + t * direction, clipped to [tMin, tMax].
    // direction does NOT need to be normalized: t is relative to its length. This
    // matches P(t) = L + t*(V - L), where t = 1 falls exactly on the end point.
    [[nodiscard]] std::optional<RaySlabHit> IntersectRayObb(
        const Obb& box,
        const XMFLOAT3& origin,
        const XMFLOAT3& direction,
        float tMin,
        float tMax) noexcept;

    // Convenience for occlusion: the segment goes from the light (L) to the point of
    // the pixel (P), t in [0, 1]. Returns true if the segment crosses the box.
    //
    // Edge cases (the box is the BOUNDS of the occluder, which contain the surface of
    // the object itself):
    //   - light INSIDE the box (candle or lantern inside the bounds of its own mesh):
    //     the box does not occlude that light -> false.
    //   - pixel INSIDE the box (the receiver is the occluder itself): no
    //     self-occlusion -> false.
    //   - pixel on the surface of the box: the segment is shortened by surfaceBias
    //     (world units) before the pixel, to avoid shadow z-fighting caused by
    //     floating point error.
    [[nodiscard]] bool SegmentOccludedByObb(
        const Obb& box,
        const XMFLOAT3& lightPos,
        const XMFLOAT3& pixelPos,
        float surfaceBias = 1.0f) noexcept;

    // Visibility [0,1] of ONE light at a pixel, through ONE occluder, with a penumbra
    // based on the distance from the ray to the edge of the box:
    //   - depth = distance from the midpoint of the chord (the part of the light->pixel
    //     segment inside the box) to the closest face;
    //   - penumbra width = softness (0..1) * smallest half extent of the box;
    //   - visibility = 1 - smoothstep(0, width, depth).
    // A ray that only grazes the edge is almost fully visible; a ray that goes deep into
    // the box gives a full shadow. Does not depend on the thickness of the box or on the
    // length of the ray (unlike using tExit - tEnter).
    // softness = 0 => hard (binary) shadow. Same edge cases and bias as
    // SegmentOccludedByObb (light/pixel inside the box => 1).
    // The penumbra is INNER: rays that miss the box do not darken anything.
    [[nodiscard]] float OccluderVisibility(
        const Obb& box,
        const XMFLOAT3& lightPos,
        const XMFLOAT3& pixelPos,
        float softness,
        float surfaceBias = 1.0f) noexcept;

    // true if the (world) point is inside or on the box.
    [[nodiscard]] bool ContainsPoint(const Obb& box, const XMFLOAT3& worldPoint) noexcept;
}  // namespace sp::core
