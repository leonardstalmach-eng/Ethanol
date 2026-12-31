// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 githmagl - Dear Diary, https://github.com/githmagl/dear-diary (additional terms: NOTICE.md)
// Dear Diary — weapon loadout presets after a restored checkpoint (see include/dear_diary_loadout.h).
//
// Port of Kerosene's loadout (src/weapons.cpp apply / clearKind / carryOne / fillAmmo, src/spawn.cpp
// giveItemRaw, src/carry.cpp weaponClass), turned into a non-blocking state machine (no WAIT): one step per
// tickLoadoutOnScriptFiber, the game's answers are polled on the next ticks with time limits.
//
// Build note: MSVC (SEH __try/__except in the small POD helpers that call game code). With
// DEARDIARY_CP_SPLICER_ONLY only the portable preset table is compiled (no Windows / game dependencies).
#define NOMINMAX
#ifndef DEARDIARY_CP_SPLICER_ONLY
#include <windows.h>
#include <intrin.h>
#include "main.h"
#include "natives.h"
#endif

#include "dear_diary_loadout.h"
#include "dear_diary_platform.h"
#include "dear_diary_rva.h"

#include <algorithm>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <vector>

namespace deardiary_loadout {

namespace {

// ---- Presets ---------
struct PresetDef {
    const char* name;
    uint32_t weapons[7];  // 0 terminated
};
constexpr uint32_t kKloseK17 = 0x5875B5DCu, kHuntingKnife = 0x6B992EEEu, kScorpioAkulus = 0xA96D4140u;
const PresetDef kPresets[kPresetCount] = {
    {"Vanilla", {0}},
    {"Pistola", {kKloseK17, kHuntingKnife, 0}},
    {"Assalto", {0x5DD5E66Du /*Kozlov KZ-59*/, 0x298D4E30u /*Duke 556*/, kKloseK17, kScorpioAkulus,
                 0x4969611Cu /*Combat Knife*/, 0xC24E18BFu /*Frag Grenade*/, 0}},
    {"Arsenale", {0xD1882243u /*AdB M350 Combat MG*/, 0x1FEF3CBDu /*Hauners H-AT RPG*/, kKloseK17,
                  0x40C2BFB8u /*Wortham WCR1*/, 0x027DF103u /*Sledgehammer*/, 0x25EAE03Cu /*Sticky Bomb*/, 0}},
    {"Stealth", {0xF6F083A9u /*Fairview FF-50*/, 0xACBF3E81u /*Hillinger M306*/, kKloseK17, kScorpioAkulus,
                 kHuntingKnife, 0x82ACE2D4u /*Flash Grenade*/, 0}},
};

}  // namespace

const char* presetName(uint8_t preset) { return preset < kPresetCount ? kPresets[preset].name : "?"; }

const uint32_t* presetWeapons(uint8_t preset, size_t* count) {
    size_t n = 0;
    const uint32_t* w = nullptr;
    if (preset > 0 && preset < kPresetCount) {
        w = kPresets[preset].weapons;
        while (n < 6 && w[n]) ++n;
    }
    if (count) *count = n;
    return w;
}

#ifndef DEARDIARY_CP_SPLICER_ONLY

namespace {

using namespace deardiary_rva;

void ldLog(const char* fmt, ...) {
    char buf[400];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    char line[440];
    snprintf(line, sizeof(line), "[DearDiary] loadout: %s", buf);
    logLine(line);
}

constexpr uint32_t joaat(const char* s) {
    uint32_t h = 0;
    for (; *s; ++s) {
        char c = *s;
        if (c >= 'A' && c <= 'Z') c = char(c + 32);
        h += static_cast<uint8_t>(c);
        h += h << 10;
        h ^= h >> 6;
    }
    h += h << 3;
    h ^= h >> 11;
    h += h << 15;
    return h;
}

// Every hash of the game's English weapon text table (Kerosene weapons_default.inc, from data.rpf table
// 8756a159d58e61f7). Most are calibers, manufacturers, ...: IS_WEAPON_VALID keeps the real weapons (113 in
// this build). Only used to enumerate what the player carries (there is no native for that).
const uint32_t kWeaponTextHashes[] = {
    0x7D031916u, 0xD733B1A7u, 0x92F5E3A1u, 0x3CCE9A46u, 0xFF62BC03u, 0x88DF12FDu, 0x48E84F9Cu, 0xECD5BD09u, 0x3053EF4Eu, 0x9CC2B16Eu,
    0x2107ACB4u, 0x01A40E9Bu, 0x6D5E5545u, 0x2677C539u, 0x3C4658E4u, 0xA92F0EF8u, 0xC9112B30u, 0x592042F5u, 0x3E023216u, 0x7B7A2465u,
    0xD20C3144u, 0xD1882243u, 0x78F78BADu, 0x534C170Au, 0xA856495Au, 0x61C6EF2Du, 0x2AC4081Fu, 0x9C7767FEu, 0xCECD88ABu, 0xA8E92E55u,
    0xA13BCF8Eu, 0xB935906Bu, 0xE9203A47u, 0xDBF16A2Eu, 0x886950ECu, 0xB6617F6Eu, 0x5EA6E528u, 0x185AE7B8u, 0x29E48687u, 0x665A20B5u,
    0x304358EDu, 0x433E022Du, 0x9B1C613Cu, 0x848F20FBu, 0x74C2BED3u, 0x901E5FDCu, 0xE9578D10u, 0x318E1251u, 0xA50E7DA7u, 0xCD64ED9Fu,
    0xBB05E17Eu, 0x8D6185FCu, 0xA6023444u, 0xB4CEB6BDu, 0x98E79C22u, 0x3BB4EDF6u, 0x573FE73Au, 0xF59F9D17u, 0xD5B28DE0u, 0x92B24A47u,
    0x0EF7F5B4u, 0xF591E1D5u, 0x4969611Cu, 0xB2051B12u, 0x0A1A9ED3u, 0x5C8D3FBBu, 0xF83634D3u, 0xDE4AFAD0u, 0x88996B66u, 0xC92DC245u,
    0x23046C43u, 0xC911BFE8u, 0x7351511Cu, 0x820C695Bu, 0xD39BACD9u, 0xCC393D09u, 0x3B209582u, 0xF8633A63u, 0x7115D13Au, 0xEC26DA4Au,
    0x9BADFC50u, 0xB4465A0Du, 0xD5CBE3C6u, 0x6B44EFE1u, 0x2F756162u, 0x63701876u, 0x79ED8F18u, 0x298D4E30u, 0x54BE4720u, 0x63900E61u,
    0x98FD64C0u, 0xBB98E9A9u, 0xB77A8708u, 0x9A4E3D8Bu, 0xE41ED6A6u, 0xF6850EB5u, 0xF6F083A9u, 0x2F824957u, 0x06A216BDu, 0x29EB8AE0u,
    0x1F1A340Cu, 0xCCCA787Du, 0x82ACE2D4u, 0xE2256499u, 0xEBA4BBDEu, 0x300AEA9Fu, 0x322939EDu, 0x73C0E6BDu, 0x13A8DC79u, 0xF238661Cu,
    0xC24E18BFu, 0x900714B7u, 0xBC1A27DBu, 0xA2FB1CAEu, 0x3AA9EF96u, 0x2E40179Cu, 0xDA8C5BF2u, 0xB46F4EFEu, 0xBA57F42Au, 0x362C337Eu,
    0x7A06F871u, 0xA4C51AAEu, 0x90617EE6u, 0x218CBD7Du, 0x1E83BCDBu, 0x0208AC5Fu, 0x1D1EABBBu, 0x2B14D923u, 0x6D3C24F6u, 0x74FBF8D2u,
    0x7C9988A1u, 0x8A47693Cu, 0xF2FB85F4u, 0x57B99612u, 0x29A36C83u, 0xFA94B2A7u, 0x57F8C9B6u, 0x86F4CC1Du, 0xC9B42369u, 0x1FEF3CBDu,
    0xE62BE403u, 0xC46868A4u, 0xB0942FB7u, 0xE685E32Fu, 0x796A1F2Au, 0xEF095C0Cu, 0x8FC7EF8Au, 0x3058D715u, 0x4CAA58EAu, 0x3FE3E5E2u,
    0xBD56DB74u, 0x9DCF0EA2u, 0x9A605B86u, 0x1CDD313Eu, 0xACBF3E81u, 0xCF339C0Du, 0x6B992EEEu, 0xD9B59571u, 0xC85C8AB8u, 0xA4C79BDEu,
    0xE1697765u, 0x83E01A9Bu, 0x247975D7u, 0x5875B5DCu, 0x58A6DAA2u, 0xA3A53E1Cu, 0x857A5CD9u, 0x6A3089E9u, 0xC856ABDFu, 0x01B42DD9u,
    0xFE23E55Bu, 0x62315124u, 0x5DD5E66Du, 0x331E81BDu, 0x55230E04u, 0x9232EFABu, 0xFE4F1686u, 0x260E29A8u, 0xA1A410AFu, 0x731A673Bu,
    0xAFA633BBu, 0xED6E6008u, 0xAA6E1BABu, 0x91565D94u, 0xEAF37D56u, 0x72E7B75Cu, 0x49C9C264u, 0x5CDDCF5Fu, 0x49B20F3Cu, 0x6EE185ACu,
    0xDD26FA33u, 0xD17E2826u, 0x34AF1DB6u, 0x72D1DA9Du, 0xD993F28Bu, 0x9BFBEA47u, 0x5B5C4885u, 0x517AB3F0u, 0x0CFB4649u, 0xBD7738E4u,
    0xE8200B5Du, 0x2EDAFB4Bu, 0x2ADA4BA0u, 0xDC972F17u, 0x7F0243FEu, 0xBA5C92A6u, 0x25DCBACCu, 0x015ED820u, 0xF802B279u, 0x2874E26Du,
    0x0D8D730Au, 0xFFE8A461u, 0xBCE93FE3u, 0x062A5E7Fu, 0xBCD8E602u, 0x7B06C824u, 0xF0322204u, 0x9FCAD864u, 0x61608186u, 0x42A2194Au,
    0x457BFA09u, 0xE1FD32E0u, 0xA96D4140u, 0x0905EDB5u, 0xA0F6D6A7u, 0xD8C4E146u, 0x47DA1DB2u, 0xD75ABF0Bu, 0xC79AFBE5u, 0x5BCC9B46u,
    0x4ACFC529u, 0xE33BF980u, 0xFB1F3128u, 0xF8F8C23Cu, 0x3A7F4DE1u, 0xCF54BB17u, 0xF6A49C8Cu, 0x07CF1F5Au, 0x3DB03763u, 0xC4E9D4EDu,
    0x862CAD44u, 0x027DF103u, 0x369B15FBu, 0xF31CA13Au, 0xC5377222u, 0x44B3E022u, 0xD25BA34Bu, 0x1EA1A5F8u, 0x3A06D479u, 0x9FEF19BCu,
    0x40A09237u, 0x25EAE03Cu, 0x632318ECu, 0xA17B7528u, 0x3DEF9F33u, 0x3AE85D33u, 0x0E1E5FB9u, 0x8B79A666u, 0xD61F5F2Du, 0x7B806ACEu,
    0xC64CC482u, 0x7DA48F3Fu, 0x5595784Fu, 0xAC7C117Bu, 0x4BEF5D10u, 0x7074FFEFu, 0x24784CF6u, 0x8A545EC9u, 0xC35C9BF1u, 0xF52B6B10u,
    0xB371B958u, 0x9B877501u, 0xEDDA1BF8u, 0x243A8090u, 0x7537DA1Au, 0x2B9F448Bu, 0xF30B0622u, 0x83B39584u, 0x48281305u, 0x2E304DF6u,
    0x241C85A2u, 0x77080F3Eu, 0x5694B416u, 0x40C2BFB8u, 0x4F9E6ACEu, 0x535741A4u, 0x6531E559u, 0xE39FFE2Cu, 0x817F229Bu,
};
constexpr uint32_t kUnarmed = 0x5595784Fu;
constexpr uint32_t kGroupMelee = joaat("GROUP_MELEE"), kGroupThrown = joaat("GROUP_THROWN");
constexpr uint32_t kGroupPistol = joaat("GROUP_PISTOL"), kGroupRevolver = joaat("GROUP_REVOLVER");
// Groups Kerosene shows as long guns when the carry class says nothing (anything else: "Tools & Other").
constexpr uint32_t kLongGroups[] = {joaat("GROUP_SMG"),     joaat("GROUP_RIFLE"),   joaat("GROUP_REPEATER"),
                                    joaat("GROUP_MG"),      joaat("GROUP_SHOTGUN"), joaat("GROUP_SNIPER"),
                                    joaat("GROUP_HEAVY")};

// Natives without a usable name in natives.h.
constexpr uint64_t kNativeGiveItemAsync = 0xF6B90B9A3B4F8493ull;     // WEAPON::VI_GIVE_ITEM_TO_PED_ASYNC
constexpr uint64_t kNativeRemoveWeaponsOfType = 0xEA2BB98924C11E6Cull;  // (ped, carry class, reason)
constexpr uint32_t kRemoveReason = 0x8F86DE4Fu;                      // as the game's scripts pass it
constexpr uint64_t kNativeGetMaxAmmo = 0x85DF36CC23E9EDD3ull;        // (ped, int*, weapon)
constexpr uint64_t kGiveCount1 = 1ull | (0xFFFFFFFFull << 32);       // one of it
constexpr uint64_t kGiveReason = 0xE4DF46D5ull << 32;                // joaat("default")
// Landing cell of the give (Kerosene NOTES, native body RVA 0x192DE36): Keep = equip only where there is
// room; SwapRemove = with no room, replace one of that kind and remove it (not dropped).
constexpr uint64_t kFitKeep = 0, kFitSwapRemove = 1ull | (2ull << 32);

enum Kind : uint8_t { kLong, kHand, kMelee, kThrow, kOther, kKinds };
const char* const kKindName[kKinds] = {"long guns", "handguns", "melee", "throwable", "other"};
const int kKindCap[kKinds] = {2, 2, 1, 1, 0};

constexpr uint64_t kReadyStableMs = 1000;     // player in control this long before applying
constexpr uint64_t kReadyTimeoutMs = 90000;   // give up when the player never gets control
constexpr uint64_t kRemoveWaitMs = 1500;      // removal reported within ~45 frames
constexpr uint64_t kCarryWaitMs = 1500;       // a give lands within ~30 frames
constexpr uint64_t kWatchMs = 20000;          // re-check window after the application
constexpr uint64_t kWatchEveryMs = 2000;
constexpr int kMaxApplications = 2;           // first + one re-application
constexpr int kMaxClearAttempts = 6;
constexpr uint64_t kHeldLogMs = 10000;        // a give task still running after this is reported (kept held)

// ---- Guarded memory access -------------------------------------------------------------------------------
bool readable(uint64_t p, size_t n) {
#ifdef DEARDIARY_PENGVIN
    return ddp::readable(p, n);
#else
    if (p < 0x10000 || p + n < p) return false;
    MEMORY_BASIC_INFORMATION mi;
    for (uint64_t q = p & ~0xFFFull; q < p + n; q += 0x1000) {
        if (!VirtualQuery(reinterpret_cast<void*>(q), &mi, sizeof(mi)) || mi.State != MEM_COMMIT ||
            (mi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) || !(mi.Protect & 0xEE)) {
            return false;
        }
    }
    return true;
#endif
}
uint64_t rd64(uint64_t p) { return readable(p, 8) ? *reinterpret_cast<const uint64_t*>(p) : 0; }
uint32_t rd32(uint64_t p) { return readable(p, 4) ? *reinterpret_cast<const uint32_t*>(p) : 0; }

// ---- Game image ------------------------------------------------------------------------------------------
uint64_t g_base = 0;
int g_imageState = 0;  // 0 unchecked, 1 build 1794606036, -1 anything else (loadouts disabled)

bool imageOk() {
    if (g_imageState) return g_imageState > 0;
    g_imageState = -1;
    const uint64_t base = reinterpret_cast<uint64_t>(getGameBase());
    const uint32_t pe = base ? rd32(base + 0x3C) : 0;
    if (!base || pe < 0x40 || pe > 0x1000 || getGameVersion() != kGameBuild1021 ||
        rd32(base + pe + 8) != kGameBuild1021 || rd32(base + pe + 0x18 + 0x38) != kImageSize) {
        ldLog("unsupported game build: loadouts disabled");
        return false;
    }
    g_base = base;
    g_imageState = 1;
    return true;
}
bool inImage(uint64_t p) { return g_base && p >= g_base && p < g_base + kImageSize; }

// ---- Calls into game code (POD only: SEH) ----------------------------------------------------------------
using ProgramFn = uint64_t (DD_GAMEABI*)(uint64_t);
using HolderFn = void (DD_GAMEABI*)(void*, void*);
using DefinitionFn = uint64_t (DD_GAMEABI*)(uint32_t);

uint64_t guardedProgram(uint64_t fn, uint64_t ctx) {
    uint64_t program = 0;
    DD_TRY {
        program = reinterpret_cast<ProgramFn>(fn)(ctx);
    } DD_EXCEPT {
        program = 0;
    }
    return program;
}
bool guardedHolder(uint64_t fn, uint64_t* holder, uint64_t obj) {
    bool ok = false;
    DD_TRY {
        reinterpret_cast<HolderFn>(fn)(holder, reinterpret_cast<void*>(obj));
        ok = true;
    } DD_EXCEPT {
        ok = false;
    }
    return ok;
}
// -2 faulted, -1 no definition, else the carry class read by the room check.
int guardedCarryClass(uint64_t fn, uint32_t hash) {
    int cls = -1;
    DD_TRY {
        const uint64_t def = reinterpret_cast<DefinitionFn>(fn)(hash);
        const uint64_t a = def ? *reinterpret_cast<const uint64_t*>(def + 0x28) : 0;
        const uint64_t b = a ? *reinterpret_cast<const uint64_t*>(a + 0x10) : 0;
        if (b) cls = int(*reinterpret_cast<const uint32_t*>(b + 0x30));
    } DD_EXCEPT {
        cls = -2;
    }
    return cls;
}

// ---- Script program, task-type token, strong handles (Kerosene vspawn) ---------------------------------------
int g_slot = -1;

#ifdef DEARDIARY_PENGVIN
uint64_t tlsBlock(int slot) { return slot == 0 ? ddp::gameTls() : 0; }  // the host knows the slot
#else
uint64_t tlsBlock(int slot) { return rd64(__readgsqword(0x58) + uint64_t(slot) * 8); }
#endif

// The script program the task builder would use through TLS slot `slot` (0 when that slot is not the game's).
uint64_t programVia(int slot) {
    const uint64_t blk = tlsBlock(slot);
    const uint64_t ctx = blk ? rd64(blk + kTlsScriptContextOff) : 0;
    const uint64_t vt = ctx ? rd64(ctx) : 0;
    const uint64_t f4 = vt && inImage(vt) ? rd64(vt + 0x20) : 0;
    if (!f4 || !inImage(f4)) return 0;
    const uint64_t prog = guardedProgram(f4, ctx);
    const uint32_t count = prog ? rd32(prog + kProgramTypeRangeCountOff) : 0;
    return (count > 0 && count <= 64 && readable(rd64(prog + kProgramTypeRangesOff), 24)) ? prog : 0;
}

uint64_t currentProgram() {
    if (g_slot >= 0) {
        if (const uint64_t p = programVia(g_slot)) return p;
    }
    const int larpSlot = int(kLarpTlsSlotOffset / 8);
    for (int k = -1; k < 128; ++k) {
        const int slot = k < 0 ? larpSlot : k;
        if (const uint64_t p = programVia(slot)) {
            if (slot != g_slot) ldLog("game TLS slot %d holds the script context", slot);
            g_slot = slot;
            return p;
        }
    }
    return 0;
}

uint32_t tokenFor(uint64_t prog, uint64_t typeHash) {
    static uint64_t cProg = 0, cHash = 0;
    static uint32_t cTok = 0;
    if (prog == cProg && typeHash == cHash) return cTok;
    const uint64_t tab = rd64(prog + kProgramTypeRangesOff);
    const uint32_t count = rd32(prog + kProgramTypeRangeCountOff);
    for (uint32_t i = 0; i < count && i < 64; ++i) {
        const uint64_t e = tab + i * 24ull;
        if (!readable(e, 24)) break;
        const uint64_t recs = rd64(rd64(e) + 0x30);
        const uint32_t first0 = rd32(e + 0x10), end = rd32(e + 0x14);
        if (!recs || end <= first0 || end - first0 > 200000) continue;
        for (uint32_t first = first0; first < end; first += 1024) {
            const uint32_t n = std::min<uint32_t>(1024, end - first);
            const uint64_t blk = recs + uint64_t(first - first0) * kProgramTypeRecordStride;
            if (!readable(blk, size_t(n) * kProgramTypeRecordStride)) break;
            for (uint32_t t = 0; t < n; ++t) {
                if (*reinterpret_cast<const uint64_t*>(blk + uint64_t(t) * kProgramTypeRecordStride + 0x10) == typeHash) {
                    cProg = prog;
                    cHash = typeHash;
                    cTok = first + t;
                    return cTok;
                }
            }
        }
    }
    return 0;
}

// Where a strong handle's object is now (the GC moves objects).
uint64_t resolveStrong(uint32_t handle) {
    const uint64_t blk = g_slot >= 0 ? tlsBlock(g_slot) : 0;
    const uint64_t heap = blk ? rd64(blk + kTlsHeapContextOff) : 0;
    if (!heap) return 0;
    const uint64_t slots = rd64(heap + kHeapStrongSlotsOff);
    const uint32_t stride = rd32(heap + kHeapStrongStrideOff);
    if (!slots || !stride) return 0;
    return rd64(slots + uint64_t((handle >> 4) & 0xFFFFFF) * stride) & 0x00FFFFFFFFFFFFFFull;
}

// A give task held (strong handle) until the game reports it done: releasing a running task corrupted the
// heap in ViceHook's tests, so one that never finishes stays held.
struct HeldTask {
    uint64_t holder[4] = {};
    uint32_t item = 0;
    uint64_t sinceMs = 0;
    bool reported = false;
};
std::vector<HeldTask> g_held;

void pollHeldTasks(uint64_t nowMs) {
    for (size_t i = 0; i < g_held.size();) {
        HeldTask& t = g_held[i];
        const uint64_t at = resolveStrong(uint32_t(t.holder[0]));
        const uint32_t st = at && readable(at, 0x40) ? uint32_t((reinterpret_cast<const uint64_t*>(at)[2] >> 16) & 0xFF) : 0;
        if (st >= 5) {
            guardedHolder(g_base + kStrongHandleReleaseRva, t.holder, 0);
            if (st != 5) ldLog("give %08X: task ended with status %u", t.item, st);
            g_held.erase(g_held.begin() + std::ptrdiff_t(i));
            continue;
        }
        if (!t.reported && nowMs - t.sinceMs > kHeldLogMs) {
            t.reported = true;
            ldLog("give %08X: task still running after %llu ms (kept held)", t.item, (unsigned long long)kHeldLogMs);
        }
        ++i;
    }
}

// VI_GIVE_ITEM_TO_PED_ASYNC(ped, {guid 0, 0, item, count | -1 << 32, reason << 32, landing}, cancel 0, token).
bool startGive(const Ped& p, uint32_t item, uint64_t landing, const char** why) {
    *why = nullptr;
    const uint64_t prog = currentProgram();
    if (!prog) { *why = "no script program on any TLS slot"; return false; }
    const uint32_t token = tokenFor(prog, kGiveReportTaskType);
    if (!token) { *why = "no task type for the give report"; return false; }
    const uint64_t cells[6] = {0, 0, item, kGiveCount1, kGiveReason, landing};
    nativeInit(kNativeGiveItemAsync);
    nativePush64(p.a);
    nativePush64(p.b);
    for (uint64_t c : cells) nativePush64(c);
    nativePush64(0);
    nativePush64(token);
    const uint64_t task = nativeCall()[0];
    if (!readable(task, 0x40)) { *why = "no task came back"; return false; }
    HeldTask held;
    held.item = item;
    held.sinceMs = GetTickCount64();
    if (!guardedHolder(g_base + kStrongHandlePinRva, held.holder, task) || !uint32_t(held.holder[0])) {
        return true;  // Kerosene: no handle = nothing to wait for (the give is under way)
    }
    g_held.push_back(held);
    return true;
}

// ---- Weapons: validation, kinds, carry classes ------------------------------------------------------------
struct WeaponInfo {
    uint32_t hash;
    uint8_t kind;
    int8_t carryClass;  // -1 unknown
};
std::vector<WeaponInfo> g_weapons;
int g_weaponsState = 0;  // 0 not built, 1 built
int g_classLookup = 0;   // 0 unchecked, 1 usable, -1 not usable

bool classLookupOk() {
    if (g_classLookup) return g_classLookup > 0;
    // The definition lookup and the room check reading the class through it (Kerosene carry.cpp kSigs).
    static const uint8_t kDefSig[] = {0x41, 0x57, 0x41, 0x56, 0x41, 0x54, 0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x28, 0x85, 0xC9, 0x0F};
    static const uint8_t kDefRead[] = {0x4C, 0x8B, 0x72, 0x28};
    static const uint8_t kClassRead[] = {0x49, 0x8B, 0x46, 0x10, 0xBF, 0xFF, 0xFF, 0xFF, 0xFF, 0x8B, 0x40, 0x30};
    auto match = [](uint64_t at, const uint8_t* b, size_t n) {
        return readable(at, n) && std::memcmp(reinterpret_cast<const void*>(at), b, n) == 0;
    };
    const bool ok = match(g_base + kItemDefinitionRva, kDefSig, sizeof(kDefSig)) &&
                    match(g_base + kRoomCheckDefReadRva, kDefRead, sizeof(kDefRead)) &&
                    match(g_base + kRoomCheckClassReadRva, kClassRead, sizeof(kClassRead));
    g_classLookup = ok ? 1 : -1;
    if (!ok) ldLog("weapon carry class lookup unavailable (code differs): kinds from weapon groups only");
    return ok;
}

int carryClassOf(uint32_t hash) {
    if (!classLookupOk()) return -1;
    const int c = guardedCarryClass(g_base + kItemDefinitionRva, hash);
    if (c == -2) {
        g_classLookup = -1;
        ldLog("weapon carry class lookup faulted: disabled");
        return -1;
    }
    return (c >= 0 && c <= 16) ? c : -1;
}

void buildWeapons() {
    if (g_weaponsState) return;
    g_weaponsState = 1;
    g_weapons.clear();
    int n[kKinds] = {};
    for (uint32_t h : kWeaponTextHashes) {
        if (h == kUnarmed || !WEAPON::IS_WEAPON_VALID(h)) continue;
        const uint32_t group = WEAPON::GET_WEAPONTYPE_GROUP(h);
        const int c = carryClassOf(h);
        uint8_t k;
        // Kerosene classify(): group first, then the carry class, then the group again.
        if (group == kGroupMelee) k = kMelee;
        else if (group == kGroupThrown) k = kThrow;
        else if (c == 3) k = kLong;
        else if (c == 2) k = kHand;
        else if (c == 1) k = kMelee;  // shares the one-of-a-kind place with melee
        else if (group == kGroupPistol || group == kGroupRevolver) k = kHand;
        else if (std::find(std::begin(kLongGroups), std::end(kLongGroups), group) != std::end(kLongGroups)) k = kLong;
        else k = kOther;
        g_weapons.push_back({h, k, int8_t(c)});
        ++n[k];
    }
    ldLog("%zu weapons in this build: %d long guns, %d handguns, %d melee, %d throwables, %d other", g_weapons.size(),
          n[kLong], n[kHand], n[kMelee], n[kThrow], n[kOther]);
}

const WeaponInfo* findWeapon(uint32_t h) {
    for (const WeaponInfo& w : g_weapons)
        if (w.hash == h) return &w;
    return nullptr;
}
uint8_t kindOf(uint32_t h) {
    const WeaponInfo* w = findWeapon(h);
    return w ? w->kind : uint8_t(kOther);
}

bool onBody(const Ped& p, uint32_t w) { return WEAPON::IS_PED_CARRYING_WEAPON(p, w) != FALSE; }

std::vector<uint32_t> carriedOfKind(const Ped& p, int kind) {
    std::vector<uint32_t> out;
    for (const WeaponInfo& w : g_weapons)
        if (w.kind == kind && onBody(p, w.hash)) out.push_back(w.hash);
    return out;
}
std::vector<uint32_t> carriedAll(const Ped& p) {
    std::vector<uint32_t> out;
    for (const WeaponInfo& w : g_weapons)
        if (onBody(p, w.hash)) out.push_back(w.hash);
    return out;
}

void fillAmmo(const Ped& p, uint32_t w) {
    const uint32_t ammo = WEAPON::GET_PED_AMMO_TYPE_FROM_WEAPON(p, w);
    if (!ammo) return;
    int mx = 0;
    vh::invoke<uint64_t>(kNativeGetMaxAmmo, p, &mx, w);
    if (mx <= 0) mx = 9999;
    WEAPON::SET_PED_AMMO_BY_TYPE(p, ammo, mx, 0);
}

bool pedUsable(const Ped& p) {
    return p.valid() && ENTITY::DOES_ENTITY_EXIST(p) && !ENTITY::IS_ENTITY_DEAD(p);
}
// Player in control: alive, no character switch, no fade, no loading screen.
bool playerReady(const Ped& p) {
    return pedUsable(p) && !STREAMING::IS_PLAYER_SWITCH_IN_PROGRESS() && !CAM::IS_SCREEN_FADED_OUT() &&
           !DLC::GET_IS_LOADING_SCREEN_ACTIVE();
}

// ---- Job ---------------------------------------------------------------------------------------------------
enum class Op : uint8_t { ClearKind, Carry, Finish };
struct Task {
    Op op;
    uint8_t kind;
    uint32_t weapon;
};

struct Job {
    uint8_t preset = 0;
    LoadoutPhase phase = LoadoutPhase::Idle;
    uint64_t scheduledMs = 0;
    uint64_t readySinceMs = 0;
    Ped ped;
    std::vector<uint32_t> want;  // planned weapons (in this build, capped per kind)
    std::vector<Task> tasks;
    size_t at = 0;
    int sub = 0;
    uint64_t subMs = 0;
    int attempt = 0;
    std::vector<uint32_t> before;
    int applications = 0;
    int failed = 0;
    int changed = 0;
    uint64_t watchUntilMs = 0;
    uint64_t nextCheckMs = 0;
    uint8_t lastCarried = 0;
    bool reportedMissing = false;
};
Job g_job;  // script fiber only

// Requests from scheduleLoadout / cancelLoadout (any thread), picked up by the tick.
SRWLOCK g_lock = SRWLOCK_INIT;
bool g_reqPending = false;
uint8_t g_reqPreset = 0;
LoadoutStatus g_status;  // under g_lock

void publishStatus() {
    LoadoutStatus s;
    s.preset = g_job.preset;
    s.phase = g_job.phase;
    s.wanted = uint8_t(g_job.want.size());
    s.carried = g_job.lastCarried;
    s.applications = uint8_t(g_job.applications);
    AcquireSRWLockExclusive(&g_lock);
    g_status = s;
    ReleaseSRWLockExclusive(&g_lock);
}

void finishJob(LoadoutPhase phase, const char* why) {
    g_job.phase = phase;
    g_job.tasks.clear();
    g_job.at = 0;
    if (why) ldLog("\"%s\" %s", presetName(g_job.preset), why);
}

// The weapons of the preset this build has, per kind, capped to the places on the body (Kerosene plan()).
void planWant(std::vector<uint32_t> want[kKinds]) {
    size_t count = 0;
    const uint32_t* list = presetWeapons(g_job.preset, &count);
    g_job.want.clear();
    for (size_t i = 0; i < count; ++i) {
        const uint32_t h = list[i];
        if (!findWeapon(h)) {
            ldLog("weapon %08X of \"%s\" is not in this build: skipped", h, presetName(g_job.preset));
            continue;
        }
        const uint8_t k = kindOf(h);
        if (k == kOther) continue;
        if (std::find(want[k].begin(), want[k].end(), h) != want[k].end()) continue;
        if (int(want[k].size()) >= kKindCap[k]) {
            ldLog("no room for %08X (%s full)", h, kKindName[k]);
            continue;
        }
        want[k].push_back(h);
        g_job.want.push_back(h);
    }
}

// Builds the task list of one application (Kerosene apply(lo, keepRest = false)).
void startApplication(uint64_t nowMs) {
    std::vector<uint32_t> want[kKinds];
    planWant(want);
    g_job.tasks.clear();
    g_job.at = 0;
    g_job.sub = 0;
    g_job.subMs = nowMs;
    g_job.attempt = 0;
    g_job.failed = 0;
    g_job.changed = 0;
    ++g_job.applications;
    for (int k : {kLong, kHand, kMelee}) {
        if (want[k].empty()) continue;
        bool removeNeeded = false;
        for (uint32_t h : carriedOfKind(g_job.ped, k))
            if (std::find(want[k].begin(), want[k].end(), h) == want[k].end()) removeNeeded = true;
        if (removeNeeded) g_job.tasks.push_back({Op::ClearKind, uint8_t(k), 0});
        for (uint32_t h : want[k]) g_job.tasks.push_back({Op::Carry, uint8_t(k), h});
    }
    for (uint32_t h : want[kThrow]) g_job.tasks.push_back({Op::Carry, uint8_t(kThrow), h});
    g_job.tasks.push_back({Op::Finish, 0, 0});
    g_job.phase = LoadoutPhase::Applying;
    ldLog("applying \"%s\" (%zu weapons, application %d)", presetName(g_job.preset), g_job.want.size(), g_job.applications);
}

void nextTask(uint64_t nowMs) {
    ++g_job.at;
    g_job.sub = 0;
    g_job.subMs = nowMs;
    g_job.attempt = 0;
    g_job.before.clear();
}

int classForKind(int kind, const std::vector<uint32_t>& mine) {
    for (uint32_t h : mine) {
        const WeaponInfo* w = findWeapon(h);
        if (w && w->carryClass >= 1 && w->carryClass <= 3) return w->carryClass;
    }
    // No class read for these weapons: the place classes of the room check.
    return kind == kLong ? 3 : kind == kHand ? 2 : kind == kMelee ? 1 : -1;
}

// Remove everything of one kind from the body (Kerosene clearKind), one removal per round.
void stepClear(const Task& t, uint64_t nowMs) {
    const Ped& p = g_job.ped;
    if (g_job.sub == 0) {
        const std::vector<uint32_t> mine = carriedOfKind(p, t.kind);
        if (mine.empty() || g_job.attempt >= kMaxClearAttempts) {
            if (!mine.empty()) ldLog("%s not fully cleared; giving anyway", kKindName[t.kind]);
            nextTask(nowMs);
            return;
        }
        const int cls = classForKind(t.kind, mine);
        g_job.before = carriedAll(p);
        vh::invoke<void>(kNativeRemoveWeaponsOfType, p, cls, kRemoveReason);
        ++g_job.changed;
        g_job.sub = 1;
        g_job.subMs = nowMs;
        return;
    }
    std::vector<uint32_t> gone;
    for (uint32_t h : g_job.before)
        if (!onBody(p, h)) gone.push_back(h);
    if (gone.empty()) {
        if (nowMs - g_job.subMs < kRemoveWaitMs) return;
        ldLog("removing %s took nothing away", kKindName[t.kind]);
        nextTask(nowMs);
        return;
    }
    for (uint32_t h : gone) {
        if (kindOf(h) == t.kind) continue;
        // Not the kind being cleared: give it straight back and stop clearing this kind.
        ldLog("removing %s also took %08X: giving it back", kKindName[t.kind], h);
        g_job.tasks.insert(g_job.tasks.begin() + std::ptrdiff_t(g_job.at + 1), Task{Op::Carry, kindOf(h), h});
        nextTask(nowMs);
        return;
    }
    ++g_job.attempt;
    g_job.sub = 0;
}

// Put one weapon on the body (Kerosene carryOne): landing Keep, then SwapRemove when it found no room.
void stepCarry(const Task& t, uint64_t nowMs) {
    const Ped& p = g_job.ped;
    if (onBody(p, t.weapon)) {
        nextTask(nowMs);
        return;
    }
    if (g_job.sub == 0 || ((g_job.sub == 1) && nowMs - g_job.subMs >= kCarryWaitMs)) {
        const bool swap = g_job.sub == 1;
        if (swap) ldLog("%08X did not fit; replacing one of its kind", t.weapon);
        const char* why = nullptr;
        if (!startGive(p, t.weapon, swap ? kFitSwapRemove : kFitKeep, &why)) {
            ldLog("give %08X refused: %s", t.weapon, why ? why : "?");
        }
        ++g_job.changed;
        ++g_job.sub;
        g_job.subMs = nowMs;
        return;
    }
    if (g_job.sub >= 2 && nowMs - g_job.subMs >= kCarryWaitMs) {
        ++g_job.failed;
        ldLog("the game did not take %08X", t.weapon);
        nextTask(nowMs);
    }
}

uint8_t countCarried() {
    uint8_t n = 0;
    for (uint32_t h : g_job.want) n += onBody(g_job.ped, h) ? 1 : 0;
    return n;
}

void stepFinish(uint64_t nowMs) {
    const Ped& p = g_job.ped;
    for (uint32_t h : g_job.want) fillAmmo(p, h);
    uint32_t hand = 0;
    for (uint32_t h : g_job.want) {
        const uint8_t k = kindOf(h);
        if (k == kLong) { hand = h; break; }
        if (k == kHand && !hand) hand = h;
    }
    if (hand && onBody(p, hand)) WEAPON::SET_CURRENT_PED_WEAPON(p, hand, TRUE, 0, FALSE, FALSE, 0);
    g_job.lastCarried = countCarried();
    ldLog("\"%s\" applied: %u/%zu carried, %d changes, %d not taken (application %d)", presetName(g_job.preset),
          g_job.lastCarried, g_job.want.size(), g_job.changed, g_job.failed, g_job.applications);
    g_job.tasks.clear();
    g_job.at = 0;
    g_job.phase = LoadoutPhase::Watching;
    if (g_job.applications == 1) g_job.watchUntilMs = nowMs + kWatchMs;
    g_job.nextCheckMs = nowMs + kWatchEveryMs;
}

void tickJob(uint64_t nowMs) {
    if (g_job.phase == LoadoutPhase::Idle || g_job.phase == LoadoutPhase::Done || g_job.phase == LoadoutPhase::Failed)
        return;
    const Ped me = PLAYER::PLAYER_PED_ID();
    switch (g_job.phase) {
    case LoadoutPhase::Waiting: {
        if (!playerReady(me)) {
            g_job.readySinceMs = 0;
            if (nowMs - g_job.scheduledMs > kReadyTimeoutMs) finishJob(LoadoutPhase::Failed, "not applied: the player never got control");
            return;
        }
        if (!g_job.readySinceMs) g_job.readySinceMs = nowMs;
        if (nowMs - g_job.readySinceMs < kReadyStableMs) return;
        g_job.ped = me;
        buildWeapons();
        startApplication(nowMs);
        return;
    }
    case LoadoutPhase::Applying: {
        if (me != g_job.ped || !pedUsable(me)) {
            // Character switch / death / reload in the middle: start over once the player is back in control.
            ldLog("player ped changed while applying \"%s\": waiting for control again", presetName(g_job.preset));
            g_job.phase = LoadoutPhase::Waiting;
            g_job.readySinceMs = 0;
            g_job.scheduledMs = nowMs;
            --g_job.applications;
            return;
        }
        if (g_job.at >= g_job.tasks.size()) {
            stepFinish(nowMs);
            return;
        }
        const Task t = g_job.tasks[g_job.at];
        switch (t.op) {
        case Op::ClearKind: stepClear(t, nowMs); break;
        case Op::Carry: stepCarry(t, nowMs); break;
        case Op::Finish: stepFinish(nowMs); break;
        }
        return;
    }
    case LoadoutPhase::Watching: {
        if (nowMs < g_job.nextCheckMs) return;
        g_job.nextCheckMs = nowMs + kWatchEveryMs;
        if (me != g_job.ped || !pedUsable(me)) {
            if (nowMs >= g_job.watchUntilMs) finishJob(LoadoutPhase::Done, "watch over (player ped changed)");
            return;
        }
        g_job.lastCarried = countCarried();
        if (g_job.lastCarried < g_job.want.size()) {
            if (g_job.applications < kMaxApplications) {
                // The mission swapped the inventory (mission inventory) or took weapons: apply once more.
                ldLog("\"%s\": only %u/%zu weapons still carried: applying again", presetName(g_job.preset),
                      g_job.lastCarried, g_job.want.size());
                g_job.phase = LoadoutPhase::Waiting;
                g_job.readySinceMs = 0;
                g_job.scheduledMs = nowMs;
                return;
            }
            if (!g_job.reportedMissing) {
                g_job.reportedMissing = true;
                ldLog("\"%s\": %u/%zu weapons carried after the re-application (the mission keeps its own inventory)",
                      presetName(g_job.preset), g_job.lastCarried, g_job.want.size());
            }
        }
        if (nowMs >= g_job.watchUntilMs) {
            char why[96];
            snprintf(why, sizeof(why), "done: %u/%zu weapons carried after the %llu s watch", g_job.lastCarried,
                     g_job.want.size(), (unsigned long long)(kWatchMs / 1000));
            finishJob(LoadoutPhase::Done, why);
        }
        return;
    }
    default:
        return;
    }
}

}  // namespace

void scheduleLoadout(uint8_t preset) {
    if (preset >= kPresetCount) {
        ldLog("unknown preset %u ignored", preset);
        return;
    }
    AcquireSRWLockExclusive(&g_lock);
    g_reqPending = true;
    g_reqPreset = preset;
    ReleaseSRWLockExclusive(&g_lock);
}

void cancelLoadout() {
    AcquireSRWLockExclusive(&g_lock);
    g_reqPending = true;
    g_reqPreset = 0;
    ReleaseSRWLockExclusive(&g_lock);
}

void tickLoadoutOnScriptFiber(double /*dt*/) {
    const uint64_t nowMs = GetTickCount64();
    bool req = false;
    uint8_t preset = 0;
    AcquireSRWLockExclusive(&g_lock);
    req = g_reqPending;
    preset = g_reqPreset;
    g_reqPending = false;
    ReleaseSRWLockExclusive(&g_lock);

    if (req) {
        const bool running = g_job.phase == LoadoutPhase::Waiting || g_job.phase == LoadoutPhase::Applying ||
                             g_job.phase == LoadoutPhase::Watching;
        if (preset == 0) {
            if (running) finishJob(LoadoutPhase::Idle, "cancelled");
            g_job = Job{};
        } else if (running && preset == g_job.preset) {
            // Same preset again (checkpoint confirmation seen twice): the running job covers it.
        } else if (!imageOk()) {
            g_job = Job{};
            g_job.preset = preset;
            g_job.phase = LoadoutPhase::Failed;
        } else {
            if (running) ldLog("\"%s\" replaced by \"%s\"", presetName(g_job.preset), presetName(preset));
            g_job = Job{};
            g_job.preset = preset;
            g_job.phase = LoadoutPhase::Waiting;
            g_job.scheduledMs = nowMs;
            ldLog("\"%s\" scheduled: applied once the player is in control", presetName(preset));
        }
        publishStatus();
    }
    if (g_imageState > 0) {
        if (!g_held.empty()) pollHeldTasks(nowMs);
        const LoadoutPhase before = g_job.phase;
        tickJob(nowMs);
        if (g_job.phase != before || g_job.phase == LoadoutPhase::Applying || g_job.phase == LoadoutPhase::Watching)
            publishStatus();
    }
}

LoadoutStatus getLoadoutStatus() {
    AcquireSRWLockShared(&g_lock);
    const LoadoutStatus s = g_status;
    ReleaseSRWLockShared(&g_lock);
    return s;
}

#else  // DEARDIARY_CP_SPLICER_ONLY: portable build, no game

void scheduleLoadout(uint8_t) {}
void tickLoadoutOnScriptFiber(double) {}
void cancelLoadout() {}
LoadoutStatus getLoadoutStatus() { return LoadoutStatus{}; }

#endif  // DEARDIARY_CP_SPLICER_ONLY

}  // namespace deardiary_loadout
