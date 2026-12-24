// EARLY DRAFT, NOT USED by the plugin. The shader in use is embedded in
// src/render/OverlayPass.cpp. Kept as a reference for the box-based model.
//
// Mirrors the math tested in src/core/{RaySlab,Attenuation,Alpha}.cpp
// (see docs/validation/core_linux_build.md).
//
// It never got past these open points (see docs/experiments/E4.md):
//   - camera cbuffer (inverse view-projection matrix) to rebuild the world
//     position from the depth;
//   - depth convention (0..1 or reversed) used by the game at this point;
//   - slot of the depth buffer as an SRV (t0 is a guess).

Texture2D<float> DepthTexture : register(t0);
SamplerState PointSampler : register(s0);

cbuffer CameraCB : register(b0)
{
    // Assumed layout (inverse of view * projection, plus the camera position).
    row_major float4x4 InvViewProj;
    float3 CameraWorldPos;
    float _padCamera;
};

struct Obb
{
    float4 centerAndPad;
    float4 rotationQuat;
    float4 halfExtentAndPad;
};

struct Light
{
    float4 positionAndRadius;       // xyz = position, w = radius
    float4 colorAndInverseSquare;   // rgb = color already scaled by fade*lodDimmer, w = 0/1 flag
    uint occluderCount;
    uint occluderOffset;
    uint2 pad;
};

// Must match src/core/Limits.h (kMaxLights, kMaxOccludersPerLight).
#define MAX_LIGHTS 6
#define MAX_OCCLUDERS (MAX_LIGHTS * 12)

cbuffer FrameDataCB : register(b1)
{
    uint lightCount;
    float alphaMax;
    float softness;
    float epsilon;
    float4 ambientEstimate;  // scalar approximation
    Light lights[MAX_LIGHTS];
    Obb occluders[MAX_OCCLUDERS];
};

// Rotates 'v' by the inverse of the quaternion 'q' (same as
// sp::core::Obb::ToLocal/ToLocalDirection in C++).
float3 RotateByInverseQuat(float3 v, float4 q)
{
    float4 qInv = float4(-q.xyz, q.w) / dot(q, q);
    float3 t = 2.0 * cross(qInv.xyz, v);
    return v + qInv.w * t + cross(qInv.xyz, t);
}

float3 ToLocal(Obb box, float3 worldPoint)
{
    return RotateByInverseQuat(worldPoint - box.centerAndPad.xyz, box.rotationQuat);
}

float3 ToLocalDirection(Obb box, float3 worldDir)
{
    return RotateByInverseQuat(worldDir, box.rotationQuat);
}

// Same logic as sp::core::IntersectRayObb (slab test). Returns false if there
// is no intersection; otherwise fills tEnter/tExit.
bool IntersectRayObb(Obb box, float3 origin, float3 direction, float tMin, float tMax,
                     out float tEnter, out float tExit)
{
    float3 localOrigin = ToLocal(box, origin);
    float3 localDir = ToLocalDirection(box, direction);

    tEnter = tMin;
    tExit = tMax;

    float originArr[3] = { localOrigin.x, localOrigin.y, localOrigin.z };
    float dirArr[3]    = { localDir.x, localDir.y, localDir.z };
    float extentArr[3] = { box.halfExtentAndPad.x, box.halfExtentAndPad.y, box.halfExtentAndPad.z };

    [unroll]
    for (int axis = 0; axis < 3; ++axis)
    {
        float d = dirArr[axis];
        float o = originArr[axis];
        float e = extentArr[axis];

        if (abs(d) < 1e-8)
        {
            if (o < -e || o > e)
            {
                return false;
            }
            continue;
        }

        float t1 = (-e - o) / d;
        float t2 = (e - o) / d;
        if (t1 > t2) { float tmp = t1; t1 = t2; t2 = tmp; }

        tEnter = max(tEnter, t1);
        tExit = min(tExit, t2);
        if (tEnter > tExit)
        {
            return false;
        }
    }
    return true;
}

