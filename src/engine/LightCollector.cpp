#include "PCH.h"
#include "engine/LightCollector.h"

#include <bit>
#include <cmath>
#include <map>
#include <thread>
#include <unordered_set>

namespace sp::engine
{
    namespace
    {
        // Flickering lights move by about 0.5 units between readings; only count as
        // movement above this.
        constexpr float kMovingEpsilon = 2.0f;  // game units

        // Below this (largest color channel * fade * lodDimmer) the light is off or
        // fading and does not enter the snapshot.
        constexpr float kDarkThreshold = 1e-3f;

        // Sorting advantage for lights that were already in the snapshot (+15%).
        constexpr float kKeepBonus = 0.15f;

        [[nodiscard]] float Distance(const DirectX::XMFLOAT3& a, const DirectX::XMFLOAT3& b) noexcept
        {
            const float dx = a.x - b.x;
            const float dy = a.y - b.y;
            const float dz = a.z - b.z;
            return std::sqrt(dx * dx + dy * dy + dz * dz);
        }
    }

    namespace
    {
        struct LightMarks
        {
            bool known = false;    // Community Shaders has already marked this light
            bool clean = false;    // no leftover of another value under the marks
            bool inverse = false;  // InverseSquare curve, with a valid size
            bool linear = false;
        };

        // Marks that Community Shaders 2.0.8 keeps in the NiLight, in place of ambient.red
        // (LightLimitFix, RuntimeLightDataExt; docs/experiments/E5.md). It only sets the bits,
        // without clearing what was there: ReLight lights keep a 1.0f underneath (3F800500). So
        // the curve is read from the bits, as it does, and the rest is not required to be zero.
        [[nodiscard]] LightMarks ReadMarks(std::uint32_t a_flags, float a_size) noexcept
        {
            constexpr std::uint32_t kInitialised = 1u << 8;
            constexpr std::uint32_t kInverseSquare = 1u << 10;
            constexpr std::uint32_t kLinear = 1u << 11;
            LightMarks out;
            out.known = (a_flags & kInitialised) != 0;
            out.clean = (a_flags >> 24) == 0;
            out.inverse = out.known && (a_flags & kInverseSquare) != 0 &&
                          std::isfinite(a_size) && a_size >= 0.f && a_size < 500.f;
            out.linear = out.known && (a_flags & kLinear) != 0;
            return out;
        }

        template <class RuntimeData>
        void ReadCurve(const RuntimeData& a_rd, LightSnapshot& a_out)
        {
            const float size = a_rd.radius.z;
            const auto marks = ReadMarks(std::bit_cast<std::uint32_t>(a_rd.ambient.red), size);
            // linearColor only decides what counts as a flame (IsFlameLight). With a leftover
            // underneath, the gamma limit is kept: a ReLight candle comes marked as linear with a blue
            // of 0.361 and would be rejected by 0.011.
            a_out.linearColor = marks.linear && marks.clean;
            a_out.inverseSquare = marks.inverse;
            a_out.size = marks.inverse ? size : 0.f;
            a_out.leftover = marks.known && !marks.clean;
            a_out.curveRadius = a_out.radius;
        }
    }

