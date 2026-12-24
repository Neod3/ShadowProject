#pragma once
// Reads the active lights of the renderer and produces a list of LightSnapshot.
//
// Source:
//   RE::BSShaderManager::State::GetSingleton().shadowSceneNode[0]
//     ->GetRuntimeData().activeLights   (BSTArray<NiPointer<BSLight>>)
//   BSLight: pointLight (0x44), ambientLight (0x45), portalStrict (0x47),
//            light (NiPointer<NiLight>, 0x48), worldTranslate (0x50), lodDimmer (0x14)
//   NiLight::GetLightRuntimeData(): diffuse, radius (NiPoint3; we use .x), fade
//
// SAFETY RULE: this module NEVER hooks BSLight::GetLuminance or any other light
// calculation function. It only reads, always on the main thread (through
// SKSE::TaskInterface).
//
// Depends on the PCH (RE/Skyrim.h) for the complete NiPointer/BSLight types.

#include "engine/LightSnapshot.h"

#include <cstddef>
#include <cstdint>
#include <unordered_map>
#include <vector>

namespace sp::engine
{
    struct CollectStats
    {
        std::size_t active = 0;  // size of activeLights
        std::size_t valid = 0;   // point lights with a NiLight and a valid radius
        std::size_t dark = 0;    // valid ones that are off (color * fade * lodDimmer ~ 0)
        std::size_t added = 0;   // valid ones that were not in the previous collection
        std::size_t kept = 0;    // how many entered the snapshot (<= maxLights)
    };

    class LightCollector
    {
    public:
        // Called on the main thread. maxLights: config::LightsConfig::maxLights.
        // Ignores lights that are off. Sorts by estimated contribution at the player
        // (luminance * vanilla attenuation); tie: smallest (distance - radius).
        // gameShadowLights (optional): receives the lights with a shadow made by the game
        // (ShadowSceneNode::activeShadowLights: large fires), which do not appear in
        // activeLights. Spotlights and the sun are left out.
        // allLit (optional): receives ALL lit lights, in the same order, without the
        // maxLights cut and without affecting the hysteresis of the snapshot.
        CollectStats Collect(std::vector<LightSnapshot>& out, std::size_t maxLights,
            std::vector<LightSnapshot>* allLit = nullptr, std::vector<LightSnapshot>* gameShadowLights = nullptr);

        // Forgets the ids and references it holds (cell change).
        void Reset();

    private:
        struct Tracked
        {
            std::uint64_t id = 0;
            DirectX::XMFLOAT3 lastPos{};
            bool kept = false;  // was in the snapshot of the previous collection (hysteresis)
        };

        // Stable ids: the map only contains lights that are also in held_, so the
        // address cannot be reused by another light while it is in the map. A light
        // that leaves activeLights leaves both together.
        std::unordered_map<const RE::BSLight*, Tracked> tracked_;
        std::vector<RE::NiPointer<RE::BSLight>> held_;
        std::vector<RE::NiPointer<RE::BSShadowLight>> heldShadow_;
        std::uint64_t idCounter_ = 0;
    };

    // Diagnostics: every intervalSeconds, schedules a collection on the main thread
    // and logs the lights. Info level when the set of lights changes; debug
    // otherwise. intervalSeconds <= 0 turns it off. Call once (kPostLoad).
    void StartLightLog(float intervalSeconds, std::size_t maxLights, bool interiorsOnly);
}  // namespace sp::engine
