#pragma once
// Compiles the embedded shaders outside the render thread and keeps the result in
// Data/SKSE/Plugins/ShadowProjector/cache/, one file per shader. The file is only valid
// for the same source and the same compiler; otherwise it is made again. If it cannot be
// written, the shaders are compiled every time the game starts.

#include <cstdint>
#include <string_view>
#include <vector>

namespace sp::render
{
    struct ShaderSource
    {
        std::string_view name;  // unique per source; becomes a file name
        std::string_view code;
        const char* entry;
        const char* target;
    };
    using ShaderCode = std::vector<std::uint8_t>;

    // Starts preparing in the background. Repeating the request does nothing.
    void PrepareShader(const ShaderSource& a_source);

    // No request in progress?
    [[nodiscard]] bool ShadersReady();

    // Result, waiting if needed. Empty = failed (reason in the log).
    [[nodiscard]] const ShaderCode& GetShader(const ShaderSource& a_source);
}  // namespace sp::render
