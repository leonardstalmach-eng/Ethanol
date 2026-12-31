// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 githmagl - Dear Diary, https://github.com/githmagl/dear-diary (additional terms: NOTICE.md)
// Dear Diary — 100% standalone cross-platform Kerosene addon (DearDiary.asi)
//
// Everything runs in-process: no Python daemon, no KDE portal, no diary_cmd.req / notify.txt /
// live_pos.txt / unpause_for_shot.req. Works the same on Windows, Linux/Proton and Steam Deck.
//   * deardiary_storage::Storage (dear_diary_storage.cpp): save Vault, 14-slot vanilla pagination,
//     IT/EN semantic search, stars, labels, autosave rotation, mission checkpoints (P0-1 / P0-2 safe),
//     missions catalogue for "Replay Missioni" (getCatalogMissions / armCatalogMission).
//   * deardiary_capture (dear_diary_capture.cpp): zero-flash screenshots from the D3D12 Present hook (BitBlt
//     fallback), pre-pause frame kept in VRAM/RAM so a manual save never needs to close the pause menu.
//   * deardiary_cp (dear_diary_checkpoint.cpp): mission checkpoint interceptor & live tracker, native Replay /
//     Story Resume requests, Lucia / Jason selector; deardiary_loadout: weapon presets after a restore.
//   * deardiary_replay_ui (dear_diary_replay_ui.cpp): "Replay Missioni" in Pausa > Partita, via UiEventMgr::Post + RBF factory detours.
//
// Everything the player does lives in the vanilla pause menu (Pausa > Partita):
//   1. Save/Load Screen Overlay: screenshot, Leonida minimap with live pin, landmark, time, star/quicksave
//      badges, checkpoint banner, active filter and page bar over GTA VI's Save/Load screen (GDI+ layered
//      window, 16:9 and 16:10 / Steam Deck 1280x800 aware), with search bar (F3 or Ctrl+F), label editor (F7)
//      and clickable pager; PgUp / PgDn or pad LB / RB = pages, Y = search, F1 / LS = star, F6 / pad X = cycle
//      checkpoint.
//   2. Display-Only Slot Title Enrichment (RAM only): "★ [CP #N] / [QS] / (Auto)" prefix + " - <Place>".
//   3. Auto-Open Save Screen on Empty Slot (first "New Save" slot focused).
//   4. Vanilla-Compatible Multi-Page Browsing: 14-slot pages swapped in/out of SARC0000..SARC0013 (SARC0014
//      stays empty for "New Save"), 100% vanilla save compatibility.
//   5. QuickSave Hotkey (default F2: F2 / F3 / F1 / Off) during gameplay (MISC::_QUEUE_SAVEGAME_OPERATION).
//   6. Mission Checkpoints: auto-recorded, replayed from "Replay Missioni" (Replay sandbox or Story Resume,
//      character, loadout) or cycled per slot in Save/Load.
//   7. Optional save notification toast (in RAM, straight from the storage call that produced it).
// F4 > Dear Diary (Kerosene) only holds settings and status (Capture Backend, Active Hooks, counts, page,
// armed checkpoint, Reload; Checkpoint Lab with DEARDIARY_ENABLE_LAB).
//
// Threading:
//   * Kerosene UI fiber (onTick, menu callbacks): never touches the disk. Storage commands are queued
//     (postOp) and toasts come back through an in-RAM queue drained by onTick.
//   * Worker thread: owns the storage (poll every ~350 ms, queued commands), the live frame and the D3D12
//     hook install, the overlay window, the Replay Missioni screen (its windows / input thread are torn down
//     at the end of the worker) and the snapshot sync (g_syncLock, P1-13). It never patches script bytecode
//     (P1-8).
//   * Teardown runs in kerosene_addon_shutdown (no loader lock); DllMain(DETACH) never waits (P0-3).
//
// Build flags:
//   DEARDIARY_ENABLE_LAB  compiles the "Checkpoint Lab (R&D)" page, its GC RootMgr capture hooks and
//                         auto-capture. Leave it undefined for production builds (clean user menu,
//                         no Lab hooks installed).
#define NOMINMAX
#include "kerosene_addon.h"
#include "natives.h"
#include "dear_diary_capture.h"
#include "dear_diary_checkpoint.h"
#include "dear_diary_loadout.h"
#include "dear_diary_phrases.h"
#include "dear_diary_platform.h"
#include "dear_diary_replay_ui.h"
#include "dear_diary_rva.h"
#include "dear_diary_storage.h"
#include "dear_diary_txd.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <deque>
#include <filesystem>
#include <functional>
#include <limits>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

namespace savediary_overlay {
// Keep CardData and the hit-test interface byte-identical with the copy in dear_diary_overlay.cpp.
struct CardData {
    bool visible = false;
    bool english = false;
    bool isExistingSlot = false;
    bool hasEntry = false;
    bool hasPos = false;
    bool isAutosave = false;
    bool isQuicksave = false;
    bool starred = false;
    int slotNum = -1;
    std::wstring headerLeft;   // e.g. L"Tasche Buckate (14%)"
    std::wstring headerRight;  // e.g. L"2026-12-08 20:53"
    std::wstring placeTitle;   // e.g. L"Jason's House"
    std::wstring zoneLine;     // e.g. L"Key Lento  •  Towns"
    std::wstring distLine;     // e.g. L"A 12 m dal punto"
    std::wstring stateLine;    // e.g. L"Ore 08:03  •  A piedi"
    std::wstring coordsLine;   // e.g. L"X -2355   Y -5519   Z 6"
    std::wstring pageFooter;   // key hints (interactive) or L"Pagina 1 di 3"
    std::wstring filterBanner; // optional temporary notice OR (non-interactive) active search / starred-only filter
    std::wstring checkpointBanner;  // optional checkpoint state of THIS slot (armed / available)
    int checkpointBannerKind = 0;   // 0 = none, 1 = checkpoints available, 2 = checkpoint armed
    std::wstring cpBadge;           // e.g. L"Checkpoint 3" drawn on the screenshot corner (armed preview)
    std::wstring baseSaveLine;      // e.g. L"Partita di origine · Missione (14%)" (armed preview)
    bool showingArmedCp = false;    // shot / pin / texts describe the armed checkpoint, not the base save
    std::wstring shotPath;     // full Windows path to 960x540 JPEG
    std::wstring mapPath;      // full Windows path to leonida_map.jpg
    float posX = 0.f;
    float posY = 0.f;
    float mapMinX = -6000.f;
    float mapMaxX = 6000.f;
    float mapMinY = -7500.f;
    float mapMaxY = 6500.f;
    std::wstring customLabel;       // user label of the selected save (index.txt col 20), "" = none
    std::wstring activeMissions;    // missions activatable from the selected save (col 21), "" = none
    bool interactive = false;       // draw (and publish for hit-testing) search bar, label button, pager
    bool canEditLabel = false;      // the selected slot has a Dear Diary entry to label
    int inputMode = 0;              // 0 = none, 1 = typing in the search bar, 2 = editing the slot label
    std::wstring inputText;         // text being typed (inputMode != 0)
    bool caretOn = false;           // blinking caret phase
    int hoverHit = 0;               // packed hit id under the mouse (hover highlight)
    std::wstring searchQuery;       // active filter query, "" = none
    bool starredOnly = false;       // ★ filter active
    int page = 1;
    int totalPages = 1;
    int totalMatching = 0;
};

enum HitKind : int {
    kHitNone = 0,       // outside the card
    kHitCard = 1,       // card background (no control)
    kHitSearch = 2,     // search field
    kHitStarOnly = 3,   // ★ starred-only filter button
    kHitClear = 4,      // ✕ clear search / filter button
    kHitEditLabel = 5,  // "Etichetta" button / label field
    kHitPagePrev = 6,
    kHitPageNext = 7,
    kHitPageNum = 8,    // value = page number
};
constexpr int hitPack(int kind, int value) { return (kind & 0xFF) | (value << 8); }
constexpr int hitKindOf(int packed) { return packed & 0xFF; }
constexpr int hitValueOf(int packed) { return packed >> 8; }
void update(const CardData& d);
void destroy();  // idempotent: window (owner thread), UnregisterClassW, image cache, GDI+
int hitTest(int screenX, int screenY);  // packed hit id, kHitNone outside the card (any thread)
void makeThreadDpiAware();  // P2-22: per-monitor V2 for the calling thread (no-op where unsupported)
}  // namespace savediary_overlay

#ifdef DEARDIARY_ENABLE_LAB
namespace deardiary_lab {
struct LiveStatus {
    uint8_t missionFlag = 0;
    int32_t checkpointVal = 0;
    int activeThreads = 0;
    uint64_t gcNursery = 0;
    uint64_t gcTenured = 0;
    uint64_t gcRootMgr = 0;
    uint32_t staticRootCount = 0;
    int snapshotCount = 0;
};
LiveStatus queryStatus(uint64_t gameBase, uint64_t gcRootMgr);
std::string captureSnapshot(uint64_t gameBase, uint64_t gcRootMgr, const std::wstring& diaryDir,
                            const char* tag, float px, float py, float pz);
void resetBaseline();
}  // namespace deardiary_lab
#endif  // DEARDIARY_ENABLE_LAB

#define DEARDIARY_VERSION "3.8.3-ethanol"  // also in pengvin/mod.toml

namespace {

constexpr const char* kVersion = DEARDIARY_VERSION;


using deardiary_rva::kGameBuild1021;
constexpr int32_t kModeSave = 0;  // verified from ViceHook.log: Load had mode=1 with 0 empty rows
constexpr int32_t kModeLoad = 1;

struct Entry {
    std::string id;
    std::string timestamp;
    std::string slot;
    std::string ver;
    std::string mission;
    std::string pct;
    bool hasPos = false;
    Vector3 pos = {};
    float heading = 0.f;
    std::string region;
    std::string district;
    std::string place;
    std::string distStr;
    int inVehicle = 0;
    std::string clockStr;
    std::string shotRel;
    bool starred = false;
    std::string kind;  // manual | quicksave | autosave | snapshot
    std::string customLabel;     // index.txt col 20: user label (SET_LABEL), "" = none
    std::string activeMissions;  // index.txt col 21: missions activatable from this save, ", "-separated
};

struct PageInfo {
    int page = 1;
    int totalPages = 1;
    int totalMatching = 0;
    int autosaveKeep = 5;
    bool onlyStarred = false;
    std::string filterQuery;
    bool savesRootFound = false;
    deardiary_storage::SavesRootStatus savesRootStatus = deardiary_storage::SavesRootStatus::Missing;
    std::string savesRootHow;
    int ambiguousCount = 0;
    bool crashRecoveryPending = false;
    std::string crashRecoveryBackupId;
    std::string crashRecoveryReason;
    std::string crashRecoveryLabel;
    int safetyBackupCount = 0;
    std::string latestSafetyBackupId;
    std::string latestSafetyBackupLabel;
    std::string latestSafetyBackupTime;
};

struct SlotTitleMeta {
    std::string placeUtf8;
    std::string kind;
    std::string placeOnlyUtf8;  // fallback when "Place (District)" doesn't fit the title budget
    std::string customLabel;    // user label: replaces the mission name in the RAM title
    bool starred = false;
    bool armedCp = false;
    int armedCpOrd = 0;
    int attachedCpCount = 0;
    int latestCpOrd = 0;
};

struct CheckpointEntry {
    std::string id;
    std::string timestamp;
    std::string missionScriptStr;
    std::string checkpointStr;
    uint32_t missionScript = 0;
    uint32_t checkpointHash = 0;
    int ord = 1;
    std::string scene;
    std::string baseSaveId;
    std::string baseSlotNow;
    std::string missionName;
    std::string pct;
    bool hasPos = false;
    Vector3 pos = {};
    float heading = 0.f;
    bool hasTriggerPos = false;
    Vector3 triggerPos = {};
    float triggerHeading = 0.f;
    std::string place;
    std::string district;
    std::string clockStr;
    std::string shotRel;
    bool starred = false;
    bool manualQs = false;
};

struct ArmedCheckpointUi {
    bool active = false;
    std::string id;
    uint32_t missionScript = 0;
    uint32_t checkpointHash = 0;
    int ord = 1;
    std::string baseSaveId;
    std::string mountedSlot;
    bool hasTriggerPos = false;
    Vector3 triggerPos = {};
    float triggerHeading = 0.f;
    std::string missionName;
    std::string scene;
    bool autoWarp = true;
    bool directLaunch = false;  // start the mission straight away (no trigger warp)
    // Native Mission Replay (field 15 "replay", field 16 = content database ID in hex, see
    // AUTO_MISSION_START_PIPELINE §4.3): start through the game's replay pipeline (revived hub class 1182).
    bool replayLaunch = false;
    uint32_t replayMissionId = 0;
};

struct MapBounds {
    bool loaded = false;
    float minX = -6000.f;
    float maxX = 6000.f;
    float minY = -7500.f;
    float maxY = 6500.f;
};

HMODULE g_selfMod = nullptr;
const KeroseneApiV1* g_api = nullptr;
KeroMenu g_mainPage = 0;
#ifdef DEARDIARY_ENABLE_LAB
KeroMenu g_labPage = 0;
#endif
int32_t g_cleanSub = 0;
bool g_standaloneScriptReg = false;

// Settings (persisted by Kerosene via item_set_saved)
std::atomic<bool> g_optOverlay{true};
std::atomic<bool> g_optTitles{true};
std::atomic<bool> g_optLiveShot{true};  // pre-pause live frame for manual saves (RAM only)
std::atomic<bool> g_optAutoEmptySlot{true};
std::atomic<bool> g_optToast{true};
std::atomic<bool> g_optAutoCheckpoints{true};
std::atomic<bool> g_optAutoWarpTrigger{true};
std::atomic<bool> g_optDirectStart{false};  // experimental: cold mission start through a hub relaunch
std::atomic<bool> g_optGamepad{true};
#ifdef DEARDIARY_ENABLE_LAB
std::atomic<bool> g_optLabAutoCapture{false};
#endif
std::atomic<int> g_optQuickSaveKey{0};  // 0=F2, 1=F3, 2=F1, 3=Off
std::atomic<int> g_optLang{0};          // 0=Auto (OS), 1=English, 2=Italiano
std::atomic<bool> g_optShowAllMissions{false};  // false = spoiler-free (completed + recorded CPs only)

// Mission completion state: native 0x1F246A04BDDA99AE(contentHash, 7) is queried ONLY on the script thread
// (never during Pause open or from the worker), cached here for Replay Missioni and Save active-mission filtering.
constexpr uint64_t kNativeGetMissionFlag = 0x1F246A04BDDA99AEull;
constexpr int kMissionFlagCompleted = 7;
struct CompletionQuery {
    uint32_t scriptHash = 0;
    std::vector<uint32_t> contentIds;
    std::string titleItLower;
    std::string titleEnLower;
    bool vaultCompleted = false;
};
SRWLOCK g_completionLock = SRWLOCK_INIT;
std::vector<CompletionQuery> g_completionQueries;
uint64_t g_completionQueryGen = 0;
bool g_liveCompletionChecked = false;
bool g_liveCompletionReadable = false;
std::set<uint32_t> g_liveCompletedScripts;
std::set<std::string> g_allowedActiveMissionTitles;

void rebuildAllowedActiveTitlesLocked() {
    g_allowedActiveMissionTitles.clear();
    for (const CompletionQuery& q : g_completionQueries) {
        if (!q.vaultCompleted && !g_liveCompletedScripts.count(q.scriptHash)) continue;
        if (!q.titleItLower.empty()) g_allowedActiveMissionTitles.insert(q.titleItLower);
        if (!q.titleEnLower.empty()) g_allowedActiveMissionTitles.insert(q.titleEnLower);
    }
}

void refreshCompletionQueries(const std::vector<deardiary_storage::CatalogMissionItem>& cat) {
    std::vector<CompletionQuery> qs;
    qs.reserve(cat.size());
    for (const auto& m : cat) {
        if (!m.scriptHash) continue;
        CompletionQuery q;
        q.scriptHash = m.scriptHash;
        q.contentIds = m.completionIds;
        q.titleItLower = deardiary_storage::detail::lowerUtf8(m.titleIt);
        q.titleEnLower = deardiary_storage::detail::lowerUtf8(m.titleEn);
        q.vaultCompleted = m.vaultCompleted;
        qs.push_back(std::move(q));
    }
    AcquireSRWLockExclusive(&g_completionLock);
    g_completionQueries = std::move(qs);
    ++g_completionQueryGen;
    rebuildAllowedActiveTitlesLocked();
    ReleaseSRWLockExclusive(&g_completionLock);
}

std::string filterActiveMissionsForUi(const std::string& raw) {
    if (raw.empty() || g_optShowAllMissions.load(std::memory_order_acquire)) return raw;
    AcquireSRWLockShared(&g_completionLock);
    const std::set<std::string> allowed = g_allowedActiveMissionTitles;
    ReleaseSRWLockShared(&g_completionLock);
    return deardiary_replay_ui::model::filterActiveMissions(raw, allowed);
}

deardiary_replay_ui::CompletionSnapshot provideMissionCompletion() {
    deardiary_replay_ui::CompletionSnapshot snap;
    AcquireSRWLockShared(&g_completionLock);
    snap.readable = g_liveCompletionReadable;
    snap.completedScripts = g_liveCompletedScripts;
    ReleaseSRWLockShared(&g_completionLock);
    return snap;
}

bool isEnglishUi() {
    const int mode = g_optLang.load(std::memory_order_relaxed);
    if (mode == 1) return true;
    if (mode == 2) return false;
#if defined(DEARDIARY_PENGVIN)
    return ddp::systemLanguageIsEnglish();
#elif defined(_WIN32)
    char buf[32] = {};
    if (GetEnvironmentVariableA("DEARDIARY_LANG", buf, sizeof(buf)) > 0) {
        if (buf[0] == 'e' || buf[0] == 'E') return true;
        if (buf[0] == 'i' || buf[0] == 'I') return false;
    }
    return (GetUserDefaultUILanguage() & 0xFF) != LANG_ITALIAN;
#else
    return false;
#endif
}

// Every message for the player goes through here, in the language of the interface.
void notifyUser(const std::string& msg) {
    if (g_api) g_api->notify(g_api->context, isEnglishUi() ? dd_phrases::toEnglish(msg).c_str() : msg.c_str());
}
std::atomic<bool> g_cleanMode{false};
std::atomic<bool> g_menuOpen{false};

// Shared diary state (workerThread + Kerosene UI fiber + save-enum I/O thread)
SRWLOCK g_dataLock = SRWLOCK_INIT;
std::vector<Entry> g_entries;
std::unordered_map<std::string, size_t> g_entryById;
std::unordered_map<std::string, std::string> g_mountedSlotToId;
std::unordered_map<std::string, SlotTitleMeta> g_slotMeta;
std::vector<CheckpointEntry> g_checkpoints;
ArmedCheckpointUi g_armedUi;
std::string g_recentlyConsumedArmedId;
uint64_t g_recentlyConsumedUntilMs = 0;
PageInfo g_pageInfo;
MapBounds g_mapBounds;

// Temporary overlay status banner (protected by g_bannerLock)
SRWLOCK g_bannerLock = SRWLOCK_INIT;
std::wstring g_tempBanner;
uint64_t g_tempBannerUntilMs = 0;

// Auto-warp & checkpoint runtime polling state (UI / script fiber)
struct WarpState {
    bool active = false;
    bool initialized = false;
    Vector3 targetPos = {};
    float targetHeading = 0.f;
    int ord = 1;
    uint32_t cpHash = 0;
    double elapsedSec = 0.0;
};
WarpState g_warpState;
std::atomic<bool> g_warpRequested{false};
std::atomic<bool> g_sawNonGameplaySinceArm{true};
std::string g_lastArmedIdForWarp;
bool g_autoWarpDoneForArmed = false;
bool g_directLaunchActive = false;
// Native Mission Replay attempt (armed line field 15 "replay"): one attempt per armed id.
struct ReplayAttempt {
    bool active = false;
    std::string id;
    uint32_t script = 0;
    uint32_t missionId = 0;
    std::string doneId;
    bool jump = false;      // posted inside a replay session of the same mission
    bool stopped = false;   // jump: the running mission has been failed (player killed)
} g_replayAttempt;
std::atomic<bool> g_resetReplayDone{false};
// Mission started by the native replay and still running. Inside a replay session the game does not
// relaunch a terminated mission: the replay ends and the save is reloaded. A checkpoint jump inside the
// session therefore posts a new replay request instead (one reload, the interceptor splices the new
// checkpoint into the relaunch). The hub keeps the request until the running activity ends. Terminating the
// mission thread ends the session as well (save reload, the request is dropped); a mission failure does
// not: once the hub has accepted the request the player is killed, the mission fails through its own
// flow and the pending replay reloads it at the new checkpoint.
struct ReplaySession {
    uint32_t script = 0;
    uint32_t missionId = 0;
    double goneSinceSec = -1.0;
} g_replaySession;
// Armed mission already running when armed: its thread is terminated so that the story hub relaunches
// it (native retry path) and the interceptor splices the armed checkpoint into the relaunch.
struct HubRelaunch {
    std::string armedId;   // armed checkpoint this relaunch was attempted for (one attempt per arm)
    uint32_t script = 0;
    double atSec = -1.0;
    bool waiting = false;
} g_hubRelaunch;
// A direct launch whose mission thread ends before the armed checkpoint is confirmed (the mission only
// staged its start, e.g. moved the player to the meeting point and handed over to its native
// pre-trigger) re-arms the checkpoint, so the native launch that follows still starts there.
struct DirectRearm {
    bool watching = false;
    std::string id;           // armed checkpoint of the direct launch (re-armed through the storage)
    uint32_t script = 0;
    double startSec = 0.0;
    bool sawThread = false;
    double goneSinceSec = -1.0;
    double warpAtSec = -1.0;  // after the re-arm: walk-in warp to the recorded trigger
    std::string suppressId;   // armed id re-armed this way: no second direct launch for it
} g_directRearm;
double g_realGameplayStableSec = 0.0;
double g_lastCpFiberPollSec = -10.0;
double g_lastReplayWaitLogSec = -10.0;
double g_idlePoseSinceSec = -1.0;       // armed request held by the pose shown after a load
std::string g_idlePoseToastId;          // armed id already told about it
int g_idlePoseFlyIns = 0;               // city shots already shown by this load (they end with a fade)

// ---- Standalone storage + capture backend (worker thread) ----
deardiary_storage::Storage g_storage;
SRWLOCK g_backendLock = SRWLOCK_INIT;          // init / shutdown of storage + capture
std::atomic<bool> g_backendReady{false};
// P1-13: one sync at a time, held for the whole sequence snapshot read -> swap -> setArmedCheckpoint
SRWLOCK g_syncLock = SRWLOCK_INIT;
uint64_t g_appliedRev = 0;                     // storage revision mirrored in g_entries & co (g_syncLock)

// Storage commands from the UI fiber / hook thread, executed in order by the worker (never on the fiber)
using StorageOp = std::function<std::string(deardiary_storage::Storage&)>;
struct PendingOp {
    StorageOp fn;
    bool banner = false;  // also show the resulting toast on the Save/Load card
};
SRWLOCK g_opLock = SRWLOCK_INIT;
std::deque<PendingOp> g_ops;
constexpr size_t kMaxPendingOps = 256;

// Toasts produced by the worker, shown by onTick (in RAM: no notify.txt, P2-16)
SRWLOCK g_toastLock = SRWLOCK_INIT;
std::deque<std::string> g_toasts;
constexpr size_t kMaxPendingToasts = 16;

// Live player snapshot (written on UI fiber, read on workerThread: overlay, storage poll, live frame).
// Never written to disk (P2-24).
SRWLOCK g_liveLock = SRWLOCK_INIT;
Vector3 g_livePlayerPos = {};
bool g_liveHasPos = false;
int g_liveInVeh = 0;
float g_liveHeading = 0.f;
bool g_liveInWorld = false;
std::string g_liveClock;

// Heartbeat incremented every UI fiber tick (freezes while paused / main menu)
std::atomic<uint64_t> g_uiTickSeq{0};
// Last script-fiber view of the screen (tickCheckpointRuntime): a heartbeat that stops while the last tick saw
// the gameplay camera (no loading screen) means the pause menu froze the fiber, not a load.
std::atomic<bool> g_fiberSawLoadingScreen{true};
// "Replay Missioni" (deardiary_replay_ui): installed by the worker once the build is verified (g_hookState == 1)
bool g_replayUiInstalled = false;  // worker thread only
std::atomic<uint64_t> g_uiTickMs{0};
std::atomic<bool> g_slOpenAtomic{false};
std::atomic<bool> g_stopThread{false};
HANDLE g_workerThread = nullptr;

double g_nowSec = 0.0;
double g_lastPosWrite = -10.0;
double g_lastQuickSaveSec = -10.0;
bool g_prevQuickSaveDown = false;
int g_lastGameTimer = -1;

// ---- Helpers --------------------------------------------------------------------------------
void logf(const char* fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    char line[560];
    snprintf(line, sizeof(line), "[DearDiary] %s", buf);
    logLine(line);
}

std::string strFmt(const char* fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    return std::string(buf);
}

std::string trim(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) ++a;
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) --b;
    return s.substr(a, b - a);
}

