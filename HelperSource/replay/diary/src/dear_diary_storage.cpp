// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 githmagl - Dear Diary, https://github.com/githmagl/dear-diary (additional terms: NOTICE.md)
// Dear Diary v3.0 - standalone in-process storage. See include/dear_diary_storage.h for the contract and
// the list of audit findings (P0-1, P0-2, P1-2, P1-3, P2-12/13/14/18/27/28) this module is built around.
// Faithful C++17 port of tools/larp-save-diary.py (vault, pagination, search, checkpoints, labels).
#include "dear_diary_storage.h"
#include "dear_diary_capture.h"
#ifdef DEARDIARY_PENGVIN
#include "dear_diary_platform.h"
#endif

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <pthread.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <atomic>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <iterator>
#include <set>
#include <system_error>
#include <unordered_map>
#include <unordered_set>

namespace fs = std::filesystem;

namespace deardiary_storage {

// =====================================================================================================
// Logging
// =====================================================================================================
namespace {
std::atomic<LogSink> g_logSink{nullptr};
std::atomic<const detail::SafetyBackupTestHooks*> g_safetyTestHooks{nullptr};

void logLine(const std::string& s) {
    std::string line = "[storage] " + s;
    LogSink sink = g_logSink.load();
    if (sink) {
        sink(line.c_str());
        return;
    }
#ifdef _WIN32
    line += "\n";
    OutputDebugStringA(line.c_str());
#else
    std::fprintf(stderr, "%s\n", line.c_str());
#endif
}

#if (defined(__GNUC__) || defined(__clang__)) && !defined(__MINGW32__)
__attribute__((format(printf, 1, 2)))
#endif
void logf(const char* fmt, ...) {
    char buf[1536];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    logLine(buf);
}
}  // namespace

void setLogSink(LogSink sink) { g_logSink.store(sink); }

namespace detail {
void setSafetyBackupTestHooks(const SafetyBackupTestHooks* hooks) {
    g_safetyTestHooks.store(hooks, std::memory_order_release);
}
}  // namespace detail

// =====================================================================================================
// Small portable helpers (locale independent number formatting, time, strings)
// =====================================================================================================
namespace {

uint64_t nowMs() {
    return uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now().time_since_epoch())
                        .count());
}
int64_t unixNow() { return int64_t(std::time(nullptr)); }

void sleepMs(unsigned ms) {
#ifdef _WIN32
    Sleep(ms);
#else
    struct timespec ts;
    ts.tv_sec = ms / 1000;
    ts.tv_nsec = long(ms % 1000) * 1000000L;
    nanosleep(&ts, nullptr);
#endif
}

std::string fmtTime(int64_t t, const char* fmt) {
    std::time_t tt = std::time_t(t);
    std::tm tmv{};
#ifdef _WIN32
    if (localtime_s(&tmv, &tt) != 0) return "";
#else
    if (!localtime_r(&tt, &tmv)) return "";
#endif
    char buf[64];
    size_t n = std::strftime(buf, sizeof buf, fmt, &tmv);
    return std::string(buf, n);
}

std::string fmtFixed(double v, int prec) {
    if (!std::isfinite(v)) return "0";
    char buf[96];
    auto r = std::to_chars(buf, buf + sizeof buf, v, std::chars_format::fixed, prec);
    if (r.ec != std::errc()) return "0";
    return std::string(buf, r.ptr);
}

std::string fmtShortest(double v) {
    if (!std::isfinite(v)) return std::isnan(v) ? "NaN" : (v > 0 ? "Infinity" : "-Infinity");
    if (std::fabs(v) < 1e15 && v == std::floor(v)) {
        char buf[40];
        auto r = std::to_chars(buf, buf + sizeof buf, (long long)v);
        return std::string(buf, r.ptr);
    }
    char buf[64];
    auto r = std::to_chars(buf, buf + sizeof buf, v);
    if (r.ec != std::errc()) return "0";
    return std::string(buf, r.ptr);
}

std::string trim(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) ++a;
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) --b;
    return s.substr(a, b - a);
}

bool parseDouble(const std::string& raw, double& out) {
    std::string s = trim(raw);
    if (!s.empty() && s[0] == '+') s.erase(0, 1);
    if (s.empty()) return false;
    double v = 0;
    auto r = std::from_chars(s.data(), s.data() + s.size(), v, std::chars_format::general);
    if (r.ec != std::errc() || r.ptr != s.data() + s.size() || !std::isfinite(v)) return false;
    out = v;
    return true;
}

bool parseInt(const std::string& raw, long long& out) {
    std::string s = trim(raw);
    if (!s.empty() && s[0] == '+') s.erase(0, 1);
    if (s.empty()) return false;
    long long v = 0;
    auto r = std::from_chars(s.data(), s.data() + s.size(), v, 10);
    if (r.ec != std::errc() || r.ptr != s.data() + s.size()) return false;
    out = v;
    return true;
}

uint32_t parseHex32(const std::string& raw) {
    std::string s = trim(raw);
    if (s.size() >= 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) s.erase(0, 2);
    if (s.empty() || s.size() > 8) return 0;
    uint32_t v = 0;
    auto r = std::from_chars(s.data(), s.data() + s.size(), v, 16);
    if (r.ec != std::errc() || r.ptr != s.data() + s.size()) return 0;
    return v;
}

uint32_t joaatLower(const std::string& s) {
    uint32_t h = 0;
    for (unsigned char ch : s) {
        if (ch >= 'A' && ch <= 'Z') ch = static_cast<unsigned char>(ch - 'A' + 'a');
        h += ch;
        h += h << 10;
        h ^= h >> 6;
    }
    h += h << 3;
    h ^= h >> 11;
    h += h << 15;
    return h;
}

std::string hex8(uint32_t v) {
    char buf[16];
    std::snprintf(buf, sizeof buf, "%08X", unsigned(v));
    return buf;
}

std::string upperAscii(std::string s) {
    for (char& c : s)
        if (c >= 'a' && c <= 'z') c = char(c - 'a' + 'A');
    return s;
}

bool startsWith(const std::string& s, const std::string& p) { return s.size() >= p.size() && s.compare(0, p.size(), p) == 0; }
bool endsWith(const std::string& s, const std::string& p) {
    return s.size() >= p.size() && s.compare(s.size() - p.size(), p.size(), p) == 0;
}

std::vector<std::string> splitChar(const std::string& s, char sep) {
    std::vector<std::string> out;
    size_t start = 0;
    for (;;) {
        size_t p = s.find(sep, start);
        if (p == std::string::npos) {
            out.push_back(s.substr(start));
            break;
        }
        out.push_back(s.substr(start, p - start));
        start = p + 1;
    }
    return out;
}

// --- UTF-8 code point helpers ---------------------------------------------------------------------
// Decodes one code point; invalid sequences return U+FFFD and advance by one byte.
uint32_t nextCp(const std::string& s, size_t& i) {
    unsigned char c = (unsigned char)s[i];
    if (c < 0x80) {
        ++i;
        return c;
    }
    int len = (c >= 0xF0 && c <= 0xF4) ? 4 : (c >= 0xE0) ? 3 : (c >= 0xC2 && c <= 0xDF) ? 2 : 0;
    if (len == 0 || i + size_t(len) > s.size()) {
        ++i;
        return 0xFFFD;
    }
    uint32_t cp = c & (len == 2 ? 0x1F : len == 3 ? 0x0F : 0x07);
    for (int k = 1; k < len; ++k) {
        unsigned char cc = (unsigned char)s[i + size_t(k)];
        if ((cc & 0xC0) != 0x80) {
            ++i;
            return 0xFFFD;
        }
        cp = (cp << 6) | (cc & 0x3F);
    }
    i += size_t(len);
    return cp;
}

void appendUtf8(std::string& out, uint32_t cp) {
    if (cp < 0x80) {
        out += char(cp);
    } else if (cp < 0x800) {
        out += char(0xC0 | (cp >> 6));
        out += char(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        out += char(0xE0 | (cp >> 12));
        out += char(0x80 | ((cp >> 6) & 0x3F));
        out += char(0x80 | (cp & 0x3F));
    } else {
        out += char(0xF0 | (cp >> 18));
        out += char(0x80 | ((cp >> 12) & 0x3F));
        out += char(0x80 | ((cp >> 6) & 0x3F));
        out += char(0x80 | (cp & 0x3F));
    }
}

size_t cpCount(const std::string& s) {
    size_t n = 0;
    for (size_t i = 0; i < s.size();) {
        nextCp(s, i);
        ++n;
    }
    return n;
}

// Python str.isspace()-ish (ASCII + the Unicode separators Python's \s and splitlines() know about).
bool isUnicodeSpace(uint32_t cp) {
    return cp == ' ' || (cp >= 0x09 && cp <= 0x0D) || (cp >= 0x1C && cp <= 0x1F) || cp == 0x85 || cp == 0xA0 ||
           cp == 0x1680 || (cp >= 0x2000 && cp <= 0x200A) || cp == 0x2028 || cp == 0x2029 || cp == 0x202F ||
           cp == 0x205F || cp == 0x3000;
}

std::string utf16leToUtf8(const unsigned char* p, size_t units) {
    std::string out;
    for (size_t i = 0; i < units; ++i) {
        uint32_t u = uint32_t(p[2 * i]) | (uint32_t(p[2 * i + 1]) << 8);
        if (u == 0) break;
        if (u >= 0xD800 && u <= 0xDBFF && i + 1 < units) {
            uint32_t lo = uint32_t(p[2 * i + 2]) | (uint32_t(p[2 * i + 3]) << 8);
            if (lo >= 0xDC00 && lo <= 0xDFFF) {
                appendUtf8(out, 0x10000 + ((u - 0xD800) << 10) + (lo - 0xDC00));
                ++i;
                continue;
            }
        }
        if (u >= 0xD800 && u <= 0xDFFF) continue;  // lone surrogate: errors="ignore"
        appendUtf8(out, u);
    }
    return out;
}

}  // namespace

