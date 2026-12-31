// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 githmagl - Dear Diary, https://github.com/githmagl/dear-diary (additional terms: NOTICE.md)
// Dear Diary v3.0 - standalone in-process storage (C++17, Win32 + portable POSIX shim for tests).
//
// Replaces the Linux daemon tools/larp-save-diary.py inside DearDiary.asi: save Vault, 14-slot vanilla
// pagination (SARC0000..SARC0013, SARC0014 kept empty for "New Save", live SARC0015 never touched),
// bilingual IT/EN semantic search, stars, custom labels, missions catalog, activatable missions per
// save, mission checkpoints (record/arm/cycle/disarm/consume/star/delete) and manual snapshots.
//
// File formats are 100% compatible with the daemon (diary_meta.json, index.txt, checkpoints.txt,
// active_page.txt, armed_checkpoint.txt, state.json, vault/<id>/{0,1,manifest}), so the two can be
// swapped back and forth. diary_cmd.req / notify.txt are NOT used: every command returns its toast.
//
// Data-safety invariants:
//   P0-1  a SARC0000..SARC0014 container is removed only after its newest v<N> is verifiably in the
//         vault (if not, it is vaulted first; if that fails the slot is left untouched).
//   P0-2  vault copies go to vault/<id>.partial/, are flushed (FlushFileBuffers / fsync), size-checked
//         against the source and only then renamed to vault/<id>/; state[] advances only on success.
//         New versions must have 0, 1 and manifest with stable sizes over 2 consecutive polls.
//   P1-3  a corrupt diary_meta.json is renamed .corrupt-<ts>, the .bak is tried, stars/labels/kinds are
//         recovered from index.txt and pruning is DISABLED for the session.
//   P1-2  a slot code that is not mounted never falls back to an unrelated save.
//   P2-12 labelled saves are never pruned; meta keys are only dropped for ids gone from index AND vault.
//   P2-13 SET_AUTOSAVE_KEEP takes effect at the next autosave; pruned saves go to save_diary/trash/
//         (kept 72 h) instead of being deleted.
//   P2-14 launch_mode / replay_id are carried by the checkpoint record; consume checks the armed id.
//   P2-18 text files are split on '\n' only; every field is sanitized (|, CR, LF, U+0085/2028/2029...).
//   P2-28 header slot names must match ^SARC\d{4}$ and entry ids are path-validated.
//
// Threading: every mutating call is serialized by an internal exclusive lock (meant to be called from
// the DLL worker thread). getSnapshot() only takes a shared lock on the last published snapshot, so the
// UI never waits on disk I/O. Nothing here may be called from DllMain (no loader-lock work, P0-3).
#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace deardiary_storage {

constexpr int kPageSize = 14;              // SARC0000..SARC0013 (+ empty SARC0014 + live SARC0015)
constexpr int kLabelMaxLen = 60;           // code points
constexpr int kActiveMissionsMax = 4;      // names in index.txt column 21
constexpr int kCheckpointKeepAuto = 40;    // unpinned (not starred, not manual) checkpoints kept
constexpr int kQuickSaveTagWindowMs = 15000;
constexpr int kTrashRetentionHours = 72;   // pruned autosaves stay recoverable this long
constexpr int kSafetyBackupMaxKeep = 10;   // pre-resume safety backups kept (rotation never deletes the last good copy)

enum class SavesRootStatus : uint8_t {
    Missing = 0,
    Ambiguous = 1,
    Blocked = 2,
    Certain = 3,
};

struct SafetyBackupInfo {
    std::string id;
    int64_t createdTs = 0;
    std::string timestamp;      // "YYYY-MM-DD HH:MM:SS"
    std::string reason;         // "savegame_plus" | "replay" | "story_resume" | "manual"
    std::string label;
    int containerCount = 0;
    int fileCount = 0;
    uint64_t totalBytes = 0;
    bool verified = false;
};

