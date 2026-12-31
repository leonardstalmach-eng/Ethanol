// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 githmagl - Dear Diary, https://github.com/githmagl/dear-diary (additional terms: NOTICE.md)
// Dear Diary — Production mission checkpoint interceptor & live tracker (build 1794606036).
//
// Public API of src/dear_diary_checkpoint.cpp (namespace deardiary_cp):
//   - installLaunchHook / uninstallLaunchHook: swap the RAGE 9 launch-by-hash function pointer
//     (deardiary_rva::kLaunchByHashPtrRva) with an interceptor that splices an armed checkpoint
//     (0x08D17348::0x6894 entry) into the 0x2AF7 launch envelope of the target mission.
//     installLaunchHook is thread safe (any thread) and never touches script bytecode;
//     uninstallLaunchHook restores every native patch (slot, ScriptThreadStart calls, kill veto calls).
//   - ensureReplayPatchOnScriptThread / hasIrreversibleBytecodePatch: native Mission Replay bytecode patch
//     (script thread only) and whether the module had to be pinned for it.
//   - setArmedCheckpoint / getArmedCheckpoint / consumeJustDisarmedOnInject: arming state.
//   - pollOnScriptFiber: call from the script fiber (~5 Hz) to track the active mission, its live
//     checkpoint and the freeroam trigger position; returns a CpEvent on each new stable checkpoint.
//   - getRuntimeInfo: thread-safe snapshot for UI.
//   - runSplicerSelfTests: byte-exact self-tests of the 0x2AF7 parser/splicer (run by installLaunchHook).
//   - v3.1: Story Resume vs Replay sandbox, Lucia / Jason selector and loadout per armed run (ArmedSpec
//     tail fields, tickReplayLaunch, the design notes); loadout itself: dear_diary_loadout.h.
//
// NOTE: dear_diary.cpp aggregate-initialises ArmedSpec positionally: new fields go at the end only.
#pragma once

#include <cstdint>
#include <string>

