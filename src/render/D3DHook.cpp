#include "PCH.h"
#include "render/D3DHook.h"

#include "config/Config.h"
#include "engine/ShadowScene.h"
#include "render/D3DStateGuard.h"
#include "render/OverlayPass.h"

#include "REX/W32/Bridge.h"  // REX::W32::AsReal (left out of RE/Skyrim.h on purpose)

#include <array>
#include <chrono>
#include <cmath>
#include <DirectXPackedVector.h>
#include <cstring>
#include <optional>
#include <wrl/client.h>

// See render/D3DHook.h for the insertion point. The shadow itself is in OverlayPass;
// the hook and the camera are here.

namespace sp::render
{
    namespace
    {
        using Microsoft::WRL::ComPtr;
        using namespace DirectX;

        constexpr std::uint32_t kKeyToggle = 0x48;    // DIK_NUMPAD8
        // ── Matrix and depth convention (detected on the CPU, see DetectConvention) ──
        enum class Convention
        {
            kUnknown,
            kRowVector,     // clip = v * M (DirectXMath)
            kColumnVector,  // clip = M * v
        };
        Convention g_convention = Convention::kUnknown;
        bool g_reversedZ = false;
        int g_detectFailures = 0;

        // ── Origin of the viewProjMat space (detected in game, see DetectOrigin) ──
        // world = reconstructed + origin.
        enum class Origin
        {
            kUnknown,
            kPosAdjust,  // matrix relative to posAdjust
            kAbsolute,   // matrix already in world coordinates (origin 0)
            kMeasured,   // neither matched: origin = game camera - eye of the matrix
        };
        Origin g_origin = Origin::kUnknown;
        Origin g_originCandidate = Origin::kUnknown;
        int g_originStreak = 0;

        bool g_firstMainLogged = false;
        bool g_firstDrawLogged = false;

        // ── Diagnostics: how far each hook call got ─────────────────────────────────
        // (only touched on the render thread)
        enum class Stage : std::size_t
        {
            kNotMainWorld,   // cubemap reflection etc.
            kNoCamera,       // RendererShadowState/PlayerCamera/cameraRoot is null
            kNoPlayer3D,     // player without a loaded model
            kMainMenu,
            kLoadingMenu,
            kNoConvention,   // viewProjMat does not look like a perspective matrix
            kSingular,       // viewProjMat has no inverse
            kNoOrigin,       // still deciding the origin (30 frames)
            kNoScene,        // exterior, or scene data not ready yet
            kNoFlame,        // no lit candle or fire nearby
            kOverlayOff,     // menu or NUMPAD8
            kNoResources,    // no depthSRV/RTV, or a shader failed
            kDrawn,
            kTotal,
        };
        constexpr std::array<std::string_view, static_cast<std::size_t>(Stage::kTotal)> kStageNames{
            "fora do mundo principal", "sem camera", "jogador sem 3D", "menu principal", "tela de loading",
            "matriz nao reconhecida", "matriz sem inversa", "decidindo origem", "exterior/sem dados", "sem chama por perto", "overlay desligado",
            "sem depthSRV/RTV/shader", "DESENHOU"
        };
        std::array<std::uint64_t, static_cast<std::size_t>(Stage::kTotal)> g_stageCounts{};
        std::uint64_t g_dsvMain = 0;   // calls with the kMAIN DSV bound
        std::uint64_t g_dsvNone = 0;   // no DSV bound (CS 2.0.8 unbinds it in EndDeferred)
        std::uint64_t g_dsvOther = 0;  // with another DSV
        std::uint32_t g_lastStageMask = 0;
        std::chrono::steady_clock::time_point g_nextReport{};

