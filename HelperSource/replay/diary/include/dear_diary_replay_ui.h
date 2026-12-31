// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 githmagl - Dear Diary, https://github.com/githmagl/dear-diary (additional terms: NOTICE.md)
// Dear Diary - Pausa > Partita > Replay Missioni, 100 % native fwui.
//
// No window, no input hook, no pad gate: the whole mission browser is made of rage__fwuiSubScreen pages that
// this module generates in RAM and injects into SCRN_PauseMenu when the game reads it (RBF reader factory
// detour). The game owns navigation, focus, scrolling, sounds, hints and Back:
//
//   Partita ── "Replay Missioni" ─▶ SS_DD_Replay
//   SS_DD_Replay : Ultima missione ▸, Capitolo 1..5 ▸, Storia: altre ▸, Secondarie ▸,
//                  Personaggio: X ▸, Loadout: Y ▸, Modalità: Z ▸
//   SS_DD_Ch_*   : one row per mission with playable checkpoints ─▶ SS_DD_M_<idx>
//   SS_DD_M_<idx>: one row per playable checkpoint
//                  A      → ScriptEventOp {DEAR_DIARY, dd_cp_<script>_<cp>} + FlowOp exit_to_game
//                  Toggle → ScriptEventOp {DEAR_DIARY, dd_sr_<script>_<cp>} + FlowOp exit_to_game (Riprendi Storia)
//   SS_DD_Opt_*  : choice rows, ScriptEventOp {DEAR_DIARY, dd_opt_...} + SubscreenLink fwuiExitSubscreen
//
// Every row posts its own DEAR_DIARY event; the UiEventMgr::Post detour swallows the channel (no script
// listens to it) and queues the hash; the worker resolves it with the action table of the menu it generated
// and, for a checkpoint, calls Config::onLaunch (arms the checkpoint) while the pause menu closes natively.
//
// Threads: the detours run on game threads and only touch atomics, a try-locked probe ring and the published
// layout buffers. The menu, the layout bytes and the launches are built on the Dear Diary worker (tick()).
// The first SCRN_PauseMenu read of a session builds the layout synchronously (the vanilla bytes are needed as
// templates and are only available then); later reads get the buffer prebuilt by the worker.
#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "dear_diary_storage.h"

