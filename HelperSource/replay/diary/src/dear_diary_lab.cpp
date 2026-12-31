// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 githmagl - Dear Diary, https://github.com/githmagl/dear-diary (additional terms: NOTICE.md)
// Dear Diary — Checkpoint Lab (R&D) Module v2
//
// Research-only, read-only, VirtualQuery-guarded runtime inspector for GTA VI (build 1794606036 / RAGE 9):
//   - Computes exact RAGE 9 GC heap bounds: [heapBase, heapBase + (pages<<16) + extra]
//   - Walks the real StaticRootRange table at GcRootMgr + 0x39C8 / +0x39D0 (stride 0x28: begin, end, flags)
//     which holds all RAGE 9 script static/global areas (both raw values and GC object pointers!)
//   - Directly hunts in RAM for the live checkpoint hash (kCheckpointGlobalRva) and active mission scriptHashes
//     inside StaticRootRanges, root GC objects, and 1-hop child GC objects, dumping surrounding struct context
//   - Computes automatic thread + static/GC field diffs against the previous snapshot into save_diary/lab/.
//
// The Lab is EXCLUDED from production builds: the heavy implementation is compiled only with
// DEARDIARY_ENABLE_LAB defined (e.g. /DDEARDIARY_ENABLE_LAB). Without it, lightweight no-op stubs keep
// the same symbols so dear_diary.cpp links unchanged.
//
// The production checkpoint interceptor / tracker (namespace deardiary_cp) lives in
// src/dear_diary_checkpoint.cpp; all RVAs come from include/dear_diary_rva.h.
#define NOMINMAX
#include "dear_diary_rva.h"

#include <cstdint>
#include <string>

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

#ifdef DEARDIARY_ENABLE_LAB

#include <windows.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace deardiary_lab {

using namespace deardiary_rva;

