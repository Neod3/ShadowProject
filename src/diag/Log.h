#pragma once
// File log, through spdlog, following the usual SKSE::log pattern of
// CommonLibSSE-NG plugins.

#include <string_view>

namespace sp::diag
{
    // Called once in SKSEPlugin_Load, before anything else.
    // Starts at "info" (the config has not been read yet).
    void InitLogging();

    // Applies general.logLevel ("trace".."critical", "off") after the config is
    // loaded. Unknown level: keeps the current one and warns.
    void SetLogLevel(std::string_view name);
}  // namespace sp::diag
