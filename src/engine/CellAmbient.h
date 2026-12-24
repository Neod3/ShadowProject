#pragma once
// Reads the effective ambient light of an interior cell, respecting Lighting
// Template inheritance. Reads the records already patched in memory, so changes
// made by other plugins during startup are included.
//
// CommonLib members used:
//   - TESObjectCELL::GetLighting() -> INTERIOR_DATA* (XCLL)
//   - TESObjectCELL::GetRuntimeData().lightingTemplate -> BGSLightingTemplate* (LTMP)
//   - INTERIOR_DATA: ambient, directional, directionalAmbientLightingColors (0x28),
//     lightingTemplateInheritanceFlags (0x58, 11 flags; NONE for the DALC)
//   - BGSLightingTemplate: data (INTERIOR_DATA, 0x20) and its own
//     directionalAmbientLightingColors (0x80)
//
// Open question (E2): which DALC the engine uses when there is a template. The result
// therefore carries all three candidates for the log, and the current choice is an
// ASSUMPTION: with a template and an inherited kAmbientColor, the template's own DALC.

#include <DirectXMath.h>
#include <cstdint>

namespace RE
{
    class TESObjectCELL;
}

namespace sp::engine
{
    // Colors of a BGSDirectionalAmbientLightingColors, normalized to [0,1].
    struct DalcColors
    {
        DirectX::XMFLOAT3 xMax{}, xMin{};
        DirectX::XMFLOAT3 yMax{}, yMin{};
        DirectX::XMFLOAT3 zMax{}, zMin{};
        DirectX::XMFLOAT3 specular{};
        float fresnelPower = 0.f;
    };

    struct AmbientEstimate
    {
        bool valid = false;           // interior cell with an XCLL or a template
        bool hasTemplate = false;
        std::uint32_t inheritFlags = 0;  // lightingTemplateInheritanceFlags (raw)

        DirectX::XMFLOAT3 ambientColor{};  // XCLL "ambient" after inheritance
        bool ambientFromTemplate = false;

        DalcColors dalc{};                // chosen DALC (see the assumption above)
        bool usedTemplateOwnDalc = false;

        // Candidates for E2 (compare with DirectionalAmbient c11 in RenderDoc).
        DalcColors cellDalc{};
        DalcColors templateDataDalc{};
        DalcColors templateOwnDalc{};

        // M such that Ambient(n) = max(0, M * (n, 1)). Row = channel (R,G,B),
        // columns = (x, y, z, constant). The DALC -> M conversion is an ASSUMPTION (E2):
        //   axis column = (max - min) / 2; constant = average of the 6 sides.
        float directionalAmbient[3][4]{};
    };

    // Resolves the effective ambient light of the cell. Null or exterior cell:
    // returns valid = false.
    [[nodiscard]] AmbientEstimate ResolveCellAmbient(RE::TESObjectCELL* cell);
}  // namespace sp::engine
