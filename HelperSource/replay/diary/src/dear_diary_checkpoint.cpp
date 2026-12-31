// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 githmagl - Dear Diary, https://github.com/githmagl/dear-diary (additional terms: NOTICE.md)
// Dear Diary — Production Mission Checkpoint Interceptor & Live Tracker (build 1794606036 / RAGE 9)
//
//   1. Launch interceptor: swaps the writable launch-by-hash function pointer
//      (deardiary_rva::kLaunchByHashPtrRva) and, when a checkpoint is armed, splices / patches the
//      0x08D17348::0x6894 checkpoint entry inside the 0x2AF7 launch envelope (GC byte array) of the
//      target mission, so the mission script starts directly at the armed checkpoint.
//   2. Post-restore MissionController GC descriptor sync (cached address, O(1) re-checks).
//   3. Script-fiber tracker: active mission, live checkpoint hash / ordinal / scene and the freeroam
//      trigger position (filtered position ring) recorded right before the mission launch.
//   4. Native requests (revived Mission Replay): Replay sandbox or Story Resume per request, Lucia / Jason
//      selection, loadout after the restored checkpoint.
//
// Build note: MSVC (uses SEH __try/__except). Defining DEARDIARY_CP_SPLICER_ONLY compiles only the
// portable 0x2AF7 parser / splicer + runSplicerSelfTests() (no Windows / game dependencies), which
// allows running the self-tests on any host compiler.
#define NOMINMAX
#ifndef DEARDIARY_CP_SPLICER_ONLY
#include <windows.h>
#include <intrin.h>
#include "main.h"
#include "natives.h"
#endif

#include "dear_diary_checkpoint.h"
#include "dear_diary_loadout.h"
#include "dear_diary_platform.h"
#include "dear_diary_rva.h"
#include "dear_diary_scrasm.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <set>
#include <vector>

namespace deardiary_cp {

namespace {

using namespace deardiary_rva;

void cpLog(const char* fmt, ...) {
    char buf[440];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    char line[480];
    snprintf(line, sizeof(line), "[DearDiary] %s", buf);
#ifdef DEARDIARY_CP_SPLICER_ONLY
    fprintf(stderr, "%s\n", line);
#else
    logLine(line);
#endif
}

// =============================================================================================
// 0x08D17348::0x2AF7 launch envelope — portable parser / splicer
// =============================================================================================
//
// Layout (little endian):
//   +0x00 u64  kTagEnvelope2AF7
//   +0x08 u64  2
//   +0x10 u32  0xFE, u32 0xFF
//   +0x18 u64  kTagField0842      +0x20 u64 3
//   +0x28 u64  kTagField0109      +0x30 u64 4
//   +0x38 u64  N (map entry count)
//   +0x40 u64  0, +0x48 u64 0x80000014   (copied verbatim)
//   +0x50 u64  kTagMapEntry04B8
//   +0x58 u32  N
//   +0x5C u64[N] slot index of key i      = 2*i + 5
//   then N entries: { u64 kTagMapEntry04B8, u64 keyHash, u64 slot = 2*i + 6, u64 blobTag,
//                     u32 blobLen, u8 blob[blobLen] }
// Entries are kept ordered by the low 32 bits of keyHash; the checkpoint entry
// (kCheckpointMapKeyHash) is inserted at its sorted position and every slot index is renumbered.

constexpr uint64_t kTagEnvelope2AF7 = 0x08D1734800002AF7ull;
constexpr uint64_t kTagField0842 = 0xE435BF6C00000842ull;
constexpr uint64_t kTagField0109 = 0xE435BF6C00000109ull;
constexpr uint64_t kTagMapEntry04B8 = 0xE435BF6C000004B8ull;
constexpr uint64_t kTagBlobC0000039 = 0x00000000C0000039ull;
constexpr uint64_t kParentRpcKeyHash = 0x7DD40C3B2ED9079Eull;      // 0x08D17348::0x37FB
constexpr uint64_t kCheckpointMapKeyHash = 0xE9CB98105C3E68A7ull;  // 0x08D17348::0x6894 (72 bytes)
constexpr uint64_t kServiceMapKeyHash = 0x233C8D59889E32F0ull;     // 0x08D17348::0x0FAC
constexpr uint64_t kTriggerAreaKeyHash = 0x5AB60D79146B6B3Cull;    // 0x08D17348::0x2835 (area pre-trigger scripts)
constexpr uint64_t kTagCheckpointStruct6894 = 0x08D1734800006894ull;
constexpr uint32_t kStoryActorServiceHash = 0x303B6E25u;

constexpr size_t kOffCount64 = 0x38;
constexpr size_t kOffMid = 0x40;        // [0x40, 0x58) copied verbatim
constexpr size_t kOffCount32 = 0x58;
constexpr size_t kOffSlots = 0x5C;
constexpr size_t kEntryHeaderLen = 0x24;
constexpr size_t kBlob6894Len = 72;
constexpr uint32_t kMax2AF7Entries = 64;

template <typename T>
T readLe(const uint8_t* ptr) {
    T val{};
    std::memcpy(&val, ptr, sizeof(T));
    return val;
}

template <typename T>
void appendLe(std::vector<uint8_t>& out, T val) {
    const uint8_t* p = reinterpret_cast<const uint8_t*>(&val);
    out.insert(out.end(), p, p + sizeof(T));
}

template <typename T>
void writeLe(uint8_t* ptr, T val) {
    std::memcpy(ptr, &val, sizeof(T));
}

struct Entry2AF7 {
    uint64_t keyHash = 0;
    uint64_t slotIdx = 0;
    uint64_t tag = 0;
    size_t blobOff = 0;
    uint32_t blobLen = 0;
};

struct Parsed2AF7 {
    bool ok = false;
    bool canonicalSlots = false;  // slot list == 2*i+5 and entry slots == 2*i+6
    uint32_t count = 0;
    int cpIndex = -1;             // first entry with kCheckpointMapKeyHash
    int cpKeyCount = 0;
    std::vector<Entry2AF7> entries;
};

struct Envelope2AF7Info {
    bool valid = false;
    bool canonicalSlots = false;
    uint32_t entryCount = 0;
    bool hasParentRpc37FB = false;
    bool hasStoryService303B6E25 = false;
    bool hasTriggerArea2835 = false;   // launched as an area pre-trigger (not a mission)
    uint32_t serviceHash = 0;
    uint32_t serviceId = 0;
    bool hasCheckpoint6894 = false;
    bool checkpointBlobCanonical = false;
    uint32_t existingCp = 0;
};

// Output entry for the emitter (blob points either into the source buffer or to a local blob).
struct OutEntry {
    uint64_t keyHash = 0;
    uint64_t tag = 0;
    const uint8_t* blob = nullptr;
    size_t blobLen = 0;
};

bool parse2AF7(const uint8_t* src, size_t len, Parsed2AF7& p) {
    p = Parsed2AF7{};
    if (!src || len < kOffSlots) return false;
    if (readLe<uint64_t>(src + 0x00) != kTagEnvelope2AF7) return false;
    if (readLe<uint64_t>(src + 0x08) != 2ull) return false;
    if (readLe<uint64_t>(src + 0x18) != kTagField0842) return false;
    if (readLe<uint64_t>(src + 0x28) != kTagField0109) return false;
    if (readLe<uint64_t>(src + 0x50) != kTagMapEntry04B8) return false;

    const uint64_t count64 = readLe<uint64_t>(src + kOffCount64);
    const uint32_t count32 = readLe<uint32_t>(src + kOffCount32);
    if (count64 != uint64_t(count32) || count32 > kMax2AF7Entries) return false;

    if (size_t(count32) * 8 > len - kOffSlots) return false;
    size_t pos = kOffSlots + size_t(count32) * 8;

    bool canonical = true;
    for (uint32_t i = 0; i < count32; ++i) {
        if (readLe<uint64_t>(src + kOffSlots + size_t(i) * 8) != uint64_t(2 * i + 5)) canonical = false;
    }

    p.entries.reserve(count32 + 1);
    for (uint32_t i = 0; i < count32; ++i) {
        if (len - pos < kEntryHeaderLen) return false;
        if (readLe<uint64_t>(src + pos + 0x00) != kTagMapEntry04B8) return false;
        Entry2AF7 e{};
        e.keyHash = readLe<uint64_t>(src + pos + 0x08);
        e.slotIdx = readLe<uint64_t>(src + pos + 0x10);
        e.tag = readLe<uint64_t>(src + pos + 0x18);
        e.blobLen = readLe<uint32_t>(src + pos + 0x20);
        if (size_t(e.blobLen) > len - pos - kEntryHeaderLen) return false;
        e.blobOff = pos + kEntryHeaderLen;
        if (e.slotIdx != uint64_t(2 * i + 6)) canonical = false;
        if (e.keyHash == kCheckpointMapKeyHash) {
            if (p.cpIndex < 0) p.cpIndex = int(i);
            ++p.cpKeyCount;
        }
        p.entries.push_back(e);
        pos = e.blobOff + e.blobLen;
    }
    if (pos != len) return false;

    p.ok = true;
    p.canonicalSlots = canonical;
    p.count = count32;
    return true;
}

bool isCanonical6894Blob(const uint8_t* blob, size_t blobLen) {
    return blob && blobLen == kBlob6894Len && readLe<uint64_t>(blob) == kTagCheckpointStruct6894;
}

void patch6894Fields(uint8_t* blob, uint32_t checkpointHash) {
    writeLe<uint32_t>(blob + 0x08, 1u);              // hasCheckpoint
    writeLe<uint32_t>(blob + 0x0C, checkpointHash);  // checkpoint hash
    writeLe<uint32_t>(blob + 0x34, 1u);              // restore / retry flag
}

std::vector<uint8_t> makeCheckpoint6894Blob(uint32_t checkpointHash) {
    std::vector<uint8_t> blob(kBlob6894Len, 0);
    writeLe<uint64_t>(blob.data(), kTagCheckpointStruct6894);
    patch6894Fields(blob.data(), checkpointHash);
    return blob;
}

// Re-emits a canonical envelope: header from `hdr` (>= 0x58 bytes), counts + slot indices renumbered.
void emit2AF7(const uint8_t* hdr, const std::vector<OutEntry>& entries, std::vector<uint8_t>& out) {
    const uint32_t n = uint32_t(entries.size());
    size_t total = kOffSlots + size_t(n) * 8;
    for (const OutEntry& e : entries) total += kEntryHeaderLen + e.blobLen;
    out.clear();
    out.reserve(total);
    out.insert(out.end(), hdr, hdr + kOffCount64);
    appendLe<uint64_t>(out, uint64_t(n));
    out.insert(out.end(), hdr + kOffMid, hdr + kOffCount32);
    appendLe<uint32_t>(out, n);
    for (uint32_t i = 0; i < n; ++i) appendLe<uint64_t>(out, uint64_t(2 * i + 5));
    for (uint32_t i = 0; i < n; ++i) {
        appendLe<uint64_t>(out, kTagMapEntry04B8);
        appendLe<uint64_t>(out, entries[i].keyHash);
        appendLe<uint64_t>(out, uint64_t(2 * i + 6));
        appendLe<uint64_t>(out, entries[i].tag);
        appendLe<uint32_t>(out, uint32_t(entries[i].blobLen));
        if (entries[i].blobLen) out.insert(out.end(), entries[i].blob, entries[i].blob + entries[i].blobLen);
    }
}

Envelope2AF7Info inspect2AF7(const uint8_t* src, size_t len) {
    Envelope2AF7Info info{};
    Parsed2AF7 p;
    if (!parse2AF7(src, len, p)) return info;
    info.valid = true;
    info.canonicalSlots = p.canonicalSlots;
    info.entryCount = p.count;
    for (const Entry2AF7& e : p.entries) {
        const uint8_t* blob = src + e.blobOff;
        if (e.keyHash == kParentRpcKeyHash) {
            // Observed 12..16 byte payloads (rpc id + parent handle); accept any small blob.
            if (e.blobLen >= 8 && e.blobLen <= 32) info.hasParentRpc37FB = true;
        } else if (e.keyHash == kTriggerAreaKeyHash) {
            info.hasTriggerArea2835 = true;
        } else if (e.keyHash == kServiceMapKeyHash) {
            if (e.blobLen >= 16) {
                info.serviceId = readLe<uint32_t>(blob + 0x08);
                info.serviceHash = readLe<uint32_t>(blob + 0x0C);
                if (info.serviceHash == kStoryActorServiceHash) info.hasStoryService303B6E25 = true;
            }
        } else if (e.keyHash == kCheckpointMapKeyHash && !info.hasCheckpoint6894) {
            if (e.blobLen >= 16) {
                info.hasCheckpoint6894 = true;
                info.existingCp = readLe<uint32_t>(blob + 0x0C);
                info.checkpointBlobCanonical = isCanonical6894Blob(blob, e.blobLen);
            }
        }
    }
    return info;
}

// Splices / patches the 0x6894 checkpoint entry. outMode:
//   spliced_new_6894       entry inserted at its sorted position (size + 8 + 0x24 + 72)
//   patched_existing_6894  canonical 72-byte entry patched in place (size unchanged, idempotent)
//   replaced_existing_6894 existing entry with a non-canonical blob replaced by a fresh 72-byte blob
// Failure modes: unrecognized, zero_checkpoint, non_canonical_slots, duplicate_6894,
//                too_many_entries, verify_failed.
bool spliceCheckpointInto2AF7(const uint8_t* src, size_t len, uint32_t targetCp, std::vector<uint8_t>& out,
                              const char*& outMode) {
    out.clear();
    outMode = "unrecognized";
    if (targetCp == 0) {
        outMode = "zero_checkpoint";
        return false;
    }
    Parsed2AF7 p;
    if (!parse2AF7(src, len, p)) return false;
    if (!p.canonicalSlots) {
        outMode = "non_canonical_slots";
        return false;
    }
    if (p.cpKeyCount > 1) {
        outMode = "duplicate_6894";
        return false;
    }

    uint32_t expectedCount = p.count;
    const std::vector<uint8_t> freshBlob = makeCheckpoint6894Blob(targetCp);

    if (p.cpIndex >= 0 && isCanonical6894Blob(src + p.entries[size_t(p.cpIndex)].blobOff,
                                              p.entries[size_t(p.cpIndex)].blobLen)) {
        // In-place patch: identical layout, only the three checkpoint fields change.
        out.assign(src, src + len);
        patch6894Fields(out.data() + p.entries[size_t(p.cpIndex)].blobOff, targetCp);
        outMode = "patched_existing_6894";
    } else {
        std::vector<OutEntry> list;
        list.reserve(p.entries.size() + 1);
        for (const Entry2AF7& e : p.entries) {
            list.push_back(OutEntry{e.keyHash, e.tag, src + e.blobOff, e.blobLen});
        }
        if (p.cpIndex >= 0) {
            OutEntry& cp = list[size_t(p.cpIndex)];
            cp.blob = freshBlob.data();
            cp.blobLen = freshBlob.size();
            outMode = "replaced_existing_6894";
        } else {
            if (p.count + 1 > kMax2AF7Entries) {
                outMode = "too_many_entries";
                return false;
            }
            // Value tag: the blob type used by the map (C0000039) when present, else follow entry 0.
            uint64_t tag = kTagBlobC0000039;
            if (!p.entries.empty() &&
                std::none_of(p.entries.begin(), p.entries.end(),
                             [](const Entry2AF7& e) { return e.tag == kTagBlobC0000039; })) {
                tag = p.entries[0].tag;
            }
            constexpr uint32_t kTargetLow = uint32_t(kCheckpointMapKeyHash & 0xFFFFFFFFull);
            auto it = std::find_if(list.begin(), list.end(), [](const OutEntry& e) {
                return uint32_t(e.keyHash & 0xFFFFFFFFull) > kTargetLow;
            });
            list.insert(it, OutEntry{kCheckpointMapKeyHash, tag, freshBlob.data(), freshBlob.size()});
            ++expectedCount;
            outMode = "spliced_new_6894";
        }
        emit2AF7(src, list, out);
    }

    // Defensive round-trip: the result must parse canonically and carry exactly the armed checkpoint.
    const Envelope2AF7Info v = inspect2AF7(out.data(), out.size());
    if (!v.valid || !v.canonicalSlots || v.entryCount != expectedCount || !v.hasCheckpoint6894 ||
        !v.checkpointBlobCanonical || v.existingCp != targetCp) {
        out.clear();
        outMode = "verify_failed";
        return false;
    }
    return true;
}

// ---- Self-test fixtures ---------------------------------------------------------------------

// Real 0x2AF7 envelope captured on "Check Out" (2 map entries: 0x37FB parent RPC, 0x0FAC service).
const uint8_t kSample208[208] = {
    0xf7,0x2a,0x00,0x00,0x48,0x73,0xd1,0x08, 0x02,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
    0xfe,0x00,0x00,0x00,0xff,0x00,0x00,0x00, 0x42,0x08,0x00,0x00,0x6c,0xbf,0x35,0xe4,
    0x03,0x00,0x00,0x00,0x00,0x00,0x00,0x00, 0x09,0x01,0x00,0x00,0x6c,0xbf,0x35,0xe4,
    0x04,0x00,0x00,0x00,0x00,0x00,0x00,0x00, 0x02,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
    0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00, 0x14,0x00,0x00,0x80,0x00,0x00,0x00,0x00,
    0xb8,0x04,0x00,0x00,0x6c,0xbf,0x35,0xe4, 0x02,0x00,0x00,0x00,
    0x05,0x00,0x00,0x00,0x00,0x00,0x00,0x00, 0x07,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
    0xb8,0x04,0x00,0x00,0x6c,0xbf,0x35,0xe4, 0x9e,0x07,0xd9,0x2e,0x3b,0x0c,0xd4,0x7d,
    0x06,0x00,0x00,0x00,0x00,0x00,0x00,0x00, 0x39,0x00,0x00,0xc0,0x00,0x00,0x00,0x00,
    0x0c,0x00,0x00,0x00, 0xe8,0x03,0x00,0x00,0x87,0x1b,0x39,0x48,0x93,0xee,0x25,0xab,
    0xb8,0x04,0x00,0x00,0x6c,0xbf,0x35,0xe4, 0xf0,0x32,0x9e,0x88,0x59,0x8d,0x3c,0x23,
    0x08,0x00,0x00,0x00,0x00,0x00,0x00,0x00, 0x39,0x00,0x00,0xc0,0x00,0x00,0x00,0x00,
    0x10,0x00,0x00,0x00, 0xac,0x0f,0x00,0x00,0x48,0x73,0xd1,0x08,0xa2,0x00,0x00,0x00,0x30,0x78,0x3a,0x84
};
constexpr size_t kSampleEntry0Off = 0x6C;                             // 0x5C + 2 slots * 8
constexpr size_t kSampleParentBlobOff = kSampleEntry0Off + kEntryHeaderLen;  // 12-byte 0x37FB blob
constexpr size_t kSampleServiceBlobOff = kSampleParentBlobOff + 12 + kEntryHeaderLen;  // 16-byte 0x0FAC blob
static_assert(kSampleServiceBlobOff + 16 == 208, "sample layout");

struct SelfTestCtx {
    int failures = 0;
    void check(bool cond, const char* testCase, const char* what) {
        if (!cond) {
            ++failures;
            cpLog("splicer self-test [%s] FAILED: %s", testCase, what);
        }
    }
};

}  // namespace

bool runSplicerSelfTests() {
    SelfTestCtx t;
    const uint32_t cpA = 0x6B65EB07u;
    const uint32_t cpB = 0x1A2B3C4Du;
    const OutEntry parentE{kParentRpcKeyHash, kTagBlobC0000039, kSample208 + kSampleParentBlobOff, 12};
    const OutEntry serviceE{kServiceMapKeyHash, kTagBlobC0000039, kSample208 + kSampleServiceBlobOff, 16};
    const std::vector<uint8_t> blobA = makeCheckpoint6894Blob(cpA);
    const std::vector<uint8_t> blobB = makeCheckpoint6894Blob(cpB);
    const OutEntry cpEntryA{kCheckpointMapKeyHash, kTagBlobC0000039, blobA.data(), blobA.size()};
    const OutEntry cpEntryB{kCheckpointMapKeyHash, kTagBlobC0000039, blobB.data(), blobB.size()};

    // 0. Emitter / parser reproduce the real capture byte-exactly.
    {
        std::vector<uint8_t> rebuilt;
        emit2AF7(kSample208, {parentE, serviceE}, rebuilt);
        t.check(rebuilt.size() == sizeof(kSample208) &&
                    std::memcmp(rebuilt.data(), kSample208, sizeof(kSample208)) == 0,
                "sample", "emit2AF7 does not reproduce the 208-byte capture");
        const Envelope2AF7Info si = inspect2AF7(kSample208, sizeof(kSample208));
        t.check(si.valid && si.canonicalSlots && si.entryCount == 2 && si.hasParentRpc37FB &&
                    !si.hasCheckpoint6894,
                "sample", "inspect2AF7 on capture");
    }

    // 1. Check Out: 2 -> 3 entries (208 -> 324 bytes), field-level layout checks.
    std::vector<uint8_t> out3;
    {
        const char* mode = nullptr;
        const bool ok = spliceCheckpointInto2AF7(kSample208, sizeof(kSample208), cpA, out3, mode);
        t.check(ok && out3.size() == 324, "2->3", "splice failed or size != 324");
        t.check(ok && mode && std::strcmp(mode, "spliced_new_6894") == 0, "2->3", "mode != spliced_new_6894");
        if (ok && out3.size() == 324) {
            const uint8_t* b = out3.data();
            t.check(std::memcmp(b, kSample208, kOffCount64) == 0 &&
                        std::memcmp(b + kOffMid, kSample208 + kOffMid, kOffCount32 - kOffMid) == 0,
                    "2->3", "header not preserved");
            t.check(readLe<uint64_t>(b + kOffCount64) == 3 && readLe<uint32_t>(b + kOffCount32) == 3, "2->3", "counts");
            t.check(readLe<uint64_t>(b + 0x5C) == 5 && readLe<uint64_t>(b + 0x64) == 7 && readLe<uint64_t>(b + 0x6C) == 9,
                    "2->3", "slot list 5/7/9");
            // entry 0 @0x74: parent RPC, slot 6, original 12-byte blob
            t.check(readLe<uint64_t>(b + 0x74 + 0x08) == kParentRpcKeyHash && readLe<uint64_t>(b + 0x74 + 0x10) == 6 &&
                        readLe<uint32_t>(b + 0x74 + 0x20) == 12 &&
                        std::memcmp(b + 0x74 + 0x24, kSample208 + kSampleParentBlobOff, 12) == 0,
                    "2->3", "entry 0 (0x37FB)");
            // entry 1 @0xA4: checkpoint, slot 8, 72-byte blob
            t.check(readLe<uint64_t>(b + 0xA4 + 0x08) == kCheckpointMapKeyHash && readLe<uint64_t>(b + 0xA4 + 0x10) == 8 &&
                        readLe<uint64_t>(b + 0xA4 + 0x18) == kTagBlobC0000039 && readLe<uint32_t>(b + 0xA4 + 0x20) == 72 &&
                        std::memcmp(b + 0xA4 + 0x24, blobA.data(), 72) == 0,
                    "2->3", "entry 1 (0x6894)");
            // 72-byte 0x6894 blob, field by field (independent of makeCheckpoint6894Blob)
            {
                const uint8_t* cb = b + 0xA4 + 0x24;
                bool layoutOk = readLe<uint64_t>(cb + 0x00) == 0x08D1734800006894ull &&
                                readLe<uint32_t>(cb + 0x08) == 1u && readLe<uint32_t>(cb + 0x0C) == cpA &&
                                readLe<uint32_t>(cb + 0x34) == 1u;
                for (size_t off = 0x10; off < 72; ++off) {
                    if ((off < 0x34 || off >= 0x38) && cb[off] != 0) layoutOk = false;
                }
                t.check(layoutOk, "2->3", "0x6894 blob layout (+0x00 tag, +0x08 1, +0x0C cp, +0x34 1, rest 0)");
            }
            // entry 2 @0x110: service, slot 10, original 16-byte blob
            t.check(readLe<uint64_t>(b + 0x110 + 0x08) == kServiceMapKeyHash && readLe<uint64_t>(b + 0x110 + 0x10) == 10 &&
                        readLe<uint32_t>(b + 0x110 + 0x20) == 16 &&
                        std::memcmp(b + 0x110 + 0x24, kSample208 + kSampleServiceBlobOff, 16) == 0,
                    "2->3", "entry 2 (0x0FAC)");
            std::vector<uint8_t> expected;
            emit2AF7(kSample208, {parentE, cpEntryA, serviceE}, expected);
            t.check(expected == out3, "2->3", "byte-exact mismatch vs expected envelope");
            const Envelope2AF7Info ri = inspect2AF7(out3.data(), out3.size());
            t.check(ri.valid && ri.canonicalSlots && ri.entryCount == 3 && ri.hasCheckpoint6894 &&
                        ri.checkpointBlobCanonical && ri.existingCp == cpA && ri.hasParentRpc37FB,
                    "2->3", "inspect2AF7 round-trip");
        }
    }

    // 2. In-place patch of an existing canonical 0x6894 (size unchanged, idempotent, round-trip).
    if (out3.size() == 324) {
        std::vector<uint8_t> patched;
        const char* mode = nullptr;
        const bool ok = spliceCheckpointInto2AF7(out3.data(), out3.size(), cpB, patched, mode);
        t.check(ok && mode && std::strcmp(mode, "patched_existing_6894") == 0, "patch", "mode != patched_existing_6894");
        t.check(ok && patched.size() == out3.size(), "patch", "size changed");
        std::vector<uint8_t> expected;
        emit2AF7(kSample208, {parentE, cpEntryB, serviceE}, expected);
        t.check(ok && patched == expected, "patch", "byte-exact mismatch vs fresh splice with cpB");
        const Envelope2AF7Info pi = inspect2AF7(patched.data(), patched.size());
        t.check(pi.valid && pi.entryCount == 3 && pi.existingCp == cpB, "patch", "inspect2AF7 round-trip");

        std::vector<uint8_t> again;
        const bool ok2 = spliceCheckpointInto2AF7(patched.data(), patched.size(), cpB, again, mode);
        t.check(ok2 && again == patched, "patch", "not idempotent");
        std::vector<uint8_t> back;
        const bool ok3 = spliceCheckpointInto2AF7(patched.data(), patched.size(), cpA, back, mode);
        t.check(ok3 && back == out3, "patch", "A->B->A round-trip differs");
    }

    // 3. 3 -> 4 entries (checkpoint sorts between the 1st and 2nd key, 3rd key sorts last).
    {
        const uint8_t extraBlob[24] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24};
        const OutEntry extraE{0xA1B2C3D4E5F60718ull, kTagBlobC0000039, extraBlob, sizeof(extraBlob)};
        std::vector<uint8_t> in3, expected4, out4;
        emit2AF7(kSample208, {parentE, serviceE, extraE}, in3);
        emit2AF7(kSample208, {parentE, cpEntryA, serviceE, extraE}, expected4);
        const char* mode = nullptr;
        const bool ok = spliceCheckpointInto2AF7(in3.data(), in3.size(), cpA, out4, mode);
        t.check(ok && mode && std::strcmp(mode, "spliced_new_6894") == 0, "3->4", "mode != spliced_new_6894");
        t.check(ok && out4.size() == in3.size() + 8 + kEntryHeaderLen + kBlob6894Len, "3->4", "size");
        t.check(ok && out4 == expected4, "3->4", "byte-exact mismatch");
        const Envelope2AF7Info ri = inspect2AF7(out4.data(), out4.size());
        t.check(ri.valid && ri.canonicalSlots && ri.entryCount == 4 && ri.existingCp == cpA, "3->4", "round-trip");
    }