    CollectStats LightCollector::Collect(std::vector<LightSnapshot>& out, std::size_t maxLights,
        std::vector<LightSnapshot>* allLit, std::vector<LightSnapshot>* gameShadowLights)
    {
        out.clear();
        if (gameShadowLights)
        {
            gameShadowLights->clear();
        }
        if (allLit)
        {
            allLit->clear();
        }
        CollectStats stats{};

        auto* ssn = RE::BSShaderManager::State::GetSingleton().shadowSceneNode[0];
        if (!ssn)
        {
            return stats;
        }

        // Copies the NiPointers first: the engine's list may change after this call, but
        // the copied lights stay alive for as long as we keep them in held_.
        const auto& active = ssn->GetRuntimeData().activeLights;
        stats.active = active.size();

        std::vector<RE::NiPointer<RE::BSLight>> current;
        current.reserve(active.size());
        for (const auto& p : active)
        {
            if (p)
            {
                current.push_back(p);
            }
        }

        const auto* player = RE::PlayerCharacter::GetSingleton();
        const RE::NiPoint3 eye = player ? player->GetPosition() : RE::NiPoint3{};

        // Relevance (distance and intensity): estimated contribution at the player,
        // luminance * (1 - (d/r)^2). Tie (lights that do not reach the player):
        // smallest (d - r) first.
        struct Candidate
        {
            RE::BSLight* light;
            float contribution;
            float gap;
        };
        std::vector<Candidate> candidates;
        candidates.reserve(current.size());

        std::unordered_map<const RE::BSLight*, Tracked> nextTracked;
        nextTracked.reserve(current.size());

        for (auto& lp : current)
        {
            RE::BSLight* bl = lp.get();
            if (!bl->pointLight || bl->ambientLight)
            {
                continue;
            }
            RE::NiLight* nl = bl->light.get();
            if (!nl)
            {
                continue;
            }
            const float radius = nl->GetLightRuntimeData().radius.x;
            if (!std::isfinite(radius) || radius <= 0.f)
            {
                continue;
            }
            ++stats.valid;

            // BSLight::worldTranslate is a copy, and for some placed lights it stays at
            // (0, 0, 0). In that case the position of the NiLight itself is used.
            RE::NiPoint3 lightPos = bl->worldTranslate;
            const bool unset = lightPos.x == 0.f && lightPos.y == 0.f && lightPos.z == 0.f;
            if (unset)
            {
                lightPos = nl->world.translate;
            }
            const DirectX::XMFLOAT3 pos{ lightPos.x, lightPos.y, lightPos.z };
            if (!std::isfinite(pos.x + pos.y + pos.z))
            {
                continue;  // an invalid position would break the sort below
            }

            // Stable id: reused if the light was already tracked.
            Tracked t{};
            bool wasKept = false;
            if (auto it = tracked_.find(bl); it != tracked_.end())
            {
                t.id = it->second.id;
                wasKept = it->second.kept;
            }
            else
            {
                t.id = ++idCounter_;
                ++stats.added;
                if (unset)
                {
                    logger::info("Luz #{} sem posicao no BSLight; NiLight diz ({:.1f}, {:.1f}, {:.1f}).", t.id, pos.x, pos.y, pos.z);
                }
            }
            t.lastPos = pos;
            nextTracked.emplace(bl, t);

            const auto& rd = nl->GetLightRuntimeData();
            const float k = rd.fade * bl->lodDimmer;
            const float peak = std::max({ rd.diffuse.red, rd.diffuse.green, rd.diffuse.blue }) * k;
            if (!std::isfinite(peak) || peak < kDarkThreshold)
            {
                ++stats.dark;  // still tracked (stable id), but outside the snapshot
                continue;
            }

            const float d = eye.GetDistance(lightPos);
            const float x = std::min(1.f, d / radius);
            const float lum = (0.2126f * rd.diffuse.red + 0.7152f * rd.diffuse.green + 0.0722f * rd.diffuse.blue) * k;
            // Hysteresis: a light already in the snapshot only leaves if another one is clearly
            // more relevant. Without it, two candles with almost the same contribution swap
            // places at every reading because of the flicker.
            const float bonus = wasKept ? 1.f + kKeepBonus : 1.f;
            candidates.push_back({ bl, lum * (1.f - x * x) * bonus, d - radius });
        }

        std::ranges::sort(candidates, [](const Candidate& a, const Candidate& b) {
            if (a.contribution != b.contribution)
            {
                return a.contribution > b.contribution;
            }
            return a.gap < b.gap;
        });
        const std::size_t keep = std::min(maxLights, candidates.size());

        const std::size_t emit = allLit ? candidates.size() : keep;

        out.reserve(keep);
        for (std::size_t i = 0; i < emit; ++i)
        {
            RE::BSLight* bl = candidates[i].light;
            const auto& rd = bl->light->GetLightRuntimeData();
            auto& t = nextTracked.at(bl);
            t.kept = i < keep;

            LightSnapshot s{};
            s.light = bl;
            s.position = t.lastPos;
            const float k = rd.fade * bl->lodDimmer;
            s.color = { rd.diffuse.red * k, rd.diffuse.green * k, rd.diffuse.blue * k };
            s.radius = rd.radius.x;
            ReadCurve(rd, s);
            s.portalStrict = bl->portalStrict;
            // s.roomMask: left at zero; rooms are resolved in ShadowScene
            s.stableId = t.id;
            if (auto it = tracked_.find(bl); it != tracked_.end())
            {
                s.moving = Distance(it->second.lastPos, t.lastPos) > kMovingEpsilon;
            }
            if (i < keep)
            {
                out.push_back(s);
            }
            if (allLit)
            {
                allLit->push_back(s);
            }
        }
        stats.kept = out.size();

        if (gameShadowLights)
        {
            std::vector<RE::NiPointer<RE::BSShadowLight>> shadowLights;
            for (const auto& p : ssn->GetRuntimeData().activeShadowLights)
            {
                if (p)
                {
                    shadowLights.push_back(p);
                }
            }
            for (const auto& p : shadowLights)
            {
                RE::BSShadowLight* bl = p.get();
                RE::NiLight* nl = bl->light.get();
                if (!nl || bl->ambientLight || bl->GetIsFrustumOrDirectionalLight())
                {
                    continue;
                }
                const auto& rd = nl->GetLightRuntimeData();
                const float k = rd.fade * bl->lodDimmer;
                const float peak = std::max({ rd.diffuse.red, rd.diffuse.green, rd.diffuse.blue }) * k;
                if (!std::isfinite(peak) || peak < kDarkThreshold || !std::isfinite(rd.radius.x) || rd.radius.x <= 0.f)
                {
                    continue;
                }
                const auto& at = nl->world.translate;
                if (!std::isfinite(at.x + at.y + at.z))
                {
                    continue;
                }
                LightSnapshot s{};
                s.light = bl;
                s.position = { at.x, at.y, at.z };
                s.color = { rd.diffuse.red * k, rd.diffuse.green * k, rd.diffuse.blue * k };
                s.radius = rd.radius.x;
                ReadCurve(rd, s);
                s.portalStrict = bl->portalStrict;
                s.gameShadow = true;
                // Without an id of their own, SmoothFlames mixes the positions of all of them (they
                // become light 0). ReLight only, so that results with other mods do not change.
                if (s.leftover)
                {
                    s.stableId = reinterpret_cast<std::uintptr_t>(bl);
                }
                gameShadowLights->push_back(s);
            }
            heldShadow_ = std::move(shadowLights);
        }

        tracked_ = std::move(nextTracked);
        held_ = std::move(current);
        return stats;
    }