std::wstring toWide(const std::string& u8) {
    if (u8.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, u8.data(), int(u8.size()), nullptr, 0);
    if (n <= 0) return L"";
    std::wstring w(size_t(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, u8.data(), int(u8.size()), &w[0], n);
    return w;
}

bool fileExists(const std::wstring& path) {
    DWORD a = GetFileAttributesW(path.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

// Data folder mods\Kerosene\save_diary\ (same layout as the old daemon: both can be swapped back and forth)
std::wstring diaryDir() {
#ifdef DEARDIARY_PENGVIN
    return ddp::diaryDir();
#else
    static SRWLOCK lock = SRWLOCK_INIT;
    static std::wstring cached;
    AcquireSRWLockShared(&lock);
    if (!cached.empty()) {
        std::wstring out = cached;
        ReleaseSRWLockShared(&lock);
        return out;
    }
    ReleaseSRWLockShared(&lock);

    wchar_t buf[MAX_PATH] = {};
    GetModuleFileNameW(g_selfMod, buf, MAX_PATH);
    std::wstring path(buf);
    size_t sepIndex = path.find_last_of(L"\\/");
    std::wstring modsDir = (sepIndex != std::wstring::npos) ? path.substr(0, sepIndex + 1) : L"";
    std::wstring kdir = modsDir + L"Kerosene\\";
    CreateDirectoryW(kdir.c_str(), nullptr);
    std::wstring d = kdir + L"save_diary\\";
    CreateDirectoryW(d.c_str(), nullptr);

    AcquireSRWLockExclusive(&lock);
    cached = d;
    ReleaseSRWLockExclusive(&lock);
    return d;
#endif
}

std::wstring fullDiaryFilePath(const std::string& rel) {
    if (rel.empty()) return L"";
    std::wstring relW = toWide(rel);
#ifndef DEARDIARY_PENGVIN
    for (wchar_t& c : relW) if (c == L'/') c = L'\\';
#endif
    std::wstring full = diaryDir() + relW;
    return fileExists(full) ? full : L"";
}

// Queues a storage command for the worker thread (any thread; never blocks on disk I/O)
void postOp(StorageOp fn, bool banner = false) {
    AcquireSRWLockExclusive(&g_opLock);
    if (g_ops.size() < kMaxPendingOps) g_ops.push_back(PendingOp{std::move(fn), banner});
    ReleaseSRWLockExclusive(&g_opLock);
}

// Worker -> UI fiber toast (dropped when nobody drains it, e.g. standalone without Kerosene)
void queueToast(const std::string& msg) {
    if (msg.empty()) return;
    AcquireSRWLockExclusive(&g_toastLock);
    if (g_toasts.size() >= kMaxPendingToasts) g_toasts.pop_front();
    g_toasts.push_back(msg);
    ReleaseSRWLockExclusive(&g_toastLock);
}

void setTempBanner(const std::wstring& msg, uint64_t durationMs) {
    AcquireSRWLockExclusive(&g_bannerLock);
    g_tempBanner = msg;
    g_tempBannerUntilMs = GetTickCount64() + durationMs;
    ReleaseSRWLockExclusive(&g_bannerLock);
}

std::wstring getActiveTempBanner(uint64_t nowMs) {
    std::wstring out;
    AcquireSRWLockShared(&g_bannerLock);
    if (!g_tempBanner.empty() && nowMs < g_tempBannerUntilMs) out = g_tempBanner;
    ReleaseSRWLockShared(&g_bannerLock);
    return out;
}

bool isGameForeground() {
    HWND fg = GetForegroundWindow();
    if (!fg) return false;
    DWORD pid = 0;
    GetWindowThreadProcessId(fg, &pid);
    return pid == GetCurrentProcessId();
}

int quickSaveVk() {
    switch (g_optQuickSaveKey.load(std::memory_order_relaxed)) {
    case 0: return VK_F2;
    case 1: return VK_F3;
    case 2: return VK_F1;
    default: return 0;
    }
}

std::string shortSlot(const Entry& e) {
    if (e.kind == "quicksave") return "QUICKSAVE";
    if (e.kind == "autosave" || e.slot == "SARC0015") return "AUTOSAVE";
    if (e.slot == "SNAP") return "SNAP";
    if (e.slot.rfind("SARC00", 0) == 0 && e.slot.size() == 8) return "SLOT " + e.slot.substr(6);
    return e.slot;
}

std::string slotCodeForNum(int slotNum) { return strFmt("SARC%04d", slotNum); }

std::string cleanMission(const Entry& e) {
    std::string m = e.mission;
    const std::string p1 = "(Salvataggio automatico) ";
    if (m.rfind(p1, 0) == 0) m = m.substr(p1.size());
    const std::string p2 = "(Autosave) ";
    if (m.rfind(p2, 0) == 0) m = m.substr(p2.size());
    m = trim(m);
    return m.empty() ? "Free Roam" : m;
}

// UTF-8 codepoint helpers (slot titles are UTF-8; never cut a multi-byte sequence in half)
size_t utf8Len(const std::string& s) {
    size_t n = 0;
    for (unsigned char ch : s) if ((ch & 0xC0) != 0x80) ++n;
    return n;
}

std::string utf8Prefix(const std::string& s, size_t maxChars) {
    size_t chars = 0;
    for (size_t i = 0; i < s.size(); ++i) {
        if ((static_cast<unsigned char>(s[i]) & 0xC0) != 0x80) {
            if (chars == maxChars) return s.substr(0, i);
            ++chars;
        }
    }
    return s;
}

// Truncates to maxChars codepoints, ending with "..." (ASCII: always present in GTA VI's UI font)
std::string utf8Ellipsize(const std::string& s, size_t maxChars) {
    if (utf8Len(s) <= maxChars) return s;
    if (maxChars <= 3) return utf8Prefix(s, maxChars);
    return trim(utf8Prefix(s, maxChars - 3)) + "...";
}

// Tag on Dear Diary's own SendInput events: the GUI's low-level hooks always let them through
constexpr ULONG_PTR kDiaryInjectTag = 0x44444941;  // 'DDIA'

void tapVirtualKey(WORD vk) {
#ifdef DEARDIARY_PENGVIN
    (void)vk;  // PengVIn has no key injection
#else
    INPUT in[2] = {};
    in[0].type = INPUT_KEYBOARD;
    in[0].ki.wVk = vk;
    in[0].ki.dwExtraInfo = kDiaryInjectTag;
    in[1].type = INPUT_KEYBOARD;
    in[1].ki.wVk = vk;
    in[1].ki.dwFlags = KEYEVENTF_KEYUP;
    in[1].ki.dwExtraInfo = kDiaryInjectTag;
    SendInput(2, in, sizeof(INPUT));
#endif
}

// ---- Build 1.0.2.1 saveload_scene hooks -----------------------------------------------------
#ifdef DD_RUNTIME
// All RVAs live in include/dear_diary_rva.h (single source of truth, shared with the CP module).
// Hook 1: display-only save slot title formatter (UTF-8, RAM only), populateSlot -> formatSlotTitle
// Hook 2: saveload_scene lifecycle & focus hooks (setMode / focusSlot / clear)
// Hook 3 (DEARDIARY_ENABLE_LAB only): zero-overhead GcRootMgr* capture for Checkpoint Lab R&D
using deardiary_rva::kImageSize;
using deardiary_rva::kTitleCallSiteRva;
using deardiary_rva::kFormatTitleRva;
using deardiary_rva::kSetModeCallRva;
using deardiary_rva::kSetModeRva;
using deardiary_rva::kFocusCallRva;
using deardiary_rva::kFocusRva;
using deardiary_rva::kCloseClearCallRva;
using deardiary_rva::kMsgClearCallRva;
using deardiary_rva::kClearRva;
#ifdef DEARDIARY_ENABLE_LAB
using deardiary_rva::kGcScan1CallRva;
using deardiary_rva::kGcScan1TargetRva;
using deardiary_rva::kGcScan2CallRva;
using deardiary_rva::kGcScan2TargetRva;
#endif

struct Sig { uint64_t rva; uint8_t n; uint8_t b[16]; };
const Sig kTitleSigs[] = {
    {kTitleCallSiteRva - 4, 14, {0xD1, 0x44, 0x89, 0xC6, 0xE8, 0xA3, 0xEC, 0x4F, 0x00, 0x48, 0x8D, 0x4F, 0x38, 0x48}},
};
const Sig kUiSigs[] = {
    {kFocusCallRva - 4, 14, {0x28, 0x48, 0x89, 0xF1, 0xE8, 0x53, 0x04, 0x00, 0x00, 0x90, 0x48, 0x83, 0xC4, 0x30}},
    {kSetModeCallRva - 4, 14, {0x10, 0x48, 0x89, 0xF1, 0xE8, 0x50, 0x01, 0x00, 0x00, 0xE9, 0xC8, 0x00, 0x00, 0x00}},
    {kCloseClearCallRva - 4, 14, {0xC3, 0x48, 0x89, 0xF1, 0xE8, 0xD4, 0x58, 0x04, 0x00, 0x89, 0xD8, 0x48, 0x83, 0xC4}},
    {kMsgClearCallRva - 4, 14, {0x0A, 0x48, 0x89, 0xF1, 0xE8, 0xC5, 0xFB, 0xFF, 0xFF, 0xEB, 0x50, 0x48, 0x8D, 0x5C}},
};
#ifdef DEARDIARY_ENABLE_LAB
const Sig kGcSigs[] = {
    {kGcScan1CallRva - 4, 14, {0x48, 0x89, 0x48, 0x10, 0xE8, 0x84, 0x67, 0xE0, 0x03, 0x48, 0x8B, 0x86, 0x98, 0x0F}},
    {kGcScan2CallRva - 4, 14, {0x48, 0x89, 0x42, 0x08, 0xE8, 0x91, 0x70, 0x3A, 0xFC, 0x48, 0x89, 0xF1, 0xE8, 0x29}},
};
#endif

using FormatTitleFn = const char*(__fastcall*)(int slotNum);
using SetModeFn = void(__fastcall*)(void* ctrl, int mode);
using FocusSlotFn = void(__fastcall*)(void* ctrl, int focusedIdx);
using ClearCtrlFn = void(__fastcall*)(void* ctrl);
using GetListCountFn = uint32_t(__fastcall*)(void* listObj);

uint64_t g_base = 0;
uint8_t* g_stub = nullptr;  // never freed so an in-flight game thread can never fall into unmapped memory
int32_t g_origTitleRel = 0;
int32_t g_origSetModeRel = 0;
int32_t g_origFocusRel = 0;
int32_t g_origCloseClearRel = 0;
int32_t g_origMsgClearRel = 0;
#ifdef DEARDIARY_ENABLE_LAB
int32_t g_origGc1Rel = 0;
int32_t g_origGc2Rel = 0;
#endif

FormatTitleFn g_origFormatTitle = nullptr;
SetModeFn g_origSetMode = nullptr;
FocusSlotFn g_origFocusSlot = nullptr;
ClearCtrlFn g_origClearCtrl = nullptr;

std::atomic<int> g_hookState{0};  // 0 = unchecked, 1 = armed, -1 = unsupported/failed
bool g_uiPatched = false;          // all 4 saveload_scene sites patched (the GUI needs every one of them)
bool g_uiSitePatched[4] = {};      // per site (setMode, focus, close clear, msg clear): restored one by one
bool g_titlePatched = false;
#ifdef DEARDIARY_ENABLE_LAB
bool g_gcPatched = false;
#endif
std::atomic<bool> g_cpPatched{false};  // launch interceptor installed (worker thread only installs it)
std::atomic<int> g_titleHookHits{0};

// Live saveload_scene state written from game UI thread, read by workerProc
std::atomic<bool> g_slSceneOpen{false};
std::atomic<int> g_slSceneMode{kModeLoad};
std::atomic<int> g_slSceneRow{-1};
std::atomic<int> g_slSceneSlot{-1};
std::atomic<int> g_slFirstEmptyRow{-1};
std::atomic<uint64_t> g_slEventSeq{0};
std::atomic<bool> g_slNeedsAutoEmpty{false};
std::atomic<bool> g_slLoggedDiag{false};
// P2-25: two buffers per slot, written alternately: the string returned last time is never rewritten while
// the game may still be copying it.
char g_titleUtf8Buf[16][2][256] = {};
uint8_t g_titleBufSel[16] = {};

bool peek(uint64_t p, void* out, size_t n) {
    if (p < 0x10000 || p > 0x7FFFFFFFFFFFull || n == 0 || n > 0x100000) return false;
    MEMORY_BASIC_INFORMATION mi{};
    if (!VirtualQuery(reinterpret_cast<const void*>(p), &mi, sizeof(mi))) return false;
    if (mi.State != MEM_COMMIT || (mi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) != 0) return false;
    const uint64_t regEnd = reinterpret_cast<uint64_t>(mi.BaseAddress) + mi.RegionSize;
    if (p + n > regEnd) return false;
    bool ok = true;
    DD_TRY {
        memcpy(out, reinterpret_cast<const void*>(p), n);
    } DD_EXCEPT {
        ok = false;
    }
    return ok;
}

template <typename T>
bool peekVal(uint64_t p, T* out) {
    return peek(p, out, sizeof(T));
}

uint8_t* allocNear(uint64_t at) {
#ifdef DEARDIARY_PENGVIN
    return ddp::nearPage();
#else
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    const uint64_t gran = si.dwAllocationGranularity ? si.dwAllocationGranularity : 0x10000;
    const uint64_t lo = at > 0x7FF00000ull ? at - 0x7FF00000ull : gran;
    const uint64_t hi = at + 0x7FF00000ull;
    for (uint64_t d = gran; d < 0x7FF00000ull; d += gran) {
        for (int sgn = 0; sgn < 2; ++sgn) {
            const uint64_t a = sgn ? ((at + d) & ~(gran - 1)) : ((at - d) & ~(gran - 1));
            if (a < lo || a > hi) continue;
            MEMORY_BASIC_INFORMATION mi;
            if (!VirtualQuery(reinterpret_cast<void*>(a), &mi, sizeof(mi)) || mi.State != MEM_FREE) continue;
            void* p = VirtualAlloc(reinterpret_cast<void*>(a), 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
            if (p) return static_cast<uint8_t*>(p);
        }
    }
    return nullptr;
#endif
}

bool writeRelAt(uint64_t callSiteRva, int32_t rel) {
    void* at = reinterpret_cast<void*>(g_base + callSiteRva + 1);
    DWORD old = 0;
    if (!VirtualProtect(at, 4, PAGE_EXECUTE_READWRITE, &old)) return false;
    bool ok = true;
    DD_TRY {
        *static_cast<volatile int32_t*>(at) = rel;
    } DD_EXCEPT {
        ok = false;
    }
    DWORD tmp = 0;
    VirtualProtect(at, 4, old, &tmp);
    FlushInstructionCache(GetCurrentProcess(), at, 4);
    return ok;
}

bool patchCallToFn(uint64_t callSiteRva, uint8_t* stubSlot, uint64_t fnAddr, int32_t* outOrigRel) {
    if (!peekVal(g_base + callSiteRva + 1, outOrigRel)) return false;
    static const uint8_t jmpCode[] = {0xFF, 0x25, 0x00, 0x00, 0x00, 0x00};
    memcpy(stubSlot, jmpCode, sizeof jmpCode);
    memcpy(stubSlot + sizeof jmpCode, &fnAddr, 8);
    FlushInstructionCache(GetCurrentProcess(), stubSlot, 16);
    const int64_t rel = int64_t(reinterpret_cast<uint64_t>(stubSlot)) - int64_t(g_base + callSiteRva + 5);
    if (rel < INT32_MIN || rel > INT32_MAX) return false;
    return writeRelAt(callSiteRva, int32_t(rel));
}

#ifdef DEARDIARY_ENABLE_LAB
// 3-instruction zero-overhead thunk: mov [rip+disp], rcx; jmp [rip+0]; <targetAddr>
bool patchCallCaptureRcx(uint64_t callSiteRva, uint8_t* stubSlot, uint8_t* slotAddr, uint64_t targetAddr, int32_t* outOrigRel) {
    if (!peekVal(g_base + callSiteRva + 1, outOrigRel)) return false;
    const int32_t disp = int32_t(slotAddr - (stubSlot + 7));
    uint8_t code[21] = {0x48, 0x89, 0x0D, 0, 0, 0, 0, 0xFF, 0x25, 0x00, 0x00, 0x00, 0x00};
    memcpy(code + 3, &disp, 4);
    memcpy(code + 13, &targetAddr, 8);
    memcpy(stubSlot, code, sizeof code);
    FlushInstructionCache(GetCurrentProcess(), stubSlot, sizeof code);
    const int64_t rel = int64_t(reinterpret_cast<uint64_t>(stubSlot)) - int64_t(g_base + callSiteRva + 5);
    if (rel < INT32_MIN || rel > INT32_MAX) return false;
    return writeRelAt(callSiteRva, int32_t(rel));
}

uint64_t getCapturedGcRootMgr() {
    if (!g_stub || !g_gcPatched) return 0;
    return static_cast<uint64_t>(*reinterpret_cast<volatile LONG64*>(g_stub + 0xF0));
}
#endif  // DEARDIARY_ENABLE_LAB

// Safe visible-character budget for a GTA VI Save/Load row title (longer strings get clipped by the
// native list widget, sometimes mid-glyph). Prefix tags are compact so the mission name survives.
constexpr size_t kTitleBudgetChars = 58;
constexpr size_t kTitleMinPlaceChars = 8;

bool startsWith(const std::string& s, const char* p) { return s.rfind(p, 0) == 0; }

// Removes any tag a previous Dear Diary build (or a stale cached row) may have left in the string,
// so enrichment is idempotent and tags never accumulate at the start or the end.
std::string stripDiaryTags(std::string t) {
    for (bool again = true; again;) {
        again = false;
        t = trim(t);
        // Only Dear Diary's own tags: "(Autosave) " / "(Salvataggio automatico) " can be the game's own marker.
        static const char* const kPrefixes[] = {"\xE2\x98\x85 ", "[QuickSave] ", "[QS] ", "(Auto) "};
        for (const char* p : kPrefixes) {
            if (startsWith(t, p)) {
                t = t.substr(strlen(p));
                again = true;
            }
        }
        if (startsWith(t, "[CP #")) {
            const size_t close = t.find("] ");
            if (close != std::string::npos && close < 12) {
                t = t.substr(close + 2);
                again = true;
            }
        }
    }
    // Suffixes: legacy " [CP #N]" and current " [N CP]"
    const size_t cp = t.rfind(" [CP #");
    if (cp != std::string::npos && !t.empty() && t.back() == ']') t = trim(t.substr(0, cp));
    const size_t open = t.rfind(" [");
    if (open != std::string::npos && t.size() > open + 6 && t.compare(t.size() - 4, 4, " CP]") == 0 &&
        t.find_first_not_of("0123456789", open + 2) == t.size() - 4) {
        t = trim(t.substr(0, open));
    }
    return t;
}

// Display-only slot title (pure: unit-tested by the GUI harness). `cur` is the game's own title.
//   "★ [CP #N] / [QS] / (Auto) " prefix + (custom label, else the game's mission title) + " - <Place>" + " [N CP]"
// within kTitleBudgetChars UTF-8 codepoints. The custom label wins over the mission title: the card on the
// right still shows the mission and its %.
std::string composeSlotTitle(const std::string& cur, const SlotTitleMeta& meta, int slotNum, bool titles) {
    std::string base = stripDiaryTags(cur);
    const bool gameSaysAuto = base.find("Autosave") != std::string::npos ||
                              base.find("Salvataggio automatico") != std::string::npos;

    // Prefix priority: "★ " then ONE of "[CP #N] " (armed) > "[QS] " > "(Auto) "
    std::string prefix;
    if (meta.starred) prefix += "\xE2\x98\x85 ";
    if (meta.armedCp) {
        prefix += strFmt("[CP #%d] ", std::max(1, meta.armedCpOrd));
    } else if (meta.kind == "quicksave") {
        prefix += "[QS] ";
    } else if (slotNum != 15 && meta.kind == "autosave" && !gameSaysAuto) {
        prefix += "(Auto) ";
    }

    // Unarmed save with recorded checkpoints: one compact suffix (never combined with the armed prefix)
    std::string cpSuffix;
    if (titles && !meta.armedCp && meta.attachedCpCount > 0) {
        cpSuffix = strFmt(" [%d CP]", meta.attachedCpCount);
    }

    // The user's label replaces the generic mission title (single line, no control characters)
    std::string label;
    for (char ch : meta.customLabel) label.push_back((static_cast<unsigned char>(ch) < 0x20) ? ' ' : ch);
    label = trim(label);
    if (!label.empty()) base = label;

    // Base title gets whatever the prefix/suffix leave (always at least ~24 chars)
    const size_t fixedChars = utf8Len(prefix) + utf8Len(cpSuffix);
    const size_t baseBudget = kTitleBudgetChars > fixedChars + 24 ? kTitleBudgetChars - fixedChars : 24;
    base = utf8Ellipsize(base, baseBudget);

    // Place: "Place (District)" -> "Place" -> ellipsized "Place", or dropped if there's no room
    std::string placePart;
    const bool baseHasPlace = (!meta.placeUtf8.empty() && base.find(meta.placeUtf8) != std::string::npos) ||
                              (!meta.placeOnlyUtf8.empty() && base.find(meta.placeOnlyUtf8) != std::string::npos);
    if (titles && !meta.placeUtf8.empty() && !baseHasPlace) {
        const size_t used = utf8Len(prefix) + utf8Len(base) + utf8Len(cpSuffix) + 3;  // " - "
        const size_t room = kTitleBudgetChars > used ? kTitleBudgetChars - used : 0;
        if (utf8Len(meta.placeUtf8) <= room) {
            placePart = meta.placeUtf8;
        } else if (!meta.placeOnlyUtf8.empty() && utf8Len(meta.placeOnlyUtf8) <= room) {
            placePart = meta.placeOnlyUtf8;
        } else if (room >= kTitleMinPlaceChars) {
            placePart = utf8Ellipsize(meta.placeOnlyUtf8.empty() ? meta.placeUtf8 : meta.placeOnlyUtf8, room);
        }
    }

    std::string enriched = prefix + base;
    if (!placePart.empty()) enriched += " - " + placePart;
    enriched += cpSuffix;
    return enriched;
}

const char* __fastcall onFormatSlotTitle(int slotNum) {
    const char* orig = g_origFormatTitle ? g_origFormatTitle(slotNum) : nullptr;
    if (!orig || slotNum < 0 || slotNum > 15) return orig;

    SlotTitleMeta meta;
    const std::string slotKey = slotCodeForNum(slotNum);
    AcquireSRWLockShared(&g_dataLock);
    auto it = g_slotMeta.find(slotKey);
    if (it != g_slotMeta.end()) meta = it->second;
    ReleaseSRWLockShared(&g_dataLock);

    const std::string cur(orig);
    std::string enriched = composeSlotTitle(cur, meta, slotNum, g_optTitles.load(std::memory_order_relaxed));
    if (enriched == cur) return orig;

    constexpr size_t kBufCap = sizeof(g_titleUtf8Buf[0][0]);
    if (enriched.size() >= kBufCap) {
        // Byte-level safety net (should never trigger with the char budget above)
        size_t cut = kBufCap - 1;
        while (cut > 0 && (static_cast<unsigned char>(enriched[cut]) & 0xC0) == 0x80) --cut;
        enriched.resize(cut);
    }
    const uint8_t sel = uint8_t(g_titleBufSel[slotNum] ^ 1u);
    char* buf = g_titleUtf8Buf[slotNum][sel];
    memcpy(buf, enriched.data(), enriched.size());
    buf[enriched.size()] = '\0';
    g_titleBufSel[slotNum] = sel;
    g_titleHookHits.fetch_add(1, std::memory_order_relaxed);
    return buf;
}

int inspectSaveLoadList(uint64_t ctrl, int focusedIdx, int* outFirstEmptyRow) {
    if (outFirstEmptyRow) *outFirstEmptyRow = -1;
    int focusedSlot = -1;
    if (ctrl < 0x10000) return -1;

    uint64_t listVtbl = 0;
    uint64_t itemsPtr = 0;
    if (!peekVal(ctrl + 0xD8, &listVtbl) || listVtbl < 0x10000) return -1;
    if (!peekVal(ctrl + 0xF8, &itemsPtr) || itemsPtr < 0x10000) return -1;

    uint64_t getCountAddr = 0;
    uint32_t count = 0;
    if (peekVal(listVtbl + 0x78, &getCountAddr) && getCountAddr > 0x10000) {
        DD_TRY {
            count = reinterpret_cast<GetListCountFn>(getCountAddr)(reinterpret_cast<void*>(ctrl + 0xD8));
        } DD_EXCEPT {
            count = 0;
        }
    }
    if (count > 64) count = 64;

    const bool doDiag = !g_slLoggedDiag.exchange(true, std::memory_order_acq_rel);
    if (doDiag) logf("saveload_scene list diag: count=%u focusedIdx=%d itemsPtr=%llX", count, focusedIdx, (unsigned long long)itemsPtr);

    for (uint32_t i = 0; i < count; ++i) {
        uint64_t item = 0;
        if (!peekVal(itemsPtr + uint64_t(i) * 8, &item) || item < 0x10000) continue;
        const bool isEmptySentinel = (item == ctrl + 0x210);
        int32_t slotNum = -1;
        uint8_t populated = 0;
        if (!isEmptySentinel) {
            peekVal(item + 0x30, &slotNum);
            peekVal(item + 0x68, &populated);
        }
        const bool isEmpty = isEmptySentinel || (populated == 0) || (slotNum < 0) || (slotNum > 15);
        if (doDiag && i < 20) {
            logf("  row[%u]: item=%llX sentinel=%d pop=%u slot=%d empty=%d",
                 i, (unsigned long long)item, int(isEmptySentinel), populated, slotNum, int(isEmpty));
        }
        if (outFirstEmptyRow && *outFirstEmptyRow < 0 && isEmpty) {
            *outFirstEmptyRow = int(i);
        }
        if (int(i) == focusedIdx) {
            focusedSlot = isEmpty ? -1 : slotNum;
        }
    }
    return focusedSlot;
}

void __fastcall onSetModeHook(void* ctrl, int mode) {
    if (g_origSetMode) g_origSetMode(ctrl, mode);
    g_slSceneMode.store(mode, std::memory_order_release);
    g_slSceneOpen.store(true, std::memory_order_release);
    if (mode == kModeSave && g_optAutoEmptySlot.load(std::memory_order_relaxed)) {
        g_slNeedsAutoEmpty.store(true, std::memory_order_release);
    } else {
        g_slNeedsAutoEmpty.store(false, std::memory_order_release);
    }
    g_slEventSeq.fetch_add(1, std::memory_order_release);
}

void __fastcall onFocusSlotHook(void* ctrl, int focusedIdx) {
    if (g_origFocusSlot) g_origFocusSlot(ctrl, focusedIdx);
    const uint64_t c = reinterpret_cast<uint64_t>(ctrl);
    int32_t mode = g_slSceneMode.load(std::memory_order_relaxed);
    peekVal(c + 0x208, &mode);
    int firstEmpty = -1;
    int slotNum = inspectSaveLoadList(c, focusedIdx, &firstEmpty);
    g_slSceneMode.store(mode, std::memory_order_release);
    g_slSceneRow.store(focusedIdx, std::memory_order_release);
    g_slSceneSlot.store(slotNum, std::memory_order_release);
    g_slFirstEmptyRow.store(firstEmpty, std::memory_order_release);
    g_slSceneOpen.store(true, std::memory_order_release);
    g_slEventSeq.fetch_add(1, std::memory_order_release);
}

void __fastcall onClearCtrlHook(void* ctrl) {
    g_slSceneOpen.store(false, std::memory_order_release);
    g_slSceneRow.store(-1, std::memory_order_release);
    g_slSceneSlot.store(-1, std::memory_order_release);
    g_slFirstEmptyRow.store(-1, std::memory_order_release);
    g_slNeedsAutoEmpty.store(false, std::memory_order_release);
    g_slEventSeq.fetch_add(1, std::memory_order_release);
    if (g_origClearCtrl) g_origClearCtrl(ctrl);
}

bool ensureNativeHooks() {
    int st = g_hookState.load(std::memory_order_acquire);
    if (st != 0) return st > 0;

    // P2-10: g_base is published only once build + image size are verified, so every deardiary_cp::*
    // caller (guarded by cpReady()) only ever sees the supported build.
    const uint64_t base = reinterpret_cast<uint64_t>(getGameBase());
    uint32_t pe = 0, stamp = 0, size = 0;
    if (!base || !peekVal(base + 0x3C, &pe) || pe < 0x40 || pe > 0x1000 ||
        !peekVal(base + pe + 8, &stamp) || !peekVal(base + pe + 0x18 + 0x38, &size)) {
        return false;
    }
    if (stamp != kGameBuild1021 || size != kImageSize) {
        logf("native hooks skipped (build %08X size %08X)", stamp, size);
        g_hookState.store(-1, std::memory_order_release);
        return false;
    }
    g_base = base;

    // Launch slot + ScriptThreadStart redirect only: the replay bytecode patch is applied on the script
    // fiber by pollOnScriptFiber (P1-8), never from this worker thread.
    g_cpPatched.store(deardiary_cp::installLaunchHook(g_base), std::memory_order_release);

    bool titleSigOk = true;
    for (const Sig& s : kTitleSigs) {
        uint8_t now[16] = {};
        if (!peek(g_base + s.rva, now, s.n) || memcmp(now, s.b, s.n) != 0) {
            logf("title hook skipped (sig mismatch at RVA %08X)", uint32_t(s.rva));
            titleSigOk = false;
            break;
        }
    }

    bool uiSigOk = true;
    for (const Sig& s : kUiSigs) {
        uint8_t now[16] = {};
        if (!peek(g_base + s.rva, now, s.n) || memcmp(now, s.b, s.n) != 0) {
            logf("saveload_scene UI hook skipped (sig mismatch at RVA %08X)", uint32_t(s.rva));
            uiSigOk = false;
            break;
        }
    }

    if (!uiSigOk && !titleSigOk && !g_cpPatched.load(std::memory_order_acquire)) {
        g_hookState.store(-1, std::memory_order_release);
        return false;
    }

    if ((uiSigOk || titleSigOk) && !g_stub) {
        g_stub = allocNear(g_base + kFocusCallRva);
        if (!g_stub) {
            logf("saveload_scene hooks skipped (allocNear failed)");
            uiSigOk = false;
            titleSigOk = false;
        } else {
            memset(g_stub, 0, 0x100);
        }
    }

    if (titleSigOk) {
        g_origFormatTitle = reinterpret_cast<FormatTitleFn>(g_base + kFormatTitleRva);
        if (patchCallToFn(kTitleCallSiteRva, g_stub + 0x00, reinterpret_cast<uint64_t>(&onFormatSlotTitle), &g_origTitleRel)) {
            g_titlePatched = true;
            logf("saveload_scene RAM title formatter hook armed (RVA %08X)", uint32_t(kTitleCallSiteRva));
        }
    }

    if (uiSigOk) {
        g_origSetMode = reinterpret_cast<SetModeFn>(g_base + kSetModeRva);
        g_origFocusSlot = reinterpret_cast<FocusSlotFn>(g_base + kFocusRva);
        g_origClearCtrl = reinterpret_cast<ClearCtrlFn>(g_base + kClearRva);

        bool ok1 = patchCallToFn(kSetModeCallRva, g_stub + 0x20, reinterpret_cast<uint64_t>(&onSetModeHook), &g_origSetModeRel);
        bool ok2 = patchCallToFn(kFocusCallRva, g_stub + 0x40, reinterpret_cast<uint64_t>(&onFocusSlotHook), &g_origFocusRel);
        bool ok3 = patchCallToFn(kCloseClearCallRva, g_stub + 0x60, reinterpret_cast<uint64_t>(&onClearCtrlHook), &g_origCloseClearRel);
        bool ok4 = patchCallToFn(kMsgClearCallRva, g_stub + 0x80, reinterpret_cast<uint64_t>(&onClearCtrlHook), &g_origMsgClearRel);
        g_uiSitePatched[0] = ok1;
        g_uiSitePatched[1] = ok2;
        g_uiSitePatched[2] = ok3;
        g_uiSitePatched[3] = ok4;
        if (!(ok1 && ok2 && ok3 && ok4)) logf("saveload_scene UI hooks partial (%d%d%d%d): GUI off", ok1, ok2, ok3, ok4);
        if (ok1 && ok2 && ok3 && ok4) {
            g_uiPatched = true;
            logf("saveload_scene UI hooks armed (image %llX, stub %p)", (unsigned long long)g_base, g_stub);
        }
    }

#ifdef DEARDIARY_ENABLE_LAB
    bool gcSigOk = true;
    for (const Sig& s : kGcSigs) {
        uint8_t now[16] = {};
        if (!peek(g_base + s.rva, now, s.n) || memcmp(now, s.b, s.n) != 0) {
            gcSigOk = false;
            break;
        }
    }
    if (gcSigOk && g_stub) {
        *reinterpret_cast<volatile LONG64*>(g_stub + 0xF0) = 0;
        bool g1 = patchCallCaptureRcx(kGcScan1CallRva, g_stub + 0xA0, g_stub + 0xF0, g_base + kGcScan1TargetRva, &g_origGc1Rel);
        bool g2 = patchCallCaptureRcx(kGcScan2CallRva, g_stub + 0xC0, g_stub + 0xF0, g_base + kGcScan2TargetRva, &g_origGc2Rel);
        if (g1 || g2) {
            g_gcPatched = true;
            logf("Checkpoint Lab GC RootMgr capture armed (g1=%d g2=%d)", int(g1), int(g2));
        }
    }
#endif  // DEARDIARY_ENABLE_LAB

    g_hookState.store((g_uiPatched || g_titlePatched || g_cpPatched.load(std::memory_order_acquire)) ? 1 : -1,
                      std::memory_order_release);
    return g_hookState.load(std::memory_order_acquire) > 0;
}
#endif

#ifdef DD_RUNTIME
// P2-10: deardiary_cp::* only on the verified build (g_base is published after the build check)
bool cpReady() { return g_hookState.load(std::memory_order_acquire) == 1 && g_base != 0; }
#endif

// ---- Storage snapshot -> UI state (worker thread; init) ---------------------------------------------
std::string hex8(uint32_t v) { return strFmt("%08X", v); }

Vector3 toVec(const deardiary_storage::Vec3& v) { return Vector3{v.x, v.y, v.z, 0.f}; }

std::string slotKeyFromCode(const std::string& code) {
    // ^SARC\d{4}$ only (P2-28): anything else never names a vanilla slot
    if (code.size() != 8 || code.compare(0, 4, "SARC") != 0) return "";
    for (size_t i = 4; i < 8; ++i) if (code[i] < '0' || code[i] > '9') return "";
    return code;
}

// Mirrors the storage's last published snapshot into g_entries / g_slotMeta / g_checkpoints / g_armedUi and
// pushes the armed checkpoint (launch mode + replay id included, P2-14) to the launch interceptor.
// P1-13: g_syncLock covers the whole read -> swap -> setArmedCheckpoint sequence and an older revision is
// never applied over a newer one.
void syncSnapshotFromStorage(bool quiet, bool force = false) {
    if (!g_backendReady.load(std::memory_order_acquire)) return;
    AcquireSRWLockExclusive(&g_syncLock);
    const uint64_t rev = g_storage.revision();
    if (!force && rev == g_appliedRev) {
        ReleaseSRWLockExclusive(&g_syncLock);
        return;
    }

    std::vector<deardiary_storage::SaveEntry> sEntries;
    std::vector<deardiary_storage::CheckpointRec> sCps;
    deardiary_storage::ArmedRec sArmed;
    deardiary_storage::PageState sPage;
    deardiary_storage::MapBounds sBounds;
    g_storage.getSnapshot(sEntries, sCps, sArmed, sPage, sBounds);

    std::vector<Entry> parsed;
    std::unordered_map<std::string, size_t> byId;
    parsed.reserve(sEntries.size());
    for (const deardiary_storage::SaveEntry& se : sEntries) {
        Entry e;
        e.id = se.id;
        e.timestamp = se.timestamp;
        e.slot = se.slot;
        e.ver = se.ver;
        e.mission = se.mission;
        e.pct = se.pct;
        e.hasPos = se.hasPos && std::isfinite(se.pos.x) && std::isfinite(se.pos.y);
        e.pos = toVec(se.pos);
        e.heading = se.heading;
        e.region = se.region;
        e.district = se.district;
        e.place = se.place;
        e.distStr = se.distStr;
        e.inVehicle = se.inVehicle ? 1 : 0;
        e.clockStr = se.clockStr;
        e.shotRel = se.shotRel;
        e.starred = se.starred;
        e.kind = se.kind;
        e.customLabel = se.customLabel;
        e.activeMissions = se.activeMissionsText;
        if (e.kind.empty()) {
            if (e.slot == "SARC0015") e.kind = "autosave";
            else if (e.slot == "SNAP") e.kind = "snapshot";
            else e.kind = "manual";
        }
        byId[e.id] = parsed.size();
        parsed.push_back(std::move(e));
    }

    // Mounted page map: SARC0000..SARC0013 from the storage + the live autosave in SARC0015. A slot that is
    // not in this map has NO entry (P1-2: never fall back to an unrelated save with the same origin slot).
    std::unordered_map<std::string, std::string> mounted;
    for (const auto& kv : sPage.mountedSlotToId) {
        const std::string key = slotKeyFromCode(kv.first);
        if (!key.empty() && !kv.second.empty()) mounted[key] = kv.second;
    }
    if (!sPage.liveAutosaveId.empty()) mounted["SARC0015"] = sPage.liveAutosaveId;

    PageInfo pi{};
    pi.page = std::max(1, sPage.page);
    pi.totalPages = std::max(1, sPage.totalPages);
    pi.totalMatching = std::max(0, sPage.totalMatching);
    pi.filterQuery = sPage.filterQuery;
    pi.onlyStarred = sPage.onlyStarred;
    pi.autosaveKeep = sPage.autosaveKeep;
    if (pi.autosaveKeep != 1 && pi.autosaveKeep != 2 && pi.autosaveKeep != 5 && pi.autosaveKeep != 10) pi.autosaveKeep = 5;
    pi.savesRootFound = sPage.savesRootFound;
    pi.savesRootStatus = sPage.savesRootStatus;
    pi.savesRootHow = sPage.savesRootHow;
    pi.ambiguousCount = int(sPage.ambiguousCandidates.size());
    pi.crashRecoveryPending = sPage.crashRecoveryPending;
    pi.crashRecoveryBackupId = sPage.crashRecoveryBackupId;
    pi.crashRecoveryReason = sPage.crashRecoveryReason;
    pi.crashRecoveryLabel = sPage.crashRecoveryLabel;
    pi.safetyBackupCount = sPage.safetyBackupCount;
    pi.latestSafetyBackupId = sPage.latestSafetyBackupId;
    pi.latestSafetyBackupLabel = sPage.latestSafetyBackupLabel;
    pi.latestSafetyBackupTime = sPage.latestSafetyBackupTime;

    std::vector<CheckpointEntry> cps;
    std::unordered_map<std::string, std::pair<int, int>> cpByBaseId;  // baseSaveId -> {count, maxOrd}
    cps.reserve(sCps.size());
    for (const deardiary_storage::CheckpointRec& r : sCps) {
        if (r.checkpointHash == 0) continue;
        CheckpointEntry ce;
        ce.id = r.id;
        ce.timestamp = r.timestamp;
        ce.missionScript = r.missionScript;
        ce.checkpointHash = r.checkpointHash;
        ce.missionScriptStr = hex8(r.missionScript);
        ce.checkpointStr = hex8(r.checkpointHash);
        ce.ord = std::max(1, r.ord);
        ce.scene = r.scene;
        ce.baseSaveId = r.baseSaveId;
        ce.baseSlotNow = r.baseSlotNow;
        ce.missionName = r.missionName;
        ce.pct = r.pct;
        ce.hasPos = r.hasPos && std::isfinite(r.pos.x) && std::isfinite(r.pos.y);
        ce.pos = toVec(r.pos);
        ce.heading = r.heading;
        ce.hasTriggerPos = r.hasTrigger && std::isfinite(r.triggerPos.x) && std::isfinite(r.triggerPos.y);
        ce.triggerPos = toVec(r.triggerPos);
        ce.triggerHeading = r.triggerHeading;
        ce.place = r.place;
        ce.district = r.district;
        ce.clockStr = r.clockStr;
        ce.shotRel = r.shotRel;
        ce.starred = r.starred;
        ce.manualQs = r.manualQs;
        if (!ce.baseSaveId.empty()) {
            auto& st = cpByBaseId[ce.baseSaveId];
            st.first += 1;
            st.second = std::max(st.second, ce.ord);
        }
        cps.push_back(std::move(ce));
    }

    ArmedCheckpointUi armed{};
    if (sArmed.active && sArmed.checkpointHash != 0) {
        armed.active = true;
        armed.id = sArmed.id;
        armed.missionScript = sArmed.missionScript;
        armed.checkpointHash = sArmed.checkpointHash;
        armed.ord = std::max(1, sArmed.ord);
        armed.baseSaveId = sArmed.baseSaveId;
        armed.mountedSlot = slotKeyFromCode(sArmed.mountedSlot);
        armed.hasTriggerPos = sArmed.hasTrigger && std::isfinite(sArmed.triggerPos.x) && std::isfinite(sArmed.triggerPos.y);
        armed.triggerPos = toVec(sArmed.triggerPos);
        armed.triggerHeading = sArmed.triggerHeading;
        armed.missionName = sArmed.missionName;
        armed.scene = sArmed.scene;
        armed.autoWarp = sArmed.autoWarp;
        // P2-14: launch mode and replay id travel with the armed record
        armed.directLaunch = (sArmed.launchMode == "direct");
        armed.replayMissionId = sArmed.replayId;
        armed.replayLaunch = (sArmed.launchMode == "replay") && sArmed.replayId != 0;
    }

    // A checkpoint consumed in RAM moments ago may still be armed in a snapshot published before the
    // worker ran consumeCheckpoint: never hand it back to the interceptor.
    const uint64_t nowMs = GetTickCount64();
    AcquireSRWLockShared(&g_dataLock);
    const bool recentlyConsumed =
        armed.active && !g_recentlyConsumedArmedId.empty() &&
        armed.id == g_recentlyConsumedArmedId && nowMs < g_recentlyConsumedUntilMs;
    ReleaseSRWLockShared(&g_dataLock);
    if (recentlyConsumed) armed = ArmedCheckpointUi{};

    auto makeSlotMeta = [&](const Entry& e, const std::string& slotKey) -> SlotTitleMeta {
        SlotTitleMeta m;
        m.starred = e.starred;
        m.kind = e.kind;
        m.customLabel = e.customLabel;
        std::string label;
        if (!e.place.empty()) {
            label = e.place;
            if (!e.district.empty() && e.district != e.place) label += " (" + e.district + ")";
        } else if (!e.district.empty()) {
            label = e.district;
        }
        if (!label.empty()) m.placeUtf8 = label;
        m.placeOnlyUtf8 = !e.place.empty() ? e.place : e.district;
        auto cit = cpByBaseId.find(e.id);
        if (cit != cpByBaseId.end()) {
            m.attachedCpCount = cit->second.first;
            m.latestCpOrd = cit->second.second;
        }
        if (armed.active && ((!armed.baseSaveId.empty() && armed.baseSaveId == e.id) ||
                             (!armed.mountedSlot.empty() && armed.mountedSlot == slotKey))) {
            m.armedCp = true;
            m.armedCpOrd = armed.ord;
        }
        return m;
    };

    std::unordered_map<std::string, SlotTitleMeta> slotMeta;
    for (const auto& kv : mounted) {
        auto it = byId.find(kv.second);
        if (it != byId.end()) slotMeta[kv.first] = makeSlotMeta(parsed[it->second], kv.first);
    }
    if (armed.active && !armed.mountedSlot.empty() && slotMeta.find(armed.mountedSlot) == slotMeta.end()) {
        SlotTitleMeta sm;
        sm.armedCp = true;
        sm.armedCpOrd = armed.ord;
        slotMeta[armed.mountedSlot] = sm;
    }

    MapBounds mb{};
    if (sBounds.valid && sBounds.maxX > sBounds.minX && sBounds.maxY > sBounds.minY) {
        mb.minX = float(sBounds.minX);
        mb.maxX = float(sBounds.maxX);
        mb.minY = float(sBounds.minY);
        mb.maxY = float(sBounds.maxY);
        mb.loaded = true;
    }

    const size_t nEntries = parsed.size();
    const size_t nLabels = slotMeta.size();
    const size_t nCps = cps.size();
    bool armedChanged = false;
    AcquireSRWLockExclusive(&g_dataLock);
    g_entries.swap(parsed);
    g_entryById.swap(byId);
    g_mountedSlotToId.swap(mounted);
    g_slotMeta.swap(slotMeta);
    g_checkpoints.swap(cps);
    if (armed.active != g_armedUi.active || armed.id != g_armedUi.id ||
        armed.checkpointHash != g_armedUi.checkpointHash || armed.missionScript != g_armedUi.missionScript) {
        armedChanged = true;
    }
    g_armedUi = armed;
    g_pageInfo = pi;
    g_mapBounds = mb;
    ReleaseSRWLockExclusive(&g_dataLock);

    // P2-1: missionScript == 0 never matches (matchAnyMission stays false)
    deardiary_cp::ArmedSpec spec{};
    spec.active = armed.active && armed.missionScript != 0;
    spec.missionScript = armed.missionScript;
    spec.checkpointHash = armed.checkpointHash;
    spec.ord = armed.ord;
    spec.hasTriggerPos = armed.hasTriggerPos;
    spec.tx = armed.triggerPos.x;
    spec.ty = armed.triggerPos.y;
    spec.tz = armed.triggerPos.z;
    spec.theading = armed.triggerHeading;
    spec.matchAnyMission = false;
    // v3.1 fields 17..20 (Story Resume / character / mission default character / loadout): storage tokens and
    // deardiary_cp share the same numbering (0 any/auto, 1 Lucia, 2 Jason; loadout 0..4).
    if (armed.active) {
        spec.storyResume = sArmed.storyResume;
        spec.charChoice = sArmed.charChoice <= deardiary_storage::kCharJason ? sArmed.charChoice : deardiary_cp::kCharChoiceAuto;
        spec.missionDefaultChar =
            sArmed.missionDefaultChar <= deardiary_storage::kCharJason ? sArmed.missionDefaultChar : deardiary_cp::kCharChoiceAuto;
        spec.loadoutPreset = sArmed.loadoutPreset < deardiary_storage::kLoadoutCount ? sArmed.loadoutPreset : 0;
    }
    deardiary_cp::setArmedCheckpoint(spec);
    g_appliedRev = rev;
    ReleaseSRWLockExclusive(&g_syncLock);
    deardiary_replay_ui::markDirty();

    static std::atomic<bool> s_crashNotified{false};
    static std::atomic<bool> s_ambigNotified{false};
    if (pi.crashRecoveryPending && !s_crashNotified.exchange(true, std::memory_order_acq_rel)) {
        const bool en = isEnglishUi();
        queueToast(en ? "Dear Diary: unexpected exit after resume. Safety backup ready in Dear Diary menu (not auto-restored)."
                      : "Dear Diary: chiusura anomala dopo ripresa. Copia di sicurezza pronta nel menu Dear Diary (ripristino manuale).");
    }
    if (!pi.savesRootFound && pi.savesRootStatus == deardiary_storage::SavesRootStatus::Ambiguous &&
        !s_ambigNotified.exchange(true, std::memory_order_acq_rel)) {
        const bool en = isEnglishUi();
        queueToast(en ? "Dear Diary: multiple save folders found (safe mode). Save manually once or set saves_root in save_diary/config.ini."
                      : "Dear Diary: pi\xC3\xB9 cartelle salvataggi (modalit\xC3\xA0 sicura). Salva a mano una volta o imposta saves_root in save_diary/config.ini.");
    }
    if (pi.savesRootFound) s_ambigNotified.store(false, std::memory_order_relaxed);

    if (armedChanged && armed.active) {
        logf("checkpoint armed: id=%s script=%08X cp=%08X (CP #%d, base=%s, slot=%s, mode=%s, replay=%08X, run=%s, "
             "char=%s, default=%s, loadout=%s)",
             armed.id.c_str(), armed.missionScript, armed.checkpointHash, armed.ord, armed.baseSaveId.c_str(),
             armed.mountedSlot.c_str(), sArmed.launchMode.c_str(), armed.replayMissionId,
             spec.storyResume ? "story" : "replay", deardiary_storage::detail::charToken(spec.charChoice, true),
             deardiary_storage::detail::charToken(spec.missionDefaultChar, false),
             deardiary_loadout::presetName(spec.loadoutPreset));
    }
    if (!quiet) {
        logf("%zu entries, %zu checkpoints (%zu slot labels, page %d/%d, armed=%d, rev=%llu%s)", nEntries, nCps,
             nLabels, pi.page, pi.totalPages, int(armed.active), (unsigned long long)rev,
             sPage.savesRootFound ? "" : ", SAVES ROOT NOT FOUND: safe mode");
    }
}

void storageLogSink(const char* line) {
    if (line) logf("storage: %s", line);
}

void captureLogSink(const char* line) {
    if (line) logf("capture: %s", line);
}

void replayUiLogSink(const char* line) {
    if (line) logf("replay_ui: %s", line);
}

// Storage + capture start (idempotent; kerosene_addon_init and the worker both call it). Never from DllMain.
bool ensureBackend() {
    if (g_backendReady.load(std::memory_order_acquire)) return true;
    AcquireSRWLockExclusive(&g_backendLock);
    if (!g_backendReady.load(std::memory_order_acquire)) {
        const std::wstring dir = diaryDir();
        const std::wstring kdir = dir.size() > 11 ? dir.substr(0, dir.size() - 11) : dir;  // strip "save_diary\"
        deardiary_storage::setLogSink(storageLogSink);
        deardiary_capture::setLogSink(captureLogSink);
        const bool ok = g_storage.init(std::filesystem::path(dir), std::filesystem::path(kdir + L"locations.txt"));
        deardiary_capture::init();
        if (ok) {
            g_backendReady.store(true, std::memory_order_release);
            logf("standalone storage ready (saves root %s)", g_storage.savesRootFound() ? "found" : "NOT found: safe mode");
        } else {
            logf("standalone storage init FAILED (save_diary not usable)");
        }
    }
    ReleaseSRWLockExclusive(&g_backendLock);
    if (g_backendReady.load(std::memory_order_acquire)) syncSnapshotFromStorage(false, true);
    return g_backendReady.load(std::memory_order_acquire);
}

void shutdownBackend() {
    AcquireSRWLockExclusive(&g_backendLock);
    if (g_backendReady.exchange(false, std::memory_order_acq_rel)) {
        deardiary_capture::shutdown();
        g_storage.shutdown();
        logf("standalone storage flushed & closed");
    } else {
        deardiary_capture::shutdown();  // idempotent: frees an orphan live frame / GDI+
    }
    ReleaseSRWLockExclusive(&g_backendLock);
}

// Live player state for the storage (what the daemon read from live_pos.txt), straight from RAM. The UI
// fiber freezes while the game is paused: a heartbeat older than 400 ms means "not in world".
deardiary_storage::LivePos liveposSnapshot(uint64_t nowMs) {
    deardiary_storage::LivePos lp;
    AcquireSRWLockShared(&g_liveLock);
    lp.valid = g_liveHasPos;
    lp.pos = deardiary_storage::Vec3{g_livePlayerPos.x, g_livePlayerPos.y, g_livePlayerPos.z};
    lp.heading = g_liveHeading;
    lp.inVehicle = g_liveInVeh != 0;
    lp.clock = g_liveClock;
    lp.inWorld = g_liveInWorld;
    ReleaseSRWLockShared(&g_liveLock);
    const uint64_t lastTick = g_uiTickMs.load(std::memory_order_acquire);
    if (lastTick == 0 || nowMs - lastTick > 400 || g_slOpenAtomic.load(std::memory_order_acquire)) lp.inWorld = false;
    return lp;
}

// Screenshot hook for the storage (worker thread): manual saves reuse the pre-pause live frame when fresh
// and near, everything else is grabbed from the game window right now.
std::string captureShotForEntry(const std::string& entryId, deardiary_storage::ShotKind kind,
                                const deardiary_storage::LivePos& pos) {
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const bool manual = kind == deardiary_storage::ShotKind::ManualSave && g_optLiveShot.load(std::memory_order_relaxed);
#ifdef DEARDIARY_PENGVIN
    const std::wstring shotsDir = diaryDir() + L"shots/";
#else
    const std::wstring shotsDir = diaryDir() + L"shots\\";
#endif
    std::string rel = deardiary_capture::saveShotForEntry(shotsDir, entryId, manual,
                                                          pos.valid ? pos.pos.x : nan, pos.valid ? pos.pos.y : nan);
    if (rel.empty()) logf("screenshot for %s failed (kind=%d, backend %s)", entryId.c_str(), int(kind), deardiary_capture::activeBackend());
    else logf("screenshot for %s -> %s (kind=%d, backend %s)", entryId.c_str(), rel.c_str(), int(kind), deardiary_capture::activeBackend());
    return rel;
}
// ---- Gamepad (XInput, loaded dynamically: no import / link dependency) -----------------------
// Own minimal mirrors of XINPUT_GAMEPAD / XINPUT_STATE so we don't need <xinput.h> or xinput.lib.
struct PadGamepad {
    WORD wButtons;
    BYTE bLeftTrigger;
    BYTE bRightTrigger;
    SHORT sThumbLX, sThumbLY, sThumbRX, sThumbRY;
};
struct PadState {
    DWORD dwPacketNumber;
    PadGamepad Gamepad;
};
using XInputGetStateFn = DWORD(WINAPI*)(DWORD userIndex, PadState* state);

constexpr WORD kPadLS = 0x0040;  // XINPUT_GAMEPAD_LEFT_THUMB
constexpr WORD kPadLB = 0x0100;  // XINPUT_GAMEPAD_LEFT_SHOULDER
constexpr WORD kPadRB = 0x0200;  // XINPUT_GAMEPAD_RIGHT_SHOULDER
constexpr WORD kPadX = 0x4000;   // XINPUT_GAMEPAD_X
constexpr WORD kPadY = 0x8000;   // XINPUT_GAMEPAD_Y

XInputGetStateFn g_xinputGetState = nullptr;
bool g_xinputTried = false;
uint32_t g_padConnectedMask = 0;
uint64_t g_padLastScanMs = 0;
std::atomic<bool> g_padConnected{false};
std::atomic<bool> g_padPrompts{true};  // follow the last input, even when a controller stays connected

bool ensureXInput() {
    if (g_xinputGetState) return true;
    if (g_xinputTried) return false;
    g_xinputTried = true;
    static const wchar_t* const kDlls[] = {L"xinput1_4.dll", L"xinput1_3.dll", L"xinput9_1_0.dll"};
    for (const wchar_t* dll : kDlls) {
        HMODULE h = GetModuleHandleW(dll);
        if (!h) h = LoadLibraryW(dll);
        if (!h) continue;
        auto fn = reinterpret_cast<XInputGetStateFn>(reinterpret_cast<void*>(GetProcAddress(h, "XInputGetState")));
        if (fn) {
            g_xinputGetState = fn;
            logf("gamepad: XInput loaded from %ls", dll);
            return true;
        }
    }
    logf("gamepad: XInput unavailable (no xinput1_4 / xinput1_3 / xinput9_1_0)");
    return false;
}

// Returns the OR of the buttons held on every connected pad (0 if none). Disconnected user indices
// are only re-probed once a second: XInputGetState on an empty port is notoriously slow.
WORD pollPadButtons(uint64_t nowMs) {
    if (!ensureXInput()) {
        g_padConnected.store(false, std::memory_order_relaxed);
        return 0;
    }
    const bool rescan = (nowMs - g_padLastScanMs) >= 1000;
    if (rescan) g_padLastScanMs = nowMs;
    WORD buttons = 0;
    for (DWORD i = 0; i < 4; ++i) {
        const uint32_t bit = 1u << i;
        if (!(g_padConnectedMask & bit) && !rescan) continue;
        PadState st{};
        if (g_xinputGetState(i, &st) == ERROR_SUCCESS) {
            g_padConnectedMask |= bit;
            buttons |= st.Gamepad.wButtons;
        } else {
            g_padConnectedMask &= ~bit;
        }
    }
    g_padConnected.store(g_padConnectedMask != 0, std::memory_order_relaxed);
    return buttons;
}

// ---- Interactive Save/Load GUI: low-level keyboard / mouse hooks ------------------------------
// The overlay window never takes focus (see dear_diary_overlay.cpp). While the Save/Load card is on screen
// a dedicated thread runs WH_MOUSE_LL + WH_KEYBOARD_LL hooks:
//   * left clicks on the card are swallowed: its controls act on them, the background just absorbs them.
//     Clicks anywhere else (the native slot list included) reach the game untouched;
//   * F3, Ctrl+F and F7 open the search bar / label editor. While typing, every key-down is swallowed and
//     turned into text, so the game never sees it: the layers feed the game's pad from GetAsyncKeyState
//     (that is also what ViceHook's own input blocking hooks), and a key-down swallowed by a LL hook leaves
//     GetAsyncKeyState untouched (verified on Wine 10). Key-ups always pass (harmless: the game never saw
//     the down), so no key can get stuck; repeats of a swallowed key stay swallowed until it is released,
//     so an Enter still held after confirming never reaches the game's own Save/Load.
// Note: Wine queues raw input (WM_INPUT) before the LL hooks run, so a raw-input reader would still see
// those keys; none of the supported layers reads the keyboard that way.
enum GuiInputMode : int { kInputNone = 0, kInputSearch = 1, kInputLabel = 2 };
enum GuiEventType : int {
    kEvClick, kEvChar, kEvBackspace, kEvClearText, kEvEnter, kEvEscape, kEvPaste, kEvStartSearch, kEvStartLabel,
    kEvClickOutside
};
struct GuiEvent {
    int type;
    int value;
};
constexpr size_t kLabelMaxChars = 60;   // larp-save-diary.py LABEL_MAX_LEN
constexpr size_t kSearchMaxChars = 80;

std::atomic<bool> g_optInteractive{true};
std::atomic<int> g_guiMode{kInputNone};     // written by the hook thread (fast path) and the worker
std::atomic<bool> g_guiArmed{false};        // Save/Load open, interactive card on screen
std::atomic<bool> g_guiCanEditLabel{false}; // focused slot has a Dear Diary entry
std::atomic<int> g_guiHover{0};             // packed hit id under the mouse
SRWLOCK g_guiEvLock = SRWLOCK_INIT;
std::vector<GuiEvent> g_guiEvents;

HANDLE g_hookThread = nullptr;
DWORD g_hookThreadId = 0;
HANDLE g_hookReady = nullptr;
constexpr UINT kMsgHooksOn = WM_APP + 0x41;
constexpr UINT kMsgHooksOff = WM_APP + 0x42;
HHOOK g_kbHook = nullptr;
HHOOK g_msHook = nullptr;

// Hook-thread-only keyboard state (modifiers are tracked from the events themselves: swallowed keys never
// reach the async key state)
struct HookKbState {
    bool lshift, rshift, lctrl, rctrl, lalt, ralt, caps;
    bool swallowed[256];  // key-down swallowed, key still held
    bool swallowLUp;      // the matching left-button up is swallowed as well
    HKL layout;
};
HookKbState g_hk = {};
// P2-20: set by the worker on focus loss / end of typing; the hook re-reads the modifiers from the async state
std::atomic<bool> g_hkResync{false};

void pushGuiEvent(int type, int value = 0) {
    AcquireSRWLockExclusive(&g_guiEvLock);
    if (g_guiEvents.size() < 512) g_guiEvents.push_back(GuiEvent{type, value});
    ReleaseSRWLockExclusive(&g_guiEvLock);
}

// Async key state is exact for every key the hook did not swallow (i.e. whenever we are not typing)
void hkResyncModifiers() {
    g_hk.lshift = GetAsyncKeyState(VK_LSHIFT) < 0;
    g_hk.rshift = GetAsyncKeyState(VK_RSHIFT) < 0;
    g_hk.lctrl = GetAsyncKeyState(VK_LCONTROL) < 0;
    g_hk.rctrl = GetAsyncKeyState(VK_RCONTROL) < 0;
    g_hk.lalt = GetAsyncKeyState(VK_LMENU) < 0;
    g_hk.ralt = GetAsyncKeyState(VK_RMENU) < 0;
}

bool hkShift() { return g_hk.lshift || g_hk.rshift; }
bool hkCtrl() { return g_hk.lctrl || g_hk.rctrl; }
bool hkAlt() { return g_hk.lalt || g_hk.ralt; }

void trackModifier(DWORD vk, bool down) {
    switch (vk) {
    case VK_LSHIFT: g_hk.lshift = down; break;
    case VK_RSHIFT: g_hk.rshift = down; break;
    case VK_SHIFT: g_hk.lshift = down; break;
    case VK_LCONTROL: g_hk.lctrl = down; break;
    case VK_RCONTROL: g_hk.rctrl = down; break;
    case VK_CONTROL: g_hk.lctrl = down; break;
    case VK_LMENU: g_hk.lalt = down; break;
    case VK_RMENU: g_hk.ralt = down; break;
    case VK_MENU: g_hk.lalt = down; break;
    case VK_CAPITAL: if (down) g_hk.caps = !g_hk.caps; break;
    default: break;
    }
}

bool isModifierVk(DWORD vk) {
    return vk == VK_SHIFT || vk == VK_LSHIFT || vk == VK_RSHIFT || vk == VK_CONTROL || vk == VK_LCONTROL ||
           vk == VK_RCONTROL || vk == VK_MENU || vk == VK_LMENU || vk == VK_RMENU || vk == VK_CAPITAL ||
           vk == VK_LWIN || vk == VK_RWIN;
}

#ifndef DEARDIARY_PENGVIN  // the legacy Save/Load card and its input hooks are not part of the PengVIn build
LRESULT CALLBACK guiKbProc(int code, WPARAM wp, LPARAM lp) {
    if (code != HC_ACTION) return CallNextHookEx(nullptr, code, wp, lp);
    const auto* k = reinterpret_cast<const KBDLLHOOKSTRUCT*>(lp);
    if ((k->flags & LLKHF_INJECTED) && k->dwExtraInfo == kDiaryInjectTag) return CallNextHookEx(nullptr, code, wp, lp);
    const DWORD vk = k->vkCode & 0xFF;
    const bool down = (wp == WM_KEYDOWN || wp == WM_SYSKEYDOWN);
    // P2-20: outside typing nothing is swallowed, so the async state is authoritative (a Ctrl released
    // during Alt-Tab can never stay "held"); the current event is applied on top of it.
    if (g_hkResync.exchange(false, std::memory_order_acq_rel) ||
        g_guiMode.load(std::memory_order_acquire) == kInputNone) {
        hkResyncModifiers();
    }
    trackModifier(vk, down);
    if (!down) {
        g_hk.swallowed[vk] = false;  // key-ups always pass: the game never saw a swallowed down
        return CallNextHookEx(nullptr, code, wp, lp);
    }
    if (g_hk.swallowed[vk]) return 1;  // auto-repeat of a key we took (e.g. Enter held after confirming)

    const bool armed = g_guiArmed.load(std::memory_order_acquire) && isGameForeground();
    const int mode = g_guiMode.load(std::memory_order_acquire);
    if (!armed) return CallNextHookEx(nullptr, code, wp, lp);
    g_padPrompts.store(false, std::memory_order_relaxed);

    if (mode == kInputNone) {
        // Event first, mode second: the worker's reconciliation then never undoes a start it hasn't seen yet
        if (!hkAlt() && (vk == VK_F3 || (vk == 'F' && hkCtrl()))) {
            pushGuiEvent(kEvStartSearch);
            g_guiMode.store(kInputSearch, std::memory_order_release);
            g_hk.swallowed[vk] = true;
            return 1;
        }
        if (vk == VK_F7 && !hkCtrl() && !hkAlt()) {
            pushGuiEvent(kEvStartLabel);
            if (g_guiCanEditLabel.load(std::memory_order_acquire)) g_guiMode.store(kInputLabel, std::memory_order_release);
            g_hk.swallowed[vk] = true;
            return 1;
        }
        return CallNextHookEx(nullptr, code, wp, lp);
    }

    // Typing: every key-down belongs to the text field
    g_hk.swallowed[vk] = true;
    if (isModifierVk(vk)) return 1;
    const bool ctrl = hkCtrl(), alt = hkAlt();
    switch (vk) {
    case VK_RETURN:
        g_guiMode.store(kInputNone, std::memory_order_release);
        pushGuiEvent(kEvEnter);
        return 1;
    case VK_ESCAPE:
        g_guiMode.store(kInputNone, std::memory_order_release);
        pushGuiEvent(kEvEscape);
        return 1;
    case VK_BACK:
        pushGuiEvent(ctrl ? kEvClearText : kEvBackspace);
        return 1;
    case VK_PACKET:  // Unicode injected by on-screen keyboards: the UTF-16 unit is in scanCode
        if (k->scanCode >= 0x20 && k->scanCode != 0x7F && k->scanCode <= 0xFFFF) pushGuiEvent(kEvChar, int(k->scanCode));
        return 1;
    default:
        break;
    }
    if (ctrl && !alt) {  // shortcuts (Ctrl+Alt is AltGr: characters)
        if (vk == 'V') pushGuiEvent(kEvPaste);
        return 1;
    }
    BYTE ks[256] = {};
    if (hkShift()) ks[VK_SHIFT] = ks[VK_LSHIFT] = 0x80;
    if (ctrl) ks[VK_CONTROL] = ks[VK_LCONTROL] = 0x80;
    if (alt) ks[VK_MENU] = 0x80;
    if (g_hk.ralt) ks[VK_RMENU] = 0x80;
    if (g_hk.caps) ks[VK_CAPITAL] = 0x01;
    WCHAR buf[8] = {};
    const int n = ToUnicodeEx(vk, k->scanCode, ks, buf, 8, 0, g_hk.layout);
    for (int i = 0; i < n && i < 8; ++i) {
        if (buf[i] >= 0x20 && buf[i] != 0x7F) pushGuiEvent(kEvChar, int(buf[i]));
    }
    return 1;
}

LRESULT CALLBACK guiMouseProc(int code, WPARAM wp, LPARAM lp) {
    if (code != HC_ACTION) return CallNextHookEx(nullptr, code, wp, lp);
    const auto* m = reinterpret_cast<const MSLLHOOKSTRUCT*>(lp);
    if ((m->flags & LLMHF_INJECTED) && m->dwExtraInfo == kDiaryInjectTag) return CallNextHookEx(nullptr, code, wp, lp);
    if (wp == WM_LBUTTONUP && g_hk.swallowLUp) {
        g_hk.swallowLUp = false;
        return 1;
    }
    if (!g_guiArmed.load(std::memory_order_acquire) || !isGameForeground()) {
        return CallNextHookEx(nullptr, code, wp, lp);
    }
    if (wp == WM_MOUSEMOVE) {
        const int h = savediary_overlay::hitTest(m->pt.x, m->pt.y);
        g_guiHover.store(h > savediary_overlay::kHitCard ? h : 0, std::memory_order_relaxed);
    } else if (wp == WM_LBUTTONDOWN) {
        g_padPrompts.store(false, std::memory_order_relaxed);
        const int h = savediary_overlay::hitTest(m->pt.x, m->pt.y);
        if (h == savediary_overlay::kHitNone) {
            // Outside the card: the click is the game's. It ends any typing (its keys go back to the game).
            if (g_guiMode.exchange(kInputNone, std::memory_order_acq_rel) != kInputNone) pushGuiEvent(kEvClickOutside);
            return CallNextHookEx(nullptr, code, wp, lp);
        }
        const int kind = savediary_overlay::hitKindOf(h);
        pushGuiEvent(kEvClick, h);
        if (kind == savediary_overlay::kHitSearch) {
            g_guiMode.store(kInputSearch, std::memory_order_release);
        } else if (kind == savediary_overlay::kHitEditLabel && g_guiCanEditLabel.load(std::memory_order_acquire)) {
            g_guiMode.store(kInputLabel, std::memory_order_release);
        }
        g_hk.swallowLUp = true;
        return 1;
    }
    return CallNextHookEx(nullptr, code, wp, lp);
}

void installGuiHooks() {
    if (g_kbHook || g_msHook) return;
    g_hk = HookKbState{};
    hkResyncModifiers();
    g_hk.caps = (GetKeyState(VK_CAPITAL) & 1) != 0;  // toggle state: tracked from the events afterwards
    HWND fg = GetForegroundWindow();
    g_hk.layout = GetKeyboardLayout(fg ? GetWindowThreadProcessId(fg, nullptr) : 0);
    g_kbHook = SetWindowsHookExW(WH_KEYBOARD_LL, guiKbProc, g_selfMod, 0);
    g_msHook = SetWindowsHookExW(WH_MOUSE_LL, guiMouseProc, g_selfMod, 0);
    logf("save/load GUI hooks on (kb=%d mouse=%d, search F3 or Ctrl+F)", int(g_kbHook != nullptr),
         int(g_msHook != nullptr));
}

void removeGuiHooks() {
    if (g_kbHook) UnhookWindowsHookEx(g_kbHook);
    if (g_msHook) UnhookWindowsHookEx(g_msHook);
    if (g_kbHook || g_msHook) logf("save/load GUI hooks off");
    g_kbHook = g_msHook = nullptr;
    g_hk.swallowLUp = false;
}

// LL hooks run on the thread that installed them, which must keep pumping: a dedicated thread blocked in
// GetMessage answers every input event at once (the worker sleeps and paints, it would add latency).
DWORD WINAPI guiHookThreadProc(LPVOID) {
    savediary_overlay::makeThreadDpiAware();  // P2-22: same pixel space as the overlay's hit rectangles
    MSG msg;
    PeekMessageW(&msg, nullptr, WM_USER, WM_USER, PM_NOREMOVE);  // create the queue before anyone posts
    if (g_hookReady) SetEvent(g_hookReady);
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (msg.message == kMsgHooksOn) {
            installGuiHooks();
        } else if (msg.message == kMsgHooksOff) {
            removeGuiHooks();
        } else {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
    removeGuiHooks();
    return 0;
}

bool postGuiHooks(bool on) {
    if (!g_hookThread) {
        if (!on) return true;
        g_hookReady = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        g_hookThread = CreateThread(nullptr, 0, guiHookThreadProc, nullptr, 0, &g_hookThreadId);
        if (!g_hookThread) return false;
        if (g_hookReady) WaitForSingleObject(g_hookReady, 1000);
    }
    return PostThreadMessageW(g_hookThreadId, on ? kMsgHooksOn : kMsgHooksOff, 0, 0) != 0;
}

// Idempotent; called by the worker on exit and by kerosene_addon_shutdown (never under the loader lock)
void stopGuiHookThread() {
    HANDLE th = static_cast<HANDLE>(InterlockedExchangePointer(&g_hookThread, nullptr));
    if (!th) return;
    PostThreadMessageW(g_hookThreadId, WM_QUIT, 0, 0);
    WaitForSingleObject(th, 500);
    CloseHandle(th);
    g_hookThreadId = 0;
    if (HANDLE ev = static_cast<HANDLE>(InterlockedExchangePointer(&g_hookReady, nullptr))) CloseHandle(ev);
}
#else
bool postGuiHooks(bool) { return true; }
void stopGuiHookThread() {}
#endif

std::string toUtf8(const std::wstring& w) {
    if (w.empty()) return "";
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return "";
    std::string out(size_t(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), &out[0], n, nullptr, nullptr);
    return out;
}

// User text for the storage (query / label): one line, no '|' (index field separator), no NEL / LS / PS
// line breaks (P2-17 / P2-18), trimmed. The storage sanitizes again.
std::string cmdTextArg(const std::wstring& w) {
    std::wstring t;
    for (wchar_t ch : w) {
        const bool brk = ch < 0x20 || ch == 0x7F || ch == L'|' || ch == 0x85 || ch == 0x2028 || ch == 0x2029;
        t.push_back(brk ? L' ' : ch);
    }
    return trim(toUtf8(t));
}

// Appends text, keeping at most maxChars codepoints (surrogate pairs count once and are never split)
void appendLimited(std::wstring& text, const std::wstring& add, size_t maxChars) {
    auto cps = [](const std::wstring& s) {
        size_t n = 0;
        for (wchar_t ch : s) if (ch < 0xDC00 || ch > 0xDFFF) ++n;
        return n;
    };
    size_t have = cps(text);
    for (size_t i = 0; i < add.size() && have < maxChars; ++i) {
        const wchar_t ch = add[i];
        if (ch >= 0xD800 && ch <= 0xDBFF) {
            if (i + 1 < add.size()) {
                text.push_back(ch);
                text.push_back(add[++i]);
                ++have;
            }
            continue;
        }
        if (ch >= 0xDC00 && ch <= 0xDFFF) continue;
        text.push_back((ch < 0x20 || ch == 0x7F) ? L' ' : ch);
        ++have;
    }
}

void popLastChar(std::wstring& text) {
    if (text.empty()) return;
    const wchar_t last = text.back();
    text.pop_back();
    if (last >= 0xDC00 && last <= 0xDFFF && !text.empty() && text.back() >= 0xD800 && text.back() <= 0xDBFF) text.pop_back();
}

std::wstring readClipboardText() {
    std::wstring out;
#ifndef DEARDIARY_PENGVIN
    if (!OpenClipboard(nullptr)) return out;
    if (HANDLE h = GetClipboardData(CF_UNICODETEXT)) {
        if (const auto* p = static_cast<const wchar_t*>(GlobalLock(h))) {
            out.assign(p, wcsnlen(p, 4096));
            GlobalUnlock(h);
        }
    }
    CloseClipboard();
    for (wchar_t& ch : out) if (ch < 0x20 || ch == 0x85 || ch == 0x2028 || ch == 0x2029) ch = L' ';
#endif
    return out;
}

// Entry mounted in a vanilla slot (SARC0015 = live autosave); call with g_dataLock held.
// P1-2: a slot that is not in the mounted map is EMPTY: never fall back to "first entry whose origin slot is
// that code" (every New Save is born in SARC0014, so that would hit an old unrelated save).
const Entry* findEntryForSlotLocked(int slotNum) {
    if (slotNum < 0 || slotNum > 15) return nullptr;
    const std::string code = slotCodeForNum(slotNum);
    auto mit = g_mountedSlotToId.find(code);
    if (mit == g_mountedSlotToId.end()) return nullptr;
    auto eit = g_entryById.find(mit->second);
    return eit != g_entryById.end() ? &g_entries[eit->second] : nullptr;
}

// Entry id mounted in a slot right now, "" = empty slot (P1-2)
std::string entryIdForSlot(int slotNum) {
    std::string id;
    AcquireSRWLockShared(&g_dataLock);
    if (const Entry* e = findEntryForSlotLocked(slotNum)) id = e->id;
    ReleaseSRWLockShared(&g_dataLock);
    return id;
}

// Keep the full storage response in the log. The selected checkpoint and
// favorite icon are already shown by the card, next to the correct save.
std::wstring bannerFromToast(const std::string& toast) {
    static const char kPrefix[] = "Dear Diary: ";
    const std::string t = toast.rfind(kPrefix, 0) == 0 ? toast.substr(sizeof(kPrefix) - 1) : toast;
    if (t.find(" armato su ") != std::string::npos) return L"Checkpoint selezionato";
    if (t == "checkpoint disarmato") return L"Riprendi dal salvataggio originale";
    if (t.rfind("nessun checkpoint", 0) == 0) return L"Nessun checkpoint per questa partita";
    if (t.rfind("stella ", 0) == 0) return L"Rimosso dai preferiti";
    if (t.rfind("salvataggio stellinato", 0) == 0) return L"Aggiunto ai preferiti";
    return toWide(t);
}

// Shows a new label at once (card, RAM titles, F4 menu) until the daemon's index.txt confirms it
void applyLabelLocally(const std::string& entryId, const std::string& label) {
    AcquireSRWLockExclusive(&g_dataLock);
    auto it = g_entryById.find(entryId);
    if (it != g_entryById.end()) g_entries[it->second].customLabel = label;
    for (const auto& kv : g_mountedSlotToId) {
        if (kv.second != entryId) continue;
        auto mit = g_slotMeta.find(kv.first);
        if (mit != g_slotMeta.end()) mit->second.customLabel = label;
    }
    ReleaseSRWLockExclusive(&g_dataLock);
}

void sendLabelCmd(const std::string& entryId, const std::string& label) {
    if (entryId.empty()) return;
    postOp([entryId, label](deardiary_storage::Storage& st) { return st.setLabel(entryId, label); });
    applyLabelLocally(entryId, label);
}

savediary_overlay::CardData buildOverlayCardText(int slotNum, bool interactive, int inputMode) {
    savediary_overlay::CardData c;
    c.visible = true;
    c.interactive = interactive;
    c.slotNum = slotNum;
    c.isExistingSlot = (slotNum >= 0 && slotNum <= 15);
    c.isAutosave = (slotNum == 15);
    const std::wstring dir = diaryDir();
    std::wstring mapFull = dir + L"leonida_map.jpg";
    if (fileExists(mapFull)) c.mapPath = mapFull;

    Entry found;
    bool haveEntry = false;
    MapBounds mb{};
    PageInfo pi{};
    ArmedCheckpointUi armed{};
    CheckpointEntry armedCp;
    bool haveArmedCp = false;
    int slotCpCount = 0;
    int slotLatestCpOrd = 0;
    AcquireSRWLockShared(&g_dataLock);
    mb = g_mapBounds;
    pi = g_pageInfo;
    armed = g_armedUi;
    if (c.isExistingSlot) {
        if (const Entry* e = findEntryForSlotLocked(slotNum)) {
            found = *e;
            haveEntry = true;
        }
        if (haveEntry) {
            for (const CheckpointEntry& ce : g_checkpoints) {
                if (ce.baseSaveId == found.id) {
                    ++slotCpCount;
                    if (ce.ord >= slotLatestCpOrd) {
                        slotLatestCpOrd = ce.ord;
                    }
                }
            }
        }
        if (armed.active && !armed.id.empty()) {
            for (const CheckpointEntry& ce : g_checkpoints) {
                if (ce.id == armed.id) {
                    armedCp = ce;
                    haveArmedCp = true;
                    break;
                }
            }
        }
    }
    ReleaseSRWLockShared(&g_dataLock);

    const std::string slotCode = c.isExistingSlot ? slotCodeForNum(slotNum) : "";
    const bool isSlotArmed =
        armed.active && c.isExistingSlot &&
        ((haveEntry && !armed.baseSaveId.empty() && armed.baseSaveId == found.id) ||
         (!armed.mountedSlot.empty() && armed.mountedSlot == slotCode));

    c.mapMinX = mb.minX;
    c.mapMaxX = mb.maxX;
    c.mapMinY = mb.minY;
    c.mapMaxY = mb.maxY;

    // ---- GUI state: search bar, pager ----
    c.searchQuery = toWide(pi.filterQuery);
    c.starredOnly = pi.onlyStarred;
    c.page = pi.page;
    c.totalPages = pi.totalPages;
    c.totalMatching = pi.totalMatching;
    c.inputMode = inputMode;

    // ---- Footer last line: key hints (interactive: the pager row shows the page) ----
    const bool pad = g_optGamepad.load(std::memory_order_relaxed) && g_padConnected.load(std::memory_order_relaxed) &&
                     g_padPrompts.load(std::memory_order_relaxed);
    const bool cpKeysUseful = slotCpCount > 0 || isSlotArmed;
    std::wstring footer;
    if (interactive && inputMode == kInputSearch) {
        footer = pad ? L"Invio  Cerca     Y  Annulla     Ctrl+Backspace  Svuota"
                     : L"Invio  Cerca     Esc  Annulla     Ctrl+Backspace  Svuota     Ctrl+V  Incolla";
    } else if (interactive && inputMode == kInputLabel) {
        footer = L"Invio  Salva     Esc  Annulla     Ctrl+Backspace  Svuota     Ctrl+V  Incolla";
    } else {
        if (interactive) {
            footer = pad ? L"Y  Cerca" : L"Ctrl+F  Cerca";
        } else {
            footer = toWide(strFmt("Pagina %d di %d", pi.page, pi.totalPages));
        }
        footer += pad ? L"     LB RB  Pagina" : L"     PgSu PgGiù  Pagina";
        if (haveEntry) footer += pad ? L"     LS  Preferito" : L"     F1  Preferito";
        if (cpKeysUseful) footer += pad ? L"     X  Checkpoint" : L"     F6  Checkpoint";
    }
    c.pageFooter = footer;

    if (isSlotArmed) {
        c.checkpointBanner = L"Carica la partita per riprendere dal checkpoint " +
                             std::to_wstring(std::max(1, armed.ord));
        c.checkpointBannerKind = 2;
    } else if (slotCpCount > 0) {
        c.checkpointBanner = std::to_wstring(slotCpCount) +
                             (slotCpCount == 1 ? L" disponibile" : L" disponibili") +
                             L"  ·  Ultimo raggiunto " + std::to_wstring(slotLatestCpOrd);
        c.checkpointBannerKind = 1;
    }

    // ---- Footer line 2: temporary notice, else active search / starred-only filter ----
    std::wstring tempBanner = getActiveTempBanner(GetTickCount64());
    if (!tempBanner.empty()) {
        c.filterBanner = tempBanner;
    } else if (!pi.savesRootFound && pi.savesRootStatus == deardiary_storage::SavesRootStatus::Ambiguous) {
        c.filterBanner = isEnglishUi()
                             ? L"Safe mode: multiple save folders. Save manually or set saves_root."
                             : L"Modalit\x00E0 sicura: pi\x00F9 cartelle salvataggi. Salva a mano o imposta saves_root.";
    } else if (!interactive && (!pi.filterQuery.empty() || pi.onlyStarred)) {  // interactive: the search bar shows it
        std::wstring fb = L"Filtro attivo: ";
        if (pi.onlyStarred) fb += L"\x2605 Solo Preferiti";
        if (!pi.filterQuery.empty()) {
            if (pi.onlyStarred) fb += L"  +  ";
            fb += L"\"" + toWide(pi.filterQuery) + L"\"";
        }
        c.filterBanner = fb;
    }

    if (haveEntry) {
        c.hasEntry = true;
        c.canEditLabel = true;
        c.customLabel = toWide(found.customLabel);
        c.activeMissions = toWide(filterActiveMissionsForUi(found.activeMissions));
        c.hasPos = found.hasPos;
        c.starred = found.starred;
        c.isQuicksave = (found.kind == "quicksave");
        c.isAutosave = (found.kind == "autosave" || slotNum == 15) && !c.isQuicksave;
        c.posX = found.pos.x;
        c.posY = found.pos.y;
        std::string head = cleanMission(found);
        if (!found.pct.empty()) head += " (" + found.pct + ")";
        c.headerLeft = toWide(head);
        c.headerRight = toWide(found.timestamp);
        c.shotPath = fullDiaryFilePath(found.shotRel);
        if (found.hasPos) {
            std::string mainPlace = !found.place.empty() ? found.place : (!found.district.empty() ? found.district : "Leonida");
            c.placeTitle = toWide(mainPlace);
            std::string zone;
            if (!found.district.empty()) zone += found.district;
            if (!found.region.empty() && found.region != found.district) {
                if (!zone.empty()) zone += "  -  ";
                zone += found.region;
            }
            c.zoneLine = toWide(zone);
            if (!found.distStr.empty()) c.distLine = toWide("A " + found.distStr + " dal punto");
            std::string state = found.inVehicle ? "In veicolo" : "A piedi";
            if (!found.clockStr.empty()) state = "Ore " + found.clockStr + "  -  " + state;
            c.stateLine = toWide(state);
        } else {
            c.placeTitle = L"Posizione sconosciuta";
        }

        // ---- Armed checkpoint preview: show the checkpoint's own shot + pin, keep the base save explicit ----
        if (isSlotArmed && haveArmedCp) {
            const std::wstring cpShot = fullDiaryFilePath(armedCp.shotRel);
            const bool cpHasPin = armedCp.hasPos || armedCp.hasTriggerPos;
            if (!cpShot.empty() || cpHasPin) {
                const int ord = std::max(1, armedCp.ord);
                c.showingArmedCp = true;
                c.cpBadge = L"Checkpoint " + std::to_wstring(ord);
                if (!cpShot.empty()) c.shotPath = cpShot;
                const Vector3 pin = armedCp.hasPos ? armedCp.pos : armedCp.triggerPos;
                if (cpHasPin) {
                    c.hasPos = true;
                    c.posX = pin.x;
                    c.posY = pin.y;
                }
                const std::string mname = !armedCp.missionName.empty() ? armedCp.missionName : cleanMission(found);
                std::string head = mname;
                if (!armedCp.pct.empty()) head += " (" + armedCp.pct + ")";
                c.headerLeft = toWide(head);
                if (!armedCp.timestamp.empty()) c.headerRight = toWide(armedCp.timestamp);

                c.placeTitle = !armedCp.place.empty() ? toWide(armedCp.place)
                             : !armedCp.district.empty() ? toWide(armedCp.district) : c.cpBadge;
                c.zoneLine = toWide(armedCp.district);
                if (c.zoneLine == c.placeTitle) c.zoneLine.clear();
                c.distLine = armedCp.hasPos ? L"" : L"Inizio missione";
                std::string state = armedCp.manualQs ? "Checkpoint manuale" : "Checkpoint automatico";
                if (!armedCp.clockStr.empty()) state = "Ore " + armedCp.clockStr + "  -  " + state;
                c.stateLine = toWide(state);
                std::string baseLine = "Partita di origine · " + cleanMission(found);
                if (!found.pct.empty()) baseLine += " (" + found.pct + ")";
                c.baseSaveLine = toWide(baseLine);
            }
        }
    } else if (c.isExistingSlot) {
        c.headerLeft = L"Partita salvata";
        c.placeTitle = L"Anteprima non disponibile";
    } else {
        Vector3 lp{};
        bool hasLive = false;
        int inVeh = 0;
        std::string clk;
        AcquireSRWLockShared(&g_liveLock);
        lp = g_livePlayerPos;
        hasLive = g_liveHasPos;
        inVeh = g_liveInVeh;
        clk = g_liveClock;
        ReleaseSRWLockShared(&g_liveLock);

        if (!hasLive) {
            c.headerLeft = L"Nuovo salvataggio";
            c.placeTitle = L"Posizione non disponibile";
            return c;
        }
        c.hasPos = true;
        c.posX = lp.x;
        c.posY = lp.y;
        c.headerLeft = L"Nuovo salvataggio";
        c.placeTitle = L"Posizione attuale";
        std::string st = inVeh ? "In veicolo" : "A piedi";
        if (!clk.empty()) st = "Ore " + clk + "  -  " + st;
        c.stateLine = toWide(st);
    }
    return c;
}

savediary_overlay::CardData buildOverlayCard(int slotNum, bool interactive, int inputMode) {
    savediary_overlay::CardData c = buildOverlayCardText(slotNum, interactive, inputMode);
    c.english = isEnglishUi();
    if (c.english)
        for (std::wstring* t : {&c.placeTitle, &c.distLine, &c.stateLine, &c.pageFooter, &c.filterBanner, &c.checkpointBanner,
                                &c.baseSaveLine, &c.headerLeft})
            *t = toWide(dd_phrases::toEnglish(toUtf8(*t)));
    return c;
}

// ---- Interactive GUI: worker side (text buffers, storage commands) -----------------------------------
struct GuiEditState {
    int mode = kInputNone;
    std::wstring text;
    std::string labelEntryId;  // save being labelled (captured when editing starts)
    int labelSlot = -1;
    uint64_t lastTypeMs = 0;   // caret stays solid while typing
    uint64_t lastExitMs = 0;   // in-screen hotkeys stay quiet right after typing ends
    bool hooksOn = false;
    wchar_t pendingHigh = 0;   // P2-19: high surrogate waiting for its low half (one UTF-16 unit per event)
};

const wchar_t* kReenterHint = L". Riapri il menu per aggiornare la lista.";

void guiEndEdit(GuiEditState& st, uint64_t nowMs) {
    st.mode = kInputNone;
    st.text.clear();
    st.labelEntryId.clear();
    st.labelSlot = -1;
    st.lastExitMs = nowMs;
    st.pendingHigh = 0;
    g_guiMode.store(kInputNone, std::memory_order_release);
    g_hkResync.store(true, std::memory_order_release);  // P2-20: modifiers swallowed while typing
}

void guiBeginSearch(GuiEditState& st, const PageInfo& pi, uint64_t nowMs) {
    if (st.mode != kInputSearch) {
        st.mode = kInputSearch;
        st.text = toWide(pi.filterQuery);  // refine the active query; Ctrl+Backspace / ✕ empties it
        st.labelEntryId.clear();
        st.labelSlot = -1;
    }
    st.lastTypeMs = nowMs;
    g_guiMode.store(kInputSearch, std::memory_order_release);
}

void guiBeginLabel(GuiEditState& st, int slot, uint64_t nowMs) {
    std::string id, label;
    AcquireSRWLockShared(&g_dataLock);
    if (const Entry* e = findEntryForSlotLocked(slot)) {
        id = e->id;
        label = e->customLabel;
    }
    ReleaseSRWLockShared(&g_dataLock);
    if (id.empty()) {
        guiEndEdit(st, nowMs);
        setTempBanner(L"Seleziona un salvataggio per aggiungere un’etichetta", 4000);
        return;
    }
    if (st.mode == kInputLabel && st.labelEntryId == id) return;
    st.mode = kInputLabel;
    st.text = toWide(label);
    st.labelEntryId = id;
    st.labelSlot = slot;
    st.lastTypeMs = nowMs;
    g_guiMode.store(kInputLabel, std::memory_order_release);
}

void guiCommit(GuiEditState& st, uint64_t nowMs) {
    if (st.mode == kInputSearch) {
        const std::string q = cmdTextArg(st.text);
        postOp([q](deardiary_storage::Storage& s) { return s.setFilter(q); });
        setTempBanner(q.empty() ? std::wstring(L"Ricerca rimossa") + kReenterHint
                                : L"Ricerca \x201C" + toWide(q) + L"\x201D applicata" + kReenterHint, 6500);
    } else if (st.mode == kInputLabel && !st.labelEntryId.empty()) {
        std::string label = cmdTextArg(st.text);
        label = utf8Prefix(label, kLabelMaxChars);
        sendLabelCmd(st.labelEntryId, label);
        setTempBanner(label.empty() ? std::wstring(L"Etichetta rimossa")
                                    : L"Etichetta salvata. Riapri il menu per vedere il nuovo titolo.",
                      4500);
    }
    guiEndEdit(st, nowMs);
}

void guiPageOp(StorageOp op, const std::wstring& what) {
    postOp(std::move(op));
    setTempBanner(what + kReenterHint, 6500);
}

void processGuiEvents(GuiEditState& st, int slot, uint64_t nowMs) {
    std::vector<GuiEvent> evs;
    AcquireSRWLockExclusive(&g_guiEvLock);
    evs.swap(g_guiEvents);
    ReleaseSRWLockExclusive(&g_guiEvLock);
    if (evs.empty()) return;

    PageInfo pi{};
    AcquireSRWLockShared(&g_dataLock);
    pi = g_pageInfo;
    ReleaseSRWLockShared(&g_dataLock);

    using namespace savediary_overlay;
    for (const GuiEvent& ev : evs) {
        const size_t limit = st.mode == kInputLabel ? kLabelMaxChars : kSearchMaxChars;
        switch (ev.type) {
        case kEvStartSearch:
            guiBeginSearch(st, pi, nowMs);
            break;
        case kEvStartLabel:
            guiBeginLabel(st, slot, nowMs);
            break;
        case kEvChar:
            if (st.mode != kInputNone) {
                const wchar_t ch = wchar_t(ev.value);
                if (ch >= 0xD800 && ch <= 0xDBFF) {
                    st.pendingHigh = ch;  // P2-19: wait for the low surrogate (next event)
                } else if (ch >= 0xDC00 && ch <= 0xDFFF) {
                    if (st.pendingHigh) appendLimited(st.text, std::wstring{st.pendingHigh, ch}, limit);
                    st.pendingHigh = 0;
                } else {
                    st.pendingHigh = 0;
                    appendLimited(st.text, std::wstring(1, ch), limit);
                }
                st.lastTypeMs = nowMs;
            }
            break;
        case kEvBackspace:
            if (st.mode != kInputNone) popLastChar(st.text);
            st.lastTypeMs = nowMs;
            break;
        case kEvClearText:
            if (st.mode != kInputNone) st.text.clear();
            st.lastTypeMs = nowMs;
            break;
        case kEvPaste:
            if (st.mode != kInputNone) appendLimited(st.text, readClipboardText(), limit);
            st.lastTypeMs = nowMs;
            break;
        case kEvEnter:
            guiCommit(st, nowMs);
            break;
        case kEvEscape:
        case kEvClickOutside:
            if (st.mode != kInputNone) setTempBanner(L"Modifica annullata", 1800);
            guiEndEdit(st, nowMs);
            break;
        case kEvClick: {
            const int kind = hitKindOf(ev.value);
            if (kind == kHitSearch) {
                guiBeginSearch(st, pi, nowMs);
            } else if (kind == kHitEditLabel) {
                guiBeginLabel(st, slot, nowMs);
            } else if (kind == kHitStarOnly) {
                const bool on = !pi.onlyStarred;
                postOp([on](deardiary_storage::Storage& s) { return s.setStarredOnly(on); });
                pi.onlyStarred = on;  // a second click before the reload toggles back
                setTempBanner(std::wstring(on ? L"\x2605 Solo preferiti" : L"Tutti i salvataggi") + kReenterHint, 6500);
            } else if (kind == kHitClear) {
                if (st.mode == kInputSearch && !st.text.empty()) {
                    st.text.clear();  // keep typing a new query
                    st.lastTypeMs = nowMs;
                } else if (!pi.filterQuery.empty() || pi.onlyStarred) {
                    if (st.mode == kInputSearch) guiEndEdit(st, nowMs);
                    postOp([](deardiary_storage::Storage& s) {
                        s.setStarredOnly(false);
                        return s.setFilter("");
                    });
                    pi.filterQuery.clear();
                    pi.onlyStarred = false;
                    setTempBanner(std::wstring(L"Ricerca e filtro \x2605 rimossi") + kReenterHint, 6500);
                } else if (st.mode == kInputSearch) {
                    guiEndEdit(st, nowMs);
                }
            } else if (kind == kHitPagePrev || kind == kHitPageNext || kind == kHitPageNum) {
                if (st.mode != kInputNone) guiEndEdit(st, nowMs);
                if (kind == kHitPagePrev) {
                    guiPageOp([](deardiary_storage::Storage& s) { return s.prevPage(); }, L"Pagina precedente caricata");
                } else if (kind == kHitPageNext) {
                    guiPageOp([](deardiary_storage::Storage& s) { return s.nextPage(); }, L"Pagina successiva caricata");
                } else {
                    const int n = hitValueOf(ev.value);
                    guiPageOp([n](deardiary_storage::Storage& s) { return s.setPage(n); },
                              toWide(strFmt("Pagina %d caricata", n)));
                }
            } else if (kind == kHitCard) {
                if (st.mode != kInputNone) guiEndEdit(st, nowMs);  // click on the card background = blur
            }
            break;
        }
        default:
            break;
        }
    }
}

// Keeps the hook's fast-path mode in step with the editor: a start the worker refused, or dropped because
// the card was hidden meanwhile, must never leave the hook swallowing keys. The hook pushes its event
// before switching mode, so "no editor, no pending event, mode set" is always stale.
void reconcileGuiMode(const GuiEditState& st) {
    if (st.mode != kInputNone || g_guiMode.load(std::memory_order_acquire) == kInputNone) return;
    AcquireSRWLockShared(&g_guiEvLock);
    const bool pending = !g_guiEvents.empty();
    ReleaseSRWLockShared(&g_guiEvLock);
    if (!pending) g_guiMode.store(kInputNone, std::memory_order_release);
}

// Executes the queued storage commands (worker thread only) and routes their toasts
void runPendingOps(bool slOpen) {
    std::deque<PendingOp> ops;
    AcquireSRWLockExclusive(&g_opLock);
    ops.swap(g_ops);
    ReleaseSRWLockExclusive(&g_opLock);
    for (PendingOp& op : ops) {
        std::string toast;
        try {
            toast = op.fn(g_storage);
        } catch (...) {
            toast = "Dear Diary: errore interno, comando ignorato";
            logf("storage command threw");
        }
        if (toast.empty()) continue;
        logf("%s", toast.c_str());
        if (op.banner && slOpen) setTempBanner(bannerFromToast(toast), 2600);
        else queueToast(toast);
    }
}

// Pins this module in memory: FreeLibrary can no longer unmap code a thread or a patch may still use.
void pinSelfModule(const char* why) {
    HMODULE h = nullptr;
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                           reinterpret_cast<LPCWSTR>(&pinSelfModule), &h)) {
        logf("module pinned (%s)", why);
    }
}

// ---- "Replay Missioni" (deardiary_replay_ui): worker thread only --------------------------------------
// E2E harness hooks (tools/e2e/run-case.sh, headless gamescope: the input script only drives a pad). Inert unless
// the variable is set in the game's environment; read once by the worker, never from DllMain.
//   DEARDIARY_E2E_SNAPSHOT_AT=<s>        one manual snapshot (shots/<id>.jpg) <s> s after the worker started
//   DEARDIARY_E2E_PAUSE_TIMING=1         Replay Missioni: frame gaps / memory after each SCRN_PauseMenu read
//   DEARDIARY_E2E_PAUSE_PLAN=a,b,...     Replay Missioni: per pause read, "vanilla" (pass-through) or "ours"
//   DEARDIARY_REPLAY_SIDE=0              Replay Missioni without the side missions pages (story only)
//   DEARDIARY_REPLAY_ROWS=full           Replay Missioni with full rows (divider + marquee; risks ~6482 fwui pool cap)
uint64_t e2eEnvSeconds(const char* name) {
    char buf[32] = {};
    const DWORD n = GetEnvironmentVariableA(name, buf, sizeof(buf));
    if (n == 0 || n >= sizeof(buf)) return 0;
    const long long v = std::atoll(buf);
    return v > 0 ? uint64_t(v) : 0;
}

std::string e2eEnvString(const char* name) {
    char buf[256] = {};
    const DWORD n = GetEnvironmentVariableA(name, buf, sizeof(buf));
    return n == 0 || n >= sizeof(buf) ? std::string() : std::string(buf, n);
}

// OnLaunch of the native Replay Missioni pages (worker thread, inside deardiary_replay_ui::tick): arms ANY catalog
// mission / checkpoint (fields 17..20 = run mode, character, mission default, loadout) and pushes it to the
// launch interceptor right away. The checkpoint row's own FlowOp exit_to_game closes the pause menu, so the hub
// and the launcher (tickCheckpointRuntime 3b / 3c) run again in the live session.
bool onReplayUiLaunch(const deardiary_replay_ui::LaunchRequest& r, std::string& toast) {
    const bool en = isEnglishUi();
    if (!g_backendReady.load(std::memory_order_acquire)) {
        toast = en ? "Storage not ready yet" : "Archivio non ancora pronto";
        queueToast(toast);
        return false;
    }
    if (!g_storage.savesRootFound()) {
        const bool ambig = g_storage.savesRootStatus() == deardiary_storage::SavesRootStatus::Ambiguous;
        toast = ambig ? (en ? "Safe mode: multiple save folders. Save manually once or set saves_root in config.ini."
                            : "Modalit\xC3\xA0 sicura: pi\xC3\xB9 cartelle salvataggi. Salva a mano o imposta saves_root in config.ini.")
                      : (en ? "Safe mode: saves folder not found. Cannot create safety backup."
                            : "Modalit\xC3\xA0 sicura: cartella salvataggi non trovata. Impossibile creare la copia di sicurezza.");
        queueToast(toast);
        return false;
    }
    AcquireSRWLockShared(&g_dataLock);
    const std::string previousId = g_armedUi.id;
    ReleaseSRWLockShared(&g_dataLock);
    toast = g_storage.armCatalogMission(r.missionScript, r.checkpointHash, r.ord, r.storyResume, r.charChoice,
                                        r.loadoutPreset);
    syncSnapshotFromStorage(true);
    AcquireSRWLockShared(&g_dataLock);
    const ArmedCheckpointUi armed = g_armedUi;
    ReleaseSRWLockShared(&g_dataLock);
    const bool ok = armed.active && armed.id != previousId && armed.missionScript == r.missionScript &&
                    (r.checkpointHash == 0 || armed.checkpointHash == r.checkpointHash);
    logf("Replay Missioni: %s \"%s\" %08X CP #%d [%08X] char=%u default=%u loadout=%s -> %s (%s)",
         r.storyResume ? "Riprendi Storia" : "Avvia Replay", r.missionTitle.c_str(), r.missionScript, r.ord,
         r.checkpointHash, unsigned(r.charChoice), unsigned(r.missionDefaultChar),
         deardiary_loadout::presetName(r.loadoutPreset), ok ? "armed" : "refused", toast.c_str());
    if (ok) {
        queueToast((r.storyResume ? "Riprendi Storia · " : armed.replayLaunch ? "Replay · " : "Missione · ") + r.missionTitle);
    } else {
        if (toast.rfind("Dear Diary: ", 0) == 0) toast.erase(0, 12);
        if (!toast.empty()) queueToast(toast);
    }
    return ok;
}

// Direct Save / Load executor (script fiber, triggered by native Partita > Salva / Carica)
// op: 0 = idle, 1 = manual save to SARC0014, 2 = direct load of g_directSlSlot (0..15)
std::atomic<int> g_directSlOp{0};
std::atomic<bool> g_directLoadPending{false};
std::atomic<int> g_directSlSlot{14};
std::atomic<uint64_t> g_directSlStartMs{0};
std::atomic<bool> g_directSlBegun{false};
std::atomic<bool> g_directSlStarted{false};

bool recordLiveCheckpointNow(bool fromQuickSave);
void updateLivePos();

std::vector<deardiary_replay_ui::SaveItem> provideVaultSaves() {
    std::vector<deardiary_replay_ui::SaveItem> out;
    auto fmtShortDt = [](const std::string& ts) -> std::string {
        if (ts.size() >= 16 && ts[4] == '-' && ts[7] == '-')
            return ts.substr(8, 2) + "/" + ts.substr(5, 2) + " " + ts.substr(11, 5);
        return "";
    };
    auto stripAutoPrefix = [](std::string s) {
        static const char* const kPfx[] = {"(Salvataggio automatico) ", "(Autosave) ", "Salvataggio automatico - "};
        for (const char* p : kPfx) {
            const size_t n = std::strlen(p);
            if (s.rfind(p, 0) == 0) {
                s.erase(0, n);
                break;
            }
        }
        return s;
    };
    AcquireSRWLockShared(&g_dataLock);
    out.reserve(g_entries.size() + g_checkpoints.size());
    for (const Entry& e : g_entries) {
        if (e.kind == "snapshot") continue;  // manual snapshots have no SARC file to load
        deardiary_replay_ui::SaveItem s;
        s.id = e.id;
        s.title = !e.customLabel.empty() ? e.customLabel
                                         : (!e.mission.empty() ? stripAutoPrefix(e.mission) : e.id);
        std::string sub;
        if (!e.place.empty()) sub = e.place;
        else if (!e.district.empty()) sub = e.district;
        const std::string dt = fmtShortDt(e.timestamp);
        if (!dt.empty()) {
            if (!sub.empty()) sub += " ";
            sub += dt;
        }
        s.subtitle = std::move(sub);
        s.kind = e.kind;
        s.starred = e.starred;
        s.isCheckpoint = false;
        s.mission = stripAutoPrefix(e.mission);
        s.pct = e.pct;
        s.place = e.place;
        s.district = e.district;
        s.region = e.region;
        s.clockStr = e.clockStr;
        s.timestamp = e.timestamp;
        s.activeMissions = filterActiveMissionsForUi(e.activeMissions);
        s.shotRel = e.shotRel;
        s.x = e.pos.x;
        s.y = e.pos.y;
        s.hasCoords = e.hasPos;
        out.push_back(std::move(s));
    }
    for (const CheckpointEntry& c : g_checkpoints) {
        if (c.baseSaveId.empty()) continue;  // needs a base save in the Vault to load + resume
        deardiary_replay_ui::SaveItem s;
        s.id = c.id;
        s.baseSaveId = c.baseSaveId;
        s.title = !c.missionName.empty() ? c.missionName : c.missionScriptStr;
        std::string sub;
        if (!c.scene.empty()) sub = c.scene;
        else if (!c.place.empty()) sub = c.place;
        const std::string dt = fmtShortDt(c.timestamp);
        if (!dt.empty()) {
            if (!sub.empty()) sub += " ";
            sub += dt;
        }
        s.subtitle = std::move(sub);
        s.kind = "checkpoint";
        s.starred = c.starred;
        s.isCheckpoint = true;
        s.mission = c.missionName;
        s.pct = c.pct;
        s.place = c.place;
        s.district = c.district;
        s.clockStr = c.clockStr;
        s.timestamp = c.timestamp;
        s.cpScene = c.scene;
        s.cpOrd = c.ord;
        s.shotRel = c.shotRel;
        s.x = c.pos.x;
        s.y = c.pos.y;
        s.hasCoords = c.hasPos;
        out.push_back(std::move(s));
    }
    ReleaseSRWLockShared(&g_dataLock);
    // Keep newest-first across both normal saves and Savegame+ mid-mission checkpoints
    std::stable_sort(out.begin(), out.end(), [](const deardiary_replay_ui::SaveItem& a,
                                                const deardiary_replay_ui::SaveItem& b) {
        return a.timestamp > b.timestamp;
    });
    return out;
}

bool onReplayUiSaveGame(std::string& toast) {
    if (!g_backendReady.load(std::memory_order_acquire) || !g_storage.savesRootFound()) {
        toast = "Archivio salvataggi non pronto";
        queueToast(toast);
        return false;
    }
    if (!g_base) {
        toast = "Base immagine non disponibile";
        queueToast(toast);
        return false;
    }
    g_directSlSlot.store(14, std::memory_order_relaxed);
    g_directSlBegun.store(false, std::memory_order_release);
    g_directSlStarted.store(false, std::memory_order_release);
    g_directSlStartMs.store(GetTickCount64(), std::memory_order_relaxed);
    g_directSlOp.store(1, std::memory_order_release);
    toast = "Salvataggio in corso...";
    queueToast(toast);
    return true;
}

bool onReplayUiLoadSave(const std::string& saveId, bool isCheckpoint, std::string& toast) {
    if (!g_backendReady.load(std::memory_order_acquire) || !g_storage.savesRootFound()) {
        const bool en = isEnglishUi();
        const bool ambig = g_backendReady.load(std::memory_order_acquire) &&
                           g_storage.savesRootStatus() == deardiary_storage::SavesRootStatus::Ambiguous;
        toast = ambig ? (en ? "Safe mode: multiple save folders. Save manually once or set saves_root in config.ini."
                            : "Modalit\xC3\xA0 sicura: pi\xC3\xB9 cartelle salvataggi. Salva a mano o imposta saves_root in config.ini.")
                      : (en ? "Saves archive not ready (safe mode)" : "Archivio salvataggi non pronto (modalit\xC3\xA0 sicura)");
        queueToast(toast);
        return false;
    }
    if (!g_base) {
        toast = "Base immagine non disponibile";
        queueToast(toast);
        return false;
    }
    std::string targetVaultId = saveId;
    struct DirectLoadPendingGuard {
        DirectLoadPendingGuard() { g_directLoadPending.store(true, std::memory_order_release); }
        ~DirectLoadPendingGuard() { g_directLoadPending.store(false, std::memory_order_release); }
    } pendingGuard;
    if (isCheckpoint) {
        // 2e Savegame+: arm the checkpoint in Story Resume mode (live session: keeps player outfits & story progress
        // when the mission finishes; if Story Resume fails, tickCheckpointRuntime falls back to direct launch / warp).
        const std::string armMsg = g_storage.armCheckpoint(saveId, "story");
        syncSnapshotFromStorage(true);
        std::string baseId;
        bool armedOk = false;
        AcquireSRWLockShared(&g_dataLock);
        if (g_armedUi.active && g_armedUi.id == saveId) {
            baseId = g_armedUi.baseSaveId;
            armedOk = !baseId.empty();
        }
        ReleaseSRWLockShared(&g_dataLock);
        if (!armedOk) {
            toast = armMsg.empty() ? "Impossibile armare il Savegame+" : armMsg;
            if (toast.rfind("Dear Diary: ", 0) == 0) toast.erase(0, 12);
            queueToast(toast);
            return false;
        }
        targetVaultId = std::move(baseId);
        g_resetReplayDone.store(true, std::memory_order_release);
    } else {
        // Disarm any stale checkpoint so a normal save loads into free roam cleanly
        bool hadArmed = false;
        AcquireSRWLockShared(&g_dataLock);
        hadArmed = g_armedUi.active;
        ReleaseSRWLockShared(&g_dataLock);
        if (hadArmed) g_storage.disarmCheckpoint();
    }
    std::string err;
    const int slot = g_storage.mountSaveForDirectLoad(targetVaultId, err);
    if (slot < 0) {
        if (isCheckpoint) {
            g_storage.disarmCheckpoint();
            syncSnapshotFromStorage(true);
        }
        toast = err.empty() ? "Impossibile preparare il salvataggio" : err;
        queueToast(toast);
        return false;
    }
    syncSnapshotFromStorage(true);
    g_directSlSlot.store(slot, std::memory_order_relaxed);
    g_directSlBegun.store(false, std::memory_order_release);
    g_directSlStarted.store(false, std::memory_order_release);
    g_directSlStartMs.store(GetTickCount64(), std::memory_order_relaxed);
    g_directSlOp.store(2, std::memory_order_release);
    toast = isCheckpoint ? "Savegame+: caricamento + ripresa missione..." : "Caricamento salvataggio...";
    queueToast(toast);
    return true;
}

bool onReplayUiToggleStarSave(const std::string& saveId, bool isCheckpoint, std::string& toast) {
    if (!g_backendReady.load(std::memory_order_acquire)) {
        toast = "Archivio non ancora pronto";
        return false;
    }
    toast = isCheckpoint ? g_storage.toggleStarCheckpoint(saveId) : g_storage.toggleStar(saveId);
    syncSnapshotFromStorage(true);
    std::string clean = toast;
    if (clean.rfind("Dear Diary: ", 0) == 0) clean.erase(0, 12);
    if (!clean.empty()) queueToast(clean);
    return true;
}

bool onReplayUiDeleteSave(const std::string& saveId, bool isCheckpoint, std::string& toast) {
    if (!g_backendReady.load(std::memory_order_acquire)) {
        toast = "Archivio non ancora pronto";
        return false;
    }
    bool ok = true;
    toast = isCheckpoint ? g_storage.deleteCheckpoint(saveId) : g_storage.deleteEntry(saveId, &ok);
    syncSnapshotFromStorage(true);
    std::string clean = toast;
    if (clean.rfind("Dear Diary: ", 0) == 0) clean.erase(0, 12);
    if (!clean.empty()) queueToast(clean);
    return ok;
}

void onReplayUiFocusSave(const deardiary_replay_ui::SaveItem& sv) {
    deardiary_txd::PreviewRequest req;
    req.key = sv.id;
    if (!sv.shotRel.empty()) req.shotPath = fullDiaryFilePath(sv.shotRel);
    std::wstring dir = diaryDir();
    if (!dir.empty() && dir.back() != L'\\' && dir.back() != L'/') dir.push_back(L'\\');
    if (!dir.empty()) req.mapPath = dir + L"leonida_map.jpg";
    const bool en = isEnglishUi();
    req.english = en;
    req.title = sv.title.empty() ? sv.id : sv.title;
    {
        std::string d;
        std::string kindLbl = sv.isCheckpoint ? (en ? "Savegame+ (Mission)" : "Savegame+ (Missione)")
                            : sv.kind == "quicksave" ? "QuickSave"
                            : sv.kind == "autosave" ? "Autosave"
                            : (en ? "Manual save" : "Salvataggio manuale");
        if (!sv.pct.empty()) kindLbl += "  \xC2\xB7  " + sv.pct;
        d += kindLbl;
        if (sv.isCheckpoint) {
            d += "\nCheckpoint #" + std::to_string(sv.cpOrd > 0 ? sv.cpOrd : 1);
            // Only readable names: many scenes are the game's internal ones (ob_boat_...).
            if (!sv.cpScene.empty() && sv.cpScene.find_first_of("_@") == std::string::npos) d += "  \xE2\x80\x94  " + sv.cpScene;
        } else if (!sv.mission.empty() && sv.mission != sv.title) {
            d += std::string(en ? "\nMission: " : "\nMissione: ") + sv.mission;
        }
        std::string loc;
        if (!sv.place.empty()) loc = sv.place;
        if (!sv.district.empty() && sv.district != sv.place) {
            if (!loc.empty()) loc += "  \xC2\xB7  ";
            loc += sv.district;
        }
        if (!sv.region.empty() && sv.region != sv.district) {
            if (!loc.empty()) loc += " (" + sv.region + ")";
            else loc = sv.region;
        }
        if (!loc.empty()) d += std::string(en ? "\nLocation: " : "\nLuogo: ") + loc;
        std::string when;
        if (!sv.clockStr.empty()) when = std::string(en ? "Time " : "Ore ") + sv.clockStr;
        if (!sv.timestamp.empty()) {
            if (!when.empty()) when += "  \xC2\xB7  ";
            when += sv.timestamp;
        }
        if (!when.empty()) d += "\n" + when;
        if (!sv.activeMissions.empty()) d += std::string(en ? "\nActive: " : "\nAttive: ") + sv.activeMissions;
        req.detailText = std::move(d);
    }
    AcquireSRWLockShared(&g_dataLock);
    req.mapMinX = g_mapBounds.minX;
    req.mapMaxX = g_mapBounds.maxX;
    req.mapMinY = g_mapBounds.minY;
    req.mapMaxY = g_mapBounds.maxY;
    ReleaseSRWLockShared(&g_dataLock);
    req.x = sv.x;
    req.y = sv.y;
    req.hasCoords = sv.hasCoords;
    req.starred = sv.starred;
    req.isCheckpoint = sv.isCheckpoint;
    deardiary_txd::preparePreview(req);
}

void onReplayUiFocusPreview(const deardiary_replay_ui::PreviewTarget& pt) {
    deardiary_txd::PreviewRequest req;
    req.key = pt.key;
    if (!pt.shotRel.empty()) req.shotPath = fullDiaryFilePath(pt.shotRel);
    std::wstring dir = diaryDir();
    if (!dir.empty() && dir.back() != L'\\' && dir.back() != L'/') dir.push_back(L'\\');
    if (!dir.empty()) req.mapPath = dir + L"leonida_map.jpg";
    req.title = pt.title;
    req.detailText = pt.detailText;
    req.english = isEnglishUi();
    AcquireSRWLockShared(&g_dataLock);
    req.mapMinX = g_mapBounds.minX;
    req.mapMaxX = g_mapBounds.maxX;
    req.mapMinY = g_mapBounds.minY;
    req.mapMaxY = g_mapBounds.maxY;
    ReleaseSRWLockShared(&g_dataLock);
    req.x = pt.x;
    req.y = pt.y;
    req.hasCoords = pt.hasCoords;
    req.starred = pt.starred;
    req.isCheckpoint = pt.isCheckpoint;
    deardiary_txd::preparePreview(req);
}

#include "ethanol_bridge.inc"

void tickDirectSaveLoad() {
#ifdef DD_RUNTIME
    deardiary_txd::tickOnGameThread();
    const int op = g_directSlOp.load(std::memory_order_acquire);
    if (op == 0) return;
    if (!g_base || DLC::GET_IS_LOADING_SCREEN_ACTIVE()) return;
    const uint64_t nowMs = GetTickCount64();
    const uint64_t startMs = g_directSlStartMs.load(std::memory_order_relaxed);
    if (nowMs > startMs && nowMs - startMs < 500) return;  // wait for pause menu to finish closing
    g_directSlOp.store(0, std::memory_order_release);
    const int slot = g_directSlSlot.load(std::memory_order_relaxed);
    if (op == 1) {
        // 2e Savegame+: if currently inside an active mission, save a playable mid-mission checkpoint!
        if (cpReady()) {
            const auto rt = deardiary_cp::getRuntimeInfo(g_base);
            if (rt.activeMissionScript != 0 && rt.liveCheckpoint != 0) {
                logf("direct save: in-mission detected (script=%08X cp=%08X) -> Savegame+ checkpoint",
                     rt.activeMissionScript, rt.liveCheckpoint);
                recordLiveCheckpointNow(true);
                return;
            }
        }
        updateLivePos();
        postOp([](deardiary_storage::Storage& s) { return s.tagQuickSave(); });
        const BOOL queued = MISC::_QUEUE_SAVEGAME_OPERATION(0);
        logf("direct save: _QUEUE_SAVEGAME_OPERATION(0) -> %d", int(queued));
        if (!queued) {
            if (!recordLiveCheckpointNow(true)) queueToast("Salvataggio non disponibile ora");
        }
    } else if (op == 2) {
        using QueueLoadFn = void (DD_GAMEABI*)(int);
        logf("direct load: QueueDirectLoad(slot=%d)", slot);
        reinterpret_cast<QueueLoadFn>(g_base + deardiary_rva::kQueueDirectLoadRva)(slot);
    }
#endif
}

void ensureReplayUi() {
#ifdef DD_RUNTIME
    if (g_replayUiInstalled || !cpReady() || !g_backendReady.load(std::memory_order_acquire)) return;
    deardiary_replay_ui::Config cfg;
    cfg.catalog = [] {
        auto cat = g_storage.getCatalogMissions();
        refreshCompletionQueries(cat);
        return cat;
    };
    cfg.completion = provideMissionCompletion;
    cfg.onLaunch = onReplayUiLaunch;
    cfg.saves = provideVaultSaves;
    cfg.onSaveGame = onReplayUiSaveGame;
    cfg.onLoadSave = onReplayUiLoadSave;
    cfg.onToggleStarSave = onReplayUiToggleStarSave;
    cfg.onDeleteSave = onReplayUiDeleteSave;
    cfg.onFocusSave = onReplayUiFocusSave;
    cfg.onFocusPreview = onReplayUiFocusPreview;
    cfg.log = replayUiLogSink;
    deardiary_txd::init(g_base, logf);
    // Populate completion queries & Vault-finished titles before pre-staging the newest save preview
    refreshCompletionQueries(g_storage.getCatalogMissions());
    // Pre-stage the newest save's preview so dd_diary_txd / dd_preview is created before the first Pause open
    {
        auto initSaves = provideVaultSaves();
        if (!initSaves.empty()) onReplayUiFocusSave(initSaves[0]);
    }
    cfg.presentCount = deardiary_capture::presentCount;
    // E2E / tuning knobs (inert unless set in the game's environment), see e2eEnvSeconds above
    cfg.measurePauseOpen = e2eEnvSeconds("DEARDIARY_E2E_PAUSE_TIMING") != 0;
    cfg.pausePlan = e2eEnvString("DEARDIARY_E2E_PAUSE_PLAN");
    cfg.replaceSaveLoad = e2eEnvString("DEARDIARY_NATIVE_SAVELOAD") != "0";
    cfg.includeSide = e2eEnvString("DEARDIARY_REPLAY_SIDE") != "0";
    cfg.slimRows = e2eEnvString("DEARDIARY_REPLAY_ROWS") != "full";
    cfg.english = isEnglishUi();
    cfg.showAllMissions = g_optShowAllMissions.load(std::memory_order_acquire);
#ifdef DEARDIARY_PENGVIN
    cfg.hostRunOptions = true;  // Pause > PengVIn > Mods > Dear Diary
#endif
    g_replayUiInstalled = true;  // one attempt: install() reports per-hook failures in status()
    deardiary_replay_ui::install(g_base, cfg);
    const deardiary_replay_ui::Status st = deardiary_replay_ui::status();
    logf("Replay Missioni ready: UiEventMgr::Post=%s RBF factory=%s%s%s", deardiary_replay_ui::hookStateName(st.uiPost),
         deardiary_replay_ui::hookStateName(st.rbfFactory), st.lastError.empty() ? "" : " - ", st.lastError.c_str());
#endif
}

DWORD WINAPI workerProc(LPVOID) {
    Sleep(50);
    savediary_overlay::makeThreadDpiAware();  // P2-22: card, hit rectangles and capture rects in physical pixels
    // Standalone under ViceHook (no Kerosene): nobody calls kerosene_addon_shutdown before an unload, so the
    // module is pinned and DllMain(DETACH) only ever runs at process exit (P0-3).
    if (g_standaloneScriptReg) pinSelfModule("standalone, no Kerosene: teardown only at process exit");

    uint64_t nextBackendTryMs = 0;
    uint64_t lastStoragePollMs = 0;
    uint64_t lastLiveShotMs = 0;
    bool liveShotWasOn = true;
    const uint64_t workerStartMs = GetTickCount64();
    uint64_t e2eSnapshotAtMs = e2eEnvSeconds("DEARDIARY_E2E_SNAPSHOT_AT") * 1000;
    if (e2eSnapshotAtMs) logf("E2E hooks: snapshot at %llus", (unsigned long long)(e2eSnapshotAtMs / 1000));
#ifdef DD_RUNTIME
    int lastReplayUiCtx = 0;  // 0 none, 1 pause menu, 2 Save/Load (log on change only)
    uint64_t presentsAtLastTick = 0;  // D3D12 Present count when the script fiber last ticked
    uint64_t lastCpInstallTryMs = 0;
#endif

    bool slOpen = false;
    int lastMode = kModeLoad;
    int lastRow = -1, lastSlot = -1;
    uint64_t lastEvSeq = 0;
    uint64_t slOpenedUiSeq = 0;
    int lastTitleHits = 0;

    // Auto-focus empty slot when opening Save screen
    int autoEmptyTargetRow = -1;
    uint64_t autoEmptyStartMs = 0;
    uint64_t autoEmptyLastStepMs = 0;
    int autoEmptySteps = 0;

    // Save/Load screen hotkey edge tracking (keyboard + XInput gamepad)
    bool prevStarDown = false;
    bool prevPgUpDown = false;
    bool prevPgDnDown = false;
    bool prevCpKeyDown = false;
    WORD prevPadButtons = 0xFFFF;

    // Interactive GUI (search bar, label editor, pager)
    GuiEditState gui;

#if defined(DEARDIARY_ENABLE_LAB) && defined(DD_RUNTIME)
    // Checkpoint Lab auto-capture tracking
    bool labInitTracked = false;
    uint8_t labPrevMf = 0;
    int32_t labPrevCp = 0;
    uint64_t labLastAutoMs = 0;
#endif

    while (!g_stopThread.load(std::memory_order_acquire)) {
        const uint64_t nowMs = GetTickCount64();

        // ---- Standalone storage: vault new saves FIRST, then the queued commands, then the UI mirror ----
        if (!g_backendReady.load(std::memory_order_acquire) && nowMs >= nextBackendTryMs) {
            if (!ensureBackend()) nextBackendTryMs = nowMs + 5000;
        }
        if (g_backendReady.load(std::memory_order_acquire)) {
            // D3D12 Present hooks (zero-flash screenshots): from this thread only, once the game's scripts run
            // (the renderer exists by then). Rate limited and cheap once installed.
            if (g_uiTickSeq.load(std::memory_order_acquire) > 0) deardiary_capture::ensureD3D12Hooks();
            const deardiary_storage::LivePos live = liveposSnapshot(nowMs);
            // Pre-pause live frame in RAM (no live_pos.txt, P2-24); called out of world too, so that a grab
            // taken just before ESC is discarded.
            const bool liveShotOn = g_optLiveShot.load(std::memory_order_relaxed);
            if (liveShotOn && nowMs - lastLiveShotMs >= 500) {
                lastLiveShotMs = nowMs;
                deardiary_capture::updateLiveFrameIfDue(live.inWorld && live.valid, live.pos.x, live.pos.y);
            } else if (!liveShotOn && liveShotWasOn) {
                deardiary_capture::invalidateLiveFrame();
            }
            liveShotWasOn = liveShotOn;

            if (nowMs - lastStoragePollMs >= 350) {
                lastStoragePollMs = nowMs;
                std::string toast;
                try {
                    toast = g_storage.pollNewSaves(live, captureShotForEntry);
                } catch (...) {
                    logf("storage poll threw");
                }
                if (!toast.empty()) {
                    logf("%s", toast.c_str());
                    queueToast(toast);
                }
            }
            if (e2eSnapshotAtMs && nowMs - workerStartMs >= e2eSnapshotAtMs) {
                e2eSnapshotAtMs = 0;
                logf("E2E: manual snapshot (capture backend %s)", deardiary_capture::activeBackend());
                postOp([](deardiary_storage::Storage& s) {
                    return s.recordManualSnapshot(liveposSnapshot(GetTickCount64()), captureShotForEntry);
                });
            }
            runPendingOps(slOpen);
            try { ethanolWorker(nowMs); }
            catch (...) { g_switchPhase.store(SwitchPhase::idle); logf("Ethanol live: worker error"); }
            syncSnapshotFromStorage(true);  // no-op unless the revision moved
        }

#ifdef DD_RUNTIME
        if (g_hookState.load(std::memory_order_acquire) == 0) {
            ensureNativeHooks();
        } else if (cpReady() && !g_cpPatched.load(std::memory_order_acquire) && nowMs - lastCpInstallTryMs >= 1000) {
            lastCpInstallTryMs = nowMs;
            g_cpPatched.store(deardiary_cp::installLaunchHook(g_base), std::memory_order_release);
        }
        ensureReplayUi();

        // The script fiber is frozen while the pause menu is up: flush any staged TXD preview upload here
        if (deardiary_replay_ui::isSplitScreenActive()) {
            deardiary_txd::tickOnGameThread();
        }
        const int hits = g_titleHookHits.load(std::memory_order_relaxed);
        if (hits != lastTitleHits) {
            lastTitleHits = hits;
            logf("saveload_scene RAM titles enriched (total=%d)", hits);
        }

        if (g_uiPatched) {
            bool sceneOpen = g_slSceneOpen.load(std::memory_order_acquire);
            // Safety net: if gameplay UI fiber resumed ticking (player exited pause back to world), auto-close overlay
            if (sceneOpen && slOpen) {
                const uint64_t curSeq = g_uiTickSeq.load(std::memory_order_acquire);
                const uint64_t lastTickMs = g_uiTickMs.load(std::memory_order_acquire);
                if (curSeq > slOpenedUiSeq + 4 && (nowMs - lastTickMs < 200)) {
                    g_slSceneOpen.store(false, std::memory_order_release);
                    sceneOpen = false;
                    logf("saveload_scene auto-closed (gameplay resumed)");
                }
            }

            if (sceneOpen) {
                const int mode = g_slSceneMode.load(std::memory_order_acquire);
                const int row = g_slSceneRow.load(std::memory_order_acquire);
                const int slot = g_slSceneSlot.load(std::memory_order_acquire);
                const int firstEmpty = g_slFirstEmptyRow.load(std::memory_order_acquire);
                const uint64_t evSeq = g_slEventSeq.load(std::memory_order_acquire);

                const bool justOpened = !slOpen;
                const bool modeChanged = (slOpen && mode != lastMode);
                const bool changed = (evSeq != lastEvSeq || row != lastRow || slot != lastSlot);
                slOpen = true;
                g_slOpenAtomic.store(true, std::memory_order_release);
                if (justOpened) slOpenedUiSeq = g_uiTickSeq.load(std::memory_order_acquire);
                lastMode = mode;
                lastRow = row;
                lastSlot = slot;
                lastEvSeq = evSeq;

                if (justOpened || modeChanged) {
                    syncSnapshotFromStorage(true);
                    logf("saveload_scene opened (mode=%s row=%d slot=%d firstEmpty=%d)",
                         mode == kModeSave ? "SAVE" : "LOAD", row, slot, firstEmpty);
                } else if (changed) {
                    logf("saveload_scene focus (mode=%s row=%d slot=%d firstEmpty=%d)",
                         mode == kModeSave ? "SAVE" : "LOAD", row, slot, firstEmpty);
                }

                // Auto-open Save screen on first empty ("New Save") slot once firstEmptyRow is known
                if (mode == kModeSave && g_slNeedsAutoEmpty.load(std::memory_order_acquire) &&
                    firstEmpty >= 0 && row >= 0) {
                    g_slNeedsAutoEmpty.store(false, std::memory_order_release);
                    if (firstEmpty != row) {
                        autoEmptyTargetRow = firstEmpty;
                        autoEmptyStartMs = nowMs;
                        autoEmptyLastStepMs = nowMs;
                        autoEmptySteps = 0;
                        logf("auto-empty-slot armed: row %d -> %d", row, firstEmpty);
                    }
                }

                if (autoEmptyTargetRow >= 0) {
                    if (mode != kModeSave || row == autoEmptyTargetRow ||
                        nowMs - autoEmptyStartMs > 1800 || autoEmptySteps >= 24) {
                        if (row == autoEmptyTargetRow) {
                            logf("auto-empty-slot reached row %d in %d steps", row, autoEmptySteps);
                        }
                        autoEmptyTargetRow = -1;
                    } else if (nowMs - autoEmptyLastStepMs >= 55) {
                        tapVirtualKey(row < autoEmptyTargetRow ? VK_DOWN : VK_UP);
                        autoEmptyLastStepMs = nowMs;
                        ++autoEmptySteps;
                    }
                }

                // ---- Interactive GUI: hooks while the screen is open, events, daemon output watch ----
                const bool wantDraw = g_optOverlay.load(std::memory_order_relaxed) &&
                                      !g_cleanMode.load(std::memory_order_relaxed) && row >= 0;
                const bool wantHooks = g_optInteractive.load(std::memory_order_relaxed) &&
                                       g_optOverlay.load(std::memory_order_relaxed);
                const bool interactive = wantHooks && wantDraw;
                if (wantHooks != gui.hooksOn) gui.hooksOn = postGuiHooks(wantHooks) ? wantHooks : false;
                g_guiArmed.store(interactive, std::memory_order_release);
                if (interactive) {
                    processGuiEvents(gui, slot, nowMs);
                } else {
                    AcquireSRWLockExclusive(&g_guiEvLock);
                    g_guiEvents.clear();
                    ReleaseSRWLockExclusive(&g_guiEvLock);
                }
                if (gui.mode != kInputNone && (!interactive || !isGameForeground())) {
                    guiEndEdit(gui, nowMs);  // focus lost / card hidden: keys go back to the game
                } else if (gui.mode == kInputLabel && slot != gui.labelSlot) {
                    guiEndEdit(gui, nowMs);
                    setTempBanner(L"Etichetta annullata: hai cambiato slot", 2500);
                }
                reconcileGuiMode(gui);
                const bool typing = gui.mode != kInputNone || g_guiMode.load(std::memory_order_acquire) != kInputNone ||
                                    nowMs - gui.lastExitMs < 250;

                // In-Save/Load-screen hotkeys (Star + Next/Prev Page + Checkpoint cycle), keyboard & gamepad
                if (isGameForeground() && !typing) {
                    const bool starDown = (GetAsyncKeyState(VK_F1) & 0x8000) != 0;
                    const bool pgUpDown = (GetAsyncKeyState(VK_PRIOR) & 0x8000) != 0;
                    const bool pgDnDown = (GetAsyncKeyState(VK_NEXT) & 0x8000) != 0;
                    const bool cpKeyDown = (GetAsyncKeyState(VK_F6) & 0x8000) != 0;
                    const WORD padButtons = g_optGamepad.load(std::memory_order_relaxed) ? pollPadButtons(nowMs) : 0;
                    const WORD padPressed = WORD(padButtons & ~prevPadButtons);
                    if (padPressed) g_padPrompts.store(true, std::memory_order_relaxed);
                    const bool search = interactive && (padPressed & kPadY);
                    if (search) {
                        PageInfo pi;
                        AcquireSRWLockShared(&g_dataLock);
                        pi = g_pageInfo;
                        ReleaseSRWLockShared(&g_dataLock);
                        guiBeginSearch(gui, pi, nowMs);
                    }
                    const bool doStar = !search && ((starDown && !prevStarDown) || (padPressed & kPadLS));
                    const bool doCycle = !search && ((cpKeyDown && !prevCpKeyDown) || (padPressed & kPadX));
                    const bool doPrev = !search && ((pgUpDown && !prevPgUpDown) || (padPressed & kPadLB));
                    const bool doNext = !search && ((pgDnDown && !prevPgDnDown) || (padPressed & kPadRB));

                    // P1-2: star / cycle act on the entry MOUNTED in the focused slot, resolved here; an empty
                    // slot ("New Save", a slot not mounted by the current page) does nothing.
                    if ((doStar || doCycle) && (slot < 0 || slot > 15 || entryIdForSlot(slot).empty())) {
                        setTempBanner(L"Seleziona una partita salvata", 2600);
                    } else {
                        if (doStar) {
                            const std::string id = entryIdForSlot(slot);
                            postOp([id](deardiary_storage::Storage& s) { return s.toggleStar(id); }, true);
                        }
                        if (doCycle) {
                            const std::string code = slotCodeForNum(slot);
                            postOp([code](deardiary_storage::Storage& s) { return s.cycleSlotCheckpoint(code); }, true);
                        }
                    }
                    if (doPrev && !doNext) {
                        postOp([](deardiary_storage::Storage& s) { return s.prevPage(); });
                        setTempBanner(std::wstring(L"Pagina precedente caricata") + kReenterHint, 6500);
                    }
                    if (doNext && !doPrev) {
                        postOp([](deardiary_storage::Storage& s) { return s.nextPage(); });
                        setTempBanner(std::wstring(L"Pagina successiva caricata") + kReenterHint, 6500);
                    }

                    prevStarDown = starDown;
                    prevPgUpDown = pgUpDown;
                    prevPgDnDown = pgDnDown;
                    prevCpKeyDown = cpKeyDown;
                    prevPadButtons = padButtons;
                } else {
                    // Treat everything as "held" while unfocused so returning focus never fires a stale edge
                    prevStarDown = prevPgUpDown = prevPgDnDown = prevCpKeyDown = true;
                    if (interactive && gui.mode == kInputSearch && isGameForeground() &&
                        g_optGamepad.load(std::memory_order_relaxed)) {
                        const WORD buttons = pollPadButtons(nowMs);
                        if (buttons & ~prevPadButtons & kPadY) {
                            g_padPrompts.store(true, std::memory_order_relaxed);
                            guiEndEdit(gui, nowMs);
                        }
                        prevPadButtons = buttons;
                    } else {
                        prevPadButtons = 0xFFFF;
                    }
                    if (!isGameForeground()) g_hkResync.store(true, std::memory_order_release);  // P2-20
                }

                if (wantDraw) {
                    savediary_overlay::CardData card = buildOverlayCard(slot, interactive, gui.mode);
                    if (interactive) {
                        card.inputText = gui.text;
                        card.caretOn = gui.mode != kInputNone &&
                                       ((nowMs - gui.lastTypeMs < 600) || ((nowMs / 530) % 2 == 0));
                        card.hoverHit = g_guiHover.load(std::memory_order_relaxed);
                    }
                    g_guiCanEditLabel.store(card.visible && card.canEditLabel, std::memory_order_release);
                    savediary_overlay::update(card);
                } else {
                    savediary_overlay::CardData hidden;
                    hidden.visible = false;
                    savediary_overlay::update(hidden);
                }
            } else if (slOpen) {
                slOpen = false;
                g_slOpenAtomic.store(false, std::memory_order_release);
                autoEmptyTargetRow = -1;
                g_guiArmed.store(false, std::memory_order_release);
                if (gui.mode != kInputNone) guiEndEdit(gui, nowMs);
                g_guiMode.store(kInputNone, std::memory_order_release);
                if (gui.hooksOn) gui.hooksOn = !postGuiHooks(false);
                g_guiHover.store(0, std::memory_order_relaxed);
                prevStarDown = prevPgUpDown = prevPgDnDown = prevCpKeyDown = false;
                prevPadButtons = 0xFFFF;  // ignore buttons still held from the menu navigation that closed it
                lastRow = -1;
                lastSlot = -1;
                lastMode = kModeLoad;
                savediary_overlay::CardData hidden;
                hidden.visible = false;
                savediary_overlay::update(hidden);
                logf("saveload_scene closed");
            } else {
                savediary_overlay::CardData hidden;
                hidden.visible = false;
                savediary_overlay::update(hidden);
            }
        }

        // ---- "Replay Missioni": native fwui pages (events, launches, menu / layout rebuilds) ----
        if (g_replayUiInstalled) {
            deardiary_replay_ui::HostState hs;
            const uint64_t lastTick = g_uiTickMs.load(std::memory_order_acquire);
            // Pause menu = the script fiber is frozen while the game keeps presenting frames. Plain stalls (streaming,
            // autosave: the fiber stops for 0.5-1.3 s while playing) must not count as a pause, so the
            // freeze must last > 1.5 s with >= 30 frames presented meanwhile; a stop right after a loading-screen
            // tick is a load. Without the D3D12 hooks the frame count is unknown: the freeze alone decides (2.5 s).
            const uint64_t presents = deardiary_capture::presentCount();
            if (lastTick == 0 || nowMs - lastTick <= 150) presentsAtLastTick = presents;
            const uint64_t frozenMs = lastTick != 0 && nowMs > lastTick ? nowMs - lastTick : 0;
            const uint64_t framesFrozen = presents - presentsAtLastTick;
            const bool fiberFrozen = presents != 0 ? (frozenMs > 1500 && framesFrozen >= 30) : frozenMs > 2500;
            hs.inWorld = liveposSnapshot(nowMs).inWorld;
            hs.pauseMenuOpen = fiberFrozen && !slOpen && !g_fiberSawLoadingScreen.load(std::memory_order_acquire);
            const int ctx = slOpen ? 2 : hs.pauseMenuOpen ? 1 : 0;
            if (ctx != lastReplayUiCtx) {
                logf("Replay Missioni context: %s (script fiber frozen %llu ms, %llu frames)",
                     ctx == 2 ? "Save/Load screen" : ctx == 1 ? "pause menu" : "none", (unsigned long long)frozenMs,
                     (unsigned long long)framesFrozen);
                lastReplayUiCtx = ctx;
            }
            // A native selection can arrive before the fiber freeze crosses the pause threshold.
            deardiary_replay_ui::tick(nowMs, hs);
        }
#else
        (void)lastMode; (void)lastRow; (void)lastSlot; (void)lastEvSeq; (void)slOpenedUiSeq; (void)lastTitleHits;
        (void)autoEmptyTargetRow; (void)autoEmptyStartMs; (void)autoEmptyLastStepMs; (void)autoEmptySteps;
        (void)prevStarDown; (void)prevPgUpDown; (void)prevPgDnDown; (void)prevCpKeyDown; (void)prevPadButtons;
#endif

#if defined(DEARDIARY_ENABLE_LAB) && defined(DD_RUNTIME)
        if (g_optLabAutoCapture.load(std::memory_order_relaxed) && cpReady()) {
            deardiary_lab::LiveStatus ls = deardiary_lab::queryStatus(g_base, getCapturedGcRootMgr());
            if (!labInitTracked) {
                labPrevMf = ls.missionFlag;
                labPrevCp = ls.checkpointVal;
                labInitTracked = true;
            } else if ((ls.missionFlag != labPrevMf || ls.checkpointVal != labPrevCp) &&
                       (nowMs - labLastAutoMs > 800)) {
                const char* tag = (ls.missionFlag != labPrevMf)
                                      ? (ls.missionFlag ? "mission_start" : "mission_end")
                                      : "checkpoint";
                labPrevMf = ls.missionFlag;
                labPrevCp = ls.checkpointVal;
                labLastAutoMs = nowMs;
                Vector3 lp{};
                AcquireSRWLockShared(&g_liveLock);
                lp = g_livePlayerPos;
                ReleaseSRWLockShared(&g_liveLock);
                std::string res = deardiary_lab::captureSnapshot(g_base, getCapturedGcRootMgr(), diaryDir(),
                                                                 tag, lp.x, lp.y, lp.z);
                logf("auto %s", res.c_str());
            }
        } else {
            labInitTracked = false;
        }
#endif  // DEARDIARY_ENABLE_LAB

        Sleep(gui.mode != kInputNone ? 15 : 33);  // snappier echo while typing
    }

    // Thread-affine teardown: the overlay window and the LL hooks belong to threads of this worker
    g_guiArmed.store(false, std::memory_order_release);
    g_guiMode.store(kInputNone, std::memory_order_release);
    stopGuiHookThread();
    savediary_overlay::destroy();
    // Replay Missioni windows and input thread belong to this thread: hooks restored + windows destroyed here
    if (g_replayUiInstalled) {
        deardiary_replay_ui::uninstall();
        g_replayUiInstalled = false;
    }
    return 0;
}

// ---- Kerosene UI fiber callbacks ------------------------------------------------------------
// Live player state for the worker (overlay "New Save" card, storage, live frame): RAM only, no
// live_pos.txt on the fiber (P2-24).
void updateLivePos() {
    Ped me = PLAYER::PLAYER_PED_ID();
    if (!me.valid() || !ENTITY::DOES_ENTITY_EXIST(me)) return;
    Vehicle veh = PED::GET_VEHICLE_PED_IS_USING(me, FALSE);
    const bool inVeh = veh.valid() && ENTITY::DOES_ENTITY_EXIST(veh);
    Entity mover = inVeh ? veh : me;
    const Vector3 p = ENTITY::GET_ENTITY_COORDS(mover, TRUE);
    if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)) return;
    if (std::fabs(p.x) < 0.01f && std::fabs(p.y) < 0.01f && std::fabs(p.z) < 0.01f) return;

    const float h = ENTITY::GET_ENTITY_HEADING(mover);
    const int hour = CLOCK::GET_CLOCK_HOURS();
    const int minute = CLOCK::GET_CLOCK_MINUTES();
    const int gt = MISC::GET_GAME_TIMER();
    const bool timerAdvanced = (g_lastGameTimer >= 0 && gt != g_lastGameTimer);
    g_lastGameTimer = gt;
    const bool inWorld = timerAdvanced && !g_slOpenAtomic.load(std::memory_order_acquire) && !DLC::GET_IS_LOADING_SCREEN_ACTIVE();

    AcquireSRWLockExclusive(&g_liveLock);
    g_livePlayerPos = p;
    g_liveHasPos = true;
    g_liveInVeh = inVeh ? 1 : 0;
    g_liveHeading = h;
    g_liveInWorld = inWorld;
    g_liveClock = strFmt("%02d:%02d", hour, minute);
    ReleaseSRWLockExclusive(&g_liveLock);
}

// Queues RECORD_CHECKPOINT for the worker: the screenshot and the disk writes never run on the fiber
void postRecordCheckpoint(uint32_t missionScript, uint32_t cpHash, int ord, const std::string& scene,
                          bool manualQs, bool hasTrigger, float tx, float ty, float tz, float th) {
    deardiary_storage::CheckpointInput in;
    in.missionScript = missionScript;
    in.checkpointHash = cpHash;
    in.ord = std::max(1, ord);
    in.scene = scene;
    in.manualQs = manualQs;
    in.hasTrigger = hasTrigger && std::isfinite(tx) && std::isfinite(ty);
    in.trigger = deardiary_storage::Vec3{tx, ty, tz};
    in.triggerHeading = th;
    postOp([in](deardiary_storage::Storage& s) {
        return s.recordCheckpoint(in, liveposSnapshot(GetTickCount64()), captureShotForEntry);
    });
}

bool recordLiveCheckpointNow(bool fromQuickSave) {
#ifdef DD_RUNTIME
    if (!cpReady()) return false;
    const auto rt = deardiary_cp::getRuntimeInfo(g_base);
    if (rt.activeMissionScript != 0 && rt.liveCheckpoint != 0) {
        updateLivePos();
        const int ord = std::max(1, int(rt.liveOrd));
        postRecordCheckpoint(rt.activeMissionScript, rt.liveCheckpoint, ord, rt.liveScene, true,
                             rt.hasTriggerPos, rt.tx, rt.ty, rt.tz, rt.theading);
        logf("manual checkpoint save triggered (fromQs=%d): mission=%08X cp=%08X ord=%d scene='%s'",
             int(fromQuickSave), rt.activeMissionScript, rt.liveCheckpoint, ord, rt.liveScene.c_str());
        if (g_api) {
            std::string msg = strFmt("Dear Diary: Checkpoint #%d salvato [%08X]", ord, rt.liveCheckpoint);
            notifyUser(msg.c_str());
        }
        return true;
    }
#endif
    (void)fromQuickSave;
    return false;
}

void triggerQuickSave(bool fromMenu) {
    if (g_nowSec - g_lastQuickSaveSec < 2.2) return;
    g_lastQuickSaveSec = g_nowSec;

    updateLivePos();
    postOp([](deardiary_storage::Storage& s) { return s.tagQuickSave(); });
    const BOOL queued = MISC::_QUEUE_SAVEGAME_OPERATION(0);
    logf("QuickSave triggered (fromMenu=%d) -> _QUEUE_SAVEGAME_OPERATION(0) = %d", int(fromMenu), int(queued));

    if (!queued) {
        // In-mission fallback: vanilla saves are blocked during missions, so record a playable Mission Checkpoint!
        if (recordLiveCheckpointNow(true)) return;
        if (g_api) notifyUser("Dear Diary: QuickSave non disponibile ora (nessun checkpoint attivo)");
    } else if (g_api && fromMenu) {
        notifyUser("Dear Diary: QuickSave avviato...");
    }
}

void tickTriggerWarpFrame(double dt) {
    if (g_warpRequested.exchange(false, std::memory_order_acq_rel)) {
        ArmedCheckpointUi armed{};
        AcquireSRWLockShared(&g_dataLock);
        armed = g_armedUi;
        ReleaseSRWLockShared(&g_dataLock);
        if (armed.active && armed.hasTriggerPos) {
            g_warpState = WarpState{true, false, armed.triggerPos, armed.triggerHeading,
                                    std::max(1, armed.ord), armed.checkpointHash, 0.0};
        }
    }
    if (!g_warpState.active) return;

    Ped me = PLAYER::PLAYER_PED_ID();
    if (!me.valid() || !ENTITY::DOES_ENTITY_EXIST(me)) {
        g_warpState.active = false;
        return;
    }
    Vehicle veh = PED::GET_VEHICLE_PED_IS_USING(me, FALSE);
    Entity mover = (veh.valid() && ENTITY::DOES_ENTITY_EXIST(veh)) ? Entity(veh) : Entity(me);

    if (!g_warpState.initialized) {
        const Vector3 cur = ENTITY::GET_ENTITY_COORDS(me, TRUE);
        const float dx = cur.x - g_warpState.targetPos.x;
        const float dy = cur.y - g_warpState.targetPos.y;
        const float dz = cur.z - g_warpState.targetPos.z;
        const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
        logf("approaching armed mission trigger at (%.2f, %.2f, %.2f) h=%.3f (curDist=%.1fm)",
             g_warpState.targetPos.x, g_warpState.targetPos.y, g_warpState.targetPos.z,
             g_warpState.targetHeading, dist);
        if (dist <= 2.2f) {
            ENTITY::SET_ENTITY_HEADING(me, g_warpState.targetHeading);
            if (g_api) {
                std::string msg = strFmt("Dear Diary: sul punto missione — avvia per riprendere CP #%d [%08X]",
                                         g_warpState.ord, g_warpState.cpHash);
                notifyUser(msg.c_str());
            }
            g_warpState.active = false;
            return;
        }
        ENTITY::FREEZE_ENTITY_POSITION(mover, TRUE);
        g_warpState.initialized = true;
        g_warpState.elapsedSec = 0.0;
    }

    g_warpState.elapsedSec += dt;
    STREAMING::REQUEST_COLLISION_AT_COORD(g_warpState.targetPos);
    ENTITY::SET_ENTITY_COORDS_NO_OFFSET(mover, g_warpState.targetPos, FALSE, FALSE, TRUE, 0.0f);
    ENTITY::SET_ENTITY_HEADING(mover, g_warpState.targetHeading);

    const bool loaded = ENTITY::HAS_COLLISION_LOADED_AROUND_ENTITY(mover) != FALSE;
    if ((g_warpState.elapsedSec >= 0.25 && loaded) || g_warpState.elapsedSec >= 2.0) {
        ENTITY::FREEZE_ENTITY_POSITION(mover, FALSE);
        ENTITY::SET_ENTITY_VELOCITY(mover, Vector3{0.f, 0.f, 0.f, 0.f});
        ENTITY::SET_ENTITY_HEADING(mover, g_warpState.targetHeading);
        if (g_api) {
            std::string msg = strFmt("Dear Diary: sul punto missione — avvia per riprendere CP #%d [%08X]",
                                     g_warpState.ord, g_warpState.cpHash);
            notifyUser(msg.c_str());
        }
        g_warpState.active = false;
    }
}

void requestWarpToArmedTrigger(bool isAuto) {
    ArmedCheckpointUi armed{};
    AcquireSRWLockShared(&g_dataLock);
    armed = g_armedUi;
    ReleaseSRWLockShared(&g_dataLock);
    if (!armed.active || !armed.hasTriggerPos) {
        if (!isAuto && g_api) {
            notifyUser("Dear Diary: nessuna coordinata trigger salvata per il checkpoint armato");
        }
        return;
    }
    g_warpRequested.store(true, std::memory_order_release);
}

void KEROSENE_CALL onToggleAutoCheckpoints(void*, int32_t v) {
    g_optAutoCheckpoints.store(v != 0, std::memory_order_relaxed);
}

void KEROSENE_CALL onToggleAutoWarpTrigger(void*, int32_t v) {
    g_optAutoWarpTrigger.store(v != 0, std::memory_order_relaxed);
}

// Status & Dev: the armed checkpoint as the launcher sees it (mission, CP, run mode, character, loadout)
void KEROSENE_CALL onArmedCpInfo(void*, char* out, uint32_t cap) {
    ArmedCheckpointUi armed{};
    AcquireSRWLockShared(&g_dataLock);
    armed = g_armedUi;
    ReleaseSRWLockShared(&g_dataLock);
    if (!armed.active) {
        snprintf(out, cap, "None");
        return;
    }
    const deardiary_cp::ArmedSpec spec = deardiary_cp::getArmedCheckpoint();
    const char* how = armed.replayLaunch ? (spec.storyResume ? "Story" : "Replay") : armed.directLaunch ? "Direct" : "Warp";
    const uint32_t ch = deardiary_cp::resolveCharacter(spec.charChoice, spec.missionDefaultChar);
    const std::string name = utf8Ellipsize(armed.missionName.empty() ? hex8(armed.missionScript) : armed.missionName, 28);
    snprintf(out, cap, "%s CP #%d [%08X] %s %s %s", name.c_str(), std::max(1, armed.ord), armed.checkpointHash, how,
             deardiary_cp::characterName(ch), deardiary_loadout::presetName(spec.loadoutPreset));
}

void registerSaveLocations() {
    if (!g_api || !KEROSENE_API_HAS(g_api, add_location)) return;
    void* c = g_api->context;
    std::vector<Entry> snap;
    AcquireSRWLockShared(&g_dataLock);
    snap = g_entries;
    ReleaseSRWLockShared(&g_dataLock);

    int added = 0;
    std::unordered_map<std::string, bool> seen;
    for (const Entry& e : snap) {
        if (!e.hasPos || added >= 20) continue;
        std::string key = strFmt("%s|%.0f|%.0f", e.slot.c_str(), e.pos.x / 50.f, e.pos.y / 50.f);
        if (seen[key]) continue;
        seen[key] = true;
        std::string name = strFmt("%s[%s] %s (%s)",
                                  e.starred ? "* " : "",
                                  shortSlot(e).c_str(),
                                  !e.place.empty() ? e.place.c_str() : cleanMission(e).c_str(),
                                  e.timestamp.size() >= 5 ? e.timestamp.substr(e.timestamp.size() - 5).c_str() : e.ver.c_str());
        g_api->add_location(c, name.c_str(), e.pos.x, e.pos.y, e.pos.z,
                            e.region.empty() ? "Leonida" : e.region.c_str(),
                            e.district.empty() ? nullptr : e.district.c_str(),
                            "Saved Spots");
        ++added;
    }
}

void KEROSENE_CALL onKeepAutosavesChanged(void*, int32_t idx) {
    static const int kKeepVals[] = {1, 2, 5, 10};
    if (idx < 0 || idx >= 4) idx = 2;
    const int keep = kKeepVals[idx];
    postOp([keep](deardiary_storage::Storage& s) { return s.setAutosaveKeep(keep); });
}

void KEROSENE_CALL onQuickSaveKeyChanged(void*, int32_t idx) {
    if (idx < 0 || idx > 3) idx = 0;
    g_optQuickSaveKey.store(idx, std::memory_order_relaxed);
}

void KEROSENE_CALL onLangChanged(void*, int32_t idx) {
    if (idx < 0 || idx > 2) idx = 0;
    g_optLang.store(idx, std::memory_order_relaxed);
    deardiary_replay_ui::setEnglish(isEnglishUi());
    deardiary_txd::invalidate();
}

void KEROSENE_CALL onToggleShowAllMissions(void*, int32_t v) {
    const bool on = v != 0;
    g_optShowAllMissions.store(on, std::memory_order_release);
    deardiary_replay_ui::setShowAllMissions(on);
    deardiary_txd::invalidate();
}

#ifdef DEARDIARY_PENGVIN
// Replay Missioni's run options live in PengVIn's own settings page (the .asi has pages for them under Replay Missioni)
std::atomic<int> g_optRunChar{0}, g_optRunLoadout{0}, g_optRunMode{0};
void pushRunOptions() {
    static const uint8_t kChars[] = {deardiary_storage::kCharAny, deardiary_storage::kCharLucia, deardiary_storage::kCharJason};
    deardiary_replay_ui::setRunOptions(kChars[g_optRunChar.load()], uint8_t(g_optRunLoadout.load()), g_optRunMode.load() == 1);
}
void KEROSENE_CALL onRunCharChanged(void*, int32_t i) {
    g_optRunChar.store(i < 0 || i > 2 ? 0 : i);
    pushRunOptions();
}
void KEROSENE_CALL onRunLoadoutChanged(void*, int32_t i) {
    g_optRunLoadout.store(i < 0 || i >= int32_t(deardiary_storage::kLoadoutCount) ? 0 : i);
    pushRunOptions();
}
void KEROSENE_CALL onRunModeChanged(void*, int32_t i) {
    g_optRunMode.store(i == 1 ? 1 : 0);
    pushRunOptions();
}
#endif

void KEROSENE_CALL onReload(void*) {
    // The snapshot is mirrored from RAM (no disk I/O on the fiber); the worker re-syncs on every revision.
    syncSnapshotFromStorage(false, true);
    if (g_api) {
        size_t n = 0, nCp = 0;
        AcquireSRWLockShared(&g_dataLock);
        n = g_entries.size();
        nCp = g_checkpoints.size();
        ReleaseSRWLockShared(&g_dataLock);
        std::string msg = strFmt("Dear Diary: reloaded (%zu saves, %zu checkpoints)", n, nCp);
        notifyUser(msg.c_str());
    }
}

std::atomic<uint64_t> g_restoreConfirmUntilMs{0};

void KEROSENE_CALL onRestoreSafetyBackup(void*) {
    const bool en = isEnglishUi();
    if (!g_backendReady.load(std::memory_order_acquire)) {
        queueToast(en ? "Dear Diary: storage not ready" : "Dear Diary: archivio non pronto");
        return;
    }
    PageInfo pi{};
    AcquireSRWLockShared(&g_dataLock);
    pi = g_pageInfo;
    ReleaseSRWLockShared(&g_dataLock);
    if (!pi.savesRootFound) {
        queueToast(pi.savesRootStatus == deardiary_storage::SavesRootStatus::Ambiguous
                       ? (en ? "Dear Diary: safe mode (multiple save folders). Save manually or set saves_root."
                             : "Dear Diary: modalit\xC3\xA0 sicura (pi\xC3\xB9 cartelle salvataggi). Salva a mano o imposta saves_root.")
                       : (en ? "Dear Diary: saves folder not found (safe mode)"
                             : "Dear Diary: cartella salvataggi non trovata (modalit\xC3\xA0 sicura)"));
        return;
    }
    const std::string targetId = !pi.crashRecoveryBackupId.empty() ? pi.crashRecoveryBackupId : pi.latestSafetyBackupId;
    const std::string targetLbl = !pi.crashRecoveryBackupId.empty() ? pi.crashRecoveryLabel : pi.latestSafetyBackupLabel;
    if (targetId.empty()) {
        queueToast(en ? "Dear Diary: no safety backup available" : "Dear Diary: nessuna copia di sicurezza disponibile");
        return;
    }
    const uint64_t now = GetTickCount64();
    const uint64_t until = g_restoreConfirmUntilMs.load(std::memory_order_acquire);
    if (until == 0 || now > until) {
        g_restoreConfirmUntilMs.store(now + 10000, std::memory_order_release);
        std::string lbl = targetLbl.empty() ? targetId : targetLbl;
        // The id starts with its local time, YYYYMMDD_HHMMSS: say how far back the restore goes.
        if (targetId.size() >= 13)
            lbl += " (" + targetId.substr(6, 2) + "/" + targetId.substr(4, 2) + " " + targetId.substr(9, 2) + ":" +
                   targetId.substr(11, 2) + ")";
        queueToast(en ? ("Dear Diary: press again within 10s to restore backup \"" + lbl + "\"")
                      : ("Dear Diary: premi di nuovo entro 10s per ripristinare \"" + lbl + "\""));
        return;
    }
    g_restoreConfirmUntilMs.store(0, std::memory_order_release);
    // Run on the worker thread so the game / UI thread never blocks on disk I/O.
    postOp([targetId, en](deardiary_storage::Storage& s) {
        std::string err, restoredId;
        if (!s.restoreSafetyBackup(targetId, err, &restoredId)) {
            return en ? ("Dear Diary: restore failed — " + err)
                      : ("Dear Diary: ripristino fallito \xE2\x80\x94 " + err);
        }
        return en ? ("Dear Diary: safety backup restored (" + restoredId + "). Reload save or restart.")
                  : ("Dear Diary: copia di sicurezza ripristinata (" + restoredId + "). Ricarica o riavvia.");
    });
}

void KEROSENE_CALL onSavesFolderInfo(void*, char* out, uint32_t cap) {
    PageInfo pi{};
    AcquireSRWLockShared(&g_dataLock);
    pi = g_pageInfo;
    ReleaseSRWLockShared(&g_dataLock);
    if (pi.savesRootFound) {
        snprintf(out, cap, "Certain (%s)", pi.savesRootHow.empty() ? "OK" : pi.savesRootHow.c_str());
    } else if (pi.savesRootStatus == deardiary_storage::SavesRootStatus::Ambiguous) {
        snprintf(out, cap, "SAFE MODE: %d candidates (save manually or set saves_root)", pi.ambiguousCount);
    } else if (pi.savesRootStatus == deardiary_storage::SavesRootStatus::Blocked) {
        snprintf(out, cap, "SAFE MODE: PengVIn non-main playthrough/page");
    } else {
        snprintf(out, cap, "SAFE MODE: not found (set saves_root in config.ini)");
    }
}

void KEROSENE_CALL onSafetyBackupInfo(void*, char* out, uint32_t cap) {
    PageInfo pi{};
    AcquireSRWLockShared(&g_dataLock);
    pi = g_pageInfo;
    ReleaseSRWLockShared(&g_dataLock);
    if (pi.crashRecoveryPending) {
        snprintf(out, cap, "RECOVERY READY (%d total) - %s", pi.safetyBackupCount,
                 pi.crashRecoveryLabel.empty() ? pi.crashRecoveryBackupId.c_str() : pi.crashRecoveryLabel.c_str());
    } else if (pi.safetyBackupCount > 0) {
        snprintf(out, cap, "%d kept (latest: %s %s)", pi.safetyBackupCount, pi.latestSafetyBackupTime.c_str(),
                 pi.latestSafetyBackupLabel.c_str());
    } else {
        snprintf(out, cap, "None yet (auto-created before Replay / Savegame+)");
    }
}

void KEROSENE_CALL onToggleAutoEmpty(void*, int32_t v) { g_optAutoEmptySlot.store(v != 0, std::memory_order_relaxed); }
void KEROSENE_CALL onToggleToast(void*, int32_t v) { g_optToast.store(v != 0, std::memory_order_relaxed); }
void KEROSENE_CALL onToggleOverlay(void*, int32_t v) { g_optOverlay.store(v != 0, std::memory_order_relaxed); }
void KEROSENE_CALL onToggleTitles(void*, int32_t v) { g_optTitles.store(v != 0, std::memory_order_relaxed); }
void KEROSENE_CALL onToggleLiveShot(void*, int32_t v) { g_optLiveShot.store(v != 0, std::memory_order_relaxed); }
void KEROSENE_CALL onToggleGamepad(void*, int32_t v) { g_optGamepad.store(v != 0, std::memory_order_relaxed); }
void KEROSENE_CALL onToggleInteractive(void*, int32_t v) { g_optInteractive.store(v != 0, std::memory_order_relaxed); }

#ifdef DEARDIARY_ENABLE_LAB
void KEROSENE_CALL onToggleLabAuto(void*, int32_t v) { g_optLabAutoCapture.store(v != 0, std::memory_order_relaxed); }

void runLabCaptureFromMenu(const char* tag) {
    Vector3 lp{};
    AcquireSRWLockShared(&g_liveLock);
    lp = g_livePlayerPos;
    ReleaseSRWLockShared(&g_liveLock);
#ifdef DD_RUNTIME
    std::string res = deardiary_lab::captureSnapshot(g_base, getCapturedGcRootMgr(), diaryDir(), tag, lp.x, lp.y, lp.z);
    logf("%s", res.c_str());
    if (g_api) notifyUser(res.c_str());
#else
    if (g_api) notifyUser("Checkpoint Lab unavailable on this build");
#endif
}

void KEROSENE_CALL onLabCaptureManual(void*) { runLabCaptureFromMenu("manual"); }
void KEROSENE_CALL onLabCaptureRetry(void*) { runLabCaptureFromMenu("retry"); }
void KEROSENE_CALL onLabResetBaseline(void*) {
    deardiary_lab::resetBaseline();
    if (g_api) notifyUser("Checkpoint Lab: diff baseline reset");
}

void KEROSENE_CALL onLabMissionInfo(void*, char* out, uint32_t cap) {
#ifdef DD_RUNTIME
    auto ls = deardiary_lab::queryStatus(g_base, getCapturedGcRootMgr());
    snprintf(out, cap, "%s (cp=%d)", ls.missionFlag ? "IN MISSION" : "Freeroam", ls.checkpointVal);
#else
    snprintf(out, cap, "N/A");
#endif
}

void KEROSENE_CALL onLabThreadsInfo(void*, char* out, uint32_t cap) {
#ifdef DD_RUNTIME
    auto ls = deardiary_lab::queryStatus(g_base, getCapturedGcRootMgr());
    snprintf(out, cap, "%d active", ls.activeThreads);
#else
    snprintf(out, cap, "N/A");
#endif
}

void KEROSENE_CALL onLabGcInfo(void*, char* out, uint32_t cap) {
#ifdef DD_RUNTIME
    auto ls = deardiary_lab::queryStatus(g_base, getCapturedGcRootMgr());
    if (ls.gcRootMgr) snprintf(out, cap, "Bound (%u static roots)", ls.staticRootCount);
    else snprintf(out, cap, "Waiting for GC...");
#else
    snprintf(out, cap, "N/A");
#endif
}

void KEROSENE_CALL onLabSnapsInfo(void*, char* out, uint32_t cap) {
#ifdef DD_RUNTIME
    auto ls = deardiary_lab::queryStatus(g_base, getCapturedGcRootMgr());
    snprintf(out, cap, "%d in save_diary/lab/", ls.snapshotCount);
#else
    snprintf(out, cap, "0");
#endif
}
#endif  // DEARDIARY_ENABLE_LAB

// Credit line of the settings page and of PengVIn's Status button: NOTICE.md asks to keep it.
void KEROSENE_CALL onAboutInfo(void*, char* out, uint32_t cap) {
    snprintf(out, cap, "Dear Diary %s by githmagl - github.com/githmagl/dear-diary", kVersion);
}

void KEROSENE_CALL onPageInfo(void*, char* out, uint32_t cap) {
    PageInfo pi{};
    AcquireSRWLockShared(&g_dataLock);
    pi = g_pageInfo;
    ReleaseSRWLockShared(&g_dataLock);
    snprintf(out, cap, "Page %d/%d (%d saves)", pi.page, pi.totalPages, pi.totalMatching);
}

void KEROSENE_CALL onEntriesInfo(void*, char* out, uint32_t cap) {
    size_t n = 0, starred = 0, nCp = 0;
    AcquireSRWLockShared(&g_dataLock);
    n = g_entries.size();
    for (const Entry& e : g_entries) if (e.starred) ++starred;
    nCp = g_checkpoints.size();
    ReleaseSRWLockShared(&g_dataLock);
    snprintf(out, cap, "%zu saves (%zu starred), %zu checkpoints", n, starred, nCp);
}

void KEROSENE_CALL onCaptureBackendInfo(void*, char* out, uint32_t cap) {
    const char* b = deardiary_capture::activeBackend();
    snprintf(out, cap, "%s", std::strcmp(b, "d3d12") == 0 ? "D3D12 (Present)" : std::strcmp(b, "bitblt") == 0 ? "BitBlt (fallback)" : b);
}

void KEROSENE_CALL onHooksInfo(void*, char* out, uint32_t cap) {
#ifdef DD_RUNTIME
    if (g_hookState.load(std::memory_order_acquire) != 1) {
        snprintf(out, cap, g_hookState.load(std::memory_order_acquire) == 0 ? "Starting..." : "Inactive (unsupported build)");
        return;
    }
    const deardiary_replay_ui::Status rs = deardiary_replay_ui::status();
    const bool rui = rs.uiPost == deardiary_replay_ui::HookState::Active;
    snprintf(out, cap, "S/L UI %s, Titles %s, CP %s, Replay UI %s%s",
             g_uiPatched ? "on" : "off", g_titlePatched ? "on" : "off",
             g_cpPatched.load(std::memory_order_acquire) ? "on" : "off", rui ? "on" : "off",
             rs.layoutInjected ? " (layout supplied)" : rs.rbfFactory == deardiary_replay_ui::HookState::Active ? " (waiting for layout)" : " (no layout)");
#else
    snprintf(out, cap, "Unavailable");
#endif
}

void KEROSENE_CALL onCleanEvent(void*, const KeroEventV1* e) {
    if (e && e->type == KEROSENE_EVENT_CLEAN_MODE_CHANGED && e->data) {
        const auto* cm = static_cast<const KeroCleanModeV1*>(e->data);
        g_cleanMode.store(cm->on != 0, std::memory_order_relaxed);
    }
}

bool isSaveToastMessage(const std::string& msg) {
    // Save notifications emitted on actual saves look like "Dear Diary: SARC0002 v1 — Mission @ Place" or "Dear Diary: QuickSave — ..."
    return msg.find(" @ ") != std::string::npos ||
           msg.find("SARC") != std::string::npos ||
           msg.find("Salvataggio") != std::string::npos ||
           msg.find("QuickSave") != std::string::npos ||
           msg.find("Auto-Checkpoint") != std::string::npos;
}

void tickCheckpointRuntime(double dt) {
#ifdef DD_RUNTIME
    // P2-10: verified build only. The launch hook is installed by the worker (never here: P2-9), the replay
    // bytecode patch by pollOnScriptFiber on this fiber (P1-8).
    if (!cpReady()) return;

    // 1. Handle immediate post-injection auto-disarm so subsequent checkpoints & native retries run cleanly
    if (deardiary_cp::consumeJustDisarmedOnInject()) {
        std::string consumedId;
        AcquireSRWLockExclusive(&g_dataLock);
        consumedId = g_armedUi.id;
        g_recentlyConsumedArmedId = consumedId;
        g_recentlyConsumedUntilMs = GetTickCount64() + 12000;
        g_armedUi.active = false;
        ReleaseSRWLockExclusive(&g_dataLock);
        // The storage consumes it only if it is still the armed id (P2-3 / P2-14 / P2-15): a checkpoint armed
        // in the meantime survives.
        if (!consumedId.empty()) {
            postOp([consumedId](deardiary_storage::Storage& s) { return s.consumeCheckpoint(consumedId); });
        }
        g_autoWarpDoneForArmed = false;
        g_warpState.active = false;
    }

    tickTriggerWarpFrame(dt);

    const bool loadingScreen = DLC::GET_IS_LOADING_SCREEN_ACTIVE() != FALSE;
    g_fiberSawLoadingScreen.store(loadingScreen, std::memory_order_release);
    const bool realCam = !loadingScreen &&
                         CAM::IS_GAMEPLAY_CAM_RENDERING() != FALSE &&
                         CAM::IS_INTERPOLATING_FROM_SCRIPT_CAMS() == FALSE &&
                         CAM::IS_SCREEN_FADED_IN() != FALSE;

    if (!realCam) {
        g_sawNonGameplaySinceArm.store(true, std::memory_order_release);
        g_realGameplayStableSec = 0.0;
    } else {
        g_realGameplayStableSec += dt;
    }
    // Savegame+ arms its checkpoint, then loads its base save: gameplay from before that load does not count, or the
    // Replay is requested first and the load wipes the request.
    static uint64_t s_directLoadMs = 0;
    const bool loadPreparing = g_directLoadPending.load(std::memory_order_acquire);
    if (g_directSlOp.load(std::memory_order_acquire) == 2) s_directLoadMs = GetTickCount64();
    else if (s_directLoadMs && (!realCam || GetTickCount64() - s_directLoadMs > 30000)) s_directLoadMs = 0;
    if (s_directLoadMs || loadPreparing) g_realGameplayStableSec = 0.0;

    // Track changes to armed checkpoint ID for one-shot auto-warp
    ArmedCheckpointUi armed{};
    AcquireSRWLockShared(&g_dataLock);
    armed = g_armedUi;
    ReleaseSRWLockShared(&g_dataLock);
    if (g_resetReplayDone.exchange(false, std::memory_order_acq_rel)) {
        g_replayAttempt.doneId.clear();
        g_autoWarpDoneForArmed = false;
    }
    if (armed.active && armed.id != g_lastArmedIdForWarp) {
        g_lastArmedIdForWarp = armed.id;
        g_autoWarpDoneForArmed = false;
    } else if (!armed.active) {
        g_lastArmedIdForWarp.clear();
        g_autoWarpDoneForArmed = false;
    }

    // 2. Poll RAGE 9 mission & checkpoint state at 5 Hz on the script fiber
    if (g_nowSec - g_lastCpFiberPollSec >= 0.20) {
        g_lastCpFiberPollSec = g_nowSec;
        float px = 0.f, py = 0.f, pz = 0.f, ph = 0.f;
        Ped me = PLAYER::PLAYER_PED_ID();
        if (me.valid() && ENTITY::DOES_ENTITY_EXIST(me)) {
            Vehicle veh = PED::GET_VEHICLE_PED_IS_USING(me, FALSE);
            Entity mover = (veh.valid() && ENTITY::DOES_ENTITY_EXIST(veh)) ? Entity(veh) : Entity(me);
            const Vector3 p = ENTITY::GET_ENTITY_COORDS(mover, TRUE);
            if (std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z)) {
                px = p.x;
                py = p.y;
                pz = p.z;
                ph = ENTITY::GET_ENTITY_HEADING(mover);
            }
        }

        const deardiary_cp::CpEvent ev = deardiary_cp::pollOnScriptFiber(g_base, realCam, px, py, pz, ph);
        // 2b. Poll mission completion flags (native 0x1F246A04BDDA99AE, flag 7) on the script thread while in world.
        {
            static bool s_compNeedRefresh = true;
            static uint64_t s_compLastGen = 0;
            static uint32_t s_compPrevActiveMission = 0;
            static double s_compLastPollSec = -10.0;
            static bool s_compLoggedUnavailable = false;
            const uint32_t curActiveMission = deardiary_cp::getRuntimeInfo(g_base).activeMissionScript;
            if (!realCam) {
                s_compNeedRefresh = true;
            } else {
                if (s_compPrevActiveMission != 0 && curActiveMission == 0) s_compNeedRefresh = true;
                uint64_t qGen = 0;
                bool hasQueries = false;
                AcquireSRWLockShared(&g_completionLock);
                qGen = g_completionQueryGen;
                hasQueries = !g_completionQueries.empty();
                ReleaseSRWLockShared(&g_completionLock);
                const bool due = s_compNeedRefresh || qGen != s_compLastGen || (g_nowSec - s_compLastPollSec >= 3.0);
                if (hasQueries && due) {
                    s_compNeedRefresh = false;
                    s_compLastGen = qGen;
                    s_compLastPollSec = g_nowSec;
                    if (!nativeExists(kNativeGetMissionFlag)) {
                        bool notify = false;
                        AcquireSRWLockExclusive(&g_completionLock);
                        if (!g_liveCompletionChecked || g_liveCompletionReadable) {
                            g_liveCompletionChecked = true;
                            g_liveCompletionReadable = false;
                            g_liveCompletedScripts.clear();
                            rebuildAllowedActiveTitlesLocked();
                            notify = true;
                        }
                        ReleaseSRWLockExclusive(&g_completionLock);
                        if (!s_compLoggedUnavailable) {
                            s_compLoggedUnavailable = true;
                            logf("mission completion: native 0x1F246A04BDDA99AE unavailable in running game");
                        }
                        if (notify) deardiary_replay_ui::markDirty();
                    } else {
                        std::vector<std::pair<uint32_t, std::vector<uint32_t>>> queries;
                        AcquireSRWLockShared(&g_completionLock);
                        queries.reserve(g_completionQueries.size());
                        for (const CompletionQuery& q : g_completionQueries) {
                            if (!q.contentIds.empty()) queries.emplace_back(q.scriptHash, q.contentIds);
                        }
                        ReleaseSRWLockShared(&g_completionLock);
                        std::unordered_map<uint32_t, bool> flagCache;
                        flagCache.reserve(320);
                        std::set<uint32_t> doneNow;
                        for (const auto& [sh, ids] : queries) {
                            for (uint32_t h : ids) {
                                auto it = flagCache.find(h);
                                bool okFlag = false;
                                if (it != flagCache.end()) {
                                    okFlag = it->second;
                                } else {
                                    okFlag = _UNNAMED::_0x1F246A04BDDA99AE(int(h), kMissionFlagCompleted) != FALSE;
                                    flagCache.emplace(h, okFlag);
                                }
                                if (okFlag) {
                                    doneNow.insert(sh);
                                    break;
                                }
                            }
                        }
                        bool changed = false;
                        const size_t doneCount = doneNow.size();
                        AcquireSRWLockExclusive(&g_completionLock);
                        if (!g_liveCompletionChecked || !g_liveCompletionReadable || g_liveCompletedScripts != doneNow) {
                            g_liveCompletionChecked = true;
                            g_liveCompletionReadable = true;
                            g_liveCompletedScripts = std::move(doneNow);
                            rebuildAllowedActiveTitlesLocked();
                            changed = true;
                        }
                        ReleaseSRWLockExclusive(&g_completionLock);
                        if (changed) {
                            logf("mission completion (native 0x1F246A04BDDA99AE flag 7): %zu mission(s) finished in current session",
                                 doneCount);
                            deardiary_replay_ui::markDirty();
                        }
                    }
                }
            }
            s_compPrevActiveMission = curActiveMission;
        }
        if (ev.valid) {
            if (ev.wasRestored) {
                if (ev.missionScript == g_directRearm.script) g_directRearm.watching = false;
                logf("confirmed restored checkpoint active: script=%08X tid=%u cp=%08X (CP #%d, scene='%s')",
                     ev.missionScript, ev.missionTid, ev.checkpointHash, std::max(1, int(ev.ord)), ev.scene.c_str());
                if (g_api) {
                    std::string msg = strFmt("Dear Diary: Checkpoint #%d ripristinato [%08X]",
                                             std::max(1, int(ev.ord)), ev.checkpointHash);
                    notifyUser(msg.c_str());
                }
            } else if (g_replayAttempt.active) {
                // A replay request is reloading the mission (checkpoint jump): the run being replaced can
                // still move (fail, bust) for ~15 s before the fade. Its checkpoints are not progress.
                logf("checkpoint %08X of %08X not recorded: replay request pending", ev.checkpointHash,
                     ev.missionScript);
            } else if (g_optAutoCheckpoints.load(std::memory_order_relaxed)) {
                updateLivePos();
                postRecordCheckpoint(ev.missionScript, ev.checkpointHash, int(ev.ord), ev.scene, false,
                                     ev.hasTriggerPos, ev.tx, ev.ty, ev.tz, ev.theading);
                logf("auto-recorded mission checkpoint: script=%08X tid=%u cp=%08X ord=%d scene='%s'",
                     ev.missionScript, ev.missionTid, ev.checkpointHash, int(ev.ord), ev.scene.c_str());
            }
        }

        if (g_switchPhase.load() == SwitchPhase::loadingBase &&
            !s_directLoadMs && !loadPreparing && !g_directSlOp.load() && realCam &&
            // Keep the worker disarmed through the first seconds of streamed gameplay.
            // A second load during the camera handoff can interrupt the base save restore.
            g_realGameplayStableSec >= 12.0 && !g_replayAttempt.active &&
            !g_hubRelaunch.waiting && !g_warpState.active && !g_directLoadPending.load() &&
            deardiary_cp::getRuntimeInfo(g_base).activeMissionScript == 0) {
            g_replaySession = {};
            g_switchPhase.store(SwitchPhase::ready);
        }
        if (ev.valid && ev.wasRestored && g_switchPhase.load()==SwitchPhase::launching)
            g_switchPhase.store(SwitchPhase::idle);
        // 3. Auto-approach mission trigger after loading the base pre-mission save while armed
        // Replay session bookkeeping: ends once its mission thread has been gone for a while (not while a
        // replay request of ours is reloading it).
        if (g_replaySession.script != 0 && !g_replayAttempt.active) {
            if (deardiary_cp::findScriptThread(g_base, g_replaySession.script) != 0) {
                g_replaySession.goneSinceSec = -1.0;
            } else if (g_replaySession.goneSinceSec < 0.0) {
                g_replaySession.goneSinceSec = g_nowSec;
            } else if (g_nowSec - g_replaySession.goneSinceSec >= 6.0) {
                logf("native replay: session of %08X over", g_replaySession.script);
                g_replaySession = ReplaySession{};
            }
        }
        const bool replayJump = armed.active && armed.missionScript != 0 &&
                                armed.missionScript == g_replaySession.script &&
                                deardiary_cp::findScriptThread(g_base, armed.missionScript) != 0;
        // 3a. Armed mission already running (started by the story hub, e.g. the mission a save resumes or
        //     the one being played): terminate its thread. The hub relaunches it within ~1 s exactly like
        //     "Retry from checkpoint" and the interceptor splices the armed checkpoint in. Not inside a
        //     replay session (replayJump, see ReplaySession): that jump goes through 3c.
        if (armed.active && armed.missionScript != 0 && !replayJump && realCam && g_realGameplayStableSec >= 1.4 &&
            !g_hubRelaunch.waiting && g_hubRelaunch.armedId != armed.id && !g_warpState.active) {
            const uint32_t tid = deardiary_cp::findScriptThread(g_base, armed.missionScript);
            if (tid != 0) {
                g_hubRelaunch = HubRelaunch{armed.id, armed.missionScript, g_nowSec, true};
                g_autoWarpDoneForArmed = true;
                deardiary_cp::terminateScriptThread(tid);  // passes the kill veto of a direct start
                logf("hub relaunch: mission %08X already running (tid=%u): thread terminated, waiting for the "
                     "relaunch at CP #%d [%08X]", armed.missionScript, tid, armed.ord, armed.checkpointHash);
            }
        }
        if (g_hubRelaunch.waiting) {
            if (!armed.active || armed.id != g_hubRelaunch.armedId) {
                g_hubRelaunch.waiting = false;
                logf("hub relaunch: %08X relaunched by the game with the armed checkpoint", g_hubRelaunch.script);
            } else if (g_nowSec - g_hubRelaunch.atSec >= 10.0) {
                g_hubRelaunch.waiting = false;
                g_autoWarpDoneForArmed = false;  // fall back to the trigger approach
                logf("hub relaunch: %08X was not relaunched within 10 s", g_hubRelaunch.script);
            }
        }
        // 3b. Direct start (experimental, armed line field "direct" or the menu toggle): the armed mission
        //     is started from freeroam by redirecting a story-hub relaunch (deardiary_cp::tickDirectLaunch).
        const bool directMode = armed.directLaunch || g_optDirectStart.load(std::memory_order_relaxed);
        if (directMode && !g_directLaunchActive && !g_hubRelaunch.waiting && realCam && g_realGameplayStableSec >= 1.4 && armed.active &&
            armed.id != g_directRearm.suppressId &&
            armed.missionScript != 0 && !g_autoWarpDoneForArmed && !g_warpState.active &&
            g_sawNonGameplaySinceArm.load(std::memory_order_acquire) &&
            deardiary_cp::getRuntimeInfo(g_base).activeMissionScript == 0) {
            g_directLaunchActive = true;
            g_autoWarpDoneForArmed = true;
            g_directRearm.watching = false;
            g_directRearm.id = armed.id;
            g_directRearm.script = armed.missionScript;
            logf("direct launch: starting %08X at CP #%d [%08X] (%s)", armed.missionScript, armed.ord,
                 armed.checkpointHash, armed.id.c_str());
        }
        if (g_directLaunchActive) {
            const auto st = deardiary_cp::tickDirectLaunch(g_base, armed.missionScript ? armed.missionScript : 0,
                                                           armed.checkpointHash);
            if (st.state == deardiary_cp::DirectLaunchState::Launched) {
                g_directLaunchActive = false;
                logf("direct launch: mission started, tid=%u", st.tid);
                g_directRearm.watching = !g_directRearm.id.empty();
                g_directRearm.startSec = g_nowSec;
                g_directRearm.sawThread = false;
                g_directRearm.goneSinceSec = -1.0;
            } else if (st.state == deardiary_cp::DirectLaunchState::Failed) {
                g_directLaunchActive = false;
                logf("direct launch failed (%s): falling back to the trigger warp", st.detail.c_str());
                if (armed.active && armed.hasTriggerPos) requestWarpToArmedTrigger(true);
            }
        } else {
            deardiary_cp::finishDirectLaunch(g_base);
        }
        if (g_directRearm.warpAtSec >= 0.0 && g_nowSec >= g_directRearm.warpAtSec) {
            g_directRearm.warpAtSec = -1.0;
            if (armed.active && armed.id == g_directRearm.suppressId && armed.hasTriggerPos) {
                logf("direct launch: staged start done, warping to the recorded trigger of %08X", armed.missionScript);
                requestWarpToArmedTrigger(true);
            }
        }
        if (g_directRearm.watching) {
            const bool alive = deardiary_cp::findScriptThread(g_base, g_directRearm.script) != 0;
            if (alive) g_directRearm.sawThread = true;
            if (alive || !g_directRearm.sawThread) {
                g_directRearm.goneSinceSec = -1.0;
            } else if (g_directRearm.goneSinceSec < 0.0) {
                g_directRearm.goneSinceSec = g_nowSec;
            }
            if (g_nowSec - g_directRearm.startSec > 30.0) {
                g_directRearm.watching = false;
            } else if (g_directRearm.goneSinceSec >= 0.0 && g_nowSec - g_directRearm.goneSinceSec >= 1.5) {
                g_directRearm.watching = false;
                g_directRearm.suppressId = g_directRearm.id;
                AcquireSRWLockExclusive(&g_dataLock);
                g_recentlyConsumedArmedId.clear();
                ReleaseSRWLockExclusive(&g_dataLock);
                const std::string rearmId = g_directRearm.id;
                postOp([rearmId](deardiary_storage::Storage& s) { return s.armCheckpoint(rearmId, "", false); });
                g_autoWarpDoneForArmed = true;
                g_directRearm.warpAtSec = g_nowSec + 3.0;
                logf("direct launch: %08X ended before its checkpoint was reached; checkpoint re-armed for "
                     "the native launch (%s)", g_directRearm.script, g_directRearm.id.c_str());
            }
        }
        // 3c. Native Mission Replay (armed line field 15 "replay"): ask the game's replay pipeline to start
        //     the mission (deardiary_cp::tickReplayLaunch); the interceptor splices the checkpoint.
        //     Inside a replay session of the armed mission (replayJump) the request is posted while the
        //     mission runs: the replay reloads the save and relaunches it at the new checkpoint.
        if (armed.active && (armed.replayLaunch || replayJump) && armed.missionScript != 0 && !g_replayAttempt.active &&
            armed.id != g_replayAttempt.doneId &&
            realCam && g_realGameplayStableSec >= 3.0 && !g_hubRelaunch.waiting && !g_warpState.active &&
            (replayJump || deardiary_cp::getRuntimeInfo(g_base).activeMissionScript == 0)) {
            g_replayAttempt.active = true;
            g_replayAttempt.id = armed.id;
            g_replayAttempt.script = armed.missionScript;
            g_replayAttempt.missionId = armed.replayMissionId ? armed.replayMissionId : g_replaySession.missionId;
            g_replayAttempt.jump = replayJump;
            g_replayAttempt.stopped = false;
            g_autoWarpDoneForArmed = true;
            const bool done = g_liveCompletionReadable && g_liveCompletedScripts.count(armed.missionScript) != 0;
            deardiary_cp::setStoryMissionDone(done);
            if (done && deardiary_cp::getArmedCheckpoint().storyResume)
                queueToast(isEnglishUi() ? "Mission already finished in this save: starting it as a Replay"
                                         : "Missione gi\xC3\xA0 finita in questo salvataggio: parte come Replay");
            logf("native replay: requesting %08X (mission id %08X) at CP #%d [%08X] (%s%s)", armed.missionScript,
                 g_replayAttempt.missionId, armed.ord, armed.checkpointHash, armed.id.c_str(),
                 replayJump ? ", checkpoint jump inside the replay session" : "");
        }
        // After a load the game keeps the character in a pose until the first input, and the request waits for it.
        // Say so once, or it looks like nothing happens.
        if (armed.active && armed.replayLaunch && !replayJump && !g_replayAttempt.active && armed.id != g_replayAttempt.doneId &&
            armed.id != g_idlePoseToastId && !loadingScreen && !realCam && CAM::IS_SCREEN_FADED_IN() != FALSE) {
            if (g_idlePoseSinceSec < 0.0) g_idlePoseSinceSec = g_nowSec;
            if (g_nowSec - g_idlePoseSinceSec >= (g_idlePoseFlyIns > 0 ? 3.0 : 12.0)) {
                g_idlePoseToastId = armed.id;
                g_idlePoseFlyIns = 0;
                logf("native replay: %08X waits for the first input after the load", armed.missionScript);
                queueToast(isEnglishUi() ? "Dear Diary: move to start the mission"
                                         : "Dear Diary: muoviti per far partire la missione");
            }
        } else {
            // The load first shows a shot of the city (a few seconds, then a fade), which is not the pose yet.
            if (loadingScreen) g_idlePoseFlyIns = 0;
            else if (!realCam && g_idlePoseSinceSec >= 0.0 && g_nowSec - g_idlePoseSinceSec >= 2.0) ++g_idlePoseFlyIns;
            g_idlePoseSinceSec = -1.0;
        }
        // Waiting armed Replay / Story request that did not start: why (every 10 s, log only)
        if (armed.active && (armed.replayLaunch || replayJump) && !g_replayAttempt.active && armed.id != g_replayAttempt.doneId &&
            g_nowSec - g_lastReplayWaitLogSec >= 10.0) {
            g_lastReplayWaitLogSec = g_nowSec;
            const auto rt = deardiary_cp::getRuntimeInfo(g_base);
            logf("native replay: %08X armed, waiting (realCam=%d stable=%.1fs hubRelaunch=%d warp=%d activeMission=%08X "
                 "char=%s)", armed.missionScript, int(realCam), g_realGameplayStableSec, int(g_hubRelaunch.waiting),
                 int(g_warpState.active), rt.activeMissionScript, deardiary_cp::characterName(rt.playerCharacter));
        }
        if (g_replayAttempt.active) {
            // Not tied to armed.active: the splice auto-disarms the checkpoint when the mission launches.
            const auto st = deardiary_cp::tickReplayLaunch(g_base, g_replayAttempt.script, g_replayAttempt.missionId);
            if (st.state == deardiary_cp::ReplayLaunchState::Pending && st.handedToHub && g_replayAttempt.jump &&
                !g_replayAttempt.stopped) {
                g_replayAttempt.stopped = true;
                Ped me = PLAYER::PLAYER_PED_ID();
                if (me.valid() && ENTITY::DOES_ENTITY_EXIST(me) && !ENTITY::IS_ENTITY_DEAD(me)) {
                    ENTITY::SET_ENTITY_INVINCIBLE(me, FALSE);
                    ENTITY::SET_ENTITY_HEALTH(me, 0, Entity(), FALSE, FALSE);
                }
                logf("native replay: checkpoint jump, failing the running %08X (player killed, dead=%d) so that "
                     "the hub starts the replay", g_replayAttempt.script,
                     int(me.valid() && ENTITY::IS_ENTITY_DEAD(me)));
            }
            if (st.state != deardiary_cp::ReplayLaunchState::Pending) {
                g_replayAttempt.active = false;
                g_replayAttempt.doneId = g_replayAttempt.id;
                if (st.state == deardiary_cp::ReplayLaunchState::Launched) {
                    if (!st.storyResume) {
                        g_replaySession = ReplaySession{g_replayAttempt.script, g_replayAttempt.missionId, -1.0};
                    }
                    logf("native replay: mission started by the hub, tid=%u (%s)", st.tid, st.detail.c_str());
                } else {
                    logf("native replay failed: %s", st.detail.c_str());
                    if (armed.active && !g_replayAttempt.jump) {
                        if (armed.missionScript != 0 && armed.id != g_directRearm.suppressId &&
                            !g_directLaunchActive && !g_hubRelaunch.waiting &&
                            deardiary_cp::getRuntimeInfo(g_base).activeMissionScript == 0) {
                            g_directLaunchActive = true;
                            g_autoWarpDoneForArmed = true;
                            g_directRearm.watching = false;
                            g_directRearm.id = armed.id;
                            g_directRearm.script = armed.missionScript;
                            logf("native replay failed -> falling back to direct launch of %08X at CP #%d [%08X]",
                                 armed.missionScript, armed.ord, armed.checkpointHash);
                        } else if (armed.hasTriggerPos && g_optAutoWarpTrigger.load(std::memory_order_relaxed)) {
                            logf("native replay failed -> falling back to trigger warp");
                            requestWarpToArmedTrigger(true);
                        }
                    }
                }
            }
        }
        if (realCam && g_realGameplayStableSec >= 1.4 && !directMode && !armed.replayLaunch && !g_hubRelaunch.waiting &&
            g_optAutoWarpTrigger.load(std::memory_order_relaxed) &&
            armed.active && armed.autoWarp && armed.hasTriggerPos &&
            !g_autoWarpDoneForArmed && !g_warpState.active &&
            g_sawNonGameplaySinceArm.load(std::memory_order_acquire)) {
            const auto rt = deardiary_cp::getRuntimeInfo(g_base);
            if (rt.activeMissionScript == 0) {
                g_autoWarpDoneForArmed = true;
                requestWarpToArmedTrigger(true);
            }
        }
    }
#else
    (void)dt;
#endif
}

