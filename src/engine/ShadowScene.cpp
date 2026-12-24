#include "PCH.h"
#include "engine/ShadowScene.h"

#include "engine/CellAmbient.h"
#include "engine/LightCollector.h"

#include "REX/W32/Bridge.h"  // REX::W32::AsReal (left out of RE/Skyrim.h on purpose)

#include <bit>
#include <cctype>
#include <cmath>
#include <unordered_set>

namespace sp::engine
{
    namespace
    {
        using DirectX::XMFLOAT3;
        using Clock = std::chrono::steady_clock;

        constexpr float kFlameBlueRatio = 0.35f;       // linear color
        constexpr float kFlameBlueRatioGamma = 0.62f;  // the same limit in gamma: 0.35^(1/2.2)
        constexpr float kSearchRange = 2400.f;  // from the player; objects farther away cast nothing
        constexpr float kGlowRange = 6000.f;    // windows: shadows on them can be seen from far away
        constexpr float kLightRange = 1800.f;   // lights whose edge is farther than this are left out
        constexpr float kMinMeshRadius = 4.f;   // skips cutlery, coins etc.
        constexpr float kSolidOpacity = 0.99f;  // below this the part does not block light
        constexpr float kHolderRadius = 30.f;   // small model with the flame inside = its holder
        constexpr float kLightStep = 0.75f;     // how far the light moves before its map is redrawn
        constexpr float kRoomMargin = 8.f;      // walls sit on the edge of the room
        constexpr float kFlameMergeRange = 25.f;    // candles on the same dish
        constexpr float kKeepDistance = 100.f;  // a flame with a slot only gives it up to one that is much closer
        constexpr float kFadeSeconds = 0.4f;    // change of selected light
        constexpr float kSmoothSeconds = 1.5f;  // flame flicker
        constexpr float kJitterRange = 3.f;     // flicker: up to about 1.7 units measured
        constexpr float kMovedRange = 8.f;      // from here on the light has really moved
        constexpr auto kMeshRefresh = std::chrono::milliseconds(500);
        constexpr auto kLogInterval = std::chrono::seconds(5);
        // The scene scan is split: each frame scans for this long and stops. In Dragonsreach the
        // whole scan can exceed 8 ms, which is a visible hitch in a single frame.
        constexpr auto kScanSlice = std::chrono::microseconds(1000);
        constexpr int kListsPerUpdate = 4;  // mesh lists rebuilt per frame

        std::atomic<std::uint32_t> g_casterLimit{ core::kMaxLights };

        struct CachedMesh
        {
            RE::FormID refId = 0;
            ShadowMesh mesh;
            std::uint64_t hash = 0;
        };

        // Shadow slot of a flame.
        struct Slot
        {
            std::uint32_t index = 0;
            float fade = 0.f;
            XMFLOAT3 position{};  // only changes in steps, so that the map stays valid for several frames
            float range = 0.f;
            std::uint64_t meshVersion = 0;
            std::uint64_t hash = 0;
            std::shared_ptr<const ShadowGeometry> geometry;
        };

        // Counters of the last scan, for the log.
        struct ScanStats
        {
            std::size_t skinned = 0;
            std::size_t cutout = 0;  // with cutouts, included in the map
            std::size_t clear = 0;   // semi-transparent, or a plant
            std::size_t faded = 0;   // opacity below 1
            std::size_t badBuffer = 0;
            float ms = 0.f;    // sum over all frames
            float peak = 0.f;  // worst frame
            std::uint32_t slices = 0;
        };

        // Scene scan in progress. Stores ids, never pointers: between one frame and the next
        // the game may delete the object.
        struct MeshScan
        {
            struct Item
            {
                RE::FormID id = 0;
                bool close = false;
            };
            std::vector<Item> queue;
            std::size_t next = 0;
            std::vector<CachedMesh> meshes;
            std::shared_ptr<std::vector<GlowMesh>> glow = std::make_shared<std::vector<GlowMesh>>();
            ScanStats stats;
        };

        // ── State touched ONLY on the main thread (inside the task) ──
        config::ShadowProjectorConfig g_cfg{};
        config::UserSettings g_user;  // menu settings, read at the start of each Update
        LightCollector g_collector;
        RE::FormID g_cellId = 0;
        // The ones that hold engine textures (this one, g_glow, g_slots and g_frame) are never
        // destroyed: when the game closes, the engine may already be gone.
        auto& g_meshes = *new std::vector<CachedMesh>;
        auto& g_glow = *new std::shared_ptr<const std::vector<GlowMesh>>;
        auto& g_scanJob = *new std::optional<MeshScan>;  // empty = none in progress
        std::uint64_t g_meshVersion = 0;  // changes only when the content changes
        std::uint64_t g_meshHash = 0;
        bool g_cellScanned = false;  // the first scan of a cell runs whole, so that shadows do not take long
        std::uint64_t g_geometryId = 0;
        ScanStats g_scan;
        std::vector<RoomBox> g_roomBoxes;
        std::unordered_map<const void*, std::uint32_t> g_roomBits;  // only compares addresses
        XMFLOAT3 g_ambient{};
        Clock::time_point g_nextMeshRefresh{};
        auto& g_slots = *new std::unordered_map<std::uint64_t, Slot>;  // flames with a shadow slot

        struct SmoothedLight
        {
            XMFLOAT3 position{};
            XMFLOAT3 color{};
            float radius = 0.f;
            bool seen = false;
        };
        std::unordered_map<std::uint64_t, SmoothedLight> g_smooth;
        Clock::time_point g_lastUpdate{};
        std::vector<std::uint64_t> g_loggedCasters;
        Clock::time_point g_nextLog{};