    // 4. 0 -> 1 entries (empty map) and 1 -> 2 with the checkpoint sorting last.
    {
        std::vector<uint8_t> in0, expected1, out1;
        emit2AF7(kSample208, {}, in0);
        emit2AF7(kSample208, {cpEntryA}, expected1);
        const char* mode = nullptr;
        const bool ok = spliceCheckpointInto2AF7(in0.data(), in0.size(), cpA, out1, mode);
        t.check(ok && out1 == expected1, "0->1", "byte-exact mismatch");

        const uint8_t lowBlob[4] = {0xDE, 0xAD, 0xBE, 0xEF};
        const OutEntry lowE{0x0000000110000000ull, kTagBlobC0000039, lowBlob, sizeof(lowBlob)};
        std::vector<uint8_t> in1, expected2, out2;
        emit2AF7(kSample208, {lowE}, in1);
        emit2AF7(kSample208, {lowE, cpEntryA}, expected2);
        const bool ok2 = spliceCheckpointInto2AF7(in1.data(), in1.size(), cpA, out2, mode);
        t.check(ok2 && out2 == expected2, "1->2", "byte-exact mismatch (append at end)");
    }

    // 5. 32 -> 33 entries (large map, sorted insertion, slots renumbered).
    {
        std::vector<std::vector<uint8_t>> blobs(32);
        std::vector<OutEntry> in, exp;
        bool inserted = false;
        for (uint32_t i = 0; i < 32; ++i) {
            blobs[i].assign(size_t(4 + (i % 5)), uint8_t(i));
            const uint64_t key = (uint64_t(0x1000 + i) << 32) | (uint64_t(i) * 0x08000000ull + 1ull);
            const OutEntry e{key, kTagBlobC0000039, blobs[i].data(), blobs[i].size()};
            if (!inserted && uint32_t(key) > uint32_t(kCheckpointMapKeyHash)) {
                exp.push_back(cpEntryA);
                inserted = true;
            }
            in.push_back(e);
            exp.push_back(e);
        }
        if (!inserted) exp.push_back(cpEntryA);
        std::vector<uint8_t> in32, expected33, out33;
        emit2AF7(kSample208, in, in32);
        emit2AF7(kSample208, exp, expected33);
        const char* mode = nullptr;
        const bool ok = spliceCheckpointInto2AF7(in32.data(), in32.size(), cpA, out33, mode);
        t.check(ok && out33 == expected33, "32->33", "byte-exact mismatch");
    }

    // 6. Existing 0x6894 with a non-canonical (16-byte) blob -> replaced by a 72-byte blob in place.
    {
        uint8_t shortBlob[16] = {};
        writeLe<uint32_t>(shortBlob + 0x0C, 0xCAFEBABEu);
        const OutEntry shortCp{kCheckpointMapKeyHash, kTagBlobC0000039, shortBlob, sizeof(shortBlob)};
        std::vector<uint8_t> in, expected, out;
        emit2AF7(kSample208, {parentE, shortCp, serviceE}, in);
        emit2AF7(kSample208, {parentE, cpEntryA, serviceE}, expected);
        const Envelope2AF7Info ii = inspect2AF7(in.data(), in.size());
        t.check(ii.valid && ii.hasCheckpoint6894 && !ii.checkpointBlobCanonical && ii.existingCp == 0xCAFEBABEu,
                "replace", "inspect2AF7 on short 0x6894");
        const char* mode = nullptr;
        const bool ok = spliceCheckpointInto2AF7(in.data(), in.size(), cpA, out, mode);
        t.check(ok && mode && std::strcmp(mode, "replaced_existing_6894") == 0, "replace", "mode");
        t.check(ok && out == expected && out.size() == in.size() + (kBlob6894Len - 16), "replace", "byte-exact mismatch");
    }

    // 7. Malformed envelopes must be rejected without touching anything.
    {
        std::vector<uint8_t> bad;
        const char* mode = nullptr;
        t.check(!spliceCheckpointInto2AF7(kSample208, sizeof(kSample208) - 1, cpA, bad, mode) && bad.empty(),
                "reject", "truncated envelope accepted");
        t.check(!inspect2AF7(kSample208, sizeof(kSample208) - 1).valid, "reject", "truncated envelope valid");

        std::vector<uint8_t> trailing(kSample208, kSample208 + sizeof(kSample208));
        trailing.push_back(0);
        t.check(!spliceCheckpointInto2AF7(trailing.data(), trailing.size(), cpA, bad, mode), "reject", "trailing byte accepted");

        std::vector<uint8_t> wrongSlot(kSample208, kSample208 + sizeof(kSample208));
        writeLe<uint64_t>(wrongSlot.data() + kSampleEntry0Off + 0x10, 7);  // entry 0 slot must be 6
        t.check(!spliceCheckpointInto2AF7(wrongSlot.data(), wrongSlot.size(), cpA, bad, mode) && mode &&
                    std::strcmp(mode, "non_canonical_slots") == 0,
                "reject", "non-canonical slot accepted");
        const Envelope2AF7Info wi = inspect2AF7(wrongSlot.data(), wrongSlot.size());
        t.check(wi.valid && !wi.canonicalSlots, "reject", "non-canonical slot not flagged by inspect2AF7");

        std::vector<uint8_t> badCount(kSample208, kSample208 + sizeof(kSample208));
        writeLe<uint32_t>(badCount.data() + kOffCount32, 3);
        t.check(!inspect2AF7(badCount.data(), badCount.size()).valid, "reject", "count mismatch accepted");

        std::vector<uint8_t> hugeBlob(kSample208, kSample208 + sizeof(kSample208));
        writeLe<uint32_t>(hugeBlob.data() + kSampleEntry0Off + 0x20, 0xFFFFFFF0u);
        t.check(!inspect2AF7(hugeBlob.data(), hugeBlob.size()).valid, "reject", "oversized blobLen accepted");

        std::vector<uint8_t> dup;
        emit2AF7(kSample208, {parentE, cpEntryA, cpEntryB, serviceE}, dup);
        t.check(!spliceCheckpointInto2AF7(dup.data(), dup.size(), cpA, bad, mode) && mode &&
                    std::strcmp(mode, "duplicate_6894") == 0,
                "reject", "duplicate 0x6894 accepted");

        t.check(!spliceCheckpointInto2AF7(kSample208, sizeof(kSample208), 0, bad, mode), "reject", "zero checkpoint accepted");
    }

    // 8. Replay patch: the bridge RVA encoded in the hub blob decodes back (hot-reload adoption relies on it)
    //    and the blob is bridge-independent in size.
    {
        const uint32_t rvas[] = {0x0B06E000u, 0x7FFF1234u, 0x00000001u};
        size_t blobSize = 0;
        for (uint32_t rva : rvas) {
            const deardiary_scrasm::ReplayPatchCode rp = deardiary_scrasm::buildReplayPatch(rva);
            uint32_t back = 0;
            t.check(rp.ok && deardiary_scrasm::bridgeRvaFromHubBlob(rp.hubBlob.data(), rp.hubBlob.size(), back) &&
                        back == rva,
                    "scrasm", "bridge RVA does not round-trip through the hub blob");
            t.check(!blobSize || rp.hubBlob.size() == blobSize, "scrasm", "hub blob size depends on the bridge RVA");
            blobSize = rp.hubBlob.size();
            t.check(rp.activitySites.size() == 7, "scrasm", "activity site count");
            for (const auto& site : rp.activitySites)
                t.check(site.original.size() == site.replacement.size(), "scrasm", "site replacement size");
        }
        uint32_t dummy = 0;
        t.check(!deardiary_scrasm::bridgeRvaFromHubBlob(nullptr, 0, dummy), "scrasm", "empty blob accepted");
    }

    // 9. v3.1 Story Resume / character patches: encodings equal
    //    the bytes read from the build 1794606036 programs, the activity registration moved to 2DD995 (13 B, not
    //    2DDB10 any more) and the hub blob still fits before func_049de8.
    {
        using namespace deardiary_scrasm;
        const deardiary_scrasm::ReplayPatchCode rp = buildReplayPatch(0x0B06E000u);
        t.check(rp.ok && kHubBlobOffset + rp.hubBlob.size() <= kHubBlobLimit, "scrasm-v31", "hub blob over its limit");
        bool reg = false, old = false;
        for (const auto& site : rp.activitySites) {
            old = old || site.offset == 0x2DDB10u;
            if (site.offset != kActivityRegisterOffset) continue;
            reg = site.original == kActivityRegisterOriginal && site.replacement.size() == 13 &&
                  std::equal(site.replacement.begin(), site.replacement.begin() + 3, kActivityRegisterOriginal.begin());
        }
        t.check(reg && !old, "scrasm-v31", "activity registration site 2DD995");
        const std::vector<uint8_t> push0 = {0xDD, 0x0B}, push1 = {0x1A, 0x90}, push4 = {0xD1, 0x1C};
        const std::vector<uint8_t> lucia = {0x3E, 0x71, 0x1F, 0xA6}, jason = {0xC1, 0x4F, 0x50, 0x75};
        t.check(builderFlagBytes(true) == push0 && builderFlagBytes(false) == push1, "scrasm-v31", "builder flag bytes");
        t.check(kBuilderReplayFlag.original == push1 && kBuilderSandboxFlag.original == push1 &&
                    kBuilderReplayFlag.offset == 0x68198A && kBuilderSandboxFlag.offset == 0x681920,
                "scrasm-v31", "builder sites");
        t.check(mainStartModeBytes(true) == push4 && mainStartModeBytes(false) == kMainStartModeCmp.original,
                "scrasm-v31", "main start mode bytes");
        t.check(mainStartCharBytes(kCharLucia) == lucia && mainStartCharBytes(kCharLucia) == kMainStartCharOperand.original &&
                    mainStartCharBytes(kCharJason) == jason,
                "scrasm-v31", "main start character operand");
        t.check(resolveCharacter(kCharChoiceAuto, kCharChoiceAuto) == 0 &&
                    resolveCharacter(kCharChoiceAuto, kCharChoiceLucia) == kCharLucia &&
                    resolveCharacter(kCharChoiceAuto, kCharChoiceJason) == kCharJason &&
                    resolveCharacter(kCharChoiceLucia, kCharChoiceJason) == kCharLucia &&
                    resolveCharacter(kCharChoiceJason, kCharChoiceLucia) == kCharJason &&
                    resolveCharacter(7, 9) == 0,
                "scrasm-v31", "resolveCharacter");
        size_t n = 0;
        t.check(!deardiary_loadout::presetWeapons(0, &n) && n == 0 && deardiary_loadout::presetWeapons(2, &n) && n == 6 &&
                    deardiary_loadout::presetWeapons(1, &n) && n == 2 && !deardiary_loadout::presetWeapons(9, &n) &&
                    std::strcmp(deardiary_loadout::presetName(3), "Arsenale") == 0 &&
                    std::strcmp(deardiary_loadout::presetName(200), "?") == 0,
                "loadout", "preset table");
    }

    if (t.failures == 0) return true;
    cpLog("checkpoint splicer self-tests: %d failure(s)", t.failures);
    return false;
}

#ifndef DEARDIARY_CP_SPLICER_ONLY

namespace {

// =============================================================================================
// Runtime (Windows / game) part
// =============================================================================================

struct LaunchArgs {
    uint32_t kind;
    uint32_t pad04;
    uint64_t context;
    uintptr_t* payload;
    uint64_t count;
};

using LaunchByHashFn = uint32_t (DD_GAMEABI*)(uint32_t scriptHash, LaunchArgs* args);

struct LaunchNotice {
    uint64_t seq = 0;
    uint32_t scriptHash = 0;
    uint32_t tid = 0;
    uint32_t initialCp = 0;
    bool isStoryService = false;
    uint64_t tickMs = 0;
    bool restored = false;          // launch carried the armed checkpoint (spliced)
    bool hasArmedTrigger = false;   // armed trigger position known (restored launches only)
    float tx = 0.f, ty = 0.f, tz = 0.f, theading = 0.f;
};

struct PosSample {
    bool valid = false;
    float x = 0.f, y = 0.f, z = 0.f, heading = 0.f;
    uint64_t tickMs = 0;
    float speed = 0.f;       // m/s estimated from the previous sample of the same segment
    uint32_t segment = 0;    // continuity segment (bumped on teleports / loading)
    bool edge = false;       // taken just before gameplay camera was lost (fade / scripted cam)
};

// Freeroam trigger-position ring
constexpr size_t kRingSize = 32;
constexpr uint64_t kRingIntervalMs = 300;          // 32 * 300 ms ~= 9.6 s of history
constexpr uint64_t kStableGameplayMs = 600;        // real gameplay must last this long before sampling
constexpr uint64_t kTriggerMaxAgeMs = 9000;        // ignore samples older than this vs. launch time
constexpr uint64_t kEdgeGuardMs = 350;             // samples this close to a camera loss are "edge"
constexpr uint64_t kLongGapMs = 2500;              // non-gameplay span long enough to be a load / cutscene
constexpr uint64_t kDeferredTriggerWindowMs = 8000;
constexpr float kVehicleSpeedMs = 6.f;             // above this the player is driving / riding
constexpr float kMaxTravelSpeedMs = 120.f;         // faster than this between samples = teleport
constexpr float kTeleportSlackM = 30.f;
constexpr float kSamePlaceM = 25.f;

// MissionController GC descriptor cache
constexpr size_t kMaxDescHits = 4;
struct DescriptorCache {
    uint32_t tid = 0;
    uint32_t scriptHash = 0;
    size_t count = 0;
    uintptr_t addr[kMaxDescHits] = {};
    bool frozen[kMaxDescHits] = {};  // the mission moved past the restored checkpoint: never written again
};

SRWLOCK g_cpLock = SRWLOCK_INIT;
// Serialises installLaunchHook / uninstallLaunchHook / installTerminateVeto (any thread; never held while
// g_cpLock or g_replayPatchLock is taken, and no game function is called under it).
SRWLOCK g_hookLock = SRWLOCK_INIT;
uintptr_t g_cpBase = 0;
LaunchByHashFn g_origLaunchByHash = nullptr;
std::atomic<bool> g_cpHookInstalled{false};

ArmedSpec g_armed;
bool g_justDisarmedOnInject = false;
LaunchNotice g_launchNotice;
uint64_t g_launchSeqGen = 0;

// Native Mission Replay: launches of the replayed mission seen by the interceptor
std::atomic<uint32_t> g_replayWatchScript{0};
std::atomic<uint32_t> g_replayActivity{0};
std::atomic<uint32_t> g_replaySeenTid{0};
std::atomic<bool> g_replaySeenSpliced{false};
// Opened by the main relaunch (save reload of the replay) or by kBridgeActivity once a replay request is
// posted: until then a launch of the watched mission (hub retry before the reload) is neither reported to
// tickReplayLaunch nor spliced, so the armed checkpoint is not consumed on the instance about to die.
std::atomic<bool> g_replayLaunchGate{false};
// ScriptThreadStart redirect (mainLaunchThunk)
uintptr_t g_mainLaunchBase = 0;
std::atomic<int> g_mainLaunchRedirect{0};  // 0 not tried, 1 installed, -1 unavailable

// v3.1 mode of the native request in flight / of the activity it started.
// Written by tickReplayLaunch when it posts the request; kept for the whole session of that activity (the
// ready / suspend exemptions of the bridge depend on it), replaced by the next request.
std::atomic<bool> g_requestStory{false};        // Story Resume (0xECF98670 = false)
std::atomic<uint32_t> g_requestChar{0};         // character forced by the request (0 = none)
std::atomic<bool> g_replayRunnerSeen{false};    // the revived receiver handed this request to the runner
std::atomic<bool> g_storyMissionDone{false};      // see setStoryMissionDone
std::atomic<uint64_t> g_storyRuleFalseMs{0};    // Story Resume: first time the activation rule said no
std::atomic<uint32_t> g_storyAdopted{0};             // Story Resume: mission activity already open, taken over
std::atomic<uint32_t> g_storyPreflightSeen{0};       // Story Resume: preflights of func_2dce66 seen for the request
// Replay with a forced character: character to write into the main init at the next main start.
std::atomic<uint32_t> g_mainCharArmed{0};
// Cached for getRuntimeInfo (refreshed by pollOnScriptFiber, script fiber).
std::atomic<uint32_t> g_playerChar{0};
// Run settings of the last spliced launch (under g_cpLock): applied once its checkpoint is confirmed.
uint8_t g_lastRestoredLoadout = 0;
uint32_t g_lastRestoredChar = 0;
bool g_lastRestoredStory = false;

void openReplayLaunchGate(const char* why) {
    if (g_replayWatchScript.load(std::memory_order_acquire) != 0 &&
        !g_replayLaunchGate.exchange(true, std::memory_order_acq_rel)) {
        cpLog("native replay: launch gate open (%s)", why);
    }
}

// Post-restore tracking & MissionController GC descriptor sync state
uint32_t g_lastRestoredMission = 0;
uint32_t g_lastRestoredCp = 0;
int32_t g_lastRestoredOrd = 0;
uint32_t g_lastRestoredTid = 0;
uint32_t g_lastRestoredLaunchCp = 0;  // 0x6894 checkpoint the restored launch carried before the splice
int g_needGcSyncRemaining = 0;
uint64_t g_lastGcSyncMs = 0;
uint32_t g_pendingRestoreConfirmMission = 0;
uint32_t g_pendingRestoreConfirmCp = 0;
DescriptorCache g_descCache;  // script fiber only

// Script-fiber mission & checkpoint tracker state
uint64_t g_seenLaunchSeq = 0;
uint32_t g_activeMission = 0;
uint32_t g_activeTid = 0;
uint64_t g_missionGraceUntilMs = 0;
uint64_t g_lastMidMissionScanMs = 0;
uint64_t g_restoreNoticeMs = 0;   // launch time of the last restored launch (stale-checkpoint guard)

uint32_t g_staleCpA = 0;
uint32_t g_staleTickA = 0;
uint32_t g_staleCpG = 0;

uint32_t g_liveCp = 0;
int32_t g_cpOrd = 0;
std::string g_liveScene;
uint32_t g_lastEmittedCp = 0;
uint32_t g_candCp = 0;
uint64_t g_candSinceMs = 0;

// Trigger-position capture state (script fiber only, except g_missionTriggerPos under g_cpLock)
PosSample g_ring[kRingSize] = {};
size_t g_ringHead = 0;
uint64_t g_lastRingSampleMs = 0;
PosSample g_lastRingSample;
uint32_t g_posSegment = 1;
uint64_t g_realSinceMs = 0;      // start of the current continuous real-gameplay run (0 = none)
uint64_t g_lastRealMs = 0;       // last poll seen in real gameplay
uint64_t g_lastGapStartMs = 0;   // last long non-gameplay span [start, end)
uint64_t g_lastGapEndMs = 0;
bool g_triggerDeferred = false;
uint32_t g_triggerDeferredMission = 0;
uint64_t g_triggerDeferredUntilMs = 0;
PosSample g_triggerTentative;
PosSample g_missionTriggerPos;

// ---- Guarded memory access ------------------------------------------------------------------

bool cpReadable(uintptr_t address, size_t size) {
    if (address < 0x10000 || size == 0 || address + size < address) return false;
#ifdef DEARDIARY_PENGVIN
    return ddp::readable(address, size);
#else
    for (uintptr_t end = address + size; address < end;) {
        MEMORY_BASIC_INFORMATION region{};
        if (!VirtualQuery(reinterpret_cast<const void*>(address), &region, sizeof(region)) ||
            region.State != MEM_COMMIT || (region.Protect & (PAGE_NOACCESS | PAGE_GUARD)) != 0) {
            return false;
        }
        const uintptr_t next = reinterpret_cast<uintptr_t>(region.BaseAddress) + region.RegionSize;
        if (next <= address) return false;
        address = next;
    }
    return true;
#endif
}

bool cpWritable(uintptr_t address, size_t size) {
    if (address < 0x10000 || size == 0 || address + size < address) return false;
    constexpr DWORD kWriteMask = PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
    for (uintptr_t end = address + size; address < end;) {
        MEMORY_BASIC_INFORMATION region{};
        if (!VirtualQuery(reinterpret_cast<const void*>(address), &region, sizeof(region)) ||
            region.State != MEM_COMMIT || (region.Protect & (PAGE_NOACCESS | PAGE_GUARD)) != 0 ||
            (region.Protect & kWriteMask) == 0) {
            return false;
        }
        const uintptr_t next = reinterpret_cast<uintptr_t>(region.BaseAddress) + region.RegionSize;
        if (next <= address) return false;
        address = next;
    }
    return true;
}

template <typename T>
T cpRead(uintptr_t address) {
    T value{};
    if (cpReadable(address, sizeof(value))) {
        DD_TRY {
            std::memcpy(&value, reinterpret_cast<const void*>(address), sizeof(value));
        } DD_EXCEPT {
            value = T{};
        }
    }
    return value;
}

// POD-only SEH copy (callers holding C++ objects cannot host __try themselves).
bool sehCopy(void* dst, const void* src, size_t n) {
    DD_TRY {
        std::memcpy(dst, src, n);
    } DD_EXCEPT {
        return false;
    }
    return true;
}

// ---- Code stubs & rel32 call sites ---------------------------------------------------------------
// Stub layout: jmp [rip+2] ; int3 int3 ; u64 target @+8 (8-aligned: retargeted with one locked store).
// Stubs written by older builds used jmp [rip+0] with the target @+6 (still inside the first cache line
// of the page-aligned stub, so a locked exchange is atomic there too).
constexpr size_t kStubSize = 16;
constexpr size_t kStubTargetOff = 8;
constexpr size_t kLegacyStubTargetOff = 6;

void writeJmpStub(uint8_t* stub, const void* target) {
    static const uint8_t kJmp[] = {0xFF, 0x25, 0x02, 0x00, 0x00, 0x00, 0xCC, 0xCC};
    const uint64_t t = reinterpret_cast<uint64_t>(target);
    std::memcpy(stub, kJmp, sizeof(kJmp));
    std::memcpy(stub + kStubTargetOff, &t, sizeof(t));
    FlushInstructionCache(GetCurrentProcess(), stub, kStubSize);
}

// Offset of the jump target inside a stub (0 = not a stub of ours).
size_t jmpStubTargetOff(uintptr_t stub) {
    static const uint8_t kJmp[] = {0xFF, 0x25, 0x02, 0x00, 0x00, 0x00, 0xCC, 0xCC};
    static const uint8_t kLegacyJmp[] = {0xFF, 0x25, 0x00, 0x00, 0x00, 0x00};
    if (!stub || (stub & 0xFFF) != 0 || !cpReadable(stub, kStubSize)) return 0;
    if (std::memcmp(reinterpret_cast<const void*>(stub), kJmp, sizeof(kJmp)) == 0) return kStubTargetOff;
    if (std::memcmp(reinterpret_cast<const void*>(stub), kLegacyJmp, sizeof(kLegacyJmp)) == 0) return kLegacyStubTargetOff;
    return 0;
}

uint64_t jmpStubTarget(uintptr_t stub) {
    const size_t off = jmpStubTargetOff(stub);
    return off ? cpRead<uint64_t>(stub + off) : 0;
}

// Atomically points an existing stub at `target` (a thread may be jumping through it right now).
bool retargetJmpStub(uintptr_t stub, uint64_t target) {
    const size_t off = jmpStubTargetOff(stub);
    if (!off || !cpWritable(stub + off, sizeof(uint64_t))) return false;
    DD_TRY {
        InterlockedExchange64(reinterpret_cast<volatile LONG64*>(stub + off), static_cast<LONG64>(target));
    } DD_EXCEPT {
        return false;
    }
    FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(stub), kStubSize);
    return true;
}

// Swaps the rel32 of `call rel32` at `call` from `expected` to `desired` (one locked store, never across a
// cache line). Fails without writing when the site does not hold `expected`.
bool swapCallRel32(uintptr_t call, int32_t expected, int32_t desired) {
    if (!call || ((call + 1) & 63) > 60 || cpRead<uint8_t>(call) != 0xE8) return false;
    void* const relAt = reinterpret_cast<void*>(call + 1);
    DWORD old = 0, tmp = 0;
    if (!VirtualProtect(relAt, 4, PAGE_EXECUTE_READWRITE, &old)) return false;
    bool ok = false;
    DD_TRY {
        ok = InterlockedCompareExchange(static_cast<volatile LONG*>(relAt), LONG(desired), LONG(expected)) == LONG(expected);
    } DD_EXCEPT {
        ok = false;
    }
    VirtualProtect(relAt, 4, old, &tmp);
    FlushInstructionCache(GetCurrentProcess(), relAt, 4);
    return ok;
}

// A redirected `call rel32` of the game (restored by uninstallLaunchHook).
struct CallRedirect {
    uintptr_t call = 0;       // address of the E8 opcode
    int32_t origRel = 0;
    int32_t patchedRel = 0;
    uintptr_t stub = 0;       // near stub the patched call reaches
    uint64_t origTarget = 0;  // game function the original call reached
    bool patched = false;
};

// Undoes a redirect: original rel32 back (only if it still holds ours), then the stub jumps straight to
// the game function, so a thread that already read the patched rel32 never enters this module.
void restoreCallRedirect(CallRedirect& r, const char* name) {
    if (!r.patched) return;
    const bool relOk = swapCallRel32(r.call, r.patchedRel, r.origRel);
    const bool stubOk = r.stub && r.origTarget && retargetJmpStub(r.stub, r.origTarget);
    cpLog("%s: call at %p %s, stub %p %s", name, reinterpret_cast<void*>(r.call),
          relOk ? "restored" : "NOT restored (site changed)", reinterpret_cast<void*>(r.stub),
          stubOk ? "now jumps to the game function" : "not retargeted");
    r.patched = false;
}

// ---- Module pin (hot reload safety) -------------------------------------------------------------
std::atomic<bool> g_bytecodeTouched{false};  // script bytecode references this module (bridge native)
std::atomic<int> g_modulePinned{0};          // 1 pinned, 0 not yet

void DD_GAMEABI bridgeNative(uintptr_t* ctx);

