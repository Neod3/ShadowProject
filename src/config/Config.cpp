#include "PCH.h"
#include "config/Config.h"
#include "core/Limits.h"
#include <nlohmann/json.hpp>

#include <cmath>
#include <initializer_list>
#include <optional>
#include <type_traits>

namespace sp::config
{
    namespace
    {
        constexpr std::string_view kConfigPath =
            "Data/SKSE/Plugins/ShadowProjector/ShadowProjector.json";

        template <typename T>
        void ReadField(const nlohmann::json& j, const char* key, T& out)
        {
            if (auto it = j.find(key); it != j.end())
            {
                try
                {
                    out = it->get<T>();
                }
                catch (const nlohmann::json::exception& e)
                {
                    logger::warn("Config: campo '{}' com tipo inesperado ({}); mantendo padrao.", key, e.what());
                }
            }
        }

        // Number with a [lo, hi] range. Read as double so that negative or huge values are
        // NOT silently converted (nlohmann turns -1 into 4294967295 for uint32 fields).
        // Out of range: clamps and warns. Not a number / NaN / inf: keeps the default.
        template <typename T>
        void ReadRanged(const nlohmann::json& j, const char* key, T& out, double lo, double hi)
        {
            auto it = j.find(key);
            if (it == j.end())
            {
                return;
            }
            if (!it->is_number())
            {
                logger::warn("Config: campo '{}' deveria ser numerico; mantendo padrao.", key);
                return;
            }
            const double v = it->get<double>();
            if (!std::isfinite(v))
            {
                logger::warn("Config: campo '{}' nao e' finito; mantendo padrao.", key);
                return;
            }
            const double clamped = std::clamp(v, lo, hi);
            if (clamped != v)
            {
                logger::warn("Config: campo '{}'={} fora da faixa [{}, {}]; usando {}.", key, v, lo, hi, clamped);
            }
            if constexpr (std::is_integral_v<T>)
            {
                out = static_cast<T>(std::llround(clamped));
            }
            else
            {
                out = static_cast<T>(clamped);
            }
        }

        // String restricted to a set of valid values (exact comparison).
        void ReadEnum(const nlohmann::json& j, const char* key, std::string& out,
                      std::initializer_list<std::string_view> allowed)
        {
            auto it = j.find(key);
            if (it == j.end())
            {
                return;
            }
            if (!it->is_string())
            {
                logger::warn("Config: campo '{}' deveria ser texto; mantendo '{}'.", key, out);
                return;
            }
            const auto& v = it->get_ref<const std::string&>();
            if (std::find(allowed.begin(), allowed.end(), std::string_view{ v }) == allowed.end())
            {
                logger::warn("Config: campo '{}'='{}' invalido; mantendo '{}'.", key, v, out);
                return;
            }
            out = v;
        }

        void ParseGeneral(const nlohmann::json& j, GeneralConfig& out)
        {
            ReadField(j, "enabled", out.enabled);
            ReadField(j, "interiorsOnly", out.interiorsOnly);
            ReadField(j, "disableIfDetected", out.disableIfDetected);
            ReadEnum(j, "logLevel", out.logLevel, { "trace", "debug", "info", "warn", "error", "critical", "off" });
        }

        void ParseLights(const nlohmann::json& j, LightsConfig& out)
        {
            ReadRanged(j, "maxLights", out.maxLights, 0, sp::core::kMaxLights);
            ReadRanged(j, "maxOccludersPerLight", out.maxOccludersPerLight, 0, sp::core::kMaxOccludersPerLight);
            ReadRanged(j, "movingLightUpdateHz", out.movingLightUpdateHz, 1.0, 240.0);
        }

        void ParseShadow(const nlohmann::json& j, ShadowConfig& out)
        {
            ReadRanged(j, "strength", out.strength, 0.0, 1.0);
            ReadRanged(j, "alphaMax", out.alphaMax, 0.0, 1.0);
            ReadRanged(j, "softness", out.softness, 0.0, 1.0);
            ReadRanged(j, "ambientWeight", out.ambientWeight, 0.0, 1.0);
            ReadRanged(j, "epsilon", out.epsilon, 1e-6, 1e-1);
        }

        void ParseAmbient(const nlohmann::json& j, AmbientConfig& out)
        {
            ReadEnum(j, "source", out.source, { "cell", "luma" });
            ReadRanged(j, "refreshSeconds", out.refreshSeconds, 0.1, 60.0);
        }

        void ParseOccluders(const nlohmann::json& j, OccludersConfig& out)
        {
            ReadEnum(j, "defaultMode", out.defaultMode, { "bounds", "json", "voxel" });
            ReadField(j, "excludeTransparent", out.excludeTransparent);
            ReadField(j, "includeDoors", out.includeDoors);
            ReadField(j, "includeActors", out.includeActors);
        }

        void ParsePerformance(const nlohmann::json& j, PerformanceConfig& out)
        {
            ReadRanged(j, "budgetMsGpu", out.budgetMsGpu, 0.0, 100.0);
        }

        void ParseMenu(const nlohmann::json& j, UserSettings& out)
        {
            ReadField(j, "shadows", out.shadows);
            std::string style = "marcante";
            ReadEnum(j, "style", style, { "marcante", "natural" });
            out.style = style == "natural" ? ShadowStyle::kNatural : ShadowStyle::kMarked;
            ReadRanged(j, "strengthMarcante", out.strengthMarked, 0.0, kMaxShadowStrength);
            ReadRanged(j, "strengthNatural", out.strengthNatural, 0.0, kMaxShadowStrength);
        }

