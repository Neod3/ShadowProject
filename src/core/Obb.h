#pragma once
// Oriented bounding box (OBB) in world space.
//
// Pure library: no dependency on CommonLib or the engine. Compiled and tested on
// its own (see tests/core).

#include <DirectXMath.h>

namespace sp::core
{
    using namespace DirectX;

    // Center, rotation (quaternion) and half extent along each local axis.
    struct Obb
    {
        XMFLOAT3 center{ 0.f, 0.f, 0.f };
        XMFLOAT4 rotation{ 0.f, 0.f, 0.f, 1.f };  // quaternion, identity by default
        XMFLOAT3 halfExtent{ 1.f, 1.f, 1.f };

        // Takes a world point to the local space of the box (center at the origin,
        // axes aligned with the local axes of the box).
        [[nodiscard]] XMFLOAT3 ToLocal(const XMFLOAT3& worldPoint) const noexcept;

        // Takes a world direction to local space (without the translation).
        [[nodiscard]] XMFLOAT3 ToLocalDirection(const XMFLOAT3& worldDir) const noexcept;
    };
}  // namespace sp::core