    void LightCollector::Reset()
    {
        tracked_.clear();
        held_.clear();
        heldShadow_.clear();
    }

    namespace
    {
        // State touched ONLY on the main thread (inside the tasks).
        LightCollector g_logCollector;
        RE::FormID g_lastCellId = 0;
        std::vector<std::uint64_t> g_lastIds;
        // Cell inventory: ids already listed, accumulated summary and how many valid
        // lights there were in the previous reading (to know whether it settled).
        std::unordered_set<std::uint64_t> g_inventoried;
        std::map<std::string, int> g_inventoryGroups;
        std::array<int, 3> g_inventoryCurves{};  // by LightCurve::Kind
        std::unordered_set<const RE::BSLight*> g_inventoriedShadow;
        std::size_t g_lastValid = 0;
        std::atomic_bool g_taskPending{ false };

        struct LightOrigin
        {
            std::string text;   // for the log line
            std::string group;  // plugin of the base form + category, for the summary
        };

        // Walks up the scene graph from the NiLight to the first node with userData (the
        // owning reference). LIGH base = light placed in the cell (e.g. a fill light);
        // any other base = light attached to an object (candle, torch, Light Placer).
        [[nodiscard]] LightOrigin DescribeOrigin(const RE::BSLight* bl)
        {
            const RE::NiAVObject* node = bl->light.get();
            for (int depth = 0; node && depth < 32; ++depth, node = node->parent)
            {
                const auto* ref = node->GetUserData();
                if (!ref)
                {
                    continue;
                }
                const auto* base = ref->GetBaseObject();
                const auto* refFile = ref->GetFile(0);
                const auto* baseFile = base ? base->GetFile(0) : nullptr;
                const std::string_view refPlugin = refFile ? refFile->GetFilename() : std::string_view{ "runtime" };
                const std::string_view basePlugin = baseFile ? baseFile->GetFilename() : std::string_view{ "?" };
                const bool placedLight = base && base->Is(RE::FormType::Light);
                const std::string_view type = base ? RE::FormTypeToString(base->GetFormType()) : std::string_view{ "?" };

                LightOrigin o;
                o.text = fmt::format("{} ref={:08X}[{}] base={:08X} {}[{}]",
                    placedLight ? "colocada" : "anexada",
                    ref->GetFormID(), refPlugin, base ? base->GetFormID() : 0u, type, basePlugin);
                o.group = fmt::format("{} {} [{}]", placedLight ? "colocada" : "anexada", type, basePlugin);
                return o;
            }
            return { "sem dono no grafo de cena", "sem dono" };
        }