// Pins this module for the process lifetime: FreeLibrary (Kerosene Insert reload) can no longer unmap code
// that script bytecode still calls.
bool pinSelfModule(const char* why) {
    if (g_modulePinned.load(std::memory_order_acquire) == 1) return true;
    HMODULE self = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                            reinterpret_cast<LPCWSTR>(&bridgeNative), &self)) {
        static std::atomic<bool> s_logged{false};
        if (!s_logged.exchange(true)) {
            cpLog("module pin FAILED (%s, error %lu): bytecode patch not applied (retried later)", why,
                  (unsigned long)GetLastError());
        }
        return false;
    }
    if (g_modulePinned.exchange(1, std::memory_order_acq_rel) == 0) {
        cpLog("module %p pinned (%s): a Kerosene hot reload keeps this instance mapped", static_cast<void*>(self), why);
    }
    return true;
}

bool isFreeroamSystemScript(uint32_t h) {
    switch (h) {
    case 0x5B5EEFFEu:  // main supervisor
    case 0x8A6A62BFu:  // waypoint-recording movement helper (hub service, not a mission)
    case 0x4A56CFFEu:  // area pre-trigger of the Check Out motel
    case 0x074C5C69u:  // freeroam ambient core
    case 0x4F929213u:  // freeroam world manager
    case 0x71BD9CF7u:  // ambient region scripts
    case 0xC66560E7u:  // ambient helper script
    case 0x2F44071Au:  // ambient region script (Port Gellhorn)
        return true;
    default:
        return false;
    }
}

// ---- GC byte-array wrapper (launch payload) ---------------------------------------------------

// The game's TLS block on the calling thread (0 = not one of the game's threads).
#ifdef DEARDIARY_PENGVIN
uintptr_t gameTls() { return ddp::gameTls(); }
#else
// The loader gives the game a TLS slot that differs between installs (5, 16 and 33 seen), so it is searched, never
// assumed: the slot whose block holds the script context (object with its vtable inside the game image) and a valid
// temporary-root index. It is the same for every thread of the process, so it is kept once found.
std::atomic<int> g_tlsSlot{-1};

uintptr_t tlsBlockAt(int slot) {
    const uintptr_t entry = __readgsqword(0x58) + uintptr_t(slot) * sizeof(uintptr_t);
    return cpReadable(entry, sizeof(uintptr_t)) ? cpRead<uintptr_t>(entry) : 0;
}

bool isGameTlsBlock(uintptr_t blk) {
    constexpr int32_t tableCount = int32_t((kTemporaryRootsEndRva - kTemporaryRootsRva) / kTemporaryRootsStride);
    const auto inRdata = [](uintptr_t a) { return a > g_cpBase && a - g_cpBase < kTemporaryRootsEndRva; };
    if (!g_cpBase || !blk || !cpReadable(blk + kLarpTlsRootIndexOff, 0x28)) return false;
    const int32_t index = cpRead<int32_t>(blk + kLarpTlsRootIndexOff);
    if (index < 0 || index >= tableCount) return false;
    const uintptr_t ctx = cpRead<uintptr_t>(blk + kLarpTlsScriptContextOff);
    if (!ctx || !cpReadable(ctx, sizeof(uintptr_t))) return false;
    const uintptr_t vt = cpRead<uintptr_t>(ctx);
    return inRdata(vt) && cpReadable(vt + 0x20, sizeof(uintptr_t)) && inRdata(cpRead<uintptr_t>(vt + 0x20));
}

uintptr_t gameTls() {
    int slot = g_tlsSlot.load(std::memory_order_acquire);
    if (slot < 0) {
        for (int k = 0; k < 128 && slot < 0; ++k) {
            if (isGameTlsBlock(tlsBlockAt(k))) slot = k;
        }
        if (slot < 0) return 0;
        g_tlsSlot.store(slot, std::memory_order_release);
        cpLog("game TLS slot: %d", slot);
    }
    return tlsBlockAt(slot);
}
#endif

uintptr_t rootTable(uintptr_t base) {
    const uintptr_t tls = gameTls();
    if (!cpReadable(tls + kLarpTlsRootIndexOff, sizeof(int32_t))) return 0;
    const int32_t index = cpRead<int32_t>(tls + kLarpTlsRootIndexOff);
    constexpr int32_t tableCount = int32_t((kTemporaryRootsEndRva - kTemporaryRootsRva) / kTemporaryRootsStride);
    if (index < 0 || index >= tableCount) return 0;
    return base + kTemporaryRootsRva + uintptr_t(index) * kTemporaryRootsStride;
}

// Object held by slot `pinIndex` of a temporary-root table (0 = out of range / unreadable).
uintptr_t pinnedObjectIn(uintptr_t table, int32_t pinIndex) {
    if (!table || pinIndex < 0) return 0;
    const int32_t capacity = cpRead<int32_t>(table + kTemporaryRootsCapacityOff);
    if (pinIndex >= capacity) return 0;
    const uintptr_t slots = cpRead<uintptr_t>(table + kTemporaryRootsSlotsOff);
    return slots ? cpRead<uintptr_t>(slots + sizeof(uintptr_t) * uintptr_t(pinIndex)) : 0;
}

uintptr_t resolvePinned(uintptr_t base, int32_t pinIndex) {
    return pinnedObjectIn(rootTable(base), pinIndex);
}

bool readWrapperBytes(uintptr_t base, uintptr_t wrapper, std::vector<uint8_t>& outBytes, uintptr_t* outArray = nullptr) {
    outBytes.clear();
    if (!cpReadable(wrapper, 0x28)) return false;
    if (cpRead<uintptr_t>(wrapper) != base + kWrapperTypeRva ||
        cpRead<uintptr_t>(wrapper + 8) != base + kWrapperVtableRva) {
        return false;
    }
    const uintptr_t array = cpRead<uintptr_t>(wrapper + 0x20);
    if (!cpReadable(array, 0x28)) return false;
    if (cpRead<uintptr_t>(array) != base + kArrayTypeRva ||
        cpRead<uintptr_t>(array + 0x20) != base + kByteTypeRva) {
        return false;
    }
    const uint32_t count = cpRead<uint32_t>(array + 8);
    const uint32_t cap = cpRead<uint32_t>(array + 12);
    if (count > 16384 || count > cap || (count != 0 && !cpReadable(array + 0x28, count))) return false;
    if (outArray) *outArray = array;
    outBytes.assign(reinterpret_cast<const uint8_t*>(array + 0x28),
                    reinterpret_cast<const uint8_t*>(array + 0x28) + count);
    return true;
}

// ---- Launch interceptor -----------------------------------------------------------------------

// 0x0FAC id of the story service (kStoryActorServiceHash) in this session, from the last story launch.
std::atomic<uint32_t> g_sessionServiceId{0};

// Hub relaunch redirect (direct start from freeroam): the story hub relaunches a terminated activity
// script (8A6A62BF, 4F929213, ...) within ~1-3 s. That relaunch is redirected to the armed mission: the
// hub's own args wrapper (kept alive by its launcher) carries the envelope, the 0x0FAC entry is pointed
// at the story service and the armed 0x6894 checkpoint is spliced in. A synthetic wrapper launched from
// C++ instead crashes the mission (no hub-owned arguments / instance).
struct LaunchHijack {
    bool active = false;
    uint32_t from = 0;   // activity script whose relaunch is redirected
    uint32_t to = 0;     // armed mission
    uint32_t tid = 0;    // result (set by the interceptor)
    bool done = false;
    bool rolledBack = false;  // redirect undone: no checkpoint splice, the activity relaunched unchanged
};
LaunchHijack g_hijack;  // under g_cpLock

// ---- Hub kill veto (Recipe 1A, the design notes §5.1) -----------------------
// The redirected mission runs in the hub instance of the donor activity (8A6A62BF), which is bound
// to an area around the motel. When the mission's checkpoint restore teleports the player out of that
// area, the hub closes the donor activity and its launcher stops the donor's tid, which is now the
// mission: gracefully with _REQUEST_THREAD_EXIT (08D17348::func_4b6cd1 / func_4b700c; the framework
// sees IS_THREAD_EXIT_REQUESTED and ends the mission itself) or hard with TERMINATE_THREAD
// (func_4b7345). The veto drops both natives on the redirected tid when another script thread calls
// them while the mission is alive. TERMINATE_THIS_THREAD, a script stopping itself and our own kills
// (terminateScriptThread) pass. Only the `call impl` inside each native handler is redirected, so
// engine-internal thread kills never reach the hooks.
// E2E (build 1794606036, 2026-12-16): no script ever sent either native to a redirected mission; a
// far checkpoint restore still ends the mission, which stops itself (scheduler state 4). The veto is
// inert in that case; the fallback re-arm below covers it.
struct KillVeto {
    uint32_t tid = 0;          // redirected mission thread (0 = no veto)
    uint32_t script = 0;
    uint32_t vetoed[2] = {};   // dropped calls per native (VetoNative)
    int32_t pinIdx = -1;       // temporary root keeping the hub's args wrapper alive for the mission
    uintptr_t pinTable = 0;    // temporary-root table the pin lives in (thread that pinned)
    uintptr_t pinObj = 0;      // object the pin slot held when it was taken (checked before removing)
};
KillVeto g_veto;  // under g_cpLock
// OS thread id running terminateScriptThread (our own kills), 0 = none. Per thread: a kill issued by
// another thread at the same moment must still be vetoed. (No thread_local: no implicit TLS in the module.)
std::atomic<DWORD> g_killBypassTid{0};
std::atomic<int> g_vetoHookState{0}; // 0 not tried, 1 installed, -1 unavailable
using ThreadImplFn = void (DD_GAMEABI*)(uint32_t);
enum VetoNative { kVetoTerminate = 0, kVetoRequestExit = 1 };
const char* const kVetoNativeName[2] = {"TERMINATE_THREAD", "_REQUEST_THREAD_EXIT"};
ThreadImplFn g_vetoImpl[2] = {nullptr, nullptr};
CallRedirect g_vetoRedirect[2];   // under g_hookLock

uint32_t threadScriptHash(uintptr_t base, uint32_t tid);
uint32_t currentScriptThreadId(uintptr_t base);

// Body of both hooked `call impl` sites (script lock held by the native handler).
void vetoOrForward(int which, uint32_t victim) {
    const uintptr_t base = g_cpBase;
    bool veto = false, watched = false;
    uint32_t script = 0, count = 0, caller = 0;
    const bool bypass = g_killBypassTid.load(std::memory_order_acquire) == GetCurrentThreadId();
    AcquireSRWLockExclusive(&g_cpLock);
    if (g_veto.tid != 0 && victim == g_veto.tid) {
        watched = true;
        script = g_veto.script;
        if (!bypass) {
            caller = currentScriptThreadId(base);
            // caller 0 = unknown (signature check failed): never veto blind, it could be the mission's own
            // TERMINATE_THREAD(self) and the mission could then never end.
            if (caller != 0 && caller != victim) {
                veto = true;
                count = ++g_veto.vetoed[which];
            }
        }
    }
    ReleaseSRWLockExclusive(&g_cpLock);
    // The launcher may repeat its request every frame: log the first ones, then every 100th.
    if (watched && (!veto || count <= 3 || count % 100 == 0)) {
        const uint32_t callerScript = caller ? threadScriptHash(base, caller) : 0;
        if (veto) {
            cpLog("veto %s(%u) on redirected mission %08X: caller tid=%u script=%08X (veto #%u)", kVetoNativeName[which],
                  victim, script, caller, callerScript, count);
        } else {
            cpLog("%s(%u) on redirected mission %08X allowed (%s, caller tid=%u script=%08X)", kVetoNativeName[which],
                  victim, script, bypass ? "Dear Diary" : caller == 0 ? "caller unknown" : "self", caller,
                  callerScript);
        }
    }
    if (!veto && g_vetoImpl[which]) g_vetoImpl[which](victim);
}

void DD_GAMEABI onTerminateThreadImpl(uint32_t victim) { vetoOrForward(kVetoTerminate, victim); }
void DD_GAMEABI onRequestThreadExitImpl(uint32_t victim) { vetoOrForward(kVetoRequestExit, victim); }


// Releases the wrapper pin of the veto (any thread: the pin is removed from the table it was taken in).
// The slot is removed only while it still holds exactly the object pinned: if the game recycled the
// index for another object, removing it would unroot a live object (use-after-free once the GC runs).
// A recycled slot is left alone (the wrapper simply stays rooted until the table is reset).
void releaseVetoPin(uintptr_t base, KillVeto& v) {
    static const uint8_t kRemoveSig[] = {0x85, 0xD2, 0x78, 0x7B, 0x39, 0x51, 0x04, 0x7E, 0x76};
    if (v.pinIdx >= 0 && v.pinTable && v.pinObj && base) {
        const uintptr_t held = pinnedObjectIn(v.pinTable, v.pinIdx);
        if (held != v.pinObj) {
            cpLog("args pin %d not released: the slot now holds %llX instead of %llX (recycled by the game)", v.pinIdx,
                  (unsigned long long)held, (unsigned long long)v.pinObj);
        } else if (cpReadable(base + kTempRootRemoveRva, sizeof(kRemoveSig)) &&
                   std::memcmp(reinterpret_cast<const void*>(base + kTempRootRemoveRva), kRemoveSig,
                               sizeof(kRemoveSig)) == 0) {
            using RemoveFn = void (DD_GAMEABI*)(uintptr_t, int32_t);
            reinterpret_cast<RemoveFn>(base + kTempRootRemoveRva)(v.pinTable, v.pinIdx);
        }
    }
    v.pinIdx = -1;
    v.pinTable = 0;
    v.pinObj = 0;
}

// Rewrites the {id, service hash} of the 0x0FAC ServiceId entry in place.
bool patchServiceId(std::vector<uint8_t>& bytes, uint32_t id, uint32_t serviceHash) {
    for (size_t i = 0; i + 16 <= bytes.size(); ++i) {
        if (readLe<uint64_t>(bytes.data() + i) == 0x08D1734800000FACull) {
            writeLe<uint32_t>(bytes.data() + i + 8, id);
            writeLe<uint32_t>(bytes.data() + i + 12, serviceHash);
            return true;
        }
    }
    return false;
}

// ---- Mission Replay revival ------------------------------
//
// Rockstar removed the only line that created the hub class 1182 (17CA1D94 entry 0x049E, receiver of the
// "Replay mission" request on UI channel 0x14B6FFAA). Its code, the replay service it uses (08D17348::4861,
// created and registered by the main init) and the whole replay chain are still in the programs. The
// patch (include/dear_diary_scrasm.h) writes the missing factory and a dialog-less confirmation over the
// dead body of the replay dialog func_049c6a, and makes the main init call that factory right after it
// registered the replay service. It must be in place before the main init (5B5EEFFE::func_04bc06) runs:
// it is applied when the interceptor sees the main being launched (boot, save load, replay reload).
// The bytecode reports progress through a native written by Dear Diary (bridgeNative).

uint32_t scriptResourceIndex(uintptr_t base, uint32_t script);
bool scriptProgramLoaded(uintptr_t base, uint32_t index, uint32_t script);

std::atomic<int> g_replayPatchState{0};      // 0 not applied yet, 1 applied, -1 refused (bytes differ)
SRWLOCK g_replayPatchLock = SRWLOCK_INIT;
uint32_t g_bridgeRva = 0;                     // RVA of the bridge native stub (under g_replayPatchLock)
constexpr uint32_t kBridgeCodes = 11;
std::atomic<uint32_t> g_bridgeCount[kBridgeCodes] = {};   // events per deardiary_scrasm::BridgeCode
std::atomic<uint64_t> g_bridgeValue[kBridgeCodes] = {};   // last value per code

// Activities whose activation rule said no (they wait for event 5, see kActivityStartEvent). Script thread only;
// cleared when a new session's main init runs.
std::set<uint32_t> g_ruleWaiting;
bool setStartEventFix(uintptr_t base, int event, const char* why);
int activityState(uintptr_t base, uint32_t handle);

// Called on the hub's script thread with {value, code}. Only the two predicates
// request a return slot. All other calls report progress to the script fiber.
void DD_GAMEABI bridgeNative(uintptr_t* ctx) {
    const uint64_t* a = ctx ? reinterpret_cast<const uint64_t*>(ctx[0]) : nullptr;
    if (!a) return;
    const uint64_t value = a[0];
    const uint32_t code = static_cast<uint32_t>(a[1]);
    if (code == deardiary_scrasm::kBridgePreflight) {
        // func_231b10: launch preflight of func_2dce66. The result is
        // returned unchanged; for the pending Story Resume request it marks the launch by func_2dce66, the only
        // window in which kBridgeAdopt may hand back an activity already open.
        if (g_requestStory.load(std::memory_order_acquire) && g_replayWatchScript.load() != 0 &&
            g_replayRunnerSeen.load(std::memory_order_acquire) && g_replayActivity.load() == 0)
            g_storyPreflightSeen.fetch_add(1, std::memory_order_acq_rel);
        if (ctx[1]) *reinterpret_cast<uint64_t*>(ctx[1]) = value != 0;
        return;
    }
    if (code == deardiary_scrasm::kBridgeAdopt) {
        // func_1d4110: an activity of the same definition is already open (0x21B255C247FD2A6A). Vanilla
        // refuses with a null handle. In the live story that activity is the story's own instance of the
        // mission: for the pending Story Resume request the hub
        // launches that instance instead of closing the request (status 3 -> reload of the latest save).
        uint64_t handle = 0;
        if (uint32_t(value) && g_requestStory.load(std::memory_order_acquire) && g_replayWatchScript.load() != 0 &&
            g_replayRunnerSeen.load(std::memory_order_acquire) && g_replayActivity.load() == 0 &&
            g_storyPreflightSeen.load(std::memory_order_acquire) != 0) {
            handle = uint32_t(value);
            g_storyAdopted.store(uint32_t(value));
            const int state = activityState(g_cpBase, uint32_t(value));
            const bool waiting = state != 1 && g_ruleWaiting.count(uint32_t(value)) != 0;
            cpLog("story resume: mission activity %08X already open in the story, launching it (state %d%s)", uint32_t(value),
                  state, waiting ? ", waits on its activation rule" : "");
            if (state == 1) {
                setStartEventFix(g_cpBase, 6, "activity already ready");
            } else if (waiting) {
                g_storyRuleFalseMs.store(GetTickCount64(), std::memory_order_release);
                cpLog("story resume: activity %08X not ready (activation rule false, not overridden)", uint32_t(value));
            }
        }
        if (ctx[1]) *reinterpret_cast<uint64_t*>(ctx[1]) = handle;
        return;
    }
    if (code == deardiary_scrasm::kBridgeReady || code == deardiary_scrasm::kBridgeMission) {
        if (code == deardiary_scrasm::kBridgeReady && uint32_t(value)) g_ruleWaiting.insert(uint32_t(value));
        const uint32_t activity = g_replayActivity.load();
        const uint32_t expected = code == deardiary_scrasm::kBridgeReady ? activity : g_replayWatchScript.load();
        bool match = activity && expected && uint32_t(value) == expected;
        if (match && code == deardiary_scrasm::kBridgeReady && g_requestStory.load(std::memory_order_acquire)) {
            // Story Resume: the activation rule 898283EB is not overridden (it would write a progression the
            // story does not allow into the real save). The bytecode asks only when the rule said no.
            match = false;
            uint64_t expectedMs = 0;
            if (g_storyRuleFalseMs.compare_exchange_strong(expectedMs, GetTickCount64()))
                cpLog("story resume: activity %08X not ready (activation rule false, not overridden)", uint32_t(value));
        }
        if (ctx[1]) *reinterpret_cast<uint64_t*>(ctx[1]) = match;
        if (match && code == deardiary_scrasm::kBridgeMission)
            cpLog("native replay: selecting mission %08X without intro", uint32_t(value));
        return;
    }
    if (code < kBridgeCodes) {
        g_bridgeValue[code].store(value, std::memory_order_relaxed);
        g_bridgeCount[code].fetch_add(1, std::memory_order_acq_rel);
    }
    switch (code) {
    case deardiary_scrasm::kBridgeActivity: {
        // 2DD995: every activity the hub launches with func_2dce66 passes here (both modes). Only the one
        // started by the pending request is ours:
        //  - Story Resume: no reload, the hub launches it right after the runner got the request;
        //  - Replay: after the reload, i.e. once the main relaunch opened the gate (an activity of the
        //    session about to be reloaded is not the replay). Without the main start redirect the main
        //    relaunch may go unseen: then the first activity after the hand-over is taken (pre-v3.1 rule).
        if (!g_replayWatchScript.load() || uint32_t(value) == 0 || g_replayActivity.load() != 0) break;
        const bool story = g_requestStory.load(std::memory_order_acquire);
        const bool accept = story ? g_replayRunnerSeen.load(std::memory_order_acquire)
                                  : g_replayLaunchGate.load(std::memory_order_acquire) ||
                                        (g_mainLaunchRedirect.load(std::memory_order_acquire) != 1 &&
                                         g_replayRunnerSeen.load(std::memory_order_acquire));
        if (!accept) {
            cpLog("native replay: activity %08X ignored (%s)", uint32_t(value),
                  story ? "request not handed over yet" : "before the replay reload");
            break;
        }
        g_replayActivity.store(uint32_t(value));
        cpLog("native %s: activity %08X registered", story ? "story resume" : "replay", uint32_t(value));
        openReplayLaunchGate(story ? "story resume activity registered" : "replay activity registered");
        break;
    }
    case deardiary_scrasm::kBridgeClassCreated:
        g_ruleWaiting.clear();
        cpLog("native replay: class 1182 revived by the main init (instance %llX)", (unsigned long long)value);
        break;
    case deardiary_scrasm::kBridgeRequestSeen:
        cpLog("native replay: request received on channel %08X, mission id %08X", kReplayRequestChannel,
              uint32_t(value));
        break;
    case deardiary_scrasm::kBridgeLookup:
        cpLog("native replay: content database lookup %s", value ? "found the mission" : "FAILED (unknown id)");
        break;
    case deardiary_scrasm::kBridgeConfirm:
        cpLog("native replay: request confirmed without dialog, starting 08D17348::func_7a9c68");
        break;
    case deardiary_scrasm::kBridgeRunner:
        if (g_replayWatchScript.load()) g_replayRunnerSeen.store(true, std::memory_order_release);
        cpLog("native replay: replay task started (runner result %llX)", (unsigned long long)value);
        break;
    default:
        cpLog("native replay: bridge code %u value %llX", code, (unsigned long long)value);
        break;
    }
}

// Executable page in [base + image size, base + 4 GB): call_native only reaches base + u32.
uint8_t* allocAboveImage(uintptr_t base) {
#ifdef DEARDIARY_PENGVIN
    return ddp::codeTail(kStubSize);  // nothing is free above the image there; any address in it does as well
#else
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    const uint64_t gran = si.dwAllocationGranularity ? si.dwAllocationGranularity : 0x10000;
    for (uint64_t a = (base + kImageSize + gran - 1) & ~(gran - 1); a + 0x1000 < base + 0xFFFF0000ull; a += gran) {
        MEMORY_BASIC_INFORMATION mi;
        if (!VirtualQuery(reinterpret_cast<void*>(a), &mi, sizeof(mi))) continue;
        if (mi.State != MEM_FREE) {
            const uint64_t next = (reinterpret_cast<uint64_t>(mi.BaseAddress) + mi.RegionSize + gran - 1) & ~(gran - 1);
            if (next > a) a = next - gran;
            continue;
        }
        void* p = VirtualAlloc(reinterpret_cast<void*>(a), 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
        if (p) return static_cast<uint8_t*>(p);
    }
    return nullptr;
#endif
}

// Bridge stub (jmp -> bridgeNative), allocated once and never freed.
uint32_t ensureBridgeStub(uintptr_t base) {
    if (g_bridgeRva) return g_bridgeRva;
    uint8_t* stub = allocAboveImage(base);
    if (!stub) return 0;
#ifdef DEARDIARY_PENGVIN
    DWORD old = 0, tmp = 0;
    if (!VirtualProtect(stub, kStubSize, PAGE_EXECUTE_READWRITE, &old)) return 0;
    writeJmpStub(stub, reinterpret_cast<const void*>(&bridgeNative));
    VirtualProtect(stub, kStubSize, old, &tmp);
#else
    writeJmpStub(stub, reinterpret_cast<const void*>(&bridgeNative));
#endif
    g_bridgeRva = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(stub) - base);
    return g_bridgeRva;
}

// Encoded bytecode of a resident program (0 when the script is not in the store).
uintptr_t residentProgramCode(uintptr_t base, uint32_t script, uint32_t expectedSize) {
    const uint32_t index = scriptResourceIndex(base, script);
    if (index == kScriptIndexMask || !scriptProgramLoaded(base, index, script)) return 0;
    const uintptr_t store = base + kScriptStoreRva;
    const uintptr_t slots = cpRead<uintptr_t>(store + kScriptStoreSlotsOff);
    const uint32_t stride = cpRead<uint32_t>(store + kScriptStoreStrideOff);
    const uintptr_t program = cpRead<uintptr_t>(slots + uint64_t(stride) * index);
    if (!program) return 0;
    const uintptr_t code = cpRead<uintptr_t>(program + kScriptProgramCodeOff);
    const uint32_t size = cpRead<uint32_t>(program + kScriptProgramCodeSizeOff);
    return (code && size == expectedSize && cpReadable(code, size)) ? code : 0;
}

bool bytesEqual(uintptr_t at, const uint8_t* bytes, size_t n) {
    if (!cpReadable(at, n)) return false;
    bool same = false;
    DD_TRY {
        same = std::memcmp(reinterpret_cast<const void*>(at), bytes, n) == 0;
    } DD_EXCEPT {
        same = false;
    }
    return same;
}

bool writeBytes(uintptr_t at, const std::vector<uint8_t>& bytes) {
    DWORD old = 0, tmp = 0;
    const bool needProtect = !cpWritable(at, bytes.size());
    if (needProtect && !VirtualProtect(reinterpret_cast<void*>(at), bytes.size(), PAGE_READWRITE, &old)) return false;
    bool ok = true;
    DD_TRY {
        std::memcpy(reinterpret_cast<void*>(at), bytes.data(), bytes.size());
    } DD_EXCEPT {
        ok = false;
    }
    if (needProtect) VirtualProtect(reinterpret_cast<void*>(at), bytes.size(), old, &tmp);
    return ok && bytesEqual(at, bytes.data(), bytes.size());
}

// Patch state of the resident programs for one bridge RVA.
struct ReplaySiteState {
    bool blobDone = false, delegateDone = false, callDone = false, sitesDone = true, sitesValid = true;
    bool allDone() const { return blobDone && delegateDone && callDone && sitesDone; }
};