        std::atomic_bool g_updatePending{ false };
        std::atomic_bool g_failed{ false };
        std::atomic<float> g_updatePeakMs{ 0.f };
        std::mutex g_frameLock;
        auto& g_frame = *new ShadowFrame;

        [[nodiscard]] float Dot(const XMFLOAT3& a, const XMFLOAT3& b) noexcept
        {
            return a.x * b.x + a.y * b.y + a.z * b.z;
        }

        [[nodiscard]] XMFLOAT3 Sub(const XMFLOAT3& a, const XMFLOAT3& b) noexcept
        {
            return { a.x - b.x, a.y - b.y, a.z - b.z };
        }

        [[nodiscard]] float Length(const XMFLOAT3& a) noexcept { return std::sqrt(Dot(a, a)); }

        void Publish(const ShadowFrame& a_frame)
        {
            std::scoped_lock lock(g_frameLock);
            g_frame = a_frame;
        }

        [[nodiscard]] bool Contains(const std::string& a_text, std::string_view a_part)
        {
            return a_text.find(a_part) != std::string::npos;
        }

        // What can be used from a model. Glow applies to all of them.
        struct ModelUse
        {
            bool scan = false;
            bool casts = false;    // casts a shadow
            bool cutouts = false;  // same, for the parts with a cutout texture
        };

        // Light sources do not cast (the mesh would cover its own flame), nor does anything
        // that is not solid.
        [[nodiscard]] ModelUse UseOf(RE::TESBoundObject* a_base)
        {
            const auto* model = a_base->As<RE::TESModel>();
            const char* path = model ? model->GetModel() : nullptr;
            if (!path || !*path)
            {
                return {};
            }
            std::string lower(path);
            for (auto& c : lower)
            {
                c = c == '/' ? '\\' : static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            }
            for (const std::string_view skip : { "candle"sv, "lantern"sv, "torch"sv, "sconce"sv, "chandelier"sv, "brazier"sv, "fire"sv,
                     "effects\\"sv, "\\fx"sv, "marker"sv })
            {
                if (Contains(lower, skip))
                {
                    return { .scan = true };
                }
            }
            const bool plant = a_base->Is(RE::FormType::Tree) || a_base->Is(RE::FormType::Flora) || a_base->Is(RE::FormType::Grass) ||
                               Contains(lower, "plants\\"sv) || Contains(lower, "trees\\"sv);
            return { .scan = true, .casts = true, .cutouts = !plant };
        }

        void HashIn(std::uint64_t& a_hash, std::uint64_t a_value) noexcept
        {
            a_hash = (a_hash ^ a_value) * 0x100000001B3ull;
            a_hash ^= a_hash >> 29;
        }

        // Links the texture to the part. false = no texture, or no coordinates for it.
        [[nodiscard]] bool SetTexture(ShadowMesh& a_mesh, const RE::BSGraphics::VertexDesc& a_desc, const RE::BSLightingShaderMaterialBase& a_material,
            RE::NiSourceTexture* a_texture)
        {
            using Vertex = RE::BSGraphics::Vertex;
            a_mesh.texture = RE::NiPointer<RE::NiSourceTexture>(a_texture);
            a_mesh.uvOffset = a_desc.GetAttributeOffset(Vertex::Attribute::VA_TEXCOORD0);
            const auto& offset = a_material.texCoordOffset[0];
            const auto& scale = a_material.texCoordScale[0];
            a_mesh.uv = { offset.x, offset.y, scale.x, scale.y };
            return TextureView(a_mesh) && a_desc.HasFlag(Vertex::Flags::VF_UV) && a_mesh.uvOffset >= 12 && a_mesh.uvOffset + 4 <= a_mesh.stride;
        }

        // Glow map of a lit part (window glass), or null.
        [[nodiscard]] RE::NiSourceTexture* GlowOf(const RE::BSLightingShaderProperty& a_property, const RE::BSLightingShaderMaterialBase* a_material)
        {
            using Flag = RE::BSShaderProperty::EShaderPropertyFlag;
            // kMenuScreen is how Community Shaders marks PBR materials, which have another layout.
            if (!a_material || a_material->GetFeature() != RE::BSShaderMaterial::Feature::kGlowMap || a_property.flags.any(Flag::kMenuScreen) ||
                !a_property.emissiveColor || !(a_property.emissiveMult > 0.f))
            {
                return nullptr;
            }
            return static_cast<const RE::BSLightingShaderMaterialGlowmap*>(a_material)->glowTexture.get();
        }

