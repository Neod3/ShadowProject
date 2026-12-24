// EARLY DRAFT, NOT USED by the plugin (see overlay_ps.hlsl).
//
// Full screen triangle, without a vertex buffer. The pixel shader decides, per
// pixel, which lights of FrameData affect that point.

struct VsOutput
{
    float4 position : SV_Position;
    float2 uv       : TEXCOORD0;
};

VsOutput main(uint vertexId : SV_VertexID)
{
    VsOutput o;
    // Classic full screen triangle trick from the vertexId (0,1,2).
    float2 uv = float2((vertexId << 1) & 2, vertexId & 2);
    o.position = float4(uv * float2(2, -2) + float2(-1, 1), 0, 1);
    o.uv = uv;
    return o;
}