ReplaySiteState readReplaySiteState(uintptr_t hubCode, uintptr_t mainCode, const deardiary_scrasm::ReplayPatchCode& p) {
    ReplaySiteState st;
    st.blobDone = bytesEqual(hubCode + deardiary_scrasm::kHubBlobOffset, p.hubBlob.data(), p.hubBlob.size());
    st.delegateDone = bytesEqual(hubCode + deardiary_scrasm::kHubDelegateOffset, p.hubDelegate.data(), p.hubDelegate.size());
    st.callDone = bytesEqual(mainCode + deardiary_scrasm::kMainCallOffset, p.mainCall.data(), p.mainCall.size());
    for (const auto& site : p.activitySites) {
        if (bytesEqual(hubCode + site.offset, site.replacement.data(), site.replacement.size())) continue;
        st.sitesDone = false;
        if (!bytesEqual(hubCode + site.offset, site.original.data(), site.original.size())) st.sitesValid = false;
    }
    return st;
}

// Hot reload (Kerosene Insert): a previous instance of this addon may have left its patch in RAM, calling
// its own bridge stub. When the hub blob decodes to a bridge RVA whose full patch matches the programs
// byte for byte and that RVA holds one of our stubs, the stub is retargeted to this instance's
// bridgeNative and the patch is adopted (the old instance was pinned, or is gone and would crash).
// Called under g_replayPatchLock. Returns the adopted bridge RVA (0 = not a patch of ours).
uint32_t adoptForeignReplayPatch(uintptr_t base, uintptr_t hubCode, uintptr_t mainCode, size_t blobSize) {
    std::vector<uint8_t> blob(blobSize);
    const uintptr_t blobAt = hubCode + deardiary_scrasm::kHubBlobOffset;
    if (!cpReadable(blobAt, blobSize) || !sehCopy(blob.data(), reinterpret_cast<const void*>(blobAt), blobSize)) return 0;
    uint32_t rva = 0;
    if (!deardiary_scrasm::bridgeRvaFromHubBlob(blob.data(), blob.size(), rva) || rva == 0 || rva == g_bridgeRva ||
        rva < kImageSize) {
        return 0;
    }
    const deardiary_scrasm::ReplayPatchCode foreign = deardiary_scrasm::buildReplayPatch(rva);
    if (!foreign.ok || foreign.hubBlob != blob) return 0;
    // Delegate / main call: either the foreign patch or the original (checked again by the caller).
    if (!readReplaySiteState(hubCode, mainCode, foreign).sitesValid) return 0;
    const uintptr_t stub = base + rva;
    if (!jmpStubTargetOff(stub)) return 0;
    if (!pinSelfModule("adopting the replay patch of a previous instance")) return 0;
    g_bytecodeTouched.store(true, std::memory_order_release);
    const uint64_t oldTarget = jmpStubTarget(stub);
    if (!retargetJmpStub(stub, reinterpret_cast<uint64_t>(&bridgeNative))) return 0;
    cpLog("native replay patch of a previous Dear Diary instance adopted (hot reload): bridge stub RVA %08X "
          "retargeted %llX -> %p", rva, (unsigned long long)oldTarget, reinterpret_cast<void*>(&bridgeNative));
    return rva;
}

// Applies the replay patch to the resident hub and main programs (idempotent). Call on the script thread
// (VM fiber) or from the main launch thunk only: never from a thread that runs concurrently with the VM.
// - Bytes at a site that are neither the original nor the patch: refused for good (other build).
// - A write that fails: every site written by this call is rolled back to its original bytes and the patch
//   is retried later (no permanent disable). `force` skips the retry back-off (main launch).
// - The module is pinned before the first byte is written (the bytecode then calls into this module).
// Returns true when the patch is in place.
std::atomic<uint64_t> g_replayPatchRetryAtMs{0};
constexpr uint64_t kReplayPatchRetryMs = 5000;

bool applyReplayPatch(uintptr_t base, const char* when, bool force) {
    if (!base || g_replayPatchState.load(std::memory_order_acquire) < 0) return false;
    if (!force && GetTickCount64() < g_replayPatchRetryAtMs.load(std::memory_order_relaxed)) return false;
    // Original encoded bytes of build 1794606036 (checked before writing).
    static const uint8_t kHubDialogSig[] = {0xD6, 0x96, 0xE0, 0x33, 0xA7, 0xB6, 0xFB, 0xFF, 0xAA, 0x6B, 0xA7, 0xB6,
                                            0xA4, 0xB1, 0xB3, 0x4F, 0xA8, 0x6C, 0xD3, 0xC1, 0xA1, 0x60, 0xF6, 0xC2};
    static const uint8_t kHubNextFn[] = {0x37, 0xAB, 0x25};  // enter n:20 of func_049de8
    static const uint8_t kHubDelegateOrig[] = {0x06, 0x16, 0x85, 0x45, 0xFF, 0xC7, 0xC1};  // op_126 -> 1d78fd
    static const uint8_t kMainCallOrig[] = {0xB1, 0xB3, 0xE0, 0xEA, 0x64, 0xE5, 0xC1};     // call s:1 o:5707a6

    AcquireSRWLockExclusive(&g_replayPatchLock);
    bool done = false;
    const char* refuse = nullptr;   // permanent: the programs are not the ones this patch was written for
    const char* retry = nullptr;    // transient: try again later
    const uintptr_t hubCode = residentProgramCode(base, kHubScriptHash, kHubCodeSize);
    const uintptr_t mainCode = residentProgramCode(base, kMainScriptHash, kMainCodeSize);
    uint32_t bridge = (hubCode && mainCode) ? ensureBridgeStub(base) : 0;
    if (hubCode && mainCode && !bridge) retry = "no executable page for the bridge stub";
    if (hubCode && mainCode && bridge) {
        deardiary_scrasm::ReplayPatchCode p = deardiary_scrasm::buildReplayPatch(bridge);
        const uintptr_t blobAt = hubCode + deardiary_scrasm::kHubBlobOffset;
        const uintptr_t delegateAt = hubCode + deardiary_scrasm::kHubDelegateOffset;
        const uintptr_t callAt = mainCode + deardiary_scrasm::kMainCallOffset;
        ReplaySiteState st = readReplaySiteState(hubCode, mainCode, p);
        if (p.ok && !st.blobDone && !bytesEqual(blobAt, kHubDialogSig, sizeof(kHubDialogSig))) {
            const uint32_t adopted = adoptForeignReplayPatch(base, hubCode, mainCode, p.hubBlob.size());
            if (adopted) {
                g_bridgeRva = bridge = adopted;  // our own (unused) stub stays allocated
                p = deardiary_scrasm::buildReplayPatch(bridge);
                st = readReplaySiteState(hubCode, mainCode, p);
            }
        }
        if (!p.ok || p.hubDelegate.size() != sizeof(kHubDelegateOrig) || p.mainCall.size() != sizeof(kMainCallOrig)) {
            refuse = "assembler output out of bounds";
        } else if (!bytesEqual(hubCode + deardiary_scrasm::kHubBlobLimit, kHubNextFn, sizeof(kHubNextFn)) ||
                   (!st.blobDone && !bytesEqual(blobAt, kHubDialogSig, sizeof(kHubDialogSig)))) {
            refuse = "17CA1D94 func_049c6a bytes differ";
        } else if (!st.delegateDone && !bytesEqual(delegateAt, kHubDelegateOrig, sizeof(kHubDelegateOrig))) {
            refuse = "17CA1D94 func_1d798a delegate bytes differ";
        } else if (!st.callDone && !bytesEqual(callAt, kMainCallOrig, sizeof(kMainCallOrig))) {
            refuse = "5B5EEFFE main init call bytes differ";
        } else if (!st.sitesValid) {
            refuse = "17CA1D94 activity validation or readiness bytes differ";
        } else if (st.allDone()) {
            done = true;
            if (!g_bytecodeTouched.exchange(true, std::memory_order_acq_rel)) pinSelfModule("replay patch found in place");
        } else if (!pinSelfModule("native replay bytecode patch")) {
            retry = "module pin failed";
        } else {
            g_bytecodeTouched.store(true, std::memory_order_release);
            // Hub first: the main call must never reach a T1 that is not there yet. Every successful write is
            // recorded so a later failure rolls this call back site by site.
            struct Undo {
                uintptr_t at;
                std::vector<uint8_t> original;
            };
            std::vector<Undo> undo;
            const char* failedSite = nullptr;
            auto put = [&](uintptr_t at, const std::vector<uint8_t>& bytes, const uint8_t* orig, size_t origLen,
                           const char* name) {
                if (failedSite) return;
                if (writeBytes(at, bytes)) {
                    undo.push_back(Undo{at, std::vector<uint8_t>(orig, orig + origLen)});
                } else {
                    failedSite = name;
                    undo.push_back(Undo{at, std::vector<uint8_t>(orig, orig + origLen)});  // may be half written
                }
            };
            if (!st.blobDone) {
                // Snapshot of the dead dialog body (its signature was verified above) for the rollback.
                std::vector<uint8_t> blobOrig(p.hubBlob.size());
                if (sehCopy(blobOrig.data(), reinterpret_cast<const void*>(blobAt), blobOrig.size())) {
                    put(blobAt, p.hubBlob, blobOrig.data(), blobOrig.size(), "hub blob");
                } else {
                    failedSite = "hub blob (unreadable)";
                }
            }
            for (const auto& site : p.activitySites) {
                if (bytesEqual(hubCode + site.offset, site.replacement.data(), site.replacement.size())) continue;
                put(hubCode + site.offset, site.replacement, site.original.data(), site.original.size(), "activity site");
            }
            if (!st.delegateDone) put(delegateAt, p.hubDelegate, kHubDelegateOrig, sizeof(kHubDelegateOrig), "hub delegate");
            if (!st.callDone) put(callAt, p.mainCall, kMainCallOrig, sizeof(kMainCallOrig), "main call");
            done = failedSite == nullptr;
            if (!done) {
                size_t rolledBack = 0;
                for (auto it = undo.rbegin(); it != undo.rend(); ++it) rolledBack += writeBytes(it->at, it->original) ? 1 : 0;
                cpLog("native replay patch: write of the %s FAILED (%s): %zu/%zu site(s) rolled back, retry in %llu ms",
                      failedSite, when, rolledBack, undo.size(), (unsigned long long)kReplayPatchRetryMs);
                retry = "write failed";
            } else {
                cpLog("native replay patch applied (%s): hub %llX blob %zu B @%06X (T2 %06X T3 %06X T1 %06X), main call "
                      "@%06X, bridge native RVA %08X", when, (unsigned long long)hubCode, p.hubBlob.size(),
                      deardiary_scrasm::kHubBlobOffset, p.t2, p.t3, p.t1, deardiary_scrasm::kMainCallOffset, bridge);
            }
        }
    }
    if (refuse) {
        g_replayPatchState.store(-1, std::memory_order_release);
        cpLog("native replay patch refused (%s): Mission Replay unavailable in this build", refuse);
    } else if (done) {
        g_replayPatchState.store(1, std::memory_order_release);
        g_replayPatchRetryAtMs.store(0, std::memory_order_relaxed);
    } else if (retry) {
        g_replayPatchRetryAtMs.store(GetTickCount64() + kReplayPatchRetryMs, std::memory_order_relaxed);
    }
    ReleaseSRWLockExclusive(&g_replayPatchLock);
    return done;
}

// ---- Story Resume builder flags & Replay starting character ----
//
// Per-request bytecode writes, both under g_replayPatchLock. A site is written only when its context bytes
// match and it holds one of the values this code writes (vanilla or ours): anything else is refused.

// Writes `want` at a FlagSite of the program code at `code`. `allowed` = values the site may hold.
bool writeFlagSite(uintptr_t code, const deardiary_scrasm::FlagSite& site, const std::vector<uint8_t>& want,
                   const std::vector<std::vector<uint8_t>>& allowed, const char* name) {
    const uintptr_t at = code + site.offset;
    if (!bytesEqual(at - site.before.size(), site.before.data(), site.before.size()) ||
        !bytesEqual(at + site.original.size(), site.after.data(), site.after.size())) {
        cpLog("%s @%06X: context bytes differ, not written", name, site.offset);
        return false;
    }
    if (bytesEqual(at, want.data(), want.size())) return true;
    bool known = false;
    for (const auto& v : allowed) known = known || (v.size() == want.size() && bytesEqual(at, v.data(), v.size()));
    if (!known) {
        cpLog("%s @%06X: unexpected bytes, not written", name, site.offset);
        return false;
    }
    if (!writeBytes(at, want)) {
        cpLog("%s @%06X: write FAILED", name, site.offset);
        return false;
    }
    return true;
}

uintptr_t g_builderStoryCode = 0;   // 08D17348 code holding the Story Resume flags (0 = vanilla), under g_replayPatchLock
uintptr_t g_mainCharCode = 0;       // 5B5EEFFE code holding a forced starting character, under g_replayPatchLock
uint32_t g_mainCharClassBase = 0;   // kBridgeClassCreated count when it was written (main init done after)
uint64_t g_mainCharWrittenMs = 0;
uint32_t g_mainCharWritten = 0;

// Builder sites back to push_1 if this instance wrote them and the program is still the resident one.
void restoreBuilderFlagsLocked(const char* why) {
    using namespace deardiary_scrasm;
    if (!g_builderStoryCode) return;
    const uintptr_t base = g_cpBase ? g_cpBase : g_mainLaunchBase;
    const uintptr_t code = base ? residentProgramCode(base, kSharedScriptHash, kSharedCodeSize) : 0;
    bool ok = true;
    if (code == g_builderStoryCode) {
        const std::vector<std::vector<uint8_t>> allowed = {builderFlagBytes(false), builderFlagBytes(true)};
        ok = writeFlagSite(code, kBuilderReplayFlag, builderFlagBytes(false), allowed, "builder 0xECF98670");
        ok = writeFlagSite(code, kBuilderSandboxFlag, builderFlagBytes(false), allowed, "builder 0x248B4050") && ok;
    }
    if (ok) g_builderStoryCode = 0;
    cpLog("story resume: builder flags restored to vanilla (%s)%s", why, ok ? "" : ": FAILED");
}

// Both builder sites (0xECF98670 / 0x248B4050): push_0 for Story Resume, push_1 (vanilla) otherwise.
// Story: true when both are push_0 (the second is rolled back if the first failed). Vanilla: best effort.
bool setBuilderStoryFlags(uintptr_t base, bool story, const char* why) {
    using namespace deardiary_scrasm;
    AcquireSRWLockExclusive(&g_replayPatchLock);
    bool ok = true;
    // Restore: the program written to, if it is still the resident one (a reloaded program is vanilla).
    const uintptr_t code = residentProgramCode(base, kSharedScriptHash, kSharedCodeSize);
    if (!story && g_builderStoryCode && g_builderStoryCode != code) g_builderStoryCode = 0;
    const std::vector<std::vector<uint8_t>> allowed = {builderFlagBytes(false), builderFlagBytes(true)};
    if (!code) {
        ok = !story;  // not resident: nothing to restore; Story Resume impossible
        if (story) cpLog("story resume: 08D17348 not resident, builder flags not written (%s)", why);
        g_builderStoryCode = 0;
    } else if (story) {
        ok = writeFlagSite(code, kBuilderReplayFlag, builderFlagBytes(true), allowed, "builder 0xECF98670") &&
             writeFlagSite(code, kBuilderSandboxFlag, builderFlagBytes(true), allowed, "builder 0x248B4050");
        if (ok) {
            g_builderStoryCode = code;
            cpLog("story resume: builder flags 0xECF98670 / 0x248B4050 = false (%s)", why);
        } else {
            writeFlagSite(code, kBuilderReplayFlag, builderFlagBytes(false), allowed, "builder 0xECF98670");
            writeFlagSite(code, kBuilderSandboxFlag, builderFlagBytes(false), allowed, "builder 0x248B4050");
            g_builderStoryCode = 0;
        }
    } else {
        const bool wasStory = g_builderStoryCode != 0;
        ok = writeFlagSite(code, kBuilderReplayFlag, builderFlagBytes(false), allowed, "builder 0xECF98670");
        ok = writeFlagSite(code, kBuilderSandboxFlag, builderFlagBytes(false), allowed, "builder 0x248B4050") && ok;
        if (ok) g_builderStoryCode = 0;
        if (wasStory) cpLog("story resume: builder flags restored to vanilla (%s)%s", why, ok ? "" : ": FAILED");
    }
    ReleaseSRWLockExclusive(&g_replayPatchLock);
    return ok;
}

uintptr_t g_goalContextCode = 0;    // 08D17348 code holding the goal context fix (0 = vanilla), under g_replayPatchLock

bool writeGoalContextSite(uintptr_t code, bool story) {
    using namespace deardiary_scrasm;
    const std::vector<std::vector<uint8_t>> allowed = {goalContextPresentBytes(false), goalContextPresentBytes(true)};
    return writeFlagSite(code, kGoalContextPresent, goalContextPresentBytes(story), allowed, "goal context 703FB6");
}

// Goal context step back to vanilla if this instance wrote it and the program is still the resident one.
void restoreGoalContextLocked(const char* why) {
    if (!g_goalContextCode) return;
    const uintptr_t base = g_cpBase ? g_cpBase : g_mainLaunchBase;
    const uintptr_t code = base ? residentProgramCode(base, kSharedScriptHash, kSharedCodeSize) : 0;
    const bool ok = code != g_goalContextCode || writeGoalContextSite(code, false);
    if (ok) g_goalContextCode = 0;
    cpLog("story resume: goal context step back to vanilla (%s)%s", why, ok ? "" : ": FAILED");
}

// Story Resume launches a mission whose activity and goal context the story already holds: "already there" counts
// as done. From the request to its end (launch or failure).
bool setGoalContextFix(uintptr_t base, bool story, const char* why) {
    AcquireSRWLockExclusive(&g_replayPatchLock);
    bool ok = true;
    if (!story) {
        restoreGoalContextLocked(why);
        ok = g_goalContextCode == 0;
    } else {
        const uintptr_t code = residentProgramCode(base, kSharedScriptHash, kSharedCodeSize);
        ok = code && writeGoalContextSite(code, true);
        if (ok) g_goalContextCode = code;
        cpLog("story resume: goal context step %s (%s)", ok ? "accepts the open mission" : "not written", why);
    }
    ReleaseSRWLockExclusive(&g_replayPatchLock);
    return ok;
}

uintptr_t g_startEventCode = 0;     // 17CA1D94 code holding the start event fix (0 = vanilla), under g_replayPatchLock

// State of an activity of the hub (kActivityPoolRva); -1 = not readable or closed.
int activityState(uintptr_t base, uint32_t handle) {
    const uintptr_t pool = base ? cpRead<uintptr_t>(base + kActivityPoolRva) : 0;
    if (!pool || !cpReadable(pool, 0x34)) return -1;
    const uintptr_t records = cpRead<uintptr_t>(pool), generations = cpRead<uintptr_t>(pool + 0x28);
    const uint32_t index = handle >> 8;
    if (!records || !generations || !cpReadable(generations + index * 4ull, 4)) return -1;
    const uint32_t generation = cpRead<uint32_t>(generations + index * 4ull);
    if ((cpRead<uint32_t>(pool + 0x30) & ~generation) || ((generation ^ (handle << 24)) & 0x7F000000u)) return -1;
    const uintptr_t record = records + uint64_t(index) * cpRead<uint32_t>(pool + 8);
    return cpReadable(record, 4) ? int(cpRead<uint32_t>(record)) : -1;
}

// Start event of the hub (1 = vanilla): another one while the pending Story Resume request takes over an activity the
// story already started.
bool setStartEventFix(uintptr_t base, int event, const char* why) {
    using namespace deardiary_scrasm;
    AcquireSRWLockExclusive(&g_replayPatchLock);
    bool ok = true;
    const bool on = event != 1;
    if (on || g_startEventCode) {
        const uintptr_t code = base ? residentProgramCode(base, kHubScriptHash, kHubCodeSize) : 0;
        const std::vector<std::vector<uint8_t>> allowed = {activityStartEventBytes(1), activityStartEventBytes(6)};
        if (on || code == g_startEventCode)
            ok = code && writeFlagSite(code, kActivityStartEvent, activityStartEventBytes(event), allowed, "start event 2C99FF");
        if (ok) g_startEventCode = on ? code : 0;
        cpLog("story resume: start event %d%s (%s)%s", event, on ? "" : " (vanilla)", why, ok ? "" : ": FAILED");
    }
    ReleaseSRWLockExclusive(&g_replayPatchLock);
    return ok;
}

// Story Resume, mission launched: the hub's launch lock 0x2D223AF7 (func_0d80fa: fade out, player hidden and
// invincible, control groups 0/1/7/6/2 off) is released by func_0d82d1 once its two bits are cleared. In the
// live session the second bit stays set: the screen would stay black with
// the controls off. Same natives, same lock name and owner as func_0d82d1; on a released lock they do nothing.
void releaseHubLaunchLock() {
    constexpr uint32_t kLock = 0x2D223AF7u;   // joaat name of the lock, 757218039 in the hub
    const uint32_t owner = vh::invoke<uint32_t>(0x726FFB7950D1EB82ull);
    vh::invoke<uint64_t>(0x4CEEDCC24AA10604ull, kLock, 500, 21);   // end of the transition (fade in, 500 ms)
    vh::invoke<uint64_t>(0xB715BE854CEFEE53ull, kLock);
    vh::invoke<uint64_t>(0x0A7E1E76CA3769B7ull, kLock);
    for (int group : {0, 1, 7, 6, 2}) vh::invoke<uint64_t>(0xCCFB5B184D9361EAull, owner, group, kLock);
    cpLog("story resume: hub launch lock %08X released (fade in, player controls)", kLock);
}

// Main init: starting character of the Replay reload (call where the replay patch is applied: before the
// main thread exists). Both sites or none.
bool writeMainStartChar(uintptr_t base, uint32_t character, const char* when) {
    using namespace deardiary_scrasm;
    if (character != kCharLucia && character != kCharJason) return false;
    AcquireSRWLockExclusive(&g_replayPatchLock);
    const uintptr_t code = residentProgramCode(base, kMainScriptHash, kMainCodeSize);
    const std::vector<std::vector<uint8_t>> modes = {mainStartModeBytes(false), mainStartModeBytes(true)};
    const std::vector<std::vector<uint8_t>> chars = {mainStartCharBytes(kCharLucia), mainStartCharBytes(kCharJason)};
    bool ok = code && writeFlagSite(code, kMainStartCharOperand, mainStartCharBytes(character), chars, "main start character") &&
              writeFlagSite(code, kMainStartModeCmp, mainStartModeBytes(true), modes, "main start mode");
    if (ok) {
        g_mainCharCode = code;
        g_mainCharWritten = character;
        g_mainCharClassBase = g_bridgeCount[deardiary_scrasm::kBridgeClassCreated].load(std::memory_order_acquire);
        g_mainCharWrittenMs = GetTickCount64();
    } else if (code) {
        writeFlagSite(code, kMainStartModeCmp, mainStartModeBytes(false), modes, "main start mode");
        writeFlagSite(code, kMainStartCharOperand, mainStartCharBytes(kCharLucia), chars, "main start character");
    }
    ReleaseSRWLockExclusive(&g_replayPatchLock);
    cpLog("native replay: starting character %s %s at the %s", characterName(character),
          ok ? "forced in the main init" : "NOT forced (main init bytes differ or main not resident)", when);
    return ok;
}

// Puts the main init back (new game = Lucia, load = the save's character). lockHeld: g_replayPatchLock.
void restoreMainStartCharLocked(const char* why) {
    using namespace deardiary_scrasm;
    if (!g_mainCharCode) return;
    const std::vector<std::vector<uint8_t>> modes = {mainStartModeBytes(false), mainStartModeBytes(true)};
    const std::vector<std::vector<uint8_t>> chars = {mainStartCharBytes(kCharLucia), mainStartCharBytes(kCharJason)};
    const uintptr_t code = g_mainCharCode;
    // Still the same resident program? (a reloaded program is vanilla already)
    const uintptr_t base = g_cpBase ? g_cpBase : g_mainLaunchBase;
    const bool same = base && residentProgramCode(base, kMainScriptHash, kMainCodeSize) == code;
    const bool ok = !same || (writeFlagSite(code, kMainStartModeCmp, mainStartModeBytes(false), modes, "main start mode") &&
                              writeFlagSite(code, kMainStartCharOperand, mainStartCharBytes(kCharLucia), chars,
                                            "main start character"));
    if (ok) g_mainCharCode = 0;
    cpLog("native replay: main init starting character restored (%s)%s", why, ok ? "" : ": FAILED, retried later");
}
void restoreMainStartChar(const char* why) {
    AcquireSRWLockExclusive(&g_replayPatchLock);
    restoreMainStartCharLocked(why);
    ReleaseSRWLockExclusive(&g_replayPatchLock);
}

// Main start (mainLaunchThunk / slot): the forced character of a pending Replay goes into this main init.
void applyArmedMainStartChar(uintptr_t base, const char* when) {
    if (const uint32_t ch = g_mainCharArmed.exchange(0, std::memory_order_acq_rel)) writeMainStartChar(base, ch, when);
}

// A temporary-root pin kept for a redirected mission (released by releaseVetoPin).
struct PinRecord {
    int32_t idx = -1;
    uintptr_t table = 0;
    uintptr_t obj = 0;
};

bool sameArming(const ArmedSpec& a, const ArmedSpec& b) {
    return a.active == b.active && a.missionScript == b.missionScript && a.checkpointHash == b.checkpointHash &&
           a.ord == b.ord && a.matchAnyMission == b.matchAnyMission;  // identity only: run settings do not re-arm
}

// Re-emits the GC byte array of the wrapper with `bytes` (memset of the inline fields + game copy routine).
void rewriteWrapper(uintptr_t base, uintptr_t wrapper, const std::vector<uint8_t>& bytes) {
    using CopyFn = void (DD_GAMEABI*)(uintptr_t, const uint8_t*, size_t);
    std::memset(reinterpret_cast<void*>(wrapper + 0x10), 0, 0x20);
    reinterpret_cast<CopyFn>(base + kCopyRva)(wrapper + 0x10, bytes.data(), bytes.size());
}

