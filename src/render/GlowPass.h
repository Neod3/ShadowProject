#pragma once
// Parts with their own glow (window glass). The game adds the glow to the incoming light
// before the surface color, and the shadow pass cannot tell them apart: the shadow of a
// candle would turn the window off. After the shadow, this pass gives back the original
// color, only where the glow map of the part is lit.

#include "engine/ShadowScene.h"

#include <DirectXMath.h>
#include <d3d11.h>
#include <span>
#include <wrl/client.h>

namespace sp::render
{
    class GlowPass
    {
    public:
        static void PrepareShaders();
        [[nodiscard]] bool Create(ID3D11Device* a_dev);

        // Expects these to be bound: target, viewport, depth in t0 and the original scene in t1.
        // Uses t2, s0, b0 (VS and PS) and vertex buffers 0 and 1.
        void Draw(ID3D11DeviceContext* a_ctx, std::span<const engine::GlowMesh* const> a_meshes,
            const DirectX::XMFLOAT4X4& a_invViewProjRow, const DirectX::XMFLOAT3& a_origin, const D3D11_VIEWPORT& a_vp);

    private:
        Microsoft::WRL::ComPtr<ID3D11VertexShader> vs_;
        Microsoft::WRL::ComPtr<ID3D11PixelShader> ps_;
        Microsoft::WRL::ComPtr<ID3D11InputLayout> layout_;
        Microsoft::WRL::ComPtr<ID3D11Buffer> cb_;
        Microsoft::WRL::ComPtr<ID3D11SamplerState> sampler_;
        Microsoft::WRL::ComPtr<ID3D11BlendState> blend_;
        Microsoft::WRL::ComPtr<ID3D11DepthStencilState> noDepth_;
        Microsoft::WRL::ComPtr<ID3D11RasterizerState> raster_;
    };
}  // namespace sp::render