        void AddMesh(RE::BSGeometry* a_geometry, RE::FormID a_refId, const ModelUse& a_use, MeshScan& a_scan)
        {
            auto* tri = a_geometry->AsTriShape();
            if (!tri || a_geometry->AsDynamicTriShape() || !(a_geometry->worldBound.radius >= kMinMeshRadius))
            {
                return;
            }
            const auto& rd = a_geometry->GetGeometryRuntimeData();
            const auto* property = netimmerse_cast<RE::BSLightingShaderProperty*>(rd.shaderProperty.get());
            if (!rd.rendererData || !property)
            {
                return;  // effect, glow, water...
            }
            using Flag = RE::BSShaderProperty::EShaderPropertyFlag;
            if (property->flags.any(Flag::kDecal, Flag::kDynamicDecal, Flag::kRefraction))
            {
                return;
            }
            const auto* material = static_cast<const RE::BSLightingShaderMaterialBase*>(property->material);
            auto* glow = GlowOf(*property, material);
            if (!a_use.casts && !glow)
            {
                return;
            }
            if (rd.skinInstance)
            {
                ++a_scan.stats.skinned;
                return;
            }
            const auto* alpha = rd.alphaProperty.get();
            const bool cutout = alpha && alpha->GetAlphaTesting();
            if (alpha && alpha->GetAlphaBlending())
            {
                ++a_scan.stats.clear;
                return;
            }
            // Part that the game draws invisible or semi-transparent just through the material
            // opacity. Mods use invisible boxes like this as click areas.
            if (material && !(material->materialAlpha >= kSolidOpacity))
            {
                ++a_scan.stats.faded;
                return;
            }

            auto* vb = REX::W32::AsReal(rd.rendererData->vertexBuffer);
            auto* ib = REX::W32::AsReal(rd.rendererData->indexBuffer);
            const auto& counts = tri->GetTrishapeRuntimeData();
            // The low 4 bits of the descriptor are the vertex size in dwords.
            const auto stride = static_cast<std::uint32_t>(std::bit_cast<std::uint64_t>(rd.rendererData->vertexDesc) & 0xF) * 4;
            if (!vb || !ib || stride < 12 || counts.triangleCount == 0 || counts.vertexCount == 0)
            {
                ++a_scan.stats.badBuffer;
                return;
            }
            D3D11_BUFFER_DESC vd{};
            D3D11_BUFFER_DESC id{};
            vb->GetDesc(&vd);
            ib->GetDesc(&id);
            const std::uint32_t indexCount = counts.triangleCount * 3u;
            if (vd.ByteWidth < counts.vertexCount * stride || id.ByteWidth < indexCount * 2u || !(vd.BindFlags & D3D11_BIND_VERTEX_BUFFER) ||
                !(id.BindFlags & D3D11_BIND_INDEX_BUFFER))
            {
                ++a_scan.stats.badBuffer;
                return;
            }

            CachedMesh out;
            out.refId = a_refId;
            auto& m = out.mesh;
            m.vertices = vb;
            m.indices = ib;
            m.stride = stride;
            m.indexCount = indexCount;
            const auto& w = a_geometry->world;
            const float t[3]{ w.translate.x, w.translate.y, w.translate.z };
            HashIn(out.hash, reinterpret_cast<std::uintptr_t>(vb));
            HashIn(out.hash, reinterpret_cast<std::uintptr_t>(ib));
            for (int r = 0; r < 3; ++r)
            {
                for (int k = 0; k < 3; ++k)
                {
                    m.world[r][k] = w.rotate.entry[r][k] * w.scale;
                    HashIn(out.hash, static_cast<std::uint64_t>(std::llround(m.world[r][k] * 500.f)));
                }
                m.world[r][3] = t[r];
                HashIn(out.hash, static_cast<std::uint64_t>(std::llround(t[r] * 4.f)));
            }
            m.center = { a_geometry->worldBound.center.x, a_geometry->worldBound.center.y, a_geometry->worldBound.center.z };
            m.radius = a_geometry->worldBound.radius;
            const auto& desc = rd.rendererData->vertexDesc;
            if (glow)
            {
                const auto& color = *property->emissiveColor;
                const float mult = property->emissiveMult;
                if (GlowMesh g{ m, { color.red * mult, color.green * mult, color.blue * mult } }; SetTexture(g.mesh, desc, *material, glow))
                {
                    a_scan.glow->push_back(std::move(g));
                }
            }
            if (!a_use.casts)
            {
                return;
            }
            if (cutout)
            {
                // The holes come from the texture; the other alpha tests are rare and do not cut.
                constexpr std::uint16_t kGreater = static_cast<std::uint16_t>(RE::NiAlphaProperty::TestFunction::kGreater);
                constexpr std::uint16_t kGreaterEqual = static_cast<std::uint16_t>(RE::NiAlphaProperty::TestFunction::kGreaterEqual);
                const std::uint16_t test = (alpha->alphaFlags >> 10) & 7;
                if (!a_use.cutouts || property->flags.any(Flag::kTreeAnim) || (test != kGreater && test != kGreaterEqual) || !material ||
                    !SetTexture(m, desc, *material, material->diffuseTexture.get()))
                {
                    ++a_scan.stats.clear;
                    return;
                }
                m.alphaCut = static_cast<float>(alpha->alphaThreshold) / 255.f;
                HashIn(out.hash, reinterpret_cast<std::uintptr_t>(TextureView(m)));
                ++a_scan.stats.cutout;
            }
            a_scan.meshes.push_back(std::move(out));
        }

        void AddObject(RE::NiAVObject* a_object, RE::FormID a_refId, const ModelUse& a_use, MeshScan& a_scan, int a_depth = 0)
        {
            if (!a_object || a_depth > 32 || a_object->GetAppCulled())
            {
                return;
            }
            if (auto* geometry = a_object->AsGeometry())
            {
                AddMesh(geometry, a_refId, a_use, a_scan);
                return;
            }
            auto* node = a_object->AsNode();
            if (!node)
            {
                return;
            }
            auto& children = node->GetChildren();
            if (const auto* sw = a_object->AsSwitchNode())
            {
                // Only the visible child (open/closed door, harvested plant...).
                if (sw->index >= 0 && static_cast<std::uint32_t>(sw->index) < children.size())
                {
                    AddObject(children[static_cast<std::uint16_t>(sw->index)].get(), a_refId, a_use, a_scan, a_depth + 1);
                }
                return;
            }
            for (auto& child : children)
            {
                AddObject(child.get(), a_refId, a_use, a_scan, a_depth + 1);
            }
        }

        // Lists what to scan. The cell lock is held only during this, not for the whole scan.
        void StartScan(RE::TESObjectCELL* a_cell, const RE::NiPoint3& a_eye)
        {
            auto& scan = g_scanJob.emplace();
            a_cell->ForEachReferenceInRange(a_eye, kGlowRange, [&](RE::TESObjectREFR* a_ref) {
                if (a_ref && a_ref->Is(RE::FormType::Reference))
                {
                    // Far from the player only windows matter, and they are static objects.
                    const auto* base = a_ref->GetBaseObject();
                    const bool close = a_ref->GetPosition().GetDistance(a_eye) <= kSearchRange;
                    if (base && !base->Is(RE::FormType::Light) && (close || base->Is(RE::FormType::Static)))
                    {
                        scan.queue.push_back({ a_ref->GetFormID(), close });
                    }
                }
                return RE::BSContainer::ForEachResult::kContinue;
            });
            scan.meshes.reserve(g_meshes.size());
        }