        // Every 10 s, sums up the calls; only writes if the list of stages reached
        // changed, to avoid filling the log.
        void CountStage(Stage a_stage)
        {
            ++g_stageCounts[static_cast<std::size_t>(a_stage)];

            const auto now = std::chrono::steady_clock::now();
            if (g_nextReport == std::chrono::steady_clock::time_point{})
            {
                g_nextReport = now + std::chrono::seconds(10);
            }
            if (now < g_nextReport)
            {
                return;
            }
            g_nextReport = now + std::chrono::seconds(10);

            std::uint32_t mask = 0;
            std::string text;
            for (std::size_t i = 0; i < g_stageCounts.size(); ++i)
            {
                if (g_stageCounts[i] > 0)
                {
                    mask |= 1u << i;
                    text += fmt::format(" | {}={}", kStageNames[i], g_stageCounts[i]);
                }
            }
            if (mask != g_lastStageMask)
            {
                g_lastStageMask = mask;
                logger::info("E4: ultimos 10s: DSV kMAIN={} nenhum={} outro={}{}", g_dsvMain, g_dsvNone, g_dsvOther, text);
            }
            g_stageCounts.fill(0);
            g_dsvMain = g_dsvNone = g_dsvOther = 0;
        }

        // Name of the module that contains an address (to know who already hooked the call site).
        [[nodiscard]] std::string ModuleOf(std::uintptr_t a_addr)
        {
            HMODULE mod = nullptr;
            if (!::GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                    reinterpret_cast<LPCWSTR>(a_addr), &mod) ||
                !mod)
            {
                return "(fora de modulo: trampoline?)";
            }
            wchar_t path[MAX_PATH]{};
            const auto len = ::GetModuleFileNameW(mod, path, MAX_PATH);
            std::string out;
            for (DWORD i = 0; i < len; ++i)
            {
                out.push_back(path[i] < 128 ? static_cast<char>(path[i]) : '?');
            }
            const auto slash = out.find_last_of("\\/");
            return slash == std::string::npos ? out : out.substr(slash + 1);
        }

        // Follows E8 rel32 and, if it lands on an SKSE trampoline (FF 25 00000000 + abs64),
        // follows the absolute jump. Returns the final target.
        [[nodiscard]] std::uintptr_t ResolveCallTarget(std::uintptr_t a_callSite)
        {
            const auto* p = reinterpret_cast<const std::uint8_t*>(a_callSite);
            if (p[0] != 0xE8)
            {
                return 0;
            }
            std::int32_t rel = 0;
            std::memcpy(&rel, p + 1, sizeof(rel));
            std::uintptr_t dest = a_callSite + 5 + static_cast<std::intptr_t>(rel);
            const auto* q = reinterpret_cast<const std::uint8_t*>(dest);
            if (q[0] == 0xFF && q[1] == 0x25 && q[2] == 0 && q[3] == 0 && q[4] == 0 && q[5] == 0)
            {
                std::memcpy(&dest, q + 6, sizeof(dest));
            }
            return dest;
        }