void standaloneScriptMain() {
    uint64_t lastMs = GetTickCount64();
    for (;;) {
        const uint64_t nowMs = GetTickCount64();
        const double dt = std::min(0.25, std::max(0.0, double(nowMs - lastMs) / 1000.0));
        lastMs = nowMs;
        g_nowSec += dt;
        g_uiTickSeq.fetch_add(1, std::memory_order_release);
        g_uiTickMs.store(nowMs, std::memory_order_release);
        tickCheckpointRuntime(dt);
        tickDirectSaveLoad();
        if (g_nowSec - g_lastPosWrite >= 0.5) {
            g_lastPosWrite = g_nowSec;
            updateLivePos();
        }
        WAIT(50);
    }
}

void KEROSENE_CALL onTick(void*, double dt) {
    g_nowSec += dt;
    g_uiTickSeq.fetch_add(1, std::memory_order_release);
    g_uiTickMs.store(GetTickCount64(), std::memory_order_release);

    if (g_api && KEROSENE_API_HAS(g_api, get_state)) {
        const uint32_t st = g_api->get_state(g_api->context);
        g_cleanMode.store((st & (KEROSENE_STATE_CLEAN_MODE | KEROSENE_STATE_HIDDEN_FROM_CAPTURE)) != 0,
                          std::memory_order_relaxed);
        g_menuOpen.store((st & KEROSENE_STATE_MENU_OPEN) != 0, std::memory_order_relaxed);
    }


    tickCheckpointRuntime(dt);
    tickDirectSaveLoad();

    // QuickSave hotkey polling during active gameplay
    const int qVk = quickSaveVk();
    if (qVk != 0 && isGameForeground() &&
        !g_slOpenAtomic.load(std::memory_order_acquire) &&
        !g_menuOpen.load(std::memory_order_relaxed) &&
        !DLC::GET_IS_LOADING_SCREEN_ACTIVE()) {
        const bool down = (GetAsyncKeyState(qVk) & 0x8000) != 0;
        if (down && !g_prevQuickSaveDown) {
            triggerQuickSave(false);
        }
        g_prevQuickSaveDown = down;
    } else {
        g_prevQuickSaveDown = false;
    }

    if (g_nowSec - g_lastPosWrite >= 0.5) {
        g_lastPosWrite = g_nowSec;
        updateLivePos();  // RAM only (P2-24)
    }

    // Toasts from the worker's storage calls (in RAM: no notify.txt, P2-16)
    std::deque<std::string> toasts;
    AcquireSRWLockExclusive(&g_toastLock);
    toasts.swap(g_toasts);
    ReleaseSRWLockExclusive(&g_toastLock);
    if (g_api) {
        for (const std::string& msg : toasts) {
            const bool allow = g_optToast.load(std::memory_order_relaxed) || !isSaveToastMessage(msg);
            if (allow) notifyUser(msg.c_str());
        }
    }
}

