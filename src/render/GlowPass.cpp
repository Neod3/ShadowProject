#include "PCH.h"
#include "render/GlowPass.h"

#include "render/ShaderCache.h"

#include <cstring>

namespace sp::render
{
    namespace
    {
        using DirectX::XMFLOAT4;
        using DirectX::XMFLOAT4X4;

        constexpr char kGlowShader[] = R"hlsl(
cbuffer GlowCB : register(b0)
{
    row_major float4x4 ViewProj;  // relative to the origin -> screen
    row_major float4x4 InvViewProj;
    float4 World[3];  // rows of the part's matrix, relative to the origin
    float4 Viewport;  // x, y, width, height
    float4 Uv;        // offset, scale
    float4 Emissive;
};

Texture2D<float> SceneDepth : register(t0);
Texture2D<float3> Scene : register(t1);  // before the shadow
Texture2D<float3> Glow : register(t2);
SamplerState GlowSampler : register(s0);

struct Varyings
{
    float4 pos : SV_Position;
    float3 rel : TEXCOORD0;
    float2 uv : TEXCOORD1;
};

Varyings VSMain(float3 local : POSITION, float2 uv : TEXCOORD)
{
    float4 p = float4(local, 1.0);
    Varyings o;
    o.rel = float3(dot(World[0], p), dot(World[1], p), dot(World[2], p));
    o.pos = mul(float4(o.rel, 1.0), ViewProj);
    o.uv = uv * Uv.zw + Uv.xy;
    return o;
}

float4 PSMain(Varyings i) : SV_Target
{
    float3 normal = normalize(cross(ddx(i.rel), ddy(i.rel)));
    float glow = dot(Glow.Sample(GlowSampler, i.uv) * Emissive.rgb, float3(0.2126, 0.7152, 0.0722));

    // Is what is on screen here really this part, and not something in front of it?
    int3 px = int3(i.pos.xy, 0);
    float2 ndc = (i.pos.xy - Viewport.xy) / Viewport.zw * float2(2.0, -2.0) + float2(-1.0, 1.0);
    float4 seen = mul(float4(ndc, SceneDepth.Load(px), 1.0), InvViewProj);
    float3 away = seen.xyz / seen.w - i.rel;
    float keep = smoothstep(0.02, 0.15, glow);
    if (keep <= 0.0 || abs(dot(away, normal)) > 0.5 + 0.002 * i.pos.w)
        discard;
    return float4(Scene.Load(px), keep);
}
)hlsl";

        struct GlowConstants
        {
            XMFLOAT4X4 viewProj;
            XMFLOAT4X4 invViewProj;
            float world[3][4];
            XMFLOAT4 viewport;
            XMFLOAT4 uv;
            XMFLOAT4 emissive;
        };
        static_assert(sizeof(GlowConstants) == 224);

