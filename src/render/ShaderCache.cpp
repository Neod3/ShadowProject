#include "PCH.h"
#include "render/ShaderCache.h"

#include <chrono>
#include <cstring>
#include <d3dcompiler.h>
#include <future>
#include <map>
#include <wrl/client.h>

#pragma comment(lib, "d3dcompiler.lib")

namespace sp::render
{
    namespace
    {
        constexpr std::string_view kCacheFolder = "Data/SKSE/Plugins/ShadowProjector/cache/";
        constexpr UINT kFlags = D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3;

        struct FileHeader
        {
            std::uint64_t key = 0;       // source, entry point, target and compiler
            std::uint64_t checksum = 0;  // of the result
        };

        [[nodiscard]] std::uint64_t Hash(const void* a_data, std::size_t a_size, std::uint64_t a_seed = 0xCBF29CE484222325ull)
        {
            const auto* bytes = static_cast<const std::uint8_t*>(a_data);
            for (std::size_t i = 0; i < a_size; ++i)
            {
                a_seed = (a_seed ^ bytes[i]) * 0x100000001B3ull;
            }
            return a_seed;
        }

        [[nodiscard]] std::uint64_t KeyOf(const ShaderSource& a_source)
        {
            constexpr std::uint32_t build[]{ D3D_COMPILER_VERSION, kFlags };
            auto key = Hash(build, sizeof(build));
            key = Hash(a_source.code.data(), a_source.code.size(), key);
            key = Hash(a_source.entry, std::strlen(a_source.entry) + 1, key);
            return Hash(a_source.target, std::strlen(a_source.target) + 1, key);
        }

        [[nodiscard]] ShaderCode ReadCache(const std::filesystem::path& a_path, std::uint64_t a_key)
        {
            std::ifstream file(a_path, std::ios::binary);
            const std::vector<char> bytes{ std::istreambuf_iterator<char>(file), {} };
            FileHeader header;
            if (bytes.size() <= sizeof(header))
            {
                return {};
            }
            std::memcpy(&header, bytes.data(), sizeof(header));
            ShaderCode code(bytes.begin() + sizeof(header), bytes.end());
            return header.key == a_key && header.checksum == Hash(code.data(), code.size()) ? code : ShaderCode{};
        }

        void WriteCache(const std::filesystem::path& a_path, std::uint64_t a_key, const ShaderCode& a_code)
        {
            std::error_code ec;
            std::filesystem::create_directories(a_path.parent_path(), ec);
            const FileHeader header{ a_key, Hash(a_code.data(), a_code.size()) };
            std::ofstream file(a_path, std::ios::binary | std::ios::trunc);
            file.write(reinterpret_cast<const char*>(&header), sizeof(header));
            file.write(reinterpret_cast<const char*>(a_code.data()), static_cast<std::streamsize>(a_code.size()));
            file.close();
            if (!file)
            {
                logger::warn("Shaders: nao foi possivel gravar '{}'; sera compilado de novo na proxima vez.", a_path.string());
            }
        }

        [[nodiscard]] ShaderCode Build(const ShaderSource& a_source)
        {
            const auto start = std::chrono::steady_clock::now();
            const auto elapsed = [&] {
                return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
            };
            const std::filesystem::path path = fmt::format("{}{}_{}.bin", kCacheFolder, a_source.name, a_source.entry);
            const auto key = KeyOf(a_source);
            if (auto code = ReadCache(path, key); !code.empty())
            {
                logger::info("Shaders: {} {} lido do cache em {} ms.", a_source.name, a_source.entry, elapsed());
                return code;
            }
            Microsoft::WRL::ComPtr<ID3DBlob> blob;
            Microsoft::WRL::ComPtr<ID3DBlob> err;
            const std::string name = fmt::format("{}.hlsl", a_source.name);
            if (FAILED(::D3DCompile(a_source.code.data(), a_source.code.size(), name.c_str(), nullptr, nullptr, a_source.entry,
                    a_source.target, kFlags, 0, blob.GetAddressOf(), err.GetAddressOf())))
            {
                logger::critical("Shaders: falha compilando {} {}: {}", a_source.name, a_source.entry,
                    err ? static_cast<const char*>(err->GetBufferPointer()) : "(sem mensagem)");
                return {};
            }
            const auto* bytes = static_cast<const std::uint8_t*>(blob->GetBufferPointer());
            ShaderCode code(bytes, bytes + blob->GetBufferSize());
            logger::info("Shaders: {} {} compilado em {} ms.", a_source.name, a_source.entry, elapsed());
            WriteCache(path, key, code);
            return code;
        }

        // An exception here would reach the render thread through the future.
        [[nodiscard]] ShaderCode BuildSafe(const ShaderSource& a_source) noexcept
        {
            try
            {
                return Build(a_source);
            }
            catch (const std::exception& e)
            {
                logger::critical("Shaders: {} {} falhou ({}).", a_source.name, a_source.entry, e.what());
                return {};
            }
        }

        std::mutex g_lock;

        // Never destroyed: closing the game with a compilation in progress must not wait for
        // it during process exit.
        [[nodiscard]] auto& Jobs()
        {
            static auto& jobs = *new std::map<std::string, std::shared_future<ShaderCode>>();
            return jobs;
        }
    }  // namespace

    void PrepareShader(const ShaderSource& a_source)
    {
        std::scoped_lock lock(g_lock);
        auto& job = Jobs()[fmt::format("{}_{}", a_source.name, a_source.entry)];
        if (!job.valid())
        {
            job = std::async(std::launch::async, BuildSafe, a_source).share();
        }
    }

    bool ShadersReady()
    {
        std::scoped_lock lock(g_lock);
        return std::ranges::all_of(Jobs(), [](const auto& j) { return j.second.wait_for(0s) == std::future_status::ready; });
    }

    const ShaderCode& GetShader(const ShaderSource& a_source)
    {
        PrepareShader(a_source);
        std::shared_future<ShaderCode> job;
        {
            std::scoped_lock lock(g_lock);
            job = Jobs().at(fmt::format("{}_{}", a_source.name, a_source.entry));
        }
        return job.get();  // the map keeps the result: the reference stays valid
    }
}  // namespace sp::render
