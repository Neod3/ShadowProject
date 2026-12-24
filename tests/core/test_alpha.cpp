#include "core/Alpha.h"
#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>
#include <array>

using namespace sp::core;
using Catch::Approx;

TEST_CASE("ComputeAlpha: luz totalmente bloqueada com ambiente zero da alpha maximo", "[alpha]")
{
    const std::array<Rgb, 1> lights{ Rgb{ 1.f, 1.f, 1.f } };
    const std::array<float, 1> vis{ 0.f };  // fully blocked

    AlphaInput in{};
    in.ambient = Rgb{ 0.f, 0.f, 0.f };
    in.lightContributions = lights;
    in.visibilities = vis;
    in.alphaMax = 0.85f;
    in.epsilon = 1e-3f;

    const auto alpha = ComputeAlpha(in);
    CHECK(alpha.r == Approx(0.85f).margin(0.01f));
}

TEST_CASE("ComputeAlpha: segunda luz visivel reduz alpha (cenario B)", "[alpha][cenarioB]")
{
    // Two candles: the first one blocked by the table, the second one still reaches the point.
    const std::array<Rgb, 2> lights{
        Rgb{ 1.f, 1.f, 1.f },  // candle 1
        Rgb{ 1.f, 1.f, 1.f }   // candle 2, same intensity
    };
    const std::array<float, 2> vis{ 0.f, 1.f };  // candle 1 blocked, candle 2 visible

    AlphaInput in{};
    in.ambient = Rgb{ 0.1f, 0.1f, 0.1f };
    in.lightContributions = lights;
    in.visibilities = vis;
    in.alphaMax = 0.85f;

    const auto alpha = ComputeAlpha(in);
    // alpha = (1*1 + 0*1) / (0.1 + 1 + 1) ~= 0.476, well below alphaMax
    CHECK(alpha.r < 0.6f);
    CHECK(alpha.r > 0.3f);
}

TEST_CASE("ComputeAlpha: sem luzes bloqueadas, alpha e zero", "[alpha]")
{
    const std::array<Rgb, 1> lights{ Rgb{ 1.f, 1.f, 1.f } };
    const std::array<float, 1> vis{ 1.f };

    AlphaInput in{};
    in.ambient = Rgb{ 0.5f, 0.5f, 0.5f };
    in.lightContributions = lights;
    in.visibilities = vis;

    const auto alpha = ComputeAlpha(in);
    CHECK(alpha.r == Approx(0.f));
}

TEST_CASE("CombineVisibility: produto de varios oclusores", "[alpha]")
{
    const std::array<float, 2> perOccluder{ 0.5f, 0.5f };
    CHECK(CombineVisibility(perOccluder) == Approx(0.25f));
}

TEST_CASE("CombineVisibility: lista vazia retorna totalmente visivel", "[alpha]")
{
    CHECK(CombineVisibility({}) == Approx(1.f));
}
