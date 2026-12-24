#pragma once
// In-game menu, through SKSE Menu Framework (Nexus 120352, F1 key by default).
// Optional: without the framework, the values in ShadowProjector.json apply.

namespace sp::ui
{
    // Call on kPostLoad (the plugin DLLs are already loaded), after
    // config::LoadOrDefault.
    void RegisterMenu();
}  // namespace sp::ui