struct Vec3 {
    float x = 0.f, y = 0.f, z = 0.f;
};

// Live player state as known by the DLL (what the daemon read from live_pos.txt).
struct LivePos {
    bool valid = false;
    Vec3 pos;
    float heading = 0.f;
    bool inVehicle = false;
    std::string clock;     // in-game "HH:MM"
    bool inWorld = true;   // false in pause menu / loading / cutscene fade
};

enum class ShotKind { ManualSave, QuickSave, Autosave, Checkpoint, Snapshot };

// Screenshot hook: must write shots/<entryId>.jpg (+ _hd.jpg) and return "shots/<entryId>.jpg", or ""
// on failure. Called on the caller's thread, after the save is already safe in the vault.
using CaptureCallback = std::function<std::string(const std::string& entryId, ShotKind kind, const LivePos& pos)>;

using LogSink = void (*)(const char* utf8Line);
void setLogSink(LogSink sink);  // default: OutputDebugStringA (Windows) / stderr

struct SaveEntry {
    std::string id;          // YYYYMMDD_HHMMSS_<slot>_v<N> | YYYYMMDD_HHMMSS_SNAP
    std::string timestamp;   // "YYYY-MM-DD HH:MM"
    std::string slot;        // SARC00xx | SNAP
    std::string ver;         // v<N> | "-"
    std::string mission;
    std::string pct;         // "12.34%" or ""
    Vec3 pos;
    float heading = 0.f;
    bool hasPos = false;
    std::string region, district, place, distStr;
    bool inVehicle = false;
    std::string clockStr;
    std::string shotRel;     // "shots/<id>.jpg" or ""
    bool starred = false;
    std::string kind;        // manual | quicksave | autosave | snapshot
    std::string customLabel;
    std::vector<std::string> activeMissions;  // display names (IT, else EN), all of them
    std::string activeMissionsText;           // first kActiveMissionsMax, ", "-joined (index col 21)
    bool inVault = false;                     // vault/<id>/{0,1} verified
};

struct CheckpointRec {
    std::string id;          // YYYYMMDD_HHMMSS_CP_<mission>_<cp>
    std::string timestamp;
    uint32_t missionScript = 0;
    uint32_t checkpointHash = 0;
    int ord = 1;
    std::string scene;
    std::string baseSaveId;
    std::string baseSlotNow; // SARC00xx where the base save is mounted now, or "VAULT"
    std::string missionName, missionEn, category;
    std::string pct;
    Vec3 pos;
    float heading = 0.f;
    bool hasPos = false;
    Vec3 triggerPos;
    float triggerHeading = 0.f;
    bool hasTrigger = false;
    std::string region, place, district, distStr;
    bool inVehicle = false;
    std::string clockStr;
    std::string shotRel;
    bool starred = false;
    bool manualQs = false;
    std::string cpName;
    int cpTotal = 0;
    std::string launchMode;  // "" (= warp) | warp | direct | replay
    uint32_t replayId = 0;
};

struct ArmedRec {
    bool active = false;
    std::string id;
    uint32_t missionScript = 0;
    uint32_t checkpointHash = 0;
    int ord = 1;
    std::string baseSaveId;
    std::string mountedSlot;
    Vec3 triggerPos;
    float triggerHeading = 0.f;
    bool hasTrigger = false;
    std::string missionName;
    std::string scene;
    bool autoWarp = true;
    std::string launchMode = "warp";  // warp | direct | replay
    uint32_t replayId = 0;
    // v3.1 "Replay Missioni". armed_checkpoint.txt fields 17..20;
    // a 16-field line (older writers, the Python daemon) reads back as Replay / Auto / any / Vanilla.
    bool storyResume = false;        // field 17: "replay" | "story"  (0xECF98670 = false: no reload)
    uint8_t charChoice = 0;          // field 18: "auto" | "lucia" | "jason"      (kCharAny / kCharLucia / kCharJason)
    uint8_t missionDefaultChar = 0;  // field 19: "any" | "lucia" | "jason"       (catalog / verified intro switch)
    uint8_t loadoutPreset = 0;       // field 20: "vanilla" | "pistol" | "assault" | "arsenal" | "stealth"
};

