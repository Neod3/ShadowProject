#include "core/Obb.h"
#include "core/RaySlab.h"
#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>

using namespace sp::core;
using Catch::Approx;

TEST_CASE("Obb::ToLocal translada corretamente", "[obb]")
{
    Obb box{};
    box.center = { 10.f, 0.f, 0.f };
    const auto local = box.ToLocal({ 11.f, 0.f, 0.f });
    CHECK(local.x == Approx(1.f));
    CHECK(local.y == Approx(0.f));
    CHECK(local.z == Approx(0.f));
}

TEST_CASE("RaySlab: raio reto atravessa caixa centrada na origem", "[rayslab]")
{
    Obb box{};
    box.center = { 0.f, 0.f, 0.f };
    box.halfExtent = { 10.f, 10.f, 10.f };

    // Ray from x=-50 to x=50, along X.
    const auto hit = IntersectRayObb(box, { -50.f, 0.f, 0.f }, { 100.f, 0.f, 0.f }, 0.f, 1.f);
    REQUIRE(hit.has_value());
    // Enters at x=-10 -> t = 0.4 ; exits at x=10 -> t = 0.6
    CHECK(hit->tEnter == Approx(0.4f));
    CHECK(hit->tExit == Approx(0.6f));
}

TEST_CASE("RaySlab: raio que passa ao lado nao intersecta", "[rayslab]")
{
    Obb box{};
    box.center = { 0.f, 100.f, 0.f };
    box.halfExtent = { 10.f, 10.f, 10.f };

    const auto hit = IntersectRayObb(box, { -50.f, 0.f, 0.f }, { 100.f, 0.f, 0.f }, 0.f, 1.f);
    CHECK_FALSE(hit.has_value());
}

TEST_CASE("SegmentOccludedByObb: cenario A (mesa entre vela e chao) bloqueia", "[rayslab][cenarioA]")
{
    Obb tabletop{};
    tabletop.center = { 0.f, 0.f, 50.f };
    tabletop.halfExtent = { 60.f, 40.f, 4.f };

    const XMFLOAT3 candle{ 0.f, 0.f, 150.f };
    const XMFLOAT3 floorPoint{ 0.f, 0.f, 0.f };

    CHECK(SegmentOccludedByObb(tabletop, candle, floorPoint));
}

TEST_CASE("SegmentOccludedByObb: ponto fora da sombra nao e ocluido", "[rayslab][cenarioA]")
{
    Obb tabletop{};
    tabletop.center = { 0.f, 0.f, 50.f };
    tabletop.halfExtent = { 60.f, 40.f, 4.f };

    const XMFLOAT3 candle{ 0.f, 0.f, 150.f };
    const XMFLOAT3 floorPointFarAway{ 500.f, 500.f, 0.f };

    CHECK_FALSE(SegmentOccludedByObb(tabletop, candle, floorPointFarAway));
}

TEST_CASE("SegmentOccludedByObb: luz dentro do proprio bounds nao e ocluida", "[rayslab][borda]")
{
    // Candle inside the bounds of its own mesh (e.g. a lantern).
    Obb lantern{};
    lantern.center = { 0.f, 0.f, 20.f };
    lantern.halfExtent = { 10.f, 10.f, 20.f };

    const XMFLOAT3 lightInside{ 0.f, 0.f, 25.f };
    CHECK_FALSE(SegmentOccludedByObb(lantern, lightInside, { 200.f, 0.f, 0.f }));
}

TEST_CASE("SegmentOccludedByObb: pixel dentro do bounds nao se auto-ocluye", "[rayslab][borda]")
{
    Obb box{};
    box.center = { 0.f, 0.f, 50.f };
    box.halfExtent = { 60.f, 40.f, 4.f };

    CHECK_FALSE(SegmentOccludedByObb(box, { 0.f, 0.f, 150.f }, { 10.f, 0.f, 49.f }));
}

TEST_CASE("SegmentOccludedByObb: pixel na face superior nao e ocluido (bias)", "[rayslab][borda]")
{
    Obb box{};
    box.center = { 0.f, 0.f, 50.f };
    box.halfExtent = { 60.f, 40.f, 4.f };

    // Table top at z = 54; pixel exactly on the face and slightly above/below.
    CHECK_FALSE(SegmentOccludedByObb(box, { 0.f, 0.f, 150.f }, { 0.f, 0.f, 54.f }));
    CHECK_FALSE(SegmentOccludedByObb(box, { 0.f, 0.f, 150.f }, { 0.f, 0.f, 54.0001f }));
    // A pixel clearly below the table is still occluded.
    CHECK(SegmentOccludedByObb(box, { 0.f, 0.f, 150.f }, { 0.f, 0.f, 0.f }));
}

