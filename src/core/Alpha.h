#pragma once
// Visibility composition and overlay opacity.
//
//   alpha = sum_i (1 - V_i) * L_i  /  (A + sum_j L_j),  clamped to [0, alphaMax]
//
// Pure library.

#include "core/Attenuation.h"
#include <span>

namespace sp::core
{
    struct AlphaInput
    {
        Rgb ambient{};
        std::span<const Rgb> lightContributions;  // L_i per light, attenuation and fade already applied
        std::span<const float> visibilities;       // V_i per light, in [0,1], same index
        float alphaMax = 0.85f;
        float epsilon = 1e-3f;
    };

    // Alpha per channel (R, G, B). The caller decides whether to blend with the
    // average, the maximum or all three channels.
    [[nodiscard]] Rgb ComputeAlpha(const AlphaInput& in) noexcept;

    // Combines the visibility of several occluders of the SAME light, approximated
    // as a product.
    [[nodiscard]] float CombineVisibility(std::span<const float> perOccluder) noexcept;
}  // namespace sp::core