// ---- "Replay Missioni" catalogue view (getCatalogMissions / armCatalogMission) -----------------------------
constexpr uint8_t kCharAny = 0, kCharLucia = 1, kCharJason = 2;
constexpr uint8_t kLoadoutVanilla = 0, kLoadoutPistol = 1, kLoadoutAssault = 2, kLoadoutArsenal = 3,
                  kLoadoutStealth = 4, kLoadoutCount = 5;
constexpr uint32_t kPlayerJasonHash = 0x072B3FF4u;  // joaat("player_jason")
constexpr uint32_t kPlayerLuciaHash = 0xD058819Fu;  // joaat("player_lucia")

struct CatalogCheckpointItem {
    int ord = 1;
    uint32_t hash = 0;
    std::string name;      // catalog checkpoint name ("introcs", "gotolab", ...) or ""
    std::string scene;
    std::string noteIt;    // Italian walkthrough note from checkpoint_notes.json (merged in missions_catalog.json)
    std::string guideStep; // walkthrough step from missions_guides.json
    bool recorded = false; // a Dear Diary checkpoint record exists for (mission, hash)
    std::string shotRel;   // newest recorded screenshot ("shots/<id>.jpg") or guide screenshot ("guide_shots/...")
};

struct CatalogMissionItem {
    uint32_t scriptHash = 0;
    uint32_t replayId = 0;      // id for the hub's Replay receiver (0 = none: launched "direct")
    std::string scriptName;
    std::string titleIt, titleEn;
    std::string category;       // story | side | task | activity | random | unknown
    std::string cardId;         // missions_card id ("mtl_cont") or "" when the mission is not in the card
    int chapter = 0;            // 1..5 (native "Riassunto della storia" chapter), 0 = not in the card
    int order = 0;              // position inside the chapter (card) / 1-based position in the whole list
    uint8_t defaultChar = kCharAny;  // kCharAny / kCharLucia / kCharJason
    bool charVariable = false;  // the intro switches both ways (no fixed character)
    bool hasTrigger = false;
    Vec3 triggerPos;
    float triggerHeading = 0.f;
    std::string bestShotRel;    // newest real screenshot or guide screenshot ("guide_shots/<HASH>.jpg")
    std::string guideGiver;     // mission giver from missions_guides.json
    std::string guideLocation;  // mission location from missions_guides.json
    std::string guideUnlock;    // unlock prerequisite from missions_guides.json
    int recordedCheckpoints = 0;
    std::vector<uint32_t> completionIds;  // content hashes to query with native 0x1F246A04BDDA99AE(h, 7)
    bool vaultCompleted = false;          // known finished from a save currently in the Vault
    bool replayable = true;               // false: the game has no working Replay id for it, never offered in Replay
    std::vector<CatalogCheckpointItem> checkpoints;  // ordered by ord; playable checkpoints only (no outro/pass/...)
};

struct PageState {
    int page = 1;
    int totalPages = 1;
    int totalMatching = 0;
    std::string filterQuery;
    bool onlyStarred = false;
    int autosaveKeep = 5;
    bool includeAutosavesInPages = true;
    std::map<std::string, std::string> mountedSlotToId;  // SARC0000..SARC0013 -> entry id
    std::string liveAutosaveId;                           // entry currently in live SARC0015
    bool savesRootFound = false;
    SavesRootStatus savesRootStatus = SavesRootStatus::Missing;
    std::string savesRootHow;
    std::vector<std::string> ambiguousCandidates;
    bool pruningDisabled = false;                          // P1-3 safe mode
    std::string savesRootUtf8;
    bool mountPending = false;  // new saves since the last mount: slots on disk lag behind (lazy mount)
    bool crashRecoveryPending = false;
    std::string crashRecoveryBackupId;
    std::string crashRecoveryReason;
    std::string crashRecoveryLabel;
    int safetyBackupCount = 0;
    std::string latestSafetyBackupId;
    std::string latestSafetyBackupLabel;
    std::string latestSafetyBackupTime;
};

