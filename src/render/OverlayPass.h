#pragma once
// Shadow pass: a full screen triangle; the pixel shader rebuilds the world position from
// the depth, reads the shadow map of each flame (render/ShadowMaps) and multiplies the
// scene by (1 - alpha). A second step averages alpha around each pixel, so that the shadow
// does not emphasize the grain of the texture.
//
// The shader is embedded in the .cpp.

#include "engine/ShadowScene.h"
#include "render/GlowPass.h"
#include "render/LoadGuard.h"
#include "render/ShadowMaps.h"

#include <DirectXMath.h>
#include <array>
#include <chrono>
#include <d3d11.h>
#include <optional>
#include <vector>
#include <wrl/client.h>

namespace sp::render
{
    struct OverlayCamera
    {
        DirectX::XMFLOAT4X4 invViewProjRow{};  // v * M; NDC -> relative to the origin
        DirectX::XMFLOAT3 origin{};            // world = relative + origin
        DirectX::XMFLOAT3 eyeRel{};            // eye relative to the origin
        bool reversedZ = false;
    };

    enum class OverlayMode : std::uint32_t
    {
        kShadow = 0,  // normal shadow
        kStrong = 1,  // diagnostics: only the light of the flames counts, without ambient
    };

    // GPU time of the pass, through timestamp queries. Logged every 10 s.
    class GpuTimer
    {
    public:
        void Create(ID3D11Device* a_dev);
        // Returns a measurement from a few frames ago, if it is ready.
        std::optional<float> Begin(ID3D11DeviceContext* a_ctx);
        void MapsDone(ID3D11DeviceContext* a_ctx);  // end of the maps, start of the screen pass
        void End(ID3D11DeviceContext* a_ctx, std::uint32_t a_casters, std::uint32_t a_mapsRendered);

    private:
        struct Slot
        {
            Microsoft::WRL::ComPtr<ID3D11Query> disjoint, begin, middle, end;
            bool pending = false;
            bool drewMaps = false;
        };
        std::optional<float> Collect(ID3D11DeviceContext* a_ctx, Slot& a_slot);

        std::array<Slot, 4> slots_;
        std::size_t next_ = 0;
        bool ready_ = false;
        bool active_ = false;
        std::vector<float> samples_;     // since the last log
        std::vector<float> mapSamples_;  // same, only for frames that redrew maps
        std::uint32_t maps_ = 0;
        std::chrono::steady_clock::time_point nextLog_{};
    };

    class OverlayPass
    {
    public:
        // Starts compiling the shaders in the background (call early, while loading).
        static void PrepareShaders();

        // Creates shaders and states when compilation ends. false = not yet, or it failed
        // (logged once).
        [[nodiscard]] bool Ready(ID3D11Device* a_dev);

        // a_scene (kMAIN) and a_albedoSRV (Community Shaders G-buffer) tell how much light
        // reaches each pixel, including sources we do not read (sunlight from a window).
        // a_normalSRV: normal the game used to light each pixel. If any of them is null, the
        // shadow is drawn without that care.
        void Draw(ID3D11Device* a_dev, ID3D11DeviceContext* a_ctx, ID3D11RenderTargetView* a_rtv,
            ID3D11ShaderResourceView* a_depthSRV, ID3D11Texture2D* a_scene, ID3D11ShaderResourceView* a_albedoSRV,
            ID3D11ShaderResourceView* a_normalSRV, const D3D11_VIEWPORT& a_vp, const OverlayCamera& a_cam, const engine::ShadowFrame& a_frame, OverlayMode a_mode);

    private:
        [[nodiscard]] bool Create(ID3D11Device* a_dev);
        // Copy of the scene to read in the shader (kMAIN is the draw target).
        [[nodiscard]] ID3D11ShaderResourceView* CopyScene(ID3D11Device* a_dev, ID3D11DeviceContext* a_ctx, ID3D11Texture2D* a_scene);
        // Texture where the shadow is computed before the smoothing step. false = without it.
        [[nodiscard]] bool ShadeTarget(ID3D11Device* a_dev, ID3D11RenderTargetView* a_rtv);

        Microsoft::WRL::ComPtr<ID3D11Texture2D> sceneCopy_;
        Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> sceneSRV_;
        bool sceneFailed_ = false;
        Microsoft::WRL::ComPtr<ID3D11RenderTargetView> shadeRTV_;
        Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> shadeSRV_;
        UINT shadeWidth_ = 0;
        UINT shadeHeight_ = 0;
        bool shadeFailed_ = false;
        bool failed_ = false;
        GpuTimer timer_;
        LoadGuard guard_;
        ShadowMaps maps_;
        GlowPass glow_;
        Microsoft::WRL::ComPtr<ID3D11VertexShader> vs_;
        Microsoft::WRL::ComPtr<ID3D11PixelShader> ps_;
        Microsoft::WRL::ComPtr<ID3D11PixelShader> smoothPs_;
        Microsoft::WRL::ComPtr<ID3D11Buffer> cb_;
        Microsoft::WRL::ComPtr<ID3D11SamplerState> rawSampler_;
        Microsoft::WRL::ComPtr<ID3D11BlendState> blend_;
        Microsoft::WRL::ComPtr<ID3D11DepthStencilState> noDepth_;
        Microsoft::WRL::ComPtr<ID3D11RasterizerState> raster_;
    };
}  // namespace sp::render