// Mirrors sp::core::ContainsPoint and the bias of SegmentOccludedByObb
// (light/receiver inside the bounds => no shadow from this box; segment
// shortened near the pixel to avoid shadow z-fighting).
static const float kSurfaceBias = 1.0;  // world units

bool ContainsPoint(Obb box, float3 worldPoint)
{
    float3 p = abs(ToLocal(box, worldPoint));
    return p.x <= box.halfExtentAndPad.x
        && p.y <= box.halfExtentAndPad.y
        && p.z <= box.halfExtentAndPad.z;
}

// Visibility of ONE light at a pixel, considering all of its occluders
// (same as sp::core::SegmentOccludedByObb + CombineVisibility).
float ComputeLightVisibility(Light light, float3 pixelWorldPos)
{
    float3 lightPos = light.positionAndRadius.xyz;
    float3 dir = pixelWorldPos - lightPos;
    float len = length(dir);
    float tMaxSeg = 1.0 - kSurfaceBias / max(len, 1e-6);

    float visibility = 1.0;
    for (uint k = 0; k < light.occluderCount && tMaxSeg > 0.0; ++k)
    {
        Obb box = occluders[light.occluderOffset + k];
        if (ContainsPoint(box, lightPos) || ContainsPoint(box, pixelWorldPos))
        {
            continue;
        }
        float tEnter, tExit;
        bool hit = IntersectRayObb(box, lightPos, dir, 0.0, tMaxSeg, tEnter, tExit);
        if (hit && tExit > tEnter)
        {
            // Penumbra from the distance of the ray to the edge (mirrors
            // sp::core::OccluderVisibility): depth of the midpoint of the chord to the
            // closest face, width = softness * smallest half extent.
            float tMid = 0.5 * (tEnter + tExit);
            float3 p = ToLocal(box, lightPos + dir * tMid);
            float3 e = box.halfExtentAndPad.xyz;
            float3 q = abs(p) - e;
            float depth = max(-max(q.x, max(q.y, q.z)), 0.0);
            float minHalf = min(e.x, min(e.y, e.z));
            float width = saturate(softness) * minHalf;

            float occlusion = 1.0;
            if (width > 1e-6)
            {
                float t = saturate(depth / width);
                occlusion = t * t * (3.0 - 2.0 * t);
            }
            visibility *= 1.0 - occlusion;
        }
    }
    return visibility;
}

// Vanilla attenuation, identical to sp::core::VanillaAttenuation.
float VanillaAttenuation(float distance, float radius)
{
    if (radius <= 0.0) return 0.0;
    float x = saturate(distance / radius);
    return 1.0 - x * x;
}

float4 main(float4 svPosition : SV_Position, float2 uv : TEXCOORD0) : SV_Target
{
    // Placeholder: samples the depth but does not use it to rebuild
    // 'worldPos' correctly.
    float depth = DepthTexture.Sample(PointSampler, uv);

    float4 clipPos = float4(uv * 2.0 - 1.0, depth, 1.0);
    clipPos.y = -clipPos.y;
    float4 worldPos4 = mul(clipPos, InvViewProj);
    float3 worldPos = worldPos4.xyz / worldPos4.w;

    float3 blockedEnergy = 0.0;
    float3 totalEnergy = ambientEstimate.rgb;

    [loop]
    for (uint i = 0; i < lightCount; ++i)
    {
        Light L = lights[i];
        float dist = length(worldPos - L.positionAndRadius.xyz);

        float atten = VanillaAttenuation(dist, L.positionAndRadius.w);
        float3 contribution = L.colorAndInverseSquare.rgb * atten;

        float v = ComputeLightVisibility(L, worldPos);

        blockedEnergy += (1.0 - v) * contribution;
        totalEnergy += contribution;
    }

    float3 alpha = saturate(blockedEnergy / max(totalEnergy, float3(epsilon, epsilon, epsilon)));
    alpha = min(alpha, float3(alphaMax, alphaMax, alphaMax));

    // Multiplicative overlay: the blend state does dest * (1 - alpha).
    // The overlay color does not matter (RGB=0); only alpha does.
    return float4(0, 0, 0, dot(alpha, float3(0.333, 0.333, 0.334)));
}