        constexpr std::string_view kCode{ kGlowShader, sizeof(kGlowShader) - 1 };
        constexpr ShaderSource kVertexShader{ "brilho", kCode, "VSMain", "vs_5_0" };
        constexpr ShaderSource kPixelShader{ "brilho", kCode, "PSMain", "ps_5_0" };
    }  // namespace

    void GlowPass::PrepareShaders()
    {
        PrepareShader(kVertexShader);
        PrepareShader(kPixelShader);
    }

    bool GlowPass::Create(ID3D11Device* a_dev)
    {
        const auto& vsCode = GetShader(kVertexShader);
        const auto& psCode = GetShader(kPixelShader);
        if (vsCode.empty() || psCode.empty())
        {
            return false;
        }

        // As in ShadowMaps: the texture coordinate comes in through slot 1.
        const D3D11_INPUT_ELEMENT_DESC elements[]{
            { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
            { "TEXCOORD", 0, DXGI_FORMAT_R16G16_FLOAT, 1, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        };

        D3D11_BUFFER_DESC cbDesc{};
        cbDesc.ByteWidth = sizeof(GlowConstants);
        cbDesc.Usage = D3D11_USAGE_DYNAMIC;
        cbDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        cbDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;

        D3D11_SAMPLER_DESC smp{};
        smp.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        smp.AddressU = smp.AddressV = smp.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
        smp.MaxLOD = D3D11_FLOAT32_MAX;

        // Blends the original scene on top; destination alpha untouched.
        D3D11_BLEND_DESC bd{};
        auto& rt = bd.RenderTarget[0];
        rt.BlendEnable = TRUE;
        rt.SrcBlend = D3D11_BLEND_SRC_ALPHA;
        rt.DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
        rt.BlendOp = D3D11_BLEND_OP_ADD;
        rt.SrcBlendAlpha = D3D11_BLEND_ZERO;
        rt.DestBlendAlpha = D3D11_BLEND_ONE;
        rt.BlendOpAlpha = D3D11_BLEND_OP_ADD;
        rt.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_RED | D3D11_COLOR_WRITE_ENABLE_GREEN | D3D11_COLOR_WRITE_ENABLE_BLUE;

        const D3D11_DEPTH_STENCIL_DESC dsd{};  // no test: the shader compares with t0

        D3D11_RASTERIZER_DESC rsd{};
        rsd.FillMode = D3D11_FILL_SOLID;
        rsd.CullMode = D3D11_CULL_NONE;
        rsd.DepthClipEnable = TRUE;

        if (FAILED(a_dev->CreateVertexShader(vsCode.data(), vsCode.size(), nullptr, vs_.GetAddressOf())) ||
            FAILED(a_dev->CreatePixelShader(psCode.data(), psCode.size(), nullptr, ps_.GetAddressOf())) ||
            FAILED(a_dev->CreateInputLayout(elements, 2, vsCode.data(), vsCode.size(), layout_.GetAddressOf())) ||
            FAILED(a_dev->CreateBuffer(&cbDesc, nullptr, cb_.GetAddressOf())) ||
            FAILED(a_dev->CreateSamplerState(&smp, sampler_.GetAddressOf())) ||
            FAILED(a_dev->CreateBlendState(&bd, blend_.GetAddressOf())) ||
            FAILED(a_dev->CreateDepthStencilState(&dsd, noDepth_.GetAddressOf())) ||
            FAILED(a_dev->CreateRasterizerState(&rsd, raster_.GetAddressOf())))
        {
            logger::critical("Brilho das janelas: falha criando shaders/estados D3D11.");
            return false;
        }
        return true;
    }

    void GlowPass::Draw(ID3D11DeviceContext* a_ctx, std::span<const engine::GlowMesh* const> a_meshes,
        const XMFLOAT4X4& a_invViewProjRow, const DirectX::XMFLOAT3& a_origin, const D3D11_VIEWPORT& a_vp)
    {
        if (a_meshes.empty())
        {
            return;
        }
        GlowConstants cb{};
        cb.invViewProj = a_invViewProjRow;
        DirectX::XMStoreFloat4x4(&cb.viewProj, DirectX::XMMatrixInverse(nullptr, DirectX::XMLoadFloat4x4(&a_invViewProjRow)));
        cb.viewport = { a_vp.TopLeftX, a_vp.TopLeftY, a_vp.Width, a_vp.Height };

        a_ctx->IASetInputLayout(layout_.Get());
        a_ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        a_ctx->VSSetShader(vs_.Get(), nullptr, 0);
        a_ctx->PSSetShader(ps_.Get(), nullptr, 0);
        a_ctx->VSSetConstantBuffers(0, 1, cb_.GetAddressOf());
        a_ctx->PSSetConstantBuffers(0, 1, cb_.GetAddressOf());
        a_ctx->PSSetSamplers(0, 1, sampler_.GetAddressOf());
        a_ctx->OMSetBlendState(blend_.Get(), nullptr, 0xFFFFFFFF);
        a_ctx->OMSetDepthStencilState(noDepth_.Get(), 0);
        a_ctx->RSSetState(raster_.Get());

        for (const auto* g : a_meshes)
        {
            const auto& m = g->mesh;
            ID3D11ShaderResourceView* const texture = engine::TextureView(m);
            if (!texture)
            {
                continue;
            }
            std::memcpy(cb.world, m.world, sizeof(cb.world));
            cb.world[0][3] -= a_origin.x;
            cb.world[1][3] -= a_origin.y;
            cb.world[2][3] -= a_origin.z;
            cb.uv = m.uv;
            cb.emissive = { g->color.x, g->color.y, g->color.z, 0.f };

            D3D11_MAPPED_SUBRESOURCE mapped{};
            if (FAILED(a_ctx->Map(cb_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
            {
                continue;
            }
            std::memcpy(mapped.pData, &cb, sizeof(cb));
            a_ctx->Unmap(cb_.Get(), 0);

            ID3D11Buffer* vb[]{ m.vertices.Get(), m.vertices.Get() };
            const UINT stride[]{ m.stride, m.stride };
            const UINT offset[]{ 0, m.uvOffset };
            a_ctx->IASetVertexBuffers(0, 2, vb, stride, offset);
            a_ctx->IASetIndexBuffer(m.indices.Get(), DXGI_FORMAT_R16_UINT, 0);
            a_ctx->PSSetShaderResources(2, 1, &texture);
            a_ctx->DrawIndexed(m.indexCount, 0, 0);
        }
    }
}  // namespace sp::render