namespace deardiary_cp {

// Character selector of an armed run and of the catalog (ArmedSpec::charChoice / missionDefaultChar).
constexpr uint8_t kCharChoiceAuto = 0;   // charChoice: use the mission default; missionDefaultChar: any / unknown
constexpr uint8_t kCharChoiceLucia = 1;
constexpr uint8_t kCharChoiceJason = 2;
constexpr uint32_t kCharJason = 0x072B3FF4u;  // joaat("player_jason") (VI_GET_PLAYER_CHARACTER_HASH)
constexpr uint32_t kCharLucia = 0xD058819Fu;  // joaat("player_lucia")

// Character a run must use: charChoice Lucia / Jason wins; Auto takes missionDefaultChar; 0 = do not force
// (keep the session's character in Story Resume, the save's / a random one after a Replay reload).
constexpr uint32_t resolveCharacter(uint8_t charChoice, uint8_t missionDefaultChar) {
    return charChoice == kCharChoiceLucia   ? kCharLucia
           : charChoice == kCharChoiceJason ? kCharJason
           : missionDefaultChar == kCharChoiceLucia ? kCharLucia
           : missionDefaultChar == kCharChoiceJason ? kCharJason
                                                    : 0u;
}
inline const char* characterName(uint32_t characterHash) {
    return characterHash == kCharLucia ? "Lucia" : characterHash == kCharJason ? "Jason" : characterHash ? "?" : "-";
}

struct ArmedSpec {
    bool active = false;
    uint32_t missionScript = 0;   // script hash of the target mission (0 matches nothing unless matchAnyMission)
    uint32_t checkpointHash = 0;
    int32_t ord = 0;
    // Trigger position of the armed checkpoint (armed_checkpoint.txt). When the armed mission is
    // restored it becomes the mission's trigger position: positions seen after the restore are the
    // checkpoint's, not the trigger's.
    bool hasTriggerPos = false;
    float tx = 0.f, ty = 0.f, tz = 0.f, theading = 0.f;
    // Explicit wildcard: with missionScript == 0 the checkpoint is spliced into any primary mission launch
    // (parent RPC 0x37FB, not a freeroam system script). Without it an empty / unparsable mission script
    // never matches (an "ARMED" line without a script must not hit the next unrelated mission).
    bool matchAnyMission = false;
    // ---- v3.1: run mode, character, loadout. Defaults = old behaviour.
    // false: Replay sandbox (request dictionary 0xECF98670 = true: reload of the most recent save, fake save
    //        service, back to the starting save at the end).
    // true:  Story Resume (0xECF98670 = false): the hub launches the mission with func_2dce66 in the live
    //        session, no reload; character, romance, inventory and money stay the session's, real autosave.
    bool storyResume = false;
    uint8_t charChoice = kCharChoiceAuto;          // kCharChoiceAuto / Lucia / Jason
    uint8_t missionDefaultChar = kCharChoiceAuto;  // from the catalog: 0 any / unknown, 1 Lucia, 2 Jason
    uint8_t loadoutPreset = 0;                     // deardiary_loadout::LoadoutPreset (0 = Vanilla, untouched)
};

struct CpEvent {
    bool valid = false;
    bool wasRestored = false;
    uint32_t missionScript = 0;
    uint32_t missionTid = 0;
    uint32_t checkpointHash = 0;
    int32_t ord = 0;
    std::string scene;
    bool hasTriggerPos = false;
    float tx = 0.f, ty = 0.f, tz = 0.f, theading = 0.f;
};

struct RuntimeInfo {
    bool hookInstalled = false;
    bool armed = false;
    uint32_t armedMission = 0;
    uint32_t armedCheckpoint = 0;
    int32_t armedOrd = 0;
    uint32_t activeMissionScript = 0;
    uint32_t activeMissionTid = 0;
    uint32_t liveCheckpoint = 0;
    int32_t liveOrd = 0;
    std::string liveScene;
    bool hasTriggerPos = false;
    float tx = 0.f, ty = 0.f, tz = 0.f, theading = 0.f;
    uint32_t lastRestoredMission = 0;
    uint32_t lastRestoredCp = 0;
    // v3.1
    uint32_t playerCharacter = 0;     // VI_GET_PLAYER_CHARACTER_HASH, refreshed by pollOnScriptFiber (0 = unknown)
    bool requestPending = false;      // a native request (Replay or Story Resume) is in flight
    bool requestStoryResume = false;  // ... in Story Resume mode
    uint32_t requestCharacter = 0;    // ... and the character it forces (0 = none)
};

// Thread safe (worker thread, UI / script fiber). Installs the launch-slot interceptor and the
// ScriptThreadStart redirect; never patches script bytecode (see ensureReplayPatchOnScriptThread).
bool installLaunchHook(uint64_t gameBase);
// Restores the launch slot, both redirected `call ScriptThreadStart` sites and the TERMINATE_THREAD /
// _REQUEST_THREAD_EXIT handler calls (their stubs are retargeted to the game functions, so a thread that
// is already on its way through one lands in game code). Idempotent: safe to call even when
// installLaunchHook never fully succeeded. The replay bytecode patch is not reverted (a script thread may
// hold frames inside it): when hasIrreversibleBytecodePatch() the module is pinned instead.
void uninstallLaunchHook();
// Native Mission Replay: applies the bytecode patch of the resident hub / main programs. Call from the
// script fiber only (the VM decodes that bytecode on this thread); pollOnScriptFiber already calls it.
// Throttled internally (cheap when the patch is in place or refused).
void ensureReplayPatchOnScriptThread(uint64_t gameBase);
// True once script bytecode in RAM references code of this module (bridge native of the replay patch).
// From then on the module is pinned (GetModuleHandleExW PIN): a Kerosene hot reload (Insert) cannot unmap it.
bool hasIrreversibleBytecodePatch();
void setArmedCheckpoint(const ArmedSpec& spec);
ArmedSpec getArmedCheckpoint();
bool consumeJustDisarmedOnInject();
CpEvent pollOnScriptFiber(uint64_t gameBase, bool inRealGameplay, float px, float py, float pz, float headingRad);
RuntimeInfo getRuntimeInfo(uint64_t gameBase);

// Direct mission start (no trigger, experimental): streams the mission script in and redirects the
// story hub's relaunch of the terminated activity script 8A6A62BF (the only donor: core freeroam scripts
// are never terminated) to it, so the launch carries hub-owned
// arguments and goes through the interceptor (armed checkpoint spliced as in a native launch). The
// redirected mission is kept alive by a kill veto (see terminateScriptThread) and its args are pinned.
// Call from the script fiber until Launched / Failed. Do not save during a mission started this way:
// the hub instance belongs to the redirected activity.
enum class DirectLaunchState { Pending, Launched, Failed };
struct DirectLaunchStatus {
    DirectLaunchState state = DirectLaunchState::Pending;
    uint32_t tid = 0;
    std::string detail;
};
DirectLaunchStatus tickDirectLaunch(uint64_t gameBase, uint32_t missionScript, uint32_t checkpointHash);
// Releases the streaming reference once the launched mission thread is gone (call periodically).
void finishDirectLaunch(uint64_t gameBase);

// Native Mission Replay: the hub class that received the
// removed "Replay mission" menu requests (17CA1D94 entry 1182) is revived by a bytecode patch applied when
// the main script launches (the main init creates it). This posts {accepted, joaat(mission id)} on its
// UI channel; the revived receiver confirms without dialog and the game's own replay pipeline reloads the
// most recent save and launches the mission through the launch hook, which splices the armed checkpoint
// (the armed state lives on disk and in RAM, both survive the reload). Only a launch that follows the
// replay reload (main relaunch or replay activity validated) counts: an earlier launch of the mission
// (hub retry of the running instance) is neither reported nor spliced. Call from the script fiber until
// Launched / Failed.
enum class ReplayLaunchState { Pending, Launched, Failed };
struct ReplayLaunchStatus {
    ReplayLaunchState state = ReplayLaunchState::Pending;
    bool handedToHub = false;  // Pending: the hub accepted the request and waits for the current activity to end
    uint32_t tid = 0;
    std::string detail;
    // v3.1
    bool storyResume = false;  // mode of this request (snapshot of the armed spec when it was posted)
    uint32_t character = 0;    // character forced for this request (0 = none)
};
// Mode, character and loadout of the request come from the armed spec of missionScript at the moment the
// request is posted (getArmedCheckpoint(): the splice disarms it later, the request keeps its snapshot):
//  - Replay sandbox (storyResume false): as before. With a character to force, the main init of the
//    Replay reload is patched to start with it (5B5EEFFE 04BD2C / 04BD43), restored right after.
//  - Story Resume (storyResume true): before posting, the player switches to the requested character in
//    the live session (CHANGE_PLAYER_PED 0x0AB768C90340657C, a few frames); then the builder flags are
//    written (08D17348 681920 / 68198A push_0) and put back as soon as the hub has read the dictionary.
//    The 898283EB activation rule is not overridden: a mission the story cannot start fails the request.
// Both modes: the activity is registered at 2DD995, the checkpoint is spliced into the launch, and once
// the restored checkpoint is confirmed (pollOnScriptFiber) the loadout preset of the run is scheduled.
// The mission is already finished in the live session: a Story Resume request runs as a Replay (the story cannot start
// it again, and must not record it twice).
void setStoryMissionDone(bool done);
ReplayLaunchStatus tickReplayLaunch(uint64_t gameBase, uint32_t missionScript, uint32_t missionIdHash);

// Thread id of the live script thread running scriptHash (0 = none).
uint32_t findScriptThread(uint64_t gameBase, uint32_t scriptHash);

// SCRIPT::TERMINATE_THREAD from Dear Diary itself (script fiber). A mission started by
// tickDirectLaunch is protected by a kill veto: TERMINATE_THREAD on its tid from another script thread
// (the donor's hub launcher once the checkpoint restore leaves the donor's area) is dropped while it
// runs. The mission ending itself, kills made through this function (on the calling OS thread only) and
// kills whose calling script thread cannot be identified are not vetoed.
void terminateScriptThread(uint32_t tid);

// Byte-exact self-tests of the 0x2AF7 envelope parser / checkpoint splicer:
//   2->3 entries (208 -> 324 bytes), 3->4 entries, 0->1 entries, in-place patch of an existing
//   0x6894 entry (idempotent, size unchanged), replacement of a non-canonical 0x6894 blob,
//   round-trip through inspect2AF7 and rejection of malformed envelopes.
// Returns true when every case passes; failures are logged with the case name.
bool runSplicerSelfTests();

}  // namespace deardiary_cp