        void ScanObject(const RE::TESObjectCELL* a_cell, const MeshScan::Item& a_item, MeshScan& a_scan)
        {
            // It may have been deleted, disabled or moved to another cell since it was listed.
            auto* ref = RE::TESForm::LookupByID<RE::TESObjectREFR>(a_item.id);
            if (!ref || !ref->Is(RE::FormType::Reference) || ref->IsDisabled() || ref->IsMarkedForDeletion() || ref->GetParentCell() != a_cell)
            {
                return;
            }
            auto* base = ref->GetBaseObject();
            const RE::NiPointer<RE::NiAVObject> node(ref->Get3D());
            if (!base || !node)
            {
                return;
            }
            auto use = UseOf(base);
            use.casts = use.casts && a_item.close;
            if (use.scan)
            {
                AddObject(node.get(), a_item.id, use, a_scan);
            }
        }

        // Swaps the scene in one go, only when the scan is complete.
        void FinishScan()
        {
            auto& scan = *g_scanJob;
            std::uint64_t hash = 0xCBF29CE484222325ull;
            for (const auto& m : scan.meshes)
            {
                HashIn(hash, m.refId);
                HashIn(hash, m.hash);
            }
            g_meshes = std::move(scan.meshes);
            g_glow = std::move(scan.glow);
            g_scan = scan.stats;
            g_scanJob.reset();
            g_cellScanned = true;
            if (hash != g_meshHash)
            {
                g_meshHash = hash;
                ++g_meshVersion;  // if the scene is the same, the lists of the flames are still valid
            }
        }

        void ContinueScan(const RE::TESObjectCELL* a_cell)
        {
            const auto start = Clock::now();
            auto& scan = *g_scanJob;
            auto spent = Clock::duration::zero();
            while (scan.next < scan.queue.size() && (!g_cellScanned || spent < kScanSlice))
            {
                ScanObject(a_cell, scan.queue[scan.next++], scan);
                spent = Clock::now() - start;
            }
            const float ms = std::chrono::duration<float, std::milli>(spent).count();
            scan.stats.ms += ms;
            scan.stats.peak = std::max(scan.stats.peak, ms);
            ++scan.stats.slices;
            if (scan.next >= scan.queue.size())
            {
                FinishScan();
            }
        }

        // No normal in the ambient light yet: constant column of the DALC matrix.
        void RefreshAmbient(RE::TESObjectCELL* a_cell)
        {
            const auto amb = ResolveCellAmbient(a_cell);
            if (amb.valid)
            {
                g_ambient = { std::max(amb.directionalAmbient[0][3], 0.f), std::max(amb.directionalAmbient[1][3], 0.f),
                    std::max(amb.directionalAmbient[2][3], 0.f) };
            }
        }

        // Room volume -> box. The exact meaning of "size" (half or full) and of the
        // rotation (rows or columns) is checked against the engine's own test.
        [[nodiscard]] std::optional<RoomBox> ReadRoomShape(RE::BSMultiBoundShape* a_shape)
        {
            const auto* aabb = netimmerse_cast<RE::BSMultiBoundAABB*>(a_shape);
            if (!aabb)
            {
                return std::nullopt;
            }
            const auto* obb = netimmerse_cast<RE::BSMultiBoundOBB*>(a_shape);
            for (const bool columns : { false, true })
            {
                for (const float unit : { 1.f, 0.5f })
                {
                    RoomBox box;
                    box.center = { aabb->center.x, aabb->center.y, aabb->center.z };
                    box.half = { std::abs(aabb->size.x) * unit, std::abs(aabb->size.y) * unit, std::abs(aabb->size.z) * unit };
                    for (int i = 0; i < 3; ++i)
                    {
                        if (obb)
                        {
                            const auto& e = obb->rotation.entry;
                            box.axis[i] = columns ? XMFLOAT3{ e[0][i], e[1][i], e[2][i] } : XMFLOAT3{ e[i][0], e[i][1], e[i][2] };
                        }
                        else
                        {
                            box.axis[i] = { i == 0 ? 1.f : 0.f, i == 1 ? 1.f : 0.f, i == 2 ? 1.f : 0.f };
                        }
                    }
                    bool agrees = true;
                    for (int corner = 0; agrees && corner < 8; ++corner)
                    {
                        const float sx = (corner & 1 ? 1.f : -1.f) * box.half.x;
                        const float sy = (corner & 2 ? 1.f : -1.f) * box.half.y;
                        const float sz = (corner & 4 ? 1.f : -1.f) * box.half.z;
                        const auto at = [&](float k) {
                            return RE::NiPoint3{ box.center.x + k * (box.axis[0].x * sx + box.axis[1].x * sy + box.axis[2].x * sz),
                                box.center.y + k * (box.axis[0].y * sx + box.axis[1].y * sy + box.axis[2].y * sz),
                                box.center.z + k * (box.axis[0].z * sx + box.axis[1].z * sy + box.axis[2].z * sz) };
                        };
                        agrees = a_shape->GetWithinPoint(at(0.95f)) && !a_shape->GetWithinPoint(at(1.05f));
                    }
                    if (agrees)
                    {
                        return box;
                    }
                }
            }
            return std::nullopt;
        }

