#include "PCH.h"
#include "ui/Menu.h"

#include "config/Config.h"
#include "core/Limits.h"

namespace sp::ui
{
    namespace
    {
        struct Vec2  // = ImVec2
        {
            float x = 0.f;
            float y = 0.f;
        };

        // Functions of SKSEMenuFramework.dll, looked up by name so that the mod does not
        // depend on it to load.
        struct Api
        {
            using RenderFunction = void(__stdcall*)();

            void (*AddSectionItem)(const char* path, RenderFunction render) = nullptr;
            bool (*Checkbox)(const char* label, bool* value) = nullptr;
            bool (*RadioButton)(const char* label, bool active) = nullptr;
            bool (*SliderFloat)(const char* label, float* value, float min, float max, const char* format, int flags) = nullptr;
            bool (*SliderInt)(const char* label, int* value, int min, int max, const char* format, int flags) = nullptr;
            bool (*Button)(const char* label, Vec2 size) = nullptr;
            void (*TextWrapped)(const char* format, ...) = nullptr;
            void (*SeparatorText)(const char* label) = nullptr;
            void (*Spacing)() = nullptr;
            void (*BeginDisabled)(bool disabled) = nullptr;
            void (*EndDisabled)() = nullptr;
            bool (*IsItemDeactivatedAfterEdit)() = nullptr;
        };
        Api g_api;
        bool g_saveFailed = false;  // only on the thread that draws the menu

        template <class T>
        [[nodiscard]] bool Load(HMODULE a_module, const char* a_name, T& a_out)
        {
            a_out = reinterpret_cast<T>(::GetProcAddress(a_module, a_name));
            if (!a_out)
            {
                logger::warn("Menu: o SKSE Menu Framework instalado nao tem '{}'.", a_name);
            }
            return a_out != nullptr;
        }

        void Hint(const char* a_text)
        {
            g_api.TextWrapped("%s", a_text);
            g_api.Spacing();
        }

        void __stdcall Render()
        {
            const auto before = config::GetUserSettings();
            auto now = before;
            bool save = false;  // slider: saves only when released

            bool shadows = config::ShadowsEnabled();
            bool chosen = g_api.Checkbox("Shadows enabled", &shadows);
            if (chosen)
            {
                now.shadows = shadows;
                save = true;
            }
            Hint("NUMPAD 8 also turns them on and off, but only until you close the game.");

            g_api.BeginDisabled(!shadows);

            g_api.SeparatorText("Style");
            if (g_api.RadioButton("Bold", now.style == config::ShadowStyle::kMarked))
            {
                now.style = config::ShadowStyle::kMarked;
                save = true;
            }
            Hint("Clearly visible shadows, also under beds and tables.");
            if (g_api.RadioButton("Natural", now.style == config::ShadowStyle::kNatural))
            {
                now.style = config::ShadowStyle::kNatural;
                save = true;
            }
            Hint("Follows the real light of each flame: softer far from it.");

            const auto slider = [&](const char* a_label, float& a_value, float a_max) {
                float percent = a_value * 100.f;
                if (g_api.SliderFloat(a_label, &percent, 0.f, a_max * 100.f, "%.0f%%", 0))
                {
                    a_value = std::clamp(percent / 100.f, 0.f, a_max);
                }
                save |= g_api.IsItemDeactivatedAfterEdit();
            };

            g_api.SeparatorText("Appearance");
            // The "##" gives each style its own control.
            const bool natural = now.style == config::ShadowStyle::kNatural;
            slider(natural ? "Strength##natural" : "Strength##bold", now.Strength(), config::kMaxShadowStrength);
            Hint(natural ? "Strength of the Natural style. 100% = default." : "Strength of the Bold style. 100% = default.");
            slider("Edge softness", now.softness, 1.f);
            Hint("Lower = sharper edge. Higher = softer edge.");

            g_api.SeparatorText("Performance");
            save |= g_api.Checkbox("Performance protection", &now.protection);
            Hint("If the game drops below about 57 FPS and the shadows are part of the cause, they get lighter automatically and return to normal later.");
            int flames = static_cast<int>(now.maxLights);
            if (g_api.SliderInt("Maximum flames with shadows", &flames, 1, static_cast<int>(core::kMaxLights), "%d", 0))
            {
                now.maxLights = static_cast<std::uint32_t>(std::clamp(flames, 1, static_cast<int>(core::kMaxLights)));
            }
            save |= g_api.IsItemDeactivatedAfterEdit();
            Hint("The closest ones have priority. Fewer flames cost less GPU time.");

            g_api.EndDisabled();

            g_api.Spacing();
            if (g_api.Button("Restore defaults", {}))
            {
                now = {};
                chosen = true;
                save = true;
            }
            if (now != before)
            {
                config::SetUserSettings(now);
            }
            if (chosen)
            {
                config::ResetShadowToggle();
            }
            if (save)
            {
                g_saveFailed = !config::SaveUserSettings();
            }
            if (g_saveFailed)
            {
                g_api.TextWrapped("%s", "Could not save. The settings will last until you close the game; see ShadowProjector.log.");
            }
        }
    }  // namespace

    void RegisterMenu()
    {
        const auto module = ::GetModuleHandleW(L"SKSEMenuFramework.dll");
        if (!module)
        {
            logger::info("Menu: SKSE Menu Framework ausente; valem os ajustes do ShadowProjector.json.");
            return;
        }
        bool ok = true;
        ok &= Load(module, "AddSectionItem", g_api.AddSectionItem);
        ok &= Load(module, "igCheckbox", g_api.Checkbox);
        ok &= Load(module, "igRadioButton_Bool", g_api.RadioButton);
        ok &= Load(module, "igSliderFloat", g_api.SliderFloat);
        ok &= Load(module, "igSliderInt", g_api.SliderInt);
        ok &= Load(module, "igButton", g_api.Button);
        ok &= Load(module, "igTextWrapped", g_api.TextWrapped);
        ok &= Load(module, "igSeparatorText", g_api.SeparatorText);
        ok &= Load(module, "igSpacing", g_api.Spacing);
        ok &= Load(module, "igBeginDisabled", g_api.BeginDisabled);
        ok &= Load(module, "igEndDisabled", g_api.EndDisabled);
        ok &= Load(module, "igIsItemDeactivatedAfterEdit", g_api.IsItemDeactivatedAfterEdit);
        if (!ok)
        {
            logger::warn("Menu: nao registrado; valem os ajustes do ShadowProjector.json.");
            return;
        }
        g_api.AddSectionItem("Shadow Projector/Settings", Render);
        logger::info("Menu: registrado no SKSE Menu Framework (Shadow Projector > Settings).");
    }
}  // namespace sp::ui