std::atomic<bool> g_shutdownDone{false};

// Every code patch back to the game's original bytes. Never waits on a thread (it may run under the loader
// lock in the DETACH fallback); uninstallLaunchHook's own lock waits are bounded.
void restoreCodePatches() {
#ifdef DD_RUNTIME
    deardiary_cp::uninstallLaunchHook();  // idempotent; pins the module itself if bytecode references it
    g_cpPatched.store(false, std::memory_order_release);
    // P0-3: each UI site that was patched is restored, also when only some of the 4 succeeded
    const uint64_t uiSites[4] = {kSetModeCallRva, kFocusCallRva, kCloseClearCallRva, kMsgClearCallRva};
    const int32_t uiOrig[4] = {g_origSetModeRel, g_origFocusRel, g_origCloseClearRel, g_origMsgClearRel};
    int restored = 0;
    for (int i = 0; i < 4; ++i) {
        if (g_uiSitePatched[i] && writeRelAt(uiSites[i], uiOrig[i])) {
            g_uiSitePatched[i] = false;
            ++restored;
        }
    }
    g_uiPatched = false;
    if (restored) logf("saveload_scene UI call sites restored (%d)", restored);
    if (g_titlePatched) {
        if (writeRelAt(kTitleCallSiteRva, g_origTitleRel)) g_titlePatched = false;
        logf("saveload_scene title call site restored%s", g_titlePatched ? " FAILED" : "");
    }
#ifdef DEARDIARY_ENABLE_LAB
    if (g_gcPatched) {
        if (g_origGc1Rel) writeRelAt(kGcScan1CallRva, g_origGc1Rel);
        if (g_origGc2Rel) writeRelAt(kGcScan2CallRva, g_origGc2Rel);
        g_gcPatched = false;
        logf("Checkpoint Lab GC capture sites restored");
    }
#endif
    // -1: a worker that is still winding down must not re-patch; startWorker() re-arms the check on re-init
    g_hookState.store(-1, std::memory_order_release);
#endif
}

