// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 githmagl - Dear Diary, https://github.com/githmagl/dear-diary (additional terms: NOTICE.md)
// Dear Diary — weapon loadout presets applied after a restored checkpoint (build 1794606036).
//
// the design notes §4. Ported from Kerosene (src/weapons.cpp apply(), src/spawn.cpp
// giveItemRaw, src/carry.cpp weaponClass; tested in game 2026-12-02..06), rewritten as a non-blocking state
// machine: Dear Diary has no worker fiber that may WAIT, so every step is one call of
// tickLoadoutOnScriptFiber and the game's answers are polled on the next calls.
//
//  * GTA VI has no GIVE_WEAPON_TO_PED: weapons are inventory items given with
//    WEAPON::VI_GIVE_ITEM_TO_PED_ASYNC (0xF6B90B9A3B4F8493) on the persistent inventory of the character.
//  * The body carries 2 long guns, 2 handguns, 1 melee (one-of-a-kind place) and 1 throwable. For each kind a
//    preset names, what is carried of that kind is removed first (_REMOVE_PED_WEAPONS_OF_TYPE 0xEA2BB98924C11E6C,
//    (ped, carry class, 0x8F86DE4F): removed, not dropped), then the preset's weapons are given into the free
//    places (landing 0: no swap animation); a weapon that still finds no room is given with "swap, remove the
//    replaced one". Full ammo, then the first long gun (else handgun) goes in the hands.
//  * No armour native exists in this build (armour is a wardrobe item): presets are weapons only.
//  * Applied once the restored checkpoint is confirmed and the player has been in control for 1 s (no
//    fade, loading screen or character switch), then checked every 2 s for 20 s: a mission that swaps to its
//    own mission inventory in its first seconds (INVENTORY::_INVENTORY_USE_MISSION_INVENTORY) makes the preset
//    disappear, so it is applied once more.
//  * Story Resume: the inventory is the real one, so the preset stays in the save (autosave).
//
// Script fiber only (natives). presetName / presetWeapons / getLoadoutStatus are thread safe.
#pragma once

#include <cstddef>
#include <cstdint>

namespace deardiary_loadout {

enum class LoadoutPreset : uint8_t {
    Vanilla = 0,   // inventory untouched (default)
    Pistol = 1,    // Klose K17 + Hunting Knife
    Assault = 2,   // Kozlov KZ-59, Duke 556, Klose K17, Scorpio Akulus, Combat Knife, Frag Grenade
    Arsenal = 3,   // AdB M350, Hauners H-AT, Klose K17, Wortham WCR1, Sledgehammer, Sticky Bomb
    Stealth = 4,   // Fairview FF-50, Hillinger M306, Klose K17, Scorpio Akulus, Hunting Knife, Flash Grenade
};
constexpr uint8_t kPresetCount = 5;

// UI name ("Vanilla", "Pistola", "Assalto", "Arsenale", "Stealth"); "?" for an unknown value.
const char* presetName(uint8_t preset);
// Weapon hashes of a preset (0 terminated, at most 6). Vanilla / unknown: empty list.
const uint32_t* presetWeapons(uint8_t preset, size_t* count);

// Starts (or restarts) applying `preset` to the player ped. Vanilla cancels a running job. Idempotent: the
// same preset scheduled again while its job is still waiting / applying / being watched is ignored (the
// checkpoint confirmation can be seen by two callers).
void scheduleLoadout(uint8_t preset);
// Advances the job. Call from the script fiber, any rate (time based: every frame or ~5 Hz both work;
// deardiary_cp::pollOnScriptFiber already calls it). dt is unused (kept for the caller's convenience).
void tickLoadoutOnScriptFiber(double dt);
// Stops the job (nothing is undone). A give the game is still processing stays held until it is done.
void cancelLoadout();

enum class LoadoutPhase : uint8_t { Idle, Waiting, Applying, Watching, Done, Failed };
struct LoadoutStatus {
    uint8_t preset = 0;
    LoadoutPhase phase = LoadoutPhase::Idle;
    uint8_t wanted = 0;      // weapons of the preset
    uint8_t carried = 0;     // of those, carried at the last check
    uint8_t applications = 0;  // 1 = first application, 2 = re-applied once during the watch
};
LoadoutStatus getLoadoutStatus();

}  // namespace deardiary_loadout
