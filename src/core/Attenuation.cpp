#include "core/Attenuation.h"
#include <algorithm>
#include <cmath>

namespace sp::core
{
    namespace
    {
        [[nodiscard]] float Saturate(float x) noexcept
        {
            return std::clamp(x, 0.f, 1.f);
        }

        // Same as HLSL smoothstep(edge0, edge1, x).
        [[nodiscard]] float SmoothStep(float edge0, float edge1, float x) noexcept
        {
            if (edge0 == edge1)
            {
                return x < edge0 ? 0.f : 1.f;
            }
            const float t = Saturate((x - edge0) / (edge1 - edge0));
            return t * t * (3.f - 2.f * t);
        }
    }

    float VanillaAttenuation(float distance, float radius) noexcept
    {
        if (radius <= 0.f)
        {
            return 0.f;
        }
        const float x = Saturate(distance / radius);
        return 1.f - x * x;
    }

    float InverseSquareAttenuation(
        float distance,
        float radius,
        const InverseSquareParams& params) noexcept
    {
        if (radius <= 0.f)
        {
            return 0.f;
        }
        const float dSq = distance * distance;
        const float core = (0.8f * params.scaledUnitsSq) / (dSq + params.sizeBias);
        const float fadeZone = Saturate(params.fadeZone);
        const float edge = radius * fadeZone;
        const float fade = SmoothStep(0.f, (edge > 0.f ? edge : 1.f), radius - distance);
        return core * fade;
    }

    Rgb LightContribution(const LightContributionInput& in) noexcept
    {
        const float atten = in.inverseSquare
                                 ? InverseSquareAttenuation(in.distance, in.radius, in.isParams)
                                 : VanillaAttenuation(in.distance, in.radius);
        const float scale = atten * in.fade * in.lodDimmer * Saturate(in.cosTheta);
        return Rgb{ in.colorR * scale, in.colorG * scale, in.colorB * scale };
    }
}  // namespace sp::core