void startWorker() {
    if (g_workerThread) return;
#ifdef DD_RUNTIME
    // Re-init after a teardown (module pinned by the replay bytecode patch, Kerosene reloaded it): the same
    // image is reused without DllMain, so the native hooks are checked and installed again.
    if (g_shutdownDone.load(std::memory_order_acquire)) g_hookState.store(0, std::memory_order_release);
#endif
    g_shutdownDone.store(false, std::memory_order_release);
    g_stopThread.store(false, std::memory_order_release);
    g_workerThread = CreateThread(nullptr, 0, workerProc, nullptr, 0, nullptr);
}

// Stops and joins the worker (NOT under the loader lock). If it does not stop in time the module is pinned:
// an unload would otherwise leave it running in unmapped code.
bool stopWorker(DWORD waitMs) {
    g_stopThread.store(true, std::memory_order_release);
    HANDLE th = static_cast<HANDLE>(InterlockedExchangePointer(&g_workerThread, nullptr));
    if (!th) return true;
    const DWORD r = WaitForSingleObject(th, waitMs);
    CloseHandle(th);
    if (r != WAIT_OBJECT_0) {
        logf("worker did not stop within %lu ms", (unsigned long)waitMs);
        pinSelfModule("worker still running at shutdown");
        return false;
    }
    return true;
}

