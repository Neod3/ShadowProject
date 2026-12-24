#include "PCH.h"
#include "render/ShadowMaps.h"

#include "render/ShaderCache.h"

#include <cmath>
#include <cstring>

namespace sp::render
{
    namespace
    {
        using DirectX::XMFLOAT3;
        using DirectX::XMFLOAT4;
        using Microsoft::WRL::ComPtr;

        constexpr std::uint32_t kMaxRendersPerFrame = 2;
        constexpr auto kHiddenRefresh = std::chrono::seconds(1);  // off-screen map: at most once per second
        constexpr std::uint64_t kHiddenTurn = 8;  // every this many frames, an off-screen map gets its turn
        constexpr float kFadeSeconds = 0.4f;
        // Nothing closer to the flame than this casts: wick, rim of the candlestick.
        constexpr float kNear = 5.f;
        constexpr float kSqrt2 = 1.41421356f;

        constexpr char kMapShader[] = R"hlsl(
cbuffer MapCB : register(b0)
{
    float4 World[3];  // rows of the object's matrix, already relative to the light
    float4 Right;     // w = range of the map
    float4 Up;        // w = near plane
    float4 Forward;   // w = minimum alpha (parts with cutouts)
    float4 Uv;        // offset, scale
};

Texture2D<float4> Cutout : register(t0);
SamplerState CutoutSampler : register(s0);

struct Varyings
{
    float4 pos : SV_Position;
    float3 rel : TEXCOORD0;  // position relative to the light / range
};

Varyings VSMain(float3 local : POSITION)
{
    float4 p = float4(local, 1.0);
    float3 rel = float3(dot(World[0], p), dot(World[1], p), dot(World[2], p));
    float w = dot(rel, Forward.xyz);
    float n = Up.w;
    float f = Right.w;
    Varyings o;
    o.pos = float4(dot(rel, Right.xyz), dot(rel, Up.xyz), (w - n) * f / (f - n), w);
    o.rel = rel / f;
    return o;
}

float PSMain(Varyings i) : SV_Depth
{
    return saturate(length(i.rel));
}

// Wall or grate with a cutout texture: light only goes through the holes.
struct CutVaryings
{
    Varyings base;
    float2 uv : TEXCOORD1;
};

CutVaryings CutVSMain(float3 local : POSITION, float2 uv : TEXCOORD)
{
    CutVaryings o;
    o.base = VSMain(local);
    o.uv = uv * Uv.zw + Uv.xy;
    return o;
}

float CutPSMain(CutVaryings i) : SV_Depth
{
    if (Cutout.Sample(CutoutSampler, i.uv).a <= Forward.w)
        discard;
    return PSMain(i.base);
}
)hlsl";

        struct MapConstants
        {
            float world[3][4];
            XMFLOAT4 right;
            XMFLOAT4 up;
            XMFLOAT4 forward;
            XMFLOAT4 uv;
        };
        static_assert(sizeof(MapConstants) == 112);

        // Faces in D3D order: +X, -X, +Y, -Y, +Z, -Z. right = up x forward.
        struct Face
        {
            XMFLOAT3 right, up, forward;
        };
        constexpr Face kFaces[6]{
            { { 0, 0, -1 }, { 0, 1, 0 }, { 1, 0, 0 } },
            { { 0, 0, 1 }, { 0, 1, 0 }, { -1, 0, 0 } },
            { { 1, 0, 0 }, { 0, 0, -1 }, { 0, 1, 0 } },
            { { 1, 0, 0 }, { 0, 0, 1 }, { 0, -1, 0 } },
            { { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } },
            { { -1, 0, 0 }, { 0, 1, 0 }, { 0, 0, -1 } },
        };

        [[nodiscard]] float Dot(const XMFLOAT3& a, const XMFLOAT3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }

        [[nodiscard]] bool InFace(const Face& a_face, const XMFLOAT3& a_rel, float a_radius)
        {
            const float reach = Dot(a_rel, a_face.forward) + a_radius * kSqrt2;
            return reach > std::fabs(Dot(a_rel, a_face.right)) && reach > std::fabs(Dot(a_rel, a_face.up));
        }

        constexpr std::string_view kCode{ kMapShader, sizeof(kMapShader) - 1 };
        constexpr ShaderSource kVertexShader{ "mapa", kCode, "VSMain", "vs_5_0" };
        constexpr ShaderSource kPixelShader{ "mapa", kCode, "PSMain", "ps_5_0" };
        constexpr ShaderSource kCutVertexShader{ "mapa", kCode, "CutVSMain", "vs_5_0" };
        constexpr ShaderSource kCutPixelShader{ "mapa", kCode, "CutPSMain", "ps_5_0" };