        // Curve that Community Shaders uses to fade the light with distance (E5). It keeps
        // this in the NiLight itself, in fields the game does not use for point lights:
        // LLFCommon::RuntimeLightDataExt and LightFlags of CS 2.0.8. Read-only, and used
        // here only for the log.
        struct LightCurve
        {
            enum Kind : std::uint32_t
            {
                kUnknown,  // CS has not marked this light
                kGame,     // 1 - (d/r)^2
                kInverse,  // fade * 4 * S / (d^2 + S * size^2 / 2)
            };
            Kind kind = kUnknown;
            std::string text;
        };

        [[nodiscard]] LightCurve DescribeCurve(const RE::BSLight* bl)
        {
            const auto& rd = bl->light->GetLightRuntimeData();
            const auto flags = std::bit_cast<std::uint32_t>(rd.ambient.red);
            const auto marks = ReadMarks(flags, rd.radius.z);
            if (!marks.known)
            {
                return { LightCurve::kUnknown, fmt::format("curva=? (marcas {:08X})", flags) };
            }
            return { marks.inverse ? LightCurve::kInverse : LightCurve::kGame,
                fmt::format("curva={} tamanho={:.2f} corte={:.3f} fade={:.3f} dimmer={:.2f}{} LIGH={:08X} marcas={:08X}",
                    marks.inverse ? "inversa" : "jogo", rd.radius.z, rd.ambient.green, rd.fade, bl->lodDimmer,
                    marks.linear ? " linear" : "", std::bit_cast<std::uint32_t>(rd.ambient.blue), flags) };
        }

        // Lists each lit light once per cell, with its origin, and a summary per plugin and
        // category. Incremental, because a cell keeps loading and turning lights on for
        // several seconds after the player enters.
        void LogInventory(RE::FormID cellId, const std::vector<LightSnapshot>& lit, const CollectStats& stats)
        {
            // Only when the set of lights is the same as in the previous reading: while the
            // cell is loading, the positions are not valid yet.
            const bool stable = stats.valid > 0 && stats.added == 0 && stats.valid == g_lastValid;
            g_lastValid = stats.valid;
            if (!stable)
            {
                return;
            }

            std::vector<const LightSnapshot*> fresh;
            for (const auto& l : lit)
            {
                if (g_inventoried.insert(l.stableId).second)
                {
                    fresh.push_back(&l);
                }
            }
            if (fresh.empty())
            {
                return;
            }

            logger::info("Inventario de luzes [celula {:08X}]: +{} novas, {} listadas no total | validas={} apagadas={}",
                cellId, fresh.size(), g_inventoried.size(), stats.valid, stats.dark);
            for (const auto* l : fresh)
            {
                const auto origin = DescribeOrigin(l->light);
                ++g_inventoryGroups[origin.group];
                const auto curve = DescribeCurve(l->light);
                ++g_inventoryCurves[curve.kind];
                logger::info("  inv #{} pos=({:.1f}, {:.1f}, {:.1f}) raio={:.1f} cor=({:.3f}, {:.3f}, {:.3f}) {} | {}",
                    l->stableId, l->position.x, l->position.y, l->position.z, l->radius,
                    l->color.x, l->color.y, l->color.z, curve.text, origin.text);
            }
            for (const auto& [group, count] : g_inventoryGroups)
            {
                logger::info("  resumo: {} x{}", group, count);
            }
            logger::info("  curvas: {} inversas, {} do jogo, {} sem dados", g_inventoryCurves[LightCurve::kInverse],
                g_inventoryCurves[LightCurve::kGame], g_inventoryCurves[LightCurve::kUnknown]);
        }