struct MapBounds {
    bool valid = false;
    double minX = 0, maxX = 0, minY = 0, maxY = 0;  // world coords of leonida_map.jpg (640x480)
};

struct CheckpointInput {
    uint32_t missionScript = 0;
    uint32_t checkpointHash = 0;
    int ord = 1;
    std::string scene;
    bool manualQs = false;
    bool hasTrigger = false;
    Vec3 trigger;
    float triggerHeading = 0.f;
    std::string baseSaveIdHint;  // save actually loaded (P2-29); "" = newest vault save
    std::string launchMode;      // optional, carried into the record (P2-14)
    uint32_t replayId = 0;
};

class Storage {
public:
    Storage();
    ~Storage();
    Storage(const Storage&) = delete;
    Storage& operator=(const Storage&) = delete;

    // diaryDir = ...\mods\Kerosene\save_diary ; locationsPath = ...\mods\Kerosene\locations.txt.
    // Discovers SAVES_ROOT (LARP_DATA_DIR, then config.ini saves_root=, XDG/HOME/WINEHOMEDIR (Proton),
    // LOCALAPPDATA, USERPROFILE). Returns false only if diaryDir is unusable; a missing SAVES_ROOT means safe
    // mode (browsing works, nothing on the save side is ever touched). Generates leonida_map.jpg/.meta from
    // locations.txt when missing or older than it (Windows, GDI+).
    bool init(const std::filesystem::path& diaryDir, const std::filesystem::path& locationsPath);
    void shutdown();  // flushes dirty files; no threads to join

    // Worker tick (~250-500 ms): vault new stable versions FIRST, hot-reload the catalog/save tree. Returns a
    // toast ("" if nothing happened).
    // LAZY MOUNT: new saves never restack the 14 vanilla slots while playing; they only mark the page stale
    // (PageState::mountPending). The slots are remounted once, on the livePos.inWorld true -> false edge
    // (pause menu / Save-Load screen / loading screen), or by ensurePageMounted(). Explicit page / filter /
    // arm commands still mount immediately. Shifts reuse the already mounted copies (rename + new
    // manifest), so a page sliding by one save costs one copy, not fourteen.
    std::string pollNewSaves(const LivePos& livePos, const CaptureCallback& capture);
    // Mount point for the DLL (e.g. when the pause menu / Save-Load screen opens, before the game enumerates
    // the save list). No-op when nothing changed since the last mount. Returns "" (no toast).
    std::string ensurePageMounted();

    void getSnapshot(std::vector<SaveEntry>& entries, std::vector<CheckpointRec>& checkpoints, ArmedRec& armed,
                     PageState& pageState, MapBounds& mapBounds) const;
    uint64_t revision() const;  // bumps at every published change (cheap UI change detection)

    std::string nextPage();
    std::string prevPage();
    std::string setPage(int page);
    std::string setFilter(const std::string& query);
    std::string setStarredOnly(bool on);
    std::string setAutosaveKeep(int n);  // 1/2/5/10, applied at the next autosave (P2-13)

    std::string toggleStar(const std::string& entryIdOrSlot);
    std::string setLabel(const std::string& entryIdOrSlot, const std::string& label);  // "" removes
    std::string tagQuickSave();  // the next SARC0015 commit within 15 s is a QuickSave
    // Mounts a specific vault entry into a vanilla slot (reuses SARC0015 / an already-mounted SARC0000..0013,
    // or mounts into SARC0000) so the game's StartLoadSlot(slot) can load it directly without opening saveload_scene.
    // Returns 0..15 on success, or -1 on error (with `outErr` set).
    int mountSaveForDirectLoad(const std::string& entryId, std::string& outErr);
    // Moves a vault entry to save_diary/trash/ (72 h retention). Refuses if used as base_save of a checkpoint.
    std::string deleteEntry(const std::string& entryId, bool* outOk = nullptr);

