#pragma once
// Structure copied at every update, on the main thread. The render thread never
// touches engine pointers through it.

#include <DirectXMath.h>
#include <cstdint>

namespace RE
{
    class BSLight;
}

namespace sp::engine
{
    struct LightSnapshot
    {
        // Raw pointer, only for logging and for matching with the previous reading.
        // The actual lifetime is guaranteed by a NiPointer kept elsewhere (see
        // LightCollector.cpp), not by this field.
        RE::BSLight* light = nullptr;

        DirectX::XMFLOAT3 position{};
        DirectX::XMFLOAT3 color{};  // already multiplied by fade * lodDimmer
        float radius = 0.f;
        float curveRadius = 0.f;     // radius used in the light math: same as radius, or the frame's own if leftover
        bool linearColor = false;    // color already in linear light (marked by Community Shaders); otherwise gamma
        bool inverseSquare = false;  // Community Shaders curve instead of 1 - (d/r)^2
        float size = 0.f;            // only with inverseSquare: size of the source
        bool leftover = false;       // mark with a leftover underneath: ReLight light (see ReadMarks)
        bool portalStrict = false;   // BSLight::portalStrict (offset 0x47)
        std::uint32_t roomMask[4]{};  // 128 bits; reserved for BSLight::rooms

        bool gameShadow = false;  // from activeShadowLights: the game already makes its shadow

        std::uint64_t stableId = 0;  // id that is stable during the session, for cache and log
        bool moving = false;         // position changed since the last reading
    };
}  // namespace sp::engine