// Full teardown (kerosene_addon_shutdown: Insert hot reload / game exit). P0-3: everything that waits lives
// here, never in DllMain.
void teardownAll() {
    g_guiArmed.store(false, std::memory_order_release);
    g_guiMode.store(kInputNone, std::memory_order_release);
    const bool workerStopped = stopWorker(8000);  // the worker closes its LL hook thread and overlay window
    stopGuiHookThread();                          // idempotent: LL hooks never outlive the module
    if (workerStopped) {
        deardiary_txd::shutdownOnGameThread();
        deardiary_replay_ui::uninstall();  // idempotent: the worker already restored the hooks
        savediary_overlay::destroy();  // idempotent: UnregisterClassW + GDI+ image cache + GdiplusShutdown
        shutdownBackend();             // capture (GDI+, RAM frames) + storage flush
    }
    if (g_standaloneScriptReg && g_selfMod) {
        scriptUnregister(g_selfMod);
        g_standaloneScriptReg = false;
    }
    restoreCodePatches();
    Sleep(30);  // let a game thread that was inside one of our hook functions leave it before the unmap
    AcquireSRWLockExclusive(&g_opLock);
    g_ops.clear();
    ReleaseSRWLockExclusive(&g_opLock);
    AcquireSRWLockExclusive(&g_toastLock);
    g_toasts.clear();
    ReleaseSRWLockExclusive(&g_toastLock);
    g_shutdownDone.store(true, std::memory_order_release);
    logf("shutdown complete");
}

