// SKSE entry point of Shadow Projector.
//
// Initialization order:
//   SKSEPluginLoad:
//     1. Log.
//     2. Configuration (tolerates errors, never aborts loading).
//     3. SKSE message listener.
//   kPostLoad (all SKSE plugins already loaded):
//     4. Detection of incompatible plugins (general.disableIfDetected).
//        If one is loaded, the plugin stays IDLE: it only logs, without hooks.
//     5. Engine hooks (cell events), periodic light log, shaders and menu.
//   kDataLoaded:
//     6. Render hook. Done here so that it is installed AFTER Community Shaders
//        at the same call site: our thunk then wraps theirs and draws after its
//        EndDeferred() (opaque scene already lit, before water).
//
// Detection waits for kPostLoad because other plugins may not have been loaded yet
// during SKSEPluginLoad (the order is not guaranteed).

#include "PCH.h"
#include "config/Config.h"
#include "diag/Log.h"
#include "engine/CellEvents.h"
#include "engine/LightCollector.h"
#include "engine/ShadowScene.h"
#include "render/D3DHook.h"
#include "ui/Menu.h"

namespace
{
    sp::config::ShadowProjectorConfig g_cfg{};
    bool g_active = false;  // kPostLoad finished without conflicts -> install the render hook on kDataLoaded

    [[nodiscard]] bool IsConflictingPluginLoaded(const sp::config::GeneralConfig& general)
    {
        bool found = false;
        for (const auto& name : general.disableIfDetected)
        {
            // DLL names are ASCII; a direct conversion to wide is enough.
            const std::wstring wide(name.begin(), name.end());
            if (::GetModuleHandleW(wide.c_str()))
            {
                logger::info("Compat: '{}' carregado.", name);
                found = true;
            }
        }
        return found;
    }

    void OnSKSEMessage(SKSE::MessagingInterface::Message* a_msg)
    {
        if (!a_msg)
        {
            return;
        }
        if (a_msg->type == SKSE::MessagingInterface::kDataLoaded)
        {
            if (g_active)
            {
                sp::engine::ConfigureShadowScene(g_cfg);
                sp::render::InstallRenderHook();
            }
            return;
        }
        if (a_msg->type != SKSE::MessagingInterface::kPostLoad)
        {
            return;
        }

        if (IsConflictingPluginLoaded(g_cfg.general))
        {
            logger::info(
                "Shadow Projector: mod incompativel detectado (general.disableIfDetected); "
                "plugin permanece ocioso, sem instalar hooks.");
            return;
        }

        sp::engine::InstallCellEventHooks(g_cfg.general.interiorsOnly);
        sp::engine::TryRegisterLumaClient();  // optional; safe no-op

        sp::engine::StartLightLog(
            g_cfg.debug.lightLogSeconds, g_cfg.lights.maxLights, g_cfg.general.interiorsOnly);

        sp::render::PrepareShaders();
        sp::ui::RegisterMenu();  // optional; without the framework the JSON settings apply

        // The render hook is installed on kDataLoaded (see the top of the file).
        g_active = true;

        logger::info("Shadow Projector: ativo (Fase 1 -- log de luzes, celula e ambiente; E4 no kDataLoaded).");
    }
}

SKSEPluginLoad(const SKSE::LoadInterface* skse)
{
    // Trampoline: the render hook uses write_call<5>, which needs space in the global
    // SKSE trampoline (otherwise: "Failed to handle allocation request").
    // 64 bytes = 1 hook.
    SKSE::Init(skse, { .trampoline = true, .trampolineSize = 64 });
    sp::diag::InitLogging();

    logger::info("Shadow Projector: carregando...");

    g_cfg = sp::config::LoadOrDefault();
    sp::diag::SetLogLevel(g_cfg.general.logLevel);

    if (!g_cfg.general.enabled)
    {
        logger::info("Shadow Projector: desativado via configuracao (general.enabled=false).");
        return true;
    }

    const auto* messaging = SKSE::GetMessagingInterface();
    if (!messaging || !messaging->RegisterListener(OnSKSEMessage))
    {
        logger::error("Shadow Projector: falha ao registrar listener SKSE; plugin ocioso.");
        return true;
    }

    logger::info("Shadow Projector: carregado; hooks serao instalados no kPostLoad.");
    return true;
}
