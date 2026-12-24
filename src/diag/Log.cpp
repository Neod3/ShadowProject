#include "PCH.h"
#include "diag/Log.h"

namespace sp::diag
{
    void InitLogging()
    {
        auto path = SKSE::log::log_directory();
        if (!path)
        {
            return;
        }
        *path /= fmt::format("{}.log", SKSE::PluginDeclaration::GetSingleton()->GetName());

        std::shared_ptr<spdlog::logger> log;
        if (IsDebuggerPresent())
        {
            log = std::make_shared<spdlog::logger>(
                "Global"s, std::make_shared<spdlog::sinks::msvc_sink_mt>());
        }
        else
        {
            log = std::make_shared<spdlog::logger>(
                "Global"s, std::make_shared<spdlog::sinks::basic_file_sink_mt>(path->string(), true));
        }
        spdlog::set_default_logger(std::move(log));
        // Starts at "info"; the final level comes from general.logLevel through
        // SetLogLevel() once the config is read. Immediate flush only from info up
        // (not trace): avoids one disk flush per trace line in per-frame paths. The
        // periodic flush covers the rest.
        spdlog::set_level(spdlog::level::info);
        spdlog::flush_on(spdlog::level::info);
        spdlog::flush_every(std::chrono::seconds(1));
        spdlog::set_pattern("[%H:%M:%S] [%l] %v"s);
    }

    void SetLogLevel(std::string_view name)
    {
        const auto level = spdlog::level::from_str(std::string(name));
        // from_str returns "off" for unknown text; only accept a literal "off".
        if (level == spdlog::level::off && name != "off")
        {
            logger::warn("Log: nivel '{}' desconhecido; mantendo o atual.", name);
            return;
        }
        spdlog::set_level(level);
    }
}  // namespace sp::diag
