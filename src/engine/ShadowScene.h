#pragma once
// Builds, on the main thread, what the shadow pass needs: the flames (candles,
// chandeliers) that cast shadows, with the 3D models around each one; the other lights
// (they only count towards the total light); and the rooms of the cell, because the game
// only takes each light to some of the rooms.
//
// The render thread only reads a copy (CopyShadowFrame). From the models it gets the
// D3D11 buffers (with AddRef). The texture is the engine's own object, held through its
// reference count: when the engine discards a texture it calls Release twice on the view,
// which would consume our AddRef and crash later in d3d11.dll.
//
// Limits, on purpose:
//   - rigid models only: animated cloth, plants, semi-transparent glass and effects do
//     not cast. Cutout textures (walls, grates) cast with their holes;
//   - candle holders, chandeliers and campfires do not cast (they would cover the flame);
//   - flames almost touching (the same dish) count as one;
//   - fires whose shadow is already made by the game only give light;
//   - actors do not cast (occluders.includeActors = false).

#include "config/Config.h"
#include "core/Limits.h"
#include "engine/LightSnapshot.h"

#include <DirectXMath.h>
#include <array>
#include <cstdint>
#include <d3d11.h>
#include <memory>
#include <vector>
#include <wrl/client.h>

namespace sp::engine
{
    inline constexpr std::uint32_t kMaxFillLights = 32;
    inline constexpr std::uint32_t kMaxRoomBoxes = 48;
    inline constexpr std::uint32_t kAllRooms = 0xFFFFFFFF;

    // A piece of a model, ready to be drawn into the shadow map.
    struct ShadowMesh
    {
        Microsoft::WRL::ComPtr<ID3D11Buffer> vertices;
        Microsoft::WRL::ComPtr<ID3D11Buffer> indices;  // 16 bits
        std::uint32_t stride = 0;
        std::uint32_t indexCount = 0;
        float world[3][4]{};  // world = world * (local, 1)
        DirectX::XMFLOAT3 center{};
        float radius = 0.f;
        // Cutout texture: only blocks light where alpha > alphaCut. Null = solid part.
        // In GlowMesh it is the glow map.
        RE::NiPointer<RE::NiSourceTexture> texture;  // to draw: TextureView
        std::uint32_t uvOffset = 0;         // bytes, inside the vertex
        DirectX::XMFLOAT4 uv{ 0, 0, 1, 1 };  // offset, scale
        float alphaCut = 0.f;
    };

    // View of the part's texture, or null. Use it right away, do not store it.
    [[nodiscard]] ID3D11ShaderResourceView* TextureView(const ShadowMesh& mesh) noexcept;

    // Part with its own glow (window glass): the shadow must not remove that light.
    struct GlowMesh
    {
        ShadowMesh mesh;
        DirectX::XMFLOAT3 color{};
    };

    // Models around a flame. Never changes once published; new content gets a new id.
    struct ShadowGeometry
    {
        std::uint64_t id = 0;
        std::vector<ShadowMesh> meshes;
    };

    struct ShadowCaster
    {
        std::uint64_t id = 0;
        std::uint32_t slot = 0;  // shadow map slot, fixed while the flame holds it
        DirectX::XMFLOAT3 position{};
        float radius = 0.f;
        float mapRange = 0.f;  // range of the map, slightly larger than the radius
        DirectX::XMFLOAT3 color{};
        float sizeBias = 0.f;  // 0 = the game's curve; > 0 = Community Shaders InverseSquare
        std::uint32_t roomMask = kAllRooms;
        float fade = 1.f;  // 0..1: gradual fade in/out when the selection changes
        float gain = 0.f;  // reinforcement of this flame's shadow, see ShadowGain; 0 = none
        std::shared_ptr<const ShadowGeometry> geometry;
    };

    struct FillLight
    {
        DirectX::XMFLOAT3 position{};
        float radius = 0.f;
        DirectX::XMFLOAT3 color{};
        std::uint32_t roomMask = kAllRooms;
        bool fullWeight = false;  // fire with a shadow made by the game
        float sizeBias = 0.f;     // as in ShadowCaster
    };

    struct RoomBox
    {
        DirectX::XMFLOAT3 center{};
        DirectX::XMFLOAT3 axis[3]{};
        DirectX::XMFLOAT3 half{};
        std::uint32_t room = 0;  // bit in roomMask
    };

    struct ShadowFrame
    {
        bool valid = false;  // false: nothing to draw (exterior, no cell)
        DirectX::XMFLOAT3 ambient{};
        float strength = 1.f;
        float alphaMax = 0.85f;
        float ambientWeight = 0.3f;
        float softness = 0.35f;
        float epsilon = 1e-3f;
        float budgetMs = 0.f;  // performance protection; 0 = off
        std::uint32_t casterCount = 0;
        std::uint32_t fillCount = 0;
        std::uint32_t roomBoxCount = 0;
        std::array<ShadowCaster, core::kMaxLights> casters{};
        std::array<FillLight, kMaxFillLights> fills{};
        std::array<RoomBox, kMaxRoomBoxes> rooms{};
        std::shared_ptr<const std::vector<GlowMesh>> glow;  // may be null
    };

    // Flame (candle, torch, fire) or window light? Decided by color: measured flames have
    // blue <= 0.16 of the largest channel and window lights >= 0.63, in linear color. Lights
    // without the Community Shaders mark have their color in gamma, and the limit follows: in
    // the records of the base game and 3 lighting mods, 89% of the fire lights and 6% of the
    // window lights pass.
    [[nodiscard]] bool IsFlameLight(const LightSnapshot& light) noexcept;

    // Once, before InstallRenderHook.
    void ConfigureShadowScene(const config::ShadowProjectorConfig& cfg);

    // Schedules an update on the main thread (at most one pending).
    void RequestShadowUpdate();

    // Flame ceiling of the performance protection, on top of the menu limit. Flames left
    // out fade away. Any thread.
    void SetCasterLimit(std::uint32_t limit);

    // Worst frame of the CPU update since the last call (for the log).
    [[nodiscard]] float TakeUpdatePeakMs();

    [[nodiscard]] ShadowFrame CopyShadowFrame();
}  // namespace sp::engine