        // Does this call belong to the main world (and not to a cubemap reflection)?
        // If a DSV is bound, it decides. Without one: EndDeferred() of CS (2.0.8) calls
        // OMSetRenderTargets(0, nullptr, nullptr) right before us, only for the main world;
        // then the index kept by the engine in RendererShadowState decides, which CS does not
        // change and the engine binds again right after.
        [[nodiscard]] bool IsMainWorldCall(ID3D11DeviceContext* a_ctx, RE::BSGraphics::Renderer* a_renderer)
        {
            ComPtr<ID3D11DepthStencilView> bound;
            a_ctx->OMGetRenderTargets(0, nullptr, bound.GetAddressOf());
            if (!bound)
            {
                ++g_dsvNone;
                auto* shadowState = RE::BSGraphics::RendererShadowState::GetSingleton();
                return shadowState && shadowState->GetRuntimeData().depthStencil ==
                                          static_cast<std::uint32_t>(RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN);
            }
            auto& main = a_renderer->GetDepthStencilData().depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN];
            for (int slot = 0; slot < 8; ++slot)
            {
                if (REX::W32::AsReal(main.views[slot]) == bound.Get() ||
                    REX::W32::AsReal(main.readOnlyViews[slot]) == bound.Get())
                {
                    ++g_dsvMain;
                    return true;
                }
            }
            ++g_dsvOther;
            return false;
        }

        // Camera data of the frame. world = reconstructed + posAdjust, where "posAdjust"
        // here is the origin chosen by DetectOrigin.
        struct CameraFrame
        {
            XMFLOAT4X4 invViewProjRow{};  // inverse, already in the "row" convention (v * M)
            XMFLOAT3 posAdjust{};
            XMFLOAT3 cameraRel{};  // camera eye, taken from the matrix itself, relative to the origin
        };

        // Finds out whether the engine's matrix is used as v*M or M*v from its structure
        // alone, without depending on the camera position.
        // In a perspective viewProj, clip.w = dot(forward, p) + c: the coefficients of w form
        // a unit vector, and those of z are parallel to it.
        [[nodiscard]] bool IsPerspectiveRow(FXMMATRIX a_m)
        {
            const XMMATRIX t = XMMatrixTranspose(a_m);  // r[2] = coefficients of clip.z, r[3] = coefficients of clip.w
            const float wLen = XMVectorGetX(XMVector3Length(t.r[3]));
            if (std::fabs(wLen - 1.f) > 0.01f)
            {
                return false;
            }
            const float k = XMVectorGetX(XMVector3Dot(t.r[2], t.r[3]));
            const XMVECTOR residual = XMVectorSubtract(t.r[2], XMVectorScale(t.r[3], k));
            return XMVectorGetX(XMVector3Length(residual)) < 0.01f;
        }

        // Camera eye in the space of the matrix (row convention): at the eye,
        // clip = (0, 0, B, 0); therefore eye ~ (0, 0, 1, 0) * inverse.
        [[nodiscard]] XMFLOAT3 EyeFromInverse(FXMMATRIX a_inv)
        {
            const XMVECTOR h = a_inv.r[2];
            XMFLOAT3 eye{};
            XMStoreFloat3(&eye, XMVectorScale(h, 1.f / XMVectorGetW(h)));
            return eye;
        }

        // Depth z/w at a_dist units in front of the eye (a_m in the row convention).
        [[nodiscard]] float DepthAt(FXMMATRIX a_m, const XMFLOAT3& a_eye, float a_dist)
        {
            const XMVECTOR forward = XMMatrixTranspose(a_m).r[3];
            const XMVECTOR p = XMVectorAdd(XMLoadFloat3(&a_eye), XMVectorScale(forward, a_dist));
            const XMVECTOR c = XMVector4Transform(XMVectorSetW(p, 1.f), a_m);
            return XMVectorGetZ(c) / XMVectorGetW(c);
        }

        void DetectConvention(FXMMATRIX a_m)
        {
            if (IsPerspectiveRow(a_m))
            {
                g_convention = Convention::kRowVector;
            }
            else if (IsPerspectiveRow(XMMatrixTranspose(a_m)))
            {
                g_convention = Convention::kColumnVector;
            }
            else
            {
                if (++g_detectFailures == 600)
                {
                    XMFLOAT4X4 f{};
                    XMStoreFloat4x4(&f, a_m);
                    logger::warn("E4: viewProjMat nao parece perspectiva em 600 frames; overlay fica desligado. Matriz:");
                    for (const auto& r : f.m)
                    {
                        logger::warn("E4:   [{:.4f} {:.4f} {:.4f} {:.4f}]", r[0], r[1], r[2], r[3]);
                    }
                }
                return;
            }

            const bool column = g_convention == Convention::kColumnVector;
            const XMMATRIX row = column ? XMMatrixTranspose(a_m) : a_m;
            const XMFLOAT3 eye = EyeFromInverse(XMMatrixInverse(nullptr, row));
            const float zn = DepthAt(row, eye, 500.f);
            const float zf = DepthAt(row, eye, 5000.f);
            g_reversedZ = zf < zn;
            logger::info("E4: matriz viewProj usada como {}; depth {} (z/w a 500u = {:.6f}, a 5000u = {:.6f}).",
                column ? "COLUNA (M*v)" : "LINHA (v*M)",
                g_reversedZ ? "INVERTIDO (reversed-Z: perto=1, longe=0)" : "PADRAO (perto=0, longe=1)", zn, zf);
        }

        [[nodiscard]] float PointDist(const RE::NiPoint3& a, const RE::NiPoint3& b)
        {
            const float dx = a.x - b.x, dy = a.y - b.y, dz = a.z - b.z;
            return std::sqrt(dx * dx + dy * dy + dz * dz);
        }

        // The main menu and the loading screen have their own camera and cannot be used as a
        // reference. Returns the reason, or nullopt if the player is in game.
        [[nodiscard]] std::optional<Stage> NotInGameplay()
        {
            const auto* player = RE::PlayerCharacter::GetSingleton();
            if (!player || !player->Is3DLoaded())
            {
                return Stage::kNoPlayer3D;
            }
            if (auto* ui = RE::UI::GetSingleton())
            {
                if (ui->IsMenuOpen(RE::MainMenu::MENU_NAME))
                {
                    return Stage::kMainMenu;
                }
                if (ui->IsMenuOpen(RE::LoadingMenu::MENU_NAME))
                {
                    return Stage::kLoadingMenu;
                }
            }
            return std::nullopt;
        }

        // Chooses the origin by comparing the eye of the matrix with the game camera.
        // Only decides after 30 consecutive frames with the same result.
        void DetectOrigin(const RE::NiPoint3& a_eye, const RE::NiPoint3& a_posAdjust, const RE::NiPoint3& a_gameCam)
        {
            constexpr float kTolerance = 5.f;  // room for the camera to move between update and render
            constexpr int kFramesToDecide = 30;

            const float errAdjusted = PointDist(a_eye + a_posAdjust, a_gameCam);
            const float errAbsolute = PointDist(a_eye, a_gameCam);
            Origin candidate = Origin::kMeasured;
            if (errAdjusted < kTolerance && errAdjusted <= errAbsolute)
            {
                candidate = Origin::kPosAdjust;
            }
            else if (errAbsolute < kTolerance)
            {
                candidate = Origin::kAbsolute;
            }

            g_originStreak = candidate == g_originCandidate ? g_originStreak + 1 : 1;
            g_originCandidate = candidate;
            if (g_originStreak < kFramesToDecide)
            {
                return;
            }
            g_origin = candidate;

            const auto* rootCam = RE::Main::WorldRootCamera();
            const RE::NiPoint3 root = rootCam ? rootCam->world.translate : RE::NiPoint3{};
            logger::info("E4: olho da matriz=({:.1f}, {:.1f}, {:.1f}) posAdjust=({:.1f}, {:.1f}, {:.1f}) "
                         "PlayerCamera=({:.1f}, {:.1f}, {:.1f}) WorldRootCamera=({:.1f}, {:.1f}, {:.1f})",
                a_eye.x, a_eye.y, a_eye.z, a_posAdjust.x, a_posAdjust.y, a_posAdjust.z, a_gameCam.x, a_gameCam.y, a_gameCam.z,
                root.x, root.y, root.z);
            if (candidate == Origin::kMeasured)
            {
                logger::warn("E4: origem da matriz NAO bate com posAdjust (erro {:.1f}) nem com mundo absoluto (erro {:.1f}); "
                             "usando a camera do jogo como referencia.",
                    errAdjusted, errAbsolute);
            }
            else
            {
                logger::info("E4: origem da matriz = {} (erro: posAdjust {:.2f}, absoluto {:.2f}).",
                    candidate == Origin::kPosAdjust ? "posAdjust" : "mundo absoluto", errAdjusted, errAbsolute);
            }
        }

        // nullopt = camera ready in a_out; otherwise, the stage where it stopped.
        [[nodiscard]] std::optional<Stage> ReadCamera(CameraFrame& a_out)
        {
            auto* shadowState = RE::BSGraphics::RendererShadowState::GetSingleton();
            const auto* playerCam = RE::PlayerCamera::GetSingleton();
            if (!shadowState || !playerCam || !playerCam->cameraRoot)
            {
                return Stage::kNoCamera;
            }
            if (const auto reason = NotInGameplay())
            {
                return reason;
            }
            auto& srd = shadowState->GetRuntimeData();
            const RE::BSGraphics::ViewData vd = srd.cameraData.getEye();
            const RE::NiPoint3 posAdjust = srd.posAdjust.getEye();
            const RE::NiPoint3 gameCam = playerCam->cameraRoot->world.translate;

            XMMATRIX m = XMLoadFloat4x4(&vd.viewProjMat);
            if (g_convention == Convention::kUnknown)
            {
                DetectConvention(m);
                if (g_convention == Convention::kUnknown)
                {
                    return Stage::kNoConvention;
                }
            }
            if (g_convention == Convention::kColumnVector)
            {
                m = XMMatrixTranspose(m);
            }
            XMVECTOR det{};
            const XMMATRIX inv = XMMatrixInverse(&det, m);
            if (std::fabs(XMVectorGetX(det)) < 1e-20f)
            {
                return Stage::kSingular;
            }
            const XMFLOAT3 eyeF = EyeFromInverse(inv);
            const RE::NiPoint3 eye{ eyeF.x, eyeF.y, eyeF.z };

            if (g_origin == Origin::kUnknown)
            {
                DetectOrigin(eye, posAdjust, gameCam);
                if (g_origin == Origin::kUnknown)
                {
                    return Stage::kNoOrigin;
                }
            }
            RE::NiPoint3 origin{};
            if (g_origin == Origin::kPosAdjust)
            {
                origin = posAdjust;
            }
            else if (g_origin == Origin::kMeasured)
            {
                origin = gameCam - eye;
            }

            XMStoreFloat4x4(&a_out.invViewProjRow, inv);
            a_out.posAdjust = { origin.x, origin.y, origin.z };
            a_out.cameraRel = eyeF;
            return std::nullopt;
        }

        OverlayPass g_overlayPass;

        void LogFirstMainFrame(RE::BSGraphics::RendererData& a_rd, RE::BSGraphics::Renderer* a_renderer, ID3D11DeviceContext* a_ctx,
            const D3D11_VIEWPORT& a_vp)
        {
            auto& dsd = a_renderer->GetDepthStencilData().depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN];
            auto& color = a_rd.renderTargets[RE::RENDER_TARGETS::kMAIN];

            if (auto* tex = REX::W32::AsReal(dsd.texture))
            {
                D3D11_TEXTURE2D_DESC d{};
                tex->GetDesc(&d);
                logger::info("E4: depth kMAIN {}x{} formato={} amostras={}", d.Width, d.Height, static_cast<int>(d.Format),
                    d.SampleDesc.Count);
            }
            if (auto* srv = REX::W32::AsReal(dsd.depthSRV))
            {
                D3D11_SHADER_RESOURCE_VIEW_DESC s{};
                srv->GetDesc(&s);
                logger::info("E4: depthSRV kMAIN presente, formato={} dimensao={}", static_cast<int>(s.Format),
                    static_cast<int>(s.ViewDimension));
            }
            else
            {
                logger::warn("E4: depthSRV kMAIN NULO -- o overlay nao pode ler profundidade (seria preciso copia).");
            }
            if (auto* tex = REX::W32::AsReal(color.texture))
            {
                D3D11_TEXTURE2D_DESC d{};
                tex->GetDesc(&d);
                logger::info("E4: cor kMAIN {}x{} formato={}", d.Width, d.Height, static_cast<int>(d.Format));
            }
            ComPtr<ID3D11RenderTargetView> boundRtv;
            a_ctx->OMGetRenderTargets(1, boundRtv.GetAddressOf(), nullptr);
            logger::info("E4: RTV ligado agora {} o RTV de kMAIN. Viewport atual: ({:.0f}, {:.0f}) {:.0f}x{:.0f}",
                boundRtv.Get() == REX::W32::AsReal(color.RTV) ? "==" : "!=", a_vp.TopLeftX, a_vp.TopLeftY, a_vp.Width,
                a_vp.Height);
        }

        // G-buffer textures of Community Shaders 2.0.8 (Deferred.h: ALBEDO = kINDIRECT,
        // NORMALROUGHNESS = kRAWINDIRECT_DOWNSCALED; both R10G10B10A2). Empty if they are
        // not what we expect.
        struct GBufferTexture
        {
            ID3D11Texture2D* texture = nullptr;
            ID3D11ShaderResourceView* srv = nullptr;
        };

        template <class RendererData>
        [[nodiscard]] GBufferTexture FindGBuffer(RendererData& a_rd, RE::RENDER_TARGETS::RENDER_TARGET a_target, const char* a_name,
            std::optional<bool>& a_logged)
        {
            auto& target = a_rd.renderTargets[a_target];
            GBufferTexture out{ REX::W32::AsReal(target.texture), REX::W32::AsReal(target.SRV) };
            auto* mainTex = REX::W32::AsReal(a_rd.renderTargets[RE::RENDER_TARGETS::kMAIN].texture);
            bool ok = false;
            D3D11_TEXTURE2D_DESC d{};
            if (out.texture && out.srv && mainTex)
            {
                D3D11_TEXTURE2D_DESC m{};
                mainTex->GetDesc(&m);
                out.texture->GetDesc(&d);
                ok = d.Format == DXGI_FORMAT_R10G10B10A2_UNORM && d.Width == m.Width && d.Height == m.Height && d.SampleDesc.Count == 1;
            }
            if (a_logged != ok)
            {
                a_logged = ok;
                logger::info("Sombra: {} do Community Shaders {} (formato {}, {}x{}).", a_name,
                    ok ? "encontrado" : "NAO encontrado, a sombra segue sem ele", static_cast<int>(d.Format), d.Width, d.Height);
            }
            return ok ? out : GBufferTexture{};
        }

        void OnPostOpaque()
        {
            auto* renderer = RE::BSGraphics::Renderer::GetSingleton();
            if (!renderer)
            {
                return;
            }
            auto& rd = renderer->GetRuntimeData();
            auto* ctx = REX::W32::AsReal(rd.context);
            auto* dev = REX::W32::AsReal(rd.forwarder);
            if (!ctx || !dev)
            {
                return;
            }

            if (!IsMainWorldCall(ctx, renderer))
            {
                CountStage(Stage::kNotMainWorld);
                return;
            }

            D3D11_VIEWPORT vp{};
            UINT vpCount = 1;
            ctx->RSGetViewports(&vpCount, &vp);

            auto& dsd = renderer->GetDepthStencilData().depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN];
            auto* depthTex = REX::W32::AsReal(dsd.texture);
            auto* depthSRV = REX::W32::AsReal(dsd.depthSRV);
            auto* rtv = REX::W32::AsReal(rd.renderTargets[RE::RENDER_TARGETS::kMAIN].RTV);
            if (vpCount == 0 || vp.Width <= 0.f || vp.Height <= 0.f)
            {
                if (!depthTex)
                {
                    return;
                }
                D3D11_TEXTURE2D_DESC d{};
                depthTex->GetDesc(&d);
                vp = { 0.f, 0.f, static_cast<float>(d.Width), static_cast<float>(d.Height), 0.f, 1.f };
            }

            if (!g_firstMainLogged)
            {
                g_firstMainLogged = true;
                logger::info("E4: primeira chamada do mundo principal (pos-opacos, pre-agua).");
                LogFirstMainFrame(rd, renderer, ctx, vp);
            }

            CameraFrame cam{};
            if (const auto reason = ReadCamera(cam))
            {
                CountStage(*reason);
                return;
            }

            auto* mainTex = REX::W32::AsReal(rd.renderTargets[RE::RENDER_TARGETS::kMAIN].texture);
            static std::optional<bool> albedoLogged;
            static std::optional<bool> normalLogged;
            const auto albedo = FindGBuffer(rd, RE::RENDER_TARGETS::kINDIRECT, "albedo", albedoLogged);
            const auto normals = FindGBuffer(rd, RE::RENDER_TARGETS::kRAWINDIRECT_DOWNSCALED, "relevo (normais)", normalLogged);
            // Data for the next frame (main thread); this one uses what is already there.
            engine::RequestShadowUpdate();
            const auto frame = engine::CopyShadowFrame();
            if (!frame.valid)
            {
                CountStage(Stage::kNoScene);
                return;
            }

            if (!config::ShadowsEnabled())
            {
                CountStage(Stage::kOverlayOff);
                return;
            }

            if (frame.casterCount == 0)
            {
                CountStage(Stage::kNoFlame);
                return;
            }
            if (!depthSRV || !rtv || !g_overlayPass.Ready(dev))
            {
                CountStage(Stage::kNoResources);
                return;
            }
            g_overlayPass.Draw(dev, ctx, rtv, depthSRV, mainTex, albedo.srv, normals.srv, vp,
                OverlayCamera{ cam.invViewProjRow, cam.posAdjust, cam.cameraRel, g_reversedZ }, frame, OverlayMode::kShadow);
            CountStage(Stage::kDrawn);
            if (!g_firstDrawLogged)
            {
                g_firstDrawLogged = true;
                logger::info("E4: sombra desenhada pela primeira vez ({} chamas, {} outras luzes).", frame.casterCount, frame.fillCount);
            }
        }

        struct MainRenderWorldBlendedDecals
        {
            static void thunk(RE::BSShaderAccumulator* a_this, std::uint32_t a_renderFlags)
            {
                func(a_this, a_renderFlags);  // the original (or the CS thunk, if it hooked first)
                static bool failed = false;
                if (failed)
                {
                    return;
                }
                // An exception escaping from here would crash the game.
                try
                {
                    OnPostOpaque();
                }
                catch (const std::exception& e)
                {
                    failed = true;
                    logger::critical("Sombra: falha ao desenhar ({}); sombras desligadas ate' reiniciar o jogo.", e.what());
                }
            }
            static inline REL::Relocation<decltype(thunk)> func;
        };

        class InputSink final : public RE::BSTEventSink<RE::InputEvent*>
        {
        public:
            static InputSink* GetSingleton()
            {
                static InputSink sink;
                return &sink;
            }

            RE::BSEventNotifyControl ProcessEvent(RE::InputEvent* const* a_event, RE::BSTEventSource<RE::InputEvent*>*) override
            {
                for (auto* e = a_event ? *a_event : nullptr; e; e = e->next)
                {
                    const auto* button = e->AsButtonEvent();
                    if (!button || !button->IsDown() || button->GetDevice() != RE::INPUT_DEVICE::kKeyboard ||
                        button->GetIDCode() != kKeyToggle)
                    {
                        continue;
                    }
                    const bool on = config::ToggleShadows();
                    logger::info("NUMPAD8 -- sombras {}.", on ? "LIGADAS" : "DESLIGADAS");
                }
                return RE::BSEventNotifyControl::kContinue;
            }
        };
    }  // namespace

    void PrepareShaders()
    {
        OverlayPass::PrepareShaders();
    }

    void InstallRenderHook()
    {
        REL::Relocation<std::uintptr_t> target{ REL::RelocationID(99938, 106583), REL::VariantOffset(0x319, 0x308, 0) };
        const auto site = target.address();
        if (site == 0)
        {
            logger::critical("E4: call site de BlendedDecals resolveu para 0; hook de render NAO instalado.");
            return;
        }

        // Who is already at this call site? With CS, the target should be inside
        // CommunityShaders.dll (directly or through a trampoline): our thunk then wraps
        // theirs and draws after EndDeferred().
        const auto before = ResolveCallTarget(site);
        if (before == 0)
        {
            logger::critical("E4: o call site {:#x} nao e' um CALL E8 (build diferente?); hook NAO instalado.", site);
            return;
        }
        logger::info("E4: call site {:#x}; destino atual {:#x} em '{}'.", site, before, ModuleOf(before));

        MainRenderWorldBlendedDecals::func = target.write_call<5>(MainRenderWorldBlendedDecals::thunk);
        logger::info("E4: hook pos-opacos/pre-agua instalado (RelocationID 99938/106583 + 0x319/0x308).");

        if (auto* input = RE::BSInputDeviceManager::GetSingleton())
        {
            input->AddEventSink(InputSink::GetSingleton());
            logger::info("Teclas: NUMPAD8 liga/desliga as sombras; os outros ajustes ficam no menu.");
        }
    }
}  // namespace sp::render
