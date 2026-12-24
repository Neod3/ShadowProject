#include "PCH.h"
#include "render/OverlayPass.h"

#include "render/D3DStateGuard.h"
#include "render/ShaderCache.h"

#include <bit>
#include <cmath>
#include <cstring>

#include <DirectXPackedVector.h>

namespace sp::render
{
    namespace
    {
        using DirectX::XMFLOAT3;
        using DirectX::XMFLOAT4;
        using DirectX::XMFLOAT4X4;
        using Microsoft::WRL::ComPtr;

        // MAX_* of the shader: keep them equal to core/Limits.h and engine/ShadowScene.h.
        static_assert(core::kMaxLights == 32 && engine::kMaxFillLights == 32 && engine::kMaxRoomBoxes == 48 && ShadowMaps::kSize == 384);

        constexpr char kShaderSource[] = R"hlsl(
#define MAX_CASTERS 32
#define MAX_FILLS 32
#define MAX_ROOMS 48
#define MAP_SIZE 384.0

struct Caster
{
    float4 posRadius;
    float4 color;  // w = gradual fade in/out, 0..1
    uint2 ids;     // x = map slot (16 bits) and gain (half), y = rooms the light reaches (bits)
    float2 range;  // x = range of the map, y = size term (see Attenuation)
};

struct Fill
{
    float4 posRadius;
    float4 color;  // w = 1: real flame (counts in full), 0: weight of the ambient light
    uint4 ids;     // y = rooms, z = size term (float)
};

// Volume of a room of the cell (the game only takes each light to some rooms).
struct Room
{
    float4 center;  // w = room number
    float4 axisX;   // xyz = axis in the world, w = half extent
    float4 axisY;
    float4 axisZ;
};

cbuffer ShadowCB : register(b0)
{
    row_major float4x4 InvViewProj;
    float4 Origin;    // w = 1: Scene and Albedo are valid
    float4 EyeRel;    // w = weight of the ambient light and of the other lights
    float4 Viewport;  // x, y, width, height
    float4 Params;    // x reversedZ, y softness, z maximum alpha, w intensity
    float4 Ambient;   // rgb, w epsilon
    uint4 Counts;     // x flames, y other lights, z mode (0 shadow, 1 strong, 2 two-step shadow), w rooms
    float4 ViewRight;  // camera axes in the world; w = 1: Normals is valid
    float4 ViewUp;
    float4 ViewForward;
    Caster Casters[MAX_CASTERS];
    Fill Fills[MAX_FILLS];
    Room Rooms[MAX_ROOMS];
};

Texture2D<float> SceneDepth : register(t0);
Texture2D<float3> Scene : register(t1);
Texture2D<float3> Albedo : register(t2);
Texture2D<float4> Shade : register(t5);  // SmoothMain only, see ShadeAt: rgb = 1 - alpha, w = blocked part
TextureCubeArray<float> Maps : register(t3);
Texture2D<float4> Normals : register(t4);  // CS G-buffer: xy = camera space normal
SamplerComparisonState MapSampler : register(s0);
SamplerState RawSampler : register(s1);  // for Gather only

static const float3 kLuma = float3(0.2126, 0.7152, 0.0722);
static const float kCalibratedOthers = 0.3;  // config.h: measured ambientWeight
static const float kUnknownMargin = 1.25;    // margin before blaming an unknown light
static const float kTerminator = 10.0;        // units; see Visibility
static const float kFlamePerRange = 0.009;    // size of the flame / range of the light
static const float kMaxSpread = 6.0;          // widest edge, in map texels
static const float kGrain = 6.0;              // units; area averaged by SmoothMain
#define GRAIN_TAPS 10
static const float kAmbientFloor = 0.5;       // part of the ambient light that the shadow never removes
static const float kShadowTint = 0.15;       // 0 = neutral shadow, 1 = removes only the color of the candle

float4 VSMain(uint id : SV_VertexID) : SV_Position
{
    float2 uv = float2((id << 1) & 2, id & 2);
    return float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
}

// Rooms that contain the point (bits). Outside all of them, or without rooms: any light
// counts, as in the game.
uint RoomsAt(float3 p)
{
    uint mask = 0;
    [loop]
    for (uint i = 0; i < Counts.w; ++i)
    {
        Room r = Rooms[i];
        float3 d = p - r.center.xyz;
        float3 local = abs(float3(dot(d, r.axisX.xyz), dot(d, r.axisY.xyz), dot(d, r.axisZ.xyz)));
        if (all(local <= float3(r.axisX.w, r.axisY.w, r.axisZ.w)))
            mask |= 1u << (uint)r.center.w;
    }
    return mask != 0 ? mask : 0xFFFFFFFF;
}

// Where to look for blockers, in map texels; the outer ring goes up to kMaxSpread.
static const float2 kSearch[12] = {
    float2(1.0, 1.0), float2(-1.0, 1.0), float2(-1.0, -1.0), float2(1.0, -1.0),
    float2(4.62, 1.92), float2(-1.92, 4.62), float2(-4.62, -1.92), float2(1.92, -4.62),
    float2(2.3, 2.3), float2(-2.3, 2.3), float2(-2.3, -2.3), float2(2.3, -2.3)
};

// Distance at which the ray of a neighbor q crosses the plane of the surface, minus the bias.
float PlaneDistance(float3 q, float3 n, float plane, bool flat, float slack, float spread)
{
    float qn = dot(q, n);
    float k = flat && qn < -1e-3 ? clamp(plane / qn, 1.0 - 0.05 * spread, 1.05) : 1.0;
    return max(length(q) * k - slack, 0.0);
}

// How much of the flame this point sees: 1 = all, 0 = nothing. rel = point - light.
float Visibility(float3 rel, float3 n, bool contour, float range, uint slot)
{
    float len = length(rel);
    float3 dir = rel / len;
    if (contour)
        n = -dir;  // the normal is not reliable at the edge
    float texel = 2.0 * len / MAP_SIZE;

    // Moves the point away from its own surface; the more grazing the light, the farther.
    float c = saturate(dot(n, -dir));
    float3 p = rel + n * (contour ? 1.0 + 3.0 * texel : 0.6 + 2.0 * texel * sqrt(1.0 - c * c));
    // The flat faces of a low-poly model block themselves where the game still lights the
    // surface as a curve. When the face is edge-on or turned away from the light, ignores
    // blockers closer than kTerminator to it (the part itself).
    float slack = contour ? 0.0 : kTerminator * saturate(1.0 - dot(n, -dir) / 0.25);
    bool flat = dot(n, -dir) > 0.02;
    float plane = dot(p, n);

    float3 side = normalize(cross(dir, abs(dir.z) < 0.9 ? float3(0, 0, 1) : float3(1, 0, 0)));
    float3 other = cross(dir, side);
    float radius = texel * (0.5 + 3.0 * saturate(Params.y));

    // The flame has a size: the edge of the shadow widens as the object moves away from the
    // surface, and light that goes through a gap spreads and weakens. Looks for blockers:
    // 4 samples cover the center of the map without holes, 8 look around. The steps follow
    // the grid of the map face, otherwise a thin gap falls between two samples.
    float3 a = abs(p);
    float major = max(a.x, max(a.y, a.z));
    float cell = 2.0 * major / MAP_SIZE;
    float3 u = a.x == major ? float3(0, cell, 0) : float3(cell, 0, 0);
    float3 v = a.z == major ? float3(0, cell, 0) : float3(0, 0, cell);
    float blocker = 0.0;
    float count = 0.0;
    [loop]
    for (uint j = 0; j < 12; ++j)
    {
        float3 q = p + u * kSearch[j].x + v * kSearch[j].y;
        float limit = PlaneDistance(q, n, plane, flat, slack, 4.0) / range;
        float4 d = Maps.Gather(RawSampler, float4(q, slot));
        float4 near = d < limit;
        blocker += dot(near, d);
        count += dot(near, 1.0);
    }
    if (count < 0.5)
        return 1.0;  // nothing blocks
    if (count > 47.5)
        return 0.0;  // everything around blocks
    blocker = max(blocker / count * range, 1.0);

    float flame = clamp(range * kFlamePerRange, 1.8, 7.2);
    float wide = min(flame * max(len - blocker, 0.0) / blocker, kMaxSpread * texel);
    if (contour || !flat)
        wide = 0.0;  // uncertain surface: narrow edge
    float spread = max(wide / radius, 1.0);
    radius *= spread;

    uint taps = spread > 1.5 ? 16 : 8;  // a narrow edge does not need more
    float sum = 0.0;
    [loop]
    for (uint i = 0; i < taps; ++i)
    {
        // Compares at the distance where the neighbor ray crosses the plane of the surface.
        float turn = i * 2.39996323;
        float2 o = float2(cos(turn), sin(turn)) * sqrt((i + 0.5) / taps);
        float3 q = p + (side * o.x + other * o.y) * radius;
        sum += Maps.SampleCmpLevelZero(MapSampler, float4(q, slot), PlaneDistance(q, n, plane, flat, slack, spread) / range);
    }
    return sum / taps;
}

// sizeBias = 0: the game's curve, 1 - (d/r)^2. > 0: InverseSquare of Community Shaders
// 2.0.8 (docs/experiments/E5.md); 15680 = 4 * 0.8 * 70^2, 252 = 4.5 * 0.8 * 70.
float Attenuation(float dist, float radius, float sizeBias)
{
    float x = saturate(dist / max(radius, 1e-3));
    float t = saturate((radius - dist) / clamp(radius, 1e-3, 252.0));
    return sizeBias > 0.0 ? 15680.0 / (dist * dist + sizeBias) * t * t * (3.0 - 2.0 * t) : 1.0 - x * x;
}

float3 RelAt(float2 px, float z)
{
    float2 uv = (px - Viewport.xy) / Viewport.zw;
    float4 r = mul(float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, z, 1.0), InvViewProj);
    return r.xyz / r.w;
}

// Normal the game used to light the pixel (curve + texture relief), in the world.
// GBuffer::DecodeNormal of Community Shaders 2.0.8: octahedral, z forward.
float3 ShadingNormal(int2 px)
{
    float2 f = Normals.Load(int3(px, 0)).xy * 2.0 - 1.0;
    float3 v = float3(f, 1.0 - abs(f.x) - abs(f.y));
    float t = saturate(-v.z);
    v.xy += float2(v.x >= 0.0 ? -t : t, v.y >= 0.0 ? -t : t);
    v = -normalize(v);
    return v.x * ViewRight.xyz + v.y * ViewUp.xyz + v.z * ViewForward.xyz;
}

// Depth of the neighbor; off screen, a value that is never the closest.
float NeighborZ(float2 px)
{
    float2 p = px - Viewport.xy;
    return any(p < 0.0) || any(p >= Viewport.zw) ? 10.0 : SceneDepth.Load(int3(px, 0));
}

// Normal from depth; dx, dy = world step between pixels; bend = how wrong it is.
float3 SurfaceNormal(float2 px, float z, float3 rel, out float3 dx, out float3 dy, out float bend)
{
    // Surface normal, facing the camera. On a plane, depth changes in a straight line on
    // screen: for each direction, uses the side whose two neighbors best predict this pixel,
    // that is, the side that belongs to the same surface.
    float zl = NeighborZ(px - float2(1, 0));
    float zr = NeighborZ(px + float2(1, 0));
    float zu = NeighborZ(px - float2(0, 1));
    float zd = NeighborZ(px + float2(0, 1));
    float el = abs(2.0 * zl - NeighborZ(px - float2(2, 0)) - z);
    float er = abs(2.0 * zr - NeighborZ(px + float2(2, 0)) - z);
    float eu = abs(2.0 * zu - NeighborZ(px - float2(0, 2)) - z);
    float ed = abs(2.0 * zd - NeighborZ(px + float2(0, 2)) - z);
    dx = el < er ? rel - RelAt(px - float2(1, 0), zl) : RelAt(px + float2(1, 0), zr) - rel;
    dy = eu < ed ? rel - RelAt(px - float2(0, 1), zu) : RelAt(px + float2(0, 1), zd) - rel;
    float3 n = cross(dx, dy);
    n /= max(length(n), 1e-8);
    if (dot(n, EyeRel.xyz - rel) < 0.0)
        n = -n;
    bend = max(min(el, er), min(eu, ed));
    return n;
}

bool Contour(float bend, float z)
{
    return bend > 0.004 * max(Params.x > 0.5 ? z : 1.0 - z, 1e-6);
}

// Shadow of the screen pixel px.
float4 ShadePixel(float2 px)
{
    float z = SceneDepth.Load(int3(px, 0));
    if (Params.x > 0.5 ? (z <= 1e-6) : (z >= 0.999999))
        discard;  // sky / nothing drawn

    float3 rel = RelAt(px, z);
    float3 world = rel + Origin.xyz;

    float3 dx, dy;
    float bend;
    float3 n = SurfaceNormal(px, z, rel, dx, dy, bend);

    // Neither side works (part 1 or 2 pixels wide): the normal is not reliable, and must not
    // remove the shadow.
    bool contour = Contour(bend, z);
    float minFacing = contour ? 0.5 : 0.0;

    // n (flat faces) is only used to read the map; lighting uses the game's normal.
    // If it disagrees too much with the faces, the stored normal is not of this surface.
    float3 ns = n;
    if (ViewRight.w > 0.5)
    {
        float3 smooth = ShadingNormal(int2(px));
        ns = normalize(lerp(n, smooth, contour ? 0.0 : smoothstep(0.1, 0.4, dot(n, smooth))));
    }

    float3 total = 0.0;
    float3 known = 0.0;  // flames and other lights, with the calibrated weight
    float3 fire = 0.0;   // fire that already has a shadow made by the game
    float3 blocked = 0.0;
    float flames = 0.0;  // flames only, for the strong mode
    float2 gain = 0.0;   // blocked light: times the gain of the flame, total
    float2 cover = 0.0;  // light of the flames by the face, without the relief: blocked, total
    uint rooms = RoomsAt(world);

    [loop]
    for (uint i = 0; i < Counts.x; ++i)
    {
        Caster c = Casters[i];
        if ((c.ids.y & rooms) == 0)
            continue;  // the game does not take this light to this room
        float3 toLight = c.posRadius.xyz - world;
        float len = length(toLight);
        if (len >= c.posRadius.w || len <= 1.0)
            continue;
        float facing = max(dot(ns, toLight / len), minFacing);
        // Facing away: this light does not reach here anyway. But the texture grain next to it may
        // be facing the light, and SmoothMain needs to know that both are in the same shadow.
        float open = Counts.z == 2 ? saturate(dot(n, toLight / len) + 0.3) : 0.0;
        if (facing <= 0.0 && open <= 0.0)
            continue;

        float att = Attenuation(len, c.posRadius.w, c.range.y);
        float3 light = c.color.rgb * (att * facing);
        // Entering/leaving the selection: goes from ordinary light (lower weight) to flame.
        float fade = c.color.w;
        total += light * lerp(EyeRel.w, 1.0, fade);
        known += light * lerp(kCalibratedOthers, 1.0, fade);
        flames += dot(light, kLuma);
        float hidden = fade > 0.0 ? (1.0 - Visibility(-toLight, n, contour, c.range.x, c.ids.x & 0xFFFF)) * fade : 0.0;
        blocked += light * hidden;
        gain += dot(light, kLuma) * hidden * float2(f16tof32(c.ids.x >> 16), 1.0);
        cover += dot(c.color.rgb, kLuma) * att * open * float2(hidden, 1.0);
    }

    // Output w: not used in one step; in two steps, -1 = edge, do not blend.
    float covered = contour ? -1.0 : cover.x / max(cover.y, 1e-5);
    if (max(blocked.r, max(blocked.g, blocked.b)) <= 0.0)
    {
        if (covered <= 0.0)
            discard;
        return float4(1.0, 1.0, 1.0, covered);
    }

    float3 others = Ambient.rgb;
    [loop]
    for (uint j = 0; j < Counts.y; ++j)
    {
        if ((Fills[j].ids.y & rooms) == 0)
            continue;
        float3 toFill = Fills[j].posRadius.xyz - world;
        float fillLen = max(length(toFill), 1e-3);
        float3 fill = Fills[j].color.rgb * (Attenuation(fillLen, Fills[j].posRadius.w, asfloat(Fills[j].ids.z)) * max(dot(ns, toFill / fillLen), minFacing));
        // Fire with a shadow made by the game: gives as much light as one of our candles.
        fire += fill * Fills[j].color.w;
        flames += dot(fill, kLuma) * Fills[j].color.w;
        others += fill * (1.0 - Fills[j].color.w);
    }

    if (Counts.z == 1)
        return float4((1.0 - 0.9 * saturate(dot(blocked, kLuma) / max(flames, 1e-5))).xxx, 1.0);

    float base = dot(others, kLuma) * kCalibratedOthers;
    float knownFlames = dot(known, kLuma);
    float fireLuma = dot(fire, kLuma);
    total += others * EyeRel.w;

    // Light that really arrives = scene / albedo. More than what is known: it comes from a
    // source we do not read (sun through the window), and the candle's shadow must not remove
    // that part. Less: the game's shadow already covers the fire here, or we overestimate.
    float lit = knownFlames + fireLuma + base;
    if (Origin.w > 0.5)
    {
        float albedo = dot(Albedo.Load(int3(px, 0)), kLuma);
        if (albedo > 0.01)
        {
            float received = dot(Scene.Load(int3(px, 0)), kLuma) / albedo;
            total += max(received - kUnknownMargin * lit, 0.0);
            float budget = max(received * kUnknownMargin - base, 0.0);
            fire *= saturate((budget - knownFlames) / max(fireLuma, 1e-5));
            blocked *= saturate(budget / max(knownFlames, 1e-5));
            lit = received;
        }
    }
    total += fire;

    // Almost neutral: per channel it removed more red than blue and the floor turned bluish.
    float3 perChannel = blocked / (total + Ambient.w);
    float neutral = dot(blocked, kLuma) / (dot(total, kLuma) + Ambient.w);
    float3 share = lerp(neutral.xxx, perChannel, kShadowTint);
    if (gain.x > 0.0)  // only for the large fires of ReLight, in proportion to their share
        share = 1.0 - pow(1.0 - saturate(share), 1.0 + gain.x / gain.y);
    float3 alpha = min(share * Params.w, Params.z);
    alpha = min(alpha, 1.0 - kAmbientFloor * saturate(base / max(lit, 1e-5)));
    return float4(1.0 - saturate(alpha), covered);  // blend: destination * color
}

// In two steps, the first one computes only half of the pixels, in a checkerboard, into a
// target with half the width: column x holds pixel 2x (even rows) or 2x + 1 (odd rows).
float4 PSMain(float4 pos : SV_Position) : SV_Target
{
    float2 px = pos.xy;
    if (Counts.z == 2)
        px.x = 2.0 * floor(px.x) + (float)((uint)px.y & 1) + 0.5;
    return ShadePixel(px);
}

bool Shaded(int2 px)
{
    return ((px.x ^ px.y) & 1) == 0;
}

float4 ShadeAt(int2 px)
{
    return Shade.Load(int3(px.x >> 1, px.y, 0));
}

// Second step: the shadow of each pixel becomes the average of a small area of the same
// surface with the same blocked part. Point by point, one grain of the texture lost all of
// its light and the next one lost none, and stone in shadow looked wet. The edge of the
// shadow is not blurred, because the blocked part changes there.
float4 SmoothMain(float4 pos : SV_Position) : SV_Target
{
    int2 px = int2(pos.xy);
    bool shaded = Shaded(px);
    float4 own = shaded ? ShadeAt(px) : 0.0;
    if (shaded)
    {
        if (own.w == 0.0 && min(own.r, min(own.g, own.b)) >= 1.0)
            discard;  // no shadow
        if (own.w < 0.0)
            return float4(own.rgb, 1.0);
    }

    float z = SceneDepth.Load(int3(px, 0));
    if (Params.x > 0.5 ? (z <= 1e-6) : (z >= 0.999999))
        discard;  // sky
    float3 rel = RelAt(pos.xy, z);
    float3 dx, dy;
    float bend;
    float3 n = SurfaceNormal(pos.xy, z, rel, dx, dy, bend);

    // Weight = scene brightness: the area loses the same light it lost before.
    float taken = Origin.w > 0.5 ? max(dot(Scene.Load(int3(px, 0)), kLuma), 1e-4) : 1.0;
    float3 sum = own.rgb * taken;

    [branch]
    if (!shaded)
    {
        // The 4 neighbors were computed: uses the average of those on this surface.
        sum = 0.0;
        taken = 0.0;
        float low = 1.0;
        float high = 0.0;
        [loop]
        for (uint k = 0; k < 4; ++k)
        {
            int2 at = px + (k < 2 ? int2(k * 2 - 1, 0) : int2(0, k * 2 - 5));
            float4 other = ShadeAt(at);
            float3 away = RelAt(at + 0.5, NeighborZ(at + 0.5)) - rel;
            if (other.w < 0.0 || abs(dot(away, n)) > 0.05 + 0.1 * length(away))
                continue;
            float weight = Origin.w > 0.5 ? max(dot(Scene.Load(int3(at, 0)), kLuma), 1e-4) : 1.0;
            sum += other.rgb * weight;
            taken += weight;
            low = min(low, other.w);
            high = max(high, other.w);
        }
        // Thin part, or no usable neighbor: computes this pixel in full.
        [branch]
        if (taken <= 0.0 || Contour(bend, z))
            return float4(ShadePixel(pos.xy).rgb, 1.0);
        if (high - low > 0.08)
            return float4(sum / taken, 1.0);  // edge of the shadow
        own.w = 0.5 * (low + high);
        if (high <= 0.0 && min(sum.r, min(sum.g, sum.b)) >= taken)
            discard;
    }

    float2 reach = clamp(kGrain / max(float2(length(dx), length(dy)), 1e-4), 2.0, 32.0);
    [loop]
    for (uint i = 1; i < GRAIN_TAPS; ++i)
    {
        float turn = i * 2.39996323;
        int2 at = int2(pos.xy + float2(cos(turn), sin(turn)) * sqrt(i / (float)GRAIN_TAPS) * reach);
        at.x += Shaded(at) ? 0 : 1;
        float4 other = ShadeAt(at);
        float3 away = RelAt(at + 0.5, NeighborZ(at + 0.5)) - rel;
        if (abs(other.w - own.w) > 0.08 || abs(dot(away, n)) > 0.3 + 0.2 * length(away))
            continue;  // another part of the shadow, or another surface
        float weight = Origin.w > 0.5 ? max(dot(Scene.Load(int3(at, 0)), kLuma), 1e-4) : 1.0;
        sum += other.rgb * weight;
        taken += weight;
    }
    return float4(sum / taken, 1.0);
}
)hlsl";

        struct CasterGpu
        {
            XMFLOAT4 posRadius;
            XMFLOAT4 color;
            std::uint32_t ids[2];
            float range[2];
        };
        struct FillGpu
        {
            XMFLOAT4 posRadius;
            XMFLOAT4 color;
            std::uint32_t ids[4];
        };
        struct RoomGpu
        {
            XMFLOAT4 center;
            XMFLOAT4 axis[3];
        };
        struct ShadowConstants
        {
            XMFLOAT4X4 invViewProj;
            XMFLOAT4 origin;
            XMFLOAT4 eyeRel;
            XMFLOAT4 viewport;
            XMFLOAT4 params;
            XMFLOAT4 ambient;
            std::uint32_t counts[4];
            XMFLOAT4 viewAxis[3];
            CasterGpu casters[core::kMaxLights];
            FillGpu fills[engine::kMaxFillLights];
            RoomGpu rooms[engine::kMaxRoomBoxes];
        };
        static_assert(sizeof(ShadowConstants) == 64 + 9 * 16 + 32 * 48 + 32 * 48 + 48 * 64);

        [[nodiscard]] XMFLOAT4 Pack(const XMFLOAT3& a_v, float a_w) { return { a_v.x, a_v.y, a_v.z, a_w }; }

        // Camera axes in the world (right, up, forward), taken from the inverse:
        // v * M takes the screen to the space relative to the origin.
        void ViewAxes(const XMFLOAT4X4& a_inv, bool a_reversedZ, XMFLOAT4 (&a_out)[3])
        {
            using namespace DirectX;
            const XMMATRIX inv = XMLoadFloat4x4(&a_inv);
            const auto at = [&](float x, float y, float z) { return XMVector3TransformCoord(XMVectorSet(x, y, z, 1.f), inv); };
            const XMVECTOR right = XMVector3Normalize(at(1.f, 0.f, 0.5f) - at(-1.f, 0.f, 0.5f));
            const XMVECTOR up = XMVector3Normalize(at(0.f, 1.f, 0.5f) - at(0.f, -1.f, 0.5f));
            XMVECTOR forward = XMVector3Cross(up, right);
            const XMVECTOR away = at(0.f, 0.f, a_reversedZ ? 0.1f : 0.9f) - at(0.f, 0.f, a_reversedZ ? 0.9f : 0.1f);
            if (XMVectorGetX(XMVector3Dot(forward, away)) < 0.f)
            {
                forward = -forward;
            }
            XMStoreFloat4(&a_out[0], right);
            XMStoreFloat4(&a_out[1], up);
            XMStoreFloat4(&a_out[2], forward);
        }

        // The 4 side planes of the camera, which go through the eye. A light entirely outside one
        // of them reaches no pixel and does not need to go to the shader.
        class Frustum
        {
        public:
            explicit Frustum(const OverlayCamera& a_cam)
            {
                using namespace DirectX;
                const XMMATRIX inv = XMLoadFloat4x4(&a_cam.invViewProjRow);
                const XMVECTOR eye = XMLoadFloat3(&a_cam.eyeRel);
                eye_ = eye + XMLoadFloat3(&a_cam.origin);
                const auto ray = [&](float x, float y) {
                    return XMVector3Normalize(XMVector3TransformCoord(XMVectorSet(x, y, 0.5f, 1.f), inv) - eye);
                };
                const XMVECTOR corner[4]{ ray(-1.f, -1.f), ray(1.f, -1.f), ray(1.f, 1.f), ray(-1.f, 1.f) };
                const XMVECTOR middle = ray(0.f, 0.f);
                for (std::size_t i = 0; i < 4; ++i)
                {
                    const XMVECTOR side = XMVector3Normalize(XMVector3Cross(corner[i], corner[(i + 1) % 4]));
                    planes_[i] = XMVectorGetX(XMVector3Dot(side, middle)) < 0.f ? -side : side;
                }
            }

            [[nodiscard]] bool Reaches(const XMFLOAT3& a_center, float a_radius) const
            {
                using namespace DirectX;
                const XMVECTOR to = XMLoadFloat3(&a_center) - eye_;
                return std::ranges::none_of(planes_, [&](const XMVECTOR& p) { return XMVectorGetX(XMVector3Dot(p, to)) < -a_radius - 1.f; });
            }

        private:
            DirectX::XMVECTOR eye_{};
            std::array<DirectX::XMVECTOR, 4> planes_{};
        };

        constexpr std::string_view kCode{ kShaderSource, sizeof(kShaderSource) - 1 };
        constexpr ShaderSource kVertexShader{ "sombra", kCode, "VSMain", "vs_5_0" };
        constexpr ShaderSource kPixelShader{ "sombra", kCode, "PSMain", "ps_5_0" };
        constexpr ShaderSource kSmoothShader{ "sombra", kCode, "SmoothMain", "ps_5_0" };
    }  // namespace

    void GpuTimer::Create(ID3D11Device* a_dev)
    {
        const D3D11_QUERY_DESC disjoint{ D3D11_QUERY_TIMESTAMP_DISJOINT, 0 };
        const D3D11_QUERY_DESC stamp{ D3D11_QUERY_TIMESTAMP, 0 };
        for (auto& s : slots_)
        {
            if (FAILED(a_dev->CreateQuery(&disjoint, s.disjoint.GetAddressOf())) ||
                FAILED(a_dev->CreateQuery(&stamp, s.begin.GetAddressOf())) ||
                FAILED(a_dev->CreateQuery(&stamp, s.middle.GetAddressOf())) ||
                FAILED(a_dev->CreateQuery(&stamp, s.end.GetAddressOf())))
            {
                logger::warn("Sombra: sem timestamp queries; custo de GPU nao sera medido.");
                return;
            }
        }
        ready_ = true;
    }

    std::optional<float> GpuTimer::Collect(ID3D11DeviceContext* a_ctx, Slot& a_slot)
    {
        D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj{};
        UINT64 t0 = 0;
        UINT64 maps = 0;
        UINT64 t1 = 0;
        // DONOTFLUSH and no waiting: if it is not ready yet, tries again later.
        if (a_ctx->GetData(a_slot.disjoint.Get(), &dj, sizeof(dj), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK ||
            a_ctx->GetData(a_slot.begin.Get(), &t0, sizeof(t0), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK ||
            a_ctx->GetData(a_slot.middle.Get(), &maps, sizeof(maps), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK ||
            a_ctx->GetData(a_slot.end.Get(), &t1, sizeof(t1), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK)
        {
            return std::nullopt;
        }
        a_slot.pending = false;
        if (dj.Disjoint || dj.Frequency == 0 || t1 < t0)
        {
            return std::nullopt;
        }
        const auto toMs = [&](UINT64 a_ticks) {
            return static_cast<float>(static_cast<double>(a_ticks) * 1000.0 / static_cast<double>(dj.Frequency));
        };
        const auto ms = toMs(t1 - t0);
        samples_.push_back(ms);
        if (a_slot.drewMaps && maps >= t0)
        {
            mapSamples_.push_back(toMs(maps - t0));
        }
        return ms;
    }

    std::optional<float> GpuTimer::Begin(ID3D11DeviceContext* a_ctx)
    {
        active_ = false;
        if (!ready_)
        {
            return std::nullopt;
        }
        auto& s = slots_[next_];
        const auto measured = s.pending ? Collect(a_ctx, s) : std::nullopt;
        if (s.pending)
        {
            return std::nullopt;  // GPU running late: skips the measurement of this frame
        }
        a_ctx->Begin(s.disjoint.Get());
        a_ctx->End(s.begin.Get());
        active_ = true;
        return measured;
    }

    void GpuTimer::MapsDone(ID3D11DeviceContext* a_ctx)
    {
        if (active_)
        {
            a_ctx->End(slots_[next_].middle.Get());
        }
    }

    void GpuTimer::End(ID3D11DeviceContext* a_ctx, std::uint32_t a_casters, std::uint32_t a_mapsRendered)
    {
        maps_ += a_mapsRendered;
        if (active_)
        {
            auto& s = slots_[next_];
            a_ctx->End(s.end.Get());
            a_ctx->End(s.disjoint.Get());
            s.pending = true;
            s.drewMaps = a_mapsRendered > 0;
            next_ = (next_ + 1) % slots_.size();
        }
        const auto now = std::chrono::steady_clock::now();
        if (!samples_.empty() && now >= nextLog_)
        {
            // Median: with time to spare the GPU stops in the middle of the pass, and some
            // frames measure the wait, not the cost (see render/LoadGuard.h).
            std::ranges::sort(samples_);
            const auto waits = samples_.end() - std::ranges::upper_bound(samples_, 8.f);
            std::ranges::sort(mapSamples_);
            logger::info("Sombra: custo na GPU {:.2f} ms (mediana de {}; {} acima de 8 ms), {} chamas agora, {} mapas refeitos "
                         "({:.2f} ms nos {} quadros que refizeram) | CPU: pior quadro {:.2f} ms.",
                samples_[samples_.size() / 2], samples_.size(), waits, a_casters, maps_,
                mapSamples_.empty() ? 0.f : mapSamples_[mapSamples_.size() / 2], mapSamples_.size(), engine::TakeUpdatePeakMs());
            mapSamples_.clear();
            maps_ = 0;
            samples_.clear();
            nextLog_ = now + std::chrono::seconds(10);
        }
    }

    bool OverlayPass::Ready(ID3D11Device* a_dev)
    {
        if (failed_)
        {
            return false;
        }
        if (raster_)
        {
            return true;
        }
        if (!ShadersReady())
        {
            return false;  // still compiling; the shadow appears when it is done
        }
        failed_ = !Create(a_dev);
        return !failed_;
    }

    void OverlayPass::PrepareShaders()
    {
        PrepareShader(kVertexShader);
        PrepareShader(kPixelShader);
        PrepareShader(kSmoothShader);
        ShadowMaps::PrepareShaders();
        GlowPass::PrepareShaders();
    }

    bool OverlayPass::Create(ID3D11Device* a_dev)
    {
        const auto& vsCode = GetShader(kVertexShader);
        const auto& psCode = GetShader(kPixelShader);
        const auto& smoothCode = GetShader(kSmoothShader);
        if (vsCode.empty() || psCode.empty() || smoothCode.empty())
        {
            return false;
        }

        D3D11_BUFFER_DESC cbDesc{};
        cbDesc.ByteWidth = sizeof(ShadowConstants);
        cbDesc.Usage = D3D11_USAGE_DYNAMIC;
        cbDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        cbDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;

        // destination * shader color (1 - alpha per channel); destination alpha untouched.
        D3D11_BLEND_DESC bd{};
        auto& rt = bd.RenderTarget[0];
        rt.BlendEnable = TRUE;
        rt.SrcBlend = D3D11_BLEND_ZERO;
        rt.DestBlend = D3D11_BLEND_SRC_COLOR;
        rt.BlendOp = D3D11_BLEND_OP_ADD;
        rt.SrcBlendAlpha = D3D11_BLEND_ZERO;
        rt.DestBlendAlpha = D3D11_BLEND_ONE;
        rt.BlendOpAlpha = D3D11_BLEND_OP_ADD;
        rt.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;

        D3D11_DEPTH_STENCIL_DESC dsd{};
        dsd.DepthEnable = FALSE;
        dsd.StencilEnable = FALSE;

        D3D11_RASTERIZER_DESC rsd{};
        rsd.FillMode = D3D11_FILL_SOLID;
        rsd.CullMode = D3D11_CULL_NONE;
        rsd.DepthClipEnable = TRUE;

        D3D11_SAMPLER_DESC raw{};
        raw.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        raw.AddressU = raw.AddressV = raw.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        raw.MaxLOD = D3D11_FLOAT32_MAX;

        if (FAILED(a_dev->CreateVertexShader(vsCode.data(), vsCode.size(), nullptr, vs_.GetAddressOf())) ||
            FAILED(a_dev->CreatePixelShader(psCode.data(), psCode.size(), nullptr, ps_.GetAddressOf())) ||
            FAILED(a_dev->CreatePixelShader(smoothCode.data(), smoothCode.size(), nullptr, smoothPs_.GetAddressOf())) ||
            FAILED(a_dev->CreateBuffer(&cbDesc, nullptr, cb_.GetAddressOf())) ||
            FAILED(a_dev->CreateSamplerState(&raw, rawSampler_.GetAddressOf())) ||
            FAILED(a_dev->CreateBlendState(&bd, blend_.GetAddressOf())) ||
            FAILED(a_dev->CreateDepthStencilState(&dsd, noDepth_.GetAddressOf())) ||
            FAILED(a_dev->CreateRasterizerState(&rsd, raster_.GetAddressOf())))
        {
            logger::critical("Sombra: falha criando shaders/estados D3D11.");
            return false;
        }
        if (!maps_.Create(a_dev) || !glow_.Create(a_dev))
        {
            return false;
        }
        timer_.Create(a_dev);
        logger::info("Sombra: shaders e estados criados.");
        return true;
    }

    ID3D11ShaderResourceView* OverlayPass::CopyScene(ID3D11Device* a_dev, ID3D11DeviceContext* a_ctx, ID3D11Texture2D* a_scene)
    {
        if (sceneFailed_ || !a_scene)
        {
            return nullptr;
        }
        D3D11_TEXTURE2D_DESC want{};
        a_scene->GetDesc(&want);
        D3D11_TEXTURE2D_DESC have{};
        if (sceneCopy_)
        {
            sceneCopy_->GetDesc(&have);
        }
        if (!sceneSRV_ || have.Width != want.Width || have.Height != want.Height || have.Format != want.Format)
        {
            sceneSRV_.Reset();
            sceneCopy_.Reset();
            want.Usage = D3D11_USAGE_DEFAULT;
            want.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            want.CPUAccessFlags = 0;
            want.MiscFlags = 0;
            if (want.SampleDesc.Count != 1 || want.MipLevels != 1 || want.ArraySize != 1 ||
                FAILED(a_dev->CreateTexture2D(&want, nullptr, sceneCopy_.GetAddressOf())) ||
                FAILED(a_dev->CreateShaderResourceView(sceneCopy_.Get(), nullptr, sceneSRV_.GetAddressOf())))
            {
                sceneFailed_ = true;
                sceneSRV_.Reset();
                logger::warn("Sombra: nao deu para copiar a cena (formato {}); faixas de luz da janela ficam sem protecao.",
                    static_cast<int>(want.Format));
                return nullptr;
            }
        }
        a_ctx->CopyResource(sceneCopy_.Get(), a_scene);
        return sceneSRV_.Get();
    }

    bool OverlayPass::ShadeTarget(ID3D11Device* a_dev, ID3D11RenderTargetView* a_rtv)
    {
        // Same size as the target: the second step reads pixel by pixel.
        ComPtr<ID3D11Resource> resource;
        a_rtv->GetResource(resource.GetAddressOf());
        ComPtr<ID3D11Texture2D> target;
        if (shadeFailed_ || FAILED(resource.As(&target)))
        {
            return false;
        }
        D3D11_TEXTURE2D_DESC want{};
        target->GetDesc(&want);
        if (shadeRTV_ && shadeWidth_ == want.Width && shadeHeight_ == want.Height)
        {
            return true;
        }
        shadeRTV_.Reset();
        shadeSRV_.Reset();
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = (want.Width + 1) / 2;  // checkerboard, see PSMain in the shader
        desc.Height = want.Height;
        desc.MipLevels = 1;
        desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
        desc.SampleDesc.Count = 1;
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        ComPtr<ID3D11Texture2D> texture;
        if (FAILED(a_dev->CreateTexture2D(&desc, nullptr, texture.GetAddressOf())) ||
            FAILED(a_dev->CreateRenderTargetView(texture.Get(), nullptr, shadeRTV_.GetAddressOf())) ||
            FAILED(a_dev->CreateShaderResourceView(texture.Get(), nullptr, shadeSRV_.GetAddressOf())))
        {
            shadeFailed_ = true;
            shadeRTV_.Reset();
            shadeSRV_.Reset();
            logger::warn("Sombra: nao deu para criar a etapa que alisa o relevo; a sombra sai sem ela.");
            return false;
        }
        shadeWidth_ = want.Width;
        shadeHeight_ = want.Height;
        return true;
    }

    void OverlayPass::Draw(ID3D11Device* a_dev, ID3D11DeviceContext* a_ctx, ID3D11RenderTargetView* a_rtv,
        ID3D11ShaderResourceView* a_depthSRV, ID3D11Texture2D* a_scene, ID3D11ShaderResourceView* a_albedoSRV,
        ID3D11ShaderResourceView* a_normalSRV, const D3D11_VIEWPORT& a_vp, const OverlayCamera& a_cam, const engine::ShadowFrame& a_frame, OverlayMode a_mode)
    {
        if (!a_frame.valid || a_frame.casterCount == 0)
        {
            return;
        }

        D3DStateGuard guard(a_ctx);
        // The game may have left the scene bound as a texture, and here it is the target.
        ID3D11ShaderResourceView* noSrvs[6]{};
        a_ctx->PSSetShaderResources(0, 6, noSrvs);

        if (const auto cost = timer_.Begin(a_ctx))  // the maps and the scene copy are part of the cost
        {
            guard_.AddCost(*cost);
        }
        if (guard_.Frame(std::chrono::steady_clock::now(), a_frame.budgetMs))
        {
            engine::SetCasterLimit(guard_.CasterLimit());
            logger::info("Protecao de desempenho: nivel {} de {} (quadro {:.1f} ms, sombra {:.2f} ms).", guard_.Level(),
                LoadGuard::kLevels - 1, guard_.FrameMs(), guard_.CostMs());
        }
        const Frustum view(a_cam);
        std::uint32_t onScreen = 0;
        for (std::uint32_t n = 0; n < a_frame.casterCount; ++n)
        {
            const auto& c = a_frame.casters[n];
            const auto& map = maps_.Get(c.slot);  // the stored map may be one step behind the light
            if (view.Reaches(c.position, c.mapRange) || (map.valid && map.lightId == c.id && view.Reaches(map.position, c.radius)))
            {
                onScreen |= 1u << n;
            }
        }
        maps_.Update(a_ctx, a_frame, onScreen);
        timer_.MapsDone(a_ctx);
        ID3D11ShaderResourceView* sceneSRV =
            a_albedoSRV && a_mode == OverlayMode::kShadow ? CopyScene(a_dev, a_ctx, a_scene) : nullptr;

        const bool smooth = a_mode == OverlayMode::kShadow && a_normalSRV && ShadeTarget(a_dev, a_rtv);

        ShadowConstants cb{};
        cb.invViewProj = a_cam.invViewProjRow;
        cb.origin = Pack(a_cam.origin, sceneSRV ? 1.f : 0.f);
        cb.eyeRel = Pack(a_cam.eyeRel, a_frame.ambientWeight);
        cb.viewport = { a_vp.TopLeftX, a_vp.TopLeftY, a_vp.Width, a_vp.Height };
        cb.params = { a_cam.reversedZ ? 1.f : 0.f, a_frame.softness, a_frame.alphaMax, a_frame.strength };
        cb.ambient = Pack(a_frame.ambient, a_frame.epsilon);
        ViewAxes(a_cam.invViewProjRow, a_cam.reversedZ, cb.viewAxis);
        cb.viewAxis[0].w = a_normalSRV ? 1.f : 0.f;
        cb.counts[2] = smooth ? 2u : static_cast<std::uint32_t>(a_mode);
        cb.counts[3] = a_frame.roomBoxCount;
        for (std::uint32_t n = 0; n < a_frame.casterCount; ++n)
        {
            const auto& c = a_frame.casters[n];
            const auto& map = maps_.Get(c.slot);
            if (!view.Reaches(map.valid ? map.position : c.position, c.radius))
            {
                continue;
            }
            const std::uint32_t i = cb.counts[0]++;
            // Light and map at the same position, even if the new map is still waiting its turn.
            cb.casters[i].posRadius = Pack(map.valid ? map.position : c.position, c.radius);
            cb.casters[i].color = Pack(c.color, map.valid ? c.fade * map.shown : 0.f);
            cb.casters[i].ids[0] = c.slot | static_cast<std::uint32_t>(DirectX::PackedVector::XMConvertFloatToHalf(c.gain)) << 16;
            cb.casters[i].ids[1] = c.roomMask;
            cb.casters[i].range[0] = std::max(map.range, 1.f);
            cb.casters[i].range[1] = c.sizeBias;
        }
        for (std::uint32_t n = 0; n < a_frame.fillCount; ++n)
        {
            const auto& l = a_frame.fills[n];
            if (!view.Reaches(l.position, l.radius))
            {
                continue;
            }
            cb.fills[cb.counts[1]++] = { Pack(l.position, l.radius), Pack(l.color, l.fullWeight ? 1.f : 0.f),
                { 0u, l.roomMask, std::bit_cast<std::uint32_t>(l.sizeBias), 0u } };
        }
        for (std::uint32_t i = 0; i < a_frame.roomBoxCount; ++i)
        {
            const auto& b = a_frame.rooms[i];
            cb.rooms[i].center = Pack(b.center, static_cast<float>(b.room));
            cb.rooms[i].axis[0] = Pack(b.axis[0], b.half.x);
            cb.rooms[i].axis[1] = Pack(b.axis[1], b.half.y);
            cb.rooms[i].axis[2] = Pack(b.axis[2], b.half.z);
        }

        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (FAILED(a_ctx->Map(cb_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
        {
            timer_.End(a_ctx, a_frame.casterCount, maps_.TakeRenderCount());
            return;
        }
        std::memcpy(mapped.pData, &cb, sizeof(cb));
        a_ctx->Unmap(cb_.Get(), 0);

        // No DSV: the kMAIN depth comes in as an SRV (t0).
        ID3D11RenderTargetView* firstTarget = smooth ? shadeRTV_.Get() : a_rtv;
        a_ctx->OMSetRenderTargets(1, &firstTarget, nullptr);
        if (smooth)
        {
            constexpr float kNoShadow[4]{ 1.f, 1.f, 1.f, 0.f };
            a_ctx->ClearRenderTargetView(firstTarget, kNoShadow);
        }
        D3D11_VIEWPORT half = a_vp;
        half.TopLeftX = std::floor(a_vp.TopLeftX / 2.f);
        half.Width = std::ceil(a_vp.Width / 2.f);
        a_ctx->RSSetViewports(1, smooth ? &half : &a_vp);

        a_ctx->IASetInputLayout(nullptr);
        a_ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

        a_ctx->VSSetShader(vs_.Get(), nullptr, 0);
        a_ctx->PSSetShader(ps_.Get(), nullptr, 0);
        a_ctx->GSSetShader(nullptr, nullptr, 0);
        a_ctx->HSSetShader(nullptr, nullptr, 0);
        a_ctx->DSSetShader(nullptr, nullptr, 0);

        ID3D11ShaderResourceView* srvs[] = { a_depthSRV, sceneSRV, sceneSRV ? a_albedoSRV : nullptr, maps_.SRV(), a_normalSRV };
        a_ctx->PSSetShaderResources(0, 5, srvs);
        ID3D11SamplerState* samplers[] = { maps_.Sampler(), rawSampler_.Get() };
        a_ctx->PSSetSamplers(0, 2, samplers);
        ID3D11Buffer* cbs[] = { cb_.Get() };
        a_ctx->PSSetConstantBuffers(0, 1, cbs);

        a_ctx->OMSetBlendState(smooth ? nullptr : blend_.Get(), nullptr, 0xFFFFFFFF);
        a_ctx->OMSetDepthStencilState(noDepth_.Get(), 0);
        a_ctx->RSSetState(raster_.Get());

        a_ctx->Draw(3, 0);
        if (smooth)
        {
            // Releases the texture as a target before reading from it.
            a_ctx->OMSetRenderTargets(1, &a_rtv, nullptr);
            ID3D11ShaderResourceView* shade = shadeSRV_.Get();
            a_ctx->PSSetShaderResources(5, 1, &shade);
            a_ctx->RSSetViewports(1, &a_vp);
            a_ctx->PSSetShader(smoothPs_.Get(), nullptr, 0);
            a_ctx->OMSetBlendState(blend_.Get(), nullptr, 0xFFFFFFFF);
            a_ctx->Draw(3, 0);
        }
        if (sceneSRV && a_frame.glow)
        {
            // Lit glass: gives back the original scene. Target, viewport and t0/t1 are already bound.
            std::vector<const engine::GlowMesh*> lit;
            for (const auto& g : *a_frame.glow)
            {
                if (view.Reaches(g.mesh.center, g.mesh.radius))
                {
                    lit.push_back(&g);
                }
            }
            glow_.Draw(a_ctx, lit, a_cam.invViewProjRow, a_cam.origin, a_vp);
        }
        timer_.End(a_ctx, a_frame.casterCount, maps_.TakeRenderCount());
    }
}  // namespace sp::render