#ifndef DEARDIARY_PENGVIN  // the .so is started and stopped by pengvin/src/entry.cpp
// DLL_PROCESS_DETACH by FreeLibrary without kerosene_addon_shutdown: loader lock held, so NOTHING waits.
// Signals the threads, restores the code patches, leaves GDI+ / storage / joins alone.
void detachNonBlocking() {
    g_stopThread.store(true, std::memory_order_release);
    g_guiArmed.store(false, std::memory_order_release);
    g_guiMode.store(kInputNone, std::memory_order_release);
    if (g_hookThreadId) PostThreadMessageW(g_hookThreadId, WM_QUIT, 0, 0);
    deardiary_replay_ui::detachNoWait();  // UiEventMgr::Post + RBF factory bytes back, no waits
    restoreCodePatches();
}
#endif

}  // namespace

#ifndef DEARDIARY_PENGVIN
KEROSENE_ADDON_MANIFEST("githmagl.dear-diary", "Ethanol Replay (modified Dear Diary)", DEARDIARY_VERSION, 1);
#endif

extern "C" {

KEROSENE_EXPORT int32_t KEROSENE_CALL kerosene_addon_info(KeroseneAddonInfoV1* out) {
    if (!out) return KEROSENE_BAD_ARG;
    out->abi_major = KEROSENE_ADDON_ABI_MAJOR;
    out->abi_minor = 1;
    snprintf(out->id, sizeof(out->id), "githmagl.dear-diary");
    snprintf(out->name, sizeof(out->name), "Dear Diary");
    snprintf(out->version, sizeof(out->version), "%s", kVersion);
    return KEROSENE_OK;
}

KEROSENE_EXPORT int32_t KEROSENE_CALL kerosene_addon_init(const KeroseneApiV1* api) {
    if (!api || api->size < offsetof(KeroseneApiV1, log) + sizeof(api->log)) return KEROSENE_UNSUPPORTED_ABI;
    g_api = api;
    void* c = api->context;

    // Standalone backend: storage (vault / pages / search / checkpoints) + in-process capture, then the
    // first snapshot (entries, page, armed checkpoint -> launch interceptor). The worker is (re)started
    // here too: after a teardown of a pinned module Kerosene re-inits the same image without DllMain.
    ensureBackend();
    startWorker();
    api->register_tick(c, onTick, nullptr);

    g_mainPage = api->menu_create(c, "Ethanol Replay (modified Dear Diary)");
#ifdef DEARDIARY_ENABLE_LAB
    g_labPage = api->menu_create(c, "Checkpoint Lab (R&D)");
#endif

    // F4 > Dear Diary holds settings and status only. Everything the player does (saves, pages, search, stars,
    // labels, checkpoints, mission replay) lives in the vanilla pause menu: Pausa > Partita > Salva / Carica
    // (details column) and "Replay Missioni" (Pausa > Partita).
    const bool hasHeaders = KEROSENE_API_HAS(api, add_header);
    const bool hasSaved = KEROSENE_API_HAS(api, item_set_saved);

    if (hasHeaders) api->add_header(c, g_mainPage, "Ethanol Replay · modified Dear Diary settings");
    KeroItem tOverlay = api->add_toggle(
        c, g_mainPage, "Save/Load Overlay (Photo + Map)",
        "Shows screenshot, Leonida minimap pin, star badge & page bar inside ESC > Game > Save/Load.",
        1, onToggleOverlay, nullptr);
    KeroItem tInteractive = api->add_toggle(
        c, g_mainPage, "Save/Load Search & Click GUI",
        "Search bar (F3 or Ctrl+F), label editor (F7) and clickable pages on the Save/Load card, by mouse and keyboard. "
        "Off = display-only card, no input hooks.",
        1, onToggleInteractive, nullptr);
    KeroItem tTitles = api->add_toggle(
        c, g_mainPage, "Show Location in Slot Titles",
        "Appends the save's location to each slot title in RAM only (never modifies save files on disk).",
        1, onToggleTitles, nullptr);
    KeroItem tUnpause = api->add_toggle(
        c, g_mainPage, "Pre-Pause D3D12 Shot",
        "While in the world, one GPU-only copy of the presented frame per second stays in VRAM (no CPU readback, "
        "nothing on disk): a save made from the pause menu gets the last in-world frame, not the menu. "
        "Off = the shot is taken at save time.",
        1, onToggleLiveShot, nullptr);
    KeroItem tAutoCp = api->add_toggle(
        c, g_mainPage, "Auto-Record Checkpoints",
        "Automatically records every mission checkpoint reached (Replay Missioni shows them with their screenshot).",
        1, onToggleAutoCheckpoints, nullptr);
    KeroItem tAutoWarp = api->add_toggle(
        c, g_mainPage, "Auto-Warp to Trigger",
        "After loading an armed checkpoint's base save, automatically moves you onto the mission start spot.",
        1, onToggleAutoWarpTrigger, nullptr);
    KeroItem tAutoEmpty = api->add_toggle(
        c, g_mainPage, "Save Opens on Empty Slot",
        "Automatically moves focus to the first empty (New Save) slot when opening ESC > Game > Save.",
        1, onToggleAutoEmpty, nullptr);
    KeroItem tToast = api->add_toggle(
        c, g_mainPage, "Save Notification Toast",
        "Show the corner confirmation toast when a save / quicksave is recorded (optional).",
        1, onToggleToast, nullptr);
    KeroItem tGamepad = api->add_toggle(
        c, g_mainPage, "Gamepad Shortcuts",
        "XInput controller inside ESC > Game > Save/Load: LB/RB = previous/next page, Y = search, LS = favorite, X = checkpoint.",
        1, onToggleGamepad, nullptr);
    static const char* const kQsOpts[] = {"F2", "F3", "F1", "Off"};
    KeroItem lQsKey = api->add_list(
        c, g_mainPage, "QuickSave Hotkey",
        "Free F-key (unused by Kerosene and LarpCity) that triggers instant QuickSave during gameplay.",
        kQsOpts, 4, 0, onQuickSaveKeyChanged, nullptr);
    static const char* const kKeepOpts[] = {"1", "2", "5", "10"};
    KeroItem lKeep = api->add_list(
        c, g_mainPage, "Keep Autosaves",
        "How many rolling autosaves to keep in the Vault without deleting (starred autosaves are always kept).",
        kKeepOpts, 4, 2, onKeepAutosavesChanged, nullptr);
    static const char* const kLangOpts[] = {"Auto (OS)", "English", "Italiano"};
    KeroItem lLang = api->add_list(
        c, g_mainPage, "Native UI Language",
        "Language for native Pause Menu screens (Load Game & Mission Replay). Takes effect on next Pause open.",
        kLangOpts, 3, 0, onLangChanged, nullptr);
    KeroItem tShowAll = api->add_toggle(
        c, g_mainPage, "Show all missions",
        "Show all missions in Mission Replay, including unfinished ones (spoilers). Off = only completed missions and recorded checkpoints.",
        0, onToggleShowAllMissions, nullptr);
#ifdef DEARDIARY_PENGVIN
    static const char* const kRunCharOpts[] = {"Auto", "Lucia", "Jason"};
    api->add_list(c, g_mainPage, "Replay Character", "", kRunCharOpts, 3, 0, onRunCharChanged, nullptr);
    static const char* const kRunLoadoutOpts[] = {"Vanilla", "Pistol", "Assault", "Arsenal", "Stealth"};
    static_assert(sizeof(kRunLoadoutOpts) / sizeof(*kRunLoadoutOpts) == size_t(deardiary_storage::kLoadoutCount), "one name per loadout");
    api->add_list(c, g_mainPage, "Replay Loadout", "", kRunLoadoutOpts, uint32_t(deardiary_storage::kLoadoutCount), 0,
                  onRunLoadoutChanged, nullptr);
    static const char* const kRunModeOpts[] = {"Replay", "Story Resume"};
    api->add_list(c, g_mainPage, "Replay Mode", "", kRunModeOpts, 2, 0, onRunModeChanged, nullptr);
#endif
    if (hasSaved) {
        for (KeroItem it : {tOverlay, tInteractive, tTitles, tUnpause, tAutoCp, tAutoWarp, tAutoEmpty, tToast, tGamepad,
                            lQsKey, lKeep, lLang, tShowAll}) {
            api->item_set_saved(c, it, 1);
        }
    }

    if (hasHeaders) api->add_header(c, g_mainPage, "Status & Dev");
    api->add_info(c, g_mainPage, "About", "Free software (GPLv3). Updates and source code: github.com/githmagl/dear-diary",
                  onAboutInfo, nullptr);
    api->add_info(c, g_mainPage, "Capture Backend",
                  "Screenshot source: D3D12 Present readback (zero flash) or the screen BitBlt fallback.",
                  onCaptureBackendInfo, nullptr);
    api->add_info(c, g_mainPage, "Active Hooks",
                  "Save/Load screen, RAM slot titles, checkpoint launch interceptor, Replay Missioni (UiEventMgr::Post).",
                  onHooksInfo, nullptr);
    api->add_info(c, g_mainPage, "Recorded Entries & Checkpoints", "Saves in the Dear Diary Vault and recorded mission checkpoints.",
                  onEntriesInfo, nullptr);
    api->add_info(c, g_mainPage, "Current Page", "Active Vault page mounted into vanilla SARC0000..SARC0013 slots.",
                  onPageInfo, nullptr);
    api->add_info(c, g_mainPage, "Armed Checkpoint",
                  "Checkpoint waiting to be launched: mission, CP, mode (Replay / Story / Direct / Warp), character, loadout.",
                  onArmedCpInfo, nullptr);
    api->add_info(c, g_mainPage, "Saves Folder",
                  "Saves folder certainty status (certain vs safe mode when multiple runners are present).",
                  onSavesFolderInfo, nullptr);
    api->add_info(c, g_mainPage, "Safety Backup",
                  "Pre-resume verified copies of live SARC saves and Player profile (created before Replay / Story Resume / Savegame+).",
                  onSafetyBackupInfo, nullptr);
    api->add_action(c, g_mainPage, "Restore Safety Backup",
                    "Restores the latest verified pre-resume safety backup (press twice within 10s to confirm). Runs in background.",
                    onRestoreSafetyBackup, nullptr);
    api->add_action(c, g_mainPage, "Reload Dear Diary",
                    "Re-reads the Vault snapshot and refreshes the Save/Load screen overlay.",
                    onReload, nullptr);

#ifdef DEARDIARY_ENABLE_LAB
    api->add_link(c, g_mainPage, "Checkpoint Lab (R&D)",
                  "Read-only RAGE 9 mission/checkpoint & GC root inspector (saves diffs to save_diary/lab/).",
                  g_labPage);

    // Checkpoint Lab (R&D) subpage
    if (hasHeaders) api->add_header(c, g_labPage, "Capture");
    api->add_action(c, g_labPage, "Capture Lab Snapshot (Manual)",
                    "Dumps active script threads + GC root objects + automatic diff against previous snapshot to save_diary/lab/.",
                    onLabCaptureManual, nullptr);
    api->add_action(c, g_labPage, "Capture After Retry Checkpoint",
                    "Takes a snapshot tagged 'retry' right after pressing Retry from Checkpoint so we can isolate the retry struct.",
                    onLabCaptureRetry, nullptr);
    KeroItem tLabAuto = api->add_toggle(
        c, g_labPage, "Auto-Capture on Mission/Checkpoint",
        "Automatically captures snapshot + diff whenever missionFlag or checkpoint counter changes (zero overhead when OFF).",
        0, onToggleLabAuto, nullptr);
    if (hasSaved) api->item_set_saved(c, tLabAuto, 1);
    api->add_action(c, g_labPage, "Reset Diff Baseline",
                    "Clears the previous snapshot in memory before starting a fresh mission test.",
                    onLabResetBaseline, nullptr);
    if (hasHeaders) api->add_header(c, g_labPage, "Live RAGE 9 State");
    api->add_info(c, g_labPage, "Mission / Checkpoint", "Live g_missionFlag (0x1498F84A8) and checkpoint counter (0x1476D02AC).", onLabMissionInfo, nullptr);
    api->add_info(c, g_labPage, "Active Script Threads", "Count of live RAGE 9 script threads (0x149DF7858).", onLabThreadsInfo, nullptr);
    api->add_info(c, g_labPage, "GC Root Manager", "Captured RAGE 9 GC RootMgr pointer & static root table size.", onLabGcInfo, nullptr);
    api->add_info(c, g_labPage, "Lab Snapshots Saved", "Total snapshots saved to mods/Kerosene/save_diary/lab/.", onLabSnapsInfo, nullptr);
#endif  // DEARDIARY_ENABLE_LAB

    if (KEROSENE_API_HAS(api, subscribe)) {
        g_cleanSub = api->subscribe(c, KEROSENE_EVENT_CLEAN_MODE_CHANGED, onCleanEvent, nullptr);
    }

    registerSaveLocations();
    api->log(c, KEROSENE_LOG_INFO, g_storage.savesRootFound()
                 ? "Dear Diary " DEARDIARY_VERSION " by githmagl ready (Vault + Pages + Search + Checkpoints + Replay Missioni + D3D12 shots)"
                 : g_storage.savesRootStatus() == deardiary_storage::SavesRootStatus::Ambiguous
                       ? "Dear Diary " DEARDIARY_VERSION " by githmagl ready in SAFE MODE: multiple save folders found (save manually once or set saves_root= in save_diary\\config.ini)"
                       : "Dear Diary " DEARDIARY_VERSION " by githmagl ready in SAFE MODE: saves folder not found (set saves_root= in save_diary\\config.ini)");
    return KEROSENE_OK;
}

// Kerosene calls this before unloading the addon (Insert hot reload, game exit). Not under the loader lock:
// the whole teardown (join threads, unhook, UnregisterClassW, GDI+ / storage shutdown) happens here (P0-3).
KEROSENE_EXPORT void KEROSENE_CALL kerosene_addon_shutdown(void) {
    if (g_api && g_cleanSub && KEROSENE_API_HAS(g_api, unsubscribe)) {
        g_api->unsubscribe(g_api->context, g_cleanSub);
    }
    g_cleanSub = 0;
    g_api = nullptr;
    teardownAll();
}

}  // extern "C"

