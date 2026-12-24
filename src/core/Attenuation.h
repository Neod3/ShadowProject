#pragma once
// Point light attenuation.
//
// Formulas checked against Lighting.hlsl and Attenuation.hlsli of Community Shaders:
//   - vanilla:        1 - saturate(d/r)^2
//   - InverseSquare:  0.8*S^2 / (d^2 + sizeBias), with an exit smoothstep near the
//     radius. S^2 (scaledUnitsSq) comes from METRES_TO_UNITS^2; see
//     docs/experiments/E5.md.
//
// Pure library, used by the tests. The shader has its own version of the curve
// (render/OverlayPass.cpp).

namespace sp::core
{
    [[nodiscard]] float VanillaAttenuation(float distance, float radius) noexcept;

    struct InverseSquareParams
    {
        float scaledUnitsSq = 1.f;  // S^2, see above
        float sizeBias = 1.f;
        float fadeZone = 1.f;  // 0..1, fraction of the radius where the exit smoothstep starts
    };
    [[nodiscard]] float InverseSquareAttenuation(
        float distance,
        float radius,
        const InverseSquareParams& params) noexcept;

    struct Rgb
    {
        float r = 0.f, g = 0.f, b = 0.f;
    };

    // Contribution of a light at a point: color * attenuation * fade * lodDimmer * cosTheta.
    // The caller must pass cosTheta already clamped to [0, 1] (max(0, n.l)).
    struct LightContributionInput
    {
        float colorR = 0.f, colorG = 0.f, colorB = 0.f;
        float distance = 0.f;
        float radius = 1.f;
        float fade = 1.f;       // fade by player distance / flicker
        float lodDimmer = 1.f;  // BSLight::lodDimmer
        float cosTheta = 1.f;
        bool inverseSquare = false;
        InverseSquareParams isParams{};
    };
    [[nodiscard]] Rgb LightContribution(const LightContributionInput& in) noexcept;
}  // namespace sp::core
