#include "PCH.h"
#include "engine/CellEvents.h"
#include "engine/CellAmbient.h"

namespace sp::engine
{
    namespace
    {
        bool g_interiorsOnly = true;

        void LogDalc(std::string_view label, const DalcColors& d)
        {
            logger::debug(
                "    {}: +X({:.3f},{:.3f},{:.3f}) -X({:.3f},{:.3f},{:.3f}) "
                "+Y({:.3f},{:.3f},{:.3f}) -Y({:.3f},{:.3f},{:.3f}) "
                "+Z({:.3f},{:.3f},{:.3f}) -Z({:.3f},{:.3f},{:.3f}) "
                "spec({:.3f},{:.3f},{:.3f}) fresnel={:.3f}",
                label,
                d.xMax.x, d.xMax.y, d.xMax.z, d.xMin.x, d.xMin.y, d.xMin.z,
                d.yMax.x, d.yMax.y, d.yMax.z, d.yMin.x, d.yMin.y, d.yMin.z,
                d.zMax.x, d.zMax.y, d.zMax.z, d.zMin.x, d.zMin.y, d.zMin.z,
                d.specular.x, d.specular.y, d.specular.z, d.fresnelPower);
        }

        // Runs on the main thread (task), outside the hook.
        void LogCell(RE::FormID cellId)
        {
            auto* cell = RE::TESForm::LookupByID<RE::TESObjectCELL>(cellId);
            if (!cell)
            {
                return;
            }

            const char* name = cell->GetName();
            const bool interior = cell->IsInteriorCell();
            logger::info("Celula: {:08X} '{}' {}", cellId, name ? name : "", interior ? "interior" : "exterior");

            if (!interior)
            {
                if (g_interiorsOnly)
                {
                    logger::info("  exterior ignorada (general.interiorsOnly = true).");
                }
                return;
            }

            const auto amb = ResolveCellAmbient(cell);
            if (!amb.valid)
            {
                logger::info("  ambiente: sem XCLL nem template.");
                return;
            }

            logger::info(
                "  ambiente: template={} inherit=0x{:03X} ambient=({:.3f}, {:.3f}, {:.3f}) [{}] DALC={} (hipotese, ver E2)",
                amb.hasTemplate, amb.inheritFlags,
                amb.ambientColor.x, amb.ambientColor.y, amb.ambientColor.z,
                amb.ambientFromTemplate ? "template" : "celula",
                amb.usedTemplateOwnDalc ? "template(proprio)" : "celula");

            const auto& m = amb.directionalAmbient;
            logger::info(
                "  M (DALC->3x4, hipotese): R[{:.3f} {:.3f} {:.3f} | {:.3f}] G[{:.3f} {:.3f} {:.3f} | {:.3f}] B[{:.3f} {:.3f} {:.3f} | {:.3f}]",
                m[0][0], m[0][1], m[0][2], m[0][3],
                m[1][0], m[1][1], m[1][2], m[1][3],
                m[2][0], m[2][1], m[2][2], m[2][3]);

            // Candidates for E2 (debug level).
            LogDalc("DALC celula        ", amb.cellDalc);
            if (amb.hasTemplate)
            {
                LogDalc("DALC template.data ", amb.templateDataDalc);
                LogDalc("DALC template.DALC ", amb.templateOwnDalc);
            }
        }

        struct SetParentCellHook
        {
            static void thunk(RE::PlayerCharacter* a_this, RE::TESObjectCELL* a_cell)
            {
                RE::TESObjectCELL* before = a_this ? a_this->GetParentCell() : nullptr;
                func(a_this, a_cell);  // the original (or the chained hook) always goes first

                if (a_cell && a_cell != before)
                {
                    if (const auto* tasks = SKSE::GetTaskInterface())
                    {
                        const RE::FormID id = a_cell->GetFormID();
                        tasks->AddTask([id] { LogCell(id); });
                    }
                }
            }

            static inline REL::Relocation<decltype(thunk)> func;
        };
    }

    void InstallCellEventHooks(bool interiorsOnly)
    {
        g_interiorsOnly = interiorsOnly;

        REL::Relocation<std::uintptr_t> vtbl{ RE::VTABLE_PlayerCharacter[0] };
        const auto idx = REL::Relocate<std::size_t>(0x98, 0x98, 0x99);
        SetParentCellHook::func = vtbl.write_vfunc(idx, SetParentCellHook::thunk);

        logger::info("CellEvents: hook PlayerCharacter::SetParentCell (vfunc 0x{:X}) instalado.", idx);
    }

    bool TryRegisterLumaClient()
    {
        // Optional and not implemented: register Luma's ClientCallbacks through MMSF
        // (QueryService). Luma is NOT a dependency: the ambient light is already read
        // straight from the records (ResolveCellAmbient).
        logger::info("TryRegisterLumaClient: stub -- integracao opcional ainda nao implementada.");
        return false;
    }
}  // namespace sp::engine