    std::string recordCheckpoint(const CheckpointInput& in, const LivePos& livePos, const CaptureCallback& capture);
    std::string armCheckpoint(const std::string& cpIdOrLatest, const std::string& launchModeOverride = "",
                              bool createSafetyBackup = true);
    std::string cycleSlotCheckpoint(const std::string& slotCode);
    std::string disarmCheckpoint();
    std::string consumeCheckpoint(const std::string& cpId);
    std::string toggleStarCheckpoint(const std::string& cpId);
    std::string deleteCheckpoint(const std::string& cpId);

    std::string recordManualSnapshot(const LivePos& livePos, const CaptureCallback& capture);

    // "Replay Missioni": every mission of missions_catalog.json, sorted: the 92 missions of the native
    // "Riassunto della storia" card first (chapter 1..5, native order), then the other story missions, side,
    // task, activity, unknown and random ones (by title). Checkpoints come from the catalog, marked with the
    // ones Dear Diary has recorded. Takes the op lock: call it from the worker thread (it touches disk only
    // to check that screenshots still exist).
    std::vector<CatalogMissionItem> getCatalogMissions() const;
    // Arms ANY catalog mission / checkpoint, even one never played (no base save, nothing mounted):
    // launch_mode = replay when the mission has a replay_id, else direct (current session). cpHash == 0 picks
    // the checkpoint with `ord` (or the first one). storyResume / charChoice / loadoutPreset go to fields
    // 17..20 for the launcher. Returns the toast.
    std::string armCatalogMission(uint32_t missionScript, uint32_t cpHash, int ord, bool storyResume,
                                  uint8_t charChoice, uint8_t loadoutPreset);

    std::filesystem::path savesRoot() const;
    bool savesRootFound() const;
    SavesRootStatus savesRootStatus() const;
    bool rediscoverSavesRoot();

    // Complete, flushed, verified, atomically committed pre-resume safety backup (live SARC containers + Player/Settings).
    bool createSafetyBackup(const std::string& reason, const std::string& label, std::string& outBackupId,
                            std::string& outErr, int maxKeep = kSafetyBackupMaxKeep);
    std::vector<SafetyBackupInfo> listSafetyBackups(bool verifyIntegrity = false) const;
    // Restores a verified safety backup (empty id = newest verified backup) into savesRoot as new v<N+1> versions.
    // Never called automatically; aborts before touching live files if verification fails.
    bool restoreSafetyBackup(const std::string& backupId, std::string& outErr, std::string* outRestoredId = nullptr);
    void dismissCrashRecovery();

private:
    struct Impl;
    std::unique_ptr<Impl> d_;
};

// ---------------------------------------------------------------- building blocks (unit-tested)
namespace json {
enum class Type { Null, Bool, Number, String, Array, Object };
struct Value {
    Type type = Type::Null;
    bool b = false;
    double num = 0.0;
    std::string str;
    std::vector<Value> arr;
    std::vector<std::string> keys;  // object, insertion order preserved
    std::vector<Value> vals;

    static Value makeNull() { return Value(); }
    static Value makeBool(bool v) { Value x; x.type = Type::Bool; x.b = v; return x; }
    static Value makeNumber(double v) { Value x; x.type = Type::Number; x.num = v; return x; }
    static Value makeString(std::string v) { Value x; x.type = Type::String; x.str = std::move(v); return x; }
    static Value makeArray() { Value x; x.type = Type::Array; return x; }
    static Value makeObject() { Value x; x.type = Type::Object; return x; }

    bool isObject() const { return type == Type::Object; }
    bool isArray() const { return type == Type::Array; }
    bool isString() const { return type == Type::String; }
    bool isNumber() const { return type == Type::Number; }
    bool isBool() const { return type == Type::Bool; }
    bool isNull() const { return type == Type::Null; }

