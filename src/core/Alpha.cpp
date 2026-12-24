#include "core/Alpha.h"
#include <algorithm>
#include <cassert>

namespace sp::core
{
    namespace
    {
        [[nodiscard]] float ClampAlpha(float value, float alphaMax) noexcept
        {
            return std::clamp(value, 0.f, alphaMax);
        }
    }

    Rgb ComputeAlpha(const AlphaInput& in) noexcept
    {
        assert(in.lightContributions.size() == in.visibilities.size());

        float blockedR = 0.f, blockedG = 0.f, blockedB = 0.f;
        float totalR = in.ambient.r, totalG = in.ambient.g, totalB = in.ambient.b;

        const std::size_t n = std::min(in.lightContributions.size(), in.visibilities.size());
        for (std::size_t i = 0; i < n; ++i)
        {
            const Rgb& l = in.lightContributions[i];
            const float v = std::clamp(in.visibilities[i], 0.f, 1.f);

            blockedR += (1.f - v) * l.r;
            blockedG += (1.f - v) * l.g;
            blockedB += (1.f - v) * l.b;

            totalR += l.r;
            totalG += l.g;
            totalB += l.b;
        }

        const float denomR = totalR + in.epsilon;
        const float denomG = totalG + in.epsilon;
        const float denomB = totalB + in.epsilon;

        return Rgb{
            ClampAlpha(blockedR / denomR, in.alphaMax),
            ClampAlpha(blockedG / denomG, in.alphaMax),
            ClampAlpha(blockedB / denomB, in.alphaMax)
        };
    }

    float CombineVisibility(std::span<const float> perOccluder) noexcept
    {
        float v = 1.f;
        for (const float value : perOccluder)
        {
            v *= std::clamp(value, 0.f, 1.f);
        }
        return v;
    }
}  // namespace sp::core