// Writes the spliced envelope `modified` into the launch args. Everything is validated before the wrapper
// is touched (same wrapper / array, still holding exactly `gcBytes`, a temporary-root table to pin in), and
// a failed verification puts `gcBytes` back, so a launch never carries a half-applied envelope with
// injected == false (the checkpoint would stay armed and be spliced again into the next launch).
// keepPin: the wrapper stays pinned for the mission (redirected launch); the pin is returned in `kept`.
bool injectEnvelope(uintptr_t base, LaunchArgs* args, uintptr_t wrapper, uintptr_t array,
                    const std::vector<uint8_t>& gcBytes, const std::vector<uint8_t>& modified, bool keepPin,
                    PinRecord& kept, const char*& why) {
    using PinFn = int32_t (DD_GAMEABI*)(uintptr_t);
    using UnpinFn = void (DD_GAMEABI*)(int32_t);
    kept = PinRecord{};
    why = nullptr;
    std::vector<uint8_t> current;
    uintptr_t curArray = 0;
    if (!args || !args->payload || !readWrapperBytes(base, wrapper, current, &curArray) || curArray != array ||
        current != gcBytes) {
        why = "wrapper changed before the splice";
        return false;
    }
    if (modified.size() == current.size()) {
        // Same length (in-place patch of an existing 0x6894): rewrite the GC array directly.
        const uintptr_t data = array + 0x28;
        if (!cpWritable(data, modified.size())) {
            why = "array not writable";
            return false;
        }
        PinRecord pin{};
        if (keepPin) {  // pin first: nothing to gain from a splice the mission cannot keep alive
            pin.table = rootTable(base);
            pin.idx = pin.table ? reinterpret_cast<PinFn>(base + kPinRva)(wrapper) : -1;
            pin.obj = wrapper;
            if (pin.idx < 0) {
                why = "no temporary-root table to pin the args in";
                return false;
            }
        }
        bool ok = sehCopy(reinterpret_cast<void*>(data), modified.data(), modified.size());
        std::vector<uint8_t> verify;
        ok = ok && readWrapperBytes(base, wrapper, verify) && verify == modified;
        if (!ok) {
            sehCopy(reinterpret_cast<void*>(data), gcBytes.data(), gcBytes.size());
            if (pin.idx >= 0) reinterpret_cast<UnpinFn>(base + kUnpinRva)(pin.idx);
            why = "in-place write did not verify (original bytes restored)";
            return false;
        }
        kept = pin;
        return true;
    }
    // Different length: the wrapper gets a new array from the game's copy routine while pinned.
    const uintptr_t pinTable = rootTable(base);
    if (!pinTable) {
        why = "no temporary-root table on this thread (wrapper not pinned, not modified)";
        return false;
    }
    const int32_t pinIdx = reinterpret_cast<PinFn>(base + kPinRva)(wrapper);
    if (pinIdx < 0) {
        why = "pin failed";
        return false;
    }
    bool ok = false;
    uintptr_t pinned = resolvePinned(base, pinIdx);
    std::vector<uint8_t> check;
    if (!pinned || !readWrapperBytes(base, pinned, check) || check != gcBytes) {
        why = "pinned wrapper does not hold the parsed envelope (not modified)";
    } else {
        rewriteWrapper(base, pinned, modified);
        pinned = resolvePinned(base, pinIdx);
        ok = pinned && readWrapperBytes(base, pinned, check) && check == modified;
        if (ok) {
            args->payload[0] = pinned;
        } else if (pinned) {
            rewriteWrapper(base, pinned, gcBytes);
            const bool restored = readWrapperBytes(base, pinned, check) && check == gcBytes;
            why = restored ? "copy did not verify (original envelope restored)"
                           : "copy did not verify and the original envelope could NOT be restored";
        } else {
            why = "pinned wrapper lost after the copy";
        }
    }
    if (ok && keepPin) {
        kept = PinRecord{pinIdx, pinTable, pinned};
    } else {
        reinterpret_cast<UnpinFn>(base + kUnpinRva)(pinIdx);
    }
    return ok;
}

uint32_t DD_GAMEABI hookedLaunchByHash(uint32_t scriptHash, LaunchArgs* args) {
    const uintptr_t base = g_cpBase;
    if (scriptHash == kMainScriptHash) {
        openReplayLaunchGate("main relaunch (slot)");
        // With the ScriptThreadStart redirect in place mainLaunchThunk patches right before the main thread is
        // created; the slot only covers a missing redirect.
        if (g_mainLaunchRedirect.load(std::memory_order_acquire) != 1) {
            const bool patched = applyReplayPatch(base, "main launch (slot)", true);
            if (patched) applyArmedMainStartChar(base, "main launch (slot)");
            cpLog("main %08X launching through the slot (native replay patch %s)", scriptHash,
                  patched ? "in place" : "NOT in place");
        }
    }
    std::vector<uint8_t> gcBytes;  // envelope as it is in the GC array
    uintptr_t wrapper = 0;
    uintptr_t array = 0;
    if (args && args->count == 1 && args->payload && cpReadable(reinterpret_cast<uintptr_t>(args->payload), 8)) {
        wrapper = args->payload[0];
        readWrapperBytes(base, wrapper, gcBytes, &array);
    }
    std::vector<uint8_t> rawBytes = gcBytes;  // working copy (0x0FAC rewritten on a redirected launch)

    const Envelope2AF7Info envOrig = gcBytes.empty() ? Envelope2AF7Info{} : inspect2AF7(gcBytes.data(), gcBytes.size());
    Envelope2AF7Info env = envOrig;
    if (env.valid && env.hasStoryService303B6E25 && env.serviceId != 0) {
        g_sessionServiceId.store(env.serviceId, std::memory_order_relaxed);
    }

    // Hub relaunch redirect (see LaunchHijack): only while the armed mission is still the target.
    bool hijacked = false;
    const uint32_t hijackFrom = scriptHash;
    const uint64_t origContext = args ? args->context : 0;
    if (env.valid) {
        AcquireSRWLockExclusive(&g_cpLock);
        if (g_hijack.active && scriptHash == g_hijack.from) {
            g_hijack.active = false;
            if (g_armed.active && g_armed.missionScript == g_hijack.to) {
                cpLog("hub relaunch redirect: %08X -> %08X", scriptHash, g_hijack.to);
                scriptHash = g_hijack.to;
                args->context = 0;
                const uint32_t svcId = g_sessionServiceId.load(std::memory_order_relaxed);
                if (svcId != 0) patchServiceId(rawBytes, svcId, kStoryActorServiceHash);
                hijacked = true;
            } else {
                g_hijack.done = true;  // disarmed meanwhile: let the activity relaunch normally
            }
        }
        ReleaseSRWLockExclusive(&g_cpLock);
        if (hijacked) env = inspect2AF7(rawBytes.data(), rawBytes.size());
    }

    ArmedSpec armed{};
    AcquireSRWLockShared(&g_cpLock);
    armed = g_armed;
    ReleaseSRWLockShared(&g_cpLock);

    // Armed for a specific mission: direct script hash match on any valid 0x2AF7 envelope.
    // Explicit "any mission" wildcard (matchAnyMission, missionScript == 0): any primary launch (has the
    // parent RPC 0x37FB) of a non-freeroam-system script. missionScript == 0 alone never matches.
    bool matchArmed = false;
    if (armed.active && armed.checkpointHash != 0 && env.valid) {
        if (armed.missionScript != 0) {
            matchArmed = (scriptHash == armed.missionScript);
        } else if (armed.matchAnyMission) {
            matchArmed = env.hasParentRpc37FB && !isFreeroamSystemScript(scriptHash);
        }
    }

    // Native replay requested for this mission: only a launch after the replay reload (main relaunch or
    // replay activity validated) is the replay. An earlier launch (hub retry of the running instance) must
    // not consume the armed checkpoint nor end tickReplayLaunch.
    const uint32_t replayWatch = g_replayWatchScript.load(std::memory_order_acquire);
    const bool replayGateClosed = replayWatch != 0 && scriptHash == replayWatch &&
                                  !g_replayLaunchGate.load(std::memory_order_acquire);
    if (matchArmed && replayGateClosed) {
        cpLog("checkpoint splice deferred: %08X launched before the replay reload (replay request pending)", scriptHash);
        matchArmed = false;
    }

    PinRecord keptPin{};
    bool injected = false;
    if (matchArmed) {
        std::vector<uint8_t> modified;
        const char* mode = nullptr;
        if (spliceCheckpointInto2AF7(rawBytes.data(), rawBytes.size(), armed.checkpointHash, modified, mode)) {
            const char* why = nullptr;
            injected = injectEnvelope(base, args, wrapper, array, gcBytes, modified, hijacked, keptPin, why);
            cpLog("checkpoint splice (%s): script=%08X cp=%08X entries=%u (%zu -> %zu bytes) applied=%d%s%s",
                  mode ? mode : "?", scriptHash, armed.checkpointHash, env.entryCount, rawBytes.size(),
                  modified.size(), int(injected), why ? ": " : "", why ? why : "");
        } else {
            cpLog("checkpoint splice refused (%s): script=%08X cp=%08X entries=%u canonical=%d bytes=%zu",
                  mode ? mode : "?", scriptHash, armed.checkpointHash, env.entryCount, int(env.canonicalSlots),
                  rawBytes.size());
        }
    }

    // Redirected launch without the checkpoint (disarmed meanwhile, splice refused or not verified): the
    // mission must not start with the donor's context / service id (that launch crashes the mission).
    // The donor activity relaunches unchanged instead (its GC envelope was never modified).
    if (hijacked && !injected) {
        cpLog("hub relaunch redirect to %08X rolled back (no checkpoint splice): %08X relaunches unchanged",
              scriptHash, hijackFrom);
        scriptHash = hijackFrom;
        args->context = origContext;
        env = envOrig;
        rawBytes = gcBytes;
        hijacked = false;
        AcquireSRWLockExclusive(&g_cpLock);
        g_hijack.tid = 0;
        g_hijack.done = true;
        g_hijack.rolledBack = true;
        ReleaseSRWLockExclusive(&g_cpLock);
    }

    const uint32_t tid = g_origLaunchByHash ? g_origLaunchByHash(scriptHash, args) : 0;
    const uint64_t nowMs = GetTickCount64();
    if (tid != 0 && replayWatch != 0 && scriptHash == replayWatch) {
        if (replayGateClosed) {
            cpLog("native replay: launch of %08X (tid=%u) before the replay reload ignored", scriptHash, tid);
        } else {
            g_replaySeenSpliced.store(injected, std::memory_order_relaxed);
            g_replaySeenTid.store(tid, std::memory_order_release);
            cpLog("native replay: launch of %08X seen, tid=%u spliced=%d entries=%u bytes=%zu 37FB=%d 2835=%d",
                  scriptHash, tid, int(injected), env.entryCount, rawBytes.size(), int(env.hasParentRpc37FB),
                  int(env.hasTriggerArea2835));
        }
    }
    if (hijacked) {
        KillVeto stale{};
        bool vetoArmed = false;
        AcquireSRWLockExclusive(&g_cpLock);
        g_hijack.tid = tid;
        g_hijack.done = true;
        stale = g_veto;
        g_veto = KillVeto{};
        if (tid != 0 && g_vetoHookState.load(std::memory_order_acquire) == 1) {
            g_veto.tid = tid;
            g_veto.script = scriptHash;
            g_veto.pinIdx = keptPin.idx;
            g_veto.pinTable = keptPin.table;
            g_veto.pinObj = keptPin.obj;
            keptPin = PinRecord{};
            vetoArmed = true;
        }
        ReleaseSRWLockExclusive(&g_cpLock);
        releaseVetoPin(base, stale);
        if (keptPin.idx >= 0) {  // launch failed or no veto: nothing to keep alive
            KillVeto drop{};
            drop.pinIdx = keptPin.idx;
            drop.pinTable = keptPin.table;
            drop.pinObj = keptPin.obj;
            releaseVetoPin(base, drop);
        }
        cpLog("hub relaunch redirect: %08X started, tid=%u (spliced=%d, kill veto=%d)", scriptHash, tid, int(injected),
              int(vetoArmed));
    }

    if (injected && tid != 0) {
        bool disarmed = false;
        AcquireSRWLockExclusive(&g_cpLock);
        // Auto-disarm only the arming that was spliced: a checkpoint armed while this launch ran stays armed
        // (and the UI is not told to delete armed_checkpoint.txt / send CHECKPOINT_CONSUMED for it).
        if (sameArming(g_armed, armed)) {
            g_armed.active = false;
            g_justDisarmedOnInject = true;
            disarmed = true;
        }
        g_lastRestoredMission = scriptHash;
        g_lastRestoredCp = armed.checkpointHash;
        g_lastRestoredOrd = armed.ord;
        g_lastRestoredTid = tid;
        g_lastRestoredLaunchCp = env.hasCheckpoint6894 ? env.existingCp : 0;
        g_needGcSyncRemaining = 10;
        g_lastGcSyncMs = 0;
        g_pendingRestoreConfirmMission = scriptHash;
        g_pendingRestoreConfirmCp = armed.checkpointHash;
        g_lastRestoredLoadout = armed.loadoutPreset;
        g_lastRestoredChar = resolveCharacter(armed.charChoice, armed.missionDefaultChar);
        g_lastRestoredStory = armed.storyResume;
        g_launchNotice = LaunchNotice{++g_launchSeqGen, scriptHash, tid, armed.checkpointHash, true, nowMs,
                                      true, armed.hasTriggerPos, armed.tx, armed.ty, armed.tz, armed.theading};
        ReleaseSRWLockExclusive(&g_cpLock);
        cpLog("restored mission %08X at checkpoint %08X -> tid=%u (%s)", scriptHash, armed.checkpointHash, tid,
              disarmed ? "auto-disarmed" : "re-armed meanwhile: new arming kept");
        return tid;
    }

    // A mission launch carries the parent RPC (0x37FB: started inside a story hub RPC, e.g. by a trigger)
    // or the story service id alone (0x0FAC 303B6E25: "Benvenuti a Vice City" starts with entries=1).
    // Area pre-trigger scripts (4A56CFFE, CCE0BB42, ...) also get the story service id but carry the
    // 0x2835 trigger entry: they are not missions.
    if (tid != 0 && env.valid && (env.hasParentRpc37FB || env.hasStoryService303B6E25) &&
        !env.hasTriggerArea2835 && !isFreeroamSystemScript(scriptHash)) {
        AcquireSRWLockExclusive(&g_cpLock);
        g_launchNotice = LaunchNotice{++g_launchSeqGen, scriptHash, tid, env.existingCp,
                                      env.hasStoryService303B6E25, nowMs};
        ReleaseSRWLockExclusive(&g_cpLock);
        cpLog("observed mission launch: script=%08X tid=%u story=%d service=%08X cp=%08X entries=%u bytes=%zu",
              scriptHash, tid, int(env.hasStoryService303B6E25), env.serviceHash, env.existingCp, env.entryCount,
              rawBytes.size());
    }

    return tid;
}

// ---- Script threads -------------------------------------------------------------------------

bool threadTable(uintptr_t base, uintptr_t& threads, uint16_t& count) {
    threads = cpRead<uintptr_t>(base + kThreadTableRva);
    count = cpRead<uint16_t>(base + kThreadCountRva);
    return count != 0 && count <= kMaxScriptThreads && cpReadable(threads, sizeof(uintptr_t) * count);
}

bool threadAlive(uint8_t state) { return state < 4 || state > 7; }

uint32_t threadScriptHash(uintptr_t base, uint32_t tid) {
    uintptr_t threads = 0;
    uint16_t count = 0;
    if (!base || !tid || !threadTable(base, threads, count)) return 0;
    for (uint16_t i = 0; i < count; ++i) {
        const uintptr_t t = cpRead<uintptr_t>(threads + sizeof(uintptr_t) * i);
        if (t && cpRead<uint32_t>(t + kThreadIdOff) == tid) return cpRead<uint32_t>(t + kThreadScriptHashOff);
    }
    return 0;
}

// Id of the script thread currently executing (what GET_ID_OF_THIS_THREAD returns); 0 if unknown.
uint32_t currentScriptThreadId(uintptr_t base) {
    static const uint8_t kSig[] = {0x56, 0x48, 0x83, 0xEC, 0x30, 0x48, 0x8D, 0x74, 0x24, 0x2C, 0x48, 0x89, 0xF1, 0xE8};
    static std::atomic<int> s_sigOk{-1};  // checked once (called from the hooked natives)
    int sigOk = s_sigOk.load(std::memory_order_acquire);
    if (sigOk < 0 && base) {
        sigOk = cpReadable(base + kCurrentScriptThreadIdRva, sizeof(kSig)) &&
                std::memcmp(reinterpret_cast<const void*>(base + kCurrentScriptThreadIdRva), kSig, sizeof(kSig)) == 0;
        s_sigOk.store(sigOk, std::memory_order_release);
    }
    if (!base || sigOk != 1) return 0;
    uint32_t id = 0;
    DD_TRY {
        id = static_cast<uint32_t>(reinterpret_cast<int32_t (DD_GAMEABI*)()>(base + kCurrentScriptThreadIdRva)());
    } DD_EXCEPT {
        id = 0;
    }
    return id;
}