        // Rooms of the cell (BSPortalGraph). If anything is unexpected, goes on without
        // rooms, and then only the walls hold the light back.
        void RefreshRooms()
        {
            g_roomBoxes.clear();
            g_roomBits.clear();
            auto* ssn = RE::BSShaderManager::State::GetSingleton().shadowSceneNode[0];
            auto* graph = ssn ? ssn->GetRuntimeData().portalGraph : nullptr;
            if (!graph)
            {
                return;
            }
            bool ok = graph->rooms.size() <= 32;
            for (const auto& room : graph->rooms)
            {
                if (!ok || !room)
                {
                    continue;
                }
                const auto bit = static_cast<std::uint32_t>(g_roomBits.size());
                g_roomBits.emplace(room.get(), bit);
                const auto& bound = room->GetRuntimeData().multiBound;
                auto box = bound && bound->data ? ReadRoomShape(bound->data.get()) : std::nullopt;
                if (!box || g_roomBoxes.size() >= kMaxRoomBoxes)
                {
                    ok = false;
                    continue;
                }
                box->room = bit;
                box->half = { box->half.x + kRoomMargin, box->half.y + kRoomMargin, box->half.z + kRoomMargin };
                g_roomBoxes.push_back(*box);
            }
            static std::pair<std::size_t, bool> logged{ static_cast<std::size_t>(-1), false };
            const std::pair<std::size_t, bool> state{ graph->rooms.size(), ok };
            if (state != logged)
            {
                logged = state;
                logger::info("Sombra: a celula tem {} salas; {}.", graph->rooms.size(),
                    ok ? "volumes lidos" : "volumes NAO reconhecidos, segue sem salas");
            }
            if (!ok)
            {
                g_roomBoxes.clear();
                g_roomBits.clear();
            }
        }

        // Rooms where the game applies the light (same rule as the CS 2.0.8 shader).
        [[nodiscard]] std::uint32_t RoomMask(const LightSnapshot& a_light)
        {
            if (g_roomBits.empty() || !a_light.light || !a_light.portalStrict)
            {
                return kAllRooms;
            }
            std::uint32_t mask = 0;
            for (const auto* room : a_light.light->rooms)
            {
                if (const auto it = g_roomBits.find(room); it != g_roomBits.end())
                {
                    mask |= 1u << it->second;
                }
            }
            return mask;
        }

        // Reference that owns the light (the candle itself): casts no shadow from its own flame.
        [[nodiscard]] RE::FormID LightOwner(const LightSnapshot& a_light)
        {
            const RE::NiAVObject* node = a_light.light && a_light.light->light ? a_light.light->light.get() : nullptr;
            for (int depth = 0; node && depth < 32; ++depth, node = node->parent)
            {
                if (const auto* ref = node->GetUserData())
                {
                    return ref->GetFormID();
                }
            }
            return 0;
        }

        [[nodiscard]] XMFLOAT3 Lerp(const XMFLOAT3& a, const XMFLOAT3& b, float t) noexcept
        {
            return { a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t };
        }

        // Average of the position and the radius over time. The engine shakes the flame every
        // frame, and a long shadow amplifies that flicker. The radius varies by up to 5%, which at
        // the edge of its reach changed the shadow by up to 3x. The color follows the current
        // frame: the shadow removes from the scene the light that is there now. The average
        // brightness is only a weight for merging candles (MergeFlames). A light that really moves
        // (a torch in hand) leaves the flicker range and is followed with almost no delay.
        void SmoothFlames(std::vector<LightSnapshot>& a_flames, std::vector<LightSnapshot>& a_gameLights, float a_dt)
        {
            for (auto& [id, s] : g_smooth)
            {
                s.seen = false;
            }
            const auto smooth = [a_dt](LightSnapshot& l) {
                const auto [it, added] = g_smooth.try_emplace(l.stableId);
                auto& s = it->second;
                s.seen = true;
                if (added)
                {
                    s.position = l.position;
                    s.color = l.color;
                    s.radius = l.radius;
                }
                else
                {
                    const float slow = 1.f - std::exp(-a_dt / kSmoothSeconds);
                    const float fast = 1.f - std::exp(-a_dt / 0.05f);
                    const float moved = std::clamp(
                        (Length(Sub(l.position, s.position)) - kJitterRange) / (kMovedRange - kJitterRange), 0.f, 1.f);
                    s.position = Lerp(s.position, l.position, slow + (fast - slow) * moved);
                    s.color = Lerp(s.color, l.color, slow);
                    s.radius += (l.radius - s.radius) * slow;
                }
                l.position = s.position;
                l.radius = s.radius;
                // ReLight: the math uses the game's exact curve (SizeBias), and with the average radius
                // it would miss the flicker: the shadow would flicker more than the candle itself.
                if (!l.leftover || !l.inverseSquare)
                {
                    l.curveRadius = s.radius;
                }
            };
            std::ranges::for_each(a_flames, smooth);
            std::ranges::for_each(a_gameLights, smooth);
            std::erase_if(g_smooth, [](const auto& e) { return !e.second.seen; });
        }

        // A flame that casts a shadow: one light, or several almost touching.
        struct Flame
        {
            LightSnapshot light;
            std::vector<RE::FormID> owners;
            float weight = 0.f;  // average brightness, without the flicker
        };

        [[nodiscard]] float Luminance(const XMFLOAT3& a_c) noexcept
        {
            return 0.2126f * a_c.x + 0.7152f * a_c.y + 0.0722f * a_c.z;
        }

