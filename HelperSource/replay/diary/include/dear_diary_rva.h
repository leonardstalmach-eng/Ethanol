// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 githmagl - Dear Diary, https://github.com/githmagl/dear-diary (additional terms: NOTICE.md)
// Dear Diary — RVA & layout constants for GTA VI build 1794606036 (Xbox Series 1.0.2.1 / RAGE 9).
//
// Single source of truth for every hard-coded address used by the addon:
//   - saveload_scene UI hooks (title formatter, set-mode, focus, clear)
//   - GC RootMgr scan call sites (used to capture the GcRootMgr* in rcx)
//   - mission / checkpoint telemetry globals
//   - script thread table and scrThread field offsets
//   - RAGE 9 GC heap bounds
//   - script launch-by-hash slot and GC byte-array wrapper helpers (pin / unpin / copy)
//
// All values are RVAs relative to the mapped game image base (getGameBase()). The "VA" in the
// comments assumes the PE preferred image base kPreferredImageBase (0x140000000) for quick lookup
// in a disassembler. When the game is updated, verify and bump every value here together with
// kGameBuild1021 — no other file should contain raw RVAs.
#pragma once

#include <cstdint>

namespace deardiary_rva {

// ---- Build identity -------------------------------------------------------------------------
constexpr uint32_t kGameBuild1021 = 1794606036u;          // PE TimeDateStamp of the supported build
constexpr uint32_t kImageSize = 0x0B06D000u;              // SizeOfImage of the supported build
constexpr uint64_t kPreferredImageBase = 0x140000000ull;  // PE ImageBase (for VA <-> RVA in comments)

// ---- saveload_scene UI (title formatter + controller hooks) ---------------------------------
// populateSlot (0x023980E0) -> formatSlotTitle(int slotNum)
constexpr uint64_t kTitleCallSiteRva = 0x023980F8;   // call rel32 -> kFormatTitleRva
constexpr uint64_t kFormatTitleRva = 0x02896DA0;     // const char* (int slotNum)
constexpr uint64_t kSetModeCallRva = 0x023976EB;     // call rel32 -> kSetModeRva (ctrl, mode: 0=Save 1=Load)
constexpr uint64_t kSetModeRva = 0x02397840;
constexpr uint64_t kFocusCallRva = 0x023977B8;       // call rel32 -> kFocusRva (ctrl, focusedIdx)
constexpr uint64_t kFocusRva = 0x02397C10;
constexpr uint64_t kCloseClearCallRva = 0x02351A57;  // call rel32 -> kClearRva (ctrl) on saveload_scene exit
constexpr uint64_t kMsgClearCallRva = 0x02397766;    // call rel32 -> kClearRva (ctrl) on clear message
constexpr uint64_t kClearRva = 0x02397330;

// ---- GC RootMgr scan call sites (rcx = GcRootMgr*) ------------------------------------------
constexpr uint64_t kGcScan1CallRva = 0x0127E337;     // call rel32 -> kGcScan1TargetRva
constexpr uint64_t kGcScan1TargetRva = 0x05084AC0;
constexpr uint64_t kGcScan2CallRva = 0x03E1B7AA;     // call rel32 -> kGcScan2TargetRva
constexpr uint64_t kGcScan2TargetRva = 0x001C2840;

// GcRootMgr layout: StaticRootRange table (count / ptr), records of stride 0x28 {begin, end, flags}
constexpr uint64_t kGcRootMgrStaticCountOff = 0x39C8;  // uint32_t
constexpr uint64_t kGcRootMgrStaticPtrOff = 0x39D0;    // StaticRootRange*
constexpr uint64_t kGcStaticRangeStride = 0x28;

// ---- Mission / checkpoint telemetry ---------------------------------------------------------
constexpr uint64_t kMissionFlagRva = 0x098F84A8;       // uint8_t  g_missionFlag   (VA 0x1498F84A8)
constexpr uint64_t kCheckpointGlobalRva = 0x076D02AC;  // uint32_t live checkpoint hash (VA 0x1476D02AC)
constexpr uint64_t kActiveCpSlotARva = 0x07450D60;     // {u32 cpHash, u32 ?, u32 tick, char scene[...] @ +0x0C}
constexpr uint64_t kActiveCpSlotATickOff = 0x08;       // uint32_t tick/sequence of slot A
constexpr uint64_t kActiveCpSlotASceneOff = 0x0C;      // ASCII scene id ("scripted@story@...")
constexpr uint64_t kActiveCpSlotASceneMax = 0x74;

// ---- Script threads (RAGE 9 scrThread) ------------------------------------------------------
constexpr uint64_t kThreadTableRva = 0x09DF7858;       // scrThread** (VA 0x149DF7858)
constexpr uint64_t kThreadCountRva = 0x09DF7860;       // uint16_t thread count (= kThreadTableRva + 8)
constexpr uint64_t kThreadScriptHashOff = 0x2B8;       // uint32_t scriptHash
constexpr uint64_t kThreadStateOff = 0x344;            // uint8_t  state (4..7 = dead / killed)
constexpr uint64_t kThreadIdOff = 0x348;               // uint32_t threadId
constexpr uint32_t kMaxScriptThreads = 512;

// ---- RAGE 9 GC heap -------------------------------------------------------------------------
// heap = [*kGcHeapBaseRva, *kGcHeapBaseRva + (*kGcHeapPagesRva << 16) + *kGcHeapExtraRva)
constexpr uint64_t kGcHeapBaseRva = 0x0ABCE178;        // uint64_t heapBase
constexpr uint64_t kGcHeapPagesRva = 0x0ABCE180;       // uint64_t page count (64 KB pages)
constexpr uint64_t kGcHeapExtraRva = 0x0ABCE198;       // uint64_t extra bytes
constexpr uint64_t kGcTenuredRva = 0x0ABCE1E8;         // uint64_t tenured base (16 MB)
constexpr uint64_t kGcTenuredSize = 0x1000000ull;
constexpr uint64_t kGcHeapMaxSize = 0x10000000ull;     // sanity cap (256 MB)

// ---- Script launch & GC byte-array wrapper management ---------------------------------------
constexpr uint64_t kLaunchByHashPtrRva = 0x06C32278;   // writable .data fn ptr -> kExpectedLaunchFnRva
constexpr uint64_t kExpectedLaunchFnRva = 0x029DE990;  // uint32_t (*)(uint32_t scriptHash, LaunchArgs*)
constexpr uint64_t kPreInitLaunchStubRva = 0x00004810; // value held by the slot before CTheScripts::Init
constexpr uint64_t kPinRva = 0x05171EC0;               // int32_t pin(GcObject*)
constexpr uint64_t kUnpinRva = 0x05171EF0;             // void unpin(int32_t)
constexpr uint64_t kCopyRva = 0x014A2400;              // void copy(dst, const uint8_t*, size_t)
constexpr uint64_t kWrapperTypeRva = 0x07EFFE70;       // TypeDesc of the byte-array wrapper
constexpr uint64_t kWrapperVtableRva = 0x063AE580;
constexpr uint64_t kArrayTypeRva = 0x0ABC4750;         // TypeDesc of the managed array
constexpr uint64_t kByteTypeRva = 0x0ABC40F0;          // element TypeDesc (uint8)
constexpr uint64_t kTemporaryRootsRva = 0x0ABC3B80;    // per-thread temporary root tables (stride 0x30)
constexpr uint64_t kTemporaryRootsEndRva = 0x0ABC3CB0;
constexpr uint64_t kTemporaryRootsStride = 0x30;
constexpr uint64_t kTemporaryRootsCapacityOff = 0x04;  // int32_t slot capacity of a temporary-root table
constexpr uint64_t kTemporaryRootsSlotsOff = 0x08;     // GcObject** slots (slot i = pinned object of index i)
constexpr uint64_t kLarpTlsSlotOffset = 0x28;          // gs:[0x58] (TLS array) + 0x28 -> game TLS block
constexpr uint64_t kLarpTlsScriptContextOff = 0x1478;  // current script context (object with a vtable) in game TLS
constexpr uint64_t kLarpTlsRootIndexOff = 0x1458;      // int32_t temporary-root table index in game TLS

// ---- Script program streaming (direct mission launch) -----------------------------------------
// Script store: name-hash -> resource index map + loaded bitmap. A program is streamed in by assigning
// a strong reference (category + index) with kStreamAssignRva while the game TLS streaming flag is set.
constexpr uint64_t kStreamAssignRva = 0x04FEFC40;      // void assign(uint32_t* ref, uint32_t resource, uint16_t flags)
constexpr uint64_t kScriptStoreRva = 0x09DD7BC8;
constexpr uint64_t kScriptStoreCategoryOff = 0x08;     // uint32_t resource category base
constexpr uint64_t kScriptStoreSlotsOff = 0x38;        // GcObject** loaded programs (stride below)
constexpr uint64_t kScriptStoreStrideOff = 0x40;       // uint32_t stride
constexpr uint64_t kScriptStoreBitmapOff = 0x60;       // uint8_t* loaded bitmap
constexpr uint64_t kScriptStoreMapRowsOff = 0x80;      // {u32 hash, u32 index, u32 next}[]
constexpr uint64_t kScriptStoreMapBucketsOff = 0x90;   // u32[] bucket heads
constexpr uint64_t kScriptStoreMapCountOff = 0x98;     // u32 bucket count
constexpr uint64_t kScriptProgramHashOff = 0x10;       // uint32_t name hash of a loaded program
constexpr uint64_t kLarpTlsStreamingFlagOff = 0x870;   // uint8_t "inside streaming request" flag in game TLS
constexpr uint32_t kEmptyResourceRef = 0x0FFFFFFFu;
constexpr uint32_t kScriptIndexMask = 0x003FFFFFu;

// ---- Hub kill veto (direct mission start, the design notes §5.1) ------------
// SCRIPT::TERMINATE_THREAD (0xBF15E5AD7812AD51) native handler: takes the script lock, then
// `call rel32` -> kTerminateThreadImplRva(uint32_t tid) at kTerminateThreadCallRva, then unlocks.
// Only the call inside the native handler is redirected, so engine-internal kills are untouched.
constexpr uint64_t kTerminateThreadHandlerRva = 0x04468B10;
constexpr uint64_t kTerminateThreadHandlerLen = 0x48;    // handler bytes verified before patching
constexpr uint64_t kTerminateThreadCallRva = 0x04468B33; // call rel32 -> kTerminateThreadImplRva (ecx = tid)
constexpr uint64_t kTerminateThreadImplRva = 0x0446D5C0;
// SCRIPT::_REQUEST_THREAD_EXIT (0xA8529B93821B9BCE): the launcher's graceful stop (08D17348::func_4b6cd1 /
// func_4b700c). The target sees IS_THREAD_EXIT_REQUESTED and ends itself. Same handler layout as above.
constexpr uint64_t kRequestThreadExitHandlerRva = 0x04461290;
constexpr uint64_t kRequestThreadExitCallRva = 0x044612B3;  // call rel32 -> kRequestThreadExitImplRva (ecx = tid)
constexpr uint64_t kRequestThreadExitImplRva = 0x044815E0;
constexpr uint64_t kCurrentScriptThreadIdRva = 0x011712A0; // int32_t () : what GET_ID_OF_THIS_THREAD returns
// Temporary-root table: remove(table, index) (kUnpinRva = remove(current thread's table, index)).
// Used to release a long-lived pin from whichever thread created it.
constexpr uint64_t kTempRootRemoveRva = 0x002A5C20;

// ---- Mission Replay UI channels -------------------------
// C++ side of the removed "Replay mission" menu: 0x02325920(channel, value) posts {kUiMsgAccepted, value,
// 0x26D96F23, 0} on a UI channel. The hub's receiver (17CA1D94::func_1d78fd, revived) is subscribed to
// kReplayRequestChannel by 17CA1D94::func_1d798a; the stock dialog answer came back on kReplayResponseChannel.
constexpr uint64_t kUiEventMgrPostRva = 0x01B96760;    // void Post(UiEventMgr*, uint32_t channel, const msg[0x18]*)
constexpr uint64_t kUiEventMgrPtrRva = 0x078AEF38;     // UiEventMgr*
// Script UI subscriptions (_0x6798EC4CB000A1CB -> 0x05BEFFC0 -> 0x01DEAA80): open-addressing table,
// groups of 16 {u8 ctrl[16]; {u32 channel, u64 value}[16]}, ctrl = channel & 0x7F when full (sign bit set
// when empty / deleted), group index = (channel >> 7) & (groupCount - 1).
constexpr uint64_t kScriptUiSubRegistryPtrRva = 0x09E249A8;  // registry* (null before the UI is up)
constexpr uint64_t kScriptUiSubGroupCountOff = 0x38;         // uint32_t group count (power of two)
constexpr uint64_t kScriptUiSubGroupsOff = 0x40;             // group array
constexpr uint64_t kScriptUiSubGroupStride = 0xD0;
constexpr uint64_t kScriptUiSubRecordStride = 12;
constexpr uint32_t kUiMsgAccepted = 0xB841988Cu;
constexpr uint32_t kUiMsgSourceTag = 0x26D96F23u;
constexpr uint32_t kReplayRequestChannel = 0x14B6FFAAu;
constexpr uint32_t kReplayResponseChannel = 0x6BAD79F2u;
constexpr uint32_t kReplayConfirmButton = 0x98401679u;

// ---- Mission Replay revival ---------------------------
// The class holding the replay receiver (17CA1D94 entry 1182) is revived by patching bytecode of the
// resident programs (code stays encoded in RAM, see include/dear_diary_scrasm.h). Program layout of a
// loaded script (same as the .#script resource header, pointers relocated): +0x10 name hash, +0xE8 code
// pointer, +0xF8 code size. Offsets of the patch sites are in deardiary_scrasm (kHubBlobOffset...).
constexpr uint32_t kMainScriptHash = 0x5B5EEFFEu;        // main supervisor (hosts the story hub)
constexpr uint32_t kHubScriptHash = 0x17CA1D94u;         // story / flow framework (class 1182)
constexpr uint64_t kScriptProgramCodeOff = 0xE8;         // uint8_t* encoded bytecode
constexpr uint64_t kScriptProgramCodeSizeOff = 0xF8;     // uint32_t bytecode size
constexpr uint32_t kHubCodeSize = 0x002EDE2Du;           // 17CA1D94 bytecode size in this build
constexpr uint32_t kMainCodeSize = 0x0005B326u;          // 5B5EEFFE bytecode size in this build
// Shared library program 08D17348 (imported by the hub and the main): holds the replay request builder
// func_68153e patched per request for Story Resume (the design notes §2.4, offsets in
// deardiary_scrasm::kBuilderReplayFlag / kBuilderSandboxFlag).
constexpr uint32_t kSharedScriptHash = 0x08D17348u;
constexpr uint32_t kSharedCodeSize = 0x009D2547u;        // 08D17348 bytecode size in this build
// Every script thread created by hash goes through ScriptThreadStart (uint32_t (*)(uint32_t hash,
// LaunchArgs*)), called directly from two places only: LaunchByProgram (0x029DEA20, the tail of
// LaunchByHash, so also the kLaunchByHashPtrRva slot and the session launcher 0x02F5A200) and the
// streaming launcher 0x029DF300 that starts the main on a save load. Both calls are redirected so the
// patch is applied right before the main thread is created.
constexpr uint64_t kScriptThreadStartRva = 0x03DEC030;   // uint32_t (*)(uint32_t scriptHash, LaunchArgs*)
constexpr uint64_t kThreadStartSiteByProgramRva = 0x029DEA20;  // push rsi/rdi/rbx; sub rsp,30h; call (8 B)
constexpr uint64_t kThreadStartCallByProgramRva = 0x029DEA27;  // call rel32 -> kScriptThreadStartRva
constexpr uint64_t kThreadStartSiteStreamedRva = 0x029DF3AD;   // mov ecx,[rsp+34h] ... call (0x1A B)
constexpr uint64_t kThreadStartCallStreamedRva = 0x029DF3C6;   // call rel32 -> kScriptThreadStartRva
// call_native adds a zero-extended 32-bit handler RVA to the image base (0x03DE7411): a native written
// by Dear Diary must have a stub inside [image base, image base + 4 GB).
constexpr uint64_t kVmCallNativeHandlerRva = 0x03DE7411;

// ---- Async item give (loadout, the design notes §4) -------------------------------
// From Kerosene (src/spawn.cpp giveItemRaw, src/carry.cpp), tested in game on this build 2026-12-02..06.
// WEAPON::VI_GIVE_ITEM_TO_PED_ASYNC needs the task-type token of the calling script program, found
// through the game's TLS block: gs:[0x58][slot] -> +kTlsScriptContextOff script context, whose vtable
// fn[4] returns the program; the program lists type ranges (+0x144 count, +0x148 {records*, .., u32 first,
// u32 end} stride 24), records of 136 B with the type hash at +0x10. The returned task is held with the
// engine's strong-handle helper until its status byte ((u64[2] >> 16) & 0xFF) reaches 5 (done).
constexpr uint64_t kStrongHandlePinRva = 0x0381A110;     // void (*)(uint64_t holder[4], GcObject* task)
constexpr uint64_t kStrongHandleReleaseRva = 0x0205D410; // void (*)(uint64_t holder[4], nullptr)
constexpr uint64_t kTlsScriptContextOff = 0x1478;        // script context* in the game TLS block
constexpr uint64_t kTlsHeapContextOff = 0x1470;          // GC heap context* in the game TLS block
constexpr uint64_t kHeapStrongSlotsOff = 0x1610;         // strong handle slots (object | 1 << 56)
constexpr uint64_t kHeapStrongStrideOff = 0x161C;        // uint32_t slot stride
constexpr uint64_t kProgramTypeRangeCountOff = 0x144;
constexpr uint64_t kProgramTypeRangesOff = 0x148;
constexpr uint64_t kProgramTypeRecordStride = 136;
constexpr uint64_t kGiveReportTaskType = 0xB160382E3F59FF92ull;  // vehicle create task type, reused for the give report
// Carry class of a weapon (3 long gun, 2 handgun, 1 the one-of-a-kind place), as the room check 0x01614B50
// reads it: [[[definition(hash)] + 0x28] + 0x10] + 0x30. The definition lookup is read only (table search).
constexpr uint64_t kItemDefinitionRva = 0x00081790;      // const ItemDefinition* (uint32_t hash)
constexpr uint64_t kRoomCheckDefReadRva = 0x01614B68;    // mov r14,[rdx+0x28]
constexpr uint64_t kRoomCheckClassReadRva = 0x01614BC0;  // mov rax,[r14+0x10] ; mov edi,-1 ; mov eax,[rax+0x30]

// ---- Direct Save / Load engine calls (disassembled from LoadMgr::Update 0x0289CB60 & StartSaveSlot 0x028BC010) ----
// QueueManualSave(slot 0..14, saveType): directly queues a manual save to SARC00<slot> without opening saveload_scene.
// QueueDirectLoad(slot 0..15): directly triggers a game load of SARC00<slot> without opening saveload_scene.
constexpr uint64_t kGetSaveTypeRva = 0x028BB570;           // int (*)() — returns current save type for QueueManualSave
constexpr uint64_t kQueueManualSaveRva = 0x028B82D0;       // void (*)(int slot: 0..14, int saveType)
constexpr uint64_t kQueueDirectLoadRva = 0x0289CD50;       // void (*)(int slot: 0..15)

// ---- Runtime TXD & grcTexture creation (disassembled from QR_CODE_TXD 0x01C99900 & xbs_splash.png 0x02258CC0) ----
// Allows registering a native runtime TextureDictionary in g_TxdStore and binding CPU RGBA8 pixels to a
// grcTexture* so native fwui UIImage controls render save screenshots + minimap directly inside Pause Menu.
constexpr uint64_t kTxdStoreRva = 0x0AB42E88;              // fwTxdStore singleton ("TxdStore")
constexpr uint64_t kHash64Rva = 0x04F66800;                // uint64_t (*)(uint32_t seed /*2*/, const char* str)
constexpr uint64_t kHash32Rva = 0x04FC2180;                // uint32_t (*)(uint32_t seed /*0*/, const char* str)
constexpr uint64_t kRuntimeTxdCreateRva = 0x01DF8460;      // void (*)(RuntimeTxd* self, uint64_t txdNameHash64)
constexpr uint64_t kRuntimeTxdAddTexRva = 0x05C06150;      // void (*)(RuntimeTxd* self, const uint32_t* texHash32, void* grcTex)
constexpr uint64_t kRuntimeTxdReplaceTexRva = 0x023D7A10;  // void (*)(RuntimeTxd* self, const uint32_t* texHash32, void* grcTex)
constexpr uint64_t kRuntimeTxdRemoveTexRva = 0x023D7AF0;   // void (*)(RuntimeTxd* self, const uint32_t* texHash32)
constexpr uint64_t kRuntimeTxdDestroyRva = 0x023D7970;     // void (*)(RuntimeTxd* self)
constexpr uint64_t kCreateTextureFromPixelsRva = 0x05204E60; // void* (*)(const char* name, const TextureDesc* desc, u32 unk8, u32 usage, const PixelSubres* sub, u32 bindFlags, u8 unk30, const void* zero16)
constexpr uint64_t kGrcTextureReleaseRva = 0x04FB0380;     // void (*)(void* grcTex)
constexpr uint64_t kD3dDevicePtrRva = 0x075DF048;          // ID3D12Device* (method 0x428: a resource at a given address, see 0x056F7FC0)
constexpr uint64_t kIidD3d12ResourceRva = 0x063FA690;      // IID_ID3D12Resource
constexpr uint64_t kFrameNumberRva = 0x0A9437AC;           // uint32_t: frames since the start, also while paused

// ---- Sanity -----------------------------------------------------------------------------------
static_assert(kThreadCountRva == kThreadTableRva + 8, "thread count sits right after the table ptr");
static_assert(kGcHeapPagesRva == kGcHeapBaseRva + 0x08, "GC heap pages follow heap base");
static_assert(kGcHeapExtraRva == kGcHeapBaseRva + 0x20, "GC heap extra at heap base + 0x20");
static_assert(kTemporaryRootsEndRva > kTemporaryRootsRva, "temporary roots range");
static_assert(kMissionFlagRva < kImageSize && kCheckpointGlobalRva < kImageSize &&
                  kActiveCpSlotARva < kImageSize && kThreadTableRva < kImageSize &&
                  kGcTenuredRva < kImageSize && kLaunchByHashPtrRva < kImageSize &&
                  kTemporaryRootsEndRva < kImageSize,
              "every data RVA must lie inside the image");
static_assert(kTerminateThreadCallRva > kTerminateThreadHandlerRva &&
                  kTerminateThreadCallRva + 5 <= kTerminateThreadHandlerRva + kTerminateThreadHandlerLen &&
                  kTerminateThreadImplRva < kImageSize && kCurrentScriptThreadIdRva < kImageSize,
              "TERMINATE_THREAD call site lies inside the verified handler bytes");
// Pool of the hub's activities (natives _GET_INSTANCE_ITEM_STATUS 0xC61CC6A37AB3C49F and siblings): global pointer to
// {+0 records, +8 u32 stride, +0x28 u32 generation[], +0x30 u32 free mask}. Handle = index << 8 | generation (7 bits).
// Record +0 = state written by _SET_INSTANCE_STATE 0xDC187D6CAD049810 (0 waits on its rule, 1 ready).
constexpr uint32_t kActivityPoolRva = 0x0A922EC8;

static_assert(kStrongHandlePinRva < kImageSize && kStrongHandleReleaseRva < kImageSize &&
                  kItemDefinitionRva < kImageSize && kRoomCheckClassReadRva < kImageSize,
              "loadout code RVAs lie inside the image");
static_assert(kRequestThreadExitCallRva - kRequestThreadExitHandlerRva ==
                  kTerminateThreadCallRva - kTerminateThreadHandlerRva &&
                  kRequestThreadExitImplRva < kImageSize,
              "_REQUEST_THREAD_EXIT handler has the TERMINATE_THREAD layout");

}  // namespace deardiary_rva