    const Value* get(const std::string& key) const;
    Value* get(const std::string& key);
    void set(const std::string& key, Value v);  // replace in place or append
    bool erase(const std::string& key);
    std::string asString(const std::string& def = "") const;  // string; number -> shortest text
    double asNumber(double def = 0.0) const;                  // number; numeric string
    bool asBool(bool def = false) const;                      // bool; number != 0; "1"/"true"
};
bool parse(const std::string& text, Value& out, std::string* err = nullptr);
std::string dump(const Value& v, int indent = 2);  // Python json.dumps(indent=2, ensure_ascii=False) style
}  // namespace json

namespace detail {
uint64_t fnv1a64(const std::string& s);
std::string containerDirName(const std::string& slotName);  // SARC0003~<fnv1a64 hex16>
std::string buildLarpManifest(const std::string& slotName);  // u32-LE length-prefixed strings
bool isValidSlotName(const std::string& s);                  // ^SARC\d{4}$
bool isSafeId(const std::string& id);                        // [A-Za-z0-9_.-], no "..", not empty

struct AsavHeader {
    bool valid = false;
    uint32_t unixTs = 0;
    std::string mission;  // UTF-8, '|' replaced
    std::string slot;
    std::string pct;      // "12.34%" or ""
};
AsavHeader parseAsavHeader(const std::string& first0x180Bytes);

std::string lowerUtf8(const std::string& s);
std::string cleanLabel(const std::string& raw);   // single line, no '|', collapsed spaces, <= 60 cps
std::string sanitizeField(const std::string& s);  // index/checkpoint field: no | CR LF NEL LS PS
std::vector<std::string> splitLines(const std::string& text);  // '\n' only, trailing '\r' stripped
std::string normHex(const std::string& v);
std::string timeOfDayTags(const std::string& clock);
bool matchesQuery(const std::string& corpusLower, const std::string& pctField, const std::string& query);

// missions_card (data.rpf uiProgressDataset, the design notes appendix): native chapter / order of
// a mission script, false when the script is not in the card.
bool cardPosition(uint32_t missionScript, int& chapter, int& order, const char** cardId = nullptr);
// Unplayable checkpoints ("i cp non giocabili non devono essere nemmeno presenti"): exact stage names of the
// end / mission-passed / teardown / mission-failed stages (outro, outrocs, postmission, pass, fail, ...; list
// in sync with UNPLAYABLE_STAGES in tools/extract-missions-catalog.py). Launched there the game has no player
// spawn (557D0EB1 CP #13 outrocs: under the map + "Riavvia checkpoint" loading loop). Such checkpoints are
// never listed (getCatalogMissions, checkpoint list), recorded, or armed. Returns the reason or nullptr.
const char* unplayableStageReason(const std::string& stageName);
// Character imposed by the mission's intro:
// kCharLucia / kCharJason / kCharAny; *variable = true for intros that switch both ways.
uint8_t knownMissionChar(uint32_t missionScript, bool* variable = nullptr);
// armed_checkpoint.txt tokens for fields 17..20 (unknown tokens -> defaults)
const char* charToken(uint8_t c, bool autoWord);  // autoWord: "auto" (choice) vs "any" (mission default)
uint8_t parseCharToken(const std::string& s);
const char* loadoutToken(uint8_t l);
uint8_t parseLoadoutToken(const std::string& s);

// Optional test hooks (nullptr in production) for deterministic safety-backup fault injection.
struct SafetyBackupTestHooks {
    std::function<void(const std::string& cname, int attempt)> onAfterContainerCopy;
    std::function<bool(const std::filesystem::path& dstPath)> onBeforeWriteFile;
};
void setSafetyBackupTestHooks(const SafetyBackupTestHooks* hooks);
}  // namespace detail

}  // namespace deardiary_storage