        // Merges flames closer than kFlameMergeRange: adds the colors and uses the average
        // position weighted by brightness. Candles that are apart stay apart, each with its own
        // shadow. Ordered by id, so that the group does not change with the flicker.
        [[nodiscard]] std::vector<Flame> MergeFlames(std::vector<LightSnapshot> a_lights)
        {
            std::ranges::sort(a_lights, {}, &LightSnapshot::stableId);
            std::vector<Flame> out;
            for (const auto& l : a_lights)
            {
                const auto smooth = g_smooth.find(l.stableId);
                const float wb = Luminance(smooth != g_smooth.end() ? smooth->second.color : l.color);
                const auto it = std::ranges::find_if(out, [&](const Flame& f) {
                    return Length(Sub(f.light.position, l.position)) < kFlameMergeRange;
                });
                if (it == out.end())
                {
                    out.push_back({ l, { LightOwner(l) }, wb });
                    continue;
                }
                auto& m = it->light;
                it->weight += wb;
                const float t = wb / std::max(it->weight, 1e-6f);
                m.position = { m.position.x + (l.position.x - m.position.x) * t, m.position.y + (l.position.y - m.position.y) * t,
                    m.position.z + (l.position.z - m.position.z) * t };
                m.color = { m.color.x + l.color.x, m.color.y + l.color.y, m.color.z + l.color.z };
                m.radius = std::max(m.radius, l.radius);
                m.curveRadius = std::max(m.curveRadius, l.curveRadius);
                it->owners.push_back(LightOwner(l));
            }
            return out;
        }

        // Models within reach of the flame, except its holder. A new list is only created if the
        // content changed: same list = the stored shadow map is still valid.
        void UpdateGeometry(Slot& a_slot, const Flame& a_flame)
        {
            std::vector<const CachedMesh*> found;
            std::uint64_t hash = 0xCBF29CE484222325ull;
            for (const auto& m : g_meshes)
            {
                const float dist = Length(Sub(m.mesh.center, a_slot.position));
                if (dist - m.mesh.radius >= a_slot.range || (m.mesh.radius < kHolderRadius && dist < m.mesh.radius) ||
                    std::ranges::find(a_flame.owners, m.refId) != a_flame.owners.end())
                {
                    continue;
                }
                found.push_back(&m);
                HashIn(hash, m.hash);
            }
            a_slot.meshVersion = g_meshVersion;
            if (a_slot.geometry && a_slot.hash == hash)
            {
                return;
            }
            auto geometry = std::make_shared<ShadowGeometry>();
            geometry->id = ++g_geometryId;
            geometry->meshes.reserve(found.size());
            for (const auto* m : found)
            {
                geometry->meshes.push_back(m->mesh);
            }
            // Solid parts first: the map switches shaders once per face.
            std::ranges::stable_partition(geometry->meshes, [](const ShadowMesh& m) { return !m.texture; });
            a_slot.hash = hash;
            a_slot.geometry = std::move(geometry);
        }

        // Position and range of the map in steps: what is left of the flicker does not force
        // the map to be redrawn. a_lists: how many lists still fit in this frame.
        void UpdateSlot(Slot& a_slot, const Flame& a_flame, int& a_lists)
        {
            const auto& l = a_flame.light;
            const bool moved = !a_slot.geometry || Length(Sub(l.position, a_slot.position)) > kLightStep;
            const float reach = std::max(l.radius, l.curveRadius);
            const bool resized = a_slot.range < reach || a_slot.range > reach * 1.3f;
            if (moved)
            {
                a_slot.position = l.position;
            }
            if (resized)
            {
                a_slot.range = reach * 1.12f;
            }
            const bool outdated = !moved && !resized && a_slot.meshVersion != g_meshVersion && a_lists > 0;
            if (moved || resized || outdated)
            {
                a_lists -= outdated;  // a moving light does not use up the others' turn
                UpdateGeometry(a_slot, a_flame);
            }
        }

        struct Ranked
        {
            const LightSnapshot* light;
            const Flame* flame;  // nullptr: light that casts nothing
            float gap;           // from the player to the edge of the light; smaller = more important
        };

        [[nodiscard]] Ranked Rank(const LightSnapshot& a_light, const Flame* a_flame, const XMFLOAT3& a_eye, bool a_kept)
        {
            return { &a_light, a_flame, Length(Sub(a_light.position, a_eye)) - a_light.radius - (a_kept ? kKeepDistance : 0.f) };
        }

        // Decides who gets the shadow slots. a_ranked: all flames, from most to least relevant.
        // A flame that loses its slot fades out, and only then the slot goes to the next one,
        // which also fades in.
        void UpdateSlots(const std::vector<Ranked>& a_ranked, std::size_t a_max, float a_dt)
        {
            const float step = a_dt / kFadeSeconds;
            std::unordered_map<std::uint64_t, Slot> next;
            std::uint32_t used = 0;
            static_assert(core::kMaxLights <= 32);
            for (std::size_t i = 0; i < a_ranked.size(); ++i)
            {
                const auto id = a_ranked[i].light->stableId;
                if (const auto it = g_slots.find(id); it != g_slots.end())
                {
                    it->second.fade = std::min(1.f, it->second.fade + (i < a_max ? step : -step));
                    if (it->second.fade > 0.f)
                    {
                        used |= 1u << it->second.index;
                        next.emplace(id, std::move(it->second));
                    }
                }
            }
            for (std::size_t i = 0; i < std::min(a_max, a_ranked.size()) && next.size() < a_max; ++i)
            {
                const auto id = a_ranked[i].light->stableId;
                if (next.contains(id) || std::popcount(used) >= static_cast<int>(core::kMaxLights))
                {
                    continue;
                }
                Slot slot;
                slot.index = static_cast<std::uint32_t>(std::countr_one(used));
                slot.fade = std::min(1.f, step);
                used |= 1u << slot.index;
                next.emplace(id, std::move(slot));
            }
            g_slots = std::move(next);
        }

        // Menu strength (0..2; 1 = calibrated) -> shader data. Up to 1 the shadow only gets more
        // transparent. Above it, ambient and other lights weigh less in the math: 16x at 2.
        struct Intensity
        {
            float alpha = 1.f;
            float ambientWeight = 0.3f;
        };

