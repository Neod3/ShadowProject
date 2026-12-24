#pragma once
// Limits shared by config (validation), render (size of the GPU buffers) and the
// shader (embedded in render/OverlayPass.cpp: MAX_CASTERS). If you change them here,
// change them there too (a static_assert checks it).

#include <cstdint>

namespace sp::core
{
    inline constexpr std::uint32_t kMaxLights = 32;             // flames with a shadow map
    inline constexpr std::uint32_t kMaxOccludersPerLight = 12;  // only used to validate the config
}  // namespace sp::core
