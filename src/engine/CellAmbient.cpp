#include "PCH.h"
#include "engine/CellAmbient.h"

namespace sp::engine
{
    namespace
    {
        using Inherit = RE::INTERIOR_DATA::Inherit;

        [[nodiscard]] DirectX::XMFLOAT3 ToFloat3(const RE::Color& c) noexcept
        {
            return { c.red / 255.f, c.green / 255.f, c.blue / 255.f };
        }

        [[nodiscard]] DalcColors ToDalc(const RE::BGSDirectionalAmbientLightingColors& d) noexcept
        {
            DalcColors out{};
            out.xMax = ToFloat3(d.directional.x.max);
            out.xMin = ToFloat3(d.directional.x.min);
            out.yMax = ToFloat3(d.directional.y.max);
            out.yMin = ToFloat3(d.directional.y.min);
            out.zMax = ToFloat3(d.directional.z.max);
            out.zMin = ToFloat3(d.directional.z.min);
            out.specular = ToFloat3(d.specular);
            out.fresnelPower = d.fresnelPower;
            return out;
        }

        [[nodiscard]] float Channel(const DirectX::XMFLOAT3& v, int c) noexcept
        {
            return c == 0 ? v.x : (c == 1 ? v.y : v.z);
        }

        // ASSUMPTION (E2): linear approximation of the ambient cube.
        void BuildMatrix(const DalcColors& d, float (&m)[3][4]) noexcept
        {
            const DirectX::XMFLOAT3* maxs[3] = { &d.xMax, &d.yMax, &d.zMax };
            const DirectX::XMFLOAT3* mins[3] = { &d.xMin, &d.yMin, &d.zMin };
            for (int c = 0; c < 3; ++c)
            {
                float sum = 0.f;
                for (int axis = 0; axis < 3; ++axis)
                {
                    const float hi = Channel(*maxs[axis], c);
                    const float lo = Channel(*mins[axis], c);
                    m[c][axis] = (hi - lo) * 0.5f;
                    sum += hi + lo;
                }
                m[c][3] = sum / 6.f;
            }
        }
    }

    AmbientEstimate ResolveCellAmbient(RE::TESObjectCELL* cell)
    {
        AmbientEstimate out{};

        if (!cell || !cell->IsInteriorCell())
        {
            return out;
        }

        const RE::INTERIOR_DATA* lighting = cell->GetLighting();
        const RE::BGSLightingTemplate* tmpl = cell->GetRuntimeData().lightingTemplate;
        if (!lighting && !tmpl)
        {
            return out;
        }

        out.valid = true;
        out.hasTemplate = tmpl != nullptr;

        if (lighting)
        {
            out.inheritFlags = lighting->lightingTemplateInheritanceFlags.underlying();
            out.cellDalc = ToDalc(lighting->directionalAmbientLightingColors);
        }
        if (tmpl)
        {
            out.templateDataDalc = ToDalc(tmpl->data.directionalAmbientLightingColors);
            out.templateOwnDalc = ToDalc(tmpl->directionalAmbientLightingColors);
        }

        // Without XCLL, everything comes from the template. With XCLL, field by field,
        // according to the flag.
        const bool inheritAmbient =
            tmpl && (!lighting || lighting->lightingTemplateInheritanceFlags.any(Inherit::kAmbientColor));

        out.ambientFromTemplate = inheritAmbient;
        out.ambientColor = inheritAmbient ? ToFloat3(tmpl->data.ambient) : ToFloat3(lighting->ambient);

        // DALC: it has no flag of its own. ASSUMPTION (E2): it follows kAmbientColor and
        // uses the template's own DALC (DALC subrecord of the LGTM).
        out.usedTemplateOwnDalc = inheritAmbient;
        out.dalc = inheritAmbient ? out.templateOwnDalc : out.cellDalc;

        BuildMatrix(out.dalc, out.directionalAmbient);
        return out;
    }
}  // namespace sp::engine