// Executable page within rel32 reach of `at` (never freed: a game thread may be inside it).
uint8_t* allocNearImage(uintptr_t at) {
#ifdef DEARDIARY_PENGVIN
    return ddp::nearPage();
#else
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    const uint64_t gran = si.dwAllocationGranularity ? si.dwAllocationGranularity : 0x10000;
    for (uint64_t d = gran; d < 0x7FF00000ull; d += gran) {
        for (int sgn = 0; sgn < 2; ++sgn) {
            if (!sgn && at < d + gran) continue;
            const uint64_t a = sgn ? ((at + d) & ~(gran - 1)) : ((at - d) & ~(gran - 1));
            MEMORY_BASIC_INFORMATION mi;
            if (!VirtualQuery(reinterpret_cast<void*>(a), &mi, sizeof(mi)) || mi.State != MEM_FREE) continue;
            void* p = VirtualAlloc(reinterpret_cast<void*>(a), 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
            if (p) return static_cast<uint8_t*>(p);
        }
    }
    return nullptr;
#endif
}

// Points the verified `call rel32` at `call` (currently reaching `expectedTarget`) at `hook` through a
// near stub; the stub of a previous install / uninstall cycle of the same site is reused. Records what
// restoreCallRedirect needs. Caller holds g_hookLock.
bool redirectCall(uintptr_t call, uint64_t expectedTarget, const void* hook, CallRedirect& r) {
    if (r.patched) return true;
    if (cpRead<uint8_t>(call) != 0xE8) return false;
    const int32_t origRel = cpRead<int32_t>(call + 1);
    if (call + 5 + int64_t(origRel) != expectedTarget) return false;
    uintptr_t stub = (r.stub && r.call == call && retargetJmpStub(r.stub, reinterpret_cast<uint64_t>(hook))) ? r.stub : 0;
    if (!stub) {
        uint8_t* fresh = allocNearImage(call);
        if (!fresh) return false;
        writeJmpStub(fresh, hook);
        stub = reinterpret_cast<uintptr_t>(fresh);
    }
    const int64_t rel = int64_t(stub) - int64_t(call + 5);
    if (rel < INT32_MIN || rel > INT32_MAX) return false;
    r.call = call;
    r.stub = stub;
    r.origRel = origRel;
    r.patchedRel = int32_t(rel);
    r.origTarget = expectedTarget;
    r.patched = swapCallRel32(call, origRel, int32_t(rel));
    return r.patched;
}

// Redirects the `call impl` of a verified native handler to `hook` through a near stub.
bool patchHandlerCall(uintptr_t base, uint64_t handlerRva, const uint8_t* handlerBytes, size_t handlerLen,
                      uint64_t callRva, uint64_t implRva, const void* hook, const char* name, CallRedirect& r) {
    const uintptr_t handler = base + handlerRva;
    const uintptr_t call = base + callRva;
    // Handler bytes are compared up to the rel32 of the call (which is ours while redirected).
    const size_t relOff = size_t(callRva - handlerRva) + 1;
    const bool sigOk = cpReadable(handler, handlerLen) &&
                       std::memcmp(reinterpret_cast<const void*>(handler), handlerBytes, relOff) == 0 &&
                       std::memcmp(reinterpret_cast<const void*>(handler + relOff + 4), handlerBytes + relOff + 4,
                                   handlerLen - relOff - 4) == 0;
    if (!sigOk) {
        cpLog("kill veto unavailable: %s handler at RVA %08X does not match build %u", name, uint32_t(handlerRva),
              kGameBuild1021);
        return false;
    }
    const bool ok = redirectCall(call, base + implRva, hook, r);
    cpLog(ok ? "kill veto armed: %s handler call at RVA %08X -> stub %p"
             : "kill veto unavailable: could not patch the %s handler call at RVA %08X (stub %p)",
          name, uint32_t(callRva), reinterpret_cast<void*>(r.stub));
    return ok;
}

// ---- Main launch redirect (native replay patch before the main init) ---------------------------------
template <size_t N>
bool codeMatches(uintptr_t address, const uint8_t (&bytes)[N]);

CallRedirect g_mainRedirect[2];  // streamed launcher, LaunchByProgram (under g_hookLock)

uint32_t DD_GAMEABI mainLaunchThunk(uint32_t scriptHash, LaunchArgs* args) {
    const uintptr_t base = g_mainLaunchBase;
    if (scriptHash == kMainScriptHash) {
        g_replayActivity.store(0);
        openReplayLaunchGate("main relaunch");
        // Runs on the thread that creates the main thread, before its init: no script thread of the main is
        // executing the patched bytecode yet.
        const bool patched = applyReplayPatch(base, "main launch", true);
        if (patched) applyArmedMainStartChar(base, "main launch");
        cpLog("main %08X starting (native replay patch %s, class 1182 instances so far: %u)", scriptHash,
              patched ? "in place" : "NOT in place",
              g_bridgeCount[deardiary_scrasm::kBridgeClassCreated].load(std::memory_order_relaxed));
    }
    return reinterpret_cast<LaunchByHashFn>(base + kScriptThreadStartRva)(scriptHash, args);
}

// Routes both direct calls of ScriptThreadStart through mainLaunchThunk (once, at init; g_hookLock held).
bool installMainLaunchRedirect(uintptr_t base) {
    const int state = g_mainLaunchRedirect.load(std::memory_order_acquire);
    if (state != 0) return state == 1;
    static const uint8_t kByProgramSite[] = {0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x30, 0xE8};
    static const uint8_t kStreamedSite[] = {0x8B, 0x4C, 0x24, 0x34, 0x48, 0x8D, 0x54, 0x24, 0x38, 0x31, 0xC0, 0xC5, 0xF8,
                                            0x57, 0xC0, 0x89, 0x02, 0x89, 0x42, 0x08, 0xC5, 0xF8, 0x11, 0x42, 0x10, 0xE8};
    static_assert(kThreadStartCallByProgramRva - kThreadStartSiteByProgramRva + 1 == sizeof(kByProgramSite),
                  "site ends with the call opcode");
    static_assert(kThreadStartCallStreamedRva - kThreadStartSiteStreamedRva + 1 == sizeof(kStreamedSite),
                  "site ends with the call opcode");
    static const uint8_t kStartSig[] = {0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x31, 0xC0, 0x85, 0xC9};
    const uintptr_t byProgram = base + kThreadStartCallByProgramRva;
    const uintptr_t streamed = base + kThreadStartCallStreamedRva;
    const uint64_t start = base + kScriptThreadStartRva;
    bool ok = codeMatches(base + kScriptThreadStartRva, kStartSig) &&
              codeMatches(base + kThreadStartSiteByProgramRva, kByProgramSite) &&
              codeMatches(base + kThreadStartSiteStreamedRva, kStreamedSite);
    if (ok) {
        g_mainLaunchBase = base;
        const void* thunk = reinterpret_cast<const void*>(&mainLaunchThunk);
        // Streamed first: if the second swap failed, the by-program path still reaches the original
        // (uninstallLaunchHook restores whichever site was patched).
        ok = redirectCall(streamed, start, thunk, g_mainRedirect[0]);
        ok = ok && redirectCall(byProgram, start, thunk, g_mainRedirect[1]);
    }
    g_mainLaunchRedirect.store(ok ? 1 : -1, std::memory_order_release);
    cpLog(ok ? "main start redirect armed at RVA %08X/%08X (native replay patch before the main init, stub %p)"
             : "main start redirect unavailable at RVA %08X/%08X: native replay needs a main restart (stub %p)",
          uint32_t(kThreadStartCallStreamedRva), uint32_t(kThreadStartCallByProgramRva),
          reinterpret_cast<void*>(g_mainRedirect[0].stub));
    return ok;
}

// Installs the kill veto on SCRIPT::_REQUEST_THREAD_EXIT and SCRIPT::TERMINATE_THREAD (script fiber).
// Each handler is checked byte for byte first (build 1794606036); the veto is only reported as armed
// when both are patched (a half veto would still let the hub stop the mission).
bool installTerminateVeto(uintptr_t base) {
    const int state = g_vetoHookState.load(std::memory_order_acquire);
    if (state != 0) return state == 1;
    static const uint8_t kTerminateHandler[kTerminateThreadHandlerLen] = {
        0x56, 0x57, 0x48, 0x83, 0xEC, 0x28, 0x83, 0x79, 0x10, 0x00, 0x48, 0x89, 0xCE, 0x78, 0x27, 0x48,
        0x8D, 0x3D, 0xBA, 0xB9, 0x66, 0x06, 0x48, 0x89, 0xF9, 0xE8, 0x12, 0xC0, 0xB9, 0xFB, 0x48, 0x8B,
        0x06, 0x8B, 0x08, 0xE8, 0x88, 0x4A, 0x00, 0x00, 0x48, 0x89, 0xF9, 0x48, 0x83, 0xC4, 0x28, 0x5F,
        0x5E, 0xE9, 0x6A, 0x4F, 0x93, 0x00, 0x48, 0x8B, 0x06, 0x48, 0xB9, 0x51, 0xAD, 0x12, 0x78, 0xAD,
        0xE5, 0x15, 0xBF, 0x48, 0x89, 0x08, 0xEB, 0xC7};
    static const uint8_t kRequestExitHandler[kTerminateThreadHandlerLen] = {
        0x56, 0x57, 0x48, 0x83, 0xEC, 0x28, 0x83, 0x79, 0x10, 0x00, 0x48, 0x89, 0xCE, 0x78, 0x27, 0x48,
        0x8D, 0x3D, 0x3A, 0x32, 0x67, 0x06, 0x48, 0x89, 0xF9, 0xE8, 0x92, 0x38, 0xBA, 0xFB, 0x48, 0x8B,
        0x06, 0x8B, 0x08, 0xE8, 0x28, 0x03, 0x02, 0x00, 0x48, 0x89, 0xF9, 0x48, 0x83, 0xC4, 0x28, 0x5F,
        0x5E, 0xE9, 0xEA, 0xC7, 0x93, 0x00, 0x48, 0x8B, 0x06, 0x48, 0xB9, 0xCE, 0x9B, 0x1B, 0x82, 0x93,
        0x9B, 0x52, 0xA8, 0x48, 0x89, 0x08, 0xEB, 0xC7};
    if (!base) return false;
    AcquireSRWLockExclusive(&g_hookLock);
    bool ok = g_vetoHookState.load(std::memory_order_acquire) == 1;
    if (g_vetoHookState.load(std::memory_order_acquire) == 0) {
        g_vetoImpl[kVetoTerminate] = reinterpret_cast<ThreadImplFn>(base + kTerminateThreadImplRva);
        g_vetoImpl[kVetoRequestExit] = reinterpret_cast<ThreadImplFn>(base + kRequestThreadExitImplRva);
        const bool okExit = patchHandlerCall(base, kRequestThreadExitHandlerRva, kRequestExitHandler,
                                             sizeof(kRequestExitHandler), kRequestThreadExitCallRva,
                                             kRequestThreadExitImplRva,
                                             reinterpret_cast<const void*>(&onRequestThreadExitImpl),
                                             "_REQUEST_THREAD_EXIT", g_vetoRedirect[kVetoRequestExit]);
        const bool okTerm = patchHandlerCall(base, kTerminateThreadHandlerRva, kTerminateHandler,
                                             sizeof(kTerminateHandler), kTerminateThreadCallRva, kTerminateThreadImplRva,
                                             reinterpret_cast<const void*>(&onTerminateThreadImpl), "TERMINATE_THREAD",
                                             g_vetoRedirect[kVetoTerminate]);
        ok = okExit && okTerm;
        g_vetoHookState.store(ok ? 1 : -1, std::memory_order_release);
    }
    ReleaseSRWLockExclusive(&g_hookLock);
    return ok;
}

uint32_t findActiveThreadId(uintptr_t base, uint32_t scriptHash) {
    if (!base || !scriptHash) return 0;
    uintptr_t threads = 0;
    uint16_t count = 0;
    if (!threadTable(base, threads, count)) return 0;
    for (uint16_t i = 0; i < count; ++i) {
        const uintptr_t t = cpRead<uintptr_t>(threads + sizeof(uintptr_t) * i);
        if (!t || cpRead<uint32_t>(t + kThreadScriptHashOff) != scriptHash) continue;
        if (!threadAlive(cpRead<uint8_t>(t + kThreadStateOff))) continue;
        const uint32_t id = cpRead<uint32_t>(t + kThreadIdOff);
        if (id != 0) return id;
    }
    return 0;
}

// ---- GC heap descriptor scan ------------------------------------------------------------------
// MissionController descriptor (GC object): +0x00 TypeDesc*, +0x08 u32 tid, +0x0C u32 scriptHash,
// +0x18 u32 checkpoint hash, +0x20 u32 retry/restore flag.

inline uint64_t descriptorKey(uint32_t tid, uint32_t scriptHash) {
    return (uint64_t(scriptHash) << 32) | uint64_t(tid);
}

// TypeDesc pointer shape: 8-aligned, either inside the game image or in the 0x10'xxxxxxxx type heap.
inline bool plausibleTypeDesc(uintptr_t base, uintptr_t typeDesc) {
    if (typeDesc == 0 || (typeDesc & 7) != 0) return false;
    return (typeDesc >> 32) == 0x10ull || (typeDesc >= base && typeDesc < base + kImageSize);
}

// TypeDesc of the MissionController descriptors, learned from the first unambiguous sync of the session
// (0 = not learned yet). Once known, every scan / write requires it exactly.
uintptr_t g_descTypeDesc = 0;  // script fiber only

bool gcHeapBounds(uintptr_t base, uintptr_t& start, uintptr_t& end) {
    start = cpRead<uintptr_t>(base + kGcHeapBaseRva);
    const uint64_t pages = cpRead<uint64_t>(base + kGcHeapPagesRva);
    const uint64_t extra = cpRead<uint64_t>(base + kGcHeapExtraRva);
    if (!start || !pages) return false;
    end = start + (pages << 16) + extra;
    return end > start && (end - start) <= kGcHeapMaxSize;
}

// POD-only so it can host SEH: scans [p0, p1) for 8-aligned descriptors matching any key. A candidate needs
// a plausible TypeDesc (the learned one when requiredType != 0) and a retry flag of 0 / 1 at +0x20.
size_t scanRangeForDescriptors(uintptr_t base, uintptr_t p0, uintptr_t p1, const uint64_t* keys, size_t nKeys,
                               uintptr_t requiredType, uintptr_t* hits, size_t* hitKey, size_t maxHits) {
    size_t n = 0;
    DD_TRY {
        for (uintptr_t p = (p0 + 7) & ~uintptr_t(7); p + 0x30 <= p1 && n < maxHits; p += 8) {
            const uint64_t v = *reinterpret_cast<const uint64_t*>(p + 0x08);
            if (uint32_t(v) == 0) continue;
            for (size_t k = 0; k < nKeys; ++k) {
                if (v != keys[k]) continue;
                const uintptr_t type = *reinterpret_cast<const uintptr_t*>(p);
                const uint32_t retry = *reinterpret_cast<const uint32_t*>(p + 0x20);
                if (retry <= 1u && (requiredType ? type == requiredType : plausibleTypeDesc(base, type))) {
                    hits[n] = p;
                    if (hitKey) hitKey[n] = k;
                    ++n;
                }
                break;
            }
        }
    } DD_EXCEPT {
    }
    return n;
}

size_t scanGcHeapForDescriptors(uintptr_t base, const uint64_t* keys, size_t nKeys, bool requireWritable,
                                uintptr_t requiredType, uintptr_t* hits, size_t* hitKey, size_t maxHits) {
    uintptr_t heapStart = 0, heapEnd = 0;
    if (!nKeys || !maxHits || !gcHeapBounds(base, heapStart, heapEnd)) return 0;
    constexpr DWORD kReadMask = PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY |
                                PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
    constexpr DWORD kWriteMask = PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
    size_t found = 0;
    for (uintptr_t cur = heapStart; cur + 0x30 <= heapEnd && found < maxHits;) {
        MEMORY_BASIC_INFORMATION mi{};
        if (!VirtualQuery(reinterpret_cast<const void*>(cur), &mi, sizeof(mi))) break;
        const uintptr_t regEnd = std::min<uintptr_t>(heapEnd, reinterpret_cast<uintptr_t>(mi.BaseAddress) + mi.RegionSize);
        if (regEnd <= cur) break;
        const bool usable = mi.State == MEM_COMMIT && (mi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) == 0 &&
                            (mi.Protect & (requireWritable ? kWriteMask : kReadMask)) != 0;
        if (usable) {
            found += scanRangeForDescriptors(base, cur, regEnd, keys, nKeys, requiredType, hits + found,
                                             hitKey ? hitKey + found : nullptr, maxHits - found);
        }
        cur = regEnd;
    }
    // A TypeDesc must itself be mapped (an arbitrary u64 pair that merely looks like {type, tid, hash} is not).
    size_t kept = 0;
    for (size_t i = 0; i < found; ++i) {
        if (!cpReadable(cpRead<uintptr_t>(hits[i]), 0x10)) continue;
        hits[kept] = hits[i];
        if (hitKey) hitKey[kept] = hitKey[i];
        ++kept;
    }
    return kept;
}

bool descriptorStillAt(uintptr_t base, uintptr_t p, uint32_t tid, uint32_t scriptHash) {
    if (!cpWritable(p, 0x30)) return false;
    const uintptr_t type = cpRead<uintptr_t>(p);
    return cpRead<uint64_t>(p + 0x08) == descriptorKey(tid, scriptHash) &&
           (g_descTypeDesc ? type == g_descTypeDesc : plausibleTypeDesc(base, type));
}

enum class DescSync { Wrote, AlreadyThere, Advanced, Failed };

// POD-only SEH write of the checkpoint / retry fields. The checkpoint is written only over 0 or over the
// checkpoint the launch carried (the script's own init value): any other value means the mission already
// moved on (cutscene chain past the restored checkpoint) and is never rolled back.
DescSync patchDescriptorFields(uintptr_t p, uint32_t targetCp, uint32_t launchCp, uint32_t* oldCp, uint32_t* oldRetry) {
    DescSync r = DescSync::Failed;
    DD_TRY {
        *oldCp = *reinterpret_cast<const uint32_t*>(p + 0x18);
        *oldRetry = *reinterpret_cast<const uint32_t*>(p + 0x20);
        if (*oldCp == targetCp) {
            if (*oldRetry != 1u) {
                *reinterpret_cast<uint32_t*>(p + 0x20) = 1u;
                r = DescSync::Wrote;
            } else {
                r = DescSync::AlreadyThere;
            }
        } else if (*oldCp != 0 && *oldCp != launchCp) {
            r = DescSync::Advanced;
        } else {
            *reinterpret_cast<uint32_t*>(p + 0x18) = targetCp;
            *reinterpret_cast<uint32_t*>(p + 0x20) = 1u;
            r = DescSync::Wrote;
        }
    } DD_EXCEPT {
        r = DescSync::Failed;
    }
    return r;
}

DescSync syncDescriptorAt(uintptr_t p, uint32_t targetCp, uint32_t launchCp) {
    uint32_t oldCp = 0, oldRetry = 0;
    const DescSync r = patchDescriptorFields(p, targetCp, launchCp, &oldCp, &oldRetry);
    if (r == DescSync::Wrote) {
        cpLog("synced MissionController descriptor at %p: cp %08X->%08X retry %u->1",
              reinterpret_cast<void*>(p), oldCp, targetCp, oldRetry);
    } else if (r == DescSync::Advanced) {
        cpLog("MissionController descriptor at %p holds cp %08X (restored %08X, launch %08X): mission moved on, "
              "left untouched", reinterpret_cast<void*>(p), oldCp, targetCp, launchCp);
    }
    return r;
}

bool findRunningMissionViaGcDescriptor(uintptr_t base, uint32_t& outScript, uint32_t& outTid) {
    outScript = 0;
    outTid = 0;
    uintptr_t threads = 0;
    uint16_t count = 0;
    if (!threadTable(base, threads, count)) return false;

    std::vector<uint64_t> keys;
    for (uint16_t i = 0; i < count; ++i) {
        const uintptr_t t = cpRead<uintptr_t>(threads + sizeof(uintptr_t) * i);
        if (!t || !threadAlive(cpRead<uint8_t>(t + kThreadStateOff))) continue;
        const uint32_t tid = cpRead<uint32_t>(t + kThreadIdOff);
        const uint32_t hash = cpRead<uint32_t>(t + kThreadScriptHashOff);
        if (tid != 0 && tid <= 100000 && hash != 0 && !isFreeroamSystemScript(hash)) {
            keys.push_back(descriptorKey(tid, hash));
        }
    }
    if (keys.empty()) return false;

    uintptr_t hit = 0;
    size_t hitKey = 0;
    if (scanGcHeapForDescriptors(base, keys.data(), keys.size(), false, g_descTypeDesc, &hit, &hitKey, 1) == 0) {
        return false;
    }
    outTid = uint32_t(keys[hitKey] & 0xFFFFFFFFull);
    outScript = uint32_t(keys[hitKey] >> 32);
    return true;
}

// Writes the restored checkpoint into the MissionController descriptor of (tid, scriptHash).
// The first successful scan caches the descriptor address(es); later re-checks only validate the
// cached addresses (O(1)) and fall back to a full heap scan only if the object moved / died.
// Hits that disagree on their TypeDesc (before one is learned) are ambiguous: nothing is written.
// A descriptor whose checkpoint moved on is frozen (never written again). Returns true when every live
// descriptor is synced or frozen (no further re-check needed).
bool syncMissionControllerDescriptor(uintptr_t base, uint32_t tid, uint32_t scriptHash, uint32_t targetCp,
                                     uint32_t launchCp) {
    if (!base || !tid || !scriptHash || !targetCp) return false;

    if (g_descCache.count != 0 && g_descCache.tid == tid && g_descCache.scriptHash == scriptHash) {
        size_t alive = 0;
        for (size_t i = 0; i < g_descCache.count; ++i) {
            const uintptr_t p = g_descCache.addr[i];
            if (!descriptorStillAt(base, p, tid, scriptHash)) continue;
            bool frozen = g_descCache.frozen[i];
            if (!frozen && syncDescriptorAt(p, targetCp, launchCp) == DescSync::Advanced) frozen = true;
            g_descCache.addr[alive] = p;
            g_descCache.frozen[alive] = frozen;
            ++alive;
        }
        g_descCache.count = alive;
        if (alive != 0) return true;
        cpLog("MissionController descriptor cache miss (tid=%u script=%08X): rescanning GC heap", tid, scriptHash);
    }

    g_descCache = DescriptorCache{};
    const uint64_t key = descriptorKey(tid, scriptHash);
    uintptr_t hits[kMaxDescHits] = {};
    const size_t n = scanGcHeapForDescriptors(base, &key, 1, true, g_descTypeDesc, hits, nullptr, kMaxDescHits);
    if (n == 0) return false;
    const uintptr_t type0 = cpRead<uintptr_t>(hits[0]);
    for (size_t i = 1; i < n; ++i) {
        if (cpRead<uintptr_t>(hits[i]) != type0) {
            cpLog("MissionController descriptor scan ambiguous (tid=%u script=%08X): %zu objects with different "
                  "TypeDescs carry the key, nothing written", tid, scriptHash, n);
            return false;
        }
    }
    g_descCache.tid = tid;
    g_descCache.scriptHash = scriptHash;
    g_descCache.count = n;
    bool synced = false;
    for (size_t i = 0; i < n; ++i) {
        g_descCache.addr[i] = hits[i];
        const DescSync r = syncDescriptorAt(hits[i], targetCp, launchCp);
        g_descCache.frozen[i] = r == DescSync::Advanced;
        synced = synced || r == DescSync::Wrote || r == DescSync::AlreadyThere;
    }
    if (synced && !g_descTypeDesc) {
        g_descTypeDesc = type0;
        cpLog("MissionController TypeDesc learned: %llX (later scans require it)", (unsigned long long)type0);
    }
    return true;
}

// ---- Scene name ------------------------------------------------------------------------------

std::string extractCleanScene(uintptr_t addr, size_t maxBytes) {
    uint8_t buf[160] = {};
    const size_t n = std::min(maxBytes, sizeof(buf));
    if (!cpReadable(addr, n)) return "";
    std::memcpy(buf, reinterpret_cast<const void*>(addr), n);

    std::string best;
    size_t i = 0;
    while (i < n) {
        if (buf[i] < 0x20 || buf[i] > 0x7E) {
            ++i;
            continue;
        }
        size_t j = i;
        while (j < n && buf[j] >= 0x20 && buf[j] <= 0x7E && (j - i) < 72) ++j;
        if (j - i >= 5 && j < n && buf[j] == 0) {
            bool ok = true;
            int alpha = 0;
            for (size_t k = i; k < j; ++k) {
                const uint8_t c = buf[k];
                if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')) ++alpha;
                if (!(isalnum(c) || c == '_' || c == '@' || c == '/' || c == '-' || c == '.')) {
                    ok = false;
                    break;
                }
            }
            if (ok && alpha >= 4 && (j - i) > best.size()) {
                best.assign(reinterpret_cast<const char*>(buf + i), j - i);
            }
        }
        i = j + 1;
    }
    const std::string pfx = "scripted@story@";
    if (best.rfind(pfx, 0) == 0) best = best.substr(pfx.size());
    for (char& c : best) if (c == '@') c = '/';
    return best;
}

// ---- Trigger position capture ----------------------------------------------------------------

bool plausiblePos(float x, float y, float z) {
    if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) return false;
    if (std::fabs(x) < 1.f && std::fabs(y) < 1.f) return false;  // (0,0,*) = no entity / not streamed
    if (std::fabs(x) > 20000.f || std::fabs(y) > 20000.f) return false;
    if (z < -500.f || z > 3000.f) return false;
    return true;
}

float dist2D(const PosSample& a, float x, float y) {
    const float dx = a.x - x, dy = a.y - y;
    return std::sqrt(dx * dx + dy * dy);
}

void setMissionTriggerPos(const PosSample& s) {
    AcquireSRWLockExclusive(&g_cpLock);
    g_missionTriggerPos = s;
    ReleaseSRWLockExclusive(&g_cpLock);
}

// Tracks continuous real-gameplay runs; marks pre-transition samples as "edge" and remembers the
// last long non-gameplay span (loading screen / long cutscene).
void trackGameplayState(uint64_t nowMs, bool inRealGameplay) {
    if (inRealGameplay) {
        if (g_realSinceMs == 0) {
            if (g_lastRealMs != 0 && nowMs - g_lastRealMs > kLongGapMs) {
                g_lastGapStartMs = g_lastRealMs;
                g_lastGapEndMs = nowMs;
            }
            g_realSinceMs = nowMs;
        }
        g_lastRealMs = nowMs;
    } else if (g_realSinceMs != 0) {
        for (PosSample& s : g_ring) {
            if (s.valid && s.tickMs + kEdgeGuardMs >= nowMs) s.edge = true;
        }
        g_realSinceMs = 0;
    }
}

bool gameplayStable(uint64_t nowMs, bool inRealGameplay, uint64_t minMs) {
    return inRealGameplay && g_realSinceMs != 0 && nowMs - g_realSinceMs >= minMs;
}

void pushFreeroamSample(uint64_t nowMs, float px, float py, float pz, float heading) {
    PosSample s{};
    s.valid = true;
    s.x = px;
    s.y = py;
    s.z = pz;
    s.heading = std::isfinite(heading) ? heading : 0.f;
    s.tickMs = nowMs;
    s.segment = g_posSegment;

    if (g_lastRingSample.valid) {
        const uint64_t dtMs = nowMs - g_lastRingSample.tickMs;
        const float dt = float(dtMs) / 1000.f;
        const float dz = pz - g_lastRingSample.z;
        const float d2 = dist2D(g_lastRingSample, px, py);
        const float d3 = std::sqrt(d2 * d2 + dz * dz);
        const bool longGapBetween = g_lastGapEndMs > g_lastRingSample.tickMs && g_lastGapEndMs <= nowMs;
        const bool teleported = longGapBetween ? (d2 > kSamePlaceM)
                                               : (d3 > kTeleportSlackM + kMaxTravelSpeedMs * dt);
        if (teleported) {
            ++g_posSegment;
            s.segment = g_posSegment;
        } else if (dtMs > 0 && dtMs < 2000) {
            s.speed = d3 / dt;
        }
    }

    g_ring[g_ringHead] = s;
    g_ringHead = (g_ringHead + 1) % kRingSize;
    g_lastRingSample = s;
    g_lastRingSampleMs = nowMs;
}

// Picks the trigger position for a mission launched at launchMs. Returns false and fills
// `tentative` when the position must be confirmed by the first stable gameplay frame (deferred).
bool chooseTriggerSample(uint64_t launchMs, uint64_t nowMs, bool inRealGameplay, float px, float py, float pz,
                         float heading, PosSample& out, PosSample& tentative) {
    out = PosSample{};
    tentative = PosSample{};

    const PosSample* bestClean = nullptr;  // most recent non-edge sample
    const PosSample* bestEdge = nullptr;   // most recent edge sample
    for (const PosSample& s : g_ring) {
        if (!s.valid || s.segment != g_posSegment || s.tickMs > launchMs) continue;
        if (launchMs - s.tickMs > kTriggerMaxAgeMs) continue;
        const PosSample*& slot = s.edge ? bestEdge : bestClean;
        if (!slot || s.tickMs > slot->tickMs) slot = &s;
    }

    const PosSample* best = bestClean ? bestClean : bestEdge;
    // Driving / riding: the most recent sample is the closest to the trigger even if it was taken
    // right before the fade (a clean sample 0.5 s older can be 10+ m behind).
    if (bestClean && bestEdge && bestEdge->tickMs > bestClean->tickMs + 500 &&
        std::max(bestClean->speed, bestEdge->speed) >= kVehicleSpeedMs) {
        best = bestEdge;
    }

    const bool curOk = inRealGameplay && plausiblePos(px, py, pz) && gameplayStable(nowMs, inRealGameplay, 250);
    const PosSample cur{true, px, py, pz, std::isfinite(heading) ? heading : 0.f, nowMs, 0.f, g_posSegment, false};

    // Was the launch preceded by a long non-gameplay span (loading a save right next to the trigger)?
    const bool inLongGapNow = !inRealGameplay && g_lastRealMs != 0 && launchMs > g_lastRealMs + kLongGapMs;
    const bool gapBeforeLaunch = best && g_lastGapEndMs > best->tickMs && g_lastGapEndMs <= launchMs + 1000;

    if (best && !inLongGapNow && !gapBeforeLaunch) {
        out = *best;
        return true;
    }
    if (best) {
        // The ring predates a load / long cutscene: only trust it if the player is still there.
        if (curOk) {
            out = (dist2D(*best, px, py) <= kSamePlaceM) ? *best : cur;
            return true;
        }
        tentative = *best;
        return false;
    }
    // Immediate launch (no usable history): current position if we are in stable gameplay now.
    if (curOk) {
        out = cur;
        return true;
    }
    return false;
}


// ---- Direct mission start (no trigger) --------------------------------------------------------
//
// Starts the armed mission from freeroam: its script program is streamed in (script store request,
// flag 0x28), then a story-hub activity script is terminated and the hub's relaunch of it is
// redirected to the mission (LaunchHijack). The redirected launch goes through hookedLaunchByHash, so
// the armed checkpoint is spliced / confirmed with the bookkeeping of a native launch. The mission
// runs in the donor's hub instance, which is bound to an area: when the checkpoint restore teleports
// the player out of it the hub kills the donor's tid (= the mission). The kill veto (KillVeto) drops
// that kill. If the mission still ends before its checkpoint is confirmed, the caller re-arms the
// checkpoint for a native launch (fallback).

template <size_t N>
bool codeMatches(uintptr_t address, const uint8_t (&bytes)[N]) {
    return cpReadable(address, N) && std::memcmp(reinterpret_cast<const void*>(address), bytes, N) == 0;
}

uint32_t scriptResourceIndex(uintptr_t base, uint32_t script) {
    const uintptr_t store = base + kScriptStoreRva;
    const uint32_t buckets = cpRead<uint32_t>(store + kScriptStoreMapCountOff);
    const uintptr_t bucketTable = cpRead<uintptr_t>(store + kScriptStoreMapBucketsOff);
    const uintptr_t rows = cpRead<uintptr_t>(store + kScriptStoreMapRowsOff);
    if (!buckets || !bucketTable || !rows) return kScriptIndexMask;
    uint32_t row = cpRead<uint32_t>(bucketTable + 4ull * (script % buckets));
    for (uint32_t i = 0; row != UINT32_MAX && i < buckets; ++i) {
        const uintptr_t r = rows + 12ull * row;
        if (!cpReadable(r, 12)) break;
        if (cpRead<uint32_t>(r) == script) return cpRead<uint32_t>(r + 4) & kScriptIndexMask;
        row = cpRead<uint32_t>(r + 8);
    }
    return kScriptIndexMask;
}

bool scriptProgramLoaded(uintptr_t base, uint32_t index, uint32_t script) {
    const uintptr_t store = base + kScriptStoreRva;
    const uintptr_t bitmap = cpRead<uintptr_t>(store + kScriptStoreBitmapOff);
    if (!bitmap || !(cpRead<uint8_t>(bitmap + index / 8) & (1u << (index % 8)))) return false;
    const uintptr_t slots = cpRead<uintptr_t>(store + kScriptStoreSlotsOff);
    const uint32_t stride = cpRead<uint32_t>(store + kScriptStoreStrideOff);
    const uintptr_t program = cpRead<uintptr_t>(slots + uint64_t(stride) * index);
    return program && cpRead<uint32_t>(program + kScriptProgramHashOff) == script;
}

bool assignScriptRef(uintptr_t base, uint32_t& ref, uint32_t resource, uint16_t flags) {
    static const uint8_t kAssignSig[] = {0x41, 0x56, 0x56, 0x57, 0x55, 0x53, 0x48, 0x83, 0xEC, 0x30, 0x89, 0xD6};
    const uintptr_t tls = gameTls();
    if (!tls || !cpWritable(tls + kLarpTlsStreamingFlagOff, 1) || !codeMatches(base + kStreamAssignRva, kAssignSig)) {
        return false;
    }
    using AssignFn = void (DD_GAMEABI*)(uint32_t*, uint32_t, uint16_t);
    auto* const flag = reinterpret_cast<uint8_t*>(tls + kLarpTlsStreamingFlagOff);
    const uint8_t prev = *flag;
    *flag = 1;
    reinterpret_cast<AssignFn>(base + kStreamAssignRva)(&ref, resource, flags);
    *flag = prev;
    return true;
}

struct DirectLaunchCtx {
    uint32_t script = 0;
    uint32_t checkpoint = 0;
    int phase = 0;              // 0 idle, 1 streaming, 2 launched, 3 failed, 4 waiting for the hijacked relaunch
    uint32_t index = kScriptIndexMask;
    uint32_t ref = kEmptyResourceRef;
    uint64_t startMs = 0;
    uint32_t tid = 0;
    uint64_t goneSinceMs = 0;   // launched mission thread not seen since (retry swaps are short)
};
DirectLaunchCtx g_direct;  // script fiber only

void releaseDirectRef(uintptr_t base) {
    if (g_direct.ref != kEmptyResourceRef && base) {
        assignScriptRef(base, g_direct.ref, kEmptyResourceRef, 0);
        g_direct.ref = kEmptyResourceRef;
    }
}

}  // namespace

// =============================================================================================
// Public API
// =============================================================================================

namespace {

// installLaunchHook body (g_hookLock held).
bool installLaunchHookLocked(uintptr_t base) {
    if (g_cpHookInstalled.load(std::memory_order_acquire)) return true;
    // Before anything else: the session main launcher can run before CTheScripts::Init fills the slot.
    installMainLaunchRedirect(base);

    // Self-tests run once; installLaunchHook is retried every tick until CTheScripts::Init.
    static int s_selfTest = -1;
    if (s_selfTest < 0) {
        s_selfTest = runSplicerSelfTests() ? 1 : 0;
        if (!s_selfTest) cpLog("checkpoint splicer self-test FAILED: launch interceptor disabled");
    }
    if (!s_selfTest) return false;

    const uintptr_t slotAddr = base + kLaunchByHashPtrRva;
    if (!cpReadable(slotAddr, sizeof(uintptr_t))) return false;

    const uintptr_t current = cpRead<uintptr_t>(slotAddr);
    if (current == reinterpret_cast<uintptr_t>(&hookedLaunchByHash)) {
        g_cpHookInstalled.store(true, std::memory_order_release);
        return true;
    }
    // Before CTheScripts::Init runs (~30s into boot) the slot holds the pre-init stub.
    // Return false quietly so workerProc / onTick retries as soon as RAGE 9 populates it.
    if (current == base + kPreInitLaunchStubRva || current == 0) {
        return false;
    }
    if (current != base + kExpectedLaunchFnRva) {
        static bool s_loggedUnexpected = false;
        if (!s_loggedUnexpected) {
            s_loggedUnexpected = true;
            cpLog("checkpoint launch hook skipped (RVA %08X holds %llX, expected %llX)",
                  uint32_t(kLaunchByHashPtrRva),
                  (unsigned long long)current,
                  (unsigned long long)(base + kExpectedLaunchFnRva));
        }
        return false;
    }

    g_cpBase = base;
    g_origLaunchByHash = reinterpret_cast<LaunchByHashFn>(current);
    // Compare-exchange: never clobber a value the game (or another hook) wrote since it was read.
    if (InterlockedCompareExchange64(reinterpret_cast<volatile LONG64*>(slotAddr),
                                     static_cast<LONG64>(reinterpret_cast<uintptr_t>(&hookedLaunchByHash)),
                                     static_cast<LONG64>(current)) != static_cast<LONG64>(current)) {
        return false;
    }
    g_cpHookInstalled.store(true, std::memory_order_release);
    // Re-install after an uninstall of this same instance: the bytecode still calls into it.
    if (hasIrreversibleBytecodePatch()) pinSelfModule("launch hook re-installed over a live bytecode patch");
    cpLog("checkpoint launch interceptor armed at RVA %08X (splicer self-tests ok; native replay patch is applied "
          "on the script thread)", uint32_t(kLaunchByHashPtrRva));
    return true;
}

}  // namespace