        std::mutex g_userLock;
        UserSettings g_user;
        std::optional<bool> g_toggle;  // set by the key; empty = follow the menu

        // Two decimals, in double: 0.35 is written as 0.35, not 0.3499999940395355.
        [[nodiscard]] double Rounded(float a_value)
        {
            return std::round(static_cast<double>(a_value) * 100.0) / 100.0;
        }

        void ParseDebug(const nlohmann::json& j, DebugConfig& out)
        {
            ReadEnum(j, "overlayMode", out.overlayMode, { "off", "occluders", "visibility", "alpha" });
        }
    }

    static ShadowProjectorConfig Load()
    {
        ShadowProjectorConfig cfg{};

        std::ifstream file{ std::string(kConfigPath) };
        if (!file.is_open())
        {
            logger::info("Config: '{}' nao encontrado; usando padroes.", kConfigPath);
            return cfg;
        }

        nlohmann::json root;
        try
        {
            file >> root;
        }
        catch (const nlohmann::json::parse_error& e)
        {
            logger::error("Config: JSON invalido em '{}' ({}); usando padroes.", kConfigPath, e.what());
            return cfg;
        }

        if (!root.is_object())
        {
            logger::error("Config: raiz de '{}' nao e' um objeto JSON; usando padroes.", kConfigPath);
            return cfg;
        }

        ReadRanged(root, "version", cfg.version, 0, 1000);
        if (cfg.version != 1)
        {
            logger::warn("Config: version={} (esperado 1); campos desconhecidos serao ignorados.", cfg.version);
        }
        if (auto it = root.find("general"); it != root.end()) ParseGeneral(*it, cfg.general);
        if (auto it = root.find("lights"); it != root.end()) ParseLights(*it, cfg.lights);
        if (auto it = root.find("shadow"); it != root.end()) ParseShadow(*it, cfg.shadow);
        if (auto it = root.find("ambient"); it != root.end()) ParseAmbient(*it, cfg.ambient);
        if (auto it = root.find("occluders"); it != root.end()) ParseOccluders(*it, cfg.occluders);
        if (auto it = root.find("performance"); it != root.end())
        {
            ParsePerformance(*it, cfg.performance);
            ReadField(*it, "autoDegrade", cfg.menu.protection);
        }
        if (auto it = root.find("debug"); it != root.end()) ParseDebug(*it, cfg.debug);
        if (auto it = root.find("menu"); it != root.end()) ParseMenu(*it, cfg.menu);
        cfg.menu.softness = cfg.shadow.softness;
        cfg.menu.maxLights = cfg.lights.maxLights;

        logger::info(
            "Config carregada: enabled={} interiorsOnly={} maxLights={} alphaMax={}",
            cfg.general.enabled, cfg.general.interiorsOnly, cfg.lights.maxLights, cfg.shadow.alphaMax);
        return cfg;
    }

    ShadowProjectorConfig LoadOrDefault()
    {
        auto cfg = Load();
        SetUserSettings(cfg.menu);
        return cfg;
    }

    UserSettings GetUserSettings()
    {
        std::scoped_lock lock(g_userLock);
        return g_user;
    }

    void SetUserSettings(const UserSettings& settings)
    {
        std::scoped_lock lock(g_userLock);
        g_user = settings;
    }

    bool ShadowsEnabled()
    {
        std::scoped_lock lock(g_userLock);
        return g_toggle.value_or(g_user.shadows);
    }

    bool ToggleShadows()
    {
        std::scoped_lock lock(g_userLock);
        g_toggle = !g_toggle.value_or(g_user.shadows);
        return *g_toggle;
    }

    void ResetShadowToggle()
    {
        std::scoped_lock lock(g_userLock);
        g_toggle.reset();
    }

    bool SaveUserSettings()
    {
        static std::mutex fileLock;  // one save at a time
        std::scoped_lock lock(fileLock);
        const auto user = GetUserSettings();
        try
        {
            auto root = nlohmann::ordered_json::object();
            if (std::ifstream in{ std::string(kConfigPath) }; in.is_open())
            {
                in >> root;  // invalid file: throws, and we do not overwrite it
            }
            root["shadow"]["softness"] = Rounded(user.softness);
            root["lights"]["maxLights"] = user.maxLights;
            root["performance"]["autoDegrade"] = user.protection;
            auto& menu = root["menu"];
            menu["shadows"] = user.shadows;
            menu["style"] = user.style == ShadowStyle::kNatural ? "natural" : "marcante";
            menu["strengthMarcante"] = Rounded(user.strengthMarked);
            menu["strengthNatural"] = Rounded(user.strengthNatural);
            const std::string text = root.dump(2) + "\n";

            const std::filesystem::path path(kConfigPath);
            std::filesystem::create_directories(path.parent_path());
            std::ofstream out(path, std::ios::trunc);
            out << text;
            out.close();
            if (!out)
            {
                logger::error("Config: nao foi possivel gravar '{}'.", kConfigPath);
                return false;
            }
        }
        catch (const std::exception& e)
        {
            logger::error("Config: ajustes nao gravados em '{}' ({}).", kConfigPath, e.what());
            return false;
        }
        logger::info("Ajustes gravados: sombras={} estilo={} forca={:.2f}/{:.2f} (marcante/natural) suavidade={:.2f} chamas={} protecao={}.",
            user.shadows, user.style == ShadowStyle::kNatural ? "natural" : "marcante", user.strengthMarked, user.strengthNatural,
            user.softness, user.maxLights, user.protection);
        return true;
    }
}  // namespace sp::config