TEST_CASE("SegmentOccludedByObb: segmento menor que o bias nao ocluye", "[rayslab][borda]")
{
    Obb box{};
    box.center = { 0.f, 10.f, 0.f };
    box.halfExtent = { 5.f, 5.f, 5.f };

    CHECK_FALSE(SegmentOccludedByObb(box, { 0.f, 0.f, 0.f }, { 0.f, 0.5f, 0.f }));
    CHECK_FALSE(SegmentOccludedByObb(box, { 1.f, 1.f, 1.f }, { 1.f, 1.f, 1.f }));
}

TEST_CASE("RaySlab: caixa rotacionada 90 graus em Z troca os eixos", "[rayslab][rotacao]")
{
    // Box elongated along X (half 10,1,1), rotated 90 degrees around Z, is elongated along Y.
    Obb box{};
    box.center = { 0.f, 0.f, 0.f };
    box.halfExtent = { 10.f, 1.f, 1.f };
    box.rotation = { 0.f, 0.f, 0.70710678f, 0.70710678f };

    const auto alongY = IntersectRayObb(box, { 0.f, -50.f, 0.f }, { 0.f, 100.f, 0.f }, 0.f, 1.f);
    REQUIRE(alongY.has_value());
    CHECK(alongY->tEnter == Approx(0.4f));
    CHECK(alongY->tExit == Approx(0.6f));

    // Along X the half extent is now only 1: a ray at x=5 misses it.
    CHECK_FALSE(IntersectRayObb(box, { 5.f, -50.f, 0.f }, { 0.f, 100.f, 0.f }, 0.f, 1.f).has_value());
}

TEST_CASE("ContainsPoint: dentro, na borda e fora", "[obb]")
{
    Obb box{};
    box.center = { 10.f, 0.f, 0.f };
    box.halfExtent = { 2.f, 2.f, 2.f };

    CHECK(ContainsPoint(box, { 10.f, 0.f, 0.f }));
    CHECK(ContainsPoint(box, { 12.f, 0.f, 0.f }));
    CHECK_FALSE(ContainsPoint(box, { 12.5f, 0.f, 0.f }));
}

TEST_CASE("OccluderVisibility: penumbra pela distancia do raio ate a borda", "[rayslab][penumbra]")
{
    Obb box{};
    box.center = { 0.f, 0.f, 0.f };
    box.halfExtent = { 10.f, 10.f, 10.f };
    const float soft = 0.35f;  // width = 3.5

    auto vis = [&](float y) {
        return OccluderVisibility(box, { -50.f, y, 0.f }, { 50.f, y, 0.f }, soft);
    };

    CHECK(vis(0.f) == Approx(0.f).margin(1e-4f));    // through the center: full shadow
    CHECK(vis(5.f) == Approx(0.f).margin(1e-4f));    // deep (>= width): full
    CHECK(vis(11.f) == Approx(1.f));                 // misses the box
    CHECK(vis(9.8f) > 0.9f);                         // grazing the edge: almost visible
    CHECK(vis(8.5f) > 0.5f);                         // middle of the penumbra
    CHECK(vis(8.5f) < 0.7f);
    CHECK(vis(8.5f) > vis(7.5f));                    // monotonic: deeper is darker
    CHECK(vis(7.5f) > vis(6.5f));
}

TEST_CASE("OccluderVisibility: nao depende da espessura da caixa (mesa fina)", "[rayslab][penumbra]")
{
    // Thin top of 8 units, candle at 150: the vertical ray through the center must give a
    // full shadow (a method based on tExit-tEnter gives about 14%).
    Obb tabletop{};
    tabletop.center = { 0.f, 0.f, 50.f };
    tabletop.halfExtent = { 60.f, 40.f, 4.f };

    const float v = OccluderVisibility(tabletop, { 0.f, 0.f, 150.f }, { 0.f, 0.f, 0.f }, 0.35f);
    CHECK(v == Approx(0.f).margin(1e-4f));
}

TEST_CASE("OccluderVisibility: softness 0 e sombra dura e casos de borda dao 1", "[rayslab][penumbra]")
{
    Obb box{};
    box.center = { 0.f, 0.f, 0.f };
    box.halfExtent = { 10.f, 10.f, 10.f };

    CHECK(OccluderVisibility(box, { -50.f, 9.9f, 0.f }, { 50.f, 9.9f, 0.f }, 0.f) == Approx(0.f));
    CHECK(OccluderVisibility(box, { 0.f, 0.f, 0.f }, { 50.f, 0.f, 0.f }, 0.35f) == Approx(1.f));   // light inside
    CHECK(OccluderVisibility(box, { -50.f, 0.f, 0.f }, { 0.f, 0.f, 0.f }, 0.35f) == Approx(1.f));  // pixel inside
    CHECK(OccluderVisibility(box, { -50.f, 0.f, 0.f }, { -50.f, 0.f, 0.f }, 0.35f) == Approx(1.f)); // null segment
}