        [[nodiscard]] bool Same(const XMFLOAT3& a, const XMFLOAT3& b) { return a.x == b.x && a.y == b.y && a.z == b.z; }
    }  // namespace

    void ShadowMaps::PrepareShaders()
    {
        PrepareShader(kVertexShader);
        PrepareShader(kPixelShader);
        PrepareShader(kCutVertexShader);
        PrepareShader(kCutPixelShader);
    }

    bool ShadowMaps::Create(ID3D11Device* a_dev)
    {
        const auto& vsCode = GetShader(kVertexShader);
        const auto& psCode = GetShader(kPixelShader);
        const auto& cutVsCode = GetShader(kCutVertexShader);
        const auto& cutPsCode = GetShader(kCutPixelShader);
        if (vsCode.empty() || psCode.empty() || cutVsCode.empty() || cutPsCode.empty())
        {
            return false;
        }

        D3D11_TEXTURE2D_DESC td{};
        td.Width = kSize;
        td.Height = kSize;
        td.MipLevels = 1;
        td.ArraySize = core::kMaxLights * 6;
        td.Format = DXGI_FORMAT_R16_TYPELESS;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;
        td.MiscFlags = D3D11_RESOURCE_MISC_TEXTURECUBE;

        D3D11_SHADER_RESOURCE_VIEW_DESC sd{};
        sd.Format = DXGI_FORMAT_R16_UNORM;
        sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURECUBEARRAY;
        sd.TextureCubeArray.MipLevels = 1;
        sd.TextureCubeArray.NumCubes = core::kMaxLights;

        HRESULT hr = a_dev->CreateTexture2D(&td, nullptr, texture_.GetAddressOf());
        if (SUCCEEDED(hr))
        {
            hr = a_dev->CreateShaderResourceView(texture_.Get(), &sd, srv_.GetAddressOf());
        }
        for (std::uint32_t i = 0; SUCCEEDED(hr) && i < faces_.size(); ++i)
        {
            D3D11_DEPTH_STENCIL_VIEW_DESC dd{};
            dd.Format = DXGI_FORMAT_D16_UNORM;
            dd.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2DARRAY;
            dd.Texture2DArray.FirstArraySlice = i;
            dd.Texture2DArray.ArraySize = 1;
            hr = a_dev->CreateDepthStencilView(texture_.Get(), &dd, faces_[i].GetAddressOf());
        }
        if (FAILED(hr))
        {
            logger::critical("Mapas de sombra: falha criando a textura ({:#x}).", static_cast<std::uint32_t>(hr));
            return false;
        }

        D3D11_BUFFER_DESC cbDesc{};
        cbDesc.ByteWidth = sizeof(MapConstants);
        cbDesc.Usage = D3D11_USAGE_DYNAMIC;
        cbDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        cbDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;

        // In Skyrim SE the vertex position is a float3 at the start of each vertex.
        // The texture coordinate (2 halves) moves around: the same buffer is bound again, in
        // slot 1, already offset to it.
        const D3D11_INPUT_ELEMENT_DESC elements[]{
            { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
            { "TEXCOORD", 0, DXGI_FORMAT_R16G16_FLOAT, 1, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        };

        D3D11_DEPTH_STENCIL_DESC dsd{};
        dsd.DepthEnable = TRUE;
        dsd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
        dsd.DepthFunc = D3D11_COMPARISON_LESS;

        D3D11_RASTERIZER_DESC rsd{};
        rsd.FillMode = D3D11_FILL_SOLID;
        rsd.CullMode = D3D11_CULL_NONE;  // interior walls only have the inner side
        rsd.DepthClipEnable = TRUE;

        D3D11_SAMPLER_DESC smp{};
        smp.Filter = D3D11_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT;
        smp.AddressU = smp.AddressV = smp.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        smp.ComparisonFunc = D3D11_COMPARISON_LESS_EQUAL;
        smp.MaxLOD = D3D11_FLOAT32_MAX;

        D3D11_SAMPLER_DESC cut{};
        cut.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        cut.AddressU = cut.AddressV = cut.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
        cut.MaxLOD = D3D11_FLOAT32_MAX;

        if (FAILED(a_dev->CreateVertexShader(vsCode.data(), vsCode.size(), nullptr, vs_.GetAddressOf())) ||
            FAILED(a_dev->CreatePixelShader(psCode.data(), psCode.size(), nullptr, ps_.GetAddressOf())) ||
            FAILED(a_dev->CreateInputLayout(elements, 1, vsCode.data(), vsCode.size(), layout_.GetAddressOf())) ||
            FAILED(a_dev->CreateVertexShader(cutVsCode.data(), cutVsCode.size(), nullptr, cutVs_.GetAddressOf())) ||
            FAILED(a_dev->CreatePixelShader(cutPsCode.data(), cutPsCode.size(), nullptr, cutPs_.GetAddressOf())) ||
            FAILED(a_dev->CreateInputLayout(elements, 2, cutVsCode.data(), cutVsCode.size(), cutLayout_.GetAddressOf())) ||
            FAILED(a_dev->CreateSamplerState(&cut, cutSampler_.GetAddressOf())) ||
            FAILED(a_dev->CreateBuffer(&cbDesc, nullptr, cb_.GetAddressOf())) ||
            FAILED(a_dev->CreateDepthStencilState(&dsd, depth_.GetAddressOf())) ||
            FAILED(a_dev->CreateRasterizerState(&rsd, raster_.GetAddressOf())) ||
            FAILED(a_dev->CreateSamplerState(&smp, sampler_.GetAddressOf())))
        {
            logger::critical("Mapas de sombra: falha criando shaders/estados D3D11.");
            return false;
        }
        logger::info("Mapas de sombra: {} vagas de {}x{} por face ({} MB).", core::kMaxLights, kSize, kSize,
            core::kMaxLights * 6 * kSize * kSize * 2 / (1024 * 1024));
        return true;
    }

    std::uint32_t ShadowMaps::TakeRenderCount()
    {
        const auto n = renderCount_;
        renderCount_ = 0;
        return n;
    }

    void ShadowMaps::Update(ID3D11DeviceContext* a_ctx, const engine::ShadowFrame& a_frame, std::uint32_t a_onScreen)
    {
        ++frame_;
        const auto now = std::chrono::steady_clock::now();
        const float dt = std::clamp(std::chrono::duration<float>(now - last_).count(), 0.f, 0.1f);
        last_ = now;

        // Queue order. No map yet comes before an old map, on screen and off screen alike:
        // turning the camera must not reveal a flame without a shadow.
        enum Turn
        {
            kNew,
            kOld,
            kHiddenNew,
            kHiddenOld
        };
        struct Stale
        {
            const engine::ShadowCaster* caster;
            Turn turn;
        };
        static_assert(core::kMaxLights <= 32);
        std::vector<Stale> stale;
        for (std::uint32_t i = 0; i < a_frame.casterCount; ++i)
        {
            const auto& c = a_frame.casters[i];
            auto& s = slots_[c.slot];
            if (s.lightId != c.id)
            {
                s = {};
                s.lightId = c.id;
            }
            if (s.valid)
            {
                s.shown = std::min(1.f, s.shown + dt / kFadeSeconds);
            }
            if (c.geometry && (!s.valid || s.geometryId != c.geometry->id || s.range != c.mapRange || !Same(s.position, c.position)))
            {
                const bool hidden = !(a_onScreen >> i & 1u);
                if (!hidden || !s.valid || now - s.renderedAt >= kHiddenRefresh)
                {
                    stale.push_back({ &c, hidden ? (s.valid ? kHiddenOld : kHiddenNew) : (s.valid ? kOld : kNew) });
                }
            }
        }

        // Within the same turn, the oldest map first.
        std::ranges::sort(stale, [this](const Stale& a, const Stale& b) {
            return a.turn != b.turn ? a.turn < b.turn : slots_[a.caster->slot].lastRender < slots_[b.caster->slot].lastRender;
        });
        const auto isHidden = [](const Stale& s) { return s.turn >= kHiddenNew; };
        if (stale.size() > kMaxRendersPerFrame)
        {
            const auto waiting = std::ranges::find_if(stale, isHidden);
            if (waiting - stale.begin() >= static_cast<std::ptrdiff_t>(kMaxRendersPerFrame) && waiting != stale.end() &&
                frame_ - lastHidden_ >= kHiddenTurn)
            {
                stale[kMaxRendersPerFrame - 1] = *waiting;
            }
            stale.resize(kMaxRendersPerFrame);
        }
        if (std::ranges::any_of(stale, isHidden))
        {
            lastHidden_ = frame_;
        }
        if (stale.empty())
        {
            return;
        }

        // The map may still be bound as a texture.
        ID3D11ShaderResourceView* none[4]{};
        a_ctx->PSSetShaderResources(0, 4, none);

        const D3D11_VIEWPORT vp{ 0.f, 0.f, static_cast<float>(kSize), static_cast<float>(kSize), 0.f, 1.f };
        a_ctx->OMSetRenderTargets(0, nullptr, nullptr);
        a_ctx->RSSetViewports(1, &vp);
        a_ctx->RSSetState(raster_.Get());
        a_ctx->OMSetDepthStencilState(depth_.Get(), 0);
        a_ctx->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFF);
        a_ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        a_ctx->GSSetShader(nullptr, nullptr, 0);
        a_ctx->HSSetShader(nullptr, nullptr, 0);
        a_ctx->DSSetShader(nullptr, nullptr, 0);
        ID3D11Buffer* cbs[] = { cb_.Get() };
        a_ctx->VSSetConstantBuffers(0, 1, cbs);
        a_ctx->PSSetConstantBuffers(0, 1, cbs);
        a_ctx->PSSetSamplers(0, 1, cutSampler_.GetAddressOf());

        for (const auto& s : stale)
        {
            Render(a_ctx, s.caster->slot, *s.caster);
            slots_[s.caster->slot].renderedAt = now;
        }
        a_ctx->OMSetRenderTargets(0, nullptr, nullptr);
    }

    void ShadowMaps::UseShaders(ID3D11DeviceContext* a_ctx, bool a_cutout) const
    {
        a_ctx->IASetInputLayout(a_cutout ? cutLayout_.Get() : layout_.Get());
        a_ctx->VSSetShader(a_cutout ? cutVs_.Get() : vs_.Get(), nullptr, 0);
        a_ctx->PSSetShader(a_cutout ? cutPs_.Get() : ps_.Get(), nullptr, 0);
    }

    void ShadowMaps::Render(ID3D11DeviceContext* a_ctx, std::uint32_t a_index, const engine::ShadowCaster& a_caster)
    {
        const auto& light = a_caster.position;
        for (std::uint32_t f = 0; f < 6; ++f)
        {
            const auto& face = kFaces[f];
            auto* dsv = faces_[a_index * 6 + f].Get();
            a_ctx->ClearDepthStencilView(dsv, D3D11_CLEAR_DEPTH, 1.f, 0);
            a_ctx->OMSetRenderTargets(0, nullptr, dsv);
            bool cutout = false;
            UseShaders(a_ctx, cutout);

            for (const auto& m : a_caster.geometry->meshes)
            {
                const XMFLOAT3 rel{ m.center.x - light.x, m.center.y - light.y, m.center.z - light.z };
                if (!InFace(face, rel, m.radius))
                {
                    continue;
                }
                ID3D11ShaderResourceView* const texture = engine::TextureView(m);
                if (m.texture && !texture)
                {
                    continue;  // cutout without its image: the holes cannot be known
                }
                MapConstants cb{};
                std::memcpy(cb.world, m.world, sizeof(cb.world));
                cb.world[0][3] -= light.x;
                cb.world[1][3] -= light.y;
                cb.world[2][3] -= light.z;
                cb.right = { face.right.x, face.right.y, face.right.z, a_caster.mapRange };
                cb.up = { face.up.x, face.up.y, face.up.z, kNear };
                cb.forward = { face.forward.x, face.forward.y, face.forward.z, m.alphaCut };
                cb.uv = m.uv;

                D3D11_MAPPED_SUBRESOURCE mapped{};
                if (FAILED(a_ctx->Map(cb_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
                {
                    continue;
                }
                std::memcpy(mapped.pData, &cb, sizeof(cb));
                a_ctx->Unmap(cb_.Get(), 0);

                if (cutout != (texture != nullptr))
                {
                    cutout = !cutout;
                    UseShaders(a_ctx, cutout);
                }
                if (cutout)
                {
                    a_ctx->PSSetShaderResources(0, 1, &texture);
                }
                ID3D11Buffer* vb[]{ m.vertices.Get(), m.vertices.Get() };
                const UINT stride[]{ m.stride, m.stride };
                const UINT offset[]{ 0, m.uvOffset };
                a_ctx->IASetVertexBuffers(0, cutout ? 2 : 1, vb, stride, offset);
                a_ctx->IASetIndexBuffer(m.indices.Get(), DXGI_FORMAT_R16_UINT, 0);
                a_ctx->DrawIndexed(m.indexCount, 0, 0);
            }
        }

        auto& s = slots_[a_index];
        s.geometryId = a_caster.geometry->id;
        s.position = light;
        s.range = a_caster.mapRange;
        s.valid = true;
        s.lastRender = frame_;
        ++renderCount_;
    }
}  // namespace sp::render
