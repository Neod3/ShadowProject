#include "core/Attenuation.h"
#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>

using namespace sp::core;
using Catch::Approx;

TEST_CASE("VanillaAttenuation: extremos", "[attenuation]")
{
    CHECK(VanillaAttenuation(0.f, 100.f) == Approx(1.f));
    CHECK(VanillaAttenuation(100.f, 100.f) == Approx(0.f));
    CHECK(VanillaAttenuation(50.f, 100.f) == Approx(0.75f));  // 1 - 0.5^2
}

TEST_CASE("VanillaAttenuation: raio zero nao gera divisao por zero", "[attenuation]")
{
    CHECK(VanillaAttenuation(10.f, 0.f) == Approx(0.f));
}

TEST_CASE("VanillaAttenuation: distancia alem do raio satura em zero", "[attenuation]")
{
    CHECK(VanillaAttenuation(200.f, 100.f) == Approx(0.f));
}

TEST_CASE("InverseSquareAttenuation: decai com a distancia", "[attenuation][inversesquare]")
{
    InverseSquareParams params{};
    params.scaledUnitsSq = 1000.f;
    params.sizeBias = 1.f;
    params.fadeZone = 0.5f;

    const float nearAtt = InverseSquareAttenuation(10.f, 500.f, params);
    const float farAtt = InverseSquareAttenuation(400.f, 500.f, params);
    CHECK(nearAtt > farAtt);
}

TEST_CASE("LightContribution: fade e lodDimmer escalam linearmente", "[attenuation]")
{
    LightContributionInput in{};
    in.colorR = 1.f; in.colorG = 1.f; in.colorB = 1.f;
    in.distance = 0.f;
    in.radius = 100.f;
    in.cosTheta = 1.f;

    in.fade = 1.f; in.lodDimmer = 1.f;
    const auto full = LightContribution(in);

    in.fade = 0.5f;
    const auto halved = LightContribution(in);

    CHECK(halved.r == Approx(full.r * 0.5f));
}
