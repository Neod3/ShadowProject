#pragma once
// Insertion point in the D3D11 pipeline (docs/experiments/E4.md).
//
//   RelocationID(99938, 106583) + 0x319 (SE) / 0x308 (AE): call to BlendedDecals inside
//   Main_RenderWorld. It is the same call site where Community Shaders installs
//   Main_RenderWorld_BlendedDecals: it calls the original, runs EndDeferred() (composes
//   the lighting) and copies the kMAIN depth to kPOST_ZPREPASS_COPY. In other words:
//   opaque scene already lit, before water and transparent objects.
//
// Facts confirmed in game:
//   - The call site runs more than once per frame (cubemap reflections use the same
//     routine, with depthStencils[kCUBEMAP_REFLECTIONS]). Only act on the main world.
//     CS 2.0.8 unbinds the DSV before us: see IsMainWorldCall in the .cpp.
//   - kMAIN depth = DXGI_FORMAT_R24G8_TYPELESS (44).
//   - write_call<5> needs a trampoline (SKSE::Init with trampoline).
//   - The original takes (BSShaderAccumulator*, uint32_t renderFlags).
//
// Draws the shadow (render/OverlayPass, data from engine/ShadowScene). NUMPAD8 turns it
// on and off; the other settings are in the menu (ui/Menu).

namespace sp::render
{
    // Compiles the shaders in the background (or reads them from the cache). Call on kPostLoad.
    void PrepareShaders();

    // Installs the render hook. Call on kDataLoaded (after CS), only if general.enabled is
    // set and no plugin of disableIfDetected was found.
    void InstallRenderHook();
}  // namespace sp::render