// =====================================================================================================
// Platform file layer (Win32 for the game, POSIX for the Linux unit tests)
// =====================================================================================================
namespace fsx {
namespace {

bool isDir(const fs::path& p) {
    std::error_code ec;
    return fs::is_directory(p, ec);
}
bool pathExists(const fs::path& p) {
    std::error_code ec;
    return fs::exists(p, ec);
}
bool fileSize(const fs::path& p, uint64_t& out) {
    std::error_code ec;
    if (!fs::is_regular_file(p, ec)) return false;
    auto s = fs::file_size(p, ec);
    if (ec) return false;
    out = uint64_t(s);
    return true;
}
bool createDirs(const fs::path& p) {
    std::error_code ec;
    fs::create_directories(p, ec);
    return isDir(p);
}
void removeAll(const fs::path& p) {
    std::error_code ec;
    fs::remove_all(p, ec);
}
void removeFile(const fs::path& p) {
    std::error_code ec;
    fs::remove(p, ec);
}
std::vector<fs::path> listDir(const fs::path& p) {
    std::vector<fs::path> out;
    std::error_code ec;
    fs::directory_iterator it(p, ec), end;
    for (; !ec && it != end; it.increment(ec)) out.push_back(it->path());
    return out;
}
std::string nameOf(const fs::path& p) { return p.filename().u8string(); }

std::string stamp(const fs::path& p) {
    std::error_code ec;
    auto t = fs::last_write_time(p, ec);
    if (ec) return "";
    uint64_t sz = 0;
    fileSize(p, sz);
    return std::to_string((long long)t.time_since_epoch().count()) + ":" + std::to_string((unsigned long long)sz);
}

int64_t unixMtime(const fs::path& p) {
#ifdef _WIN32
    WIN32_FILE_ATTRIBUTE_DATA fa{};
    if (!GetFileAttributesExW(p.c_str(), GetFileExInfoStandard, &fa)) return 0;
    ULARGE_INTEGER u;
    u.LowPart = fa.ftLastWriteTime.dwLowDateTime;
    u.HighPart = fa.ftLastWriteTime.dwHighDateTime;
    if (u.QuadPart < 116444736000000000ULL) return 0;
    return int64_t((u.QuadPart - 116444736000000000ULL) / 10000000ULL);
#else
    struct stat st{};
    if (::stat(p.c_str(), &st) != 0) return 0;
    return int64_t(st.st_mtime);
#endif
}

bool readFile(const fs::path& p, std::string& out, size_t maxBytes = size_t(-1)) {
    out.clear();
#ifdef _WIN32
    HANDLE h = CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz{};
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart < 0) {
        CloseHandle(h);
        return false;
    }
    size_t want = size_t(std::min<unsigned long long>((unsigned long long)sz.QuadPart, maxBytes));
    out.resize(want);
    size_t got = 0;
    while (got < want) {
        DWORD chunk = DWORD(std::min<size_t>(want - got, size_t(1) << 20)), rd = 0;
        if (!ReadFile(h, &out[got], chunk, &rd, nullptr)) {
            CloseHandle(h);
            out.clear();
            return false;
        }
        if (rd == 0) break;
        got += rd;
    }
    CloseHandle(h);
    out.resize(got);
    return true;
#else
    int fd = ::open(p.c_str(), O_RDONLY);
    if (fd < 0) return false;
    char buf[1 << 16];
    while (out.size() < maxBytes) {
        size_t want = std::min(sizeof buf, maxBytes - out.size());
        ssize_t n = ::read(fd, buf, want);
        if (n < 0) {
            ::close(fd);
            out.clear();
            return false;
        }
        if (n == 0) break;
        out.append(buf, size_t(n));
    }
    ::close(fd);
    return true;
#endif
}

// Writes + flushes to stable storage (FlushFileBuffers / fsync) before returning true.
bool writeFileDurable(const fs::path& p, const std::string& data) {
#ifdef _WIN32
    HANDLE h = CreateFileW(p.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    size_t put = 0;
    bool ok = true;
    while (put < data.size()) {
        DWORD chunk = DWORD(std::min<size_t>(data.size() - put, size_t(1) << 20)), wr = 0;
        if (!WriteFile(h, data.data() + put, chunk, &wr, nullptr) || wr == 0) {
            ok = false;
            break;
        }
        put += wr;
    }
    if (ok && !FlushFileBuffers(h)) ok = false;
    CloseHandle(h);
    return ok;
#else
    int fd = ::open(p.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) return false;
    size_t put = 0;
    bool ok = true;
    while (put < data.size()) {
        ssize_t n = ::write(fd, data.data() + put, data.size() - put);
        if (n <= 0) {
            ok = false;
            break;
        }
        put += size_t(n);
    }
    if (ok && ::fsync(fd) != 0) ok = false;
    ::close(fd);
    return ok;
#endif
}

bool moveReplace(const fs::path& src, const fs::path& dst) {
#ifdef _WIN32
    return MoveFileExW(src.c_str(), dst.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
#else
    return ::rename(src.c_str(), dst.c_str()) == 0;
#endif
}

// Directory rename. The destination must not exist (Windows refuses to replace a directory).
bool moveDir(const fs::path& src, const fs::path& dst) {
    if (pathExists(dst)) return false;
#ifdef _WIN32
    return MoveFileExW(src.c_str(), dst.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
#else
    return ::rename(src.c_str(), dst.c_str()) == 0;
#endif
}

void flushDir(const fs::path& p) {
#ifdef _WIN32
    (void)p;  // NTFS journals the rename; MOVEFILE_WRITE_THROUGH already waited for it
#else
    int fd = ::open(p.c_str(), O_RDONLY | O_DIRECTORY);
    if (fd >= 0) {
        ::fsync(fd);
        ::close(fd);
    }
#endif
}

// Atomic replace: <path>.ddtmp (flushed) -> path. keepBak rotates the previous content to <path>.bak.
// The temp suffix is distinct from the DLL's own ".tmp" files (P2-15).
bool atomicWrite(const fs::path& p, const std::string& data, bool keepBak = false) {
    fs::path tmp = p;
    tmp += ".ddtmp";
    if (!writeFileDurable(tmp, data)) {
        removeFile(tmp);
        logf("atomic write FAILED: %s", p.u8string().c_str());
        return false;
    }
    if (keepBak && pathExists(p)) {
        std::string cur;
        if (readFile(p, cur) && !cur.empty() && cur != data) {
            fs::path bak = p, bakTmp = p;
            bak += ".bak";
            bakTmp += ".bak.ddtmp";
            if (writeFileDurable(bakTmp, cur)) moveReplace(bakTmp, bak);
            else removeFile(bakTmp);
        }
    }
    if (!moveReplace(tmp, p)) {
        removeFile(tmp);
        logf("atomic rename FAILED: %s", p.u8string().c_str());
        return false;
    }
    flushDir(p.parent_path());
    return true;
}

// Copy with verification: the source must not change while read, the destination is flushed and
// read back byte-for-byte (P0-2).
bool copyFileVerified(const fs::path& src, const fs::path& dst, uint64_t* bytesOut = nullptr) {
    if (const auto* h = g_safetyTestHooks.load(std::memory_order_acquire); h && h->onBeforeWriteFile) {
        if (!h->onBeforeWriteFile(dst)) return false;
    }
    std::string data;
    if (!readFile(src, data)) return false;
    uint64_t srcNow = 0;
    if (!fileSize(src, srcNow) || srcNow != data.size()) return false;
    if (!writeFileDurable(dst, data)) return false;
    uint64_t dstSz = 0;
    if (!fileSize(dst, dstSz) || dstSz != data.size()) return false;
    std::string back;
    if (!readFile(dst, back) || back != data) return false;
    if (bytesOut) *bytesOut = data.size();
    return true;
}

bool writeFileDurableChecked(const fs::path& dst, const std::string& data) {
    if (const auto* h = g_safetyTestHooks.load(std::memory_order_acquire); h && h->onBeforeWriteFile) {
        if (!h->onBeforeWriteFile(dst)) return false;
    }
    return writeFileDurable(dst, data);
}

std::string hex16(uint64_t v) {
    char buf[24];
    std::snprintf(buf, sizeof buf, "%016llx", (unsigned long long)v);
    return buf;
}

bool copyFileVerifiedWithHash(const fs::path& src, const fs::path& dst, uint64_t& bytesOut, std::string& hashOut) {
    if (const auto* h = g_safetyTestHooks.load(std::memory_order_acquire); h && h->onBeforeWriteFile) {
        if (!h->onBeforeWriteFile(dst)) return false;
    }
    std::error_code ec1;
    const auto mtBefore = fs::last_write_time(src, ec1);
    std::string data;
    if (!readFile(src, data)) return false;
    uint64_t srcNow = 0;
    if (!fileSize(src, srcNow) || srcNow != data.size()) return false;
    if (!writeFileDurable(dst, data)) return false;
    uint64_t dstSz = 0;
    if (!fileSize(dst, dstSz) || dstSz != data.size()) return false;
    std::string back;
    if (!readFile(dst, back) || back != data) return false;
    std::error_code ec2;
    const auto mtAfter = fs::last_write_time(src, ec2);
    if (!fileSize(src, srcNow) || srcNow != data.size() || (!ec1 && !ec2 && mtBefore != mtAfter)) return false;
    bytesOut = data.size();
    hashOut = hex16(detail::fnv1a64(data));
    return true;
}

std::string envUtf8(const char* name) {
#ifdef _WIN32
    std::wstring wn(name, name + std::strlen(name));
    DWORD n = GetEnvironmentVariableW(wn.c_str(), nullptr, 0);
    if (n == 0) return "";
    std::wstring buf(n, L'\0');
    DWORD got = GetEnvironmentVariableW(wn.c_str(), &buf[0], n);
    buf.resize(got);
    return fs::path(buf).u8string();
#else
    const char* v = std::getenv(name);
    return v ? std::string(v) : std::string();
#endif
}

// Env value -> path. Under Wine/Proton the Unix env leaks in: "/home/x" -> "Z:\home\x", and
// WINEHOMEDIR's NT prefix "\??\" is stripped.
fs::path pathFromEnvValue(std::string v) {
    v = trim(v);
    if (v.empty()) return {};
    if (startsWith(v, "\\??\\")) v.erase(0, 4);
#ifdef _WIN32
    if (v[0] == '/') {
        std::string w = "Z:" + v;
        std::replace(w.begin(), w.end(), '/', '\\');
        return fs::u8path(w);
    }
#endif
    return fs::u8path(v);
}

}  // namespace
}  // namespace fsx

// =====================================================================================================
// Locks: SRWLOCK on Windows (no CRT thread model needed), pthread rwlock elsewhere
// =====================================================================================================
namespace {
class RwLock {
public:
#ifdef _WIN32
    void lockEx() { AcquireSRWLockExclusive(&l_); }
    void unlockEx() { ReleaseSRWLockExclusive(&l_); }
    void lockSh() { AcquireSRWLockShared(&l_); }
    void unlockSh() { ReleaseSRWLockShared(&l_); }

private:
    SRWLOCK l_ = SRWLOCK_INIT;
#else
    RwLock() { pthread_rwlock_init(&l_, nullptr); }
    ~RwLock() { pthread_rwlock_destroy(&l_); }
    void lockEx() { pthread_rwlock_wrlock(&l_); }
    void unlockEx() { pthread_rwlock_unlock(&l_); }
    void lockSh() { pthread_rwlock_rdlock(&l_); }
    void unlockSh() { pthread_rwlock_unlock(&l_); }

private:
    pthread_rwlock_t l_;
#endif
};
struct ExGuard {
    explicit ExGuard(RwLock& l) : l_(l) { l_.lockEx(); }
    ~ExGuard() { l_.unlockEx(); }
    RwLock& l_;
};
struct ShGuard {
    explicit ShGuard(RwLock& l) : l_(l) { l_.lockSh(); }
    ~ShGuard() { l_.unlockSh(); }
    RwLock& l_;
};
}  // namespace

// =====================================================================================================
// JSON (parser + Python-compatible writer)
// =====================================================================================================
namespace json {

const Value* Value::get(const std::string& key) const {
    if (type != Type::Object) return nullptr;
    for (size_t i = 0; i < keys.size(); ++i)
        if (keys[i] == key) return &vals[i];
    return nullptr;
}
Value* Value::get(const std::string& key) {
    if (type != Type::Object) return nullptr;
    for (size_t i = 0; i < keys.size(); ++i)
        if (keys[i] == key) return &vals[i];
    return nullptr;
}
void Value::set(const std::string& key, Value v) {
    if (type != Type::Object) *this = makeObject();
    for (size_t i = 0; i < keys.size(); ++i)
        if (keys[i] == key) {
            vals[i] = std::move(v);
            return;
        }
    keys.push_back(key);
    vals.push_back(std::move(v));
}
bool Value::erase(const std::string& key) {
    for (size_t i = 0; i < keys.size(); ++i)
        if (keys[i] == key) {
            keys.erase(keys.begin() + long(i));
            vals.erase(vals.begin() + long(i));
            return true;
        }
    return false;
}
std::string Value::asString(const std::string& def) const {
    if (type == Type::String) return str;
    if (type == Type::Number) return fmtShortest(num);
    return def;
}
double Value::asNumber(double def) const {
    if (type == Type::Number) return num;
    if (type == Type::Bool) return b ? 1.0 : 0.0;
    double v = 0;
    if (type == Type::String && parseDouble(str, v)) return v;
    return def;
}
bool Value::asBool(bool def) const {
    if (type == Type::Bool) return b;
    if (type == Type::Number) return num != 0.0;
    if (type == Type::String) return str == "1" || str == "true" || str == "True";
    if (type == Type::Null) return false;
    return def;
}

namespace {
struct Parser {
    const char* p;
    const char* e;
    int depth = 0;
    std::string err;

    void ws() {
        while (p < e && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')) ++p;
    }
    bool fail(const char* m) {
        if (err.empty()) err = m;
        return false;
    }
    bool lit(const char* s) {
        size_t n = std::strlen(s);
        if (size_t(e - p) < n || std::memcmp(p, s, n) != 0) return false;
        p += n;
        return true;
    }
    bool hex4(uint32_t& v) {
        if (e - p < 4) return false;
        v = 0;
        for (int i = 0; i < 4; ++i) {
            char c = p[i];
            v <<= 4;
            if (c >= '0' && c <= '9') v |= uint32_t(c - '0');
            else if (c >= 'a' && c <= 'f') v |= uint32_t(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') v |= uint32_t(c - 'A' + 10);
            else return false;
        }
        p += 4;
        return true;
    }
    bool str(std::string& out) {
        if (p >= e || *p != '"') return fail("expected string");
        ++p;
        out.clear();
        while (p < e) {
            char c = *p++;
            if (c == '"') return true;
            if (c != '\\') {
                out += c;
                continue;
            }
            if (p >= e) break;
            char x = *p++;
            switch (x) {
                case '"': out += '"'; break;
                case '\\': out += '\\'; break;
                case '/': out += '/'; break;
                case 'b': out += '\b'; break;
                case 'f': out += '\f'; break;
                case 'n': out += '\n'; break;
                case 'r': out += '\r'; break;
                case 't': out += '\t'; break;
                case 'u': {
                    uint32_t u = 0;
                    if (!hex4(u)) return fail("bad \\u escape");
                    if (u >= 0xD800 && u <= 0xDBFF) {
                        uint32_t lo = 0;
                        const char* save = p;
                        if (e - p >= 6 && p[0] == '\\' && p[1] == 'u') {
                            p += 2;
                            if (hex4(lo) && lo >= 0xDC00 && lo <= 0xDFFF) {
                                appendUtf8(out, 0x10000 + ((u - 0xD800) << 10) + (lo - 0xDC00));
                                break;
                            }
                        }
                        p = save;
                        appendUtf8(out, 0xFFFD);
                    } else if (u >= 0xDC00 && u <= 0xDFFF) {
                        appendUtf8(out, 0xFFFD);
                    } else {
                        appendUtf8(out, u);
                    }
                    break;
                }
                default: return fail("bad escape");
            }
        }
        return fail("unterminated string");
    }
    bool number(double& v) {
        const char* s = p;
        if (p < e && *p == '-') ++p;
        while (p < e && ((*p >= '0' && *p <= '9') || *p == '.' || *p == 'e' || *p == 'E' || *p == '+' || *p == '-')) ++p;
        if (p == s) return fail("expected value");
        auto r = std::from_chars(s, p, v, std::chars_format::general);
        if (r.ec != std::errc() || r.ptr != p) return fail("bad number");
        return true;
    }
    bool value(Value& out) {
        if (++depth > 256) return fail("too deep");
        ws();
        if (p >= e) return fail("unexpected end");
        bool ok = false;
        char c = *p;
        if (c == '{') {
            ++p;
            out = Value::makeObject();
            ws();
            if (p < e && *p == '}') {
                ++p;
                ok = true;
            } else {
                for (;;) {
                    ws();
                    std::string k;
                    if (!str(k)) break;
                    ws();
                    if (p >= e || *p != ':') {
                        fail("expected ':'");
                        break;
                    }
                    ++p;
                    Value v;
                    if (!value(v)) break;
                    out.keys.push_back(std::move(k));
                    out.vals.push_back(std::move(v));
                    ws();
                    if (p < e && *p == ',') {
                        ++p;
                        continue;
                    }
                    if (p < e && *p == '}') {
                        ++p;
                        ok = true;
                    } else {
                        fail("expected ',' or '}'");
                    }
                    break;
                }
            }
        } else if (c == '[') {
            ++p;
            out = Value::makeArray();
            ws();
            if (p < e && *p == ']') {
                ++p;
                ok = true;
            } else {
                for (;;) {
                    Value v;
                    if (!value(v)) break;
                    out.arr.push_back(std::move(v));
                    ws();
                    if (p < e && *p == ',') {
                        ++p;
                        continue;
                    }
                    if (p < e && *p == ']') {
                        ++p;
                        ok = true;
                    } else {
                        fail("expected ',' or ']'");
                    }
                    break;
                }
            }
        } else if (c == '"') {
            out = Value::makeString("");
            ok = str(out.str);
        } else if (lit("true")) {
            out = Value::makeBool(true);
            ok = true;
        } else if (lit("false")) {
            out = Value::makeBool(false);
            ok = true;
        } else if (lit("null")) {
            out = Value::makeNull();
            ok = true;
        } else if (lit("NaN")) {
            out = Value::makeNumber(std::nan(""));
            ok = true;
        } else if (lit("Infinity")) {
            out = Value::makeNumber(HUGE_VAL);
            ok = true;
        } else if (lit("-Infinity")) {
            out = Value::makeNumber(-HUGE_VAL);
            ok = true;
        } else {
            double d = 0;
            ok = number(d);
            if (ok) out = Value::makeNumber(d);
        }
        --depth;
        return ok;
    }
};

void dumpStr(std::string& o, const std::string& s) {
    o += '"';
    for (unsigned char c : s) {
        switch (c) {
            case '"': o += "\\\""; break;
            case '\\': o += "\\\\"; break;
            case '\n': o += "\\n"; break;
            case '\r': o += "\\r"; break;
            case '\t': o += "\\t"; break;
            case '\b': o += "\\b"; break;
            case '\f': o += "\\f"; break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof buf, "\\u%04x", unsigned(c));
                    o += buf;
                } else {
                    o += char(c);
                }
        }
    }
    o += '"';
}

void dumpVal(std::string& o, const Value& v, int indent, int level) {
    auto pad = [&](int lv) {
        if (indent > 0) {
            o += '\n';
            o.append(size_t(lv * indent), ' ');
        }
    };
    switch (v.type) {
        case Type::Null: o += "null"; break;
        case Type::Bool: o += v.b ? "true" : "false"; break;
        case Type::Number: o += fmtShortest(v.num); break;
        case Type::String: dumpStr(o, v.str); break;
        case Type::Array:
            if (v.arr.empty()) {
                o += "[]";
                break;
            }
            o += '[';
            for (size_t i = 0; i < v.arr.size(); ++i) {
                if (i) o += indent > 0 ? "," : ", ";
                pad(level + 1);
                dumpVal(o, v.arr[i], indent, level + 1);
            }
            pad(level);
            o += ']';
            break;
        case Type::Object:
            if (v.keys.empty()) {
                o += "{}";
                break;
            }
            o += '{';
            for (size_t i = 0; i < v.keys.size(); ++i) {
                if (i) o += indent > 0 ? "," : ", ";
                pad(level + 1);
                dumpStr(o, v.keys[i]);
                o += ": ";
                dumpVal(o, v.vals[i], indent, level + 1);
            }
            pad(level);
            o += '}';
            break;
    }
}
}  // namespace

bool parse(const std::string& text, Value& out, std::string* err) {
    Parser ps{text.data(), text.data() + text.size(), 0, std::string()};
    // UTF-8 BOM
    if (text.size() >= 3 && (unsigned char)text[0] == 0xEF && (unsigned char)text[1] == 0xBB &&
        (unsigned char)text[2] == 0xBF)
        ps.p += 3;
    Value v;
    bool ok = ps.value(v);
    if (ok) {
        ps.ws();
        if (ps.p != ps.e) ok = ps.fail("trailing data");
    }
    if (!ok) {
        if (err) *err = ps.err + " at offset " + std::to_string((long long)(ps.p - text.data()));
        return false;
    }
    out = std::move(v);
    return true;
}

std::string dump(const Value& v, int indent) {
    std::string o;
    dumpVal(o, v, indent, 0);
    return o;
}

}  // namespace json

// =====================================================================================================
// detail:: building blocks
// =====================================================================================================
namespace detail {

uint64_t fnv1a64(const std::string& s) {
    uint64_t h = 0xCBF29CE484222325ULL;
    for (unsigned char c : s) {
        h ^= c;
        h *= 0x100000001B3ULL;
    }
    return h;
}

std::string containerDirName(const std::string& slotName) {
    char buf[24];
    std::snprintf(buf, sizeof buf, "%016llx", (unsigned long long)fnv1a64(slotName));
    return slotName + "~" + buf;
}

std::string buildLarpManifest(const std::string& slotName) {
    const std::string parts[4] = {slotName, slotName, "Save Game Data", "Save Game Header"};
    std::string out;
    for (const std::string& p : parts) {
        uint32_t n = uint32_t(p.size());
        out += char(n & 0xFF);
        out += char((n >> 8) & 0xFF);
        out += char((n >> 16) & 0xFF);
        out += char((n >> 24) & 0xFF);
        out += p;
    }
    return out;
}

bool isValidSlotName(const std::string& s) {
    if (s.size() != 8 || s.compare(0, 4, "SARC") != 0) return false;
    for (size_t i = 4; i < 8; ++i)
        if (s[i] < '0' || s[i] > '9') return false;
    return true;
}

bool isSafeId(const std::string& id) {
    if (id.empty() || id.size() > 128 || id[0] == '.') return false;
    if (id.find("..") != std::string::npos) return false;
    for (char c : id) {
        bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-' ||
                  c == '.';
        if (!ok) return false;
    }
    return true;
}

AsavHeader parseAsavHeader(const std::string& d) {
    AsavHeader h;
    if (d.size() < 0x160 || std::memcmp(d.data(), "ASAV", 4) != 0) return h;
    const unsigned char* u = reinterpret_cast<const unsigned char*>(d.data());
    h.valid = true;
    h.unixTs = uint32_t(u[0x20]) | (uint32_t(u[0x21]) << 8) | (uint32_t(u[0x22]) << 16) | (uint32_t(u[0x23]) << 24);
    std::string mission = trim(utf16leToUtf8(u + 0x28, (0x128 - 0x28) / 2));
    std::replace(mission.begin(), mission.end(), '|', ' ');
    h.mission = mission;
    std::string slot;
    for (size_t i = 0x128; i < 0x150; ++i) {
        if (u[i] == 0) break;
        if (u[i] < 0x80) slot += char(u[i]);
    }
    h.slot = trim(slot);
    float pct = 0;
    std::memcpy(&pct, u + 0x158, 4);  // little-endian host (x86/x64)
    if (std::isfinite(pct) && pct >= 0.f && pct <= 100.f) h.pct = fmtFixed(double(pct), 2) + "%";
    return h;
}

std::string lowerUtf8(const std::string& s) {
    std::string o = s;
    for (size_t i = 0; i < o.size(); ++i) {
        unsigned char c = (unsigned char)o[i];
        if (c >= 'A' && c <= 'Z') {
            o[i] = char(c - 'A' + 'a');
        } else if (c == 0xC3 && i + 1 < o.size()) {
            unsigned char n = (unsigned char)o[i + 1];
            if (n >= 0x80 && n <= 0x9E && n != 0x97) o[i + 1] = char(n + 0x20);  // À..Þ -> à..þ (not ×)
            ++i;
        }
    }
    return o;
}

std::string cleanLabel(const std::string& raw) {
    std::string out;
    bool pendingSpace = false;
    size_t count = 0;
    for (size_t i = 0; i < raw.size() && count < size_t(kLabelMaxLen);) {
        size_t before = i;
        uint32_t cp = nextCp(raw, i);
        if (cp == 0xFFFD && (unsigned char)raw[before] >= 0x80 && i == before + 1) continue;  // drop invalid bytes
        if (cp < 0x20 || cp == 0x7F || cp == '|' || isUnicodeSpace(cp)) {
            if (!out.empty()) pendingSpace = true;
            continue;
        }
        if (pendingSpace) {
            out += ' ';
            ++count;
            pendingSpace = false;
            if (count >= size_t(kLabelMaxLen)) break;
        }
        appendUtf8(out, cp);
        ++count;
    }
    while (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}

std::string sanitizeField(const std::string& s) {
    std::string o;
    o.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        unsigned char c = (unsigned char)s[i];
        if (c == '|' || c == '\n' || c == '\r' || c == '\v' || c == '\f' || c == 0x1C || c == 0x1D || c == 0x1E ||
            c == 0) {
            o += ' ';
        } else if (c == 0xC2 && i + 1 < s.size() && (unsigned char)s[i + 1] == 0x85) {  // U+0085 NEL
            o += ' ';
            ++i;
        } else if (c == 0xE2 && i + 2 < s.size() && (unsigned char)s[i + 1] == 0x80 &&
                   ((unsigned char)s[i + 2] == 0xA8 || (unsigned char)s[i + 2] == 0xA9)) {  // U+2028/2029
            o += ' ';
            i += 2;
        } else {
            o += char(c);
        }
    }
    return trim(o);
}

std::vector<std::string> splitLines(const std::string& text) {
    std::vector<std::string> out = splitChar(text, '\n');
    for (std::string& l : out)
        if (!l.empty() && l.back() == '\r') l.pop_back();
    if (!out.empty() && out.back().empty()) out.pop_back();
    return out;
}

std::string normHex(const std::string& v) {
    std::string s = upperAscii(trim(v));
    if (startsWith(s, "0X")) s.erase(0, 2);
    if (s.empty()) return s;
    for (char c : s)
        if (!std::isxdigit((unsigned char)c)) return s;
    if (s.size() < 8) s.insert(0, 8 - s.size(), '0');
    return s;
}

std::string timeOfDayTags(const std::string& clock) {
    size_t c = clock.find(':');
    if (c == std::string::npos) return "";
    long long h = 0;
    if (!parseInt(clock.substr(0, c), h)) return "";
    if (h >= 5 && h < 11) return "time_morning morning mattina alba";
    if (h >= 11 && h < 18) return "time_day day giorno pomeriggio";
    if (h >= 18 && h < 21) return "time_evening evening sera tramonto";
    return "time_night night notte buio";
}

namespace {
struct Concept {
    const char* key;
    std::vector<const char*> syns;
};
const std::vector<Concept>& concepts() {
    static const std::vector<Concept> k = {
        {"banca", {"bank", "fleeca", "buckme", "conto", "soldi", "rapina", "cash", "atm", "vault"}},
        {"casa", {"house", "home", "residence", "cabin", "cabins", "motel", "apartment", "safehouse", "jason", "lucia", "rifugio"}},
        {"auto", {"car", "vehicle", "veicolo", "macchina", "guidando", "driving", "garage", "speedway", "parking", "gas", "benzina", "auto"}},
        {"macchina", {"car", "vehicle", "veicolo", "auto", "guidando", "driving", "garage", "speedway"}},
        {"piedi", {"foot", "on_foot", "walking", "camminando", "a piedi"}},
        {"mare", {"beach", "marina", "ocean", "sea", "port", "docks", "pier", "key", "keys", "island", "spiaggia", "porto", "acqua", "barca"}},
        {"spiaggia", {"beach", "vice beach", "ocean", "marina", "key", "keys", "coast", "shore", "mare"}},
        {"porto", {"port", "marina", "docks", "pier", "harbor", "gellhorn", "boat", "barca"}},
        {"officina", {"workshop", "lockup", "garage", "mechanic", "auto", "brian", "repair", "gas"}},
        {"negozio", {"pawn", "store", "shop", "market", "mall", "mart", "pharmacy", "liquor", "bar", "club"}},
        {"citta", {"vice city", "downtown", "urban", "city", "beach", "district"}},
        {"campagna", {"wilderness", "counties", "swamp", "grassrivers", "kalaga", "mount", "forest", "woods", "trail", "ranch"}},
        {"notte", {"night", "midnight", "dark", "sera", "buio", "time_night"}},
        {"sera", {"evening", "sunset", "dusk", "tramonto", "time_evening"}},
        {"mattina", {"morning", "dawn", "alba", "sunrise", "time_morning"}},
        {"giorno", {"day", "noon", "afternoon", "pomeriggio", "sole", "time_day"}},
        {"preferiti", {"starred", "star", "favorite", "favourite", "stellina", "importante", "pinned"}},
        {"stellinati", {"starred", "star", "favorite", "preferiti", "importante"}},
        {"quicksave", {"quick", "rapido", "veloce", "f2", "quicksave"}},
        {"autosave", {"auto", "automatico", "automatic", "sarc0015", "autosave"}},
        {"manuale", {"manual", "slot", "manuale"}},
        {"benzina", {"gas", "station", "fuel", "abandoned gas", "benzinaio"}},
        {"gara", {"speedway", "race", "track", "boone", "corsa"}},
    };
    return k;
}

// ^(>=|<=|>|<|=)?(\d+(?:\.\d+)?)%$
bool parsePctToken(const std::string& tok, std::string& op, double& target) {
    if (tok.size() < 2 || tok.back() != '%') return false;
    std::string body = tok.substr(0, tok.size() - 1);
    op = "=";
    for (const char* o : {">=", "<=", ">", "<", "="}) {
        if (startsWith(body, o)) {
            op = o;
            body.erase(0, std::strlen(o));
            break;
        }
    }
    if (body.empty() || !std::isdigit((unsigned char)body[0]) || !std::isdigit((unsigned char)body.back())) return false;
    int dots = 0;
    for (char c : body) {
        if (c == '.') ++dots;
        else if (!std::isdigit((unsigned char)c)) return false;
    }
    if (dots > 1) return false;
    return parseDouble(body, target);
}
}  // namespace

bool matchesQuery(const std::string& corpus, const std::string& pctField, const std::string& query) {
    std::string q = lowerUtf8(trim(query));
    if (q.empty()) return true;
    std::vector<std::string> tokens;
    std::string cur;
    for (char c : q) {
        if (c == ' ' || c == '\t' || c == ',' || c == ';' || c == '\n' || c == '\r' || c == '\v' || c == '\f') {
            if (!cur.empty()) tokens.push_back(cur);
            cur.clear();
        } else {
            cur += c;
        }
    }
    if (!cur.empty()) tokens.push_back(cur);

    for (const std::string& tok : tokens) {
        std::string op;
        double target = 0;
        if (parsePctToken(tok, op, target)) {
            std::string raw = pctField;
            while (!raw.empty() && raw.back() == '%') raw.pop_back();
            double val = 0;
            if (!parseDouble(raw, val)) return false;
            bool ok = true;
            if (op == ">") ok = val > target;
            else if (op == ">=") ok = val >= target;
            else if (op == "<") ok = val < target;
            else if (op == "<=") ok = val <= target;
            else ok = std::fabs(val - target) < 0.75 || std::nearbyint(val) == std::nearbyint(target);
            if (!ok) return false;
            continue;
        }
        if (corpus.find(tok) != std::string::npos) continue;
        std::vector<std::string> expanded;
        const size_t tokLen = cpCount(tok);
        for (const Concept& c : concepts()) {
            const std::string k = c.key;
            bool inSyns = false;
            for (const char* s : c.syns)
                if (tok == s) inSyns = true;
            if (tok == k) {
                for (const char* s : c.syns) expanded.push_back(s);
            }
            if (tok == k || inSyns || (tokLen >= 4 && (startsWith(k, tok) || startsWith(tok, k)))) {
                expanded.push_back(k);
                for (const char* s : c.syns) expanded.push_back(s);
            }
        }
        bool hit = false;
        for (const std::string& s : expanded)
            if (corpus.find(s) != std::string::npos) {
                hit = true;
                break;
            }
        if (!hit) return false;
    }
    return true;
}

// ---- missions_card + verified intro characters ("Replay Missioni") --------------------------------
namespace {
struct CardRow {
    uint32_t script;
    int chapter, order;
    const char* id;
};
// data.rpf uiProgressDataset -> missions_card, native order. The 5
// cti_ / ao_ activities of the card that missions_catalog.json does not have are left out (no script to arm).
const CardRow kCard[] = {
    {0xB5DDD565u, 1, 1, "int_prolo"},
    {0x72E73A29u, 1, 2, "int_chase"},
    {0xFD01A51Au, 1, 3, "ft_amuco"},
    {0xCD3C3C04u, 1, 4, "ft_kmodshp"},
    {0xC287757Fu, 1, 5, "com_kbos_shop"},
    {0x4D27C0B1u, 1, 6, "com_kbos_colat"},
    {0x232799FCu, 1, 7, "com_kbos_neighb"},
    {0xB4A14A2Fu, 1, 8, "com_kbos_radr"},
    {0x1689EF4Bu, 1, 9, "csc_trh_chart"},
    {0xE01162B1u, 1, 10, "com_sfh_mvfn"},
    {0x541853B2u, 1, 11, "int_priso"},
    {0x6AF44AE3u, 1, 12, "int_bank"},
    {0x15AA1361u, 1, 14, "com_kbos_plndate"},
    {0xD8FDE5E2u, 1, 15, "int_plnsh"},
    {0x7937EE84u, 1, 16, "bil_fun"},
    {0xE991E78Du, 1, 17, "int_air"},
    {0x78BC8DD8u, 1, 18, "com_kbos_clean"},
    {0xB31CD723u, 1, 19, "ho_par_keyco"},
    {0x92E4B039u, 1, 20, "bil_pick"},
    {0xE1986541u, 1, 21, "bil_house"},
    {0x1E1804F6u, 1, 22, "bil_wheel"},
    {0x2AC6BEA2u, 2, 1, "mtl_wake"},
    {0x054F6C98u, 2, 2, "mtl_ambul"},
    {0xD8647210u, 2, 3, "ft_motel_shop"},
    {0x3401D520u, 2, 4, "mtl_drive"},
    {0xA6BA36FBu, 2, 5, "com_mech_intr"},
    {0x12A06BC0u, 2, 7, "mtl_pain"},
    {0x9A376125u, 2, 8, "mtl_mont"},
    {0x0FF67B9Bu, 2, 9, "ho_par_frint"},
    {0xCFBACD79u, 2, 10, "mtl_cont"},
    {0x8B52C44Cu, 2, 11, "mtl_mud"},
    {0xF88ECFB8u, 2, 12, "csc_drt_cnvy"},
    {0x0B496285u, 2, 13, "bil_motel"},
    {0x93C25F1Fu, 3, 1, "clb_meet"},
    {0x098C0329u, 3, 2, "clb_deal"},
    {0x87478AB6u, 3, 3, "rob_veh"},
    {0x6D82EDA9u, 3, 4, "ant_intro"},
    {0x557D0EB1u, 3, 5, "csc_mom_flip"},
    {0xFEDF9406u, 3, 6, "csc_mom_msevn"},
    {0xDA75F60Cu, 3, 7, "com_deal_intr"},
    {0x4DEB9A45u, 3, 8, "com_dlr_miss"},
    {0xFA91B547u, 3, 10, "com_dlr_cook"},
    {0x6A131547u, 3, 11, "com_rob_driveprep"},
    {0x6BDA3A96u, 3, 12, "clb_scuff"},
    {0xC00BE7F1u, 3, 13, "com_cbo_cbint"},
    {0x359B4F78u, 3, 14, "rob_drive"},
    {0x0CB10EF9u, 3, 15, "bil_red"},
    {0xB87825F4u, 3, 16, "rob_boat_j"},
    {0x91B50D5Du, 3, 17, "rob_bank"},
    {0x6CD2EB87u, 3, 19, "ban_setup"},
    {0x9BB3A5AAu, 3, 20, "ban_rescu"},
    {0xEDFB7F73u, 3, 21, "clb_steal"},
    {0x14407421u, 3, 22, "ban_explo"},
    {0x220B60AAu, 3, 23, "ban_carte"},
    {0xFC5335B8u, 3, 24, "ban_safe"},
    {0x3A73C1ADu, 3, 25, "clb_video"},
    {0x4049D28Bu, 3, 26, "clb_tower"},
    {0x5D6C72C6u, 3, 27, "ban_pkbmb"},
    {0x73E0C081u, 3, 28, "ban_final"},
    {0x3CBE07F9u, 4, 1, "mny_hotel"},
    {0x7F9BE28Bu, 4, 2, "sfh_taxi"},
    {0x2E193303u, 4, 3, "mny_car"},
    {0x02724635u, 4, 4, "csc_dig_data"},
    {0xCF4876EAu, 4, 5, "mny_party"},
    {0x3E3771A3u, 4, 6, "air_tail"},
    {0x21734AC6u, 4, 7, "clb_heli"},
    {0x4FA9B1F3u, 4, 9, "com_show_trailer"},
    {0x931FA321u, 4, 10, "air_train"},
    {0x54E02CA3u, 4, 11, "clb_promo"},
    {0xA2845437u, 4, 12, "air_beach"},
    {0x31DB86D3u, 4, 13, "air_bus"},
    {0x733CDC85u, 4, 14, "air_gang"},
    {0x274A038Cu, 4, 15, "air_scope"},
    {0xC734C960u, 4, 16, "mny_escrt"},
    {0x8035BC3Au, 4, 17, "clb_evi"},
    {0x99A94129u, 4, 18, "air_truck"},
    {0x50D5CF7Bu, 4, 19, "mny_kidnp"},
    {0xDA8B7054u, 4, 20, "clb_party"},
    {0x16966C32u, 4, 21, "air_drone"},
    {0x41A9F97Bu, 4, 22, "air_hack"},
    {0x09C642EEu, 4, 23, "air_recru"},
    {0xA06A51D6u, 4, 24, "air_cater"},
    {0x974213CCu, 4, 25, "air_final"},
    {0x61184E47u, 4, 26, "rob_death"},
    {0xFD559AC6u, 4, 27, "bil_confr"},
    {0x1AD09E00u, 5, 1, "coa_helis"},
    {0x8BBF08B3u, 5, 2, "bil_boss"},
    {0x9E9018E1u, 5, 3, "bil_preg"},
    {0xA71512E5u, 5, 4, "coa_dog"},
    {0xE257DD3Cu, 5, 5, "bil_law"},
    {0xEE3186AFu, 5, 6, "bil_preci"},
    {0x8F03F4F9u, 5, 7, "bil_pent"},
};

struct CharRow {
    uint32_t script;
    uint8_t ch;
    bool variable;
};
// the design notes §3.4: "if player != X -> switch to X" in the mission's intro.
const CharRow kIntroChar[] = {
    {0x557D0EB1u, kCharLucia, false},  // La mami è sempre la mami (intro 54BCD37D)
    {0xFEDF9406u, kCharLucia, false},  // Affari immobiliari della Leonida del sud (2E0FCEF1)
    {0x220B60AAu, kCharLucia, false},  // L'anello mancante (72100358)
    {0x098C0329u, kCharJason, false},  // Scelta stupefacente (20453FDE)
    {0xFA91B547u, kCharJason, false},  // Centrifugami questo (404C7603)
    {0x5CBDA7AEu, kCharJason, false},  // Da paraurti a paraurti (70F694EC)
    {0xC00BE7F1u, kCharJason, false},  // Lato Boobie (3E98463B)
    {0x1CE36626u, kCharJason, false},  // treasurehunterrival (D9C74CC8)
    {0x033D1CB3u, kCharJason, false},  // Dispute marittime (E289503D, heuristic reading)
    {0xA65F57A9u, kCharAny, true},     // Dodo alla riscossa! (depends on f108)
    {0x80B5A349u, kCharAny, true},     // Il fuoco della rivoluzione (switch both ways)
    {0xB87825F4u, kCharAny, true},     // Crosstown Traffic (variable)
};
}  // namespace

bool cardPosition(uint32_t missionScript, int& chapter, int& order, const char** cardId) {
    for (const CardRow& r : kCard) {
        if (r.script != missionScript) continue;
        chapter = r.chapter;
        order = r.order;
        if (cardId) *cardId = r.id;
        return true;
    }
    return false;
}

// Same list (and reasons) as UNPLAYABLE_STAGES in tools/extract-missions-catalog.py: EXACT stage names only.
// drivetooutro, emeticsoutro (mid-mission in Bank heist finale), hiddenpassage, postchase, introcs,
// torturecomplete, attackcomplete, chaseend, fightend are playable and must not match.
const char* unplayableStageReason(const std::string& stageName) {
    struct Row {
        const char* name;
        const char* why;
    };
    static const Row kRows[] = {
        {"outro", "outro"},           {"outrocs", "outro"},         {"outrocutscene", "outro"},
        {"outrophase", "outro"},      {"outrostage", "outro"},      {"outroscene", "outro"},
        {"outrotransition", "outro"}, {"outrophonecall", "outro"},  {"outroalt", "outro"},
        {"outrooffice", "outro"},     {"outrocme", "outro"},        {"safehouseoutro", "outro"},
        {"endingcs", "outro"},        {"endscene", "outro"},        {"postmission", "post-mission"},
        {"postoutro", "post-mission"}, {"cleanup", "post-mission"}, {"end", "post-mission"},
        {"endstub", "post-mission"},  {"pass", "mission passed"},   {"debugpass", "mission passed"},
        {"missionpass", "mission passed"}, {"complete", "mission passed"}, {"completed", "mission passed"},
        {"missioncomplete", "mission passed"}, {"fail", "mission failed"}, {"introfail", "mission failed"},
        {"outrofailure", "mission failed"},
    };
    const std::string n = lowerUtf8(trim(stageName));
    if (n.empty()) return nullptr;
    for (const Row& r : kRows)
        if (n == r.name) return r.why;
    return nullptr;
}

uint8_t knownMissionChar(uint32_t missionScript, bool* variable) {
    if (variable) *variable = false;
    for (const CharRow& r : kIntroChar) {
        if (r.script != missionScript) continue;
        if (variable) *variable = r.variable;
        return r.ch;
    }
    return kCharAny;
}

const char* charToken(uint8_t c, bool autoWord) {
    if (c == kCharLucia) return "lucia";
    if (c == kCharJason) return "jason";
    return autoWord ? "auto" : "any";
}

uint8_t parseCharToken(const std::string& s0) {
    const std::string s = lowerUtf8(s0);
    if (s == "lucia" || s == "l" || s == "1" || s == "player_lucia") return kCharLucia;
    if (s == "jason" || s == "j" || s == "2" || s == "player_jason") return kCharJason;
    return kCharAny;
}

const char* loadoutToken(uint8_t l) {
    static const char* const kNames[kLoadoutCount] = {"vanilla", "pistol", "assault", "arsenal", "stealth"};
    return l < kLoadoutCount ? kNames[l] : kNames[0];
}

uint8_t parseLoadoutToken(const std::string& s0) {
    const std::string s = lowerUtf8(s0);
    for (uint8_t i = 0; i < kLoadoutCount; ++i)
        if (s == loadoutToken(i) || s == std::to_string(i)) return i;
    if (s == "pistola") return kLoadoutPistol;
    if (s == "assalto") return kLoadoutAssault;
    if (s == "arsenale") return kLoadoutArsenal;
    return kLoadoutVanilla;
}

}  // namespace detail

// =====================================================================================================
// Storage implementation
// =====================================================================================================
namespace {

using namespace detail;

struct Location {
    double x = 0, y = 0;
    std::string region, district, name;
};

struct CatCp {
    int ord = 1;
    std::string hash, name, scene, noteIt, guideStep;
    std::string unplayable;  // "" = playable; else the reason (catalog "playable": false or unplayableStageReason)
};
struct CatMission {
    std::string hash, scriptName, titleIt, titleEn, category;
    bool hasTrigger = false;
    double tx = 0, ty = 0, tz = 0, th = 0;
    std::vector<CatCp> cps;        // playable checkpoints only: the ones Dear Diary lists and arms
    std::vector<CatCp> hiddenCps;  // unplayable (outro, postmission, pass, fail...): known, never offered
    uint32_t replayId = 0;
    bool replayable = true;  // catalog "replayable": false = the game cannot start it from Replay
    std::vector<uint32_t> completionIds;
    std::string character;  // optional "character": "lucia" | "jason" | "variable" | "" (unknown)
    std::string guideGiver, guideLocation, guideUnlock;
};
struct Catalog {
    std::unordered_map<std::string, CatMission> missions;
    std::unordered_map<std::string, std::vector<std::string>> byCp;
    std::unordered_map<std::string, std::string> aliasesByLowerTitle;
    std::string path, stamp;
};

struct TreeEntry {
    std::vector<std::string> display;
    std::string search;
};
struct SaveTree {
    std::unordered_map<std::string, TreeEntry> bySave;
    std::unordered_map<std::string, std::vector<uint32_t>> completedBySave;
    std::string path, stamp;
};

struct CpInfo {
    std::string missionName, missionEn, category, cpName, scene;
    int ord = 1, cpTotal = 0;
    bool hasTrigger = false;
    double tx = 0, ty = 0, tz = 0, th = 0;
    bool inCatalog = false, cpInCatalog = false;
    uint32_t replayId = 0;
};

struct CpItem {
    CheckpointRec r;
    json::Value extra = json::Value::makeObject();  // unknown keys round-tripped untouched
};

struct VerSizes {
    bool has0 = false, has1 = false, hasM = false;
    uint64_t s0 = 0, s1 = 0, sm = 0;
    bool operator==(const VerSizes& o) const {
        return has0 == o.has0 && has1 == o.has1 && hasM == o.hasM && s0 == o.s0 && s1 == o.s1 && sm == o.sm;
    }
};

struct PendingVersion {
    int vnum = -1;
    VerSizes sizes;
    int stableHits = 0;
    int failures = 0;
    uint64_t firstSeenMs = 0;
    uint64_t retryAfterMs = 0;
    bool boot = false;
};

struct ContainerInfo {
    fs::path dir;
    std::string cname, prefix;
    int maxV = -1;
    fs::path vdir;
};

struct VaultResult {
    bool ok = false;
    bool existing = false;  // already in the vault/index (dedupe)
    bool inTrash = false;   // identical to a save we pruned on purpose (trash/<id>__ts/vault)
    std::string id;
    std::string slot;
    AsavHeader hdr;
    int64_t ts = 0;
};

bool isKnownCpKey(const std::string& k) {
    static const std::set<std::string> kKnown = {
    "id", "timestamp", "mission_script", "checkpoint", "ord", "scene", "cp_name", "cp_total", "mission_en",
    "category", "base_save_id", "mission_name", "pct", "x", "y", "z", "heading", "tx", "ty", "tz", "theading",
    "region", "district", "place", "dist", "in_veh", "clock", "shot", "starred", "manual_qs", "launch_mode",
    "replay_id"};
    return kKnown.count(k) > 0;
}

std::string cleanMissionTitle(const std::string& raw) {
    std::string m = trim(raw);
    for (const char* pfx : {"(Salvataggio automatico) ", "(Autosave) ", "Salvataggio automatico - ", "[QuickSave] "}) {
        if (startsWith(m, pfx)) m = trim(m.substr(std::strlen(pfx)));
    }
    return m.empty() ? "Missione" : m;
}

std::string collapseSpaces(const std::string& s) {
    std::string out;
    bool sp = false;
    for (size_t i = 0; i < s.size();) {
        uint32_t cp = nextCp(s, i);
        if (isUnicodeSpace(cp)) {
            sp = !out.empty();
            continue;
        }
        if (sp) out += ' ';
        sp = false;
        appendUtf8(out, cp);
    }
    return out;
}

bool isHex8(const std::string& s) {
    if (s.size() != 8) return false;
    for (char c : s)
        if (!std::isxdigit((unsigned char)c)) return false;
    return true;
}

std::string usableTitle(const std::string& raw) {
    std::string t = collapseSpaces(raw);
    return (t.empty() || isHex8(t)) ? "" : t;
}
std::string jstr(const json::Value* v) {
    if (!v || v->isNull()) return "";
    return v->asString("");
}

}  // namespace

struct Storage::Impl {
    // ---- paths
    fs::path diaryDir, shotsDir, vaultDir, trashDir, backupsDir, safetyBackupsDir, locationsPath;
    fs::path indexPath, metaPath, statePath, activePagePath, checkpointsPath, armedPath, resumeSessionPath;
    fs::path savesRoot;
    bool savesRootFound = false;
    SavesRootStatus savesRootStatus = SavesRootStatus::Missing;
    std::string savesRootHow;
    std::vector<std::string> ambiguousCandidates;
    uint64_t lastDiscoverMs = 0;
    std::string configStamp;
    std::map<std::string, std::string> config;
    struct FileSig {
        fs::file_time_type mtime{};
        uint64_t size = 0;
    };
    fs::file_time_type sessionStartTime{};
    std::map<std::string, std::map<std::string, FileSig>> candidateSarcBaseline;

    // ---- safety backups & crash recovery proposal
    bool crashRecoveryPending = false;
    std::string crashRecoveryBackupId;
    std::string crashRecoveryReason;
    std::string crashRecoveryLabel;
    int safetyBackupCount = 0;
    std::string latestSafetyBackupId;
    std::string latestSafetyBackupLabel;
    std::string latestSafetyBackupTime;
    int safetyBackupSeq = 0;

    // ---- static data
    std::vector<Location> locs;
    MapBounds bounds;
    Catalog catalog;
    SaveTree tree;
    uint64_t lastReloadCheckMs = 0;

    // ---- meta (diary_meta.json)
    json::Value metaRoot = json::Value::makeObject();
    int page = 1;
    std::string filterQuery;
    bool onlyStarred = false;
    int autosaveKeep = 5;
    bool includeAutosaves = true;
    std::map<std::string, std::string> mounted;
    std::map<std::string, bool> starred;
    std::map<std::string, std::string> kinds, notes, labels;
    std::vector<CpItem> cps;
    bool hasSavedFilter = false;
    json::Value savedFilter;

    // ---- index / vault / live state
    std::vector<SaveEntry> entries;  // newest first
    std::unordered_set<std::string> vaultOk;
    std::unordered_map<std::string, fs::path> trashed;  // pruned id -> trash/<id>__<ts>/vault
    std::map<std::string, int> state;  // container dir name -> last handled v<N>
    std::map<std::string, PendingVersion> pending;
    ArmedRec armed;
    uint64_t quickSaveTagMs = 0;
    bool pruningDisabled = false;
    bool firstPollDone = false;
    bool needRemount = false;       // a mount left slots blocked (P0-1): retried at the next mount point
    bool needInitialMount = true;
    // Lazy mount (v3.0): new saves / pruning / data reloads only mark the page stale. The 14 vanilla slots
    // are restacked once, when the game leaves the world (pause menu, Save/Load screen, loading screen) or
    // when ensurePageMounted() is called, never while playing and never under an open Save/Load list.
    bool pageStale = false;
    bool prevInWorld = false;
    bool sawInWorld = false;
    LivePos lastLivePos;
    uint64_t lastLivePosMs = 0;
    int totalPages = 1, totalMatching = 0;
    bool inited = false;

    // ---- dirty flags
    bool metaDirty = false, indexDirty = false, stateDirty = false, pageFilesDirty = false, publishDirty = true;

    // ---- locks + published snapshot
    mutable RwLock opLock;
    mutable RwLock dataLock;
    std::vector<SaveEntry> pubEntries;
    std::vector<CheckpointRec> pubCps;
    ArmedRec pubArmed;
    PageState pubPage;
    MapBounds pubBounds;
    std::atomic<uint64_t> rev{0};

    // =================================================================================================
    // Discovery / config
    // =================================================================================================
    void readConfig() {
        config.clear();
        const fs::path cfgPath = diaryDir / "config.ini";
        configStamp = fsx::stamp(cfgPath);
        std::string text;
        if (!fsx::readFile(cfgPath, text)) return;
        for (const std::string& raw : splitLines(text)) {
            std::string l = trim(raw);
            if (l.empty() || l[0] == '#' || l[0] == ';' || l[0] == '[') continue;
            size_t eq = l.find('=');
            if (eq == std::string::npos) continue;
            std::string k = lowerUtf8(trim(l.substr(0, eq))), v = trim(l.substr(eq + 1));
            if (v.size() >= 2 && v.front() == '"' && v.back() == '"') v = v.substr(1, v.size() - 2);
            config[k] = v;
        }
    }

    static int countSarcDirs(const fs::path& d) {
        int n = 0;
        for (const fs::path& c : fsx::listDir(d))
            if (fsx::isDir(c) && isValidSlotName(fsx::nameOf(c).substr(0, fsx::nameOf(c).find('~')))) ++n;
        return n;
    }
    static bool looksLikeSaveRoot(const fs::path& d) {
        if (!fsx::isDir(d)) return false;
        if (countSarcDirs(d) > 0) return true;
        for (const fs::path& c : fsx::listDir(d)) {
            std::string n = fsx::nameOf(c);
            if (startsWith(n, "Player") || startsWith(n, "SettingsProfileSettings")) return true;
        }
        return false;
    }
    static std::string canonicalizeDir(const fs::path& p, fs::path& outPath) {
        std::error_code ec;
        fs::path real = fs::canonical(p, ec);
        if (ec) {
            ec.clear();
            real = fs::weakly_canonical(p, ec);
            if (ec) real = p.lexically_normal();
        }
        outPath = real;
        std::string key = real.u8string();
#ifdef _WIN32
        key = lowerUtf8(key);
#endif
        return key;
    }

    struct CandidateRoot {
        fs::path path;
        std::string key;
        std::string source;
    };

    static void addUniqueRoot(const fs::path& dir, const std::string& source, std::vector<CandidateRoot>& out,
                              std::set<std::string>& seenKeys) {
        if (dir.empty() || !fsx::isDir(dir)) return;
        fs::path real;
        const std::string key = canonicalizeDir(dir, real);
        if (key.empty() || !seenKeys.insert(key).second) return;
        out.push_back(CandidateRoot{real, key, source});
    }

    // Collects every candidate <saves>/<xuid>/<guid> directory under `p` (deduplicated by canonical path).
    // Never guesses between multiple folders by SARC count or mtime.
    static void collectGuidDirs(const fs::path& savesBase, const std::string& source, std::vector<CandidateRoot>& out,
                                std::set<std::string>& seenKeys) {
        if (savesBase.empty() || !fsx::isDir(savesBase)) return;
        std::vector<fs::path> withContent, fallbackDirs;
        for (const fs::path& xuid : fsx::listDir(savesBase)) {
            if (!fsx::isDir(xuid)) continue;
            for (const fs::path& guid : fsx::listDir(xuid)) {
                if (!fsx::isDir(guid)) continue;
                if (looksLikeSaveRoot(guid)) withContent.push_back(guid);
                else fallbackDirs.push_back(guid);
            }
        }
        const auto& chosen = !withContent.empty() ? withContent : fallbackDirs;
        for (const fs::path& g : chosen) addUniqueRoot(g, source, out, seenKeys);
    }

    static void collectFromDataOrSaves(const fs::path& p, const std::string& source, std::vector<CandidateRoot>& out,
                                       std::set<std::string>& seenKeys) {
        if (p.empty() || !fsx::isDir(p)) return;
        if (looksLikeSaveRoot(p)) {
            addUniqueRoot(p, source, out, seenKeys);
            return;
        }
        if (fsx::isDir(p / "7952987A" / "saves")) {
            collectGuidDirs(p / "7952987A" / "saves", source, out, seenKeys);
            return;
        }
        if (fsx::isDir(p / "saves")) {
            collectGuidDirs(p / "saves", source, out, seenKeys);
            return;
        }
        collectGuidDirs(p, source, out, seenKeys);
    }

    // Scans regular files inside SARC\d{4} containers under `root` (ignores Player/SettingsProfileSettings/.dd_*).
    static std::map<std::string, FileSig> scanSarcFiles(const fs::path& root) {
        std::map<std::string, FileSig> out;
        if (!fsx::isDir(root)) return out;
        for (const fs::path& c : fsx::listDir(root)) {
            if (!fsx::isDir(c)) continue;
            const std::string cname = fsx::nameOf(c);
            const std::string prefix = cname.substr(0, cname.find('~'));
            if (!isValidSlotName(prefix)) continue;
            for (const fs::path& v : fsx::listDir(c)) {
                if (!fsx::isDir(v)) continue;
                const std::string vname = fsx::nameOf(v);
                if (vname.empty() || vname[0] != 'v') continue;
                for (const fs::path& f : fsx::listDir(v)) {
                    uint64_t sz = 0;
                    if (!fsx::fileSize(f, sz)) continue;
                    std::error_code ec;
                    const auto mt = fs::last_write_time(f, ec);
                    if (ec) continue;
                    out[cname + "/" + vname + "/" + fsx::nameOf(f)] = FileSig{mt, sz};
                }
            }
        }
        return out;
    }

    bool hasSarcWrittenSinceStart(const std::string& canonKey, const fs::path& root) const {
        const auto cur = scanSarcFiles(root);
        auto it = candidateSarcBaseline.find(canonKey);
        if (it != candidateSarcBaseline.end()) {
            const auto& base = it->second;
            for (const auto& kv : cur) {
                auto bit = base.find(kv.first);
                if (bit == base.end()) return true;  // new SARC file/version written after startup
                if (kv.second.size != bit->second.size || kv.second.mtime > bit->second.mtime) return true;
            }
            return false;
        }
        // Brand-new candidate directory created after startup: any SARC written since sessionStartTime counts.
        const auto cutoff = sessionStartTime - std::chrono::milliseconds(50);
        for (const auto& kv : cur) {
            if (kv.second.mtime >= cutoff) return true;
        }
        return false;
    }

    SavesRootStatus resolveCandidateSet(const std::vector<CandidateRoot>& cands, bool recordBaselines, fs::path& outPath,
                                        std::string& outHow, std::vector<std::string>& outAmbig) {
        outPath.clear();
        outHow.clear();
        outAmbig.clear();
        if (cands.empty()) return SavesRootStatus::Missing;
        if (cands.size() == 1) {
            outPath = cands[0].path;
            outHow = cands[0].source;
            return SavesRootStatus::Certain;
        }
        if (recordBaselines) {
            for (const CandidateRoot& c : cands) {
                if (!candidateSarcBaseline.count(c.key)) candidateSarcBaseline[c.key] = scanSarcFiles(c.path);
            }
        }
        std::vector<const CandidateRoot*> written;
        for (const CandidateRoot& c : cands) {
            if (hasSarcWrittenSinceStart(c.key, c.path)) written.push_back(&c);
        }
        if (written.size() == 1) {
            outPath = written[0]->path;
            outHow = written[0]->source + " (SARC written since start)";
            return SavesRootStatus::Certain;
        }
        for (const CandidateRoot& c : cands) outAmbig.push_back(c.path.u8string());
        return SavesRootStatus::Ambiguous;
    }

    std::string safeModeGuidance(bool english = false) const {
        if (savesRootStatus == SavesRootStatus::Ambiguous) {
            return english
                       ? "Multiple save folders found (safe mode). Save manually once or set saves_root in save_diary/config.ini."
                       : "Pi\xC3\xB9 cartelle salvataggi trovate (modalit\xC3\xA0 sicura). Salva a mano una volta o imposta saves_root in save_diary/config.ini.";
        }
        if (savesRootStatus == SavesRootStatus::Blocked) {
            return english ? "Safe mode: PengVIn is using another playthrough or save page."
                           : "Modalit\xC3\xA0 sicura: PengVIn sta usando un'altra partita o pagina salvataggi.";
        }
        return english ? "Saves folder not found (safe mode). Set saves_root in save_diary/config.ini."
                       : "Cartella salvataggi non trovata (modalit\xC3\xA0 sicura). Imposta saves_root in save_diary/config.ini.";
    }

    // PengVIn can serve the title another playthrough or page of saves than the folder's own: hands off meanwhile
    // (safe mode, nothing on disk is touched), logged once per reason.
    bool saveRootBlocked([[maybe_unused]] const fs::path& root) {
#ifdef DEARDIARY_PENGVIN
        const std::string why = ddp::saveRootBlockedWhy(root);
        if (why != blockedWhy) {
            blockedWhy = why;
            logf(why.empty() ? "saves: Main playthrough, page 1 active again%s" : "saves: safe mode while %s", why.c_str());
        }
        return !why.empty();
#else
        return false;
#endif
    }
    std::string blockedWhy;

    bool discoverSavesRoot() {
        lastDiscoverMs = nowMs();
        const SavesRootStatus prevStatus = savesRootStatus;
        const std::vector<std::string> prevAmbig = ambiguousCandidates;
        auto applyCertain = [&](const fs::path& r, const std::string& how) -> bool {
            if (saveRootBlocked(r)) {
                savesRootFound = false;
                savesRootStatus = SavesRootStatus::Blocked;
                savesRootHow = how;
                ambiguousCandidates.clear();
                return false;
            }
            savesRoot = r;
            savesRootFound = true;
            savesRootStatus = SavesRootStatus::Certain;
            savesRootHow = how;
            ambiguousCandidates.clear();
            logf("SAVES_ROOT = %s (via %s)", r.u8string().c_str(), how.c_str());
            return true;
        };

#ifdef DEARDIARY_PENGVIN
        // Only the folder PengVIn itself serves: a larp folder left on the same machine is another game's saves.
        auto it = config.find("saves_root");
        {
            std::string how;
            const fs::path dir = ddp::titleSavesDir(how);
            if (!dir.empty()) {
                std::vector<CandidateRoot> pvCands;
                std::set<std::string> seen;
                collectFromDataOrSaves(dir, how, pvCands, seen);
                fs::path r;
                std::string rHow;
                std::vector<std::string> ambig;
                const SavesRootStatus st = resolveCandidateSet(pvCands, true, r, rHow, ambig);
                if (st == SavesRootStatus::Certain) return applyCertain(r, rHow);
                if (st == SavesRootStatus::Ambiguous) {
                    savesRootFound = false;
                    savesRootStatus = SavesRootStatus::Ambiguous;
                    ambiguousCandidates = ambig;
                    if (prevStatus != SavesRootStatus::Ambiguous || prevAmbig != ambig) {
                        std::string list;
                        for (const auto& a : ambig) list += "\n  " + a;
                        logf("SAVES_ROOT AMBIGUOUS (%d candidates under PengVIn) - safe mode (save manually or set saves_root=):%s",
                             int(ambig.size()), list.c_str());
                    }
                    return false;
                }
            }
        }
        if (it != config.end() && !it->second.empty()) {
            std::vector<CandidateRoot> cfgCands;
            std::set<std::string> seen;
            collectFromDataOrSaves(fsx::pathFromEnvValue(it->second), "config.ini saves_root", cfgCands, seen);
            fs::path r;
            std::string rHow;
            std::vector<std::string> ambig;
            const SavesRootStatus st = resolveCandidateSet(cfgCands, true, r, rHow, ambig);
            if (st == SavesRootStatus::Certain) return applyCertain(r, rHow);
            if (st == SavesRootStatus::Ambiguous) {
                savesRootFound = false;
                savesRootStatus = SavesRootStatus::Ambiguous;
                ambiguousCandidates = ambig;
                return false;
            }
        }
        if (savesRootFound) return true;
        savesRootStatus = SavesRootStatus::Missing;
        ambiguousCandidates.clear();
        if (prevStatus != SavesRootStatus::Missing || !inited) {
            logf("SAVES_ROOT NOT FOUND - safe mode (browsing only, no save is touched).");
        }
        return false;
#else
        auto cfgIt = config.find("saves_root");
        const bool hasCfg = cfgIt != config.end() && !cfgIt->second.empty();

        // Tier 1a: process environment variables set by the runner that launched the game (authoritative).
        static const struct EnvCand {
            const char* name;
            bool checkDataSub;
        } kRunnerEnvs[] = {
            {"LARP_DATA_DIR", true},     {"VICTORY_DATA_DIR", true}, {"VICTORY_HOME", true},
            {"DATA_DIR", true},          {"DARNER_DATA_DIR", true},  {"DARNER_HOME", true},
            {"CLANCY_DATA_DIR", true},   {"JAXE_DATA_DIR", true},    {"LEONIDA_DATA_DIR", true},
            {"KN_DATA_DIR", true},       {"LEILA_DATA_DIR", true},   {"VICTORYX_DATA_DIR", true},
        };
        std::vector<CandidateRoot> envCands;
        std::set<std::string> envSeen;
        for (const EnvCand& ec : kRunnerEnvs) {
            const std::string v = fsx::envUtf8(ec.name);
            if (v.empty()) continue;
            const fs::path p = fsx::pathFromEnvValue(v);
            const size_t before = envCands.size();
            collectFromDataOrSaves(p, ec.name, envCands, envSeen);
            if (ec.checkDataSub && envCands.size() == before) {
                collectFromDataOrSaves(p / "data", ec.name, envCands, envSeen);
            }
        }
        if (!envCands.empty()) {
            fs::path r;
            std::string rHow;
            std::vector<std::string> ambig;
            const SavesRootStatus st = resolveCandidateSet(envCands, true, r, rHow, ambig);
            if (st == SavesRootStatus::Certain) {
                if (hasCfg) {
                    std::vector<CandidateRoot> cfgCheck;
                    std::set<std::string> cfgSeen;
                    collectFromDataOrSaves(fsx::pathFromEnvValue(cfgIt->second), "config.ini saves_root", cfgCheck, cfgSeen);
                    fs::path rCanon;
                    const std::string rKey = canonicalizeDir(r, rCanon);
                    if (cfgCheck.size() != 1 || cfgCheck[0].key != rKey)
                        logf("warn: config.ini saves_root=%s ignored: %s (the directory the game uses) wins",
                             cfgIt->second.c_str(), rHow.c_str());
                }
                return applyCertain(r, rHow);
            }
            if (st == SavesRootStatus::Ambiguous && !hasCfg) {
                savesRootFound = false;
                savesRootStatus = SavesRootStatus::Ambiguous;
                ambiguousCandidates = ambig;
                if (prevStatus != SavesRootStatus::Ambiguous || prevAmbig != ambig) {
                    std::string list;
                    for (const auto& a : ambig) list += "\n  " + a;
                    logf("SAVES_ROOT AMBIGUOUS (%d candidates from process env) - safe mode (save manually or set saves_root=):%s",
                         int(ambig.size()), list.c_str());
                }
                return false;
            }
        }

        // Tier 1b: explicit manual override in save_diary/config.ini (saves_root=).
        if (hasCfg) {
            std::vector<CandidateRoot> cfgCands;
            std::set<std::string> cfgSeen;
            collectFromDataOrSaves(fsx::pathFromEnvValue(cfgIt->second), "config.ini saves_root", cfgCands, cfgSeen);
            fs::path r;
            std::string rHow;
            std::vector<std::string> ambig;
            const SavesRootStatus st = resolveCandidateSet(cfgCands, true, r, rHow, ambig);
            if (st == SavesRootStatus::Certain) return applyCertain(r, rHow);
            if (st == SavesRootStatus::Ambiguous) {
                savesRootFound = false;
                savesRootStatus = SavesRootStatus::Ambiguous;
                ambiguousCandidates = ambig;
                if (prevStatus != SavesRootStatus::Ambiguous || prevAmbig != ambig) {
                    std::string list;
                    for (const auto& a : ambig) list += "\n  " + a;
                    logf("SAVES_ROOT AMBIGUOUS (%d candidates under config.ini saves_root) - safe mode:%s",
                         int(ambig.size()), list.c_str());
                }
                return false;
            }
        }

        // Tier 2: candidate scan across known runner / launcher locations (certain ONLY if unique OR the only
        // one with a SARC file written after startup).
        std::vector<CandidateRoot> autoCands;
        std::set<std::string> autoSeen;
        auto scanDataDir = [&](const fs::path& d, const std::string& src) {
            if (d.empty() || !fsx::isDir(d)) return;
            if (fsx::isDir(d / "7952987A" / "saves")) collectGuidDirs(d / "7952987A" / "saves", src, autoCands, autoSeen);
        };
        auto scanSubDataDirs = [&](const fs::path& base, const std::string& src) {
            if (base.empty() || !fsx::isDir(base)) return;
            for (const fs::path& child : fsx::listDir(base)) {
                if (!fsx::isDir(child)) continue;
                scanDataDir(child / "data", src + "/" + fsx::nameOf(child));
            }
        };

#ifdef _WIN32
        {
            wchar_t exeBuf[MAX_PATH * 4] = {};
            const DWORD n = GetModuleFileNameW(nullptr, exeBuf, DWORD(sizeof(exeBuf) / sizeof(exeBuf[0])));
            if (n > 0 && n < DWORD(sizeof(exeBuf) / sizeof(exeBuf[0]))) {
                const fs::path exeDir = fs::path(exeBuf).parent_path();
                scanDataDir(exeDir / "data", "portable exe/data");
                scanDataDir(exeDir.parent_path() / "data", "portable parent/data");
            }
        }
#endif
        if (std::string v = fsx::envUtf8("XDG_DATA_HOME"); !v.empty()) {
            const fs::path base = fsx::pathFromEnvValue(v);
            scanDataDir(base / "larp" / "data", "XDG_DATA_HOME/larp");
            scanSubDataDirs(base, "XDG_DATA_HOME");
        }
        for (const char* homeVar : {"HOME", "WINEHOMEDIR", "USERPROFILE"}) {
            if (std::string v = fsx::envUtf8(homeVar); !v.empty()) {
                const fs::path base = fsx::pathFromEnvValue(v) / ".local" / "share";
                scanDataDir(base / "larp" / "data", std::string(homeVar) + "/larp");
                scanSubDataDirs(base, homeVar);
            }
        }
        if (std::string v = fsx::envUtf8("LOCALAPPDATA"); !v.empty()) {
            const fs::path base = fsx::pathFromEnvValue(v);
            scanSubDataDirs(base, "LOCALAPPDATA");
            scanDataDir(base / "Leonida" / "d3d12" / "data", "LOCALAPPDATA/Leonida");
            scanDataDir(base / "VictoryX" / "game" / "data", "LOCALAPPDATA/VictoryX");
            scanSubDataDirs(base / "XSEmu" / "runners", "LOCALAPPDATA/XSEmu");
            scanSubDataDirs(base / "AmericasLauncher", "LOCALAPPDATA/AmericasLauncher");
        }
        if (std::string v = fsx::envUtf8("XSEMU_RUNNERS_DIR"); !v.empty()) {
            scanSubDataDirs(fsx::pathFromEnvValue(v), "XSEMU_RUNNERS_DIR");
        }
        if (std::string v = fsx::envUtf8("APPDATA"); !v.empty()) {
            scanSubDataDirs(fsx::pathFromEnvValue(v), "APPDATA");
        }

        fs::path r;
        std::string rHow;
        std::vector<std::string> ambig;
        const SavesRootStatus st = resolveCandidateSet(autoCands, true, r, rHow, ambig);
        if (st == SavesRootStatus::Certain) return applyCertain(r, rHow);
        if (savesRootFound) return true;
        savesRootStatus = st;
        ambiguousCandidates = ambig;
        if (st == SavesRootStatus::Ambiguous) {
            if (prevStatus != SavesRootStatus::Ambiguous || prevAmbig != ambig) {
                std::string list;
                for (const auto& a : ambig) list += "\n  " + a;
                logf("SAVES_ROOT AMBIGUOUS (%d candidates) - safe mode (browsing only, no save is touched). "
                     "Save manually once in-game or set saves_root= in save_diary/config.ini. Candidates:%s",
                     int(ambig.size()), list.c_str());
            }
        } else if (prevStatus != SavesRootStatus::Missing || !inited) {
            logf("SAVES_ROOT NOT FOUND - safe mode (browsing only, no save is touched).");
        }
        return false;
#endif
    }

    // =================================================================================================
    // Locations / map bounds
    // =================================================================================================
    void loadLocations() {
        locs.clear();
        std::string text;
        if (!fsx::readFile(locationsPath, text)) {
            logf("locations.txt not found: %s", locationsPath.u8string().c_str());
            return;
        }
        for (const std::string& raw : splitLines(text)) {
            std::string l = trim(raw);
            if (l.empty() || l[0] == '#') continue;
            std::vector<std::string> p = splitChar(l, '|');
            if (p.size() < 9) continue;
            Location loc;
            if (!parseDouble(p[1], loc.x) || !parseDouble(p[2], loc.y)) continue;
            loc.region = trim(p[4]);
            loc.district = trim(p[5]);
            std::string n = trim(p[8]);
            while (!n.empty() && n.front() == '"') n.erase(0, 1);
            while (!n.empty() && n.back() == '"') n.pop_back();
            loc.name = n;
            locs.push_back(std::move(loc));
        }
        logf("Loaded %d Leonida landmarks", int(locs.size()));
    }

    void computeBounds() {
        bounds = MapBounds{};
        std::string text;
        if (fsx::readFile(diaryDir / "leonida_map.meta", text)) {
            std::vector<std::string> p = splitChar(trim(text), '|');
            if (p.size() >= 4 && parseDouble(p[0], bounds.minX) && parseDouble(p[1], bounds.maxX) &&
                parseDouble(p[2], bounds.minY) && parseDouble(p[3], bounds.maxY) && bounds.maxX > bounds.minX &&
                bounds.maxY > bounds.minY) {
                bounds.valid = true;
                return;
            }
        }
        bounds = boundsFromLocations();
    }

    // Same formula as the daemon's generate_leonida_minimap: landmark extent + 10 % padding, widened to 4:3.
    MapBounds boundsFromLocations() const {
        if (locs.empty()) return MapBounds{};
        double minX = 1e300, maxX = -1e300, minY = 1e300, maxY = -1e300;
        for (const Location& l : locs) {
            minX = std::min(minX, l.x);
            maxX = std::max(maxX, l.x);
            minY = std::min(minY, l.y);
            maxY = std::max(maxY, l.y);
        }
        double padX = (maxX - minX) * 0.10, padY = (maxY - minY) * 0.10;
        minX -= padX, maxX += padX, minY -= padY, maxY += padY;
        const double W = 640, H = 480, target = W / H;
        double spanX = maxX - minX, spanY = maxY - minY;
        if (spanX <= 0 || spanY <= 0) return MapBounds{};
        if (spanX / spanY < target) {
            double need = spanY * target - spanX;
            minX -= need * 0.5;
            maxX += need * 0.5;
        } else {
            double need = spanX / target - spanY;
            minY -= need * 0.5;
            maxY += need * 0.5;
        }
        return MapBounds{true, minX, maxX, minY, maxY};
    }

    // leonida_map.jpg + .meta used by the Save/Load card: generated in-process (no daemon / PIL any more)
    // when missing or older than locations.txt. An up to date map is never rewritten.
    void ensureMinimap() {
        if (locs.empty()) return;
        const fs::path jpg = diaryDir / "leonida_map.jpg", meta = diaryDir / "leonida_map.meta";
        if (fsx::pathExists(jpg) && fsx::pathExists(meta) && fsx::unixMtime(jpg) >= fsx::unixMtime(locationsPath)) return;
        const MapBounds b = boundsFromLocations();
        if (!b.valid) return;
        std::vector<deardiary_capture::MapPoint> pts;
        pts.reserve(locs.size());
        for (const Location& l : locs) {
            deardiary_capture::MapPoint mp;
            mp.x = l.x;
            mp.y = l.y;
            mp.region = l.region;
            mp.district = l.district;
            pts.push_back(std::move(mp));
        }
        if (!deardiary_capture::renderMinimapJpeg(jpg.wstring(), pts, b.minX, b.maxX, b.minY, b.maxY)) {
            logf("minimap: leonida_map.jpg not generated (no GDI+ here or encode failed)");
            return;
        }
        fsx::atomicWrite(meta, fmtFixed(b.minX, 2) + "|" + fmtFixed(b.maxX, 2) + "|" + fmtFixed(b.minY, 2) + "|" +
                                   fmtFixed(b.maxY, 2) + "\n");
        logf("Generated Leonida minimap -> %s", jpg.u8string().c_str());
    }

    void nearestLocation(double x, double y, std::string& region, std::string& district, std::string& place,
                         std::string& dist) const {
        region.clear(), district.clear(), place.clear(), dist.clear();
        const Location* best = nullptr;
        double bestD2 = 1e300;
        for (const Location& l : locs) {
            double dx = l.x - x, dy = l.y - y, d2 = dx * dx + dy * dy;
            if (d2 < bestD2) {
                bestD2 = d2;
                best = &l;
            }
        }
        if (!best) return;
        double dm = std::sqrt(bestD2);
        dist = dm < 1000.0 ? fmtFixed(dm, 0) + " m" : fmtFixed(dm / 1000.0, 1) + " km";
        region = best->region;
        district = best->district;
        place = best->name;
    }

    // =================================================================================================
    // Missions catalog + save mission tree (hot reloaded)
    // =================================================================================================
    std::vector<fs::path> dataCandidates(const char* name) const {
        // Kerosene\addons\<id>\ is where the Workshop (and our zip) put it; save_diary\ is the place of 3.8.1 and earlier.
        return {diaryDir / ".." / "addons" / "githmagl.dear-diary" / name, diaryDir / name, diaryDir / "data" / name};
    }

    bool loadCatalog(bool force) {
        for (const fs::path& p : dataCandidates("missions_catalog.json")) {
            if (!fsx::pathExists(p)) continue;
            std::string st = fsx::stamp(p);
            if (!force && catalog.path == p.u8string() && catalog.stamp == st) return false;
            std::string text, err;
            json::Value root;
            if (!fsx::readFile(p, text) || !json::parse(text, root, &err) || !root.isObject()) {
                logf("missions catalog %s unreadable: %s", p.u8string().c_str(), err.c_str());
                continue;
            }
            Catalog c;
            c.path = p.u8string();
            c.stamp = st;
            const json::Value* ms = root.get("missions");
            std::vector<std::pair<std::string, const json::Value*>> items;
            if (ms && ms->isObject()) {
                for (size_t i = 0; i < ms->keys.size(); ++i) items.push_back({ms->keys[i], &ms->vals[i]});
            } else if (ms && ms->isArray()) {
                for (const json::Value& m : ms->arr) items.push_back({jstr(m.get("script_hash")), &m});
            }
            std::vector<std::string> order;
            struct FlowLink {
                uint32_t hash = 0;
                bool shared = false;
                std::string titleEn;
            };
            std::unordered_map<std::string, std::vector<FlowLink>> flowLinks;
            std::unordered_map<std::string, std::string> missionIds;
            std::unordered_map<uint32_t, std::unordered_set<std::string>> ridOwners;
            for (const auto& kv : items) {
                const json::Value& m = *kv.second;
                if (!m.isObject()) continue;
                std::string sh = jstr(m.get("script_hash"));
                std::string mh = normHex(sh.empty() ? kv.first : sh);
                if (mh.empty()) continue;
                CatMission cm;
                cm.hash = mh;
                cm.scriptName = trim(jstr(m.get("script_name")));
                cm.titleIt = trim(jstr(m.get("title_it")));
                cm.titleEn = trim(jstr(m.get("title_en")));
                cm.category = jstr(m.get("category"));
                cm.character = lowerUtf8(trim(jstr(m.get("character"))));
                if (const json::Value* t = m.get("trigger"); t && t->isObject()) {
                    const json::Value *x = t->get("x"), *y = t->get("y"), *z = t->get("z"), *h = t->get("heading");
                    if (x && y && z) {
                        double vx = x->asNumber(NAN), vy = y->asNumber(NAN), vz = z->asNumber(NAN);
                        double vh = (h && !h->isNull()) ? h->asNumber(NAN) : 0.0;
                        if (std::isfinite(vx) && std::isfinite(vy) && std::isfinite(vz) && std::isfinite(vh)) {
                            cm.hasTrigger = true;
                            cm.tx = vx, cm.ty = vy, cm.tz = vz, cm.th = vh;
                        }
                    }
                }
                if (const json::Value* r = m.get("replay_id"); r && !r->isNull()) {
                    cm.replayId = r->isNumber() ? uint32_t(r->num) : parseHex32(r->asString(""));
                    if (cm.replayId) ridOwners[cm.replayId].insert(mh);
                }
                if (const json::Value* rp = m.get("replayable"); rp && rp->isBool()) cm.replayable = rp->asBool(true);
                if (const std::string mid = trim(jstr(m.get("mission_id"))); !mid.empty()) missionIds[mh] = mid;
                if (const json::Value* fl = m.get("flow"); fl && fl->isArray()) {
                    auto& dst = flowLinks[mh];
                    for (const json::Value& f : fl->arr) {
                        if (!f.isObject()) continue;
                        const std::string fn = trim(jstr(f.get("name")));
                        if (fn.empty()) continue;
                        uint32_t fh = 0;
                        if (fn.size() == 8 && parseHex32(fn) != 0) {
                            bool allHex = true;
                            for (char ch : fn)
                                if (!((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f') || (ch >= 'A' && ch <= 'F')))
                                    allHex = false;
                            fh = allHex ? parseHex32(fn) : joaatLower(fn);
                        } else {
                            fh = joaatLower(fn);
                        }
                        if (!fh) continue;
                        const std::string lk = jstr(f.get("link"));
                        dst.push_back(FlowLink{fh, startsWith(lk, "constant (shared"), trim(jstr(f.get("title_en")))});
                    }
                }
                if (const json::Value* g = m.get("guide"); g && g->isArray() && !g->arr.empty() && g->arr[0].isObject()) {
                    const json::Value& g0 = g->arr[0];
                    cm.guideGiver = trim(jstr(g0.get("giver")));
                    cm.guideLocation = trim(jstr(g0.get("location")));
                    cm.guideUnlock = trim(jstr(g0.get("unlock")));
                }
                if (const json::Value* cl = m.get("checkpoints"); cl && cl->isArray()) {
                    int i = 0;
                    for (const json::Value& cp : cl->arr) {
                        ++i;
                        if (!cp.isObject()) continue;
                        CatCp cc;
                        cc.hash = normHex(jstr(cp.get("hash")));
                        const json::Value* o = cp.get("ord");
                        double ov = o ? o->asNumber(NAN) : NAN;
                        cc.ord = std::isfinite(ov) ? int(ov) : i;
                        cc.name = jstr(cp.get("name"));
                        cc.scene = jstr(cp.get("scene"));
                        cc.noteIt = trim(jstr(cp.get("note_it")));
                        cc.guideStep = trim(jstr(cp.get("guide_step")));
                        // unplayable: the catalog flag ("playable": false) or the stage name rule (older catalogs)
                        const json::Value* pl = cp.get("playable");
                        if (pl && pl->isBool() && !pl->b) {
                            cc.unplayable = trim(jstr(cp.get("unplayable")));
                            if (cc.unplayable.empty()) cc.unplayable = "catalog";
                        } else if (const char* why = unplayableStageReason(cc.name)) {
                            cc.unplayable = why;
                        }
                        if (!cc.hash.empty()) c.byCp[cc.hash].push_back(mh);  // still identifies the mission
                        (cc.unplayable.empty() ? cm.cps : cm.hiddenCps).push_back(std::move(cc));
                    }
                    std::stable_sort(cm.cps.begin(), cm.cps.end(), [](const CatCp& a, const CatCp& b) { return a.ord < b.ord; });
                }
                if (!c.missions.count(mh)) order.push_back(mh);
                c.missions[mh] = std::move(cm);
            }
            for (const std::string& mh : order) {
                CatMission& m = c.missions[mh];
                std::set<uint32_t> cids;
                if (m.replayId) cids.insert(m.replayId);
                if (auto mit = missionIds.find(mh); mit != missionIds.end()) cids.insert(joaatLower(mit->second));
                int cardCh = 0, cardOrd = 0;
                const char* cardId = nullptr;
                if (cardPosition(parseHex32(mh), cardCh, cardOrd, &cardId) && cardId && *cardId)
                    cids.insert(joaatLower(cardId));
                const std::string mtitleEn = lowerUtf8(m.titleEn);
                if (auto fit = flowLinks.find(mh); fit != flowLinks.end()) {
                    for (const FlowLink& fl : fit->second) {
                        auto ro = ridOwners.find(fl.hash);
                        if (ro != ridOwners.end() && !ro->second.count(mh)) continue;  // belongs to another part/mission
                        if (!fl.shared || (!fl.titleEn.empty() && !mtitleEn.empty() && lowerUtf8(fl.titleEn) == mtitleEn))
                            cids.insert(fl.hash);
                    }
                }
                m.completionIds.assign(cids.begin(), cids.end());
                std::string all;
                for (const std::string* n : {&m.titleIt, &m.titleEn, &m.scriptName})
                    if (!n->empty()) all += (all.empty() ? "" : " ") + *n;
                for (const std::string* n : {&m.titleIt, &m.titleEn, &m.scriptName}) {
                    if (n->empty()) continue;
                    std::string k = lowerUtf8(*n);
                    if (!c.aliasesByLowerTitle.count(k)) c.aliasesByLowerTitle[k] = all;
                }
            }
            size_t ncp = 0, nhidden = 0;
            for (const auto& kv : c.missions) ncp += kv.second.cps.size(), nhidden += kv.second.hiddenCps.size();
            catalog = std::move(c);
            logf("Missions catalog: %d missions, %d playable checkpoints (%d unplayable hidden) from %s",
                 int(catalog.missions.size()), int(ncp), int(nhidden), catalog.path.c_str());
            return true;
        }
        if (catalog.path != "missing") {
            logf("Missions catalog not found (graceful fallback: names from ASI/base save)");
            catalog = Catalog{};
            catalog.path = "missing";
            return true;
        }
        return false;
    }

    bool loadTree(bool force) {
        for (const fs::path& p : dataCandidates("save_mission_tree.json")) {
            if (!fsx::pathExists(p)) continue;
            std::string st = fsx::stamp(p);
            if (!force && tree.path == p.u8string() && tree.stamp == st) return false;
            std::string text, err;
            json::Value raw;
            if (!fsx::readFile(p, text) || !json::parse(text, raw, &err) || !raw.isObject()) {
                logf("save mission tree %s unreadable: %s", p.u8string().c_str(), err.c_str());
                continue;
            }
            tree = normalizeTree(raw);
            tree.path = p.u8string();
            tree.stamp = st;
            logf("Save mission tree: activatable missions for %d save(s) from %s", int(tree.bySave.size()), tree.path.c_str());
            return true;
        }
        if (tree.path != "missing") {
            logf("Save mission tree not found (no activatable missions per save)");
            tree = SaveTree{};
            tree.path = "missing";
            return true;
        }
        return false;
    }

    static SaveTree normalizeTree(const json::Value& raw) {
        static const json::Value kEmpty = json::Value::makeObject();
        const json::Value* flow = raw.get("flow_missions");
        const json::Value* m2s = raw.get("missions_to_saves");
        const json::Value* saves = raw.get("saves");
        if (!flow || !flow->isObject()) flow = &kEmpty;
        if (!m2s || !m2s->isObject()) m2s = &kEmpty;
        if (!saves || !saves->isObject()) saves = &kEmpty;

        struct Item {
            std::string it, en;
            int rank = 4;
            std::set<std::string> names;
            int order = 0;
        };
        std::unordered_map<std::string, std::vector<Item>> perSave;
        auto kindRank = [](const std::string& k) {
            std::string l = lowerUtf8(k);
            if (l == "storymission" || l == "story") return 1;
            if (l == "contactmission" || l == "side") return 2;
            if (l == "flowtask" || l == "task") return 3;
            return 4;
        };
        auto add = [&](const std::string& sid, const std::string& itRaw, const std::string& enRaw, const std::string& kind,
                       bool rank0) {
            std::string it = usableTitle(itRaw), en = usableTitle(enRaw);
            if (it.empty() && en.empty()) return;
            std::vector<Item>& lst = perSave[sid];
            std::set<std::string> names;
            if (!it.empty()) names.insert(lowerUtf8(it));
            if (!en.empty()) names.insert(lowerUtf8(en));
            for (Item& m : lst) {
                bool inter = false;
                for (const std::string& n : names)
                    if (m.names.count(n)) inter = true;
                if (inter) {
                    if (m.it.empty()) m.it = it;
                    if (m.en.empty()) m.en = en;
                    m.names.insert(names.begin(), names.end());
                    m.rank = std::min(m.rank, rank0 ? 0 : m.rank);
                    return;
                }
            }
            Item n;
            n.it = it;
            n.en = en;
            n.rank = rank0 ? 0 : kindRank(kind);
            n.names = names;
            n.order = int(lst.size());
            lst.push_back(std::move(n));
        };
        auto nodeTitles = [&](const std::string& node, const std::string& fallback, std::string& it, std::string& en,
                              std::string& kind) {
            const json::Value* f = flow->get(upperAscii(node));
            if (!f) f = flow->get(node);
            if (!f || !f->isObject()) f = &kEmpty;
            it = jstr(f->get("title_it"));
            en = jstr(f->get("title_en"));
            kind = jstr(f->get("kind"));
            if (const json::Value* sc = f->get("scripts"); sc && sc->isArray()) {
                for (const json::Value& sh : sc->arr) {
                    const json::Value* m = m2s->get(upperAscii(sh.asString("")));
                    if (!m || !m->isObject()) continue;
                    if (it.empty()) it = jstr(m->get("title_it"));
                    if (en.empty()) en = jstr(m->get("title_en"));
                    if (kind.empty()) kind = jstr(m->get("category"));
                }
            }
            if (usableTitle(it).empty() && usableTitle(en).empty()) it = fallback;
        };
        for (size_t i = 0; i < saves->keys.size(); ++i) {
            const std::string& sid = saves->keys[i];
            const json::Value& sv = saves->vals[i];
            if (!sv.isObject()) continue;
            std::set<std::string> nextNodes;
            const json::Value* ns = sv.get("next_story");
            if (ns && ns->isArray())
                for (const json::Value& n : ns->arr)
                    if (n.isObject()) nextNodes.insert(upperAscii(jstr(n.get("node"))));
            if (ns && ns->isArray())
                for (const json::Value& n : ns->arr) {
                    if (!n.isObject()) continue;
                    std::string it, en, kind;
                    nodeTitles(jstr(n.get("node")), jstr(n.get("title")), it, en, kind);
                    add(sid, it, en, kind, true);
                }
            if (const json::Value* ac = sv.get("activatable"); ac && ac->isArray())
                for (const json::Value& a : ac->arr) {
                    if (!a.isObject()) continue;
                    std::string node = upperAscii(jstr(a.get("node")));
                    std::string it, en, kind;
                    nodeTitles(node, jstr(a.get("title")), it, en, kind);
                    add(sid, it, en, kind, nextNodes.count(node) > 0);
                }
        }
        for (const json::Value& m : m2s->vals) {
            if (!m.isObject()) continue;
            const json::Value* ai = m.get("activatable_in");
            if (!ai || !ai->isArray()) continue;
            for (const json::Value& sid : ai->arr)
                add(sid.asString(""), jstr(m.get("title_it")), jstr(m.get("title_en")), jstr(m.get("category")), false);
        }
        SaveTree out;
        for (size_t i = 0; i < saves->keys.size(); ++i) {
            const std::string& sid = saves->keys[i];
            const json::Value& sv = saves->vals[i];
            if (!sv.isObject()) continue;
            if (const json::Value* cr = sv.get("completion_records"); cr && cr->isArray()) {
                std::vector<uint32_t> hashes;
                hashes.reserve(cr->arr.size());
                for (const json::Value& r : cr->arr) {
                    if (!r.isObject()) continue;
                    const uint32_t h = parseHex32(jstr(r.get("hash")));
                    if (h) hashes.push_back(h);
                }
                if (!hashes.empty()) out.completedBySave[sid] = std::move(hashes);
            }
        }
        for (auto& kv : perSave) {
            std::vector<Item>& lst = kv.second;
            std::stable_sort(lst.begin(), lst.end(), [](const Item& a, const Item& b) {
                int ia = a.it.empty() ? 1 : 0, ib = b.it.empty() ? 1 : 0;
                if (a.rank != b.rank) return a.rank < b.rank;
                if (ia != ib) return ia < ib;
                return a.order < b.order;
            });
            TreeEntry te;
            for (const Item& m : lst) {
                te.display.push_back(!m.it.empty() ? m.it : m.en);
                if (!m.it.empty()) te.search += (te.search.empty() ? "" : " ") + m.it;
                if (!m.en.empty() && m.en != m.it) te.search += (te.search.empty() ? "" : " ") + m.en;
            }
            out.bySave[kv.first] = std::move(te);
        }
        return out;
    }

    const TreeEntry& activeFor(const std::string& id) const {
        static const TreeEntry kNone;
        auto it = tree.bySave.find(id);
        return it == tree.bySave.end() ? kNone : it->second;
    }

    std::string activeText(const std::string& id) const {
        const TreeEntry& t = activeFor(id);
        std::string out;
        for (size_t i = 0; i < t.display.size() && i < size_t(kActiveMissionsMax); ++i) {
            std::string n = t.display[i];
            std::replace(n.begin(), n.end(), '|', ' ');
            out += (out.empty() ? "" : ", ") + n;
        }
        return out;
    }

    static std::string missionTitle(const CatMission* m, const std::string& fallback) {
        if (!m) return fallback;
        for (const std::string* s : {&m->titleIt, &m->titleEn, &m->scriptName})
            if (!trim(*s).empty()) return trim(*s);
        return fallback;
    }

    void catalogCheckpoint(const std::string& missionHex, const std::string& cpHex, const CatMission*& m,
                           const CatCp*& cp) const {
        m = nullptr;
        cp = nullptr;
        std::string cph = normHex(cpHex);
        auto it = catalog.missions.find(normHex(missionHex));
        if (it != catalog.missions.end()) m = &it->second;
        if (!m) {
            auto o = catalog.byCp.find(cph);
            if (o != catalog.byCp.end() && o->second.size() == 1) {
                auto it2 = catalog.missions.find(o->second[0]);
                if (it2 != catalog.missions.end()) m = &it2->second;
            }
        }
        if (!m) return;
        for (const std::vector<CatCp>* list : {&m->cps, &m->hiddenCps})
            for (const CatCp& c : *list)
                if (c.hash == cph) {
                    cp = &c;
                    return;
                }
    }

    // The catalog checkpoint (mission, cp) when it is UNPLAYABLE (outro, postmission, pass...), else nullptr.
    const CatCp* unplayableCp(uint32_t script, uint32_t cpHash) const {
        if (script == 0 || cpHash == 0) return nullptr;
        const CatMission* m = nullptr;
        const CatCp* cp = nullptr;
        catalogCheckpoint(hex8(script), hex8(cpHash), m, cp);
        return (cp && !cp->unplayable.empty()) ? cp : nullptr;
    }
    bool isUnplayableRec(const CheckpointRec& r) const { return unplayableCp(r.missionScript, r.checkpointHash) != nullptr; }

    CpInfo resolveCheckpointInfo(const std::string& missionHex, const std::string& cpHex, int asiOrd,
                                 const std::string& asiScene) const {
        const CatMission* m = nullptr;
        const CatCp* cp = nullptr;
        catalogCheckpoint(missionHex, cpHex, m, cp);
        CpInfo i;
        i.missionName = missionTitle(m, "Missione " + normHex(missionHex));
        i.missionEn = m ? m->titleEn : "";
        i.category = m ? m->category : "";
        i.ord = cp ? cp->ord : std::max(1, asiOrd);
        i.cpName = cp ? cp->name : "";
        i.scene = (cp && !cp->scene.empty()) ? cp->scene : asiScene;
        i.cpTotal = m ? int(m->cps.size()) : 0;
        if (m && m->hasTrigger) {
            i.hasTrigger = true;
            i.tx = m->tx, i.ty = m->ty, i.tz = m->tz, i.th = m->th;
        }
        i.inCatalog = m != nullptr;
        i.cpInCatalog = cp != nullptr;
        i.replayId = m ? m->replayId : 0;
        return i;
    }

    int enrichCheckpoints() {
        if (catalog.missions.empty()) return 0;
        int changed = 0;
        for (CpItem& it : cps) {
            CheckpointRec& c = it.r;
            CpInfo info = resolveCheckpointInfo(hex8(c.missionScript), hex8(c.checkpointHash), c.ord, c.scene);
            if (!info.inCatalog) continue;
            auto upd = [&](auto& field, const auto& v) {
                if (field != v) {
                    field = v;
                    ++changed;
                }
            };
            upd(c.missionName, info.missionName);
            upd(c.missionEn, info.missionEn);
            upd(c.category, info.category);
            upd(c.cpTotal, info.cpTotal);
            if (info.cpInCatalog) {
                upd(c.ord, info.ord);
                upd(c.cpName, info.cpName);
                upd(c.scene, info.scene);
            }
            if (!c.hasTrigger && info.hasTrigger) {
                c.hasTrigger = true;
                c.triggerPos = Vec3{float(info.tx), float(info.ty), float(info.tz)};
                c.triggerHeading = float(info.th);
                ++changed;
            }
            if (c.replayId == 0 && info.replayId != 0) upd(c.replayId, info.replayId);
        }
        if (changed) {
            logf("Catalog: refreshed %d checkpoint field(s)", changed);
            metaDirty = pageFilesDirty = publishDirty = true;
        }
        return changed;
    }

    void reloadDataIfChanged(bool force) {
        uint64_t t = nowMs();
        if (!force && t - lastReloadCheckMs < 3000) return;
        lastReloadCheckMs = t;
        if (loadCatalog(false)) {
            enrichCheckpoints();
            dropUnplayableArmed("catalog reload");
            pageFilesDirty = publishDirty = true;
        }
        if (loadTree(false)) {
            for (SaveEntry& e : entries) refreshDerived(e);
            indexDirty = publishDirty = true;
            if (!filterQuery.empty()) pageStale = true;
        }
    }

    // =================================================================================================
    // Entries: derived fields, kind, search corpus
    // =================================================================================================
    std::string inferKind(const SaveEntry& e) const {
        auto it = kinds.find(e.id);
        const std::string& k = it != kinds.end() ? it->second : e.kind;
        if (k == "manual" || k == "quicksave" || k == "autosave" || k == "snapshot") return k;
        if (e.slot == "SNAP") return "snapshot";
        if (e.slot == "SARC0015") return "autosave";
        return "manual";
    }
    bool isStarred(const std::string& id) const {
        auto it = starred.find(id);
        return it != starred.end() && it->second;
    }
    std::string labelOf(const std::string& id) const {
        auto it = labels.find(id);
        return it == labels.end() ? "" : it->second;
    }
    void refreshDerived(SaveEntry& e) const {
        e.starred = isStarred(e.id);
        e.kind = inferKind(e);
        e.customLabel = cleanLabel(labelOf(e.id));
        e.activeMissions = activeFor(e.id).display;
        e.activeMissionsText = activeText(e.id);
        e.inVault = vaultOk.count(e.id) > 0;
    }
    SaveEntry* findEntry(const std::string& id) {
        for (SaveEntry& e : entries)
            if (e.id == id) return &e;
        return nullptr;
    }
    void sortEntries() {
        std::stable_sort(entries.begin(), entries.end(), [](const SaveEntry& a, const SaveEntry& b) { return a.id > b.id; });
    }

    std::string missionAliases(const std::string& mission) const {
        std::string t = lowerUtf8(trim(cleanMissionTitle(mission)));
        if (t.empty() || t == "missione") return "";
        auto it = catalog.aliasesByLowerTitle.find(t);
        return it == catalog.aliasesByLowerTitle.end() ? "" : it->second;
    }

    static std::string checkpointSearchText(const CheckpointRec& c) {
        std::string ordS = std::to_string(c.ord);
        std::string scene = c.scene;
        std::replace(scene.begin(), scene.end(), '/', ' ');
        std::replace(scene.begin(), scene.end(), '_', ' ');
        std::vector<std::string> parts = {"checkpoint cp missione mission", "cp" + ordS, "#" + ordS,
                                          c.cpTotal ? ordS + "/" + std::to_string(c.cpTotal) : "", c.missionName,
                                          c.missionEn, c.category, c.cpName, scene, hex8(c.missionScript),
                                          hex8(c.checkpointHash)};
        if (c.starred) parts.push_back("starred preferiti stellina");
        std::string out;
        for (const std::string& p : parts)
            if (!p.empty()) out += (out.empty() ? "" : " ") + p;
        return out;
    }

    std::unordered_map<std::string, std::string> checkpointTextByBase() const {
        std::unordered_map<std::string, std::string> out;
        for (const CpItem& it : cps) {
            if (it.r.baseSaveId.empty()) continue;
            std::string& s = out[it.r.baseSaveId];
            s += (s.empty() ? "" : " ") + checkpointSearchText(it.r);
        }
        return out;
    }

    std::string entryCorpus(const SaveEntry& e, const std::string& extra) const {
        const std::string kind = inferKind(e);
        const std::string st = isStarred(e.id) ? "starred star preferiti stellina \xE2\x98\x85" : "";
        const std::string veh = e.inVehicle ? "veicolo vehicle auto car macchina guidando" : "piedi on_foot foot";
        auto nt = notes.find(e.id);
        std::string altDate;
        const std::string& ts = e.timestamp;  // YYYY-MM-DD HH:MM
        if (ts.size() >= 16 && ts[4] == '-' && ts[7] == '-' && ts[10] == ' ' && ts[13] == ':')
            altDate = ts.substr(8, 2) + "/" + ts.substr(5, 2) + " " + ts.substr(8, 2) + "/" + ts.substr(5, 2) + "/" +
                      ts.substr(2, 2) + " " + ts.substr(11, 5);
        std::string pctInt;
        if (endsWith(e.pct, "%")) {
            double v = 0;
            if (parseDouble(e.pct.substr(0, e.pct.size() - 1), v))
                pctInt = std::to_string((long long)std::nearbyint(v)) + "% " + std::to_string((long long)v) + "%";
        }
        const std::string parts[] = {e.id, ts, altDate, e.slot, kind, e.mission, e.pct, pctInt, e.region, e.district,
                                     e.place, veh, timeOfDayTags(e.clockStr), st,
                                     nt == notes.end() ? std::string() : nt->second, missionAliases(e.mission),
                                     labelOf(e.id), activeFor(e.id).search, extra};
        std::string out;
        bool first = true;
        for (const std::string& p : parts) {
            if (!first) out += ' ';
            out += p;
            first = false;
        }
        return lowerUtf8(out);
    }

    // =================================================================================================
    // Vault
    // =================================================================================================
    bool vaultCompleteOnDisk(const std::string& id) const {
        if (!isSafeId(id)) return false;
        fs::path d = vaultDir / fs::u8path(id);
        uint64_t s0 = 0, s1 = 0;
        if (!fsx::fileSize(d / "0", s0) || !fsx::fileSize(d / "1", s1) || s0 == 0 || s1 == 0) return false;
        std::string head;
        if (!fsx::readFile(d / "0", head, 4) || head != "ASAV") return false;
        return true;
    }
    bool isVaultOk(const std::string& id) const { return vaultOk.count(id) > 0; }

    static bool statVersion(const fs::path& vdir, VerSizes& v) {
        v = VerSizes{};
        v.has0 = fsx::fileSize(vdir / "0", v.s0);
        v.has1 = fsx::fileSize(vdir / "1", v.s1);
        v.hasM = fsx::fileSize(vdir / "manifest", v.sm);
        return v.has0 && v.has1;
    }

    static bool blobsEqual(const fs::path& a, const fs::path& b) {
        for (const char* fn : {"0", "1"}) {
            uint64_t sa = 0, sb = 0;
            if (!fsx::fileSize(a / fn, sa) || !fsx::fileSize(b / fn, sb) || sa != sb) return false;
        }
        for (const char* fn : {"0", "1"}) {
            std::string da, db;
            if (!fsx::readFile(a / fn, da) || !fsx::readFile(b / fn, db) || da != db) return false;
        }
        return true;
    }

    // Highest v<N> (with a "0" blob) inside a container; ignores v<N>.new staging dirs.
    // (Real SARC0015 containers hold hundreds of versions: only the top candidates are stat'ed.)
    static void scanVersions(const fs::path& cdir, int& maxV, fs::path& vdir) {
        maxV = -1;
        vdir.clear();
        std::vector<std::pair<int, fs::path>> cand;
        for (const fs::path& v : fsx::listDir(cdir)) {
            std::string n = fsx::nameOf(v);
            if (n.size() < 2 || n[0] != 'v') continue;
            long long num = 0;
            if (!parseInt(n.substr(1), num) || num < 0 || num > 1000000000LL) continue;
            cand.push_back({int(num), v});
        }
        std::sort(cand.begin(), cand.end(), [](const auto& x, const auto& y) { return x.first > y.first; });
        for (const auto& c : cand)
            if (fsx::pathExists(c.second / "0")) {
                maxV = c.first;
                vdir = c.second;
                return;
            }
    }

    std::vector<ContainerInfo> scanContainers() const {
        std::vector<ContainerInfo> out;
        if (!savesRootFound) return out;
        for (const fs::path& c : fsx::listDir(savesRoot)) {
            if (!fsx::isDir(c)) continue;
            ContainerInfo ci;
            ci.dir = c;
            ci.cname = fsx::nameOf(c);
            ci.prefix = ci.cname.substr(0, ci.cname.find('~'));
            if (!isValidSlotName(ci.prefix)) continue;  // Player, SettingsProfileSettings, .dd_trash_*, ...
            scanVersions(c, ci.maxV, ci.vdir);
            if (ci.maxV >= 0) out.push_back(std::move(ci));
        }
        std::sort(out.begin(), out.end(), [](const ContainerInfo& a, const ContainerInfo& b) { return a.cname < b.cname; });
        return out;
    }

    int stateOf(const std::string& cname) const {
        auto it = state.find(cname);
        return it == state.end() ? -1 : it->second;
    }

    // Copy one container version into vault/<id>/ (via <id>.partial, flushed + verified). P0-2.
    VaultResult vaultVersion(const std::string& cname, int vnum, const fs::path& vdir) {
        VaultResult r;
        std::string head;
        fsx::readFile(vdir / "0", head, 0x180);
        r.hdr = parseAsavHeader(head);
        const std::string prefix = cname.substr(0, cname.find('~'));
        r.slot = isValidSlotName(r.hdr.slot) ? r.hdr.slot : (isValidSlotName(prefix) ? prefix : "");  // P2-28
        if (r.slot.empty()) {
            logf("vault: refusing %s/v%d: invalid slot name", cname.c_str(), vnum);
            return r;
        }
        r.ts = (r.hdr.valid && r.hdr.unixTs > 1500000000u) ? int64_t(r.hdr.unixTs) : fsx::unixMtime(vdir);
        const std::string tsPart = fmtTime(r.ts, "%Y%m%d_%H%M%S");
        r.id = tsPart + "_" + r.slot + "_v" + std::to_string(vnum);
        if (!isSafeId(r.id)) {
            logf("vault: unsafe id '%s' refused", r.id.c_str());
            return r;
        }
        const fs::path final = vaultDir / fs::u8path(r.id);

        // dedupe 1: identical id already verified in the vault
        if (isVaultOk(r.id) && blobsEqual(final, vdir)) {
            r.ok = true;
            r.existing = findEntry(r.id) != nullptr;
            return r;
        }
        // dedupe 2: one of our own mounted copies (same header ts, byte-identical blobs, other slot/v<N>;
        // slot-agnostic so a copy whose header slot was rejected (P2-28) still matches)
        const std::string pfx = tsPart + "_";
        for (const SaveEntry& e : entries) {
            if (startsWith(e.id, pfx) && e.id != r.id && isVaultOk(e.id) && blobsEqual(vaultDir / fs::u8path(e.id), vdir)) {
                r.ok = true;
                r.existing = true;
                r.id = e.id;
                return r;
            }
        }
        // dedupe 3: a mounted copy of a save that pruning already moved to trash/ (not a new save)
        for (const auto& kv : trashed) {
            if (startsWith(kv.first, pfx) && blobsEqual(kv.second, vdir)) {
                r.ok = r.existing = r.inTrash = true;
                r.id = kv.first;
                return r;
            }
        }

        if (r.hdr.valid && !r.hdr.slot.empty() && !isValidSlotName(r.hdr.slot))
            logf("vault: header slot '%s' rejected (P2-28), using %s", sanitizeField(r.hdr.slot).c_str(), r.slot.c_str());
        fs::path partial = vaultDir / fs::u8path(r.id + ".partial");
        fsx::removeAll(partial);
        if (!fsx::createDirs(partial)) {
            logf("vault: cannot create %s", partial.u8string().c_str());
            return r;
        }
        bool ok = true;
        for (const char* fn : {"0", "1", "manifest"}) {
            fs::path src = vdir / fn;
            if (std::strcmp(fn, "manifest") == 0 && !fsx::pathExists(src)) continue;
            if (!fsx::copyFileVerified(src, partial / fn)) {
                logf("vault: copy/verify FAILED for %s/%s (source changing, disk full or I/O error)", r.id.c_str(), fn);
                ok = false;
                break;
            }
        }
        if (ok) {
            fsx::flushDir(partial);
            if (fsx::pathExists(final)) {
                fs::path aside = vaultDir / fs::u8path(r.id + ".broken-" + std::to_string((long long)unixNow()));
                if (!fsx::moveDir(final, aside)) ok = false;
                else logf("vault: previous incomplete %s moved aside", r.id.c_str());
            }
        }
        if (ok && !fsx::moveDir(partial, final)) {
            logf("vault: rename %s.partial -> %s FAILED", r.id.c_str(), r.id.c_str());
            ok = false;
        }
        if (!ok) {
            fsx::removeAll(partial);
            return r;
        }
        fsx::flushDir(vaultDir);
        vaultOk.insert(r.id);
        r.ok = true;
        r.existing = findEntry(r.id) != nullptr;
        return r;
    }

    // Legacy daemon layout: backups/<id>/ -> vault/<id>/ (verified copy).
    bool migrateFromBackups(const std::string& id) {
        fs::path src = backupsDir / fs::u8path(id);
        if (!fsx::pathExists(src / "0") || !fsx::pathExists(src / "1")) return false;
        fs::path partial = vaultDir / fs::u8path(id + ".partial"), final = vaultDir / fs::u8path(id);
        fsx::removeAll(partial);
        if (!fsx::createDirs(partial)) return false;
        for (const char* fn : {"0", "1", "manifest"}) {
            if (std::strcmp(fn, "manifest") == 0 && !fsx::pathExists(src / fn)) continue;
            if (!fsx::copyFileVerified(src / fn, partial / fn)) {
                fsx::removeAll(partial);
                return false;
            }
        }
        if (fsx::pathExists(final)) {
            fs::path aside = vaultDir / fs::u8path(id + ".broken-" + std::to_string((long long)unixNow()));
            if (!fsx::moveDir(final, aside)) {
                fsx::removeAll(partial);
                return false;
            }
        }
        if (!fsx::moveDir(partial, final)) {
            fsx::removeAll(partial);
            return false;
        }
        return vaultCompleteOnDisk(id);
    }

    void setEntryPos(SaveEntry& e, const LivePos& p) {
        e.hasPos = true;
        e.pos = p.pos;
        e.heading = p.heading;
        e.inVehicle = p.inVehicle;
        e.clockStr = sanitizeField(p.clock);
        nearestLocation(p.pos.x, p.pos.y, e.region, e.district, e.place, e.distStr);
    }

    static ShotKind shotKindFor(const std::string& kind) {
        if (kind == "quicksave") return ShotKind::QuickSave;
        if (kind == "autosave") return ShotKind::Autosave;
        if (kind == "snapshot") return ShotKind::Snapshot;
        return ShotKind::ManualSave;
    }

    // A freshly vaulted version -> index entry, shot, mount map, pruning, restack. Returns the toast.
    std::string onVaulted(const VaultResult& vr, const std::string& prefix, bool boot, const LivePos* pos,
                          const CaptureCallback* capture, bool allowRemount) {
        publishDirty = true;
        if (vr.inTrash) return "";
        if (vr.existing) {
            if (prefix != "SARC0015" && isValidSlotName(prefix) && mounted[prefix] != vr.id) {
                mounted[prefix] = vr.id;
                metaDirty = pageFilesDirty = true;
            }
            return "";
        }
        SaveEntry e;
        e.id = vr.id;
        e.timestamp = fmtTime(vr.ts, "%Y-%m-%d %H:%M");
        e.slot = vr.slot;
        e.ver = vr.id.substr(vr.id.rfind('_') + 1);
        e.mission = sanitizeField(vr.hdr.mission);
        e.pct = vr.hdr.pct;
        std::string kind = vr.slot == "SARC0015" ? "autosave" : "manual";
        bool isQs = false;
        if (prefix == "SARC0015" && quickSaveTagMs && nowMs() - quickSaveTagMs < uint64_t(kQuickSaveTagWindowMs)) {
            isQs = true;
            quickSaveTagMs = 0;
            kind = "quicksave";
        }
        e.kind = kind;
        if (!boot && pos && pos->valid) setEntryPos(e, *pos);
        kinds[e.id] = kind;
        if (!boot && capture && *capture) {
            try {
                e.shotRel = sanitizeField((*capture)(e.id, shotKindFor(kind), pos ? *pos : LivePos{}));
            } catch (...) {
                logf("capture callback threw for %s", e.id.c_str());
            }
        }
        refreshDerived(e);
        entries.push_back(e);
        sortEntries();
        if (prefix != "SARC0015" && isValidSlotName(prefix)) mounted[prefix] = e.id;
        metaDirty = indexDirty = pageFilesDirty = true;
        logf("CAPTURED %s (kind=%s, shot=%s%s)", e.id.c_str(), kind.c_str(), e.shotRel.c_str(), boot ? ", boot" : "");

        if (kind == "autosave" && allowRemount) pruneAutosaves();  // never while a remount is iterating
        // Lazy mount: the slots on disk are NOT restacked here (that rewrote all 14 slots on every
        // autosave). The page is remounted at the next mount point (leaving the world / ensurePageMounted).
        pageStale = true;
        if (allowRemount) refreshTotals();
        if (boot) return "";
        std::string where = e.place.empty() ? "" : " @ " + e.place;
        std::string tag = isQs ? "QuickSave" : e.slot + " " + e.ver;
        return "Dear Diary: " + tag + " \xE2\x80\x94 " + (e.mission.empty() ? "Saved" : e.mission) + where;
    }

    // =================================================================================================
    // Pruning (P1-3 safe mode, P2-12 labels, P2-13 trash)
    // =================================================================================================
    std::set<std::string> protectedIds() const {
        std::set<std::string> out;
        for (const CpItem& c : cps)
            if (!c.r.baseSaveId.empty()) out.insert(c.r.baseSaveId);
        if (armed.active && !armed.baseSaveId.empty()) out.insert(armed.baseSaveId);
        for (const auto& kv : labels)
            if (!trim(kv.second).empty()) out.insert(kv.first);
        for (const auto& kv : starred)
            if (kv.second) out.insert(kv.first);
        return out;
    }

    bool moveToTrash(const SaveEntry& e) {
        if (!isSafeId(e.id)) return false;
        fs::path dst = trashDir / fs::u8path(e.id + "__" + std::to_string((long long)unixNow()));
        if (!fsx::createDirs(trashDir)) return false;
        fs::path vsrc = vaultDir / fs::u8path(e.id);
        if (fsx::pathExists(vsrc)) {
            if (!fsx::createDirs(dst)) return false;
            if (!fsx::moveDir(vsrc, dst / "vault")) {
                fsx::removeAll(dst);
                return false;
            }
        } else if (!fsx::createDirs(dst)) {
            return false;
        }
        for (const std::string& fn : {e.id + ".jpg", e.id + "_hd.jpg"}) {
            fs::path s = shotsDir / fs::u8path(fn);
            if (fsx::pathExists(s)) fsx::moveReplace(s, dst / fs::u8path(fn));
        }
        fsx::atomicWrite(dst / "entry.txt", indexLine(e) + "\n");
        if (fsx::isDir(dst / "vault")) trashed[e.id] = dst / "vault";
        fs::path b = backupsDir / fs::u8path(e.id);
        if (fsx::isDir(b)) fsx::removeAll(b);  // legacy duplicate of what is now in the trash
        return true;
    }

    void pruneAutosaves() {
        if (pruningDisabled) {
            logf("pruning skipped: safe mode (metadata was corrupt/suspicious this session)");
            return;
        }
        int keepN = autosaveKeep;
        if (keepN != 1 && keepN != 2 && keepN != 5 && keepN != 10) keepN = 5;
        const std::set<std::string> prot = protectedIds();
        int autoSeen = 0;
        std::vector<SaveEntry> kept;
        int pruned = 0;
        for (const SaveEntry& e : entries) {
            if (inferKind(e) == "autosave" && !isStarred(e.id)) {
                ++autoSeen;
                if (autoSeen > keepN && !prot.count(e.id)) {
                    if (moveToTrash(e)) {
                        vaultOk.erase(e.id);
                        kinds.erase(e.id);
                        notes.erase(e.id);
                        ++pruned;
                        continue;
                    }
                    logf("prune: could not move %s to trash, keeping it", e.id.c_str());
                }
            }
            kept.push_back(e);
        }
        if (pruned) {
            entries.swap(kept);
            metaDirty = indexDirty = pageFilesDirty = publishDirty = true;
            logf("Rolling autosave keep=%d: %d old autosave(s) moved to trash/ (kept %dh)", keepN, pruned,
                 kTrashRetentionHours);
        }
    }

    void purgeTrash() {
        const int64_t now = unixNow();
        for (const fs::path& d : fsx::listDir(trashDir)) {
            std::string n = fsx::nameOf(d);
            size_t p = n.rfind("__");
            long long ts = 0;
            if (p == std::string::npos || !parseInt(n.substr(p + 2), ts)) continue;
            if (now - ts > int64_t(kTrashRetentionHours) * 3600) {
                fsx::removeAll(d);
                logf("trash: purged %s", n.c_str());
                continue;
            }
            const std::string id = n.substr(0, p);
            if (isSafeId(id) && fsx::pathExists(d / "vault" / "0")) trashed[id] = d / "vault";
        }
    }

    void pruneCheckpoints() {
        int autoSeen = 0;
        std::vector<CpItem> kept;
        std::vector<std::string> dropped;
        for (CpItem& c : cps) {
            if (!c.r.starred && !c.r.manualQs && ++autoSeen > kCheckpointKeepAuto) {
                dropped.push_back(c.r.id);
                continue;
            }
            kept.push_back(std::move(c));
        }
        cps.swap(kept);
        for (const std::string& id : dropped) deleteShotsIfUnused(id, "");
        if (!dropped.empty()) metaDirty = pageFilesDirty = publishDirty = true;
    }

    // Removes shots/<id>.jpg(+_hd) and `ownShot` unless still referenced by a save or checkpoint.
    void deleteShotsIfUnused(const std::string& id, const std::string& ownShot) {
        std::set<std::string> inUse;
        auto addUse = [&](const std::string& s) {
            if (s.empty()) return;
            inUse.insert(s);
            if (endsWith(s, ".jpg")) inUse.insert(s.substr(0, s.size() - 4) + "_hd.jpg");
        };
        for (const SaveEntry& e : entries) addUse(e.shotRel);
        for (const CpItem& c : cps) addUse(c.r.shotRel);
        std::set<std::string> cand;
        if (isSafeId(id)) {
            cand.insert("shots/" + id + ".jpg");
            cand.insert("shots/" + id + "_hd.jpg");
        }
        if (!ownShot.empty()) {
            cand.insert(ownShot);
            if (endsWith(ownShot, ".jpg")) cand.insert(ownShot.substr(0, ownShot.size() - 4) + "_hd.jpg");
        }
        for (const std::string& rel : cand) {
            if (inUse.count(rel) || !startsWith(rel, "shots/")) continue;
            std::string name = rel.substr(6);
            if (name.find('/') != std::string::npos || name.find('\\') != std::string::npos || name.find("..") != std::string::npos)
                continue;
            fsx::removeFile(shotsDir / fs::u8path(name));
        }
    }

    // =================================================================================================
    // Pagination + vanilla mount (P0-1)
    // =================================================================================================
    std::string liveSarc15Id() const {
        for (const SaveEntry& e : entries)
            if (e.slot == "SARC0015" && isVaultOk(e.id)) return e.id;
        return "";
    }

    std::vector<const SaveEntry*> loadable() const {
        std::vector<const SaveEntry*> out;
        const std::string q = trim(filterQuery);
        const std::string liveId = (!onlyStarred && q.empty()) ? liveSarc15Id() : "";
        std::unordered_map<std::string, std::string> cpText;
        if (!q.empty()) cpText = checkpointTextByBase();
        for (const SaveEntry& e : entries) {
            const std::string kind = inferKind(e);
            if (kind == "snapshot" || e.id == liveId) continue;
            const bool st = isStarred(e.id);
            if (kind == "autosave" && !includeAutosaves && !st) continue;
            if (!isVaultOk(e.id)) continue;
            if (onlyStarred && !st) continue;
            if (!q.empty()) {
                auto it = cpText.find(e.id);
                if (!matchesQuery(entryCorpus(e, it == cpText.end() ? "" : it->second), e.pct, q)) continue;
            }
            out.push_back(&e);
        }
        return out;
    }

    static int pagesFor(size_t n) { return std::max(1, int((n + kPageSize - 1) / kPageSize)); }

    // Vault a container version right now (command path). Requires the version to be settled: same
    // sizes as a pending stable observation, or unchanged over 250 ms and untouched for >= 1.5 s.
    bool vaultNowIfSettled(const std::string& cname, int vnum, const fs::path& vdir) {
        VerSizes a;
        if (!statVersion(vdir, a)) return false;
        bool settled = false;
        auto pit = pending.find(cname);
        if (pit != pending.end() && pit->second.vnum == vnum && pit->second.stableHits >= 1 && pit->second.sizes == a)
            settled = true;
        if (!settled) {
            sleepMs(250);
            VerSizes b;
            if (!statVersion(vdir, b) || !(a == b)) return false;
            int64_t newest = 0;
            for (const char* fn : {"0", "1", "manifest"}) newest = std::max(newest, fsx::unixMtime(vdir / fn));
            if (newest > unixNow() - 2) return false;  // written in the last ~1.5-2 s: still being saved
            settled = true;
        }
        VaultResult vr = vaultVersion(cname, vnum, vdir);
        if (!vr.ok) return false;
        state[cname] = vnum;
        pending.erase(cname);
        stateDirty = true;
        const LivePos* lp = (lastLivePos.valid && nowMs() - lastLivePosMs < 10000) ? &lastLivePos : nullptr;
        onVaulted(vr, cname.substr(0, cname.find('~')), false, lp, nullptr, false);
        logf("P0-1 guard: %s/v%d vaulted before remount (%s)", cname.c_str(), vnum, vr.id.c_str());
        return true;
    }

    // Removes a SARC0000..SARC0014 container ONLY if its newest version is verifiably in the vault.
    bool safeRemoveContainer(const fs::path& dir, const std::string& cname, const std::string& prefix) {
        int maxV = -1;
        fs::path vdir;
        scanVersions(dir, maxV, vdir);
        if (maxV >= 0) {
            if (maxV > stateOf(cname)) {
                if (!vaultNowIfSettled(cname, maxV, vdir)) {
                    logf("P0-1 guard: %s holds unvaulted v%d (not settled / copy failed) - slot left untouched", cname.c_str(), maxV);
                    return false;
                }
            } else {
                bool safe = false;
                auto mit = mounted.find(prefix);
                fs::path vd;
                if (mit != mounted.end() && isVaultOk(mit->second)) vd = vaultDir / fs::u8path(mit->second);
                else if (mit != mounted.end() && trashed.count(mit->second)) vd = trashed[mit->second];
                if (!vd.empty()) {
                    uint64_t a0 = 0, a1 = 0, b0 = 0, b1 = 0;
                    safe = fsx::fileSize(vd / "0", a0) && fsx::fileSize(vd / "1", a1) && fsx::fileSize(vdir / "0", b0) &&
                           fsx::fileSize(vdir / "1", b1) && a0 == b0 && a1 == b1;
                }
                if (!safe) {
                    VaultResult vr = vaultVersion(cname, maxV, vdir);  // dedupes against the vault
                    if (!vr.ok) {
                        logf("P0-1 guard: %s/v%d not provably in vault - slot left untouched", cname.c_str(), maxV);
                        return false;
                    }
                    if (!vr.existing) onVaulted(vr, prefix, true, nullptr, nullptr, false);
                    else if (vr.inTrash) logf("%s held a copy of pruned %s (in trash/) - removed", cname.c_str(), vr.id.c_str());
                }
            }
        }
        fs::path trash = savesRoot / fs::u8path(".dd_trash_" + prefix + "_" + std::to_string((unsigned long long)nowMs()));
        if (!fsx::moveDir(dir, trash)) {
            logf("warn: cannot remove slot %s", cname.c_str());
            return false;
        }
        fsx::removeAll(trash);
        return true;
    }

    bool mountOne(const std::string& slot, const std::string& id) {
        const std::string cname = containerDirName(slot);
        const fs::path cdir = savesRoot / fs::u8path(cname);
        const fs::path vsrc = vaultDir / fs::u8path(id);
        if (!fsx::createDirs(cdir)) return false;
        int existingMax = -1;
        fs::path dummy;
        scanVersions(cdir, existingMax, dummy);
        int vnum = std::max({1, stateOf(cname) + 1, existingMax + 1});
        fs::path staging = cdir / fs::u8path("v" + std::to_string(vnum) + ".new");
        fs::path final = cdir / fs::u8path("v" + std::to_string(vnum));
        fsx::removeAll(staging);
        if (!fsx::createDirs(staging)) return false;
        bool ok = fsx::copyFileVerified(vsrc / "0", staging / "0") && fsx::copyFileVerified(vsrc / "1", staging / "1") &&
                  fsx::writeFileDurable(staging / "manifest", buildLarpManifest(slot));
        if (ok) fsx::flushDir(staging);
        if (!ok || !fsx::moveDir(staging, final)) {
            fsx::removeAll(staging);
            logf("mount: %s -> %s FAILED", id.c_str(), slot.c_str());
            return false;
        }
        state[cname] = vnum;
        stateDirty = true;
        return true;
    }

    // A mounted container whose newest version is provably the vault copy of `id` (already handled by the
    // poller, same blob sizes as the vault) can be MOVED to another slot instead of removed + re-copied.
    bool movableMountedCopy(const fs::path& cdir, const std::string& cname, const std::string& id, fs::path& vdirOut) {
        int maxV = -1;
        scanVersions(cdir, maxV, vdirOut);
        if (maxV < 0 || maxV > stateOf(cname)) return false;
        if (!isVaultOk(id)) return false;
        const fs::path vd = vaultDir / fs::u8path(id);
        uint64_t a0 = 0, a1 = 0, b0 = 0, b1 = 0;
        return fsx::fileSize(vd / "0", a0) && fsx::fileSize(vd / "1", a1) && fsx::fileSize(vdirOut / "0", b0) &&
               fsx::fileSize(vdirOut / "1", b1) && a0 == b0 && a1 == b1;
    }

    // Puts an already verified version dir (moved out of another slot) into `slot`: same staging + rename
    // protocol as mountOne, only the manifest (which names the slot) is rewritten; blobs are not touched.
    bool mountMoved(const std::string& slot, const fs::path& movedVdir) {
        const std::string cname = containerDirName(slot);
        const fs::path cdir = savesRoot / fs::u8path(cname);
        if (!fsx::createDirs(cdir)) return false;
        int existingMax = -1;
        fs::path dummy;
        scanVersions(cdir, existingMax, dummy);
        int vnum = std::max({1, stateOf(cname) + 1, existingMax + 1});
        fs::path staging = cdir / fs::u8path("v" + std::to_string(vnum) + ".new");
        fs::path final = cdir / fs::u8path("v" + std::to_string(vnum));
        fsx::removeAll(staging);
        if (!fsx::moveDir(movedVdir, staging)) return false;
        bool ok = fsx::writeFileDurable(staging / "manifest", buildLarpManifest(slot));
        if (ok) fsx::flushDir(staging);
        if (!ok || !fsx::moveDir(staging, final)) {
            fsx::removeAll(staging);  // the vault copy is the source of truth: the caller falls back to a copy
            return false;
        }
        state[cname] = vnum;
        stateDirty = true;
        return true;
    }

    void mountPage(bool force) {
        pageStale = false;  // anything vaulted while this mount runs marks it stale again
        std::vector<const SaveEntry*> ld = loadable();
        totalMatching = int(ld.size());
        totalPages = pagesFor(ld.size());
        page = std::max(1, std::min(page, totalPages));
        std::map<std::string, std::string> desired;
        size_t start = size_t(page - 1) * kPageSize;
        for (size_t i = 0; i < size_t(kPageSize) && start + i < ld.size(); ++i) {
            char sc[16];
            std::snprintf(sc, sizeof sc, "SARC%04d", int(i));
            desired[sc] = ld[start + i]->id;
        }
        pageFilesDirty = publishDirty = true;
        if (!savesRootFound) return;  // safe mode: nothing on disk is touched
        bool need = force || desired != mounted;
        if (!need) {
            for (const auto& kv : desired)
                if (!fsx::isDir(savesRoot / fs::u8path(containerDirName(kv.first)))) need = true;
            if (fsx::isDir(savesRoot / fs::u8path(containerDirName("SARC0014")))) need = true;
        }
        if (!need) return;
        fsx::createDirs(savesRoot);
        std::set<std::string> blocked;
        int changed = 0, moved = 0;

        // 0. shift instead of copy: a container already holding (a verified copy of) an entry that the new
        //    page wants in ANOTHER slot is renamed aside (outside any SARC name, invisible to the game) and
        //    later renamed into its new slot. A page that slides by one save costs renames, not 14 copies.
        std::map<std::string, std::string> wantedSlotOf;  // id -> slot
        for (const auto& kv : desired) wantedSlotOf[kv.second] = kv.first;
        std::map<std::string, fs::path> movedVdir;  // id -> version dir parked under .dd_move_*
        std::vector<fs::path> parked;
        {
            for (const fs::path& child : fsx::listDir(savesRoot)) {
                if (!fsx::isDir(child)) continue;
                const std::string name = fsx::nameOf(child);
                const std::string prefix = name.substr(0, name.find('~'));
                if (!isValidSlotName(prefix) || std::atoi(prefix.c_str() + 4) > 14) continue;
                auto cur = mounted.find(prefix);
                if (cur == mounted.end() || movedVdir.count(cur->second)) continue;
                auto w = wantedSlotOf.find(cur->second);
                if (w == wantedSlotOf.end() || w->second == prefix) continue;
                fs::path vdir;
                if (!movableMountedCopy(child, name, cur->second, vdir)) continue;
                fs::path park = savesRoot / fs::u8path(".dd_move_" + prefix + "_" + std::to_string((unsigned long long)nowMs()));
                if (!fsx::moveDir(child, park)) continue;
                parked.push_back(park);
                movedVdir[cur->second] = park / vdir.filename();
                mounted.erase(cur);  // the slot is empty now
            }
        }

        // 1. remove SARC0000..SARC0014 containers no longer wanted (never SARC0015/Player/Settings)
        for (const fs::path& child : fsx::listDir(savesRoot)) {
            if (!fsx::isDir(child)) continue;
            const std::string name = fsx::nameOf(child);
            const std::string prefix = name.substr(0, name.find('~'));
            if (!isValidSlotName(prefix) || std::atoi(prefix.c_str() + 4) > 14) continue;
            auto want = desired.find(prefix);
            auto cur = mounted.find(prefix);
            bool same = want != desired.end() && cur != mounted.end() && cur->second == want->second;
            if (force || !same) {
                if (!safeRemoveContainer(child, name, prefix)) blocked.insert(prefix);
            }
        }
        // 2. mount new/changed slots: untouched (0, 1) blobs + vanilla manifest
        std::map<std::string, std::string> newMounted;
        for (const auto& kv : desired) {
            const std::string& slot = kv.first;
            const std::string& id = kv.second;
            if (blocked.count(slot)) continue;
            const fs::path cdir = savesRoot / fs::u8path(containerDirName(slot));
            auto cur = mounted.find(slot);
            if (fsx::isDir(cdir)) {
                if (cur != mounted.end() && cur->second == id) newMounted[slot] = id;
                continue;
            }
            if (!isVaultOk(id)) continue;
            auto mv = movedVdir.find(id);
            if (mv != movedVdir.end() && mountMoved(slot, mv->second)) {
                newMounted[slot] = id;
                ++changed;
                ++moved;
            } else if (mountOne(slot, id)) {
                newMounted[slot] = id;
                ++changed;
            }
        }
        for (const fs::path& p : parked) fsx::removeAll(p);  // older versions / unused parked copies
        // 3. reset state of empty slots (incl. SARC0014) so the next save there (v1) is captured
        for (int i = 0; i <= 14; ++i) {
            char sc[16];
            std::snprintf(sc, sizeof sc, "SARC%04d", i);
            if (newMounted.count(sc) || blocked.count(sc)) continue;
            const std::string cname = containerDirName(sc);
            if (!fsx::isDir(savesRoot / fs::u8path(cname)) && stateOf(cname) != 0) {
                state[cname] = 0;
                stateDirty = true;
            }
        }
        if (!blocked.empty()) needRemount = true;  // retried once the blocked save is in the vault
        mounted = newMounted;
        metaDirty = true;
        logf("Mounted page %d/%d (%d saves, %d updated of which %d moved, %d blocked, filter='%s', star=%d)", page,
             totalPages, int(newMounted.size()), changed, moved, int(blocked.size()), filterQuery.c_str(), int(onlyStarred));
    }

    std::string slotForBaseSave(const std::string& baseId) const {
        if (baseId.empty()) return "VAULT";
        if (baseId == liveSarc15Id()) return "SARC0015";
        for (const auto& kv : mounted)
            if (kv.second == baseId) return kv.first;
        return "VAULT";
    }

    static std::string slotHuman(const std::string& code) {
        if (code == "SARC0015") return "AUTOSAVE";
        if (startsWith(code, "SARC00") && code.size() == 8) return "SLOT " + code.substr(6);
        return code.empty() ? "VAULT" : code;
    }

    static std::string checkpointLabel(const CheckpointRec& c) {
        std::string s = (c.missionName.empty() ? std::string("Missione") : c.missionName) + " CP #" + std::to_string(c.ord);
        if (c.cpTotal) s += "/" + std::to_string(c.cpTotal);
        if (!c.cpName.empty()) s += " \xC2\xB7 " + c.cpName;
        return s;
    }

    void rememberFilter() {
        if (hasSavedFilter) return;
        savedFilter = json::Value::makeObject();
        savedFilter.set("filter_query", json::Value::makeString(filterQuery));
        savedFilter.set("only_starred", json::Value::makeBool(onlyStarred));
        savedFilter.set("include_autosaves_in_pages", json::Value::makeBool(includeAutosaves));
        savedFilter.set("page", json::Value::makeNumber(page));
        hasSavedFilter = true;
        metaDirty = true;
    }
    bool restoreFilter() {
        if (!hasSavedFilter) return false;
        hasSavedFilter = false;
        metaDirty = true;
        const json::Value& s = savedFilter;
        std::string fq = s.get("filter_query") ? s.get("filter_query")->asString("") : "";
        bool os = s.get("only_starred") ? s.get("only_starred")->asBool(false) : false;
        bool ia = s.get("include_autosaves_in_pages") ? s.get("include_autosaves_in_pages")->asBool(true) : true;
        int pg = s.get("page") ? int(s.get("page")->asNumber(1)) : 1;
        bool changed = fq != filterQuery || os != onlyStarred || ia != includeAutosaves || pg != page;
        filterQuery = fq, onlyStarred = os, includeAutosaves = ia, page = std::max(1, pg);
        return changed;
    }

    std::string mountBaseForCheckpoint(const CheckpointRec& c) {
        const std::string base = trim(c.baseSaveId);
        if (base.empty()) return "SARC0015";
        std::string cur = slotForBaseSave(base);
        if (startsWith(cur, "SARC")) {
            if (cur != "SARC0015" || (savesRootFound && fsx::isDir(savesRoot / fs::u8path(containerDirName("SARC0015")))))
                return cur;
        }
        if (!isVaultOk(base)) return "VAULT";
        auto ld = loadable();
        bool found = std::any_of(ld.begin(), ld.end(), [&](const SaveEntry* e) { return e->id == base; });
        if (!found) {
            rememberFilter();
            filterQuery.clear();
            onlyStarred = false;
            includeAutosaves = true;
            ld = loadable();
        }
        for (size_t i = 0; i < ld.size(); ++i) {
            if (ld[i]->id != base) continue;
            int want = int(i / kPageSize) + 1;
            if (want != page) rememberFilter();
            page = want;
            mountPage(true);
            return slotForBaseSave(base);
        }
        return slotForBaseSave(base);
    }

    // P1-2: a slot code resolves ONLY to what is mounted there now (SARC0015 = live autosave).
    std::string resolveEntryTarget(const std::string& target, std::string& toast) {
        std::string t = trim(target);
        std::string up = upperAscii(t);
        if (isValidSlotName(up)) {
            std::string id = up == "SARC0015" ? liveSarc15Id() : "";
            if (up != "SARC0015") {
                auto it = mounted.find(up);
                if (it != mounted.end()) id = it->second;
            }
            if (id.empty() || !findEntry(id)) {
                toast = "Dear Diary: slot vuoto (" + slotHuman(up) + ")";
                return "";
            }
            return id;
        }
        if (t.empty() || !findEntry(t)) {
            toast = "Dear Diary: salvataggio non trovato";
            return "";
        }
        return t;
    }

    CpItem* findCheckpoint(const std::string& key0) {
        std::string key = trim(key0);
        if (key.empty()) return nullptr;
        if (upperAscii(key) == "LATEST") {
            for (CpItem& c : cps)
                if (!isUnplayableRec(c.r)) return &c;
            return nullptr;
        }
        if (upperAscii(key) == "ARMED") key = armed.active ? armed.id : "";
        for (CpItem& c : cps)
            if (c.r.id == key) return &c;
        return nullptr;
    }

    void armFrom(const CheckpointRec& c, const std::string& slot, const std::string& launchOverride) {
        armed = ArmedRec{};
        armed.active = true;
        armed.id = c.id;
        armed.missionScript = c.missionScript;
        armed.checkpointHash = c.checkpointHash;
        armed.ord = c.ord;
        armed.baseSaveId = c.baseSaveId;
        armed.mountedSlot = slot;
        armed.hasTrigger = c.hasTrigger;
        armed.triggerPos = c.triggerPos;
        armed.triggerHeading = c.triggerHeading;
        armed.missionName = c.missionName;
        armed.scene = c.scene;
        armed.autoWarp = true;
        std::string mode = lowerUtf8(trim(!launchOverride.empty() ? launchOverride : c.launchMode));
        armed.replayId = c.replayId;
        if (auto it = catalog.missions.find(hex8(c.missionScript));
            it != catalog.missions.end() && it->second.replayId != 0) {
            armed.replayId = it->second.replayId;  // prefer current catalog replay_id over stale recorded value
        }
        if (mode == "story") {
            armed.storyResume = true;
            mode = (armed.replayId != 0) ? "replay" : "direct";
        }
        if (mode.empty() && armed.replayId != 0) mode = "replay";
        if (mode != "direct" && mode != "replay") mode = "warp";
        if (mode == "replay" && armed.replayId == 0) {
            logf("arm %s: launch_mode=replay without replay_id -> warp", c.id.c_str());
            mode = "warp";
        }
        armed.launchMode = mode;
        armed.missionDefaultChar = missionDefaultChar(c.missionScript);
        writeArmedFile();
    }

    void disarm() {
        armed = ArmedRec{};
        writeArmedFile();
    }

    // An armed checkpoint (left by an older build or catalog) on an unplayable stage: disarm it, so the launcher
    // does not retry it (557D0EB1 outrocs: under the map, "Riavvia checkpoint" loading loop).
    bool dropUnplayableArmed(const char* when) {
        if (!armed.active) return false;
        const CatCp* un = unplayableCp(armed.missionScript, armed.checkpointHash);
        if (!un) return false;
        logf("DISARMED %s (%s): unplayable stage '%s' (%s)", armed.id.c_str(), when, un->name.c_str(),
             un->unplayable.c_str());
        disarm();
        publishDirty = true;
        return true;
    }

    // =================================================================================================
    // "Replay Missioni": catalogue view + arming of any catalog mission / checkpoint
    // =================================================================================================
    uint8_t missionDefaultChar(uint32_t script, bool* variable = nullptr) const {
        if (variable) *variable = false;
        if (auto it = catalog.missions.find(hex8(script)); it != catalog.missions.end()) {
            const std::string& c = it->second.character;  // catalog wins over the built-in table
            if (c == "lucia") return kCharLucia;
            if (c == "jason") return kCharJason;
            if (c == "variable") {
                if (variable) *variable = true;
                return kCharAny;
            }
        }
        return knownMissionChar(script, variable);
    }

    static int categoryRank(const std::string& c) {
        static const char* const kOrder[] = {"story", "side", "task", "activity", "unknown", "random"};
        for (int i = 0; i < int(sizeof(kOrder) / sizeof(kOrder[0])); ++i)
            if (c == kOrder[i]) return i;
        return 4;  // anything new sorts with "unknown"
    }

    bool shotExists(const std::string& rel) const {
        return !rel.empty() && isSafeShotRel(rel) && fsx::pathExists(diaryDir / fs::u8path(rel));
    }
    static bool isSafeShotRel(const std::string& rel) {
        return startsWith(rel, "shots/") && rel.find("..") == std::string::npos && rel.find('\\') == std::string::npos;
    }

    std::vector<CatalogMissionItem> buildCatalogView() const {
        // Recorded checkpoints, newest first (cps is kept newest first): (mission, cp) -> newest record
        std::unordered_map<uint64_t, const CheckpointRec*> recCp;
        std::unordered_map<uint32_t, const CheckpointRec*> recMissionShot;
        std::unordered_map<uint32_t, int> recCount;
        for (const CpItem& c : cps) {
            if (isUnplayableRec(c.r)) continue;  // never shown (older records of an outro/postmission...)
            const uint64_t key = (uint64_t(c.r.missionScript) << 32) | c.r.checkpointHash;
            if (!recCp.count(key)) {
                recCp[key] = &c.r;
                ++recCount[c.r.missionScript];
            }
            if (!c.r.shotRel.empty() && !recMissionShot.count(c.r.missionScript) && shotExists(c.r.shotRel))
                recMissionShot[c.r.missionScript] = &c.r;
        }
        // Saves (newest first) whose header mission title is this mission: fallback screenshot & Vault completion
        std::unordered_map<std::string, std::string> saveShotByTitle;
        std::unordered_set<std::string> vaultHeaderTitles;
        std::unordered_set<uint32_t> vaultCompletedHashes;
        for (const SaveEntry& e : entries) {
            if (e.kind != "snapshot") {
                const std::string mt = lowerUtf8(trim(cleanMissionTitle(e.mission)));
                if (!mt.empty() && mt != "missione") vaultHeaderTitles.insert(mt);
                if (auto cit = tree.completedBySave.find(e.id); cit != tree.completedBySave.end())
                    vaultCompletedHashes.insert(cit->second.begin(), cit->second.end());
            }
            if (e.shotRel.empty()) continue;
            const std::string t = lowerUtf8(cleanMissionTitle(e.mission));
            if (t.empty() || saveShotByTitle.count(t)) continue;
            if (shotExists(e.shotRel)) saveShotByTitle[t] = e.shotRel;
        }
        // Only match Vault ASAV header titles when unambiguous across the catalog (avoids unlocking later parts
        // of multi-part missions that share one title, e.g. Dubious Provenance / The End of the Road).
        std::unordered_map<std::string, int> catalogTitleCount;
        for (const auto& kv : catalog.missions) {
            const std::string tIt = lowerUtf8(usableTitle(kv.second.titleIt));
            const std::string tEn = lowerUtf8(usableTitle(kv.second.titleEn));
            if (!tIt.empty()) ++catalogTitleCount[tIt];
            if (!tEn.empty() && tEn != tIt) ++catalogTitleCount[tEn];
        }

        std::vector<CatalogMissionItem> out;
        out.reserve(catalog.missions.size());
        for (const auto& kv : catalog.missions) {
            const CatMission& m = kv.second;
            CatalogMissionItem it;
            it.scriptHash = parseHex32(m.hash);
            it.replayId = m.replayId;
            it.replayable = m.replayable;
            it.completionIds = m.completionIds;
            it.scriptName = m.scriptName;
            it.titleIt = usableTitle(m.titleIt);
            it.titleEn = usableTitle(m.titleEn);
            for (uint32_t cidHash : m.completionIds) {
                if (vaultCompletedHashes.count(cidHash)) {
                    it.vaultCompleted = true;
                    break;
                }
            }
            if (!it.vaultCompleted) {
                const std::string tIt = lowerUtf8(it.titleIt), tEn = lowerUtf8(it.titleEn);
                if ((!tIt.empty() && catalogTitleCount[tIt] == 1 && vaultHeaderTitles.count(tIt)) ||
                    (!tEn.empty() && catalogTitleCount[tEn] == 1 && vaultHeaderTitles.count(tEn)))
                    it.vaultCompleted = true;
            }
            it.category = m.category.empty() ? "unknown" : m.category;
            const char* cid = nullptr;
            if (cardPosition(it.scriptHash, it.chapter, it.order, &cid)) it.cardId = cid;
            it.defaultChar = missionDefaultChar(it.scriptHash, &it.charVariable);
            it.hasTrigger = m.hasTrigger;
            if (m.hasTrigger) {
                it.triggerPos = Vec3{float(m.tx), float(m.ty), float(m.tz)};
                it.triggerHeading = float(m.th);
            }
            it.guideGiver = m.guideGiver;
            it.guideLocation = m.guideLocation;
            it.guideUnlock = m.guideUnlock;
            const std::string guideMissionShot = "guide_shots/" + m.hash + ".jpg";
            std::error_code gec;
            const bool hasGuideMissionShot = fs::is_regular_file(diaryDir / guideMissionShot, gec);
            for (const CatCp& cc : m.cps) {
                CatalogCheckpointItem ci;
                ci.ord = cc.ord;
                ci.hash = parseHex32(cc.hash);
                ci.name = cc.name;
                ci.scene = cc.scene;
                ci.noteIt = cc.noteIt;
                ci.guideStep = cc.guideStep;
                auto r = recCp.find((uint64_t(it.scriptHash) << 32) | ci.hash);
                if (ci.hash != 0 && r != recCp.end()) {
                    ci.recorded = true;
                    if (shotExists(r->second->shotRel)) ci.shotRel = r->second->shotRel;
                }
                if (ci.shotRel.empty()) {
                    const std::string guideCpShot = "guide_shots/" + m.hash + "_cp" + std::to_string(ci.ord) + ".jpg";
                    if (fs::is_regular_file(diaryDir / guideCpShot, gec)) ci.shotRel = guideCpShot;
                    else if (hasGuideMissionShot) ci.shotRel = guideMissionShot;
                }
                it.checkpoints.push_back(std::move(ci));
            }
            if (auto rc = recCount.find(it.scriptHash); rc != recCount.end()) it.recordedCheckpoints = rc->second;
            if (auto rs = recMissionShot.find(it.scriptHash); rs != recMissionShot.end()) {
                it.bestShotRel = rs->second->shotRel;
            } else {
                for (const std::string* t : {&it.titleIt, &it.titleEn}) {
                    if (t->empty()) continue;
                    auto ss = saveShotByTitle.find(lowerUtf8(*t));
                    if (ss != saveShotByTitle.end()) {
                        it.bestShotRel = ss->second;
                        break;
                    }
                }
                if (it.bestShotRel.empty() && hasGuideMissionShot) {
                    it.bestShotRel = guideMissionShot;
                }
            }
            out.push_back(std::move(it));
        }
        auto title = [](const CatalogMissionItem& m) {
            return lowerUtf8(!m.titleIt.empty() ? m.titleIt : !m.titleEn.empty() ? m.titleEn : "\x7F" + m.scriptName);
        };
        std::sort(out.begin(), out.end(), [&](const CatalogMissionItem& a, const CatalogMissionItem& b) {
            const bool ca = a.chapter > 0, cb = b.chapter > 0;
            if (ca != cb) return ca;
            if (ca) return a.chapter != b.chapter ? a.chapter < b.chapter : a.order < b.order;
            const int ra = categoryRank(a.category), rb = categoryRank(b.category);
            if (ra != rb) return ra < rb;
            const std::string ta = title(a), tb = title(b);
            if (ta != tb) return ta < tb;
            return a.scriptHash < b.scriptHash;
        });
        for (size_t i = 0; i < out.size(); ++i)
            if (out[i].chapter == 0) out[i].order = int(i) + 1;
        return out;
    }

    std::string lastCatalogArmId;
    int catalogArmSeq = 0;

    // Arms a catalog mission / checkpoint without a base save: the launcher starts it through the hub's
    // Replay receiver (replay_id) or directly in the current session. Returns the toast.
    std::string armCatalog(uint32_t script, uint32_t cpHash, int ord, bool storyResume, uint8_t charChoice,
                           uint8_t loadout) {
        auto mit = catalog.missions.find(hex8(script));
        if (script == 0 || mit == catalog.missions.end()) {
            logf("ARM_CATALOG %08X/%08X refused: mission not in the catalog", script, cpHash);
            return "Dear Diary: missione non presente nel catalogo";
        }
        const CatMission& m = mit->second;
        if (!m.replayable) {
            logf("ARM_CATALOG %08X/%08X refused: the game has no working Replay id for this mission", script, cpHash);
            return "Dear Diary: il gioco non permette di rigiocare questa missione";
        }
        const CatCp* cp = nullptr;
        const CheckpointRec* rec = nullptr;
        if (cpHash != 0) {
            for (const CatCp& c : m.hiddenCps)
                if (parseHex32(c.hash) == cpHash) {
                    logf("ARM_CATALOG %08X/%08X refused: unplayable checkpoint '%s' (%s)", script, cpHash,
                         c.name.c_str(), c.unplayable.c_str());
                    return "Dear Diary: checkpoint non giocabile (" + (c.name.empty() ? c.unplayable : c.name) + ")";
                }
            for (const CatCp& c : m.cps)
                if (parseHex32(c.hash) == cpHash) cp = &c;
            if (!cp) {  // a checkpoint Dear Diary recorded for this mission but missing from the catalog
                for (const CpItem& c : cps)
                    if (c.r.missionScript == script && c.r.checkpointHash == cpHash) {
                        rec = &c.r;
                        break;
                    }
            }
        } else {
            for (const CatCp& c : m.cps)
                if (c.ord == ord && parseHex32(c.hash) != 0) cp = &c;
            if (!cp)
                for (const CatCp& c : m.cps)
                    if (parseHex32(c.hash) != 0) {
                        cp = &c;
                        break;
                    }
        }
        if (!cp && !rec) {
            logf("ARM_CATALOG %08X/%08X refused: checkpoint unknown for this mission", script, cpHash);
            return m.cps.empty() ? "Dear Diary: la missione non ha checkpoint nel catalogo"
                                 : "Dear Diary: checkpoint non valido per questa missione";
        }
        const std::string title = !usableTitle(m.titleIt).empty() ? usableTitle(m.titleIt)
                                : !usableTitle(m.titleEn).empty() ? usableTitle(m.titleEn)
                                : !m.scriptName.empty()           ? m.scriptName
                                                                  : m.hash;
        if (savesRootFound) {
            std::string backupId, backupErr;
            if (!createSafetyBackupImpl(storyResume ? "story_resume" : "replay", title, backupId, backupErr,
                                        kSafetyBackupMaxKeep)) {
                logf("ARM_CATALOG %08X/%08X refused: safety backup failed (%s)", script, cpHash, backupErr.c_str());
                return "Dear Diary: ripresa annullata \xE2\x80\x94 copia di sicurezza fallita (" + backupErr + ")";
            }
        }
        ArmedRec a;
        a.active = true;
        std::string id = fmtTime(unixNow(), "%Y%m%d_%H%M%S") + "_CAT_" + m.hash + "_" +
                         hex8(cp ? parseHex32(cp->hash) : rec->checkpointHash);
        // a new arming always gets a new id: the launcher makes one attempt per armed id
        if (id == lastCatalogArmId || (armed.active && armed.id == id)) id += "_" + std::to_string(++catalogArmSeq);
        lastCatalogArmId = id;
        a.id = id;
        a.missionScript = script;
        a.checkpointHash = cp ? parseHex32(cp->hash) : rec->checkpointHash;
        a.ord = std::max(1, cp ? cp->ord : rec->ord);
        a.hasTrigger = m.hasTrigger;
        if (m.hasTrigger) {
            a.triggerPos = Vec3{float(m.tx), float(m.ty), float(m.tz)};
            a.triggerHeading = float(m.th);
        } else if (rec && rec->hasTrigger) {
            a.hasTrigger = true;
            a.triggerPos = rec->triggerPos;
            a.triggerHeading = rec->triggerHeading;
        }
        a.missionName = title;
        a.scene = cp ? cp->scene : rec->scene;
        a.autoWarp = true;
        a.replayId = m.replayId;
        a.launchMode = m.replayId != 0 ? "replay" : "direct";
        a.storyResume = storyResume;
        a.charChoice = charChoice <= kCharJason ? charChoice : kCharAny;
        a.missionDefaultChar = missionDefaultChar(script);
        a.loadoutPreset = loadout < kLoadoutCount ? loadout : kLoadoutVanilla;
        armed = a;
        writeArmedFile();
        publishDirty = true;

        const std::string cpName = cp ? cp->name : rec->cpName;
        logf("ARMED (catalog) %s mission=%08X cp=%08X ord=%d mode=%s replay=%08X run=%s char=%s default=%s loadout=%s",
             a.id.c_str(), script, a.checkpointHash, a.ord, a.launchMode.c_str(), a.replayId,
             storyResume ? "story" : "replay", charToken(a.charChoice, true), charToken(a.missionDefaultChar, false),
             loadoutToken(a.loadoutPreset));
        std::string lbl = title + " \xC2\xB7 CP #" + std::to_string(a.ord) +
                          (m.cps.empty() ? "" : "/" + std::to_string(m.cps.size())) +
                          (cpName.empty() ? "" : " " + cpName);
        const char* how = a.launchMode == "direct"
                              ? " \xE2\x80\x94 avvio diretto nella sessione"
                              : (storyResume ? " \xE2\x80\x94 Riprendi Storia..." : " \xE2\x80\x94 Avvio Replay nativo...");
        return "Dear Diary: \xE2\x96\xB6 " + lbl + " armato" + how;
    }

    // =================================================================================================
    // Persistence (formats identical to the daemon)
    // =================================================================================================
    static std::string fmtPos(bool has, float v, int prec) { return has ? fmtFixed(double(v), prec) : "none"; }

    std::string indexLine(const SaveEntry& e) const {
        const std::string fields[] = {e.id, e.timestamp, e.slot, e.ver, e.mission, e.pct, fmtPos(e.hasPos, e.pos.x, 1),
                                      fmtPos(e.hasPos, e.pos.y, 1), fmtPos(e.hasPos, e.pos.z, 1),
                                      fmtPos(e.hasPos, e.heading, 4), e.region, e.district, e.place, e.distStr,
                                      e.inVehicle ? "1" : "0", e.clockStr, e.shotRel, isStarred(e.id) ? "1" : "0",
                                      inferKind(e), cleanLabel(labelOf(e.id)), activeText(e.id)};
        std::string line;
        bool first = true;
        for (const std::string& f : fields) {
            if (!first) line += '|';
            line += sanitizeField(f);
            first = false;
        }
        return line;
    }

    void writeIndex() {
        std::string out =
            "# Dear Diary index: id|timestamp|slot|ver|mission|pct|x|y|z|heading|region|district|place|dist|"
            "in_veh|clock|shot|starred|kind|label|active_missions\n";
        for (SaveEntry& e : entries) {
            refreshDerived(e);
            out += indexLine(e) + "\n";
        }
        fsx::atomicWrite(indexPath, out, true);
    }

    struct IndexRecovery {
        std::map<std::string, bool> starred;
        std::map<std::string, std::string> kinds, labels;
    };

    void loadIndex(IndexRecovery& rec) {
        entries.clear();
        std::string text;
        if (!fsx::readFile(indexPath, text)) return;
        std::set<std::string> seen;
        int skipped = 0;
        for (const std::string& raw : splitLines(text)) {  // '\n' only (P2-18)
            std::string line = trim(raw);
            if (line.empty() || line[0] == '#') continue;
            std::vector<std::string> p = splitChar(line, '|');
            if (p.size() < 17) {
                ++skipped;
                continue;
            }
            SaveEntry e;
            e.id = trim(p[0]);
            if (!isSafeId(e.id) || seen.count(e.id)) {
                ++skipped;
                continue;
            }
            seen.insert(e.id);
            e.timestamp = p[1];
            e.slot = p[2];
            e.ver = p[3];
            e.mission = p[4];
            e.pct = p[5];
            double x = 0, y = 0, z = 0, h = 0;
            if (parseDouble(p[6], x) && parseDouble(p[7], y)) {
                e.hasPos = true;
                parseDouble(p[8], z);
                parseDouble(p[9], h);
                e.pos = Vec3{float(x), float(y), float(z)};
                e.heading = float(h);
            }
            e.region = p[10];
            e.district = p[11];
            e.place = p[12];
            e.distStr = p[13];
            e.inVehicle = trim(p[14]) == "1";
            e.clockStr = p[15];
            e.shotRel = p[16];
            if (p.size() >= 18 && trim(p[17]) == "1") rec.starred[e.id] = true;
            if (p.size() >= 19) e.kind = trim(p[18]), rec.kinds[e.id] = e.kind;
            if (p.size() >= 20 && !trim(p[19]).empty()) rec.labels[e.id] = cleanLabel(p[19]);
            entries.push_back(std::move(e));
        }
        if (skipped) logf("index.txt: %d malformed line(s) skipped", skipped);
        sortEntries();
    }

    void writeStateFile() {
        json::Value v = json::Value::makeObject();
        for (const auto& kv : state) v.set(kv.first, json::Value::makeNumber(kv.second));
        fsx::atomicWrite(statePath, json::dump(v));
    }

    void loadState() {
        state.clear();
        std::string text;
        json::Value v;
        if (!fsx::readFile(statePath, text)) return;
        if (!json::parse(text, v) || !v.isObject()) {
            logf("state.json unreadable: every container will be re-checked against the vault (dedupe)");
            return;
        }
        for (size_t i = 0; i < v.keys.size(); ++i) {
            double n = v.vals[i].asNumber(NAN);
            if (std::isfinite(n)) state[v.keys[i]] = int(n);
        }
    }

    json::Value cpToJson(const CpItem& it) const {
        const CheckpointRec& c = it.r;
        json::Value o = json::Value::makeObject();
        auto S = [&](const char* k, const std::string& v) { o.set(k, json::Value::makeString(v)); };
        S("id", c.id);
        S("timestamp", c.timestamp);
        S("mission_script", hex8(c.missionScript));
        S("checkpoint", hex8(c.checkpointHash));
        o.set("ord", json::Value::makeNumber(c.ord));
        S("scene", c.scene);
        S("cp_name", c.cpName);
        o.set("cp_total", json::Value::makeNumber(c.cpTotal));
        S("mission_en", c.missionEn);
        S("category", c.category);
        S("base_save_id", c.baseSaveId);
        S("mission_name", c.missionName);
        S("pct", c.pct);
        S("x", fmtPos(c.hasPos, c.pos.x, 1));
        S("y", fmtPos(c.hasPos, c.pos.y, 1));
        S("z", fmtPos(c.hasPos, c.pos.z, 1));
        S("heading", c.hasPos ? fmtFixed(c.heading, 4) : "0");
        S("tx", c.hasTrigger ? fmtFixed(c.triggerPos.x, 2) : "none");
        S("ty", c.hasTrigger ? fmtFixed(c.triggerPos.y, 2) : "none");
        S("tz", c.hasTrigger ? fmtFixed(c.triggerPos.z, 2) : "none");
        S("theading", c.hasTrigger ? fmtFixed(c.triggerHeading, 4) : "0");
        S("region", c.region);
        S("district", c.district);
        S("place", c.place);
        S("dist", c.distStr);
        S("in_veh", c.inVehicle ? "1" : "0");
        S("clock", c.clockStr);
        S("shot", c.shotRel);
        o.set("starred", json::Value::makeBool(c.starred));
        o.set("manual_qs", json::Value::makeBool(c.manualQs));
        S("launch_mode", c.launchMode);
        S("replay_id", c.replayId ? hex8(c.replayId) : "");
        for (size_t i = 0; i < it.extra.keys.size(); ++i)
            if (!isKnownCpKey(it.extra.keys[i])) o.set(it.extra.keys[i], it.extra.vals[i]);
        return o;
    }

    static CpItem cpFromJson(const json::Value& o) {
        CpItem it;
        CheckpointRec& c = it.r;
        auto S = [&](const char* k) { return jstr(o.get(k)); };
        c.id = S("id");
        c.timestamp = S("timestamp");
        c.missionScript = parseHex32(S("mission_script"));
        c.checkpointHash = parseHex32(S("checkpoint"));
        double ov = o.get("ord") ? o.get("ord")->asNumber(1) : 1;
        c.ord = std::max(1, int(ov));
        c.scene = S("scene");
        c.cpName = S("cp_name");
        c.cpTotal = o.get("cp_total") ? int(o.get("cp_total")->asNumber(0)) : 0;
        c.missionEn = S("mission_en");
        c.category = S("category");
        c.baseSaveId = S("base_save_id");
        c.missionName = S("mission_name");
        c.pct = S("pct");
        double x = 0, y = 0, z = 0, h = 0;
        if (parseDouble(S("x"), x) && parseDouble(S("y"), y)) {
            c.hasPos = true;
            parseDouble(S("z"), z);
            parseDouble(S("heading"), h);
            c.pos = Vec3{float(x), float(y), float(z)};
            c.heading = float(h);
        }
        if (parseDouble(S("tx"), x) && parseDouble(S("ty"), y)) {
            c.hasTrigger = true;
            z = 0, h = 0;
            parseDouble(S("tz"), z);
            parseDouble(S("theading"), h);
            c.triggerPos = Vec3{float(x), float(y), float(z)};
            c.triggerHeading = float(h);
        }
        c.region = S("region");
        c.district = S("district");
        c.place = S("place");
        c.distStr = S("dist");
        c.inVehicle = S("in_veh") == "1";
        c.clockStr = S("clock");
        c.shotRel = S("shot");
        c.starred = o.get("starred") ? o.get("starred")->asBool(false) : false;
        c.manualQs = o.get("manual_qs") ? o.get("manual_qs")->asBool(false) : false;
        c.launchMode = S("launch_mode");
        c.replayId = parseHex32(S("replay_id"));
        for (size_t i = 0; i < o.keys.size(); ++i)
            if (!isKnownCpKey(o.keys[i])) it.extra.set(o.keys[i], o.vals[i]);
        return it;
    }

    void saveMetaFile() {
        json::Value root = metaRoot.isObject() ? metaRoot : json::Value::makeObject();
        root.set("page", json::Value::makeNumber(page));
        root.set("filter_query", json::Value::makeString(filterQuery));
        root.set("only_starred", json::Value::makeBool(onlyStarred));
        root.set("autosave_keep", json::Value::makeNumber(autosaveKeep));
        root.set("include_autosaves_in_pages", json::Value::makeBool(includeAutosaves));
        auto strMap = [](const std::map<std::string, std::string>& m) {
            json::Value o = json::Value::makeObject();
            for (const auto& kv : m) o.set(kv.first, json::Value::makeString(kv.second));
            return o;
        };
        root.set("mounted", strMap(mounted));
        json::Value st = json::Value::makeObject();
        for (const auto& kv : starred)
            if (kv.second) st.set(kv.first, json::Value::makeBool(true));
        root.set("starred", st);
        root.set("kinds", strMap(kinds));
        root.set("notes", strMap(notes));
        root.set("labels", strMap(labels));
        json::Value arr = json::Value::makeArray();
        for (const CpItem& c : cps) arr.arr.push_back(cpToJson(c));
        root.set("checkpoints", arr);
        if (!root.get("imported_lab_snaps")) root.set("imported_lab_snaps", json::Value::makeObject());
        root.set("saved_filter_before_arm", hasSavedFilter ? savedFilter : json::Value::makeNull());
        metaRoot = root;
        fsx::atomicWrite(metaPath, json::dump(root), true);
    }

    // Returns false if the content had to be discarded (corrupt / wrong root type).
    bool applyMeta(const json::Value& root, bool& suspicious) {
        if (!root.isObject()) return false;
        metaRoot = root;
        auto bad = [&](const char* k) {
            logf("diary_meta.json: key '%s' has a wrong type - ignored (pruning disabled)", k);
            suspicious = true;
        };
        if (const json::Value* v = root.get("page")) {
            if (v->isNumber()) page = std::max(1, int(v->num));
            else bad("page");
        }
        if (const json::Value* v = root.get("filter_query")) {
            if (v->isString()) filterQuery = v->str;
            else if (!v->isNull()) bad("filter_query");
        }
        if (const json::Value* v = root.get("only_starred")) onlyStarred = v->asBool(false);
        if (const json::Value* v = root.get("autosave_keep")) {
            int n = int(v->asNumber(5));
            autosaveKeep = (n == 1 || n == 2 || n == 5 || n == 10) ? n : 5;
        }
        if (const json::Value* v = root.get("include_autosaves_in_pages")) includeAutosaves = v->asBool(true);
        auto readStrMap = [&](const char* k, std::map<std::string, std::string>& out) {
            out.clear();
            const json::Value* v = root.get(k);
            if (!v) return;
            if (!v->isObject()) {
                bad(k);
                return;
            }
            for (size_t i = 0; i < v->keys.size(); ++i)
                if (v->vals[i].isString()) out[v->keys[i]] = v->vals[i].str;
        };
        readStrMap("mounted", mounted);
        for (auto it = mounted.begin(); it != mounted.end();)
            it = isValidSlotName(it->first) ? std::next(it) : mounted.erase(it);
        readStrMap("kinds", kinds);
        readStrMap("notes", notes);
        readStrMap("labels", labels);
        starred.clear();
        if (const json::Value* v = root.get("starred")) {
            if (v->isObject()) {
                for (size_t i = 0; i < v->keys.size(); ++i)
                    if (v->vals[i].asBool(false)) starred[v->keys[i]] = true;
            } else {
                bad("starred");
            }
        }
        cps.clear();
        if (const json::Value* v = root.get("checkpoints")) {
            if (v->isArray()) {
                for (const json::Value& c : v->arr)
                    if (c.isObject()) {
                        CpItem it = cpFromJson(c);
                        if (!it.r.id.empty()) cps.push_back(std::move(it));
                    }
            } else {
                bad("checkpoints");
            }
        }
        hasSavedFilter = false;
        if (const json::Value* v = root.get("saved_filter_before_arm"); v && v->isObject()) {
            savedFilter = *v;
            hasSavedFilter = true;
        }
        return true;
    }

    // P1-3: corrupt meta -> .corrupt-<ts>, try .bak, recover from index.txt, disable pruning.
    void loadMeta(bool& corrupt, bool& missing) {
        corrupt = false;
        missing = false;
        std::string text, err;
        json::Value root;
        if (!fsx::readFile(metaPath, text)) {
            missing = true;
            return;
        }
        bool suspicious = false;
        if (json::parse(text, root, &err) && applyMeta(root, suspicious)) {
            if (suspicious) pruningDisabled = true;
            return;
        }
        corrupt = true;
        pruningDisabled = true;
        fs::path quarantine = metaPath;
        quarantine += ".corrupt-" + std::to_string((long long)unixNow());
        fsx::moveReplace(metaPath, quarantine);
        logf("diary_meta.json CORRUPT (%s): moved to %s, pruning DISABLED for this session", err.c_str(),
             quarantine.filename().u8string().c_str());
        fs::path bak = metaPath;
        bak += ".bak";
        json::Value broot;
        std::string btext;
        if (fsx::readFile(bak, btext) && json::parse(btext, broot) && applyMeta(broot, suspicious)) {
            logf("diary_meta.json restored from .bak");
        } else {
            metaRoot = json::Value::makeObject();
        }
    }

    // Last resort when meta (and .bak) are gone: rebuild checkpoints from checkpoints.txt.
    void recoverCheckpointsFromFile() {
        std::string text;
        if (!fsx::readFile(checkpointsPath, text)) return;
        int n = 0;
        for (const std::string& raw : splitLines(text)) {
            std::string l = trim(raw);
            if (l.empty() || l[0] == '#') continue;
            std::vector<std::string> p = splitChar(l, '|');
            if (p.size() < 24) continue;
            json::Value o = json::Value::makeObject();
            const char* keys[] = {"id", "timestamp", "mission_script", "checkpoint", "ord", "scene", "base_save_id",
                                  "", "mission_name", "pct", "x", "y", "z", "heading", "tx", "ty", "tz", "theading",
                                  "place", "district", "clock", "shot", "starred", "manual_qs", "cp_name", "cp_total",
                                  "launch_mode", "replay_id"};
            for (size_t i = 0; i < p.size() && i < sizeof(keys) / sizeof(keys[0]); ++i)
                if (keys[i][0]) o.set(keys[i], json::Value::makeString(trim(p[i])));
            CpItem it = cpFromJson(o);
            if (!it.r.id.empty() && it.r.checkpointHash) {
                cps.push_back(std::move(it));
                ++n;
            }
        }
        if (n) logf("recovered %d checkpoint(s) from checkpoints.txt", n);
    }

    void writeCheckpointsFile() {
        std::string out =
            "# Dear Diary checkpoints: id|timestamp|mission_script|checkpoint|ord|scene|base_save_id|base_slot_now|"
            "mission_name|pct|x|y|z|heading|tx|ty|tz|theading|place|district|clock|shot|starred|manual_qs|cp_name|"
            "cp_total|launch_mode|replay_id\n";
        for (const CpItem& it : cps) {
            const CheckpointRec& c = it.r;
            if (isUnplayableRec(c)) continue;  // kept in meta, never offered (outro / postmission / pass...)
            const std::string f[] = {c.id, c.timestamp, hex8(c.missionScript), hex8(c.checkpointHash),
                                     std::to_string(c.ord), c.scene, c.baseSaveId, slotForBaseSave(c.baseSaveId),
                                     c.missionName, c.pct, fmtPos(c.hasPos, c.pos.x, 1), fmtPos(c.hasPos, c.pos.y, 1),
                                     fmtPos(c.hasPos, c.pos.z, 1), c.hasPos ? fmtFixed(c.heading, 4) : "0",
                                     c.hasTrigger ? fmtFixed(c.triggerPos.x, 2) : "none",
                                     c.hasTrigger ? fmtFixed(c.triggerPos.y, 2) : "none",
                                     c.hasTrigger ? fmtFixed(c.triggerPos.z, 2) : "none",
                                     c.hasTrigger ? fmtFixed(c.triggerHeading, 4) : "0", c.place, c.district,
                                     c.clockStr, c.shotRel, c.starred ? "1" : "0", c.manualQs ? "1" : "0", c.cpName,
                                     std::to_string(c.cpTotal), c.launchMode, c.replayId ? hex8(c.replayId) : ""};
            std::string line;
            bool first = true;
            for (const std::string& s : f) {
                if (!first) line += '|';
                line += sanitizeField(s);
                first = false;
            }
            out += line + "\n";
        }
        fsx::atomicWrite(checkpointsPath, out);
    }

    void writeActivePage() {
        std::string fq = sanitizeField(filterQuery);
        std::string out = "META|" + std::to_string(page) + "|" + std::to_string(totalPages) + "|" +
                          std::to_string(totalMatching) + "|" + fq + "|" + (onlyStarred ? "1" : "0") + "|" +
                          std::to_string(autosaveKeep) + "\n";
        for (const auto& kv : mounted) out += "SLOT|" + kv.first + "|" + kv.second + "\n";
        fsx::atomicWrite(activePagePath, out);
    }

    void writeArmedFile() {
        if (!armed.active) {
            fsx::removeFile(armedPath);
            return;
        }
        const ArmedRec& a = armed;
        std::string f[] = {"ARMED", a.id, hex8(a.missionScript), hex8(a.checkpointHash), std::to_string(a.ord),
                           a.baseSaveId, a.mountedSlot, a.hasTrigger ? fmtFixed(a.triggerPos.x, 2) : "none",
                           a.hasTrigger ? fmtFixed(a.triggerPos.y, 2) : "none",
                           a.hasTrigger ? fmtFixed(a.triggerPos.z, 2) : "none",
                           a.hasTrigger ? fmtFixed(a.triggerHeading, 4) : "0", a.missionName, a.scene,
                           a.autoWarp ? "1" : "0", a.launchMode, a.launchMode == "replay" ? hex8(a.replayId) : "",
                           a.storyResume ? "story" : "replay", charToken(a.charChoice, true),
                           charToken(a.missionDefaultChar, false), loadoutToken(a.loadoutPreset)};
        std::string line;
        bool first = true;
        for (const std::string& s : f) {
            if (!first) line += '|';
            line += sanitizeField(s);
            first = false;
        }
        fsx::atomicWrite(armedPath, line + "\n");
    }

    void loadArmedFile() {
        armed = ArmedRec{};
        std::string text;
        if (!fsx::readFile(armedPath, text)) return;
        for (const std::string& raw : splitLines(text)) {
            std::string l = trim(raw);
            if (l.empty() || l[0] == '#') continue;
            std::vector<std::string> p = splitChar(l, '|');
            if (p.size() < 6 || p[0] != "ARMED") continue;
            ArmedRec a;
            a.id = trim(p[1]);
            a.missionScript = parseHex32(p[2]);
            a.checkpointHash = parseHex32(p[3]);
            long long o = 1;
            parseInt(p[4], o);
            a.ord = std::max(1, int(o));
            a.baseSaveId = trim(p[5]);
            if (p.size() >= 7) a.mountedSlot = trim(p[6]);
            if (p.size() >= 11) {
                double x = 0, y = 0, z = 0, h = 0;
                if (parseDouble(p[7], x) && parseDouble(p[8], y)) {
                    parseDouble(p[9], z);
                    parseDouble(p[10], h);
                    a.hasTrigger = true;
                    a.triggerPos = Vec3{float(x), float(y), float(z)};
                    a.triggerHeading = float(h);
                }
            }
            if (p.size() >= 12) a.missionName = trim(p[11]);
            if (p.size() >= 13) a.scene = trim(p[12]);
            if (p.size() >= 14) a.autoWarp = trim(p[13]) != "0";
            if (p.size() >= 15) {
                std::string m = trim(p[14]);
                a.launchMode = (m == "direct" || m == "replay") ? m : "warp";
            }
            if (p.size() >= 16) a.replayId = parseHex32(p[15]);
            if (a.launchMode == "replay" && a.replayId == 0) a.launchMode = "warp";
            // v3.1 fields 17..20 (absent in 16-field lines: Replay / Auto / any / Vanilla)
            if (p.size() >= 17) a.storyResume = lowerUtf8(trim(p[16])) == "story";
            if (p.size() >= 18) a.charChoice = parseCharToken(trim(p[17]));
            if (p.size() >= 19) a.missionDefaultChar = parseCharToken(trim(p[18]));
            if (p.size() >= 20) a.loadoutPreset = parseLoadoutToken(trim(p[19]));
            a.active = a.checkpointHash != 0 && isHex8(normHex(p[2]));  // P2-1: no "any mission" arming
            armed = a;
            break;
        }
    }

    // =================================================================================================
    // Pre-resume Safety Backups (complete, flushed, verified, atomic commit, rotation, manual restore)
    // Covers live SARC containers + Player / SettingsProfileSettings (what the SARC-only Vault lacks).
    // =================================================================================================
    struct BackupFileRecord {
        std::string name;
        uint64_t size = 0;
        std::string hash;  // fnv1a64 hex16
    };
    struct BackupContainerRecord {
        std::string cname;
        int version = 0;
        std::vector<BackupFileRecord> files;
    };
    struct BackupManifestData {
        SafetyBackupInfo info;
        std::string savesRootStr;
        std::vector<BackupContainerRecord> containers;
    };

    static bool isSafetyBackupContainer(const std::string& cname) {
        if (cname.empty() || cname[0] == '.' || cname.find("..") != std::string::npos) return false;
        if (endsWith(cname, ".partial") || endsWith(cname, ".new") || endsWith(cname, ".gone") || endsWith(cname, ".tmp"))
            return false;
        const std::string prefix = cname.substr(0, cname.find('~'));
        return isValidSlotName(prefix) || prefix == "Player" || prefix == "SettingsProfileSettings";
    }

    // If `manifest` exists and looks like a binary u32-LE length-prefixed manifest (at least 2 strings), verify
    // every blob named in it (0 .. count-3) exists as a non-empty regular file. Plain synthetic manifests used
    // in unit tests (e.g. "SARC0000") still require the base blob(s) below.
    static bool manifestBlobsComplete(const fs::path& vdir) {
        const fs::path mp = vdir / "manifest";
        uint64_t msz = 0;
        if (!fsx::fileSize(mp, msz)) return true;  // manifest absent: caller enforces blob presence
        if (msz == 0) return false;                // empty truncated manifest
        std::string m;
        if (!fsx::readFile(mp, m)) return false;
        size_t at = 0, names = 0;
        bool binaryOk = true;
        while (at < m.size()) {
            if (m.size() - at < 4) {
                binaryOk = false;
                break;
            }
            const uint32_t len = uint32_t((unsigned char)m[at]) | (uint32_t((unsigned char)m[at + 1]) << 8) |
                                 (uint32_t((unsigned char)m[at + 2]) << 16) | (uint32_t((unsigned char)m[at + 3]) << 24);
            at += 4;
            if (len > m.size() - at) {
                binaryOk = false;
                break;
            }
            at += len;
            ++names;
        }
        if (binaryOk && at == m.size() && names >= 2) {
            for (size_t i = 2; i < names; ++i) {
                uint64_t bsz = 0;
                if (!fsx::fileSize(vdir / std::to_string(i - 2), bsz) || bsz == 0) return false;
            }
        }
        return true;
    }

    static bool isCompleteContainerVersion(const std::string& cname, const fs::path& vdir) {
        const std::string prefix = cname.substr(0, cname.find('~'));
        uint64_t s0 = 0;
        if (!fsx::fileSize(vdir / "0", s0) || s0 == 0) return false;
        if (isValidSlotName(prefix)) {
            uint64_t s1 = 0;
            if (!fsx::fileSize(vdir / "1", s1) || s1 == 0) return false;
        }
        return manifestBlobsComplete(vdir);
    }

    struct LiveContainerSnap {
        fs::path dir;
        std::string cname;
        int highestV = -1;
        int newestCompleteV = -1;
        fs::path newestCompleteDir;
        bool hasStagingNew = false;
        bool hasIncompleteTop = false;
        std::map<std::string, FileSig> files;
    };

    // Whether something in this folder was written in the last minute. A crash can leave a half-written version behind for
    // good; it must not pass for a save in progress, or every later resume would be refused.
    static bool writtenJustNow(const fs::path& dir) {
        const auto now = fs::file_time_type::clock::now();
        auto recent = [&](const fs::path& p) {
            std::error_code ec;
            const auto t = fs::last_write_time(p, ec);
            if (ec) return false;
            const auto d = now > t ? now - t : t - now;
            return d < std::chrono::seconds(60);
        };
        if (recent(dir)) return true;
        for (const fs::path& f : fsx::listDir(dir))
            if (recent(f)) return true;
        return false;
    }

    static std::map<std::string, LiveContainerSnap> scanLiveContainersForBackup(const fs::path& root) {
        std::map<std::string, LiveContainerSnap> out;
        if (!fsx::isDir(root)) return out;
        for (const fs::path& c : fsx::listDir(root)) {
            if (!fsx::isDir(c)) continue;
            const std::string cname = fsx::nameOf(c);
            if (!isSafetyBackupContainer(cname)) continue;
            LiveContainerSnap snap;
            snap.dir = c;
            snap.cname = cname;
            std::vector<std::pair<int, fs::path>> vers;
            for (const fs::path& v : fsx::listDir(c)) {
                if (!fsx::isDir(v)) continue;
                const std::string vn = fsx::nameOf(v);
                if (endsWith(vn, ".new") || endsWith(vn, ".partial") || endsWith(vn, ".tmp")) {
                    if (writtenJustNow(v)) snap.hasStagingNew = true;
                    continue;
                }
                if (vn.size() < 2 || vn[0] != 'v') continue;
                long long num = 0;
                if (!parseInt(vn.substr(1), num) || num < 0 || num > 1000000000LL) continue;
                vers.push_back({int(num), v});
            }
            std::sort(vers.begin(), vers.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
            if (!vers.empty()) snap.highestV = vers[0].first;
            for (const auto& kv : vers) {
                if (isCompleteContainerVersion(cname, kv.second)) {
                    snap.newestCompleteV = kv.first;
                    snap.newestCompleteDir = kv.second;
                    break;
                }
            }
            for (const auto& kv : vers)
                if (kv.first > snap.newestCompleteV && writtenJustNow(kv.second)) snap.hasIncompleteTop = true;
            if (snap.newestCompleteV < 0 && !snap.hasIncompleteTop && !snap.hasStagingNew) continue;  // nothing to copy
            if (snap.newestCompleteV >= 0) {
                for (const fs::path& f : fsx::listDir(snap.newestCompleteDir)) {
                    uint64_t sz = 0;
                    if (!fsx::fileSize(f, sz)) continue;
                    std::error_code ec;
                    const auto mt = fs::last_write_time(f, ec);
                    if (!ec) snap.files[fsx::nameOf(f)] = FileSig{mt, sz};
                }
            }
            if (snap.highestV >= 0 || snap.hasStagingNew) out[cname] = std::move(snap);
        }
        return out;
    }

    static bool liveSnapshotsMatch(const std::map<std::string, LiveContainerSnap>& a,
                                   const std::map<std::string, LiveContainerSnap>& b) {
        if (a.size() != b.size()) return false;
        auto ia = a.begin(), ib = b.begin();
        for (; ia != a.end(); ++ia, ++ib) {
            if (ia->first != ib->first) return false;
            const LiveContainerSnap &x = ia->second, &y = ib->second;
            if (x.highestV != y.highestV || x.newestCompleteV != y.newestCompleteV ||
                x.hasStagingNew != y.hasStagingNew || x.hasIncompleteTop != y.hasIncompleteTop)
                return false;
            if (x.files.size() != y.files.size()) return false;
            auto fx = x.files.begin(), fy = y.files.begin();
            for (; fx != x.files.end(); ++fx, ++fy) {
                if (fx->first != fy->first || fx->second.size != fy->second.size || fx->second.mtime != fy->second.mtime)
                    return false;
            }
        }
        return true;
    }

    static bool parseBackupManifest(const fs::path& backupDir, BackupManifestData& out, std::string& err) {
        out = BackupManifestData{};
        std::string text, perr;
        if (!fsx::readFile(backupDir / "backup_manifest.json", text)) {
            err = "manifest mancante";
            return false;
        }
        json::Value root;
        if (!json::parse(text, root, &perr) || !root.isObject()) {
            err = "manifest non valido (" + perr + ")";
            return false;
        }
        const json::Value* ver = root.get("version");
        if (!ver || int(ver->asNumber(0)) != 1) {
            err = "versione manifest non supportata";
            return false;
        }
        out.info.id = jstr(root.get("id"));
        if (!isSafeId(out.info.id)) {
            err = "ID backup non valido";
            return false;
        }
        out.info.createdTs = int64_t(root.get("created_ts") ? root.get("created_ts")->asNumber(0) : 0);
        out.info.timestamp = jstr(root.get("created_str"));
        out.info.reason = jstr(root.get("reason"));
        out.info.label = jstr(root.get("label"));
        out.savesRootStr = jstr(root.get("saves_root"));
        const json::Value* cs = root.get("containers");
        if (!cs || !cs->isArray() || cs->arr.empty()) {
            err = "nessun contenitore nel manifest";
            return false;
        }
        for (const json::Value& cj : cs->arr) {
            if (!cj.isObject()) {
                err = "voce contenitore non valida";
                return false;
            }
            BackupContainerRecord cr;
            cr.cname = jstr(cj.get("cname"));
            cr.version = int(cj.get("version") ? cj.get("version")->asNumber(-1) : -1);
            if (!isSafetyBackupContainer(cr.cname) || cr.version < 0) {
                err = "contenitore non valido: " + cr.cname;
                return false;
            }
            const json::Value* fsArr = cj.get("files");
            if (!fsArr || !fsArr->isArray() || fsArr->arr.empty()) {
                err = "lista file vuota per " + cr.cname;
                return false;
            }
            for (const json::Value& fj : fsArr->arr) {
                if (!fj.isObject()) {
                    err = "voce file non valida";
                    return false;
                }
                BackupFileRecord fr;
                fr.name = jstr(fj.get("name"));
                fr.size = uint64_t(fj.get("size") ? fj.get("size")->asNumber(0) : 0);
                fr.hash = lowerUtf8(jstr(fj.get("hash")));
                if (fr.name.empty() || fr.name.find('/') != std::string::npos || fr.name.find('\\') != std::string::npos ||
                    fr.name.find("..") != std::string::npos || fr.hash.size() != 16) {
                    err = "metadati file non validi in " + cr.cname;
                    return false;
                }
                out.info.fileCount += 1;
                out.info.totalBytes += fr.size;
                cr.files.push_back(std::move(fr));
            }
            out.containers.push_back(std::move(cr));
        }
        out.info.containerCount = int(out.containers.size());
        return true;
    }

    static bool verifySafetyBackupDir(const fs::path& backupDir, BackupManifestData* outData, std::string& err) {
        BackupManifestData m;
        if (!parseBackupManifest(backupDir, m, err)) return false;
        const fs::path cRoot = backupDir / "containers";
        for (const BackupContainerRecord& cr : m.containers) {
            const fs::path vdir = cRoot / fs::u8path(cr.cname) / fs::u8path("v" + std::to_string(cr.version));
            if (!fsx::isDir(vdir)) {
                err = "cartella mancante: " + cr.cname + "/v" + std::to_string(cr.version);
                return false;
            }
            for (const BackupFileRecord& fr : cr.files) {
                const fs::path fp = vdir / fs::u8path(fr.name);
                uint64_t sz = 0;
                if (!fsx::fileSize(fp, sz)) {
                    err = "file mancante: " + cr.cname + "/" + fr.name;
                    return false;
                }
                if (sz != fr.size) {
                    err = "dimensione errata per " + cr.cname + "/" + fr.name;
                    return false;
                }
                std::string bytes;
                if (!fsx::readFile(fp, bytes) || bytes.size() != fr.size) {
                    err = "lettura fallita per " + cr.cname + "/" + fr.name;
                    return false;
                }
                if (fsx::hex16(fnv1a64(bytes)) != fr.hash) {
                    err = "checksum non corrispondente per " + cr.cname + "/" + fr.name;
                    return false;
                }
            }
            if (!isCompleteContainerVersion(cr.cname, vdir)) {
                err = "contenitore incompleto: " + cr.cname;
                return false;
            }
        }
        m.info.verified = true;
        if (outData) *outData = std::move(m);
        return true;
    }

    std::vector<SafetyBackupInfo> listSafetyBackupsImpl(bool verifyIntegrity) const {
        std::vector<SafetyBackupInfo> out;
        if (!fsx::isDir(safetyBackupsDir)) return out;
        for (const fs::path& p : fsx::listDir(safetyBackupsDir)) {
            if (!fsx::isDir(p)) continue;
            const std::string name = fsx::nameOf(p);
            if (!isSafeId(name) || endsWith(name, ".partial")) continue;
            BackupManifestData m;
            std::string err;
            if (verifyIntegrity) {
                if (!verifySafetyBackupDir(p, &m, err)) continue;
            } else {
                if (!parseBackupManifest(p, m, err)) continue;
            }
            if (m.info.id != name) continue;
            out.push_back(std::move(m.info));
        }
        std::sort(out.begin(), out.end(), [](const SafetyBackupInfo& a, const SafetyBackupInfo& b) {
            if (a.createdTs != b.createdTs) return a.createdTs > b.createdTs;
            return a.id > b.id;
        });
        return out;
    }

    void refreshSafetyBackupSummary() {
        const auto list = listSafetyBackupsImpl(false);
        safetyBackupCount = int(list.size());
        if (!list.empty()) {
            latestSafetyBackupId = list[0].id;
            latestSafetyBackupLabel = list[0].label;
            latestSafetyBackupTime = list[0].timestamp;
        } else {
            latestSafetyBackupId.clear();
            latestSafetyBackupLabel.clear();
            latestSafetyBackupTime.clear();
        }
    }

    // Rotation: keeps up to max(1, maxKeep) verified good copies. Never deletes the only good copy!
    void pruneSafetyBackups(int maxKeep, const std::string& protectId) {
        const int keep = std::max(1, maxKeep);
        if (!fsx::isDir(safetyBackupsDir)) return;
        struct Item {
            fs::path dir;
            std::string id;
            int64_t ts = 0;
            bool good = false;
        };
        std::vector<Item> all;
        for (const fs::path& p : fsx::listDir(safetyBackupsDir)) {
            if (!fsx::isDir(p)) continue;
            const std::string name = fsx::nameOf(p);
            if (!isSafeId(name) || endsWith(name, ".partial")) continue;
            Item it;
            it.dir = p;
            it.id = name;
            BackupManifestData m;
            std::string err;
            it.good = verifySafetyBackupDir(p, &m, err) && m.info.id == name;
            it.ts = m.info.createdTs ? m.info.createdTs : fsx::unixMtime(p);
            all.push_back(std::move(it));
        }
        std::sort(all.begin(), all.end(), [](const Item& a, const Item& b) {
            if (a.ts != b.ts) return a.ts > b.ts;
            return a.id > b.id;
        });
        int goodKept = 0;
        for (const Item& it : all) {
            if (it.good) {
                if (goodKept < keep || (!protectId.empty() && it.id == protectId)) {
                    ++goodKept;
                    continue;
                }
                if (goodKept >= 1) {
                    fsx::removeAll(it.dir);
                    logf("safety backup: rotated old backup %s (keeping %d)", it.id.c_str(), keep);
                }
            } else {
                // Corrupt/damaged directory: never counts as a good copy; only remove if we already have
                // at least `keep` verified good copies newer than it.
                if (goodKept >= keep && it.id != protectId) {
                    fsx::removeAll(it.dir);
                    logf("safety backup: removed stale corrupt backup %s", it.id.c_str());
                }
            }
        }
    }

    void writeResumeSessionMarker(const std::string& backupId, const std::string& reason, const std::string& label,
                                  int64_t createdTs, bool cleanExit) {
        if (!fsx::createDirs(safetyBackupsDir)) return;
        json::Value o = json::Value::makeObject();
        o.set("backup_id", json::Value::makeString(backupId));
        o.set("reason", json::Value::makeString(reason));
        o.set("label", json::Value::makeString(label));
        o.set("created_ts", json::Value::makeNumber(double(createdTs)));
        o.set("clean_exit", json::Value::makeBool(cleanExit));
        fsx::atomicWrite(resumeSessionPath, json::dump(o));
    }

    void markResumeSessionCleanExit() {
        std::string text;
        json::Value o;
        if (!fsx::readFile(resumeSessionPath, text) || !json::parse(text, o) || !o.isObject()) return;
        const json::Value* ce = o.get("clean_exit");
        if (ce && ce->asBool(false)) return;
        o.set("clean_exit", json::Value::makeBool(true));
        fsx::atomicWrite(resumeSessionPath, json::dump(o));
    }

    void checkCrashRecoveryOnStartup() {
        crashRecoveryPending = false;
        crashRecoveryBackupId.clear();
        crashRecoveryReason.clear();
        crashRecoveryLabel.clear();
        std::string text;
        json::Value o;
        if (!fsx::readFile(resumeSessionPath, text) || !json::parse(text, o) || !o.isObject()) return;
        if (o.get("clean_exit") && o.get("clean_exit")->asBool(false)) return;
        const std::string bid = jstr(o.get("backup_id"));
        if (!isSafeId(bid)) return;
        BackupManifestData m;
        std::string err;
        if (!verifySafetyBackupDir(safetyBackupsDir / fs::u8path(bid), &m, err)) {
            logf("safety backup: unclosed resume session references %s, but backup invalid (%s)", bid.c_str(), err.c_str());
            return;
        }
        crashRecoveryPending = true;
        crashRecoveryBackupId = bid;
        crashRecoveryReason = jstr(o.get("reason"));
        crashRecoveryLabel = jstr(o.get("label"));
        logf("safety backup: previous session exited unexpectedly after %s (%s); verified backup %s available for manual restore (NOT auto-restored)",
             crashRecoveryReason.c_str(), crashRecoveryLabel.c_str(), bid.c_str());
    }

    bool createSafetyBackupImpl(const std::string& reason, const std::string& label, std::string& outBackupId,
                                std::string& outErr, int maxKeep) {
        outBackupId.clear();
        outErr.clear();
        if (!savesRootFound) {
            outErr = safeModeGuidance(false);
            return false;
        }
        if (!fsx::createDirs(safetyBackupsDir)) {
            outErr = "impossibile creare la cartella safety_backups";
            return false;
        }
        std::string tag;
        for (char ch : lowerUtf8(reason)) {
            if ((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '_') tag += ch;
        }
        if (tag.empty()) tag = "resume";
        if (tag.size() > 18) tag.resize(18);

        constexpr int kMaxAttempts = 3;
        for (int attempt = 0; attempt < kMaxAttempts; ++attempt) {
            const auto before = scanLiveContainersForBackup(savesRoot);
            if (before.empty()) {
                logf("safety backup: no live save to protect");
                return true;
            }
            bool busy = false;
            for (const auto& kv : before) {
                if (kv.second.hasStagingNew || kv.second.hasIncompleteTop || kv.second.newestCompleteV < 0) {
                    busy = true;
                    break;
                }
            }
            if (busy) {
                if (attempt + 1 < kMaxAttempts) {
                    sleepMs(100);
                    continue;
                }
                outErr = "salvataggio del gioco in corso: riprova tra un attimo";
                return false;
            }

            const int64_t nowTs = unixNow();
            const std::string tsCompact = fmtTime(nowTs, "%Y%m%d_%H%M%S");
            const std::string tsHuman = fmtTime(nowTs, "%Y-%m-%d %H:%M:%S");
            auto makeBid = [&](int seq) {
                char seqBuf[16];
                std::snprintf(seqBuf, sizeof seqBuf, "%04d", seq);
                return tsCompact + "_" + seqBuf + "_" + tag;
            };
            std::string bid = makeBid(++safetyBackupSeq);
            while (fsx::pathExists(safetyBackupsDir / fs::u8path(bid)) ||
                   fsx::pathExists(safetyBackupsDir / fs::u8path(bid + ".partial"))) {
                bid = makeBid(++safetyBackupSeq);
            }

            const fs::path partial = safetyBackupsDir / fs::u8path(bid + ".partial");
            const fs::path finalDir = safetyBackupsDir / fs::u8path(bid);
            fsx::removeAll(partial);
            if (!fsx::createDirs(partial / "containers")) {
                outErr = "impossibile creare cartella provvisoria (permessi o disco pieno)";
                return false;
            }

            bool copyOk = true;
            std::string copyErr;
            json::Value containersJson = json::Value::makeArray();
            uint64_t totalBytes = 0;
            int totalFiles = 0;

            for (const auto& kv : before) {
                const LiveContainerSnap& snap = kv.second;
                const fs::path dstCdir = partial / "containers" / fs::u8path(snap.cname);
                const fs::path dstVdir = dstCdir / fs::u8path("v" + std::to_string(snap.newestCompleteV));
                if (!fsx::createDirs(dstVdir)) {
                    copyOk = false;
                    copyErr = "errore creazione cartella " + snap.cname + " (disco pieno o permessi)";
                    break;
                }
                json::Value filesJson = json::Value::makeArray();
                for (const auto& fkv : snap.files) {
                    const fs::path srcFile = snap.newestCompleteDir / fs::u8path(fkv.first);
                    const fs::path dstFile = dstVdir / fs::u8path(fkv.first);
                    uint64_t bytes = 0;
                    std::string hash;
                    if (!fsx::copyFileVerifiedWithHash(srcFile, dstFile, bytes, hash)) {
                        copyOk = false;
                        copyErr = "errore scrittura/verifica su " + snap.cname + "/" + fkv.first + " (disco pieno o I/O)";
                        break;
                    }
                    totalBytes += bytes;
                    ++totalFiles;
                    json::Value fo = json::Value::makeObject();
                    fo.set("name", json::Value::makeString(fkv.first));
                    fo.set("size", json::Value::makeNumber(double(bytes)));
                    fo.set("hash", json::Value::makeString(hash));
                    filesJson.arr.push_back(std::move(fo));
                }
                if (!copyOk) break;
                fsx::flushDir(dstVdir);
                fsx::flushDir(dstCdir);

                json::Value co = json::Value::makeObject();
                co.set("cname", json::Value::makeString(snap.cname));
                co.set("version", json::Value::makeNumber(snap.newestCompleteV));
                co.set("files", std::move(filesJson));
                containersJson.arr.push_back(std::move(co));

                if (const auto* h = g_safetyTestHooks.load(std::memory_order_acquire); h && h->onAfterContainerCopy) {
                    h->onAfterContainerCopy(snap.cname, attempt);
                }
            }

            if (!copyOk) {
                fsx::removeAll(partial);
                outErr = copyErr;
                logf("safety backup FAILED: %s", outErr.c_str());
                return false;
            }

            // Re-scan live saves BEFORE committing: if a new version was written during the copy, discard and retry!
            const auto after = scanLiveContainersForBackup(savesRoot);
            if (!liveSnapshotsMatch(before, after)) {
                fsx::removeAll(partial);
                logf("safety backup: live save changed during copy (attempt %d/%d)", attempt + 1, kMaxAttempts);
                if (attempt + 1 < kMaxAttempts) continue;
                outErr = "salvataggio scritto durante la copia di sicurezza: riprova tra un attimo";
                return false;
            }

            // Write manifest inside .partial, flush, run full checksum verification, then atomic directory rename.
            json::Value manifest = json::Value::makeObject();
            manifest.set("version", json::Value::makeNumber(1));
            manifest.set("id", json::Value::makeString(bid));
            manifest.set("created_ts", json::Value::makeNumber(double(nowTs)));
            manifest.set("created_str", json::Value::makeString(tsHuman));
            manifest.set("reason", json::Value::makeString(reason));
            manifest.set("label", json::Value::makeString(sanitizeField(label)));
            manifest.set("saves_root", json::Value::makeString(savesRoot.u8string()));
            manifest.set("containers", std::move(containersJson));

            if (!fsx::writeFileDurableChecked(partial / "backup_manifest.json", json::dump(manifest))) {
                fsx::removeAll(partial);
                outErr = "errore scrittura backup_manifest.json (disco pieno o I/O)";
                logf("safety backup FAILED: %s", outErr.c_str());
                return false;
            }

            std::string verifyErr;
            if (!verifySafetyBackupDir(partial, nullptr, verifyErr)) {
                fsx::removeAll(partial);
                outErr = "verifica copia fallita: " + verifyErr;
                logf("safety backup FAILED: %s", outErr.c_str());
                return false;
            }

            fsx::flushDir(partial);
            if (!fsx::moveDir(partial, finalDir)) {
                fsx::removeAll(partial);
                outErr = "rinomina atomica della copia fallita";
                logf("safety backup FAILED: %s", outErr.c_str());
                return false;
            }
            fsx::flushDir(safetyBackupsDir);

            // Track active resume session (for crash proposal on next startup if process exits uncleanly).
            if (reason == "savegame_plus" || reason == "replay" || reason == "story_resume") {
                writeResumeSessionMarker(bid, reason, sanitizeField(label), nowTs, false);
            }
            pruneSafetyBackups(maxKeep, bid);
            refreshSafetyBackupSummary();
            publishDirty = true;
            outBackupId = bid;
            logf("safety backup OK: %s (reason=%s, label='%s', %d containers, %d files, %llu bytes)", bid.c_str(),
                 reason.c_str(), sanitizeField(label).c_str(), int(before.size()), totalFiles,
                 (unsigned long long)totalBytes);
            return true;
        }
        outErr = "copia di sicurezza non completata";
        return false;
    }

    bool restoreSafetyBackupImpl(const std::string& requestedId, std::string& outErr, std::string* outRestoredId) {
        outErr.clear();
        if (!savesRootFound) {
            outErr = safeModeGuidance(false);
            return false;
        }
        std::string targetId = trim(requestedId);
        if (targetId.empty()) {
            const auto good = listSafetyBackupsImpl(true);
            if (good.empty()) {
                outErr = "nessuna copia di sicurezza integra disponibile";
                return false;
            }
            targetId = good[0].id;
        }
        if (!isSafeId(targetId) || endsWith(targetId, ".partial")) {
            outErr = "ID copia di sicurezza non valido";
            return false;
        }
        const fs::path bdir = safetyBackupsDir / fs::u8path(targetId);
        if (!fsx::isDir(bdir)) {
            outErr = "copia di sicurezza non trovata: " + targetId;
            return false;
        }
        // Phase 1: verify EVERY container & file checksum BEFORE touching a single live file.
        BackupManifestData manifest;
        std::string verifyErr;
        if (!verifySafetyBackupDir(bdir, &manifest, verifyErr)) {
            outErr = "copia di sicurezza corrotta (" + verifyErr + ")";
            logf("safety restore REFUSED for %s: %s", targetId.c_str(), verifyErr.c_str());
            return false;
        }

        // The state being replaced is copied too (its Player profile is in no Vault). Older versions stay on disk in any
        // case, so a live folder that cannot be copied, which may be why we are here, does not stop the restore.
        {
            std::string curId, curErr;
            if (!createSafetyBackupImpl("before_restore", "Prima del ripristino", curId, curErr, kSafetyBackupMaxKeep + 1))
                logf("safety restore: current state not copied first (%s)", curErr.c_str());
            if (!fsx::isDir(bdir)) {
                outErr = "copia di sicurezza non trovata: " + targetId;
                return false;
            }
        }

        // Phase 2: write each backed-up container as a brand new version v<max+1> via staging + atomic rename.
        // Never overwrites existing v<N> in place, so concurrent game writes are never mixed.
        const fs::path cRoot = bdir / "containers";
        int restoredContainers = 0;
        for (const BackupContainerRecord& cr : manifest.containers) {
            const fs::path srcVdir = cRoot / fs::u8path(cr.cname) / fs::u8path("v" + std::to_string(cr.version));
            const fs::path dstCdir = savesRoot / fs::u8path(cr.cname);
            if (!fsx::createDirs(dstCdir)) {
                outErr = "impossibile preparare cartella " + cr.cname;
                return false;
            }
            bool ok = false;
            int placedV = -1;
            for (int tries = 0; tries < 5; ++tries) {
                int existingMax = -1;
                fs::path dummy;
                scanVersions(dstCdir, existingMax, dummy);
                for (const fs::path& sub : fsx::listDir(dstCdir)) {
                    const std::string vn = fsx::nameOf(sub);
                    if (vn.size() >= 2 && vn[0] == 'v') {
                        long long n = 0;
                        if (parseInt(vn.substr(1), n) && n > existingMax) existingMax = int(n);
                    }
                }
                const int targetV = std::max({1, existingMax + 1, cr.version + 1, stateOf(cr.cname) + 1});
                const fs::path staging = dstCdir / fs::u8path("v" + std::to_string(targetV) + ".new");
                const fs::path finalV = dstCdir / fs::u8path("v" + std::to_string(targetV));
                fsx::removeAll(staging);
                if (!fsx::createDirs(staging)) {
                    outErr = "errore creazione staging per " + cr.cname;
                    return false;
                }
                bool fOk = true;
                for (const BackupFileRecord& fr : cr.files) {
                    if (!fsx::copyFileVerified(srcVdir / fs::u8path(fr.name), staging / fs::u8path(fr.name))) {
                        fOk = false;
                        break;
                    }
                }
                if (fOk) fsx::flushDir(staging);
                if (!fOk) {
                    fsx::removeAll(staging);
                    outErr = "errore scrittura durante ripristino di " + cr.cname;
                    return false;
                }
                if (fsx::moveDir(staging, finalV)) {
                    fsx::flushDir(dstCdir);
                    placedV = targetV;
                    ok = true;
                    break;
                }
                fsx::removeAll(staging);
            }
            if (!ok) {
                outErr = "impossibile completare il ripristino di " + cr.cname;
                return false;
            }
            const std::string prefix = cr.cname.substr(0, cr.cname.find('~'));
            if (isValidSlotName(prefix)) {
                state[cr.cname] = placedV;
                pending.erase(cr.cname);
                stateDirty = true;
            }
            ++restoredContainers;
        }
        // Keep the freshly restored live slots untouched until the user explicitly changes page/filter.
        pageStale = false;
        needRemount = false;
        needInitialMount = false;
        crashRecoveryPending = false;
        crashRecoveryBackupId.clear();
        crashRecoveryReason.clear();
        crashRecoveryLabel.clear();
        markResumeSessionCleanExit();
        publishDirty = true;
        persist();
        publish();
        if (outRestoredId) *outRestoredId = targetId;
        logf("safety backup RESTORED: %s (%d containers restored as new versions)", targetId.c_str(), restoredContainers);
        return true;
    }

    void persist() {
        if (metaDirty) saveMetaFile();
        if (indexDirty) writeIndex();
        if (stateDirty) writeStateFile();
        if (pageFilesDirty || metaDirty) {
            writeActivePage();
            writeCheckpointsFile();
        }
        if (metaDirty || indexDirty || stateDirty || pageFilesDirty) publishDirty = true;
        metaDirty = indexDirty = stateDirty = pageFilesDirty = false;
    }

    void publish() {
        if (!publishDirty) return;
        publishDirty = false;
        std::vector<SaveEntry> es = entries;
        for (SaveEntry& e : es) refreshDerived(e);
        std::vector<CheckpointRec> cs;
        cs.reserve(cps.size());
        for (const CpItem& c : cps) {
            if (isUnplayableRec(c.r)) continue;  // outro / postmission / pass...: never in the checkpoint list
            cs.push_back(c.r);
            cs.back().baseSlotNow = slotForBaseSave(c.r.baseSaveId);
        }
        PageState ps;
        ps.page = page;
        ps.totalPages = totalPages;
        ps.totalMatching = totalMatching;
        ps.filterQuery = filterQuery;
        ps.onlyStarred = onlyStarred;
        ps.autosaveKeep = autosaveKeep;
        ps.includeAutosavesInPages = includeAutosaves;
        ps.mountedSlotToId = mounted;
        ps.liveAutosaveId = liveSarc15Id();
        ps.savesRootFound = savesRootFound;
        ps.savesRootStatus = savesRootStatus;
        ps.savesRootHow = savesRootHow;
        ps.ambiguousCandidates = ambiguousCandidates;
        ps.pruningDisabled = pruningDisabled;
        ps.savesRootUtf8 = savesRoot.u8string();
        ps.mountPending = pageStale || needRemount;
        ps.crashRecoveryPending = crashRecoveryPending;
        ps.crashRecoveryBackupId = crashRecoveryBackupId;
        ps.crashRecoveryReason = crashRecoveryReason;
        ps.crashRecoveryLabel = crashRecoveryLabel;
        ps.safetyBackupCount = safetyBackupCount;
        ps.latestSafetyBackupId = latestSafetyBackupId;
        ps.latestSafetyBackupLabel = latestSafetyBackupLabel;
        ps.latestSafetyBackupTime = latestSafetyBackupTime;
        ExGuard g(dataLock);
        pubEntries.swap(es);
        pubCps.swap(cs);
        pubArmed = armed;
        pubPage = ps;
        pubBounds = bounds;
        rev.fetch_add(1);
    }

    // Recompute page totals without touching disk (for toasts / snapshots).
    void refreshTotals() {
        auto ld = loadable();
        totalMatching = int(ld.size());
        totalPages = pagesFor(ld.size());
    }

    std::string finish(const std::string& toast, bool remount, bool force) {
        if (remount) {
            needRemount = false;
            mountPage(force);
            if (pageStale) mountPage(false);  // a save vaulted by the P0-1 guard during the mount joins the page
        } else {
            refreshTotals();
        }
        persist();
        publish();
        return toast;
    }

    // =================================================================================================
    // Init + poll
    // =================================================================================================
    bool init(const fs::path& dir, const fs::path& locations) {
        diaryDir = dir;
        locationsPath = locations;
        shotsDir = diaryDir / "shots";
        vaultDir = diaryDir / "vault";
        trashDir = diaryDir / "trash";
        backupsDir = diaryDir / "backups";
        safetyBackupsDir = diaryDir / "safety_backups";
        indexPath = diaryDir / "index.txt";
        metaPath = diaryDir / "diary_meta.json";
        statePath = diaryDir / "state.json";
        activePagePath = diaryDir / "active_page.txt";
        checkpointsPath = diaryDir / "checkpoints.txt";
        armedPath = diaryDir / "armed_checkpoint.txt";
        resumeSessionPath = safetyBackupsDir / "resume_session.json";
        sessionStartTime = fs::file_time_type::clock::now();
        if (!fsx::createDirs(diaryDir) || !fsx::createDirs(shotsDir) || !fsx::createDirs(vaultDir)) {
            logf("init: diary dir not usable: %s", diaryDir.u8string().c_str());
            return false;
        }
        // Leftovers of an interrupted copy never replaced a final vault or safety backup dir: safe to drop.
        for (const fs::path& p : fsx::listDir(vaultDir))
            if (endsWith(fsx::nameOf(p), ".partial")) fsx::removeAll(p);
        if (fsx::isDir(safetyBackupsDir)) {
            for (const fs::path& p : fsx::listDir(safetyBackupsDir))
                if (endsWith(fsx::nameOf(p), ".partial")) fsx::removeAll(p);
        }
        checkCrashRecoveryOnStartup();
        refreshSafetyBackupSummary();

        readConfig();
        discoverSavesRoot();
        if (savesRootFound)
            for (const fs::path& p : fsx::listDir(savesRoot))
                if (startsWith(fsx::nameOf(p), ".dd_trash_") || startsWith(fsx::nameOf(p), ".dd_move_"))
                    fsx::removeAll(p);  // ours: content verified in the vault before it was renamed aside

        loadLocations();
        ensureMinimap();
        computeBounds();
        loadCatalog(true);
        loadTree(true);

        bool corrupt = false, missing = false;
        loadMeta(corrupt, missing);
        IndexRecovery rec;
        loadIndex(rec);
        if ((corrupt || missing) && !entries.empty()) {
            if (missing) {
                pruningDisabled = true;
                logf("diary_meta.json missing while index.txt has %d entries: recovering, pruning DISABLED", int(entries.size()));
            }
            for (const auto& kv : rec.starred)
                if (!starred.count(kv.first)) starred[kv.first] = true;
            for (const auto& kv : rec.labels)
                if (!labels.count(kv.first)) labels[kv.first] = kv.second;
            for (const auto& kv : rec.kinds)
                if (!kinds.count(kv.first) && !kv.second.empty()) kinds[kv.first] = kv.second;
            if (cps.empty()) recoverCheckpointsFromFile();
            logf("recovered %d star(s), %d label(s), %d kind(s) from index.txt", int(rec.starred.size()),
                 int(rec.labels.size()), int(rec.kinds.size()));
            metaDirty = true;
        }
        loadState();
        loadArmedFile();
        dropUnplayableArmed("startup");

        int ok = 0, migrated = 0;
        for (const SaveEntry& e : entries) {
            if (e.slot == "SNAP") continue;
            if (vaultCompleteOnDisk(e.id) || (migrateFromBackups(e.id) && ++migrated)) {
                vaultOk.insert(e.id);
                ++ok;
            }
        }
        logf("Vault ready: %d loadable save(s) verified (%d migrated from backups/)", ok, migrated);

        enrichCheckpoints();
        pruneCheckpoints();
        purgeTrash();
        pruneAutosaves();
        for (SaveEntry& e : entries) refreshDerived(e);
        refreshTotals();
        metaDirty = indexDirty = pageFilesDirty = true;
        persist();
        publishDirty = true;
        publish();
        inited = true;
        const char* srState = savesRootFound ? "OK"
                            : savesRootStatus == SavesRootStatus::Ambiguous ? "AMBIGUOUS (safe mode)"
                            : savesRootStatus == SavesRootStatus::Blocked   ? "BLOCKED (safe mode)"
                                                                            : "MISSING (safe mode)";
        logf("Dear Diary storage ready: %d entries, %d checkpoints, saves root %s%s", int(entries.size()), int(cps.size()),
             srState, pruningDisabled ? ", pruning DISABLED" : "");
        return true;
    }

    std::string poll(const LivePos& live, const CaptureCallback& capture) {
        if (!inited) return "";
        if (live.valid) {
            lastLivePos = live;
            lastLivePosMs = nowMs();
        }
        if (savesRootFound && saveRootBlocked(savesRoot)) {
            savesRootFound = false;
            savesRootStatus = SavesRootStatus::Blocked;
            publishDirty = true;
        }
        std::string toast;
        if (!savesRootFound) {
            const bool cfgChanged = fsx::stamp(diaryDir / "config.ini") != configStamp;
            const bool recheckDue = (savesRootStatus == SavesRootStatus::Ambiguous) || cfgChanged ||
                                    (nowMs() - lastDiscoverMs > 5000);
            if (recheckDue) {
                if (cfgChanged) readConfig();
                if (discoverSavesRoot()) {
                    for (const fs::path& p : fsx::listDir(savesRoot))
                        if (startsWith(fsx::nameOf(p), ".dd_trash_") || startsWith(fsx::nameOf(p), ".dd_move_"))
                            fsx::removeAll(p);
                    needInitialMount = true;
                    publishDirty = true;
                    toast = "Dear Diary: cartella salvataggi confermata \xE2\x80\x94 modalit\xC3\xA0 normale attiva";
                }
            }
        }
        reloadDataIfChanged(false);
        // 1. scan + vault FIRST (P0-1: before any remount triggered below or by the next command)
        for (const ContainerInfo& ci : scanContainers()) {
            if (ci.maxV <= stateOf(ci.cname)) {
                pending.erase(ci.cname);
                continue;
            }
            const uint64_t t = nowMs();
            VerSizes vs;
            bool present = statVersion(ci.vdir, vs);
            PendingVersion& p = pending[ci.cname];
            if (p.vnum != ci.maxV) {
                p = PendingVersion{};
                p.vnum = ci.maxV;
                p.firstSeenMs = t;
                p.boot = !firstPollDone;
                p.sizes = vs;
                continue;
            }
            if (!present || !(p.sizes == vs)) {
                p.sizes = vs;
                p.stableHits = 0;
                continue;
            }
            if (t < p.retryAfterMs) continue;
            ++p.stableHits;
            const bool manifestOk = vs.hasM || t - p.firstSeenMs >= 10000;
            if (p.stableHits < 1 || !manifestOk) continue;
            if (!vs.hasM) logf("%s/v%d: no manifest after 10 s, vaulting 0+1 only", ci.cname.c_str(), ci.maxV);
            VaultResult vr = vaultVersion(ci.cname, ci.maxV, ci.vdir);
            if (!vr.ok) {
                p.stableHits = 0;
                ++p.failures;
                p.retryAfterMs = t + std::min<uint64_t>(30000, 1000ull << std::min(p.failures, 5));
                logf("vault of %s/v%d failed (%d) - state NOT advanced, will retry", ci.cname.c_str(), ci.maxV, p.failures);
                continue;
            }
            const bool boot = p.boot;
            state[ci.cname] = ci.maxV;
            stateDirty = true;
            pending.erase(ci.cname);
            std::string t2 = onVaulted(vr, ci.prefix, boot, &live, &capture, true);
            if (!t2.empty()) toast = t2;
            persist();  // each save is durable before the next one is looked at
        }
        firstPollDone = true;
        // 2. mount points. The initial mount only realigns the slots with the persisted page (no-op when the
        //    disk already matches). Everything else waits until the game leaves the world: the pause menu /
        //    Save-Load screen freezes the UI fiber, so the remount lands before the Save/Load list is
        //    enumerated, and never under a list the player is looking at.
        const bool leftWorld = sawInWorld && prevInWorld && !live.inWorld;
        if (live.inWorld) sawInWorld = true;
        prevInWorld = live.inWorld;
        if (needInitialMount) {
            needInitialMount = needRemount = false;
            mountPage(false);
        } else if (leftWorld && (pageStale || needRemount)) {
            mountPoint("left world");
        }
        persist();
        publish();
        return toast;
    }

    // Brings the 14 vanilla slots in line with the current page if anything changed since the last mount.
    // A save vaulted while the mount runs (P0-1 guard) gets one more pass so the page is complete.
    void mountPoint(const char* why) {
        if (!pageStale && !needRemount) return;
        needRemount = false;
        logf("lazy mount (%s)", why);
        mountPage(false);
        if (pageStale) mountPage(false);
        refreshTotals();
    }
};

// =====================================================================================================
// Public API
// =====================================================================================================
#define DD_OP_BEGIN \
    ExGuard _g(d_->opLock); \
    try {
#define DD_OP_END(fallback)                                   \
    }                                                         \
    catch (const std::exception& ex) {                        \
        logf("%s: exception %s", __func__, ex.what());        \
    }                                                         \
    catch (...) {                                             \
        logf("%s: unknown exception", __func__);              \
    }                                                         \
    return fallback;

Storage::Storage() : d_(new Impl) {}
Storage::~Storage() = default;

bool Storage::init(const fs::path& diaryDir, const fs::path& locationsPath) {
    DD_OP_BEGIN
    return d_->init(diaryDir, locationsPath);
    DD_OP_END(false)
}

void Storage::shutdown() {
    ExGuard g(d_->opLock);
    try {
        if (d_->inited) {
            d_->markResumeSessionCleanExit();
            d_->persist();
        }
        d_->inited = false;
    } catch (...) {
    }
}

std::string Storage::pollNewSaves(const LivePos& livePos, const CaptureCallback& capture) {
    DD_OP_BEGIN
    return d_->poll(livePos, capture);
    DD_OP_END("")
}

void Storage::getSnapshot(std::vector<SaveEntry>& entries, std::vector<CheckpointRec>& checkpoints, ArmedRec& armed,
                          PageState& pageState, MapBounds& mapBounds) const {
    ShGuard g(d_->dataLock);
    entries = d_->pubEntries;
    checkpoints = d_->pubCps;
    armed = d_->pubArmed;
    pageState = d_->pubPage;
    mapBounds = d_->pubBounds;
}

uint64_t Storage::revision() const { return d_->rev.load(); }

std::string Storage::ensurePageMounted() {
    DD_OP_BEGIN
    Impl& d = *d_;
    if (!d.inited) return "";
    d.mountPoint("requested");
    d.persist();
    d.publish();
    return "";
    DD_OP_END("")
}

std::string Storage::nextPage() {
    DD_OP_BEGIN
    Impl& d = *d_;
    int total = Impl::pagesFor(d.loadable().size());
    d.page = (std::min(d.page, total) % total) + 1;
    d.metaDirty = true;
    d.finish("", true, true);
    return "Dear Diary: Pagina " + std::to_string(d.page) + "/" + std::to_string(d.totalPages);
    DD_OP_END("")
}

std::string Storage::prevPage() {
    DD_OP_BEGIN
    Impl& d = *d_;
    int total = Impl::pagesFor(d.loadable().size());
    d.page = d.page <= 1 ? total : std::min(d.page, total) - 1;
    d.metaDirty = true;
    d.finish("", true, true);
    return "Dear Diary: Pagina " + std::to_string(d.page) + "/" + std::to_string(d.totalPages);
    DD_OP_END("")
}

std::string Storage::setPage(int want) {
    DD_OP_BEGIN
    Impl& d = *d_;
    int total = Impl::pagesFor(d.loadable().size());
    d.page = std::max(1, std::min(want, total));
    d.metaDirty = true;
    d.finish("", true, true);
    return "Dear Diary: Pagina " + std::to_string(d.page) + "/" + std::to_string(d.totalPages);
    DD_OP_END("")
}

std::string Storage::setFilter(const std::string& query) {
    DD_OP_BEGIN
    Impl& d = *d_;
    std::string q = sanitizeField(query);  // P2-17: no '|' / line breaks into active_page.txt
    if (cpCount(q) > 120) {
        std::string cut;
        size_t n = 0;
        for (size_t i = 0; i < q.size() && n < 120; ++n) appendUtf8(cut, nextCp(q, i));
        q = cut;
    }
    d.hasSavedFilter = false;  // explicit user choice wins over the context saved by ARM
    d.filterQuery = q;
    d.page = 1;
    d.metaDirty = true;
    d.finish("", true, true);
    return q.empty() ? "Dear Diary: filtro rimosso (" + std::to_string(d.totalMatching) + " salvataggi)"
                     : "Dear Diary: filtro '" + q + "' (" + std::to_string(d.totalMatching) + " trovati)";
    DD_OP_END("")
}

std::string Storage::setStarredOnly(bool on) {
    DD_OP_BEGIN
    Impl& d = *d_;
    d.hasSavedFilter = false;
    d.onlyStarred = on;
    d.page = 1;
    d.metaDirty = true;
    d.finish("", true, true);
    return on ? "Dear Diary: solo preferiti \xE2\x98\x85 (" + std::to_string(d.totalMatching) + ")"
              : std::string("Dear Diary: tutti i salvataggi");
    DD_OP_END("")
}

std::string Storage::setAutosaveKeep(int n) {
    DD_OP_BEGIN
    Impl& d = *d_;
    if (n != 1 && n != 2 && n != 5 && n != 10) return "Dear Diary: valore autosave non valido (1/2/5/10)";
    d.autosaveKeep = n;
    d.metaDirty = true;
    // P2-13: nothing is deleted now; the new limit applies at the next autosave (and goes to trash/).
    return d.finish("Dear Diary: conservati ultimi " + std::to_string(n) + " autosave (dal prossimo autosave)", false, false);
    DD_OP_END("")
}

std::string Storage::toggleStar(const std::string& entryIdOrSlot) {
    DD_OP_BEGIN
    Impl& d = *d_;
    std::string toast;
    std::string id = d.resolveEntryTarget(entryIdOrSlot, toast);
    if (id.empty()) return d.finish(toast, false, false);
    if (d.isStarred(id)) {
        d.starred.erase(id);
        toast = "Dear Diary: stella \xE2\x98\x85 rimossa";
    } else {
        d.starred[id] = true;
        toast = "Dear Diary: salvataggio stellinato \xE2\x98\x85";
    }
    d.metaDirty = d.indexDirty = true;
    return d.finish(toast, d.onlyStarred, d.onlyStarred);
    DD_OP_END("")
}

std::string Storage::setLabel(const std::string& entryIdOrSlot, const std::string& label) {
    DD_OP_BEGIN
    Impl& d = *d_;
    std::string toast;
    std::string id = d.resolveEntryTarget(entryIdOrSlot, toast);
    if (id.empty()) return d.finish(toast.empty() ? "Dear Diary: salvataggio non trovato per l'etichetta" : toast, false, false);
    std::string l = cleanLabel(label);
    if (l.empty()) {
        d.labels.erase(id);
        toast = "Dear Diary: etichetta aggiornata (rimossa)";
    } else {
        d.labels[id] = l;
        toast = "Dear Diary: etichetta aggiornata \xE2\x80\x94 " + l;
    }
    d.metaDirty = d.indexDirty = true;
    bool remount = !d.filterQuery.empty();
    return d.finish(toast, remount, false);
    DD_OP_END("")
}

std::string Storage::tagQuickSave() {
    DD_OP_BEGIN
    uint64_t t = nowMs();
    d_->quickSaveTagMs = t ? t : 1;
    logLine("QuickSave tag armed for next SARC0015 commit");
    return "";
    DD_OP_END("")
}

int Storage::mountSaveForDirectLoad(const std::string& entryId, std::string& outErr) {
    DD_OP_BEGIN
    Impl& d = *d_;
    outErr.clear();
    if (!d.savesRootFound) {
        outErr = d.safeModeGuidance(false);
        return -1;
    }
    if (!isSafeId(entryId)) {
        outErr = "ID salvataggio non valido";
        return -1;
    }
    // 1. Live autosave in SARC0015? Already on disk.
    if (entryId == d.liveSarc15Id()) {
        const fs::path c15 = d.savesRoot / fs::u8path(containerDirName("SARC0015"));
        if (fsx::isDir(c15)) return 15;
    }
    // 2. Already mounted in SARC0000..SARC0013? Reuse without disk I/O.
    for (const auto& kv : d.mounted) {
        if (kv.second != entryId) continue;
        if (!isValidSlotName(kv.first)) continue;
        int n = std::atoi(kv.first.c_str() + 4);
        if (n < 0 || n > 13) continue;
        if (fsx::isDir(d.savesRoot / fs::u8path(containerDirName(kv.first)))) return n;
    }
    // 3. Mount into SARC0000 (keeps SARC0014 free for direct manual saves).
    if (!d.isVaultOk(entryId)) {
        outErr = "Salvataggio mancante o corrotto nel Vault";
        return -1;
    }
    const std::string targetSlot = "SARC0000";
    const std::string cname = containerDirName(targetSlot);
    const fs::path cdir = d.savesRoot / fs::u8path(cname);
    if (fsx::isDir(cdir)) {
        if (!d.safeRemoveContainer(cdir, cname, targetSlot)) {
            outErr = "Impossibile liberare lo slot 0 (salvataggio non ancora nel Vault)";
            return -1;
        }
        d.mounted.erase(targetSlot);
    }
    if (!d.mountOne(targetSlot, entryId)) {
        outErr = "Errore nel montaggio del salvataggio su slot 0";
        return -1;
    }
    d.mounted[targetSlot] = entryId;
    d.metaDirty = true;
    d.finish("", false, false);
    logLine("Direct load: mounted " + entryId + " -> " + targetSlot);
    return 0;
    DD_OP_END(-1)
}

std::string Storage::deleteEntry(const std::string& entryId, bool* outOk) {
    if (outOk) *outOk = false;
    DD_OP_BEGIN
    Impl& d = *d_;
    if (!isSafeId(entryId)) return d.finish("Dear Diary: ID salvataggio non valido", false, false);
    const SaveEntry* ep = d.findEntry(entryId);
    if (!ep) return d.finish("Dear Diary: salvataggio non trovato", false, false);
    if (d.armed.active && d.armed.baseSaveId == entryId)
        return d.finish("Dear Diary: protetto (base del Savegame+ armato)", false, false);
    for (const CpItem& c : d.cps) {
        if (c.r.baseSaveId == entryId)
            return d.finish("Dear Diary: protetto (base di un Savegame+)", false, false);
    }
    const SaveEntry copy = *ep;
    if (!d.moveToTrash(copy))
        return d.finish("Dear Diary: impossibile spostare nel cestino", false, false);
    d.entries.erase(std::remove_if(d.entries.begin(), d.entries.end(),
                                   [&](const SaveEntry& e) { return e.id == entryId; }),
                    d.entries.end());
    d.starred.erase(entryId);
    d.labels.erase(entryId);
    d.kinds.erase(entryId);
    bool wasMounted = false;
    for (auto it = d.mounted.begin(); it != d.mounted.end();) {
        if (it->second == entryId) {
            wasMounted = true;
            it = d.mounted.erase(it);
        } else {
            ++it;
        }
    }
    d.metaDirty = d.indexDirty = true;
    if (outOk) *outOk = true;
    logf("DELETE_ENTRY %s (moved to trash, wasMounted=%d)", entryId.c_str(), int(wasMounted));
    return d.finish("Dear Diary: spostato nel cestino (72h)", wasMounted, false);
    DD_OP_END("")
}

std::string Storage::recordCheckpoint(const CheckpointInput& in, const LivePos& livePos, const CaptureCallback& capture) {
    DD_OP_BEGIN
    Impl& d = *d_;
    if (in.checkpointHash == 0 || in.missionScript == 0) return "";
    const std::string mhex = hex8(in.missionScript), chex = hex8(in.checkpointHash);
    // P2-29: the save actually loaded (DLL hint) wins; else the newest vault save (daemon behaviour).
    const SaveEntry* base = nullptr;
    if (!in.baseSaveIdHint.empty()) {
        const SaveEntry* h = d.findEntry(in.baseSaveIdHint);
        if (h && d.isVaultOk(h->id)) base = h;
    }
    if (!base)
        for (const SaveEntry& e : d.entries)
            if (d.inferKind(e) != "snapshot" && d.isVaultOk(e.id)) {
                base = &e;
                break;
            }
    const std::string baseId = base ? base->id : "";
    if (const CatCp* un = d.unplayableCp(in.missionScript, in.checkpointHash)) {
        // the end / passed / failed stage of the mission: no spawn to restart from, so no record at all
        logf("CHECKPOINT %s/%s not recorded: unplayable stage '%s' (%s)", mhex.c_str(), chex.c_str(), un->name.c_str(),
             un->unplayable.c_str());
        return "";
    }
    CpInfo info = d.resolveCheckpointInfo(mhex, chex, in.ord, in.scene);

    CpItem item;
    CheckpointRec& c = item.r;
    const int64_t now = unixNow();
    c.id = fmtTime(now, "%Y%m%d_%H%M%S") + "_CP_" + mhex + "_" + chex;
    c.timestamp = fmtTime(now, "%Y-%m-%d %H:%M");
    c.missionScript = in.missionScript;
    c.checkpointHash = in.checkpointHash;
    c.ord = info.ord;
    c.scene = sanitizeField(info.scene);
    c.cpName = info.cpName;
    c.cpTotal = info.cpTotal;
    c.missionEn = info.missionEn;
    c.category = info.category;
    c.baseSaveId = baseId;
    c.missionName = info.missionName;
    c.pct = base ? base->pct : "";
    // trigger: ASI value -> catalog mission trigger -> base save position
    if (in.hasTrigger && std::isfinite(in.trigger.x) && std::isfinite(in.trigger.y)) {
        c.hasTrigger = true;
        c.triggerPos = in.trigger;
        c.triggerHeading = in.triggerHeading;
    } else if (info.hasTrigger) {
        c.hasTrigger = true;
        c.triggerPos = Vec3{float(info.tx), float(info.ty), float(info.tz)};
        c.triggerHeading = float(info.th);
    } else if (base && base->hasPos) {
        c.hasTrigger = true;
        c.triggerPos = base->pos;
        c.triggerHeading = base->heading;
    }
    if (livePos.valid) {
        c.hasPos = true;
        c.pos = livePos.pos;
        c.heading = livePos.heading;
        c.inVehicle = livePos.inVehicle;
        c.clockStr = sanitizeField(livePos.clock);
        d.nearestLocation(livePos.pos.x, livePos.pos.y, c.region, c.district, c.place, c.distStr);
    }
    c.launchMode = lowerUtf8(trim(in.launchMode));
    c.replayId = in.replayId ? in.replayId : info.replayId;
    if (capture) {
        try {
            c.shotRel = sanitizeField(capture(c.id, ShotKind::Checkpoint, livePos));
        } catch (...) {
            logf("capture callback threw for %s", c.id.c_str());
        }
    }
    if (c.shotRel.empty() && base) c.shotRel = base->shotRel;

    bool prevStar = false, prevManual = in.manualQs;
    std::vector<CpItem> kept;
    std::vector<std::pair<std::string, std::string>> oldShots;
    for (CpItem& old : d.cps) {
        if (old.r.missionScript == c.missionScript && old.r.checkpointHash == c.checkpointHash && old.r.baseSaveId == baseId) {
            prevStar = prevStar || old.r.starred;
            prevManual = prevManual || old.r.manualQs;
            if (old.r.id != c.id && old.r.shotRel != c.shotRel) oldShots.push_back({old.r.id, old.r.shotRel});
            if (c.launchMode.empty()) c.launchMode = old.r.launchMode;
            continue;
        }
        kept.push_back(std::move(old));
    }
    c.starred = prevStar;
    c.manualQs = prevManual;
    kept.insert(kept.begin(), std::move(item));
    d.cps.swap(kept);
    for (const auto& os : oldShots) d.deleteShotsIfUnused(os.first, os.second);
    d.pruneCheckpoints();
    d.metaDirty = d.pageFilesDirty = true;

    const CheckpointRec& r = d.cps.front().r;
    std::string ordLbl = std::to_string(r.ord) + (r.cpTotal ? "/" + std::to_string(r.cpTotal) : "");
    std::string cpLbl = !r.cpName.empty() ? " \xC2\xB7 " + r.cpName : " [" + chex + "]";
    std::string where = r.place.empty() ? "" : " @ " + r.place;
    std::string toast = in.manualQs ? "Dear Diary: Checkpoint #" + ordLbl + " salvato \xE2\x80\x94 " + r.missionName + cpLbl + where
                                    : "Dear Diary: Auto-Checkpoint #" + ordLbl + " \xE2\x80\x94 " + r.missionName + cpLbl;
    logf("CHECKPOINT %s (base=%s, scene='%s')", r.id.c_str(), baseId.c_str(), r.scene.c_str());
    return d.finish(toast, false, false);
    DD_OP_END("")
}

std::string Storage::armCheckpoint(const std::string& cpIdOrLatest, const std::string& launchModeOverride,
                                   bool createBackup) {
    DD_OP_BEGIN
    Impl& d = *d_;
    CpItem* it = d.findCheckpoint(cpIdOrLatest);
    if (!it) return d.finish("Dear Diary: nessun checkpoint registrato da ripristinare", false, false);
    if (const CatCp* un = d.unplayableCp(it->r.missionScript, it->r.checkpointHash)) {
        logf("ARM %s refused: unplayable stage '%s' (%s)", it->r.id.c_str(), un->name.c_str(), un->unplayable.c_str());
        return d.finish("Dear Diary: checkpoint non giocabile (" + (un->name.empty() ? un->unplayable : un->name) + ")",
                        false, false);
    }
    CheckpointRec c = it->r;
    if (createBackup && d.savesRootFound) {
        const std::string mode = lowerUtf8(trim(!launchModeOverride.empty() ? launchModeOverride : c.launchMode));
        const std::string reason = (mode == "replay") ? "replay" : "savegame_plus";
        std::string backupId, backupErr;
        if (!d.createSafetyBackupImpl(reason, Impl::checkpointLabel(c), backupId, backupErr, kSafetyBackupMaxKeep)) {
            logf("ARM %s refused: safety backup failed (%s)", c.id.c_str(), backupErr.c_str());
            return d.finish("Dear Diary: ripresa annullata \xE2\x80\x94 copia di sicurezza fallita (" + backupErr + ")",
                            false, false);
        }
    }
    std::string slot = d.mountBaseForCheckpoint(c);
    d.armFrom(c, slot, launchModeOverride);
    d.pageFilesDirty = d.publishDirty = true;
    logf("ARMED %s (base=%s, slot=%s, mode=%s, replay=%08X)", c.id.c_str(), c.baseSaveId.c_str(), slot.c_str(),
         d.armed.launchMode.c_str(), d.armed.replayId);
    const std::string actionHint = (d.armed.launchMode == "replay")
        ? " — Avvio Replay nativo..."
        : ("! Carica " + Impl::slotHuman(slot));
    return d.finish("Dear Diary: \xE2\x96\xB6 " + Impl::checkpointLabel(c) + " armato" + actionHint, false, false);
    DD_OP_END("")
}

std::vector<CatalogMissionItem> Storage::getCatalogMissions() const {
    ExGuard _g(d_->opLock);
    try {
        return d_->buildCatalogView();
    } catch (const std::exception& ex) {
        logf("%s: exception %s", __func__, ex.what());
    } catch (...) {
        logf("%s: unknown exception", __func__);
    }
    return {};
}

std::string Storage::armCatalogMission(uint32_t missionScript, uint32_t cpHash, int ord, bool storyResume,
                                       uint8_t charChoice, uint8_t loadoutPreset) {
    DD_OP_BEGIN
    Impl& d = *d_;
    std::string toast = d.armCatalog(missionScript, cpHash, ord, storyResume, charChoice, loadoutPreset);
    return d.finish(toast, false, false);
    DD_OP_END("")
}

std::string Storage::cycleSlotCheckpoint(const std::string& slotCode) {
    DD_OP_BEGIN
    Impl& d = *d_;
    const std::string code = upperAscii(trim(slotCode));
    if (!isValidSlotName(code)) return d.finish("Dear Diary: slot non valido", false, false);
    std::string slotEid;
    if (code == "SARC0015") slotEid = d.liveSarc15Id();
    else if (auto m = d.mounted.find(code); m != d.mounted.end()) slotEid = m->second;  // P1-2: no fallback
    if (slotEid.empty()) return d.finish("Dear Diary: slot vuoto (" + Impl::slotHuman(code) + ")", false, false);
    std::vector<const CpItem*> matching;
    for (const CpItem& c : d.cps)
        if (c.r.baseSaveId == slotEid && !d.isUnplayableRec(c.r)) matching.push_back(&c);
    if (matching.empty())
        return d.finish("Dear Diary: nessun checkpoint associato a " + Impl::slotHuman(code), false, false);
    const CpItem* pick = nullptr;
    size_t cur = matching.size();
    for (size_t i = 0; i < matching.size(); ++i)
        if (d.armed.active && matching[i]->r.id == d.armed.id) cur = i;
    if (cur == matching.size()) pick = matching[0];
    else if (cur + 1 < matching.size()) pick = matching[cur + 1];
    d.publishDirty = true;
    if (!pick) {
        d.disarm();
        bool remount = d.restoreFilter();
        logLine("DISARMED checkpoint via Load screen F6 cycle");
        return d.finish("Dear Diary: checkpoint disarmato", remount, remount);
    }
    CheckpointRec c = pick->r;
    if (d.savesRootFound) {
        std::string backupId, backupErr;
        if (!d.createSafetyBackupImpl("savegame_plus", Impl::checkpointLabel(c), backupId, backupErr,
                                      kSafetyBackupMaxKeep)) {
            logf("ARM via Load screen F6 refused: safety backup failed (%s)", backupErr.c_str());
            return d.finish("Dear Diary: ripresa annullata \xE2\x80\x94 copia di sicurezza fallita (" + backupErr + ")",
                            false, false);
        }
    }
    d.armFrom(c, code, "");
    std::string toast = "Dear Diary: \xE2\x96\xB6 " + Impl::checkpointLabel(c) + " armato su " + Impl::slotHuman(code);
    logf("ARMED via Load screen F6: %s", c.id.c_str());
    return d.finish(toast, false, false);
    DD_OP_END("")
}

std::string Storage::disarmCheckpoint() {
    DD_OP_BEGIN
    Impl& d = *d_;
    d.disarm();
    bool remount = d.restoreFilter();
    d.publishDirty = true;
    logLine("Checkpoint disarmed by user");
    return d.finish("Dear Diary: checkpoint disarmato", remount, remount);
    DD_OP_END("")
}

std::string Storage::consumeCheckpoint(const std::string& cpId) {
    DD_OP_BEGIN
    Impl& d = *d_;
    const std::string id = trim(cpId);
    if (!d.armed.active) return "";
    if (id.empty() || id != d.armed.id) {  // P2-14: never consume a checkpoint armed in the meantime
        logf("CHECKPOINT_CONSUMED for '%s' ignored: armed is '%s'", id.c_str(), d.armed.id.c_str());
        return "";
    }
    d.disarm();
    bool remount = d.restoreFilter();
    d.publishDirty = d.pageFilesDirty = true;
    logf("Checkpoint restore consumed in game (%s)", id.c_str());
    return d.finish("", remount, remount);
    DD_OP_END("")
}

std::string Storage::toggleStarCheckpoint(const std::string& cpId) {
    DD_OP_BEGIN
    Impl& d = *d_;
    CpItem* it = d.findCheckpoint(cpId);
    if (!it) return d.finish("Dear Diary: checkpoint non trovato", false, false);
    it->r.starred = !it->r.starred;
    d.metaDirty = d.pageFilesDirty = true;
    std::string lbl = Impl::checkpointLabel(it->r);
    return d.finish(it->r.starred ? "Dear Diary: checkpoint \xE2\x98\x85 " + lbl + " (protetto)"
                                  : "Dear Diary: stella \xE2\x98\x85 rimossa da " + lbl,
                    false, false);
    DD_OP_END("")
}

std::string Storage::deleteCheckpoint(const std::string& cpId) {
    DD_OP_BEGIN
    Impl& d = *d_;
    CpItem* it = d.findCheckpoint(cpId);
    if (!it) return d.finish("Dear Diary: checkpoint non trovato", false, false);
    CheckpointRec c = it->r;
    d.cps.erase(d.cps.begin() + (it - d.cps.data()));
    d.deleteShotsIfUnused(c.id, c.shotRel);
    bool wasArmed = d.armed.active && d.armed.id == c.id;
    bool remount = false;
    if (wasArmed) {
        d.disarm();
        remount = d.restoreFilter();
    }
    d.metaDirty = d.pageFilesDirty = true;
    logf("DELETE_CHECKPOINT %s (armed=%d)", c.id.c_str(), int(wasArmed));
    return d.finish("Dear Diary: checkpoint eliminato \xE2\x80\x94 " + Impl::checkpointLabel(c) + (wasArmed ? " (disarmato)" : ""),
                    remount, remount);
    DD_OP_END("")
}

std::string Storage::recordManualSnapshot(const LivePos& livePos, const CaptureCallback& capture) {
    DD_OP_BEGIN
    Impl& d = *d_;
    const int64_t now = unixNow();
    SaveEntry e;
    e.id = fmtTime(now, "%Y%m%d_%H%M%S") + "_SNAP";
    if (d.findEntry(e.id)) return "";
    e.timestamp = fmtTime(now, "%Y-%m-%d %H:%M");
    e.slot = "SNAP";
    e.ver = "-";
    e.mission = "Snapshot manuale";
    e.kind = "snapshot";
    if (livePos.valid) d.setEntryPos(e, livePos);
    if (capture) {
        try {
            e.shotRel = sanitizeField(capture(e.id, ShotKind::Snapshot, livePos));
        } catch (...) {
            logf("capture callback threw for %s", e.id.c_str());
        }
    }
    d.kinds[e.id] = "snapshot";
    d.refreshDerived(e);
    d.entries.push_back(e);
    d.sortEntries();
    d.metaDirty = d.indexDirty = true;
    std::string where = e.place.empty() ? "" : " @ " + e.place + " (" + e.district + ")";
    logf("MANUAL SNAPSHOT %s (shot=%s)", e.id.c_str(), e.shotRel.c_str());
    return d.finish("Dear Diary: Snapshot" + where, false, false);
    DD_OP_END("")
}

fs::path Storage::savesRoot() const {
    ShGuard g(d_->dataLock);
    return fs::u8path(d_->pubPage.savesRootUtf8);
}

bool Storage::savesRootFound() const {
    ShGuard g(d_->dataLock);
    return d_->pubPage.savesRootFound;
}

SavesRootStatus Storage::savesRootStatus() const {
    ShGuard g(d_->dataLock);
    return d_->pubPage.savesRootStatus;
}

bool Storage::rediscoverSavesRoot() {
    DD_OP_BEGIN
    Impl& d = *d_;
    if (!d.inited) return false;
    d.readConfig();
    const bool wasFound = d.savesRootFound;
    const bool ok = d.discoverSavesRoot();
    if (!wasFound && ok) {
        for (const fs::path& p : fsx::listDir(d.savesRoot))
            if (startsWith(fsx::nameOf(p), ".dd_trash_") || startsWith(fsx::nameOf(p), ".dd_move_"))
                fsx::removeAll(p);
        d.needInitialMount = true;
    }
    d.publishDirty = true;
    d.publish();
    return ok;
    DD_OP_END(false)
}

bool Storage::createSafetyBackup(const std::string& reason, const std::string& label, std::string& outBackupId,
                                 std::string& outErr, int maxKeep) {
    DD_OP_BEGIN
    Impl& d = *d_;
    const bool ok = d.createSafetyBackupImpl(reason, label, outBackupId, outErr, maxKeep);
    d.publish();
    return ok;
    DD_OP_END(false)
}

std::vector<SafetyBackupInfo> Storage::listSafetyBackups(bool verifyIntegrity) const {
    ExGuard _g(d_->opLock);
    try {
        return d_->listSafetyBackupsImpl(verifyIntegrity);
    } catch (const std::exception& ex) {
        logf("%s: exception %s", __func__, ex.what());
    } catch (...) {
        logf("%s: unknown exception", __func__);
    }
    return {};
}

bool Storage::restoreSafetyBackup(const std::string& backupId, std::string& outErr, std::string* outRestoredId) {
    DD_OP_BEGIN
    Impl& d = *d_;
    return d.restoreSafetyBackupImpl(backupId, outErr, outRestoredId);
    DD_OP_END(false)
}

void Storage::dismissCrashRecovery() {
    ExGuard g(d_->opLock);
    try {
        d_->crashRecoveryPending = false;
        d_->crashRecoveryBackupId.clear();
        d_->crashRecoveryReason.clear();
        d_->crashRecoveryLabel.clear();
        d_->markResumeSessionCleanExit();
        d_->publishDirty = true;
        d_->publish();
    } catch (...) {
    }
}

}  // namespace deardiary_storage