namespace deardiary_replay_ui {

// RAGE joaat (Jenkins one-at-a-time on the lower-cased string), as the UI engine hashes EventChannel and
// HashParameter strings of the layouts.
constexpr uint32_t joaat(const char* s) {
    uint32_t h = 0;
    for (; *s; ++s) {
        char c = *s;
        if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
        h += uint8_t(c);
        h += h << 10;
        h ^= h >> 6;
    }
    h += h << 3;
    h ^= h >> 11;
    h += h << 15;
    return h;
}
static_assert(joaat("progress_menu") == 0x14B6FFAAu, "joaat check (kReplayRequestChannel)");
static_assert(joaat("item_selected") == 0xB841988Cu, "joaat check (kUiMsgAccepted)");
static_assert(joaat("PAUSE_MENU") == 0x01C46AD2u, "joaat check (pause menu channel, case-insensitive)");
uint32_t joaatStr(const std::string& s);

constexpr uint32_t kDdChannel = joaat("dear_diary");              // ScriptEventOp.EventChannel of our rows
constexpr uint32_t kDdOpenReplay = joaat("dd_open");              // HashParameter of the Partita entry
constexpr uint32_t kUiChanPauseMenu = 0x01C46AD2u;                 // joaat("PAUSE_MENU")
constexpr uint32_t kUiChanProgressMenu = 0x14B6FFAAu;              // joaat("progress_menu")
constexpr uint32_t kPauseMenuBack = joaat("back");                 // {PAUSE_MENU, BACK}: sub-screen closed

constexpr uint64_t kUiEventMgrPostRva = 0x01B96760;  // same value as deardiary_rva::kUiEventMgrPostRva
constexpr uint64_t kRbfReaderFactoryRva = 0x016B31C0;
constexpr uint64_t kMemoryDeviceRva = 0x078F6250;

// Shared GDI+ ARGB values for the Save/Load details column (src/dear_diary_overlay.cpp).
namespace style {
constexpr unsigned surface = 0xF6101010, strip = 0xFC090909, line = 0x46FFFFFF;
constexpr unsigned paper = 0xFFF6F4EF, ink = 0xFF141414, muted = 0xFFBFBEBA;
constexpr unsigned amber = 0xFFFFC363, hover = 0x36FFFFFF;
constexpr wchar_t family[] = L"Arial";
constexpr wchar_t search[] = L"Cerca (F3)";
}  // namespace style

struct LaunchRequest {
    uint32_t missionScript = 0;
    uint32_t checkpointHash = 0;
    int ord = 1;
    bool storyResume = false;      // false = Replay, true = Riprendi Storia
    uint8_t charChoice = 0;        // deardiary_storage::kCharAny / kCharLucia / kCharJason
    uint8_t loadoutPreset = 0;     // deardiary_storage::kLoadoutVanilla..kLoadoutStealth
    uint8_t missionDefaultChar = 0;
    std::string missionTitle;      // UTF-8, for logs / toasts
};
struct SaveItem {
    std::string id;            // vault entry id (or checkpoint id when isCheckpoint=true)
    std::string baseSaveId;    // for Savegame+ (isCheckpoint=true): vault base save id
    std::string title;         // display title (label or mission)
    std::string subtitle;      // landmark / clock / date (short row suffix)
    std::string kind;          // manual | quicksave | autosave | checkpoint
    bool starred = false;
    bool isCheckpoint = false; // true = Savegame+ (mid-mission checkpoint)
    // Extracted metadata for the native fwui right-side detail blade (2d)
    std::string mission;
    std::string pct;
    std::string place;
    std::string district;
    std::string region;
    std::string clockStr;
    std::string timestamp;
    std::string activeMissions;
    std::string cpScene;
    int cpOrd = 0;
    std::string shotRel;       // "shots/<id>.jpg" or "" (for native TXD UIImage preview)
    double x = 0.0;
    double y = 0.0;
    bool hasCoords = false;
};
// Called on the worker thread when the player picks a checkpoint (the pause menu is closing natively).
// Returns true when the mission is armed; `toast` explains a refusal (logged).
using OnLaunchCallback = std::function<bool(const LaunchRequest& req, std::string& toast)>;
// Called on the worker thread to (re)build the menu: playable checkpoints only, story order.
using CatalogProvider = std::function<std::vector<deardiary_storage::CatalogMissionItem>()>;
struct CompletionSnapshot {
    bool readable = false;                 // true if current-session completion state was read from the game
    std::set<uint32_t> completedScripts;   // mission script hashes finished in the current session
};
using CompletionProvider = std::function<CompletionSnapshot()>;
using SavesProvider = std::function<std::vector<SaveItem>()>;
using OnSaveGameCallback = std::function<bool(std::string& toast)>;
using OnLoadSaveCallback = std::function<bool(const std::string& saveId, bool isCheckpoint, std::string& toast)>;
using OnToggleStarSaveCallback = std::function<bool(const std::string& saveId, bool isCheckpoint, std::string& toast)>;
using OnDeleteSaveCallback = std::function<bool(const std::string& saveId, bool isCheckpoint, std::string& toast)>;
using OnFocusSaveCallback = std::function<void(const SaveItem& sv)>;
struct PreviewTarget {
    std::string key;
    std::string shotRel;
    std::string title;
    std::string detailText;
    double x = 0.0;
    double y = 0.0;
    bool hasCoords = false;
    bool starred = false;
    bool isCheckpoint = false;
};
using OnFocusPreviewCallback = std::function<void(const PreviewTarget& target)>;
using LogFn = void (*)(const char* utf8Line);
using CounterFn = uint64_t (*)();

struct Config {
    CatalogProvider catalog;
    CompletionProvider completion;
    OnLaunchCallback onLaunch;
    SavesProvider saves;
    OnSaveGameCallback onSaveGame;
    OnLoadSaveCallback onLoadSave;
    OnToggleStarSaveCallback onToggleStarSave;
    OnDeleteSaveCallback onDeleteSave;
    OnFocusSaveCallback onFocusSave;       // called when focused save changes in SS_DD_Load (updates runtime TXD preview)
    OnFocusPreviewCallback onFocusPreview; // called when focused mission/CP changes in Replay Missioni (updates runtime TXD)
    LogFn log = nullptr;                   // nullptr = OutputDebugStringA
    CounterFn presentCount = nullptr;   // D3D12 Present counter (E3 timing: frame gaps around the pause open)
    bool hookUiPost = true;             // UiEventMgr::Post detour (DEAR_DIARY channel + tracing)
    bool hookRbfFactory = true;         // guarded in-memory SCRN_PauseMenu replacement
    bool replaceSaveLoad = true;        // replace vanilla Salva / Carica in Partita with native Dear Diary pages
    bool includeSide = true;            // "Secondarie" pages (A-full); false = story only
    bool slimRows = true;               // "soviet" rows by default (avoids exhausting the ~6482-slot fwui pool)
    bool english = false;               // false = Italian UI, true = English UI
    bool showAllMissions = false;       // false = spoiler-free (completed + recorded CPs only), true = all missions
    bool hostRunOptions = false;        // character / loadout / mode come from setRunOptions, not from pages of ours
    bool probeAllUiPosts = false;       // dev: log EVERY UI post for 60 s after install
    bool measurePauseOpen = false;      // E3: frame gaps / memory for 4 s after each SCRN_PauseMenu read
    std::string pausePlan;              // E3: "vanilla,ours,..." per SCRN_PauseMenu read (empty = always ours)
};

// What the host (dear_diary.cpp) knows about the game UI, passed at every tick.
struct HostState {
    bool inWorld = true;         // LivePos.inWorld: false in pause / loading / Save-Load
    bool pauseMenuOpen = false;  // pause menu on screen (any page)
};

enum class HookState : uint8_t { Off = 0, Active, SignatureMismatch, Failed };
const char* hookStateName(HookState s);

struct Status {
    HookState uiPost = HookState::Off;
    HookState rbfFactory = HookState::Off;
    bool layoutInjected = false;      // our layout was handed to a reader at least once
    uint64_t uiPostCalls = 0;         // events seen by the Post detour
    uint64_t ddEvents = 0;            // DEAR_DIARY events (our rows)
    uint64_t pauseMenuEvents = 0;     // events on PAUSE_MENU
    uint32_t lastPauseMenuValue = 0;  // msg value of the last PAUSE_MENU event (e.g. joaat("back"))
    uint64_t rbfCalls = 0;            // RBF readers created since install
    uint64_t launches = 0;            // checkpoints armed from the menu
    size_t layoutBytes = 0, layoutPages = 0, layoutRows = 0;  // last generated layout
    std::string lastError;
};

bool install(uint64_t gameBase, const Config& cfg);  // idempotent; true if both native hooks are armed
void uninstall();                                    // idempotent; restores every byte
// DLL_PROCESS_DETACH fallback (loader lock held, kerosene_addon_shutdown skipped): restores the hooked bytes and
// detaches the stubs from this module WITHOUT waiting. Idempotent.
void detachNoWait();
void tick(uint64_t nowMs, const HostState& host);    // worker loop: events, launches, menu / layout rebuilds
void markDirty();                                    // request menu/layout rebuild (e.g. vault changed)
void setEnglish(bool english);                       // switch UI language (EN / IT) and trigger rebuild
void setShowAllMissions(bool showAll);               // toggle spoiler filter (any thread) and trigger rebuild
Status status();

// Same path as the Post detour (tests / host-side forwarding). Returns true when the event is ours (swallow).
bool notifyUiPost(uint32_t channel, const uint32_t* msg);
// True while the player is inside the native Save/Load screen (SS_DD_Load).
bool isLoadScreenActive();
// True while the player is inside any Help-style split screen (SS_DD_Load or Replay chapter/mission pages).
bool isSplitScreenActive();
// The run options of Replay Missioni when Config::hostRunOptions leaves them to the mod host's settings. Any thread.
void setRunOptions(uint8_t charChoice, uint8_t loadout, bool storyMode);

// ---- building blocks (portable, unit-tested on Linux: tools/tests/test_native_replay.cpp) ------------------
namespace layout {
struct Row {
    std::string label;          // RawText (UTF-8)
    std::string event;          // HashParameter on DEAR_DIARY ("" = EventChannel 0, no event)
    std::string subscreen;      // SubscreenLink ("" = none, "fwuiExitSubscreen" = back one level)
    bool exitToGame = false;    // FlowOp exit_to_game (closes the pause menu)
    std::string toggleEvent;      // optional second action on rage__fwuiInputMessageToggle (Y)
    std::string toggleSubscreen;  // optional SubscreenLink on the toggle action (e.g. Save Detail subscreen)
    std::string toggleHint = "IB_SELECT";
    bool toggleExitToGame = true;  // FlowOp exit_to_game on the toggle action
    std::string hint = "IB_SELECT";  // prompt of the A action (a game text label)
    std::string focusEvent;        // optional event posted by the game each time the row takes the focus
    std::string kind, date;        // date non-empty: a row of the game's Load Game list (name | kind, date)
};
struct Tab {
    std::string label;        // text in the tab strip
    std::string subtitle;     // line above the list (sort order), next to the LS icon
    std::vector<Row> rows;
};
// Pages are nested sub-screens (E1: fwuiExitSubscreen leaves to the TREE parent, so sibling pages would drop
// Back straight to the pause root). A page's blade is hidden while one of its child pages is open
// (Visible <- NOT child.Visible wrappers, the SUB_Audio / SUB_TrackListContainer pattern), and Partita stays
// "open" underneath, so the root menu stays hidden too (PAN_Menu_Open.Visible <- NOT Partita.Visible).
struct Page {
    std::string name;         // SS_DD_*, unique in the screen
    std::string parent;       // "" = nested in Partita (SS_SaveGame_Index_Open), else the page it is nested in
    std::string header;       // RawText of TXT_Header
    std::vector<Row> rows;
    bool scroll = false; // wrap the rows in a rage__fwuiScrollViewer (more than ~10 rows)
    bool split = false;  // full width: title, left scrollable list, right picture
    std::string tabOf;          // tabbed page that opens at the tab this one shows (the same tabs in the other order)
    std::string flipEvent;      // L3 (uiInputMessageToggleFreeCamera) on the page: HashParameter ...
    std::string flipSubscreen;  // ... and SubscreenLink ("" = no L3)
    std::string subtitle;   // split page without tabs: a line above the list (the question of a confirmation page)
    std::string backEvent;  // HashParameter of the Back hotkey ("" = Model::backEvent)
    std::string previewTxd;  // runtime TXD name for the right-side UIImage (e.g. "dd_diary_txd")
    std::string previewTex;  // runtime texture name for the right-side UIImage (e.g. "dd_preview")
    std::vector<Tab> tabs;   // the game's own LB / RB tab strip (when non-empty, replaces the single rows list)
};
struct Model {
    Row entry;                 // the row added under Carica in Partita
    Row saveEntry;             // optional: replaces PREFAB_List_Item_Save selectable when event is non-empty
    Row loadEntry;             // optional: replaces PREFAB_List_Item_Load selectable when subscreen is non-empty
    std::string backEvent = "dd_back";  // HashParameter of the Back hotkey of our pages (DEAR_DIARY channel)
    std::vector<Page> pages;   // a forest below Partita (see Page::parent)
    bool slimRows = true;      // "soviet" rows: no divider line, no marquee (≈ 40 % fewer bytes / objects)
};
struct Stats {
    size_t bytes = 0, pages = 0, rows = 0, objects = 0;
};
// SCRN_PauseMenu (5e9d2ab23d800c3a.zmt) of build 1794606036: exact size and FNV-1a 64.
constexpr size_t kVanillaPauseBytes = 106766;
constexpr uint64_t kVanillaPauseFnv = 0x24B7D996E5AD1508ull;
bool isVanillaPause(const uint8_t* p, size_t n);

class Builder {
public:
    Builder();
    ~Builder();
    Builder(const Builder&) = delete;
    Builder& operator=(const Builder&) = delete;
    // Parses the vanilla SCRN_PauseMenu and extracts the templates (Partita page, Carica row). Refuses any
    // other bytes (another build, another mod).
    bool init(const uint8_t* vanilla, size_t n, std::string* err = nullptr);
    bool ready() const;
    bool build(const Model& m, std::vector<uint8_t>& out, Stats* st = nullptr, std::string* err = nullptr) const;
private:
    struct Impl;
    Impl* impl_;
};
}  // namespace layout

namespace model {
enum Filter : int { kFilterStory = 0, kFilterSide = 1, kFilterAll = 2, kFilterCount = 3 };
bool matchesFilter(const deardiary_storage::CatalogMissionItem& m, int filter);
// the design notes §3.6 / §5.1: Story -> the exclusive character wins; Replay -> the explicit
// choice wins. Returns kCharAny when nothing is imposed.
uint8_t effectiveChar(uint8_t missionDefault, uint8_t choice, bool storyResume);

constexpr size_t kSavesPerTab = 18;  // rows per list and page of the Vault (each row costs ~10 fwui objects, 10 lists)
constexpr int kSaveTabs = 5;  // All, Favorites, %, Locations, Missions

struct Options {
    uint8_t charChoice = deardiary_storage::kCharAny;
    uint8_t loadout = deardiary_storage::kLoadoutVanilla;
    bool storyMode = false;     // A on a checkpoint row = Riprendi Storia instead of Replay
    uint32_t lastScript = 0;    // last mission launched from the menu ("Ultima missione")
    bool includeSide = true;
    bool slimRows = true;
    bool replaceSaveLoad = false;
    size_t savePageOffset = 0;  // first save index of the current multi-page window (2c pagination)
    bool hostRunOptions = false;  // character / loadout / mode are set in the mod host's own settings: no pages for them
    bool english = false;       // false = Italian UI, true = English UI
    bool showAllMissions = false;         // false = only finished missions + recorded CPs (no spoilers)
    bool completionReadable = true;       // false = live mission completion state could not be read
    std::set<uint32_t> completedScripts;  // finished in current session (merged with CatalogMissionItem::vaultCompleted)
};
struct Action {
    enum Kind : uint8_t {
        kNone = 0,
        kOpen,
        kNav,
        kBack,
        kLaunch,
        kSetChar,
        kSetLoadout,
        kSetMode,
        kOpenLoad,
        kSaveNow,
        kFocusSave,       // the row of saves[cp] took the focus
        kFocusPreview,    // row `cp` of the Replay page `saveId` took the focus
        kPickSave,        // A or Y on the row of saves[cp]: the next k*Picked is about it
        kLoadPicked,      // the picked save, or its checkpoint (Savegame+)
        kLoadPickedBase,  // the base save of the picked Savegame+
        kStarPicked,
        kDeletePicked,
        kSavePageNext,
        kSavePagePrev,
        kFlipSort,
        kSelectSaveTab,
        kSubBack,         // Back or Cancel inside the Load Game pages
    } kind = kNone;
    bool forceStory = false;   // Toggle on a checkpoint row
    int mission = -1;          // index in Menu::missions
    int cp = -1;               // index in missions[mission].checkpoints (kFocusSave / kPickSave: in Menu::saves)
    uint8_t value = 0;         // option value
    std::string saveId;        // page name (kNav, kFocusPreview)
    std::string name;          // HashParameter (logs)
};
struct Menu {
    layout::Model layout;
    std::vector<deardiary_storage::CatalogMissionItem> missions;  // filtered: script + >= 1 playable CP
    std::map<uint32_t, Action> actions;                           // joaat(HashParameter) -> action
    std::vector<SaveItem> saves;                                  // snapshot of saves for live preview lookup
    std::map<std::string, std::vector<PreviewTarget>> pagePreviews; // Replay page name -> [row] preview target (mission or CP)
    size_t finishedNativeCount = 0;   // eligible missions finished via current-session native state
    size_t finishedVaultCount = 0;    // eligible missions finished via Vault saves
    size_t finishedTotalCount = 0;    // eligible missions finished (union of native + vault)
    size_t recordedOnlyCount = 0;     // unfinished eligible missions kept visible via recorded checkpoints
    std::string error;                                            // non-empty: hash collision, layout refused
};
// Filters a comma-separated "activatable missions" list so unfinished mission titles never leak in save details.
std::string filterActiveMissions(const std::string& activeMissions, const std::set<std::string>& allowedLowerTitles);
// Builds pages + action table. false on a joaat collision (the layout must then not be used).
bool buildMenu(std::vector<deardiary_storage::CatalogMissionItem> catalog, const Options& opt, Menu& out);
bool buildMenu(std::vector<deardiary_storage::CatalogMissionItem> catalog, const std::vector<SaveItem>& saves,
               const Options& opt, Menu& out);
std::string checkpointLabel(const deardiary_storage::CatalogCheckpointItem& cp, bool english = false);
const char* charName(uint8_t c);
const char* loadoutName(uint8_t l, bool english = false);
// Fills a LaunchRequest for action `a` (kLaunch) with the current options. false if the action is not a launch.
bool launchRequest(const Menu& menu, const Action& a, const Options& opt, LaunchRequest& out);
}  // namespace model

namespace detail {
// x64 stub for the Post detour placed at Post+12 (see the file header). `page` is written with the stub at
// +0, a `xor eax,eax; ret` safe filter at +0x80 and two 8-byte slots (filter, resume address) at +0x90 / +0x98.
// filter: int (uintptr_t mgr, uint32_t channel, const uint32_t* msg), non-zero = swallow the event.
constexpr size_t kPostStubSafeFilterOff = 0x80;
constexpr size_t kPostStubFilterSlotOff = 0x90;
constexpr size_t kPostStubResumeSlotOff = 0x98;
constexpr size_t kPostStubSize = 0xA0;
void buildPostStub(uint8_t* page, uint64_t pageAddr, uint64_t filterAddr, uint64_t resumeAddr);
// Expected bytes of the hooked sites (build 1794606036)
extern const uint8_t kPostPrologue[19];       // push r15 .. push rbx ; sub rsp,178h
extern const uint8_t kRbfFactoryPrologue[7];  // push rsi ; push rdi ; push rbx ; sub rsp,20h
}  // namespace detail

}  // namespace deardiary_replay_ui