        [[nodiscard]] Intensity IntensityOf(float a_strength)
        {
            return { g_cfg.shadow.strength * std::min(a_strength, 1.f),
                g_cfg.shadow.ambientWeight * std::pow(16.f, -std::max(a_strength - 1.f, 0.f)) };
        }

        void LogCasters(const std::vector<Ranked>& a_casters, const std::vector<Ranked>& a_fills, std::size_t a_flames)
        {
            std::vector<std::uint64_t> ids;
            for (const auto& c : a_casters)
            {
                ids.push_back(c.light->stableId);
            }
            std::ranges::sort(ids);
            const auto now = Clock::now();
            if (ids == g_loggedCasters || now < g_nextLog)
            {
                return;
            }
            g_loggedCasters = std::move(ids);
            g_nextLog = now + kLogInterval;

            logger::info("Sombra: {} de {} chamas projetam, {} outras luzes, {} salas | ambiente=({:.3f}, {:.3f}, {:.3f}) peso={:.2f}",
                a_casters.size(), a_flames, a_fills.size(), g_roomBits.size(), g_ambient.x, g_ambient.y, g_ambient.z,
                IntensityOf(g_user.Strength()).ambientWeight);
            logger::info("  modelos: {} pecas em {:.2f} ms (em {} quadros, pior {:.2f} ms; {} com recorte), {} com brilho | de fora: {} animadas, {} transparentes ou plantas, {} invisiveis, {} com buffer inesperado",
                g_meshes.size(), g_scan.ms, g_scan.slices, g_scan.peak, g_scan.cutout, g_glow ? g_glow->size() : 0, g_scan.skinned, g_scan.clear, g_scan.faded, g_scan.badBuffer);
            for (const auto& c : a_casters)
            {
                const auto& l = *c.light;
                const auto& slot = g_slots.at(l.stableId);
                logger::info("  chama #{} (junta {}) pos=({:.1f}, {:.1f}, {:.1f}) raio={:.1f} vaga={} pecas={} salas={:08X}", l.stableId,
                    c.flame->owners.size(), l.position.x, l.position.y, l.position.z, l.radius, slot.index,
                    slot.geometry ? slot.geometry->meshes.size() : 0, RoomMask(l));
            }
            for (const auto& f : a_fills)
            {
                const auto& l = *f.light;
                if (l.gameShadow)
                {
                    logger::info("  fogo com sombra do jogo pos=({:.1f}, {:.1f}, {:.1f}) raio={:.1f} cor=({:.3f}, {:.3f}, {:.3f}) salas={:08X}",
                        l.position.x, l.position.y, l.position.z, l.radius, l.color.x, l.color.y, l.color.z, RoomMask(l));
                }
            }
        }

        // Source size term of the InverseSquare curve: S * size^2 / 2, with S = 0.8 * 70^2
        // (Community Shaders 2.0.8). 0 = the game's curve. The Bold style uses the game's curve on
        // purpose, except with ReLight: its braziers have a radius of up to 860 and a weak light far
        // away, and the shadow was removing even the light from the windows.
        [[nodiscard]] float SizeBias(const LightSnapshot& a_light)
        {
            const bool exact = g_user.style == config::ShadowStyle::kNatural || a_light.leftover;
            return exact && a_light.inverseSquare ? std::max(1960.f * a_light.size * a_light.size, 1.f) : 0.f;
        }

        // Shadow reinforcement for the large fires of ReLight. With the exact curve (SizeBias) their
        // shadow is the real one, and far from the fire it could hardly be seen.
        // The exponent in the shader is 1 + gain: 1.5 with the menu strength at 100%, 3 at 200%.
        // Candles are left out: the reinforcement would bring back the flicker under tables.
        [[nodiscard]] float ShadowGain(const LightSnapshot& a_light)
        {
            if (!a_light.leftover || !a_light.inverseSquare)
            {
                return 0.f;
            }
            const float large = std::clamp((a_light.radius - 250.f) / 150.f, 0.f, 1.f);
            return large * (1.5f * std::max(g_user.Strength(), 1.f) - 1.f);
        }

        void ClearCell()
        {
            g_collector.Reset();
            g_meshes.clear();
            g_glow.reset();
            g_slots.clear();
            g_smooth.clear();
            g_loggedCasters.clear();
            g_roomBoxes.clear();
            g_roomBits.clear();
            g_ambient = {};
            g_nextMeshRefresh = {};
            g_scanJob.reset();
            g_meshHash = 0;
            g_cellScanned = false;
        }

