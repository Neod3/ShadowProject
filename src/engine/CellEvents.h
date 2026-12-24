#pragma once
// Cell change events.
//
// Our own hook on vfunc 0x98 of PlayerCharacter (SE/AE; 0x99 on VR), which is
// TESObjectREFR::SetParentCell in CommonLib.
//
// Chaining: write_vfunc returns whatever WAS in the slot (the original or another
// plugin's hook) and we always call that value before doing anything else, so the
// order in which plugins install their hooks does not matter.
//
// The hook only schedules (SKSE::TaskInterface) a log of the cell and its resolved
// ambient light; nothing in the engine is changed.

namespace sp::engine
{
    // Installs the cell change hook. Call once (kPostLoad).
    // interiorsOnly: in exterior cells only the change is logged, without ambient light.
    void InstallCellEventHooks(bool interiorsOnly);

    // Would register a client with the Luma API. Stub: always false.
    bool TryRegisterLumaClient();
}  // namespace sp::engine