namespace {

bool isReadableRange(uint64_t addr, size_t n) {
    if (addr < 0x10000 || addr > 0x7FFFFFFFFFFFull || n == 0 || n > 0x400000) return false;
    uint64_t cur = addr;
    const uint64_t end = addr + n;
    while (cur < end) {
        MEMORY_BASIC_INFORMATION mi{};
        if (!VirtualQuery(reinterpret_cast<const void*>(cur), &mi, sizeof(mi))) return false;
        if (mi.State != MEM_COMMIT) return false;
        const DWORD p = mi.Protect;
        if ((p & (PAGE_NOACCESS | PAGE_GUARD)) != 0) return false;
        const DWORD rd = PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY |
                         PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
        if ((p & rd) == 0) return false;
        const uint64_t regEnd = reinterpret_cast<uint64_t>(mi.BaseAddress) + mi.RegionSize;
        if (regEnd <= cur) return false;
        cur = regEnd;
    }
    return true;
}

bool safePeek(uint64_t addr, void* out, size_t n) {
    if (!isReadableRange(addr, n)) return false;
    __try {
        memcpy(out, reinterpret_cast<const void*>(addr), n);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

template <typename T>
bool safeVal(uint64_t addr, T* out) {
    return safePeek(addr, out, sizeof(T));
}

bool isPrintableAscii(uint8_t c) { return (c >= 0x20 && c <= 0x7E); }

std::string findAsciiHint(const uint8_t* buf, size_t len, size_t minLen = 5) {
    std::string best;
    size_t i = 0;
    while (i < len) {
        if (!isPrintableAscii(buf[i])) {
            ++i;
            continue;
        }
        size_t j = i;
        while (j < len && isPrintableAscii(buf[j]) && (j - i) < 64) ++j;
        if (j - i >= minLen && j < len && buf[j] == 0) {
            bool hasAlpha = false;
            bool ok = true;
            for (size_t k = i; k < j; ++k) {
                uint8_t c = buf[k];
                if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')) hasAlpha = true;
                if (!(isalnum(c) || c == '_' || c == '.' || c == '/' || c == '-' || c == ':' || c == ' ')) {
                    ok = false;
                    break;
                }
            }
            if (hasAlpha && ok && (j - i) > best.size()) {
                best.assign(reinterpret_cast<const char*>(buf + i), j - i);
            }
        }
        i = j + 1;
    }
    return best;
}

std::string probeTypeName(uint64_t typeDesc) {
    uint8_t raw[0x100] = {};
    if (!safePeek(typeDesc, raw, sizeof(raw))) return "";
    std::string direct = findAsciiHint(raw, sizeof(raw), 4);
    if (!direct.empty()) return direct;
    for (size_t off = 0; off < 0x80; off += 8) {
        uint64_t ptr = 0;
        memcpy(&ptr, raw + off, 8);
        if (ptr < 0x10000000ull || ptr > 0x7FFFFFFFFFFFull) continue;
        uint8_t sbuf[64] = {};
        if (!safePeek(ptr, sbuf, sizeof(sbuf))) continue;
        size_t n = 0;
        bool hasAlpha = false;
        while (n < 60 && sbuf[n] != 0) {
            uint8_t c = sbuf[n];
            if (!(isalnum(c) || c == '_' || c == '.' || c == ':' || c == '/' || c == '<' || c == '>')) {
                n = 0;
                break;
            }
            if (isalpha(c)) hasAlpha = true;
            ++n;
        }
        if (n >= 4 && sbuf[n] == 0 && hasAlpha) {
            return std::string(reinterpret_cast<const char*>(sbuf), n);
        }
    }
    return "";
}

struct HeapBounds {
    uint64_t base = 0;
    uint64_t end = 0;
    uint64_t tenured = 0;
    bool contains(uint64_t addr) const {
        if (addr < 0x10000) return false;
        if (base > 0x10000 && end > base && addr >= base && addr < end) return true;
        if (tenured > 0x10000 && addr >= tenured && addr < tenured + kGcTenuredSize) return true;
        return false;
    }
};

HeapBounds readHeapBounds(uint64_t gameBase) {
    HeapBounds hb{};
    uint64_t pages = 0, extra = 0;
    safeVal(gameBase + kGcHeapBaseRva, &hb.base);
    safeVal(gameBase + kGcHeapPagesRva, &pages);
    safeVal(gameBase + kGcHeapExtraRva, &extra);
    safeVal(gameBase + kGcTenuredRva, &hb.tenured);
    if (hb.base > 0x10000) {
        uint64_t sz = (pages << 16) + extra;
        if (sz < 0x200000ull || sz > 0x40000000ull) sz = 0x2000000ull;
        hb.end = hb.base + sz;
    }
    return hb;
}

struct ThreadRec {
    uint32_t threadId = 0;
    uint32_t scriptHash = 0;
    uint8_t state = 0;
    uint64_t ptr = 0;
    std::string hint;
};

struct RootObjRec {
    std::string source;        // "srange[r]+0xOFF" or "child(...)"
    uint64_t objAddr = 0;
    uint64_t typeDesc = 0;
    uint32_t typeFlags = 0;
    uint32_t objSize = 0;
    std::string typeName;
    std::vector<uint8_t> bytes;  // up to 512 bytes
};

struct StaticRangeRec {
    uint32_t index = 0;
    uint64_t begin = 0;
    uint64_t end = 0;
    uint64_t flags = 0;
    std::vector<uint8_t> bytes;  // raw bytes if size <= 64 KB
};

struct Snapshot {
    std::string tag;
    std::string fileStem;
    uint8_t missionFlag = 0;
    int32_t checkpointVal = 0;
    float px = 0.f, py = 0.f, pz = 0.f;
    HeapBounds heap{};
    uint64_t gcRootMgr = 0;
    uint32_t staticRangeCount = 0;
    std::vector<ThreadRec> threads;
    std::vector<StaticRangeRec> ranges;
    std::vector<RootObjRec> roots;
};

SRWLOCK g_labLock = SRWLOCK_INIT;
Snapshot g_prevSnap;
bool g_hasPrevSnap = false;
int g_snapCounter = 0;

bool writeTextFile(const std::wstring& path, const std::string& content) {
    FILE* f = _wfopen(path.c_str(), L"wb");
    if (!f) return false;
    bool ok = content.empty() || fwrite(content.data(), 1, content.size(), f) == content.size();
    fclose(f);
    return ok;
}

std::string dumpDwordsAround(const uint8_t* data, size_t len, size_t hitOff) {
    size_t start = (hitOff >= 32) ? ((hitOff - 32) & ~size_t(3)) : 0;
    size_t stop = std::min(len, (hitOff + 96) & ~size_t(3));
    std::string out;
    char tmp[128];
    for (size_t off = start; off + 4 <= stop; off += 4) {
        uint32_t v = 0;
        memcpy(&v, data + off, 4);
        if ((off - start) % 16 == 0) {
            snprintf(tmp, sizeof(tmp), "\n      +0x%04zX:", off);
            out += tmp;
        }
        snprintf(tmp, sizeof(tmp), " %s%08X", (off == hitOff ? "*" : " "), v);
        out += tmp;
    }
    return out;
}

std::string hexPreview(const std::vector<uint8_t>& b, size_t maxBytes = 48) {
    const size_t n = std::min(b.size(), maxBytes);
    std::string out;
    out.reserve(n * 3);
    char tmp[8];
    for (size_t i = 0; i < n; ++i) {
        snprintf(tmp, sizeof(tmp), "%02X", b[i]);
        if (i && (i % 4 == 0)) out.push_back(' ');
        out += tmp;
    }
    return out;
}

bool inspectHeapObj(const std::string& src, uint64_t rawPtr, const HeapBounds& hb,
                    std::unordered_set<uint64_t>& seenObjs,
                    std::unordered_map<uint64_t, std::string>& typeNameCache,
                    std::vector<RootObjRec>& out, size_t maxRead = 512) {
    const uint64_t obj = rawPtr & 0x00FFFFFFFFFFFFFFull;
    if (!hb.contains(obj)) return false;
    if (!seenObjs.insert(obj).second) return false;

    uint64_t typeDesc = 0;
    if (!safeVal(obj, &typeDesc) || typeDesc < 0x10000) return false;

    uint32_t tflags = 0;
    uint16_t tsize = 0;
    safeVal(typeDesc + 0x6C, &tflags);
    safeVal(typeDesc + 0x70, &tsize);

    RootObjRec r;
    r.source = src;
    r.objAddr = obj;
    r.typeDesc = typeDesc;
    r.typeFlags = tflags;
    r.objSize = tsize;
    auto it = typeNameCache.find(typeDesc);
    if (it != typeNameCache.end()) {
        r.typeName = it->second;
    } else {
        r.typeName = probeTypeName(typeDesc);
        typeNameCache[typeDesc] = r.typeName;
    }

    size_t readLen = (tsize >= 8 && tsize <= 4096) ? size_t(tsize) : 128;
    if (readLen > maxRead) readLen = maxRead;
    r.bytes.resize(readLen, 0);
    if (!safePeek(obj, r.bytes.data(), readLen)) {
        r.bytes.clear();
        return false;
    }
    out.push_back(std::move(r));
    return true;
}

std::string huntTargetValues(const Snapshot& snap) {
    std::string out;
    char line[512];
    const uint32_t cpTarget = static_cast<uint32_t>(snap.checkpointVal);
    std::unordered_set<uint32_t> threadHashes;
    for (const auto& t : snap.threads) {
        if (t.scriptHash != 0) threadHashes.insert(t.scriptHash);
    }

    int cpHits = 0;
    int thrHits = 0;

    // 1. Scan raw StaticRootRange buffers
    for (const auto& sr : snap.ranges) {
        const size_t n = sr.bytes.size();
        for (size_t off = 0; off + 4 <= n; off += 4) {
            uint32_t v = 0;
            memcpy(&v, sr.bytes.data() + off, 4);
            if (cpTarget != 0 && v == cpTarget && cpHits < 60) {
                ++cpHits;
                snprintf(line, sizeof(line),
                         "  [CP MATCH] srange[%u] addr=0x%llX +0x%zX (rangeSize=%zu flags=0x%llX) == cp 0x%08X:%s\n",
                         sr.index, (unsigned long long)(sr.begin + off), off, n,
                         (unsigned long long)sr.flags, cpTarget,
                         dumpDwordsAround(sr.bytes.data(), n, off).c_str());
                out += line;
            } else if (threadHashes.count(v) && thrHits < 40) {
                ++thrHits;
                snprintf(line, sizeof(line),
                         "  [THR MATCH] srange[%u] addr=0x%llX +0x%zX == scriptHash 0x%08X:%s\n",
                         sr.index, (unsigned long long)(sr.begin + off), off, v,
                         dumpDwordsAround(sr.bytes.data(), n, off).c_str());
                out += line;
            }
        }
    }

    // 2. Scan GC root objects & 1-hop children
    for (const auto& r : snap.roots) {
        const size_t n = r.bytes.size();
        for (size_t off = 8; off + 4 <= n; off += 4) {
            uint32_t v = 0;
            memcpy(&v, r.bytes.data() + off, 4);
            if (cpTarget != 0 && v == cpTarget && cpHits < 60) {
                ++cpHits;
                snprintf(line, sizeof(line),
                         "  [CP MATCH] %s obj=0x%llX type=0x%llX(%s) size=%u +0x%zX == cp 0x%08X:%s\n",
                         r.source.c_str(), (unsigned long long)r.objAddr, (unsigned long long)r.typeDesc,
                         r.typeName.empty() ? "?" : r.typeName.c_str(), r.objSize, off, cpTarget,
                         dumpDwordsAround(r.bytes.data(), n, off).c_str());
                out += line;
            } else if (threadHashes.count(v) && thrHits < 40) {
                ++thrHits;
                snprintf(line, sizeof(line),
                         "  [THR MATCH] %s obj=0x%llX type=0x%llX(%s) size=%u +0x%zX == scriptHash 0x%08X:%s\n",
                         r.source.c_str(), (unsigned long long)r.objAddr, (unsigned long long)r.typeDesc,
                         r.typeName.empty() ? "?" : r.typeName.c_str(), r.objSize, off, v,
                         dumpDwordsAround(r.bytes.data(), n, off).c_str());
                out += line;
            }
        }
    }

    if (out.empty()) out = "  (no direct matches in StaticRootRanges)\n";
    return out;
}

// Fast direct scan of the entire RAGE 9 GC Heap (~13 MB) + game .data/.bss for cpHash & mission scriptHashes
std::string scanMemoryForCheckpoint(uint64_t gameBase, const HeapBounds& hb, uint32_t cpTarget,
                                    const std::vector<ThreadRec>& threads) {
    std::string out;
    char line[512];
    std::unordered_set<uint32_t> missionHashes;
    for (const auto& t : threads) {
        if (t.scriptHash != 0 && t.scriptHash != 0x5B5EEFFEu) missionHashes.insert(t.scriptHash);
    }

    auto scanRegion = [&](const char* label, uint64_t startAddr, uint64_t endAddr, int maxCp, int maxThr) {
        if (startAddr < 0x10000 || endAddr <= startAddr) return;
        const size_t chunkSz = 0x10000;  // 64 KB chunks
        std::vector<uint8_t> buf(chunkSz);
        int cpFound = 0, thrFound = 0;
        for (uint64_t addr = startAddr; addr < endAddr && (cpFound < maxCp || thrFound < maxThr); addr += chunkSz) {
            const size_t n = size_t(std::min<uint64_t>(chunkSz, endAddr - addr));
            if (!safePeek(addr, buf.data(), n)) continue;
            for (size_t off = 0; off + 4 <= n; off += 4) {
                uint32_t v = 0;
                memcpy(&v, buf.data() + off, 4);
                const uint64_t hitAddr = addr + off;
                // Skip the telemetry global itself
                if (hitAddr == gameBase + kCheckpointGlobalRva) continue;
                if (cpTarget != 0 && v == cpTarget && cpFound < maxCp) {
                    ++cpFound;
                    // Also check if an object header (pointer into game image) sits within -0x200..0
                    uint64_t likelyObj = 0, likelyType = 0;
                    uint16_t likelySize = 0;
                    if (hb.contains(hitAddr)) {
                        for (size_t back = 8; back <= 0x200 && off >= back; back += 8) {
                            uint64_t q = 0;
                            memcpy(&q, buf.data() + off - back, 8);
                            if (q >= gameBase + 0x6000000ull && q < gameBase + kImageSize) {
                                uint16_t sz = 0;
                                if (safeVal(q + 0x70, &sz) && sz >= back && sz <= 8192) {
                                    likelyObj = hitAddr - back;
                                    likelyType = q;
                                    likelySize = sz;
                                    break;
                                }
                            }
                        }
                    }
                    snprintf(line, sizeof(line),
                             "  [CP HIT %s] addr=0x%llX (rva=0x%llX) obj=0x%llX type=0x%llX(size=%u) == 0x%08X:%s\n",
                             label, (unsigned long long)hitAddr,
                             (hitAddr >= gameBase && hitAddr < gameBase + kImageSize)
                                 ? (unsigned long long)(hitAddr - gameBase) : 0ull,
                             (unsigned long long)likelyObj, (unsigned long long)likelyType, likelySize,
                             cpTarget, dumpDwordsAround(buf.data(), n, off).c_str());
                    out += line;
                } else if (missionHashes.count(v) && thrFound < maxThr) {
                    ++thrFound;
                    snprintf(line, sizeof(line),
                             "  [MISSION-HASH %s] addr=0x%llX (rva=0x%llX) == 0x%08X:%s\n",
                             label, (unsigned long long)hitAddr,
                             (hitAddr >= gameBase && hitAddr < gameBase + kImageSize)
                                 ? (unsigned long long)(hitAddr - gameBase) : 0ull,
                             v, dumpDwordsAround(buf.data(), n, off).c_str());
                    out += line;
                }
            }
        }
    };

    // 1. Scan full RAGE 9 GC Heap (~13 MB, takes ~4 ms!)
    scanRegion("GcHeap", hb.base, hb.end, 40, 25);

    // 2. Scan writable PE sections (.data / .bss) of game image for C++ mission/checkpoint singletons
    uint32_t peOff = 0;
    uint16_t nsec = 0, optSz = 0;
    if (safeVal(gameBase + 0x3C, &peOff) && peOff >= 0x40 && peOff < 0x1000 &&
        safeVal(gameBase + peOff + 6, &nsec) && safeVal(gameBase + peOff + 20, &optSz)) {
        const uint64_t secTable = gameBase + peOff + 24 + optSz;
        for (uint16_t i = 0; i < std::min<uint16_t>(nsec, 32); ++i) {
            uint8_t sh[40] = {};
            if (!safePeek(secTable + uint64_t(i) * 40, sh, 40)) break;
            uint32_t vsz = 0, va = 0, ch = 0;
            memcpy(&vsz, sh + 8, 4);
            memcpy(&va, sh + 12, 4);
            memcpy(&ch, sh + 36, 4);
            // Writable non-code sections only (.data / .bss)
            if ((ch & 0x80000000u) != 0 && (ch & 0x20000000u) == 0 && vsz > 0 && vsz <= 0x6000000u) {
                char sname[16] = {};
                memcpy(sname, sh, 8);
                scanRegion(sname, gameBase + va, gameBase + va + vsz, 25, 15);
            }
        }
    }

    // 3. Dump the non-main (mission) scrThread memory (first 0x380 bytes) so we see its script context & pointers
    for (const auto& t : threads) {
        if (t.scriptHash == 0x5B5EEFFEu) continue;
        uint8_t tbuf[0x380] = {};
        if (safePeek(t.ptr, tbuf, sizeof(tbuf))) {
            snprintf(line, sizeof(line), "\n  [MISSION THREAD DUMP] tid=%u hash=0x%08X ptr=0x%llX:",
                     t.threadId, t.scriptHash, (unsigned long long)t.ptr);
            out += line;
            for (size_t off = 0; off < 0x380; off += 16) {
                uint64_t q0 = 0, q1 = 0;
                memcpy(&q0, tbuf + off, 8);
                memcpy(&q1, tbuf + off + 8, 8);
                if (q0 == 0 && q1 == 0) continue;
                snprintf(line, sizeof(line), "\n    +0x%03zX: %016llX  %016llX",
                         off, (unsigned long long)q0, (unsigned long long)q1);
                out += line;
            }
            out += "\n";
        }
    }

    if (out.empty()) out = "  (no hits in GcHeap or writable game sections)\n";
    return out;
}

std::string makeDiffReport(const Snapshot& a, const Snapshot& b) {
    std::string out;
    char buf[512];
    snprintf(buf, sizeof(buf),
             "=== DIFF %s -> %s ===\n"
             "MissionFlag:  %u -> %u\n"
             "Checkpoint:   0x%08X (%d) -> 0x%08X (%d)\n"
             "Player XYZ:   (%.1f, %.1f, %.1f) -> (%.1f, %.1f, %.1f)\n"
             "Threads:      %zu -> %zu\n"
             "StaticRanges: %zu -> %zu\n"
             "GC Roots:     %zu -> %zu\n\n",
             a.fileStem.c_str(), b.fileStem.c_str(),
             a.missionFlag, b.missionFlag,
             uint32_t(a.checkpointVal), a.checkpointVal,
             uint32_t(b.checkpointVal), b.checkpointVal,
             a.px, a.py, a.pz, b.px, b.py, b.pz,
             a.threads.size(), b.threads.size(),
             a.ranges.size(), b.ranges.size(),
             a.roots.size(), b.roots.size());
    out += buf;

    // 1. Thread diff
    std::unordered_map<uint32_t, ThreadRec> aThreads, bThreads;
    for (const auto& t : a.threads) aThreads[t.threadId] = t;
    for (const auto& t : b.threads) bThreads[t.threadId] = t;

    out += "--- NEW THREADS ---\n";
    int newT = 0;
    for (const auto& t : b.threads) {
        if (aThreads.find(t.threadId) == aThreads.end()) {
            snprintf(buf, sizeof(buf), "  + tid=%u hash=0x%08X state=%u hint=\"%s\"\n",
                     t.threadId, t.scriptHash, t.state, t.hint.c_str());
            out += buf;
            ++newT;
        }
    }
    if (newT == 0) out += "  (none)\n";

    out += "--- ENDED THREADS ---\n";
    int goneT = 0;
    for (const auto& t : a.threads) {
        if (bThreads.find(t.threadId) == bThreads.end()) {
            snprintf(buf, sizeof(buf), "  - tid=%u hash=0x%08X state=%u hint=\"%s\"\n",
                     t.threadId, t.scriptHash, t.state, t.hint.c_str());
            out += buf;
            ++goneT;
        }
    }
    if (goneT == 0) out += "  (none)\n";

    // 2. Direct Checkpoint / MissionHash matches in snapshot B
    out += "\n--- DIRECT MATCHES FOR LIVE CHECKPOINT / MISSION HASH IN SNAP B ---\n";
    out += huntTargetValues(b);

    // 3. StaticRootRange raw mutations (same begin address)
    std::unordered_map<uint64_t, const StaticRangeRec*> aRanges;
    for (const auto& r : a.ranges) aRanges[r.begin] = &r;

    out += "\n--- MUTATED STATIC ROOT RANGES (raw int32 diffs) ---\n";
    int mutRanges = 0;
    for (const auto& rb : b.ranges) {
        auto it = aRanges.find(rb.begin);
        if (it == aRanges.end()) continue;
        const StaticRangeRec& ra = *it->second;
        const size_t n = std::min(ra.bytes.size(), rb.bytes.size());
        std::string diffs;
        int cnt = 0;
        for (size_t off = 0; off + 4 <= n; off += 4) {
            int32_t va = 0, vb = 0;
            memcpy(&va, ra.bytes.data() + off, 4);
            memcpy(&vb, rb.bytes.data() + off, 4);
            if (va == vb) continue;
            if (off % 8 == 0 && off + 8 <= n) {
                uint64_t qa = 0, qb = 0;
                memcpy(&qa, ra.bytes.data() + off, 8);
                memcpy(&qb, rb.bytes.data() + off, 8);
                if (a.heap.contains(qa & 0x00FFFFFFFFFFFFFFull) && b.heap.contains(qb & 0x00FFFFFFFFFFFFFFull)) {
                    off += 4;
                    continue;
                }
            }
            ++cnt;
            if (cnt <= 10) {
                snprintf(buf, sizeof(buf), "    +0x%04zX: %d (0x%08X) -> %d (0x%08X)\n",
                         off, va, uint32_t(va), vb, uint32_t(vb));
                diffs += buf;
            }
        }
        if (cnt > 0) {
            ++mutRanges;
            if (mutRanges <= 60) {
                snprintf(buf, sizeof(buf), "  srange[%u] addr=0x%llX size=%zu (%d dword diffs):\n",
                         rb.index, (unsigned long long)rb.begin, n, cnt);
                out += buf;
                out += diffs;
            }
        }
    }
    if (mutRanges == 0) out += "  (none)\n";

    // 4. Mutated GC root objects (matched by source path + TypeDesc)
    std::unordered_map<std::string, const RootObjRec*> aRoots;
    for (const auto& r : a.roots) aRoots[r.source] = &r;

    out += "\n--- HOT CANDIDATES (small integer 0..30 or checkpoint hash transitions in GC roots) ---\n";
    int hotHits = 0;
    int mutObjs = 0;
    std::string objDiffSection;
    const uint32_t cpB = static_cast<uint32_t>(b.checkpointVal);
    for (const auto& rb : b.roots) {
        auto it = aRoots.find(rb.source);
        if (it == aRoots.end()) continue;
        const RootObjRec& ra = *it->second;
        if (ra.typeDesc != rb.typeDesc) continue;
        const size_t n = std::min(ra.bytes.size(), rb.bytes.size());
        if (n <= 8) continue;

        std::string fdiffs;
        int dcnt = 0;
        for (size_t off = 8; off + 4 <= n; off += 4) {
            int32_t va = 0, vb = 0;
            memcpy(&va, ra.bytes.data() + off, 4);
            memcpy(&vb, rb.bytes.data() + off, 4);
            if (va == vb) continue;
            if (off % 8 == 0 && off + 8 <= n) {
                uint64_t qa = 0, qb = 0;
                memcpy(&qa, ra.bytes.data() + off, 8);
                memcpy(&qb, rb.bytes.data() + off, 8);
                if (a.heap.contains(qa & 0x00FFFFFFFFFFFFFFull) && b.heap.contains(qb & 0x00FFFFFFFFFFFFFFull)) {
                    off += 4;
                    continue;
                }
            }
            ++dcnt;
            if (dcnt <= 10) {
                snprintf(buf, sizeof(buf), "    +0x%03zX: %d (0x%08X) -> %d (0x%08X)\n",
                         off, va, uint32_t(va), vb, uint32_t(vb));
                fdiffs += buf;
            }
            const bool isSmall = (va >= -1 && va <= 30 && vb >= 0 && vb <= 30);
            const bool isCpHit = (cpB != 0 && uint32_t(vb) == cpB);
            if ((isSmall || isCpHit) && hotHits < 120) {
                snprintf(buf, sizeof(buf), "  [%s] %s type=0x%llX(%s) size=%u +0x%03zX: %d (0x%08X) -> %d (0x%08X)\n",
                         isCpHit ? "CP-TRANSITION" : "HOT",
                         rb.source.c_str(), (unsigned long long)rb.typeDesc,
                         rb.typeName.empty() ? "?" : rb.typeName.c_str(),
                         rb.objSize, off, va, uint32_t(va), vb, uint32_t(vb));
                out += buf;
                ++hotHits;
            }
        }
        if (dcnt > 0) {
            ++mutObjs;
            if (mutObjs <= 100) {
                snprintf(buf, sizeof(buf), "  %s obj=0x%llX type=0x%llX(%s) size=%u (%d diffs):\n",
                         rb.source.c_str(), (unsigned long long)rb.objAddr,
                         (unsigned long long)rb.typeDesc,
                         rb.typeName.empty() ? "?" : rb.typeName.c_str(),
                         rb.objSize, dcnt);
                objDiffSection += buf;
                objDiffSection += fdiffs;
            }
        }
    }
    if (hotHits == 0) out += "  (none)\n";

    out += "\n--- MUTATED GC OBJECTS (StaticRootRange + 1-hop children) ---\n";
    out += objDiffSection.empty() ? "  (none)\n" : objDiffSection;
    return out;
}

}  // namespace

LiveStatus queryStatus(uint64_t gameBase, uint64_t gcRootMgr) {
    LiveStatus st{};
    st.gcRootMgr = gcRootMgr;
    AcquireSRWLockShared(&g_labLock);
    st.snapshotCount = g_snapCounter;
    ReleaseSRWLockShared(&g_labLock);

    if (!gameBase) return st;
    safeVal(gameBase + kMissionFlagRva, &st.missionFlag);
    safeVal(gameBase + kCheckpointGlobalRva, &st.checkpointVal);
    HeapBounds hb = readHeapBounds(gameBase);
    st.gcNursery = hb.base;
    st.gcTenured = hb.tenured;

    uint16_t tCount = 0;
    uint64_t tPtr = 0;
    if (safeVal(gameBase + kThreadCountRva, &tCount) && safeVal(gameBase + kThreadTableRva, &tPtr) && tPtr > 0x10000) {
        const uint16_t n = std::min<uint16_t>(tCount, 512);
        for (uint16_t i = 0; i < n; ++i) {
            uint64_t t = 0;
            uint32_t tid = 0;
            uint8_t state = 0;
            if (safeVal(tPtr + uint64_t(i) * 8, &t) && t > 0x10000 &&
                safeVal(t + kThreadIdOff, &tid) && tid != 0 &&
                safeVal(t + kThreadStateOff, &state) && state != 4 && state != 5 && state != 6 && state != 7) {
                ++st.activeThreads;
            }
        }
    }
    if (gcRootMgr > 0x10000) {
        safeVal(gcRootMgr + kGcRootMgrStaticCountOff, &st.staticRootCount);
    }
    return st;
}

std::string captureSnapshot(uint64_t gameBase, uint64_t gcRootMgr, const std::wstring& diaryDir,
                            const char* tag, float px, float py, float pz) {
    if (!gameBase) return "Checkpoint Lab: gameBase unavailable";

    std::wstring labDir = diaryDir + L"lab\\";
    CreateDirectoryW(labDir.c_str(), nullptr);

    Snapshot snap;
    snap.tag = tag ? tag : "manual";
    snap.px = px;
    snap.py = py;
    snap.pz = pz;
    snap.gcRootMgr = gcRootMgr;
    snap.heap = readHeapBounds(gameBase);

    safeVal(gameBase + kMissionFlagRva, &snap.missionFlag);
    safeVal(gameBase + kCheckpointGlobalRva, &snap.checkpointVal);

    // 1. Active script threads
    uint16_t tCount = 0;
    uint64_t tPtr = 0;
    if (safeVal(gameBase + kThreadCountRva, &tCount) && safeVal(gameBase + kThreadTableRva, &tPtr) && tPtr > 0x10000) {
        const uint16_t n = std::min<uint16_t>(tCount, 512);
        for (uint16_t i = 0; i < n; ++i) {
            uint64_t t = 0;
            if (!safeVal(tPtr + uint64_t(i) * 8, &t) || t < 0x10000) continue;
            uint32_t tid = 0, shash = 0;
            uint8_t state = 0;
            if (!safeVal(t + kThreadIdOff, &tid) || tid == 0) continue;
            safeVal(t + kThreadScriptHashOff, &shash);
            safeVal(t + kThreadStateOff, &state);
            if (state == 4 || state == 5 || state == 6 || state == 7) continue;

            ThreadRec tr;
            tr.threadId = tid;
            tr.scriptHash = shash;
            tr.state = state;
            tr.ptr = t;
            uint8_t tbuf[0x360] = {};
            if (safePeek(t, tbuf, sizeof(tbuf))) tr.hint = findAsciiHint(tbuf, sizeof(tbuf), 5);
            snap.threads.push_back(std::move(tr));
        }
    }

    // 2. Real StaticRootRange array at GcRootMgr + 0x39C8 (count) / +0x39D0 (ptr), stride 0x28!
    std::unordered_set<uint64_t> seenObjs;
    std::unordered_map<uint64_t, std::string> typeNameCache;
    if (gcRootMgr > 0x10000 && snap.heap.base > 0x10000) {
        uint32_t rCount = 0;
        uint64_t rPtr = 0;
        if (safeVal(gcRootMgr + kGcRootMgrStaticCountOff, &rCount) && safeVal(gcRootMgr + kGcRootMgrStaticPtrOff, &rPtr) && rPtr > 0x10000) {
            snap.staticRangeCount = rCount;
            const uint32_t n = std::min<uint32_t>(rCount, 4096);
            for (uint32_t i = 0; i < n; ++i) {
                const uint64_t rec = rPtr + uint64_t(i) * kGcStaticRangeStride;
                uint64_t beginPtr = 0, endPtr = 0, flags = 0;
                if (!safeVal(rec + 0x00, &beginPtr) || beginPtr < 0x10000) continue;
                safeVal(rec + 0x08, &endPtr);
                safeVal(rec + 0x10, &flags);

                size_t byteLen = 0;
                const uint32_t kind = uint32_t(flags & 7u);
                if (kind == 2 && endPtr > beginPtr && (endPtr - beginPtr) <= 0x40000) {
                    byteLen = size_t(endPtr - beginPtr);
                } else if (kind == 3) {
                    uint64_t mask = flags >> 12;
                    size_t bits = 0;
                    for (int b = 0; b < 51; ++b) {
                        if (mask & (1ull << b)) bits = size_t(b + 1);
                    }
                    byteLen = std::max<size_t>(bits * 8, 64);
                    if (endPtr > beginPtr && (endPtr - beginPtr) <= 0x40000) {
                        byteLen = std::max(byteLen, size_t(endPtr - beginPtr));
                    }
                } else if (endPtr > beginPtr && (endPtr - beginPtr) <= 0x40000) {
                    byteLen = size_t(endPtr - beginPtr);
                } else {
                    byteLen = 64;
                }
                if (byteLen > 0x10000) byteLen = 0x10000;

                StaticRangeRec sr;
                sr.index = i;
                sr.begin = beginPtr;
                sr.end = endPtr;
                sr.flags = flags;
                sr.bytes.resize(byteLen, 0);
                if (!safePeek(beginPtr, sr.bytes.data(), byteLen)) continue;

                // Extract GC heap object pointers inside this static range
                for (size_t off = 0; off + 8 <= byteLen && snap.roots.size() < 4000; off += 8) {
                    uint64_t q = 0;
                    memcpy(&q, sr.bytes.data() + off, 8);
                    char sname[48];
                    snprintf(sname, sizeof(sname), "sr[%u]+0x%zX", i, off);
                    inspectHeapObj(sname, q, snap.heap, seenObjs, typeNameCache, snap.roots, 512);
                }
                snap.ranges.push_back(std::move(sr));
            }
        }

        // 3. Also walk 1-hop child objects from StaticRootRange objects (to reach nested Mission/Checkpoint structs!)
        const size_t topRootCount = snap.roots.size();
        for (size_t i = 0; i < topRootCount && snap.roots.size() < 6000; ++i) {
            const std::string parentSrc = snap.roots[i].source;
            const std::vector<uint8_t> pbytes = snap.roots[i].bytes;
            for (size_t off = 8; off + 8 <= pbytes.size() && snap.roots.size() < 6000; off += 8) {
                uint64_t q = 0;
                memcpy(&q, pbytes.data() + off, 8);
                char cname[80];
                snprintf(cname, sizeof(cname), "%s->0x%zX", parentSrc.c_str(), off);
                inspectHeapObj(cname, q, snap.heap, seenObjs, typeNameCache, snap.roots, 256);
            }
        }
    }

    // Build timestamped filename
    std::time_t now = std::time(nullptr);
    std::tm tmNow{};
    localtime_s(&tmNow, &now);
    int idx = 0;
    AcquireSRWLockExclusive(&g_labLock);
    idx = ++g_snapCounter;
    ReleaseSRWLockExclusive(&g_labLock);

    char stem[128];
    snprintf(stem, sizeof(stem), "%02d_%04d%02d%02d_%02d%02d%02d_%s_mf%u_cp%08X",
             idx, tmNow.tm_year + 1900, tmNow.tm_mon + 1, tmNow.tm_mday,
             tmNow.tm_hour, tmNow.tm_min, tmNow.tm_sec,
             snap.tag.c_str(), snap.missionFlag, uint32_t(snap.checkpointVal));
    snap.fileStem = stem;

    std::string report;
    report.reserve(131072);
    char line[512];
    snprintf(line, sizeof(line),
             "=== Dear Diary Checkpoint Lab v2 Snapshot #%d ===\n"
             "File:         %s\n"
             "Tag:          %s\n"
             "MissionFlag:  %u (RVA 0x%llX)\n"
             "Checkpoint:   0x%08X (%d) (RVA 0x%llX)\n"
             "Player XYZ:   %.2f, %.2f, %.2f\n"
             "GameBase:     0x%llX\n"
             "GcHeap:       0x%llX .. 0x%llX (%.1f MB)\n"
             "GcRootMgr:    0x%llX\n"
             "StaticRanges: %zu read (total slots=%u)\n"
             "Threads:      %zu active\n"
             "GC Objects:   %zu unique (%zu unique TypeDescs)\n\n",
             idx, stem, snap.tag.c_str(),
             snap.missionFlag, (unsigned long long)kMissionFlagRva,
             uint32_t(snap.checkpointVal), snap.checkpointVal, (unsigned long long)kCheckpointGlobalRva,
             snap.px, snap.py, snap.pz,
             (unsigned long long)gameBase,
             (unsigned long long)snap.heap.base, (unsigned long long)snap.heap.end,
             snap.heap.end > snap.heap.base ? double(snap.heap.end - snap.heap.base) / (1024.0 * 1024.0) : 0.0,
             (unsigned long long)snap.gcRootMgr,
             snap.ranges.size(), snap.staticRangeCount,
             snap.threads.size(), snap.roots.size(), typeNameCache.size());
    report += line;

    report += "--- ACTIVE SCRIPT THREADS ---\n";
    for (const auto& t : snap.threads) {
        snprintf(line, sizeof(line), "  tid=%-5u hash=0x%08X state=%u ptr=0x%llX hint=\"%s\"\n",
                 t.threadId, t.scriptHash, t.state, (unsigned long long)t.ptr, t.hint.c_str());
        report += line;
    }

    report += "\n--- DIRECT FULL-HEAP & .DATA SCAN FOR CHECKPOINT / MISSION HASH ---\n";
    report += scanMemoryForCheckpoint(gameBase, snap.heap, static_cast<uint32_t>(snap.checkpointVal), snap.threads);

    report += "\n--- DIRECT MATCHES FOR LIVE CHECKPOINT / MISSION HASH (StaticRanges) ---\n";
    report += huntTargetValues(snap);

    report += "\n--- STATIC ROOT RANGES (first 120) ---\n";
    for (size_t i = 0; i < std::min<size_t>(snap.ranges.size(), 120); ++i) {
        const auto& sr = snap.ranges[i];
        snprintf(line, sizeof(line), "  sr[%u] 0x%llX..0x%llX len=%-5zu flags=0x%llX (kind=%u)\n",
                 sr.index, (unsigned long long)sr.begin, (unsigned long long)sr.end,
                 sr.bytes.size(), (unsigned long long)sr.flags, uint32_t(sr.flags & 7u));
        report += line;
    }

    report += "\n--- GC OBJECTS FROM STATIC RANGES (first 300) ---\n";
    for (size_t i = 0; i < std::min<size_t>(snap.roots.size(), 300); ++i) {
        const auto& r = snap.roots[i];
        snprintf(line, sizeof(line), "  %-22s obj=0x%llX type=0x%llX flags=0x%08X size=%-4u name=\"%s\" hex=%s\n",
                 r.source.c_str(), (unsigned long long)r.objAddr, (unsigned long long)r.typeDesc,
                 r.typeFlags, r.objSize, r.typeName.c_str(), hexPreview(r.bytes, 32).c_str());
        report += line;
    }

    std::wstring stemW(snap.fileStem.begin(), snap.fileStem.end());
    writeTextFile(labDir + L"snap_" + stemW + L".txt", report);

    const uint32_t sumCp = uint32_t(snap.checkpointVal);
    const size_t sumRanges = snap.ranges.size();
    const size_t sumRoots = snap.roots.size();
    bool wroteDiff = false;
    AcquireSRWLockExclusive(&g_labLock);
    if (g_hasPrevSnap) {
        std::string diff = makeDiffReport(g_prevSnap, snap);
        writeTextFile(labDir + L"diff_" + stemW + L".txt", diff);
        wroteDiff = true;
    }
    g_prevSnap = std::move(snap);
    g_hasPrevSnap = true;
    ReleaseSRWLockExclusive(&g_labLock);

    char summary[256];
    snprintf(summary, sizeof(summary), "Lab v2 #%d (%s): cp=%08X, %zu sr, %zu objs%s",
             idx, tag ? tag : "manual",
             sumCp, sumRanges, sumRoots,
             wroteDiff ? " +diff" : "");
    return std::string(summary);
}

void resetBaseline() {
    AcquireSRWLockExclusive(&g_labLock);
    g_hasPrevSnap = false;
    g_prevSnap = Snapshot{};
    ReleaseSRWLockExclusive(&g_labLock);
}


}  // namespace deardiary_lab

#else  // !DEARDIARY_ENABLE_LAB — production build: no-op stubs

namespace deardiary_lab {

LiveStatus queryStatus(uint64_t /*gameBase*/, uint64_t gcRootMgr) {
    LiveStatus st{};
    st.gcRootMgr = gcRootMgr;
    return st;
}

std::string captureSnapshot(uint64_t /*gameBase*/, uint64_t /*gcRootMgr*/, const std::wstring& /*diaryDir*/,
                            const char* /*tag*/, float /*px*/, float /*py*/, float /*pz*/) {
    return "Checkpoint Lab non incluso in questa build (compila con DEARDIARY_ENABLE_LAB)";
}

void resetBaseline() {}

}  // namespace deardiary_lab

#endif  // DEARDIARY_ENABLE_LAB