        void Update()
        {
            g_user = config::GetUserSettings();
            const auto* player = RE::PlayerCharacter::GetSingleton();
            auto* cell = player ? player->GetParentCell() : nullptr;
            if (!cell || (g_cfg.general.interiorsOnly && !cell->IsInteriorCell()))
            {
                if (g_cellId != 0)
                {
                    g_cellId = 0;
                    ClearCell();
                }
                Publish({});
                return;
            }

            const auto now = Clock::now();
            const float dt = std::clamp(std::chrono::duration<float>(now - g_lastUpdate).count(), 0.f, 0.1f);
            g_lastUpdate = now;
            const RE::NiPoint3 pos = player->GetPosition();
            if (cell->GetFormID() != g_cellId)
            {
                g_cellId = cell->GetFormID();
                ClearCell();
            }
            // Start a new scan only after every flame has used the previous one.
            const bool behind = std::ranges::any_of(g_slots, [](const auto& s) { return s.second.meshVersion != g_meshVersion; });
            if (!g_scanJob && !behind && now >= g_nextMeshRefresh)
            {
                g_nextMeshRefresh = now + kMeshRefresh;
                StartScan(cell, pos);
                RefreshAmbient(cell);
                RefreshRooms();
            }
            if (g_scanJob)
            {
                ContinueScan(cell);
            }

            std::vector<LightSnapshot> top;
            std::vector<LightSnapshot> lit;
            std::vector<LightSnapshot> gameLights;
            g_collector.Collect(top, 0, &lit, &gameLights);

            const XMFLOAT3 eye{ pos.x, pos.y, pos.z };
            std::vector<Ranked> casters;
            std::vector<Ranked> fills;
            std::vector<LightSnapshot> flameLights;
            for (const auto& l : lit)
            {
                if (!(Length(Sub(l.position, eye)) - l.radius <= kLightRange))  // written this way, an invalid (NaN) position is dropped too
                {
                    continue;
                }
                if (IsFlameLight(l))
                {
                    flameLights.push_back(l);
                }
                else
                {
                    fills.push_back(Rank(l, nullptr, eye, false));
                }
            }
            SmoothFlames(flameLights, gameLights, dt);
            for (const auto& l : gameLights)
            {
                fills.push_back(Rank(l, nullptr, eye, false));
            }
            const auto flames = MergeFlames(std::move(flameLights));
            for (const auto& f : flames)
            {
                casters.push_back(Rank(f.light, &f, eye, g_slots.contains(f.light.stableId)));
            }
            std::ranges::sort(casters, {}, &Ranked::gap);
            const std::size_t maxCasters = std::min<std::size_t>({ g_user.maxLights, core::kMaxLights, g_casterLimit.load() });
            UpdateSlots(casters, maxCasters, dt);
            const auto noSlot = std::ranges::stable_partition(casters, [](const Ranked& r) { return g_slots.contains(r.light->stableId); });
            fills.insert(fills.end(), noSlot.begin(), noSlot.end());  // flame without a slot: only gives light
            casters.erase(noSlot.begin(), noSlot.end());
            std::ranges::sort(fills, {}, &Ranked::gap);
            if (fills.size() > kMaxFillLights)
            {
                fills.resize(kMaxFillLights);
            }

            ShadowFrame f;
            f.valid = true;
            f.glow = g_glow;
            f.ambient = g_ambient;
            const auto intensity = IntensityOf(g_user.Strength());
            f.strength = intensity.alpha;
            f.alphaMax = g_cfg.shadow.alphaMax;
            f.softness = g_user.softness;
            f.ambientWeight = intensity.ambientWeight;
            f.epsilon = g_cfg.shadow.epsilon;
            f.budgetMs = !g_user.protection ? 0.f : g_cfg.performance.budgetMsGpu > 0.f ? g_cfg.performance.budgetMsGpu : config::kDefaultBudgetMs;

            int lists = kListsPerUpdate;
            for (const auto& c : casters)
            {
                if (f.casterCount >= f.casters.size())
                {
                    break;
                }
                const auto& l = *c.light;
                auto& slot = g_slots.at(l.stableId);
                UpdateSlot(slot, *c.flame, lists);

                auto& out = f.casters[f.casterCount++];
                out.id = l.stableId;
                out.slot = slot.index;
                out.position = slot.position;
                out.radius = l.curveRadius;
                out.mapRange = slot.range;
                out.color = l.color;
                out.sizeBias = SizeBias(l);
                out.roomMask = RoomMask(l);
                out.fade = slot.fade;
                out.gain = ShadowGain(l);
                out.geometry = slot.geometry;
            }
            for (const auto& r : fills)
            {
                const auto& l = *r.light;
                f.fills[f.fillCount++] = { l.position, l.curveRadius, l.color, RoomMask(l), l.gameShadow && IsFlameLight(l), SizeBias(l) };
            }
            for (const auto& box : g_roomBoxes)
            {
                f.rooms[f.roomBoxCount++] = box;
            }
            Publish(f);
            LogCasters(casters, fills, flames.size());
        }
    }  // namespace

    ID3D11ShaderResourceView* TextureView(const ShadowMesh& mesh) noexcept
    {
        const auto* texture = mesh.texture.get();
        return texture && texture->rendererTexture ? REX::W32::AsReal(texture->rendererTexture->resourceView) : nullptr;
    }

    bool IsFlameLight(const LightSnapshot& light) noexcept
    {
        const float peak = std::max({ light.color.x, light.color.y, light.color.z });
        return peak > 0.f && light.color.x >= light.color.y &&
               light.color.z < (light.linearColor ? kFlameBlueRatio : kFlameBlueRatioGamma) * peak;
    }

    void SetCasterLimit(std::uint32_t limit)
    {
        g_casterLimit = limit;
    }

    void ConfigureShadowScene(const config::ShadowProjectorConfig& cfg)
    {
        g_cfg = cfg;
    }

    void RequestShadowUpdate()
    {
        const auto* tasks = SKSE::GetTaskInterface();
        if (!tasks || g_failed || g_updatePending.exchange(true))
        {
            return;
        }
        tasks->AddTask([] {
            const auto start = Clock::now();
            // An exception escaping from here would crash the game.
            try
            {
                Update();
            }
            catch (const std::exception& e)
            {
                logger::critical("Sombra: falha ao ler a cena ({}); sombras desligadas ate' reiniciar o jogo.", e.what());
                g_failed = true;
                Publish({});
            }
            g_updatePeakMs = std::max(g_updatePeakMs.load(), std::chrono::duration<float, std::milli>(Clock::now() - start).count());
            g_updatePending = false;
        });
    }

    float TakeUpdatePeakMs()
    {
        return g_updatePeakMs.exchange(0.f);
    }

    ShadowFrame CopyShadowFrame()
    {
        std::scoped_lock lock(g_frameLock);
        return g_frame;
    }
}  // namespace sp::engine
