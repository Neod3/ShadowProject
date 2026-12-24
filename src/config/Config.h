#pragma once
// External configuration (JSON) of Shadow Projector, schema v1.
//
// Designed to tolerate errors: an invalid or missing JSON must never bring
// the game down.

#include <cstdint>
#include <string>
#include <vector>

namespace sp::config
{
    struct GeneralConfig
    {
        bool enabled = true;
        bool interiorsOnly = true;
        std::vector<std::string> disableIfDetected{ "Lamplighter.dll" };  // CS is a requirement, not listed here
        std::string logLevel = "info";
    };

    struct LightsConfig
    {
        std::uint32_t maxLights = 32;          // size of the shadow map pool
        std::uint32_t maxOccludersPerLight = 12;  // unused since the switch to shadow maps
        float movingLightUpdateHz = 30.f;
    };

    struct ShadowConfig
    {
        float strength = 1.0f;
        float alphaMax = 0.85f;
        float softness = 0.35f;  // penumbra width, 0..1 (0 = hard shadow)
        // Weight of the ambient light and of the lights without shadows. Lower = stronger
        // shadow. 0.3 was measured on in-game captures (plaster walls of the Bannered Mare,
        // near and far from the candle).
        float ambientWeight = 0.3f;
        float epsilon = 1e-3f;
    };

    struct AmbientConfig
    {
        std::string source = "cell";  // "cell" | "luma"
        float refreshSeconds = 1.0f;
    };

    struct OccludersConfig
    {
        std::string defaultMode = "bounds";  // "bounds" | "json" | "voxel"
        bool excludeTransparent = true;
        bool includeDoors = true;
        bool includeActors = false;
    };

    struct PerformanceConfig
    {
        float budgetMsGpu = 0.0f;  // cost above which the shadow gets lighter; 0 = kDefaultBudgetMs
    };
    constexpr float kDefaultBudgetMs = 3.f;

    // Shadow style: how the light of each flame weakens with distance (E5).
    enum class ShadowStyle
    {
        kMarked,   // 1 - (d/r)^2 for all of them; default
        kNatural,  // the real curve of each light
    };

    constexpr float kMaxShadowStrength = 2.f;  // 1 = calibrated

    // In-game menu settings. The initial values are what "Restore defaults" applies.
    struct UserSettings
    {
        bool shadows = true;
        ShadowStyle style = ShadowStyle::kMarked;
        float strengthMarked = 1.f;
        float strengthNatural = 1.f;
        float softness = ShadowConfig{}.softness;
        std::uint32_t maxLights = LightsConfig{}.maxLights;
        bool protection = true;  // performance.autoDegrade: lightens the shadow when the game is slow

        [[nodiscard]] float& Strength() { return style == ShadowStyle::kNatural ? strengthNatural : strengthMarked; }
        bool operator==(const UserSettings&) const = default;
    };

    struct DebugConfig
    {
        std::string overlayMode = "off";  // "off" | "occluders" | "visibility" | "alpha"
        float lightLogSeconds = 2.0f;     // interval of the light log; 0 = off
    };

    struct ShadowProjectorConfig
    {
        std::uint32_t version = 1;
        GeneralConfig general{};
        LightsConfig lights{};
        ShadowConfig shadow{};
        AmbientConfig ambient{};
        OccludersConfig occluders{};
        PerformanceConfig performance{};
        DebugConfig debug{};
        UserSettings menu{};  // "menu" section, plus shadow.softness, lights.maxLights and performance.autoDegrade
    };

    // Loads Data/SKSE/Plugins/ShadowProjector/ShadowProjector.json.
    // On error (missing file, invalid JSON, field with the wrong type), logs the
    // problem and returns the default configuration. Never throws to the caller.
    [[nodiscard]] ShadowProjectorConfig LoadOrDefault();

    // Settings in use. Can be read and replaced from any thread.
    [[nodiscard]] UserSettings GetUserSettings();
    void SetUserSettings(const UserSettings& settings);

    // Shadows on or off right now. The key only lasts until the game closes and never goes to
    // the JSON; the choice that stays is UserSettings::shadows, in the menu.
    [[nodiscard]] bool ShadowsEnabled();
    // The key: flips the state and returns the new one.
    bool ToggleShadows();
    // The choice made in the menu applies again.
    void ResetShadowToggle();

    // Writes the settings in use to the JSON; the rest of the file is left as is.
    // false: not saved (reason in the log).
    bool SaveUserSettings();
}  // namespace sp::config