        // Fires with a shadow made by the game are not part of the inventory above.
        void LogGameShadowLights(const std::vector<LightSnapshot>& lights)
        {
            for (const auto& l : lights)
            {
                if (g_inventoriedShadow.insert(l.light).second)
                {
                    logger::info("  inv sombra-do-jogo pos=({:.1f}, {:.1f}, {:.1f}) raio={:.1f} cor=({:.3f}, {:.3f}, {:.3f}) {} | {}",
                        l.position.x, l.position.y, l.position.z, l.radius, l.color.x, l.color.y, l.color.z,
                        DescribeCurve(l.light).text, DescribeOrigin(l.light).text);
                }
            }
        }

        void LogLightsOnce(std::size_t maxLights, bool interiorsOnly)
        {
            const auto* player = RE::PlayerCharacter::GetSingleton();
            auto* cell = player ? player->GetParentCell() : nullptr;
            if (!cell)
            {
                return;
            }

            if (cell->GetFormID() != g_lastCellId)
            {
                g_lastCellId = cell->GetFormID();
                g_logCollector.Reset();
                g_lastIds.clear();
                g_inventoried.clear();
                g_inventoryGroups.clear();
                g_inventoryCurves.fill(0);
                g_inventoriedShadow.clear();
                g_lastValid = 0;
            }

            if (interiorsOnly && !cell->IsInteriorCell())
            {
                return;
            }

            std::vector<LightSnapshot> lights;
            std::vector<LightSnapshot> lit;
            std::vector<LightSnapshot> gameShadow;
            const auto stats = g_logCollector.Collect(lights, maxLights, &lit, &gameShadow);
            LogInventory(cell->GetFormID(), lit, stats);
            LogGameShadowLights(gameShadow);

            // Cell still loading: avoids an "ativas=0" line at every entry.
            if (lights.empty() && g_lastIds.empty())
            {
                return;
            }

            // Compares the SET of ids (the order changes as the player moves).
            std::vector<std::uint64_t> ids;
            ids.reserve(lights.size());
            for (const auto& l : lights)
            {
                ids.push_back(l.stableId);
            }
            std::ranges::sort(ids);
            const bool changed = ids != g_lastIds;
            g_lastIds = std::move(ids);

            const auto level = changed ? spdlog::level::info : spdlog::level::debug;
            const auto ppos = player->GetPosition();
            spdlog::log(level,
                "Luzes [celula {:08X}]: ativas={} pontuais_validas={} apagadas={} no_snapshot={} | jogador=({:.1f}, {:.1f}, {:.1f})",
                cell->GetFormID(), stats.active, stats.valid, stats.dark, stats.kept, ppos.x, ppos.y, ppos.z);

            for (const auto& l : lights)
            {
                spdlog::log(level,
                    "  luz #{} ptr={} pos=({:.1f}, {:.1f}, {:.1f}) raio={:.1f} cor=({:.3f}, {:.3f}, {:.3f}) "
                    "portalStrict={} movendo={} | {}",
                    l.stableId, static_cast<const void*>(l.light),
                    l.position.x, l.position.y, l.position.z, l.radius,
                    l.color.x, l.color.y, l.color.z, l.portalStrict, l.moving,
                    DescribeOrigin(l.light).text);
            }
        }
    }

    void StartLightLog(float intervalSeconds, std::size_t maxLights, bool interiorsOnly)
    {
        if (!(intervalSeconds > 0.f))
        {
            logger::info("LightLog: desligado (debug.lightLogSeconds = 0).");
            return;
        }

        maxLights = std::min<std::size_t>(maxLights, 12);  // log only; 32 lines per reading is too much
        logger::info("LightLog: a cada {:.1f}s, ate {} luzes, interiorsOnly={}.", intervalSeconds, maxLights, interiorsOnly);

        // The helper thread only schedules; the engine is read inside the task, on the
        // main thread. Never more than one pending task.
        std::thread([intervalSeconds, maxLights, interiorsOnly] {
            const auto period = std::chrono::duration<float>(intervalSeconds);
            for (;;)
            {
                std::this_thread::sleep_for(period);
                if (g_taskPending.exchange(true))
                {
                    continue;
                }
                const auto* tasks = SKSE::GetTaskInterface();
                if (!tasks)
                {
                    g_taskPending = false;
                    continue;
                }
                tasks->AddTask([maxLights, interiorsOnly] {
                    LogLightsOnce(maxLights, interiorsOnly);
                    g_taskPending = false;
                });
            }
        }).detach();
    }
}  // namespace sp::engine