bool installLaunchHook(uint64_t gameBase) {
    if (g_cpHookInstalled.load(std::memory_order_acquire)) return true;
    if (!gameBase) return false;
    // Worker thread and UI / script fiber both retry this: one installer at a time (P2-9).
    AcquireSRWLockExclusive(&g_hookLock);
    const bool ok = installLaunchHookLocked(static_cast<uintptr_t>(gameBase));
    ReleaseSRWLockExclusive(&g_hookLock);
    return ok;
}

namespace {
// uninstallLaunchHook may run from DllMain (loader lock; at process exit other threads are already gone and
// could have died holding a lock): bounded wait instead of blocking forever.
bool acquireExclusiveBounded(SRWLOCK* lock, DWORD maxMs) {
    const uint64_t until = GetTickCount64() + maxMs;
    while (!TryAcquireSRWLockExclusive(lock)) {
        if (GetTickCount64() >= until) return false;
        Sleep(1);
    }
    return true;
}
}  // namespace

void uninstallLaunchHook() {
    const bool hookLocked = acquireExclusiveBounded(&g_hookLock, 250);
    if (!hookLocked) cpLog("uninstall: install lock busy for 250 ms, restoring without it");
    if (g_cpHookInstalled.exchange(false, std::memory_order_acq_rel) && g_cpBase && g_origLaunchByHash) {
        const uintptr_t slotAddr = g_cpBase + kLaunchByHashPtrRva;
        if (cpReadable(slotAddr, sizeof(uintptr_t))) {
            InterlockedCompareExchange64(
                reinterpret_cast<volatile LONG64*>(slotAddr),
                static_cast<LONG64>(reinterpret_cast<uintptr_t>(g_origLaunchByHash)),
                static_cast<LONG64>(reinterpret_cast<uintptr_t>(&hookedLaunchByHash)));
            cpLog("checkpoint launch interceptor restored");
        }
    }
    // ScriptThreadStart calls (main launch redirect) and the kill veto handler calls: original rel32 back,
    // stubs retargeted to the game functions (they stay allocated: a thread may be inside one).
    restoreCallRedirect(g_mainRedirect[0], "main start redirect (streamed launcher)");
    restoreCallRedirect(g_mainRedirect[1], "main start redirect (LaunchByProgram)");
    g_mainLaunchRedirect.store(0, std::memory_order_release);
    restoreCallRedirect(g_vetoRedirect[kVetoRequestExit], "kill veto (_REQUEST_THREAD_EXIT)");
    restoreCallRedirect(g_vetoRedirect[kVetoTerminate], "kill veto (TERMINATE_THREAD)");
    g_vetoHookState.store(0, std::memory_order_release);
    if (hookLocked) ReleaseSRWLockExclusive(&g_hookLock);

    // No game function is called here (this can run under the loader lock): a kept args pin is dropped
    // from our bookkeeping and stays rooted.
    if (acquireExclusiveBounded(&g_cpLock, 250)) {
        if (g_veto.pinIdx >= 0) cpLog("uninstall: args pin %d of mission tid %u left rooted", g_veto.pinIdx, g_veto.tid);
        g_veto = KillVeto{};
        g_hijack = LaunchHijack{};
        ReleaseSRWLockExclusive(&g_cpLock);
    }

    // Per-request writes (Story Resume builder flags, Replay starting character) hold only constants: put them
    // back so a request of this instance cannot leak into the game after it is gone.
    bool startEventUninstall = false;
    if (acquireExclusiveBounded(&g_replayPatchLock, 250)) {
        restoreBuilderFlagsLocked("uninstall");
        restoreGoalContextLocked("uninstall");
        startEventUninstall = g_startEventCode != 0;
        restoreMainStartCharLocked("uninstall");
        ReleaseSRWLockExclusive(&g_replayPatchLock);
    }
    if (startEventUninstall) setStartEventFix(g_cpBase ? g_cpBase : g_mainLaunchBase, 1, "uninstall");
    g_mainCharArmed.store(0, std::memory_order_release);

    if (hasIrreversibleBytecodePatch()) {
        cpLog("uninstall: native replay bytecode patch stays in RAM (script frames may be inside it); module pinned=%d",
              g_modulePinned.load(std::memory_order_acquire));
    }
}

bool hasIrreversibleBytecodePatch() { return g_bytecodeTouched.load(std::memory_order_acquire); }

void ensureReplayPatchOnScriptThread(uint64_t gameBase) {
    // Late patch (programs resident before the main launch redirect saw a main start). Afterwards the main
    // launch thunk and tickReplayLaunch keep it in place; a refused patch stays refused.
    static std::atomic<uint64_t> s_nextTryMs{0};
    if (!gameBase || !g_cpHookInstalled.load(std::memory_order_acquire) ||
        g_replayPatchState.load(std::memory_order_acquire) != 0) {
        return;
    }
    const uint64_t nowMs = GetTickCount64();
    if (nowMs < s_nextTryMs.load(std::memory_order_relaxed)) return;
    s_nextTryMs.store(nowMs + 2000, std::memory_order_relaxed);
    if (applyReplayPatch(static_cast<uintptr_t>(gameBase), "script thread", false)) {
        cpLog("native replay patch in place (script thread): class 1182 exists only after the next main start");
    }
}

void setArmedCheckpoint(const ArmedSpec& spec) {
    AcquireSRWLockExclusive(&g_cpLock);
    // The interceptor just consumed this very checkpoint and the UI thread has not processed it yet
    // (armed_checkpoint.txt still on disk): a reload in between must not re-arm it.
    if (spec.active && g_justDisarmedOnInject && spec.missionScript == g_lastRestoredMission &&
        spec.checkpointHash == g_lastRestoredCp) {
        ReleaseSRWLockExclusive(&g_cpLock);
        return;
    }
    const bool changed = !sameArming(g_armed, spec);
    g_armed = spec;
    if (spec.active) g_justDisarmedOnInject = false;
    ReleaseSRWLockExclusive(&g_cpLock);
    if (changed && spec.active && spec.missionScript == 0 && !spec.matchAnyMission) {
        cpLog("armed checkpoint %08X has no mission script: it will not be spliced into any launch "
              "(set matchAnyMission for an explicit wildcard)", spec.checkpointHash);
    }
}

ArmedSpec getArmedCheckpoint() {
    ArmedSpec out{};
    AcquireSRWLockShared(&g_cpLock);
    out = g_armed;
    ReleaseSRWLockShared(&g_cpLock);
    return out;
}

bool consumeJustDisarmedOnInject() {
    bool v = false;
    AcquireSRWLockExclusive(&g_cpLock);
    if (g_justDisarmedOnInject) {
        v = true;
        g_justDisarmedOnInject = false;
    }
    ReleaseSRWLockExclusive(&g_cpLock);
    return v;
}

namespace {

uint32_t currentPlayerCharacter() {
    return static_cast<uint32_t>(PLAYER::VI_GET_PLAYER_CHARACTER_HASH(PLAYER::GET_PLAYER_INDEX()));
}

// The forced starting character of a Replay goes back to vanilla once the main init that used it has run
// (T1 is called by that init after the character choice), or after 60 s at the latest.
void maintainMainStartChar(uintptr_t base, uint64_t nowMs) {
    using namespace deardiary_scrasm;
    static uint64_t s_nextSweepMs = 0;
    AcquireSRWLockExclusive(&g_replayPatchLock);
    // Leftovers of an instance that went away mid-request (hot reload without uninstall): with nothing of
    // ours in flight, a Story Resume flag or a forced starting character in RAM is put back to vanilla.
    if (nowMs >= s_nextSweepMs) {
        s_nextSweepMs = nowMs + 30000;
        const uintptr_t shared = g_builderStoryCode ? 0 : residentProgramCode(base, kSharedScriptHash, kSharedCodeSize);
        const std::vector<uint8_t> push0 = builderFlagBytes(true);
        if (shared && (bytesEqual(shared + kBuilderReplayFlag.offset, push0.data(), push0.size()) ||
                       bytesEqual(shared + kBuilderSandboxFlag.offset, push0.data(), push0.size()))) {
            g_builderStoryCode = shared;
            restoreBuilderFlagsLocked("leftover of a previous instance");
        }
        const uintptr_t sharedGoal = g_goalContextCode || g_replayWatchScript.load() ? 0 :
                                     residentProgramCode(base, kSharedScriptHash, kSharedCodeSize);
        const std::vector<uint8_t> present = goalContextPresentBytes(true);
        if (sharedGoal && bytesEqual(sharedGoal + kGoalContextPresent.offset, present.data(), present.size())) {
            g_goalContextCode = sharedGoal;
            restoreGoalContextLocked("leftover of a previous instance");
        }
        const bool mainIdle = !g_mainCharCode && !g_mainCharArmed.load(std::memory_order_acquire);
        const uintptr_t main = mainIdle ? residentProgramCode(base, kMainScriptHash, kMainCodeSize) : 0;
        const std::vector<uint8_t> push4 = mainStartModeBytes(true), jason = mainStartCharBytes(kCharJason);
        if (main && (bytesEqual(main + kMainStartModeCmp.offset, push4.data(), push4.size()) ||
                     bytesEqual(main + kMainStartCharOperand.offset, jason.data(), jason.size()))) {
            g_mainCharCode = main;
            restoreMainStartCharLocked("leftover of a previous instance");
        }
    }
    if (g_mainCharCode) {
        const bool initDone = g_bridgeCount[deardiary_scrasm::kBridgeClassCreated].load(std::memory_order_acquire) !=
                              g_mainCharClassBase;
        if (initDone || nowMs - g_mainCharWrittenMs > 60000) {
            restoreMainStartCharLocked(initDone ? "main init done" : "main init not seen within 60 s");
        }
    }
    ReleaseSRWLockExclusive(&g_replayPatchLock);
}

// Restored checkpoint confirmed: character check and loadout of the run that was spliced.
void onRestoredCheckpointConfirmed(const CpEvent& ev) {
    AcquireSRWLockShared(&g_cpLock);
    const uint8_t loadout = g_lastRestoredLoadout;
    const uint32_t wantChar = g_lastRestoredChar;
    const bool story = g_lastRestoredStory;
    ReleaseSRWLockShared(&g_cpLock);
    const uint32_t ch = currentPlayerCharacter();
    g_playerChar.store(ch, std::memory_order_relaxed);
    if (wantChar && ch != wantChar) {
        cpLog("WARNING: %08X restored at %08X with %s (%08X), the run asked for %s", ev.missionScript, ev.checkpointHash,
              characterName(ch), ch, characterName(wantChar));
    } else {
        cpLog("%08X restored at %08X: player character %s (%08X)", ev.missionScript, ev.checkpointHash,
              characterName(ch), ch);
    }
    if (loadout != 0) {
        cpLog("loadout \"%s\" scheduled for %08X%s", deardiary_loadout::presetName(loadout), ev.missionScript,
              story ? " (Story Resume: it stays in the save)" : "");
        deardiary_loadout::scheduleLoadout(loadout);
    }
}

}  // namespace

CpEvent pollOnScriptFiber(uint64_t gameBase, bool inRealGameplay, float px, float py, float pz, float headingRad) {
    CpEvent ev{};
    if (!gameBase) return ev;
    const uintptr_t base = static_cast<uintptr_t>(gameBase);
    const uint64_t nowMs = GetTickCount64();

    // The replay bytecode patch is only ever written from here / the main launch thunk (P1-8).
    ensureReplayPatchOnScriptThread(gameBase);

    // v3.1: player character (UI snapshot), Replay starting character restore, loadout job.
    static uint64_t s_nextCharMs = 0;
    if (nowMs >= s_nextCharMs) {
        s_nextCharMs = nowMs + 1000;
        g_playerChar.store(currentPlayerCharacter(), std::memory_order_relaxed);
    }
    maintainMainStartChar(base, nowMs);
    deardiary_loadout::tickLoadoutOnScriptFiber(0.2);

    trackGameplayState(nowMs, inRealGameplay);

    // 1. Copy latest shared hook state
    LaunchNotice notice{};
    uint32_t restoredMission = 0, restoredCp = 0, restoredLaunchCp = 0;
    int32_t restoredOrd = 0;
    bool doGcSync = false;
    AcquireSRWLockExclusive(&g_cpLock);
    notice = g_launchNotice;
    if (g_needGcSyncRemaining > 0 && (g_lastGcSyncMs == 0 || nowMs - g_lastGcSyncMs >= 950)) {
        g_lastGcSyncMs = nowMs;
        --g_needGcSyncRemaining;
        restoredMission = g_lastRestoredMission;
        restoredCp = g_lastRestoredCp;
        restoredLaunchCp = g_lastRestoredLaunchCp;
        doGcSync = true;
    }
    restoredOrd = g_lastRestoredOrd;
    ReleaseSRWLockExclusive(&g_cpLock);

    if (doGcSync && restoredMission != 0 && restoredCp != 0) {
        const uint32_t rtid = findActiveThreadId(base, restoredMission);
        if (rtid != 0 && syncMissionControllerDescriptor(base, rtid, restoredMission, restoredCp, restoredLaunchCp)) {
            AcquireSRWLockExclusive(&g_cpLock);
            if (g_needGcSyncRemaining > 1) g_needGcSyncRemaining = 1;  // one quick (cached, O(1)) re-check, then done
            ReleaseSRWLockExclusive(&g_cpLock);
        }
    }

    // 2. Adopt new mission launch observed by hookedLaunchByHash
    if (notice.seq != 0 && notice.seq != g_seenLaunchSeq) {
        g_seenLaunchSeq = notice.seq;
        // Don't let a child helper script overwrite an already-alive primary story mission
        const bool curAlive = (g_activeMission != 0 && findActiveThreadId(base, g_activeMission) != 0);
        if (!curAlive || notice.isStoryService || notice.scriptHash == g_activeMission) {
            // A restored launch of the mission already being tracked (hub relaunch / native retry) starts a
            // new run as well: checkpoint order and last emitted checkpoint restart from the armed one.
            const bool isNewMission = (notice.scriptHash != g_activeMission) || notice.restored;
            if (notice.restored) g_restoreNoticeMs = notice.tickMs ? notice.tickMs : nowMs;
            AcquireSRWLockExclusive(&g_cpLock);
            g_activeMission = notice.scriptHash;
            g_activeTid = notice.tid;
            if (isNewMission) {
                // Only the restored launch itself continues the armed checkpoint numbering: a later plain run
                // of the same mission starts from 0 again. Written together with the mission (getRuntimeInfo).
                const bool matchesRestored =
                    notice.restored && notice.scriptHash == g_lastRestoredMission && restoredOrd > 0;
                g_cpOrd = matchesRestored ? (restoredOrd - 1) : 0;
            }
            if (!notice.restored && g_pendingRestoreConfirmMission == notice.scriptHash) {
                // A plain run of the mission whose restore was never confirmed (failed restore, native retry
                // from the save): the stale marker must not swallow this run's RECORD_CHECKPOINT. (The marker
                // only acts while its mission is the active one, so other launches need not touch it.)
                g_pendingRestoreConfirmMission = 0;
                g_pendingRestoreConfirmCp = 0;
            }
            ReleaseSRWLockExclusive(&g_cpLock);
            g_missionGraceUntilMs = nowMs + 4500;
            if (isNewMission) {
                PosSample trig{}, tentative{};
                const uint64_t launchMs = notice.tickMs ? notice.tickMs : nowMs;
                bool decided = false;
                if (notice.restored && notice.hasArmedTrigger &&
                    plausiblePos(notice.tx, notice.ty, notice.tz)) {
                    // Restored launch: the trigger is the armed one. Positions sampled after the
                    // restore belong to the checkpoint (often far from the trigger), never use them.
                    trig = PosSample{true, notice.tx, notice.ty, notice.tz,
                                     std::isfinite(notice.theading) ? notice.theading : 0.f,
                                     launchMs, 0.f, g_posSegment, false};
                    decided = true;
                } else {
                    decided = chooseTriggerSample(launchMs, nowMs, inRealGameplay, px, py, pz, headingRad,
                                                  trig, tentative);
                }
                g_triggerDeferred = !decided;
                g_triggerDeferredMission = decided ? 0 : notice.scriptHash;
                g_triggerDeferredUntilMs = decided ? 0 : nowMs + kDeferredTriggerWindowMs;
                g_triggerTentative = tentative;
                setMissionTriggerPos(trig);
                if (decided && trig.valid) {
                    cpLog("mission %08X trigger pos (%.1f, %.1f, %.1f) h=%.1f age=%llums speed=%.1f%s%s",
                          notice.scriptHash, trig.x, trig.y, trig.z, trig.heading,
                          (unsigned long long)(launchMs >= trig.tickMs ? launchMs - trig.tickMs : 0), trig.speed,
                          trig.edge ? " edge" : "", notice.restored && notice.hasArmedTrigger ? " (armed)" : "");
                } else if (!decided) {
                    cpLog("mission %08X launched without fresh gameplay samples: trigger pos deferred%s",
                          notice.scriptHash, tentative.valid ? " (tentative pre-gap sample kept)" : "");
                }

                g_lastEmittedCp = 0;
                g_candCp = 0;
                g_candSinceMs = 0;
            }
        }
    }

    // 3. Mid-mission reload fallback: recover active mission via MissionController GC descriptor
    if (g_activeMission == 0 && inRealGameplay && (nowMs - g_lastMidMissionScanMs >= 2000)) {
        g_lastMidMissionScanMs = nowMs;
        uint32_t foundScript = 0, foundTid = 0;
        if (findRunningMissionViaGcDescriptor(base, foundScript, foundTid)) {
            AcquireSRWLockExclusive(&g_cpLock);
            g_activeMission = foundScript;
            g_activeTid = foundTid;
            g_cpOrd = 0;
            ReleaseSRWLockExclusive(&g_cpLock);
            g_missionGraceUntilMs = nowMs + 4000;
            g_lastEmittedCp = 0;
            g_candCp = 0;
            g_triggerDeferred = false;
            cpLog("recovered in-progress mission %08X (tid=%u) via GC descriptor", foundScript, foundTid);
        }
    }

    // 4. Verify active mission thread liveness (with 4s grace window across native retry thread swaps)
    const uint32_t liveTid = g_activeMission ? findActiveThreadId(base, g_activeMission) : 0;
    if (liveTid != 0) {
        if (liveTid != g_activeTid) {
            AcquireSRWLockExclusive(&g_cpLock);
            g_activeTid = liveTid;
            ReleaseSRWLockExclusive(&g_cpLock);
        }
        g_missionGraceUntilMs = nowMs + 4000;
    } else if (g_activeMission != 0 && nowMs > g_missionGraceUntilMs) {
        cpLog("mission %08X ended", g_activeMission);
        if (g_replaySeenTid.load()) g_replayActivity.store(0);
        g_lastEmittedCp = 0;
        g_candCp = 0;
        g_triggerDeferred = false;
        AcquireSRWLockExclusive(&g_cpLock);
        // An unconfirmed restore of this mission is over: its marker and descriptor sync end with it.
        if (g_pendingRestoreConfirmMission == g_activeMission) {
            g_pendingRestoreConfirmMission = 0;
            g_pendingRestoreConfirmCp = 0;
        }
        if (g_lastRestoredMission == g_activeMission) g_needGcSyncRemaining = 0;
        g_activeMission = 0;
        g_activeTid = 0;
        g_cpOrd = 0;
        g_liveCp = 0;
        g_liveScene.clear();
        g_missionTriggerPos = PosSample{};
        ReleaseSRWLockExclusive(&g_cpLock);
    }

    // 4b. Deferred trigger capture (mission launched during / right after a load): first stable frame.
    if (g_triggerDeferred) {
        if (g_activeMission != g_triggerDeferredMission || nowMs > g_triggerDeferredUntilMs) {
            if (g_activeMission == g_triggerDeferredMission) {
                cpLog("mission %08X: no stable gameplay frame for trigger pos within %llums",
                      g_triggerDeferredMission, (unsigned long long)kDeferredTriggerWindowMs);
            }
            g_triggerDeferred = false;
        } else if (gameplayStable(nowMs, inRealGameplay, kStableGameplayMs) && plausiblePos(px, py, pz)) {
            PosSample s{true, px, py, pz, std::isfinite(headingRad) ? headingRad : 0.f, nowMs, 0.f, g_posSegment, false};
            if (g_triggerTentative.valid && dist2D(g_triggerTentative, px, py) <= kSamePlaceM) s = g_triggerTentative;
            setMissionTriggerPos(s);
            g_triggerDeferred = false;
            cpLog("mission %08X deferred trigger pos (%.1f, %.1f, %.1f)%s", g_activeMission, s.x, s.y, s.z,
                  s.tickMs < nowMs ? " (pre-gap sample confirmed)" : "");
        }
    }

    const uint32_t cpA = cpRead<uint32_t>(base + kActiveCpSlotARva);
    const uint32_t tickA = cpRead<uint32_t>(base + kActiveCpSlotARva + kActiveCpSlotATickOff);
    const uint32_t cpG = cpRead<uint32_t>(base + kCheckpointGlobalRva);

    if (g_activeMission == 0) {
        // Freeroam: track stale post-mission checkpoint globals & pre-trigger coordinates
        g_staleCpA = cpA;
        g_staleTickA = tickA;
        g_staleCpG = cpG;
        AcquireSRWLockExclusive(&g_cpLock);
        g_liveCp = 0;
        g_liveScene.clear();
        ReleaseSRWLockExclusive(&g_cpLock);

        if (gameplayStable(nowMs, inRealGameplay, kStableGameplayMs) && plausiblePos(px, py, pz) &&
            (nowMs - g_lastRingSampleMs >= kRingIntervalMs)) {
            pushFreeroamSample(nowMs, px, py, pz, headingRad);
        }
        return ev;
    }

    // 5. Mission is active: inspect live checkpoint & filter stale freeroam remnants
    const uint32_t rawCp = (cpA != 0) ? cpA : cpG;
    const bool isStale =
        (rawCp == 0) ||
        (cpA == 0 && cpG == g_staleCpG) ||
        (cpA != 0 && cpA == g_staleCpA && tickA == g_staleTickA);

    std::string scene = extractCleanScene(base + kActiveCpSlotARva + kActiveCpSlotASceneOff, kActiveCpSlotASceneMax);
    AcquireSRWLockExclusive(&g_cpLock);
    g_liveCp = isStale ? 0 : rawCp;
    g_liveScene = scene;
    ReleaseSRWLockExclusive(&g_cpLock);

    // Until the restored checkpoint shows up, any other value is a remnant of the previous run / the
    // loaded save (the stale baseline is only sampled in freeroam, which a load-time launch skips).
    bool awaitingRestore = false, isRestoredCp = false;
    AcquireSRWLockShared(&g_cpLock);
    awaitingRestore = g_pendingRestoreConfirmCp != 0 && g_pendingRestoreConfirmMission == g_activeMission &&
                      rawCp != g_pendingRestoreConfirmCp && nowMs - g_restoreNoticeMs < 20000;
    isRestoredCp = g_pendingRestoreConfirmCp != 0 && g_pendingRestoreConfirmMission == g_activeMission &&
                   rawCp == g_pendingRestoreConfirmCp;
    ReleaseSRWLockShared(&g_cpLock);

    if (liveTid != 0 && !isStale && !awaitingRestore && rawCp != 0 && rawCp != g_lastEmittedCp) {
        if (g_candCp != rawCp) {
            g_candCp = rawCp;
            g_candSinceMs = nowMs;
        } else if ((inRealGameplay || isRestoredCp) && (nowMs - g_candSinceMs >= 650)) {
            // The restored checkpoint is confirmed during cutscenes too: some checkpoints (Delizia CP 5
            // "backstage") are a cutscene that leads straight into the next one.
            g_lastEmittedCp = rawCp;
            g_candCp = 0;

            bool wasRestored = false;
            PosSample trig{};
            AcquireSRWLockExclusive(&g_cpLock);
            ++g_cpOrd;
            trig = g_missionTriggerPos;
            if (g_pendingRestoreConfirmCp == rawCp && g_pendingRestoreConfirmMission == g_activeMission) {
                wasRestored = true;
                g_pendingRestoreConfirmCp = 0;
                g_pendingRestoreConfirmMission = 0;
            } else if (g_lastRestoredMission == g_activeMission && rawCp != g_lastRestoredCp &&
                       g_needGcSyncRemaining > 0) {
                // The restored mission reached another checkpoint: its descriptor must not be pulled back.
                g_needGcSyncRemaining = 0;
            }
            ReleaseSRWLockExclusive(&g_cpLock);

            ev.valid = true;
            ev.wasRestored = wasRestored;
            ev.missionScript = g_activeMission;
            ev.missionTid = liveTid;
            ev.checkpointHash = rawCp;
            ev.ord = g_cpOrd;
            ev.scene = scene;
            ev.hasTriggerPos = trig.valid;
            ev.tx = trig.x;
            ev.ty = trig.y;
            ev.tz = trig.z;
            ev.theading = trig.heading;
        }
    }

    if (ev.valid && ev.wasRestored) onRestoredCheckpointConfirmed(ev);
    return ev;
}

RuntimeInfo getRuntimeInfo(uint64_t gameBase) {
    RuntimeInfo info{};
    info.hookInstalled = g_cpHookInstalled.load(std::memory_order_acquire);
    AcquireSRWLockShared(&g_cpLock);
    info.armed = g_armed.active;
    info.armedMission = g_armed.missionScript;
    info.armedCheckpoint = g_armed.checkpointHash;
    info.armedOrd = g_armed.ord;
    info.activeMissionScript = g_activeMission;
    info.activeMissionTid = g_activeTid;
    info.liveCheckpoint = g_liveCp;
    info.liveOrd = g_cpOrd;
    info.liveScene = g_liveScene;
    info.hasTriggerPos = g_missionTriggerPos.valid;
    info.tx = g_missionTriggerPos.x;
    info.ty = g_missionTriggerPos.y;
    info.tz = g_missionTriggerPos.z;
    info.theading = g_missionTriggerPos.heading;
    info.lastRestoredMission = g_lastRestoredMission;
    info.lastRestoredCp = g_lastRestoredCp;
    ReleaseSRWLockShared(&g_cpLock);
    info.playerCharacter = g_playerChar.load(std::memory_order_relaxed);
    info.requestPending = g_replayWatchScript.load(std::memory_order_acquire) != 0;
    info.requestStoryResume = info.requestPending && g_requestStory.load(std::memory_order_acquire);
    info.requestCharacter = info.requestPending ? g_requestChar.load(std::memory_order_acquire) : 0;
    (void)gameBase;
    return info;
}

