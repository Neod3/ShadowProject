#pragma once
// One shadow map (depth cube) per flame, drawn with the actual 3D models. The map is kept
// and only redrawn when the light moves or an object around it changes
// (ShadowCaster::geometry).
//
// Stored depth: distance to the light / range of the map.
// Used only on the render thread.

#include "engine/ShadowScene.h"

#include <array>
#include <chrono>
#include <cstdint>
#include <d3d11.h>
#include <wrl/client.h>

namespace sp::render
{
    class ShadowMaps
    {
    public:
        static constexpr std::uint32_t kSize = 384;  // texels per face

        // What the shader needs to know about the map of a slot. The position is that of the
        // light when the map was drawn.
        struct Slot
        {
            std::uint64_t lightId = 0;
            std::uint64_t geometryId = 0;
            DirectX::XMFLOAT3 position{};
            float range = 0.f;
            float shown = 0.f;  // 0..1: gradual fade in after the first draw
            bool valid = false;
            std::uint64_t lastRender = 0;
            std::chrono::steady_clock::time_point renderedAt{};
        };

        static void PrepareShaders();
        [[nodiscard]] bool Create(ID3D11Device* a_dev);

        // Redraws the maps that changed (a few per frame). Those on screen come first; off
        // screen the map updates more slowly, but never stops. a_onScreen: bit n =
        // a_frame.casters[n] reaches the screen. Changes the context state: call with a
        // live D3DStateGuard.
        void Update(ID3D11DeviceContext* a_ctx, const engine::ShadowFrame& a_frame, std::uint32_t a_onScreen);

        [[nodiscard]] const Slot& Get(std::uint32_t a_index) const { return slots_[a_index]; }
        [[nodiscard]] ID3D11ShaderResourceView* SRV() const { return srv_.Get(); }
        [[nodiscard]] ID3D11SamplerState* Sampler() const { return sampler_.Get(); }
        // Maps redrawn since the last call (for the log).
        [[nodiscard]] std::uint32_t TakeRenderCount();

    private:
        void UseShaders(ID3D11DeviceContext* a_ctx, bool a_cutout) const;
        void Render(ID3D11DeviceContext* a_ctx, std::uint32_t a_index, const engine::ShadowCaster& a_caster);

        std::array<Slot, core::kMaxLights> slots_{};
        std::uint64_t frame_ = 0;
        std::uint64_t lastHidden_ = 0;  // frame of the last off-screen map redraw
        std::uint32_t renderCount_ = 0;
        std::chrono::steady_clock::time_point last_{};

        Microsoft::WRL::ComPtr<ID3D11Texture2D> texture_;
        Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> srv_;
        std::array<Microsoft::WRL::ComPtr<ID3D11DepthStencilView>, core::kMaxLights * 6> faces_;
        Microsoft::WRL::ComPtr<ID3D11VertexShader> vs_;
        Microsoft::WRL::ComPtr<ID3D11PixelShader> ps_;
        Microsoft::WRL::ComPtr<ID3D11InputLayout> layout_;
        Microsoft::WRL::ComPtr<ID3D11VertexShader> cutVs_;  // parts with a cutout texture
        Microsoft::WRL::ComPtr<ID3D11PixelShader> cutPs_;
        Microsoft::WRL::ComPtr<ID3D11InputLayout> cutLayout_;
        Microsoft::WRL::ComPtr<ID3D11SamplerState> cutSampler_;
        Microsoft::WRL::ComPtr<ID3D11Buffer> cb_;
        Microsoft::WRL::ComPtr<ID3D11DepthStencilState> depth_;
        Microsoft::WRL::ComPtr<ID3D11RasterizerState> raster_;
        Microsoft::WRL::ComPtr<ID3D11SamplerState> sampler_;
    };
}  // namespace sp::render