#ifndef DEARDIARY_PENGVIN
BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID reserved) {
    switch (reason) {
    case DLL_PROCESS_ATTACH: {
        g_selfMod = module;
        DisableThreadLibraryCalls(module);
        g_stopThread.store(false, std::memory_order_release);
        // If running standalone under ViceHook without Kerosene.asi in mods\, register our own script fiber
        wchar_t modPath[MAX_PATH] = {};
        GetModuleFileNameW(module, modPath, MAX_PATH);
        std::wstring mp(modPath);
        size_t sl = mp.find_last_of(L"\\/");
        std::wstring mdir = (sl != std::wstring::npos) ? mp.substr(0, sl + 1) : L"";
        if (!GetModuleHandleW(L"Kerosene.asi") && !fileExists(mdir + L"Kerosene.asi")) {
            scriptRegister(module, standaloneScriptMain);
            g_standaloneScriptReg = true;
        }
        // The thread only starts running after the loader lock is released; storage / capture init happen
        // there (or in kerosene_addon_init), never here.
        startWorker();
        break;
    }
    case DLL_PROCESS_DETACH:
        // P0-3: process exit -> the other threads are already gone and the OS reclaims everything.
        if (reserved) return TRUE;
        // FreeLibrary: kerosene_addon_shutdown normally did the full teardown already. Otherwise (a host that
        // skipped it) only non-blocking cleanup: ZERO waits under the loader lock.
        if (!g_shutdownDone.load(std::memory_order_acquire)) detachNonBlocking();
        break;
    }
    return TRUE;
}
#endif  // !DEARDIARY_PENGVIN