DirectLaunchStatus tickDirectLaunch(uint64_t gameBase, uint32_t missionScript, uint32_t checkpointHash) {
    DirectLaunchStatus st{};
    const uintptr_t base = static_cast<uintptr_t>(gameBase);
    if (!base || !missionScript || !checkpointHash || !g_cpHookInstalled.load(std::memory_order_acquire)) {
        st.state = DirectLaunchState::Failed;
        st.detail = "launch hook not installed";
        return st;
    }
    if (g_direct.script != missionScript || g_direct.checkpoint != checkpointHash) {
        releaseDirectRef(base);
        g_direct = DirectLaunchCtx{};
        g_direct.script = missionScript;
        g_direct.checkpoint = checkpointHash;
    }
    const uint64_t nowMs = GetTickCount64();
    switch (g_direct.phase) {
    case 0: {
        if (findActiveThreadId(base, missionScript) != 0) {
            g_direct.phase = 3;
            st.detail = "mission thread already running";
            break;
        }
        g_direct.index = scriptResourceIndex(base, missionScript);
        const uint32_t category = cpRead<uint32_t>(base + kScriptStoreRva + kScriptStoreCategoryOff);
        if (g_direct.index == kScriptIndexMask || uint64_t(category) + g_direct.index >= kEmptyResourceRef) {
            g_direct.phase = 3;
            st.detail = "script not in the script store";
            break;
        }
        if (!scriptProgramLoaded(base, g_direct.index, missionScript) &&
            !assignScriptRef(base, g_direct.ref, category + g_direct.index, 0x28)) {
            g_direct.phase = 3;
            st.detail = "streaming routine unavailable";
            break;
        }
        cpLog("direct launch %08X: streaming script (index %u, ref %08X)", missionScript, g_direct.index, g_direct.ref);
        g_direct.startMs = nowMs;
        g_direct.phase = 1;
        [[fallthrough]];
    }
    case 1: {
        if (!scriptProgramLoaded(base, g_direct.index, missionScript)) {
            if (nowMs - g_direct.startMs > 20000) {
                g_direct.phase = 3;
                st.detail = "timed out streaming the script";
                break;
            }
            st.state = DirectLaunchState::Pending;
            return st;
        }
        // Redirect the hub relaunch of an activity script (see LaunchHijack). Only 8A6A62BF (waypoint-recording
        // helper): the hub relaunches it again once the mission thread ends. Core freeroam scripts (world
        // manager 4F929213, ambient core 074C5C69, ambient helper C66560E7) are never used as donors: if the hub
        // did not relaunch one, the world would stay without traffic / ambient until the next load.
        constexpr uint32_t kVictim = 0x8A6A62BFu;
        const uint32_t victim = kVictim;
        const uint32_t victimTid = findActiveThreadId(base, kVictim);
        if (!victimTid) {
            g_direct.phase = 3;
            st.detail = "hub activity 8A6A62BF not running (no safe script to relaunch)";
            break;
        }
        // Kill veto first (Recipe 1A): no script thread other than the mission itself may stop it.
        installTerminateVeto(base);
        AcquireSRWLockExclusive(&g_cpLock);
        g_hijack = LaunchHijack{true, victim, missionScript, 0, false};
        ReleaseSRWLockExclusive(&g_cpLock);
        SCRIPT::TERMINATE_THREAD(int(victimTid));
        cpLog("direct launch %08X: terminated hub activity %08X (tid=%u), waiting for its relaunch", missionScript,
              victim, victimTid);
        g_direct.startMs = nowMs;
        g_direct.phase = 4;
        st.state = DirectLaunchState::Pending;
        return st;
    }
    case 4: {
        AcquireSRWLockExclusive(&g_cpLock);
        const bool done = g_hijack.done;
        const uint32_t tid = g_hijack.tid;
        const bool rolledBack = g_hijack.rolledBack;
        const bool timedOut = !done && nowMs - g_direct.startMs > 10000;
        if (done || timedOut) g_hijack = LaunchHijack{};
        ReleaseSRWLockExclusive(&g_cpLock);
        if (done) {
            g_direct.tid = tid;
            g_direct.phase = tid ? 2 : 3;
            if (!tid) {
                st.detail = rolledBack ? "checkpoint splice failed: the hub activity relaunched unchanged"
                                       : "hijacked relaunch returned 0 or the checkpoint was disarmed";
            }
        } else if (timedOut) {
            g_direct.phase = 3;
            st.detail = "the hub did not relaunch its activity within 10 s";
        } else {
            st.state = DirectLaunchState::Pending;
            return st;
        }
        break;
    }
    default:
        break;
    }
    if (g_direct.phase == 2) {
        st.state = DirectLaunchState::Launched;
        st.tid = g_direct.tid;
    } else if (g_direct.phase == 3) {
        st.state = DirectLaunchState::Failed;
        if (st.detail.empty()) st.detail = "failed";
        releaseDirectRef(base);
    } else {
        st.state = DirectLaunchState::Pending;
    }
    return st;
}

void finishDirectLaunch(uint64_t gameBase) {
    const uintptr_t base = static_cast<uintptr_t>(gameBase);
    // The running thread keeps the program alive; our streaming reference is no longer needed once
    // the mission thread is gone (or the launch never happened).
    if (g_direct.phase == 0 || g_direct.phase == 1 || g_direct.phase == 4) return;
    if (g_direct.phase == 2) {
        const uint64_t nowMs = GetTickCount64();
        if (findActiveThreadId(base, g_direct.script) != 0) {
            g_direct.goneSinceMs = 0;
            return;
        }
        if (g_direct.goneSinceMs == 0) g_direct.goneSinceMs = nowMs;
        if (nowMs - g_direct.goneSinceMs < 30000) return;
        KillVeto ended{};
        AcquireSRWLockExclusive(&g_cpLock);
        if (g_veto.tid == g_direct.tid) {
            ended = g_veto;
            g_veto = KillVeto{};
        }
        ReleaseSRWLockExclusive(&g_cpLock);
        releaseVetoPin(base, ended);
        cpLog("direct launch %08X: mission thread gone, script reference%s released (hub stops vetoed: "
              "exit requests %u, terminations %u)", g_direct.script, ended.tid ? " and args pin" : "",
              ended.vetoed[kVetoRequestExit], ended.vetoed[kVetoTerminate]);
    }
    releaseDirectRef(base);
    g_direct = DirectLaunchCtx{};
}


// ---- Mission Replay R-A ---------------------------------------------------------------------------

namespace {

struct UiSubProbe {
    bool ok = false;            // registry found and walked
    uint32_t groups = 0;
    uint32_t used = 0;          // live channel subscriptions
    uint32_t ctrlMismatch = 0;  // full slots whose control byte is not channel & 0x7F (layout check)
    bool replayRequest = false;
    bool replayResponse = false;
    uint32_t keys[16] = {};     // first channels found (log sample)
    uint32_t keyCount = 0;
};

bool readGroup(uintptr_t at, uint8_t (&out)[kScriptUiSubGroupStride]) {
    if (!cpReadable(at, sizeof(out))) return false;
    DD_TRY {
        std::memcpy(out, reinterpret_cast<const void*>(at), sizeof(out));
    } DD_EXCEPT {
        return false;
    }
    return true;
}

// Walks the script UI channel subscription table (read only, no lock: diagnostic snapshot).
UiSubProbe probeScriptUiSubscriptions(uintptr_t base) {
    UiSubProbe p{};
    const uintptr_t reg = cpRead<uintptr_t>(base + kScriptUiSubRegistryPtrRva);
    if (!reg) return p;
    p.groups = cpRead<uint32_t>(reg + kScriptUiSubGroupCountOff);
    const uintptr_t groups = cpRead<uintptr_t>(reg + kScriptUiSubGroupsOff);
    if (!groups || p.groups == 0 || p.groups > 0x10000 || (p.groups & (p.groups - 1)) != 0) return p;
    uint8_t g[kScriptUiSubGroupStride];
    for (uint32_t gi = 0; gi < p.groups; ++gi) {
        if (!readGroup(groups + uint64_t(gi) * kScriptUiSubGroupStride, g)) return p;
        for (uint32_t i = 0; i < 16; ++i) {
            if (g[i] & 0x80) continue;  // empty / deleted
            uint32_t key = 0;
            std::memcpy(&key, g + 0x10 + i * kScriptUiSubRecordStride, sizeof(key));
            ++p.used;
            if (g[i] != (key & 0x7F)) ++p.ctrlMismatch;
            if (key == kReplayRequestChannel) p.replayRequest = true;
            if (key == kReplayResponseChannel) p.replayResponse = true;
            if (p.keyCount < 16) p.keys[p.keyCount++] = key;
        }
    }
    p.ok = true;
    return p;
}

// UiEventMgr::Post(mgr, channel, msg): msg = {u32 type, u32 value, u32 tag, u32 0, u32 0} (0x18 bytes).
// The stock C++ builder (0x02325920) puts the value at +4 and a source tag at +8, while the script
// receivers read +8 (func_1d78fd: ptr_get_i32 8): the value goes in both.
bool callUiPost(uintptr_t base, uint32_t channel, uint32_t value) {
    static const uint8_t kSig[] = {0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x56, 0x57, 0x55, 0x53};
    const uintptr_t mgr = cpRead<uintptr_t>(base + kUiEventMgrPtrRva);
    if (!mgr || !codeMatches(base + kUiEventMgrPostRva, kSig)) return false;
    alignas(16) uint32_t msg[8] = {kUiMsgAccepted, value, value, 0, 0, 0, 0, 0};
    using PostFn = void (DD_GAMEABI*)(uintptr_t, uint32_t, const void*);
    reinterpret_cast<PostFn>(base + kUiEventMgrPostRva)(mgr, channel, msg);
    return true;
}

// ---- Story Resume: character switch in the live session ----------
// The flow's own schema (0E8E47D1::func_198502 / func_2428a7), also Kerosene's takeControl (tested with
// Lucia): CHANGE_PLAYER_PED(player, persistent character ped, TRUE, FALSE, FALSE). Non-blocking: one step per
// call of tickReplayLaunch.
constexpr uint64_t kNativeChangePlayerPed = 0x0AB768C90340657Cull;
struct CharSwitch {
    uint32_t target = 0;
    int step = 0;
    uint64_t startMs = 0;
    uint64_t stepMs = 0;
    Entity pc;
    Ped ped;
};
enum class SwitchResult { Pending, Done, Failed };

bool pedExists(const Ped& p) { return p.valid() && ENTITY::DOES_ENTITY_EXIST(p) != FALSE; }

SwitchResult tickCharSwitch(CharSwitch& s, uint64_t nowMs, const char*& why) {
    if (!s.startMs) s.startMs = s.stepMs = nowMs;
    if (nowMs - s.startMs > 15000) {
        why = "timed out";
        return SwitchResult::Failed;
    }
    switch (s.step) {
    case 0: {
        const uint32_t cur = currentPlayerCharacter();
        if (cur == s.target) return SwitchResult::Done;
        if (STREAMING::IS_PLAYER_SWITCH_IN_PROGRESS()) return SwitchResult::Pending;
        s.pc = PERSCHAR::VI_GET_PERSISTENT_CHARACTER(s.target);
        if (!s.pc.valid()) s.pc = PERSCHAR::_CREATE_PERSISTENT_CHARACTER(s.target);
        if (!s.pc.valid() || !PERSCHAR::_IS_PERSISTENT_CHARACTER_VALID(s.pc)) {
            why = "persistent character not available";
            return SwitchResult::Failed;
        }
        s.ped = PERSCHAR::_GET_PERSCHAR_PED_INDEX(s.pc);
        const bool spawned = pedExists(s.ped);
        if (!spawned) PERSCHAR::_FORCE_SPAWN_PERSCHAR(s.pc);
        cpLog("story resume: switching %s (%08X) -> %s%s", characterName(cur), cur, characterName(s.target),
              spawned ? "" : " (spawning the persistent character)");
        s.step = spawned ? 2 : 1;
        s.stepMs = nowMs;
        return SwitchResult::Pending;
    }
    case 1:
        s.ped = PERSCHAR::_GET_PERSCHAR_PED_INDEX(s.pc);
        if (pedExists(s.ped)) {
            s.step = 2;
            s.stepMs = nowMs;
        } else if (nowMs - s.stepMs > 3000) {
            why = "the persistent character did not spawn within 3 s";
            return SwitchResult::Failed;
        }
        return SwitchResult::Pending;
    case 2:
        if (STREAMING::IS_PLAYER_SWITCH_IN_PROGRESS()) return SwitchResult::Pending;
        if (!pedExists(s.ped)) {
            why = "the persistent character ped vanished";
            return SwitchResult::Failed;
        }
        vh::invoke<uint64_t>(kNativeChangePlayerPed, PLAYER::GET_PLAYER_INDEX(), s.ped, TRUE, FALSE, FALSE);
        s.step = 3;
        s.stepMs = nowMs;
        return SwitchResult::Pending;
    default: {
        const Ped me = PLAYER::PLAYER_PED_ID();
        if (me == s.ped) {
            // Peds the game spawns for scripts can come out invisible (Kerosene game.cpp).
            if (!ENTITY::IS_ENTITY_VISIBLE(me)) ENTITY::SET_ENTITY_VISIBLE(me, TRUE);
            const uint32_t now = currentPlayerCharacter();
            g_playerChar.store(now, std::memory_order_relaxed);
            cpLog("story resume: player is now %s (character hash %08X%s)", characterName(s.target), now,
                  now == s.target ? "" : ", WARNING: VI_GET_PLAYER_CHARACTER_HASH did not follow the ped");
            return SwitchResult::Done;
        }
        if (nowMs - s.stepMs > 1500) {
            why = "control did not move to the character (CHANGE_PLAYER_PED)";
            return SwitchResult::Failed;
        }
        return SwitchResult::Pending;
    }
    }
}

struct ReplayCtx {
    uint32_t script = 0;
    uint32_t missionId = 0;
    // 0 wait for the revived receiver, 5 prepare (mode, character, builder flags) and post, 1 request posted,
    // 2 waiting for the launch, 3 launched, 4 failed
    int phase = 0;
    uint64_t startMs = 0;
    uint64_t postedMs = 0;
    uint64_t lastProbeMs = 0;
    uint32_t base[kBridgeCodes] = {};  // bridge event counters when the request was posted
    std::string failDetail;
    // v3.1 (snapshot of the armed spec when the request is prepared)
    bool modeTaken = false;
    bool story = false;
    uint32_t character = 0;
    CharSwitch sw;
    bool builderRestored = false;
    bool finished = false;  // end-of-request cleanup done
    std::string probe;      // receiver probe summary (posting log)
};
ReplayCtx g_replay;  // script fiber only

std::string probeSummary(const UiSubProbe& p) {
    std::string keys;
    for (uint32_t i = 0; i < p.keyCount; ++i) {
        char b[12];
        snprintf(b, sizeof(b), "%s%08X", i ? " " : "", p.keys[i]);
        keys += b;
    }
    char line[400];
    snprintf(line, sizeof(line), "registry ok=%d groups=%u subscriptions=%u ctrlMismatch=%u replay(14B6FFAA)=%d "
             "dialog(6BAD79F2)=%d sample=[%s]", int(p.ok), p.groups, p.used, p.ctrlMismatch, int(p.replayRequest),
             int(p.replayResponse), keys.c_str());
    return line;
}

uint32_t bridgeEventsSince(const ReplayCtx& c, uint32_t code) {
    return g_bridgeCount[code].load(std::memory_order_acquire) - c.base[code];
}

}  // namespace

void setStoryMissionDone(bool done) { g_storyMissionDone.store(done, std::memory_order_release); }

ReplayLaunchStatus tickReplayLaunch(uint64_t gameBase, uint32_t missionScript, uint32_t missionIdHash) {
    using namespace deardiary_scrasm;
    ReplayLaunchStatus st{};
    const uintptr_t base = static_cast<uintptr_t>(gameBase);
    if (!base || !missionScript || !missionIdHash || !g_cpHookInstalled.load(std::memory_order_acquire)) {
        st.state = ReplayLaunchState::Failed;
        st.detail = "launch hook not installed or no mission id";
        return st;
    }
    // An armed line can contain the location hash for Checking Out, a transcription
    // error for Slam Dunk, or the alias hash (joaat("rob_boat")) for Crosstown Traffic.
    if (missionScript == 0x0B496285 && missionIdHash == 0x0A2F20F8) missionIdHash = 0x23BF8778;
    if (missionScript == 0x12A06BC0 && missionIdHash == 0x91E5C1AD) missionIdHash = 0x91E56EAD;
    if (missionScript == 0xB87825F4 && missionIdHash == 0x37BF7E80) missionIdHash = 0x8D56C37D;
    if (g_replay.script != missionScript || g_replay.missionId != missionIdHash || g_replay.phase == 3 ||
        g_replay.phase == 4) {
        g_replay = ReplayCtx{};
        g_replay.script = missionScript;
        g_replay.missionId = missionIdHash;
    }
    const uint64_t nowMs = GetTickCount64();
    switch (g_replay.phase) {
    case 0: {
        if (!g_replay.startMs) g_replay.startMs = nowMs;
        if (nowMs - g_replay.lastProbeMs < 1000) break;
        g_replay.lastProbeMs = nowMs;
        // Normally already applied at the main launch; late here only if the hook missed the boot launch.
        // (Script fiber: safe to patch the hub bytecode here.)
        const bool patched = applyReplayPatch(base, "replay request", false);
        const UiSubProbe p = probeScriptUiSubscriptions(base);
        const bool created = g_bridgeCount[kBridgeClassCreated].load(std::memory_order_acquire) != 0;
        if (!patched || !p.ok || !p.replayRequest) {
            if (nowMs - g_replay.startMs < 10000) break;
            cpLog("native replay %08X: receiver not live (patch %d, class 1182 created %d): %s", missionScript,
                  int(patched), int(created), probeSummary(p).c_str());
            g_replay.phase = 4;
            g_replay.failDetail = !patched ? "native replay patch not applied"
                                  : !created ? "class 1182 not created: the main init ran before the patch (load a save)"
                                             : "class 1182 created but not subscribed to the replay channel";
            break;
        }
        g_replay.probe = probeSummary(p);
        g_replay.phase = 5;
    }
        [[fallthrough]];
    case 5: {
        // Mode of this request: the armed spec of the mission now (the splice disarms it later).
        if (!g_replay.modeTaken) {
            const ArmedSpec a = getArmedCheckpoint();
            const bool mine = a.active && a.missionScript == missionScript;
            g_replay.modeTaken = true;
            g_replay.story = mine && a.storyResume && !g_storyMissionDone.load(std::memory_order_acquire);
            if (mine && a.storyResume && !g_replay.story)
                cpLog("story resume: %08X is already finished in this save, running it as a Replay", missionScript);
            g_replay.character = mine ? resolveCharacter(a.charChoice, a.missionDefaultChar) : 0;
            g_replay.sw = CharSwitch{};
            g_replay.sw.target = g_replay.character;
            cpLog("native %s %08X: character %s (choice %u, mission default %u), loadout \"%s\"",
                  g_replay.story ? "story resume" : "replay", missionScript, characterName(g_replay.character),
                  mine ? a.charChoice : 0, mine ? a.missionDefaultChar : 0,
                  deardiary_loadout::presetName(mine ? a.loadoutPreset : 0));
        }
        if (g_replay.story) {
            // Live session: the character must be right before the hub launches (no reload will pick it).
            if (g_replay.character) {
                const char* why = nullptr;
                const SwitchResult r = tickCharSwitch(g_replay.sw, nowMs, why);
                if (r == SwitchResult::Pending) break;
                if (r == SwitchResult::Failed) {
                    g_replay.phase = 4;
                    g_replay.failDetail = std::string("Story Resume: switch to ") + characterName(g_replay.character) +
                                          " failed (" + (why ? why : "?") + ")";
                    break;
                }
            }
            if (!setBuilderStoryFlags(base, true, "story resume request")) {
                g_replay.phase = 4;
                g_replay.failDetail = "Story Resume unavailable: 08D17348 request builder bytes differ";
                break;
            }
            if (!setGoalContextFix(base, true, "story resume request")) {
                setBuilderStoryFlags(base, false, "story resume unavailable");
                g_replay.phase = 4;
                g_replay.failDetail = "Story Resume unavailable: 08D17348 goal context bytes differ";
                break;
            }
        } else {
            // Replay sandbox: vanilla builder (a Story Resume interrupted before the hand-over could have left it),
            // forced character written into the main init of the reload.
            setBuilderStoryFlags(base, false, "replay request");
            g_mainCharArmed.store(g_replay.character, std::memory_order_release);
        }
        for (uint32_t i = 0; i < kBridgeCodes; ++i) g_replay.base[i] = g_bridgeCount[i].load(std::memory_order_acquire);
        g_replayActivity.store(0);
        g_replaySeenTid.store(0, std::memory_order_relaxed);
        g_requestStory.store(g_replay.story, std::memory_order_release);
        g_requestChar.store(g_replay.character, std::memory_order_release);
        g_replayRunnerSeen.store(false, std::memory_order_release);
        g_storyRuleFalseMs.store(0, std::memory_order_release);
        g_storyAdopted.store(0, std::memory_order_release);
        g_storyPreflightSeen.store(0, std::memory_order_release);
        // Closed until the replay reload relaunches the main / the activity is registered (P2-7).
        g_replayLaunchGate.store(false, std::memory_order_release);
        g_replayWatchScript.store(missionScript, std::memory_order_release);
        if (!callUiPost(base, kReplayRequestChannel, missionIdHash)) {
            g_replay.phase = 4;
            g_replay.failDetail = "UiEventMgr::Post signature mismatch";
            break;
        }
        cpLog("native %s %08X: posted {%08X, mission id %08X} on channel %08X (%s)",
              g_replay.story ? "story resume" : "replay", missionScript, kUiMsgAccepted, missionIdHash,
              kReplayRequestChannel, g_replay.probe.c_str());
        g_replay.postedMs = nowMs;
        g_replay.phase = 1;
        break;
    }
    case 1:
        // The revived receiver answers within a few frames: request seen -> lookup -> confirmed -> task.
        if (bridgeEventsSince(g_replay, kBridgeLookup) && !g_bridgeValue[kBridgeLookup].load(std::memory_order_relaxed)) {
            g_replay.phase = 4;
            g_replay.failDetail = "mission id not found in the content database (func_049a45)";
        } else if (bridgeEventsSince(g_replay, kBridgeRunner)) {
            cpLog(g_replay.story ? "native story resume %08X: request handed to the hub, launch in the live session"
                                 : "native replay %08X: replay request handed to the hub, waiting for the reload and the launch",
                  missionScript);
            g_replay.phase = 2;
        } else if (nowMs - g_replay.postedMs > 8000) {
            g_replay.phase = 4;
            g_replay.failDetail = bridgeEventsSince(g_replay, kBridgeRequestSeen)
                                      ? "request seen but not confirmed"
                                      : "the replay receiver did not run (UI message not delivered)";
        }
        break;
    case 2: {
        // Story Resume: the hub has built and read the request dictionary once its activity reaches 2DD995.
        if (g_replay.story && !g_replay.builderRestored && g_replayActivity.load() != 0) {
            g_replay.builderRestored = setBuilderStoryFlags(base, false, "the hub read the request");
        }
        const uint32_t tid = g_replaySeenTid.load(std::memory_order_acquire);
        if (tid) {
            g_replay.phase = 3;
            st.tid = tid;
            break;
        }
        const uint64_t ruleFalseMs = g_storyRuleFalseMs.load(std::memory_order_acquire);
        if (g_replay.story && ruleFalseMs && nowMs - ruleFalseMs > 10000) {
            g_replay.phase = 4;
            g_replay.failDetail = "Story Resume: the story cannot start this mission now (activation rule 898283EB "
                                  "false: already done, not unlocked yet or wrong character)";
            break;
        }
        const uint64_t timeoutMs = g_replay.story ? 15000 : 240000;  // story resume has no save reload
        if (nowMs - g_replay.postedMs > timeoutMs) {  // fade + save reload + hub launch
            g_replay.phase = 4;
            g_replay.failDetail = g_replay.story
                                      ? "Story Resume: the hub did not launch the mission in time (activity did not start in live session)"
                                      : "no launch of the mission within 240 s of the replay request";
        }
        break;
    }
    default:
        break;
    }
    st.handedToHub = g_replay.phase == 2;
    st.storyResume = g_replay.story;
    st.character = g_replay.character;
    if ((g_replay.phase == 3 || g_replay.phase == 4) && !g_replay.finished) {
        // End of the request: per-request bytecode back to vanilla (the dictionary is built, the main init of
        // the reload has run or will not run for this request).
        g_replay.finished = true;
        setBuilderStoryFlags(base, false, g_replay.phase == 3 ? "request launched" : "request failed");
        g_mainCharArmed.store(0, std::memory_order_release);
        restoreMainStartChar(g_replay.phase == 3 ? "replay launched" : "replay failed");
        setGoalContextFix(base, false, g_replay.phase == 3 ? "request launched" : "request failed");
        setStartEventFix(base, 1, g_replay.phase == 3 ? "request launched" : "request failed");
        if (g_replay.story && g_storyAdopted.load() != 0) releaseHubLaunchLock();
    }
    if (g_replay.phase == 3) {
        st.state = ReplayLaunchState::Launched;
        st.tid = g_replaySeenTid.load(std::memory_order_relaxed);
        st.detail = g_replaySeenSpliced.load(std::memory_order_relaxed) ? "checkpoint spliced" : "no checkpoint splice";
        if (g_replay.story) st.detail += " (story resume)";
        g_replayWatchScript.store(0, std::memory_order_release);
        g_replayLaunchGate.store(false, std::memory_order_release);
    } else if (g_replay.phase == 4) {
        st.state = ReplayLaunchState::Failed;
        g_replayActivity.store(0);
        st.detail = g_replay.failDetail.empty() ? "failed" : g_replay.failDetail;
        g_replayWatchScript.store(0, std::memory_order_release);
        g_replayLaunchGate.store(false, std::memory_order_release);
    }
    return st;
}

uint32_t findScriptThread(uint64_t gameBase, uint32_t scriptHash) {
    return gameBase ? findActiveThreadId(static_cast<uintptr_t>(gameBase), scriptHash) : 0;
}

void terminateScriptThread(uint32_t tid) {
    if (!tid) return;
    const DWORD prev = g_killBypassTid.exchange(GetCurrentThreadId(), std::memory_order_acq_rel);
    SCRIPT::TERMINATE_THREAD(int(tid));
    g_killBypassTid.store(prev, std::memory_order_release);
}

#endif  // DEARDIARY_CP_SPLICER_ONLY

}  // namespace deardiary_cp
