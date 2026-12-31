// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 githmagl - Dear Diary, https://github.com/githmagl/dear-diary (additional terms: NOTICE.md)
// Dear Diary v3.0 - in-process screenshot capture. See include/dear_diary_capture.h.
#include "dear_diary_capture.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <algorithm>
namespace Gdiplus {
using std::max;
using std::min;
}  // namespace Gdiplus
#include <objidl.h>
#include <gdiplus.h>
// D3D12 / DXGI: headers only. Nothing is imported: D3D12CreateDevice / CreateDXGIFactory1 come from
// GetProcAddress, everything else is COM vtables, IIDs come from __uuidof (no d3d12.lib / dxgi.lib / dxguid.lib).
#include <d3d12.h>
#include <dxgi1_4.h>
#else
#include <pthread.h>
#endif
#include "dear_diary_platform.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <cwctype>
#include <map>
#include <memory>

namespace deardiary_capture {

namespace {

// ---------------------------------------------------------------- lock (SRWLOCK / pthread mutex)
class Lock {
public:
#ifdef _WIN32
    void lock() { AcquireSRWLockExclusive(&l_); }
    void unlock() { ReleaseSRWLockExclusive(&l_); }

private:
    SRWLOCK l_ = SRWLOCK_INIT;
#else
    void lock() { pthread_mutex_lock(&m_); }
    void unlock() { pthread_mutex_unlock(&m_); }

private:
    pthread_mutex_t m_ = PTHREAD_MUTEX_INITIALIZER;
#endif
};
struct Guard {
    explicit Guard(Lock& l) : l_(l) { l_.lock(); }
    ~Guard() { l_.unlock(); }
    Lock& l_;
};

std::atomic<void (*)(const char*)> g_logSink{nullptr};

[[maybe_unused]] void logLine(const char* s) {
#ifdef _WIN32
    char buf[512];
    std::snprintf(buf, sizeof buf, "[capture] %s\n", s);
    OutputDebugStringA(buf);
#endif
    if (auto sink = g_logSink.load(std::memory_order_acquire)) {
        char line[512];
        std::snprintf(line, sizeof line, "capture: %s", s);
        sink(line);
    }
}

#if defined(__GNUC__)
#define DD_PRINTF_FMT __attribute__((format(printf, 1, 2)))
#else
#define DD_PRINTF_FMT
#endif
[[maybe_unused]] DD_PRINTF_FMT void logFmt(const char* fmt, ...) {
    char buf[448];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    logLine(buf);
}

struct LiveState {
    Frame live;
    bool hasLive = false;
    uint64_t liveAt = 0;
    float lpx = 0.f, lpy = 0.f;
    bool wasInWorld = false;  // previous updateLiveFrameIfDue() tick was in world (edge detector)
    bool haveWorldPos = false;
    float wpx = 0.f, wpy = 0.f;  // last finite in-world position (the pre-pause frame is tagged with it)
    // D3D12 pre-pause snapshots (real monotonic ms, the same clock as the Present hook's timestamps)
    uint64_t worldSinceReal = 0;   // start of the current in-world stretch
    uint64_t lastInWorldReal = 0;  // last tick that saw "in world"
    uint64_t lastPrearmReal = 0;   // last GPU snapshot request
};

// Unsupported: the D3D12 path cannot serve this swapchain/format -> the caller falls back to the screen BitBlt.
enum class GrabStatus { Ok, NoWindow, NotForeground, OverlayVisible, Failed, Black, Unsupported };

Lock g_cacheLock;    // protects g_live
Lock g_captureLock;  // serializes window grabs + GDI+ encodes
LiveState g_live;
std::atomic<bool> g_shutdown{false};
std::atomic<bool> g_loggedBlack{false};

std::function<bool(Frame&)> g_testSource;
std::function<uint64_t()> g_testClock;
std::function<bool(const Frame&, const std::wstring&, int)> g_testEncoder;

#ifdef _WIN32
ULONG_PTR g_gdipToken = 0;
bool g_gdipStarted = false;
CLSID g_jpegClsid{};
bool g_haveJpegClsid = false;
#endif

// Real monotonic clock (D3D12 snapshot timestamps); clockMs() below can be replaced by the tests.
uint64_t realMs() {
#ifdef _WIN32
    return GetTickCount64();
#else
    return uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now().time_since_epoch())
                        .count());
#endif
}

uint64_t clockMs() {
    if (g_testClock) return g_testClock();
#ifdef _WIN32
    return GetTickCount64();
#else
    return uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now().time_since_epoch())
                        .count());
#endif
}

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

void freeFrame(Frame& f) {
    std::vector<uint8_t>().swap(f.bgra);
    f.w = f.h = 0;
}

bool isSafeName(const std::string& id) {
    if (id.empty() || id.size() > 128 || id[0] == '.' || id.find("..") != std::string::npos) return false;
    for (char c : id) {
        bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-' ||
                  c == '.';
        if (!ok) return false;
    }
    return true;
}

// ---------------------------------------------------------------- resampling (separable, weight tables)
struct Tap {
    int idx;
    float w;
};

// For each destination index: [begin, end) range into `taps`.
void buildTaps(int srcLen, int dstLen, int srcOffset, std::vector<Tap>& taps, std::vector<int>& start) {
    taps.clear();
    start.assign(size_t(dstLen) + 1, 0);
    const double scale = double(srcLen) / double(dstLen);
    for (int d = 0; d < dstLen; ++d) {
        start[size_t(d)] = int(taps.size());
        if (scale >= 1.0) {  // area average
            const double s0 = d * scale, s1 = (d + 1) * scale;
            int i0 = int(std::floor(s0)), i1 = int(std::ceil(s1));
            for (int i = i0; i < i1; ++i) {
                double ov = std::min(double(i + 1), s1) - std::max(double(i), s0);
                if (ov <= 0) continue;
                int ii = std::min(std::max(i, 0), srcLen - 1);
                taps.push_back(Tap{ii + srcOffset, float(ov / scale)});
            }
        } else {  // bilinear upscale
            double c = (d + 0.5) * scale - 0.5;
            int i0 = int(std::floor(c));
            double f = c - i0;
            int a = std::min(std::max(i0, 0), srcLen - 1), b = std::min(std::max(i0 + 1, 0), srcLen - 1);
            taps.push_back(Tap{a + srcOffset, float(1.0 - f)});
            taps.push_back(Tap{b + srcOffset, float(f)});
        }
    }
    start[size_t(dstLen)] = int(taps.size());
}

inline uint8_t clamp8(float v) { return uint8_t(v <= 0.f ? 0 : v >= 255.f ? 255 : int(v + 0.5f)); }

// Quick check on the raw grab (sparse grid): black / single-colour frames (a compositor that does not expose
// the game's swapchain to screen reads, e.g. pure Wayland without Xwayland compositing). meanOut = mean luma.
[[maybe_unused]] bool looksUniform(const Frame& f, double* meanOut = nullptr) {
    if (meanOut) *meanOut = 0.0;
    if (f.empty()) return true;
    double sum[3] = {0, 0, 0}, sq[3] = {0, 0, 0};
    int n = 0;
    for (int gy = 0; gy < 36; ++gy)
        for (int gx = 0; gx < 64; ++gx) {
            int x = (gx * 2 + 1) * f.w / 128, y = (gy * 2 + 1) * f.h / 72;
            const uint8_t* p = &f.bgra[(size_t(y) * size_t(f.w) + size_t(x)) * 4];
            for (int c = 0; c < 3; ++c) {
                sum[c] += p[c];
                sq[c] += double(p[c]) * p[c];
            }
            ++n;
        }
    double maxStd = 0;
    for (int c = 0; c < 3; ++c) {
        double m = sum[c] / n;
        maxStd = std::max(maxStd, std::sqrt(std::max(0.0, sq[c] / n - m * m)));
    }
    if (meanOut) *meanOut = (sum[2] * 0.299 + sum[1] * 0.587 + sum[0] * 0.114) / n;
    return maxStd < 3.0;
}

#ifdef _WIN32
// ---------------------------------------------------------------- Win32 grab
struct FindCtx {
    DWORD pid;
    HWND best;
    LONG bestArea;
};

BOOL CALLBACK enumGameWin(HWND h, LPARAM lp) {
    auto* ctx = reinterpret_cast<FindCtx*>(lp);
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    if (pid != ctx->pid) return TRUE;
    if (!IsWindowVisible(h) || IsIconic(h)) return TRUE;
    LONG_PTR ex = GetWindowLongPtrW(h, GWL_EXSTYLE);
    if (ex & WS_EX_LAYERED) return TRUE;  // ViceHook's / our own overlay
    RECT rc{};
    if (!GetClientRect(h, &rc)) return TRUE;
    LONG w = rc.right - rc.left, hh = rc.bottom - rc.top;
    if (w < 640 || hh < 360) return TRUE;
    if (w * hh > ctx->bestArea) {
        ctx->bestArea = w * hh;
        ctx->best = h;
    }
    return TRUE;
}

HWND findGameWindow() {
    FindCtx ctx{GetCurrentProcessId(), nullptr, 0};
    EnumWindows(enumGameWin, reinterpret_cast<LPARAM>(&ctx));
    return ctx.best;
}

// Our own S/L card (dear_diary_overlay.cpp, class KeroseneSaveDiaryOverlay) is a separate layered window: a
// screen read would bake it into the shot, so the grab is skipped while it is shown over the game.
BOOL CALLBACK enumOwnOverlay(HWND h, LPARAM lp) {
    auto* gameRc = reinterpret_cast<RECT*>(lp);
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    if (pid != GetCurrentProcessId() || !IsWindowVisible(h)) return TRUE;
    wchar_t cls[64] = {};
    if (!GetClassNameW(h, cls, 64) || wcscmp(cls, L"KeroseneSaveDiaryOverlay") != 0) return TRUE;
    RECT wr{}, ix{};
    if (GetWindowRect(h, &wr) && IntersectRect(&ix, &wr, gameRc)) {
        gameRc->left = gameRc->right = 0;  // signal "covered"
        return FALSE;
    }
    return TRUE;
}

// Zero-flash grab: BitBlt of the game's client rectangle from the SCREEN DC (GetDC(nullptr)). It only reads
// what the compositor / desktop already shows: no GetDC(hwnd), no PrintWindow, no WM_PRINT / WM_PAINT /
// WM_ERASEBKGND is ever sent to the game window (PrintWindow on the D3D12 window was the periodic white
// flash). No CAPTUREBLT either (it makes the mouse cursor flicker on Windows).
GrabStatus grabScreenRect(HWND hwnd, Frame& out) {
    // Only when the game owns the foreground: otherwise the rectangle shows another app (and its content).
    HWND fg = GetForegroundWindow();
    DWORD fgPid = 0;
    if (fg) GetWindowThreadProcessId(fg, &fgPid);
    if (!fg || fgPid != GetCurrentProcessId()) return GrabStatus::NotForeground;
    RECT rc{};
    if (!GetClientRect(hwnd, &rc)) return GrabStatus::Failed;
    const int w = rc.right - rc.left, h = rc.bottom - rc.top;
    if (w < 64 || h < 64) return GrabStatus::Failed;
    POINT pt{0, 0};
    if (!ClientToScreen(hwnd, &pt)) return GrabStatus::Failed;
    RECT screenRc{pt.x, pt.y, pt.x + w, pt.y + h};
    EnumWindows(enumOwnOverlay, reinterpret_cast<LPARAM>(&screenRc));
    if (screenRc.right == screenRc.left) return GrabStatus::OverlayVisible;

    HDC screen = GetDC(nullptr);
    if (!screen) return GrabStatus::Failed;
    HDC mem = CreateCompatibleDC(screen);
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;  // top-down
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP dib = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    bool ok = false;
    if (mem && dib && bits) {
        HGDIOBJ old = SelectObject(mem, dib);
        ok = BitBlt(mem, 0, 0, w, h, screen, pt.x, pt.y, SRCCOPY) != 0;
        GdiFlush();
        if (ok) {
            out.w = w;
            out.h = h;
            const uint8_t* b = static_cast<const uint8_t*>(bits);
            out.bgra.assign(b, b + size_t(w) * size_t(h) * 4);
        }
        SelectObject(mem, old);
    }
    if (dib) DeleteObject(dib);
    if (mem) DeleteDC(mem);
    ReleaseDC(nullptr, screen);
    return ok ? GrabStatus::Ok : GrabStatus::Failed;
}

bool ensureGdiplus() {
    if (g_gdipStarted) return true;
    Gdiplus::GdiplusStartupInput in;
    if (Gdiplus::GdiplusStartup(&g_gdipToken, &in, nullptr) != Gdiplus::Ok) return false;
    g_gdipStarted = true;
    UINT num = 0, size = 0;
    if (Gdiplus::GetImageEncodersSize(&num, &size) == Gdiplus::Ok && size) {
        std::vector<uint8_t> buf(size);
        auto* info = reinterpret_cast<Gdiplus::ImageCodecInfo*>(buf.data());
        if (Gdiplus::GetImageEncoders(num, size, info) == Gdiplus::Ok)
            for (UINT i = 0; i < num; ++i)
                if (info[i].MimeType && wcscmp(info[i].MimeType, L"image/jpeg") == 0) {
                    g_jpegClsid = info[i].Clsid;
                    g_haveJpegClsid = true;
                    break;
                }
    }
    if (!g_haveJpegClsid) logLine("GDI+ JPEG encoder not found");
    return true;
}

bool encodeJpegGdiplus(const Frame& f, const std::wstring& path, int quality) {
    if (f.empty() || !ensureGdiplus() || !g_haveJpegClsid) return false;
    // EncoderQuality {1d5be4b5-fa4a-452d-9cdd-5db35105e7eb} (own copy: no uuid/gdiplus GUID import needed)
    static const GUID kEncoderQuality = {0x1d5be4b5, 0xfa4a, 0x452d, {0x9c, 0xdd, 0x5d, 0xb3, 0x51, 0x05, 0xe7, 0xeb}};
    const std::wstring tmp = path + L".ddtmp";
    bool ok = false;
    {
        Gdiplus::Bitmap bmp(f.w, f.h, f.w * 4, PixelFormat32bppRGB, const_cast<BYTE*>(f.bgra.data()));
        if (bmp.GetLastStatus() == Gdiplus::Ok) {
            ULONG q = ULONG(quality);
            Gdiplus::EncoderParameters ep;
            ep.Count = 1;
            ep.Parameter[0].Guid = kEncoderQuality;
            ep.Parameter[0].Type = Gdiplus::EncoderParameterValueTypeLong;
            ep.Parameter[0].NumberOfValues = 1;
            ep.Parameter[0].Value = &q;
            ok = bmp.Save(tmp.c_str(), &g_jpegClsid, &ep) == Gdiplus::Ok;
        }
    }
    if (!ok) {
        DeleteFileW(tmp.c_str());
        return false;
    }
    if (!MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(tmp.c_str());
        return false;
    }
    return true;
}
#endif

bool encodeJpeg(const Frame& f, const std::wstring& path, int quality) {
    if (g_testEncoder) return g_testEncoder(f, path, quality);
#ifdef _WIN32
    return encodeJpegGdiplus(f, path, quality);
#elif defined(DEARDIARY_PENGVIN)
    return !f.empty() && ddp::writeJpeg(path, f.bgra.data(), f.w, f.h, quality);
#else
    (void)f, (void)path, (void)quality;
    return false;
#endif
}

void ensureDir(const std::wstring& dir) {
#ifdef _WIN32
    CreateDirectoryW(dir.c_str(), nullptr);
#elif defined(DEARDIARY_PENGVIN)
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
#else
    (void)dir;
#endif
}

#ifdef _WIN32
// =====================================================================================================
// D3D12 Present backbuffer readback (see the header). Three parties:
//  * Present hook (game render thread): when g_wantSnapshot is set, TRY-locks g_d3dLock (never waits) and
//    records backbuffer -> VRAM snapshot slot on the swapchain's own queue + Signal(ps.fence). GPU only.
//  * Worker (g_captureLock held): requests snapshots, records snapshot -> READBACK buffer on the same queue
//    under g_d3dLock (CPU order == GPU order, so a later Present overwrite cannot race the read), then waits on
//    its own fence outside the lock, Map()s and converts.
//  * shutdown(): unpatch, drain hook calls, wait both fences (bounded), release (or deliberately leak what the
//    GPU may still touch).
// =====================================================================================================
namespace dx {

constexpr int kSlotPresent = 8, kSlotResizeBuffers = 13, kSlotPresent1 = 22, kSlotSetColorSpace1 = 38,
              kSlotResizeBuffers1 = 39, kSlotExecuteCommandLists = 10;  // verified against the SDK vtbl structs
constexpr uint32_t kFreshWaitMs = 350;       // on-demand: wait this long for the next Present
constexpr uint32_t kReadbackTimeoutMs = 250;  // worker wait on the copy fence
constexpr uint32_t kPresentIdleMs = 2000;     // no Present for this long -> path "not active" (BitBlt fallback)
constexpr uint32_t kUnusableMs = 30000;       // after an unsupported swapchain / repeated timeouts
constexpr int kMaxInstallFailures = 4;

using PresentFn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT);
using Present1Fn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain1*, UINT, UINT, const DXGI_PRESENT_PARAMETERS*);
using ResizeBuffersFn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT, UINT, DXGI_FORMAT, UINT);
using ResizeBuffers1Fn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain3*, UINT, UINT, UINT, DXGI_FORMAT, UINT,
                                                     const UINT*, IUnknown* const*);
using SetColorSpace1Fn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain3*, DXGI_COLOR_SPACE_TYPE);
using EclFn = void(STDMETHODCALLTYPE*)(ID3D12CommandQueue*, UINT, ID3D12CommandList* const*);
using CreateFactory1Fn = HRESULT(WINAPI*)(REFIID, void**);

template <class T>
struct Ref {
    T* p = nullptr;
    Ref() = default;
    Ref(const Ref&) = delete;
    Ref& operator=(const Ref&) = delete;
    ~Ref() { reset(); }
    void reset() {
        if (p) p->Release();
        p = nullptr;
    }
    void** put() {
        reset();
        return reinterpret_cast<void**>(&p);
    }
    T* operator->() const { return p; }
    T* addRefGet() const {
        if (p) p->AddRef();
        return p;
    }
    T* detach() {
        T* t = p;
        p = nullptr;
        return t;
    }
};
template <class T>
void safeRelease(T*& p) {
    if (p) p->Release();
    p = nullptr;
}

enum class HookState : int { None = 0, Installed = 1, GaveUp = 2 };
// Present-side outcome. Busy/Skip keep the request pending (next frame / another swapchain); the others are
// final for this swapchain and clear it.
enum class PErr : int { Ok = 0, Busy, Skip, UnsupportedFormat, NoQueue, CreateFailed, RecordFailed };

struct VtPatch {
    void** vt = nullptr;
    int slot = -1;
    void* orig = nullptr;
    void* hook = nullptr;
    bool active = false;
};
enum { kPPresent, kPResize, kPPresent1, kPColorSpace, kPResize1, kPEcl, kPCount };
VtPatch g_patch[kPCount];

struct Snap {
    ID3D12Resource* tex = nullptr;  // DEFAULT heap, always in COPY_DEST between command lists
    uint64_t gen = 0;               // 0 = empty
    uint64_t atMs = 0;              // realMs() of the Present it was copied in
    bool hasPos = false;
    float px = 0.f, py = 0.f;
    UINT w = 0, h = 0;
    DXGI_FORMAT fmt = DXGI_FORMAT_UNKNOWN;
    int colorSpace = 0;
};
struct PresentSide {  // under g_d3dLock
    ID3D12Device* dev = nullptr;
    ID3D12CommandQueue* queue = nullptr;  // the swapchain's present queue (DIRECT)
    ID3D12CommandAllocator* alloc = nullptr;
    ID3D12GraphicsCommandList* list = nullptr;
    ID3D12Fence* fence = nullptr;
    uint64_t fenceVal = 0;
    Snap slot[2];
    int newest = -1;
};
struct WorkerSide {  // under g_captureLock (+ g_d3dLock while recording)
    ID3D12Device* dev = nullptr;
    ID3D12CommandAllocator* alloc = nullptr;
    ID3D12GraphicsCommandList* list = nullptr;
    ID3D12Fence* fence = nullptr;
    uint64_t val = 0;
    HANDLE evt = nullptr;
    ID3D12Resource* rb = nullptr;  // READBACK heap buffer
    uint64_t rbSize = 0;
    bool inFlight = false;              // a copy was submitted and its fence not seen yet
    ID3D12Resource* holdTex = nullptr;  // snapshot kept alive while that copy may still read it
};
struct SnapInfo {
    int slot = -1;
    uint64_t gen = 0, atMs = 0;
    bool hasPos = false;
    float px = 0.f, py = 0.f;
};

SRWLOCK g_d3dLock = SRWLOCK_INIT;
PresentSide g_ps;
WorkerSide g_ws;
bool g_reqHasPos = false;  // tag of the pending request (under g_d3dLock)
float g_reqPx = 0.f, g_reqPy = 0.f;

std::atomic<int> g_hookState{int(HookState::None)};
std::atomic<int> g_inHook{0};
std::atomic<bool> g_wantSnapshot{false};
std::atomic<uint64_t> g_wantUntilMs{0};
std::atomic<uint64_t> g_snapGen{0};
std::atomic<uint64_t> g_presentSeq{0};
std::atomic<int> g_lastErr{0};
std::atomic<uint32_t> g_errSeq{0};
std::atomic<bool> g_dropSnapshots{false};
std::atomic<int> g_colorSpace{int(DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709)};
std::atomic<bool> g_needEclQueue{false};
std::atomic<ID3D12CommandQueue*> g_eclQueue{nullptr};
// worker-only bookkeeping
std::atomic<uint64_t> g_seenSeq{0}, g_seenSeqAtMs{0}, g_unusableUntilMs{0}, g_nextInstallMs{0};
int g_installFailures = 0;
bool g_probeHung = false;  // a probe thread never returned: no retry for the rest of the process
int g_freshTimeouts = 0;
std::atomic<bool> g_loggedActive{false};

struct HookScope {
    HookScope() { g_inHook.fetch_add(1, std::memory_order_acq_rel); }
    ~HookScope() { g_inHook.fetch_sub(1, std::memory_order_acq_rel); }
};

bool fenceDone(ID3D12Fence* f, uint64_t v) { return !f || f->GetCompletedValue() >= v; }
bool pollFence(ID3D12Fence* f, uint64_t v, uint32_t timeoutMs) {
    const uint64_t end = realMs() + timeoutMs;
    while (!fenceDone(f, v)) {
        if (realMs() >= end) return false;
        Sleep(1);
    }
    return true;
}

bool formatSupported(DXGI_FORMAT f) {
    switch (f) {
        case DXGI_FORMAT_R8G8B8A8_UNORM:
        case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
        case DXGI_FORMAT_B8G8R8A8_UNORM:
        case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
        case DXGI_FORMAT_B8G8R8X8_UNORM:
        case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB:
        case DXGI_FORMAT_R10G10B10A2_UNORM:
        case DXGI_FORMAT_R16G16B16A16_FLOAT:
            return true;
        default:
            return false;
    }
}

D3D12_RESOURCE_BARRIER transition(ID3D12Resource* r, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Flags = D3D12_RESOURCE_BARRIER_FLAG_NONE;
    b.Transition.pResource = r;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b.Transition.StateBefore = before;
    b.Transition.StateAfter = after;
    return b;
}

void releaseSlots(PresentSide& ps) {
    for (Snap& s : ps.slot) {
        safeRelease(s.tex);
        s = Snap{};
    }
    ps.newest = -1;
}
// gpuIdle=false: the GPU may still use them -> forget the pointers (deliberate leak) instead of a use-after-free.
void releasePresentSide(PresentSide& ps, bool gpuIdle) {
    if (gpuIdle) {
        releaseSlots(ps);
        safeRelease(ps.list);
        safeRelease(ps.alloc);
        safeRelease(ps.fence);
        safeRelease(ps.queue);
        safeRelease(ps.dev);
    }
    ps = PresentSide{};
}
void releaseWorkerSide(WorkerSide& ws, bool gpuIdle) {
    if (gpuIdle) {
        safeRelease(ws.holdTex);
        safeRelease(ws.rb);
        safeRelease(ws.list);
        safeRelease(ws.alloc);
        safeRelease(ws.fence);
        safeRelease(ws.dev);
        if (ws.evt) CloseHandle(ws.evt);
    }
    ws = WorkerSide{};
}

// ---------------------------------------------------------------- Present side (render thread, lock held)
PErr snapshotLocked(IDXGISwapChain* sc) {
    Ref<IDXGISwapChain3> sc3;
    if (FAILED(sc->QueryInterface(__uuidof(IDXGISwapChain3), sc3.put())) || !sc3.p) return PErr::Skip;
    Ref<ID3D12Resource> bb;
    if (FAILED(sc3->GetBuffer(sc3->GetCurrentBackBufferIndex(), __uuidof(ID3D12Resource), bb.put())) || !bb.p)
        return PErr::Skip;  // D3D11 / D3D10 swapchain in the same process
    const D3D12_RESOURCE_DESC bd = bb->GetDesc();
    if (bd.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || bd.SampleDesc.Count != 1 || bd.Width < 640 ||
        bd.Height < 360 || bd.Width > 16384 || bd.Height > 16384 || bd.DepthOrArraySize != 1)
        return PErr::Skip;  // a small tool / launcher swapchain: wait for the game's
    if (!formatSupported(bd.Format)) return PErr::UnsupportedFormat;
    Ref<ID3D12Device> dev;
    if (FAILED(bb->GetDevice(__uuidof(ID3D12Device), dev.put())) || !dev.p) return PErr::Skip;

    // The present queue: IDXGISwapChain::GetDevice returns the IUnknown the swapchain was created with (the
    // command queue) on Windows and on DXVK. Fallback: a DIRECT queue seen by our ExecuteCommandLists hook.
    Ref<ID3D12CommandQueue> q;
    if (FAILED(sc->GetDevice(__uuidof(ID3D12CommandQueue), q.put())) || !q.p) {
        q.reset();
        g_needEclQueue.store(true, std::memory_order_relaxed);
        ID3D12CommandQueue* e = g_eclQueue.load(std::memory_order_acquire);
        if (!e) return PErr::Busy;
        e->AddRef();
        q.p = e;
    }
    {
        Ref<ID3D12Device> qd;
        if (FAILED(q->GetDevice(__uuidof(ID3D12Device), qd.put())) || qd.p != dev.p ||
            q->GetDesc().Type != D3D12_COMMAND_LIST_TYPE_DIRECT) {
            // a wrong ExecuteCommandLists guess: forget it, the hook picks the next DIRECT queue
            ID3D12CommandQueue* e = g_eclQueue.load(std::memory_order_acquire);
            if (e == q.p && g_eclQueue.compare_exchange_strong(e, nullptr)) {
                e->Release();
                return PErr::Busy;
            }
            return PErr::NoQueue;
        }
    }

    PresentSide& ps = g_ps;
    const bool switchDev = ps.dev != dev.p || ps.queue != q.p;
    if (switchDev || g_dropSnapshots.load(std::memory_order_acquire)) {
        if (!fenceDone(ps.fence, ps.fenceVal)) return PErr::Busy;  // previous copy still on the GPU
        if (switchDev) {
            releasePresentSide(ps, true);
            ps.dev = dev.addRefGet();
            ps.queue = q.addRefGet();
        } else {
            releaseSlots(ps);  // resized: old-size snapshots are mid-transition frames anyway
        }
        g_dropSnapshots.store(false, std::memory_order_release);
    }
    if (!ps.fence &&
        FAILED(ps.dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, __uuidof(ID3D12Fence), reinterpret_cast<void**>(&ps.fence)))) {
        ps.fence = nullptr;
        return PErr::CreateFailed;
    }
    if (!ps.alloc && FAILED(ps.dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, __uuidof(ID3D12CommandAllocator),
                                                           reinterpret_cast<void**>(&ps.alloc)))) {
        ps.alloc = nullptr;
        return PErr::CreateFailed;
    }
    if (!ps.list) {
        if (FAILED(ps.dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, ps.alloc, nullptr,
                                             __uuidof(ID3D12GraphicsCommandList), reinterpret_cast<void**>(&ps.list)))) {
            ps.list = nullptr;
            return PErr::CreateFailed;
        }
        ps.list->Close();
    }
    if (!fenceDone(ps.fence, ps.fenceVal)) return PErr::Busy;  // allocator still in use: next frame

    const int s = ps.newest < 0 ? 0 : 1 - ps.newest;  // overwrite the older slot
    Snap& sn = ps.slot[s];
    if (sn.tex && (sn.w != UINT(bd.Width) || sn.h != bd.Height || sn.fmt != bd.Format)) {
        safeRelease(sn.tex);  // a worker copy still reading it holds its own reference
        sn = Snap{};
    }
    if (!sn.tex) {
        D3D12_RESOURCE_DESC td{};
        td.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        td.Width = bd.Width;
        td.Height = bd.Height;
        td.DepthOrArraySize = 1;
        td.MipLevels = 1;
        td.Format = bd.Format;
        td.SampleDesc.Count = 1;
        td.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
        td.Flags = D3D12_RESOURCE_FLAG_NONE;
        D3D12_HEAP_PROPERTIES hp{};
        hp.Type = D3D12_HEAP_TYPE_DEFAULT;
        if (FAILED(ps.dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &td, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                   __uuidof(ID3D12Resource), reinterpret_cast<void**>(&sn.tex)))) {
            sn = Snap{};
            return PErr::CreateFailed;
        }
    }
    if (FAILED(ps.alloc->Reset()) || FAILED(ps.list->Reset(ps.alloc, nullptr))) return PErr::RecordFailed;
    const D3D12_RESOURCE_BARRIER toSrc = transition(bb.p, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_SOURCE);
    ps.list->ResourceBarrier(1, &toSrc);
    ps.list->CopyResource(sn.tex, bb.p);
    const D3D12_RESOURCE_BARRIER toPresent = transition(bb.p, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_PRESENT);
    ps.list->ResourceBarrier(1, &toPresent);
    if (FAILED(ps.list->Close())) return PErr::RecordFailed;
    ID3D12CommandList* lists[] = {ps.list};
    reinterpret_cast<EclFn>(g_patch[kPEcl].orig)(ps.queue, 1, lists);  // not through our own hook
    if (FAILED(ps.queue->Signal(ps.fence, ps.fenceVal + 1))) {
        // The copy is on the GPU but no fence covers it: forget (leak) every object it may touch; the next
        // capture rebuilds from scratch (ps.dev == nullptr -> device switch path).
        releasePresentSide(ps, false);
        return PErr::RecordFailed;
    }
    ++ps.fenceVal;
    sn.w = UINT(bd.Width);
    sn.h = bd.Height;
    sn.fmt = bd.Format;
    sn.atMs = realMs();
    sn.hasPos = g_reqHasPos;
    sn.px = g_reqPx;
    sn.py = g_reqPy;
    sn.colorSpace = g_colorSpace.load(std::memory_order_relaxed);
    sn.gen = g_snapGen.load(std::memory_order_relaxed) + 1;
    ps.newest = s;
    g_snapGen.store(sn.gen, std::memory_order_release);
    return PErr::Ok;
}

void onPresentCapture(IDXGISwapChain* sc) {
    if (g_shutdown.load(std::memory_order_acquire) || !sc) return;
    if (realMs() > g_wantUntilMs.load(std::memory_order_acquire)) {  // stale request (only skipped swapchains)
        g_wantSnapshot.store(false, std::memory_order_release);
        return;
    }
    if (!TryAcquireSRWLockExclusive(&g_d3dLock)) return;  // worker recording: next frame, never wait here
    PErr e = PErr::Busy;
    if (!g_shutdown.load(std::memory_order_acquire) && g_wantSnapshot.load(std::memory_order_acquire)) {
        e = snapshotLocked(sc);
        if (e != PErr::Busy && e != PErr::Skip) g_wantSnapshot.store(false, std::memory_order_release);
    }
    ReleaseSRWLockExclusive(&g_d3dLock);
    if (e != PErr::Ok && e != PErr::Busy && e != PErr::Skip) {
        g_lastErr.store(int(e), std::memory_order_relaxed);
        g_errSeq.fetch_add(1, std::memory_order_release);
    }
}

// ---------------------------------------------------------------- hooks (hot path: one atomic load)
HRESULT STDMETHODCALLTYPE hkPresent(IDXGISwapChain* sc, UINT sync, UINT flags) {
    HookScope hs;
    g_presentSeq.store(g_presentSeq.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
    if (g_wantSnapshot.load(std::memory_order_acquire) && !(flags & DXGI_PRESENT_TEST)) onPresentCapture(sc);
    return reinterpret_cast<PresentFn>(g_patch[kPPresent].orig)(sc, sync, flags);
}
HRESULT STDMETHODCALLTYPE hkPresent1(IDXGISwapChain1* sc, UINT sync, UINT flags, const DXGI_PRESENT_PARAMETERS* pp) {
    HookScope hs;
    g_presentSeq.store(g_presentSeq.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
    if (g_wantSnapshot.load(std::memory_order_acquire) && !(flags & DXGI_PRESENT_TEST)) onPresentCapture(sc);
    return reinterpret_cast<Present1Fn>(g_patch[kPPresent1].orig)(sc, sync, flags, pp);
}
// Resolution change (BenQ <-> Deck, windowed <-> fullscreen): snapshots are dropped on the next capture, after
// their fence; we never hold a backbuffer reference outside Present, so ResizeBuffers is never blocked by us.
HRESULT STDMETHODCALLTYPE hkResizeBuffers(IDXGISwapChain* sc, UINT n, UINT w, UINT h, DXGI_FORMAT f, UINT fl) {
    HookScope hs;
    g_dropSnapshots.store(true, std::memory_order_release);
    return reinterpret_cast<ResizeBuffersFn>(g_patch[kPResize].orig)(sc, n, w, h, f, fl);
}
HRESULT STDMETHODCALLTYPE hkResizeBuffers1(IDXGISwapChain3* sc, UINT n, UINT w, UINT h, DXGI_FORMAT f, UINT fl,
                                           const UINT* mask, IUnknown* const* queues) {
    HookScope hs;
    g_dropSnapshots.store(true, std::memory_order_release);
    return reinterpret_cast<ResizeBuffers1Fn>(g_patch[kPResize1].orig)(sc, n, w, h, f, fl, mask, queues);
}
HRESULT STDMETHODCALLTYPE hkSetColorSpace1(IDXGISwapChain3* sc, DXGI_COLOR_SPACE_TYPE cs) {
    HookScope hs;
    const HRESULT hr = reinterpret_cast<SetColorSpace1Fn>(g_patch[kPColorSpace].orig)(sc, cs);
    if (SUCCEEDED(hr)) g_colorSpace.store(int(cs), std::memory_order_relaxed);
    return hr;
}
void STDMETHODCALLTYPE hkExecuteCommandLists(ID3D12CommandQueue* q, UINT n, ID3D12CommandList* const* lists) {
    HookScope hs;
    if (g_needEclQueue.load(std::memory_order_relaxed) && q && !g_eclQueue.load(std::memory_order_relaxed) &&
        q->GetDesc().Type == D3D12_COMMAND_LIST_TYPE_DIRECT) {
        q->AddRef();
        ID3D12CommandQueue* expected = nullptr;
        if (!g_eclQueue.compare_exchange_strong(expected, q)) q->Release();
    }
    reinterpret_cast<EclFn>(g_patch[kPEcl].orig)(q, n, lists);
}

// ---------------------------------------------------------------- vtable patching
bool writeSlot(void** vt, int slot, void* val, void* expect) {
    DWORD old = 0;
    if (!VirtualProtect(&vt[slot], sizeof(void*), PAGE_READWRITE, &old)) return false;
    const bool ok = InterlockedCompareExchangePointer(&vt[slot], val, expect) == expect;
    DWORD tmp = 0;
    VirtualProtect(&vt[slot], sizeof(void*), old, &tmp);
    return ok;
}

bool patchAll(void** scVt, void** qVt) {
    struct Want {
        int idx;
        void** vt;
        int slot;
        void* hook;
    } const want[kPCount] = {
        {kPPresent, scVt, kSlotPresent, reinterpret_cast<void*>(&hkPresent)},
        {kPResize, scVt, kSlotResizeBuffers, reinterpret_cast<void*>(&hkResizeBuffers)},
        {kPPresent1, scVt, kSlotPresent1, reinterpret_cast<void*>(&hkPresent1)},
        {kPColorSpace, scVt, kSlotSetColorSpace1, reinterpret_cast<void*>(&hkSetColorSpace1)},
        {kPResize1, scVt, kSlotResizeBuffers1, reinterpret_cast<void*>(&hkResizeBuffers1)},
        {kPEcl, qVt, kSlotExecuteCommandLists, reinterpret_cast<void*>(&hkExecuteCommandLists)},
    };
    for (const Want& w : want) {  // originals first: a hook may fire the instant its slot is written
        VtPatch& p = g_patch[w.idx];
        p = VtPatch{};
        p.vt = w.vt;
        p.slot = w.slot;
        p.hook = w.hook;
        p.orig = w.vt[w.slot];
        if (!p.orig || p.orig == w.hook) return false;
    }
    for (const Want& w : want) {
        VtPatch& p = g_patch[w.idx];
        if (!writeSlot(p.vt, p.slot, p.hook, p.orig)) {
            for (VtPatch& r : g_patch)  // roll back what was written
                if (r.active && writeSlot(r.vt, r.slot, r.orig, r.hook)) r.active = false;
            return false;
        }
        p.active = true;
    }
    return true;
}

// true = every slot restored (hooks gone); false = someone chained on top of a slot: all stay as pass-through.
bool unpatchAll() {
    for (const VtPatch& p : g_patch)
        if (p.active && p.vt[p.slot] != p.hook) return false;
    for (VtPatch& p : g_patch)
        if (p.active) {
            writeSlot(p.vt, p.slot, p.orig, p.hook);
            p.active = false;
        }
    return true;
}

// ---------------------------------------------------------------- one-time probe (own thread, never DllMain)
// The dummy device / factory / swapchain are created on a short-lived helper thread and the worker waits at
// most kProbeTimeoutMs: some dxgi implementations can block factory creation while the game presents (seen on
// Wine's builtin wined3d-based dxgi + llvmpipe; DXVK/Proton and Windows do not use it). A probe that does not
// come back is abandoned (D3D12 path off for the session, BitBlt fallback); it only ever reads vtable
// addresses, the worker does the patching, so a late probe can never patch anything.
enum class InstallResult { Ok, NotYet, Failed, Hung };
constexpr DWORD kProbeTimeoutMs = 5000;

struct ProbeJob {
    std::atomic<int> refs{2};  // worker + probe thread; the last one deletes
    std::atomic<bool> done{false};
    bool ok = false;
    bool splitVtables = false;
    void** scVt = nullptr;
    void** qVt = nullptr;
    const char* why = "";
    PFN_D3D12_CREATE_DEVICE createDevice = nullptr;
    CreateFactory1Fn createFactory = nullptr;
};
void dropJob(ProbeJob* j) {
    if (j->refs.fetch_sub(1, std::memory_order_acq_rel) == 1) delete j;
}

DWORD WINAPI probeThread(void* param) {
    ProbeJob* job = static_cast<ProbeJob*>(param);
    HMODULE self = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(&probeThread), &self);
    const wchar_t* kCls = L"DearDiaryD3D12Probe";
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof wc;
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = self;
    wc.lpszClassName = kCls;
    RegisterClassExW(&wc);  // ERROR_CLASS_ALREADY_EXISTS on a retry is fine
    // Never shown (no WS_VISIBLE, no ShowWindow): no focus change, nothing on screen.
    HWND hwnd = CreateWindowExW(0, kCls, L"DearDiary probe", WS_OVERLAPPEDWINDOW, 0, 0, 128, 128, nullptr, nullptr, self,
                                nullptr);
    if (!hwnd) {
        job->why = "CreateWindowExW";
    } else {
        Ref<ID3D12Device> dev;
        Ref<ID3D12CommandQueue> q;
        Ref<IDXGIFactory1> f1;
        Ref<IDXGIFactory2> f2;
        Ref<IDXGISwapChain1> sc1;
        Ref<IDXGISwapChain3> sc3;
        D3D12_COMMAND_QUEUE_DESC qd{};
        qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
        DXGI_SWAP_CHAIN_DESC1 sd{};
        sd.Width = 128;
        sd.Height = 128;
        sd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        sd.SampleDesc.Count = 1;
        sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        sd.BufferCount = 2;
        sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        // Windows: same adapter as the game -> D3D12 returns the game's own device (per-adapter singleton).
        if (FAILED(job->createDevice(nullptr, D3D_FEATURE_LEVEL_11_0, __uuidof(ID3D12Device), dev.put())) || !dev.p)
            job->why = "D3D12CreateDevice";
        else if (FAILED(dev->CreateCommandQueue(&qd, __uuidof(ID3D12CommandQueue), q.put())) || !q.p)
            job->why = "CreateCommandQueue";
        else if (FAILED(job->createFactory(__uuidof(IDXGIFactory1), f1.put())) || !f1.p ||
                 FAILED(f1->QueryInterface(__uuidof(IDXGIFactory2), f2.put())) || !f2.p)
            job->why = "CreateDXGIFactory1";
        else if (FAILED(f2->CreateSwapChainForHwnd(q.p, hwnd, &sd, nullptr, nullptr,
                                                   reinterpret_cast<IDXGISwapChain1**>(sc1.put()))) ||
                 !sc1.p)
            job->why = "CreateSwapChainForHwnd";
        else if (FAILED(sc1->QueryInterface(__uuidof(IDXGISwapChain3), sc3.put())) || !sc3.p)
            job->why = "IDXGISwapChain3";
        else {
            // Class vtables live in the dxgi / d3d12 images: still valid after the dummies are released.
            job->scVt = *reinterpret_cast<void***>(sc3.p);
            job->qVt = *reinterpret_cast<void***>(q.p);
            job->splitVtables = *reinterpret_cast<void***>(sc1.p) != job->scVt;
            job->ok = job->scVt && job->qVt;
            if (!job->ok) job->why = "null vtable";
        }
        // the dummies are released here (sc3, sc1, factories, queue, device): Release is not hooked
    }
    if (hwnd) DestroyWindow(hwnd);
    UnregisterClassW(kCls, self);
    job->done.store(true, std::memory_order_release);
    dropJob(job);
    return 0;
}

InstallResult installHooks() {
    HMODULE d3d12 = GetModuleHandleW(L"d3d12.dll");
    if (!d3d12) return InstallResult::NotYet;  // the game has not loaded D3D12 (yet): do not pull it in
    HMODULE dxgi = GetModuleHandleW(L"dxgi.dll");
    if (!dxgi) dxgi = LoadLibraryW(L"dxgi.dll");
    if (!dxgi) return InstallResult::Failed;
    auto createDevice = reinterpret_cast<PFN_D3D12_CREATE_DEVICE>(
        reinterpret_cast<void*>(GetProcAddress(d3d12, "D3D12CreateDevice")));
    auto createFactory = reinterpret_cast<CreateFactory1Fn>(
        reinterpret_cast<void*>(GetProcAddress(dxgi, "CreateDXGIFactory1")));
    if (!createDevice || !createFactory) return InstallResult::Failed;

    ProbeJob* job = new ProbeJob;
    job->createDevice = createDevice;
    job->createFactory = createFactory;
    HANDLE th = CreateThread(nullptr, 0, probeThread, job, 0, nullptr);
    if (!th) {
        delete job;
        return InstallResult::Failed;
    }
    const DWORD w = WaitForSingleObject(th, kProbeTimeoutMs);
    CloseHandle(th);
    if (w != WAIT_OBJECT_0 || !job->done.load(std::memory_order_acquire)) {
        dropJob(job);  // the probe thread frees it if it ever returns; its result is ignored
        logFmt("D3D12 probe did not return within %lu ms; abandoned", static_cast<unsigned long>(kProbeTimeoutMs));
        return InstallResult::Hung;
    }
    const bool ok = job->ok;
    const char* why = job->why;
    void** scVt = job->scVt;
    void** qVt = job->qVt;
    if (job->splitVtables) logLine("note: IDXGISwapChain1 and IDXGISwapChain3 have different vtables; hooking the SwapChain3 one");
    dropJob(job);
    if (!ok) {
        logFmt("D3D12 Present hook install failed at %s", why);
        return InstallResult::Failed;
    }
    if (!patchAll(scVt, qVt)) {
        logLine("D3D12 Present hook install failed at vtable patch");
        return InstallResult::Failed;
    }
    return InstallResult::Ok;
}

bool installed() { return g_hookState.load(std::memory_order_acquire) == int(HookState::Installed); }

// Worker: hooks installed + the game presented within kPresentIdleMs + not marked unusable.
bool active() {
    if (!installed()) return false;
    const uint64_t now = realMs();
    const uint64_t s = g_presentSeq.load(std::memory_order_relaxed);
    if (s != g_seenSeq.exchange(s)) g_seenSeqAtMs.store(now);
    const uint64_t at = g_seenSeqAtMs.load();
    if (at == 0 || now - at > kPresentIdleMs) return false;
    if (now < g_unusableUntilMs.load()) return false;
    if (!g_loggedActive.exchange(true)) {
        logLine("D3D12 Present readback active (screen BitBlt only as fallback)");
    }
    return true;
}

void markUnusable(const char* why) {
    g_unusableUntilMs.store(realMs() + kUnusableMs);
    logFmt("D3D12 readback not usable for %u s (%s): screen BitBlt fallback", kUnusableMs / 1000, why);
}

const char* errName(int e) {
    switch (PErr(e)) {
        case PErr::UnsupportedFormat: return "unsupported backbuffer format";
        case PErr::NoQueue: return "present queue not found";
        case PErr::CreateFailed: return "GPU resource creation failed";
        case PErr::RecordFailed: return "copy recording failed";
        default: return "?";
    }
}

void requestSnapshot(bool hasPos, float px, float py, uint32_t validMs) {
    AcquireSRWLockExclusive(&g_d3dLock);
    g_reqHasPos = hasPos;
    g_reqPx = px;
    g_reqPy = py;
    g_wantUntilMs.store(realMs() + validMs, std::memory_order_release);
    g_wantSnapshot.store(true, std::memory_order_release);
    ReleaseSRWLockExclusive(&g_d3dLock);
}

void snapInfos(SnapInfo out[2]) {
    AcquireSRWLockExclusive(&g_d3dLock);
    for (int i = 0; i < 2; ++i) {
        const Snap& s = g_ps.slot[i];
        out[i] = SnapInfo{};
        if (!s.tex || s.gen == 0 || g_dropSnapshots.load()) continue;
        out[i].slot = i;
        out[i].gen = s.gen;
        out[i].atMs = s.atMs;
        out[i].hasPos = s.hasPos;
        out[i].px = s.px;
        out[i].py = s.py;
    }
    ReleaseSRWLockExclusive(&g_d3dLock);
}

// ---------------------------------------------------------------- pixel conversion -> top-down BGRX
const uint8_t* srgbLut() {  // linear [0,1] in 4096 steps -> sRGB 8 bit
    static uint8_t lut[4096];
    static const bool init = [] {
        for (int i = 0; i < 4096; ++i) {
            const double x = i / 4095.0;
            const double v = x <= 0.0031308 ? 12.92 * x : 1.055 * std::pow(x, 1.0 / 2.4) - 0.055;
            lut[i] = clamp8(float(v * 255.0));
        }
        return true;
    }();
    (void)init;
    return lut;
}
// HDR -> SDR: identity up to 0.8 x SDR white, then an exponential shoulder towards 1.0 (C1-continuous).
inline float shoulder(float x) {
    if (!(x > 0.f)) return 0.f;  // also NaN
    if (x <= 0.8f) return x;
    if (x > 40.f) return 1.f;
    return 0.8f + 0.2f * (1.f - std::exp(-(x - 0.8f) / 0.2f));
}
inline uint8_t encSrgb(const uint8_t* lut, float x) { return lut[int(shoulder(x) * 4095.f + 0.5f)]; }

const float* pqLut() {  // 10-bit ST.2084 code -> linear, 1.0 = 203 nit (BT.2408 HDR reference white)
    static float lut[1024];
    static const bool init = [] {
        const double m1 = 0.1593017578125, m2 = 78.84375, c1 = 0.8359375, c2 = 18.8515625, c3 = 18.6875;
        for (int i = 0; i < 1024; ++i) {
            const double np = std::pow(i / 1023.0, 1.0 / m2);
            const double l = std::pow(std::max(np - c1, 0.0) / (c2 - c3 * np), 1.0 / m1) * 10000.0;
            lut[i] = float(l / 203.0);
        }
        return true;
    }();
    (void)init;
    return lut;
}

float halfToFloat(uint16_t h) {
    const uint32_t sign = uint32_t(h & 0x8000u) << 16;
    uint32_t e = (h >> 10) & 0x1Fu, m = h & 0x3FFu, bits;
    if (e == 0) {
        if (m == 0) {
            bits = sign;
        } else {  // subnormal
            e = 127 - 15 + 1;
            while (!(m & 0x400u)) {
                m <<= 1;
                --e;
            }
            bits = sign | (e << 23) | ((m & 0x3FFu) << 13);
        }
    } else if (e == 31) {
        bits = sign | 0x7F800000u | (m << 13);
    } else {
        bits = sign | ((e + 127 - 15) << 23) | (m << 13);
    }
    float f;
    std::memcpy(&f, &bits, sizeof f);
    return f;
}

bool convertToBgra(const uint8_t* base, uint64_t pitch, UINT w, UINT h, DXGI_FORMAT fmt, int colorSpace, Frame& out) {
    if (!base || w == 0 || h == 0) return false;
    out.w = int(w);
    out.h = int(h);
    out.bgra.resize(size_t(w) * size_t(h) * 4);
    const bool hdr10 = colorSpace == int(DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020);
    const uint8_t* lut = (fmt == DXGI_FORMAT_R16G16B16A16_FLOAT || hdr10) ? srgbLut() : nullptr;
    const float* pq = hdr10 ? pqLut() : nullptr;
    for (UINT y = 0; y < h; ++y) {
        const uint8_t* src = base + size_t(y) * size_t(pitch);
        uint8_t* o = &out.bgra[size_t(y) * size_t(w) * 4];
        switch (fmt) {
            case DXGI_FORMAT_B8G8R8A8_UNORM:
            case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
            case DXGI_FORMAT_B8G8R8X8_UNORM:
            case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB:
                for (UINT x = 0; x < w; ++x) {
                    o[x * 4 + 0] = src[x * 4 + 0];
                    o[x * 4 + 1] = src[x * 4 + 1];
                    o[x * 4 + 2] = src[x * 4 + 2];
                    o[x * 4 + 3] = 255;
                }
                break;
            case DXGI_FORMAT_R8G8B8A8_UNORM:
            case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
                for (UINT x = 0; x < w; ++x) {
                    o[x * 4 + 0] = src[x * 4 + 2];
                    o[x * 4 + 1] = src[x * 4 + 1];
                    o[x * 4 + 2] = src[x * 4 + 0];
                    o[x * 4 + 3] = 255;
                }
                break;
            case DXGI_FORMAT_R10G10B10A2_UNORM:
                for (UINT x = 0; x < w; ++x) {
                    uint32_t v;
                    std::memcpy(&v, src + x * 4, 4);
                    const uint32_t r = v & 0x3FFu, g = (v >> 10) & 0x3FFu, b = (v >> 20) & 0x3FFu;
                    if (hdr10) {  // PQ / BT.2020 -> linear BT.709 (relative to SDR white) -> shoulder -> sRGB
                        const float R = pq[r], G = pq[g], B = pq[b];
                        o[x * 4 + 2] = encSrgb(lut, 1.6605f * R - 0.5876f * G - 0.0728f * B);
                        o[x * 4 + 1] = encSrgb(lut, -0.1246f * R + 1.1329f * G - 0.0083f * B);
                        o[x * 4 + 0] = encSrgb(lut, -0.0182f * R - 0.1006f * G + 1.1187f * B);
                    } else {  // SDR 10 bit (gamma already applied): plain shift
                        o[x * 4 + 2] = uint8_t(r >> 2);
                        o[x * 4 + 1] = uint8_t(g >> 2);
                        o[x * 4 + 0] = uint8_t(b >> 2);
                    }
                    o[x * 4 + 3] = 255;
                }
                break;
            case DXGI_FORMAT_R16G16B16A16_FLOAT:  // scRGB: linear BT.709, 1.0 = SDR white
                for (UINT x = 0; x < w; ++x) {
                    uint16_t c[3];
                    std::memcpy(c, src + x * 8, 6);
                    o[x * 4 + 2] = encSrgb(lut, halfToFloat(c[0]));
                    o[x * 4 + 1] = encSrgb(lut, halfToFloat(c[1]));
                    o[x * 4 + 0] = encSrgb(lut, halfToFloat(c[2]));
                    o[x * 4 + 3] = 255;
                }
                break;
            default:
                return false;
        }
    }
    return true;
}

// ---------------------------------------------------------------- worker side (g_captureLock held)
bool ensureWorkerObjects(WorkerSide& ws, ID3D12Device* dev) {
    if (ws.dev != dev) {
        releaseWorkerSide(ws, !ws.inFlight);  // device switch: an in-flight copy keeps its objects (leaked)
        ws.dev = dev;
        dev->AddRef();
    }
    if (!ws.fence &&
        FAILED(dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, __uuidof(ID3D12Fence), reinterpret_cast<void**>(&ws.fence)))) {
        ws.fence = nullptr;
        return false;
    }
    if (!ws.evt && !(ws.evt = CreateEventW(nullptr, FALSE, FALSE, nullptr))) return false;
    if (!ws.alloc && FAILED(dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, __uuidof(ID3D12CommandAllocator),
                                                        reinterpret_cast<void**>(&ws.alloc)))) {
        ws.alloc = nullptr;
        return false;
    }
    if (!ws.list) {
        if (FAILED(dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, ws.alloc, nullptr,
                                          __uuidof(ID3D12GraphicsCommandList), reinterpret_cast<void**>(&ws.list)))) {
            ws.list = nullptr;
            return false;
        }
        ws.list->Close();
    }
    return true;
}

// Snapshot slot -> READBACK buffer -> BGRX frame. expectGen != 0: only if the slot still holds that snapshot.
bool readbackSlot(int slot, uint64_t expectGen, Frame& raw) {
    WorkerSide& ws = g_ws;
    if (ws.inFlight) {  // a previous copy timed out: its objects are reusable only once its fence passed
        if (!fenceDone(ws.fence, ws.val)) return false;
        ws.inFlight = false;
        safeRelease(ws.holdTex);
    }
    if (slot < 0 || slot > 1) return false;
    Ref<ID3D12Resource> tex;
    Ref<ID3D12CommandQueue> q;
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{};
    UINT rows = 0, w = 0, h = 0;
    UINT64 rowBytes = 0, total = 0;
    DXGI_FORMAT fmt = DXGI_FORMAT_UNKNOWN;
    int cs = 0;
    uint64_t waitVal = 0;
    {
        AcquireSRWLockExclusive(&g_d3dLock);
        struct Unlock {
            ~Unlock() { ReleaseSRWLockExclusive(&g_d3dLock); }
        } unlock;
        PresentSide& ps = g_ps;
        const Snap& sn = ps.slot[slot];
        if (!ps.dev || !ps.queue || !sn.tex || sn.gen == 0 || (expectGen && sn.gen != expectGen) ||
            g_dropSnapshots.load(std::memory_order_acquire))
            return false;
        tex.p = sn.tex;
        tex.p->AddRef();
        q.p = ps.queue;
        q.p->AddRef();
        w = sn.w;
        h = sn.h;
        fmt = sn.fmt;
        cs = sn.colorSpace;
        if (!ensureWorkerObjects(ws, ps.dev)) return false;
        const D3D12_RESOURCE_DESC td = tex->GetDesc();
        ws.dev->GetCopyableFootprints(&td, 0, 1, 0, &fp, &rows, &rowBytes, &total);
        if (total == 0 || total == UINT64(-1) || rows < h) return false;
        if (!ws.rb || ws.rbSize < total) {
            safeRelease(ws.rb);
            ws.rbSize = 0;
            D3D12_RESOURCE_DESC bdsc{};
            bdsc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
            bdsc.Width = total;
            bdsc.Height = 1;
            bdsc.DepthOrArraySize = 1;
            bdsc.MipLevels = 1;
            bdsc.Format = DXGI_FORMAT_UNKNOWN;
            bdsc.SampleDesc.Count = 1;
            bdsc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
            D3D12_HEAP_PROPERTIES hp{};
            hp.Type = D3D12_HEAP_TYPE_READBACK;
            if (FAILED(ws.dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &bdsc, D3D12_RESOURCE_STATE_COPY_DEST,
                                                       nullptr, __uuidof(ID3D12Resource), reinterpret_cast<void**>(&ws.rb)))) {
                ws.rb = nullptr;
                return false;
            }
            ws.rbSize = total;
        }
        if (FAILED(ws.alloc->Reset()) || FAILED(ws.list->Reset(ws.alloc, nullptr))) return false;
        const D3D12_RESOURCE_BARRIER toSrc = transition(tex.p, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COPY_SOURCE);
        ws.list->ResourceBarrier(1, &toSrc);
        D3D12_TEXTURE_COPY_LOCATION dst{}, src{};
        dst.pResource = ws.rb;
        dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        dst.PlacedFootprint = fp;
        src.pResource = tex.p;
        src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        src.SubresourceIndex = 0;
        ws.list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
        const D3D12_RESOURCE_BARRIER back = transition(tex.p, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
        ws.list->ResourceBarrier(1, &back);
        if (FAILED(ws.list->Close())) return false;
        ID3D12CommandList* lists[] = {ws.list};
        reinterpret_cast<EclFn>(g_patch[kPEcl].orig)(q.p, 1, lists);
        if (FAILED(q->Signal(ws.fence, ws.val + 1))) {
            tex.detach();                   // no fence covers this copy: forget (leak) everything it may touch,
            releaseWorkerSide(ws, false);  // the next readback rebuilds the worker objects
            return false;
        }
        ws.inFlight = true;  // from here on the allocator / buffer / texture belong to the GPU until the fence
        waitVal = ++ws.val;
    }
    // Wait outside g_d3dLock: Present keeps running, and never waits for us.
    const uint64_t deadline = realMs() + kReadbackTimeoutMs;
    while (ws.fence->GetCompletedValue() < waitVal) {
        const uint64_t now = realMs();
        if (now >= deadline || g_shutdown.load(std::memory_order_acquire)) break;
        if (FAILED(ws.fence->SetEventOnCompletion(waitVal, ws.evt))) {
            Sleep(2);
            continue;
        }
        WaitForSingleObject(ws.evt, DWORD(std::min<uint64_t>(deadline - now, kReadbackTimeoutMs)));
    }
    const uint64_t done = ws.fence->GetCompletedValue();
    if (done < waitVal) {
        ws.holdTex = tex.detach();
        logLine("D3D12 readback timed out");
        return false;
    }
    ws.inFlight = false;
    if (done == UINT64(-1)) return false;  // device removed: the buffer content is undefined
    void* p = nullptr;
    const D3D12_RANGE rr{0, SIZE_T(total)};
    if (FAILED(ws.rb->Map(0, &rr, &p)) || !p) return false;
    const bool ok = convertToBgra(static_cast<const uint8_t*>(p) + fp.Offset, fp.Footprint.RowPitch, w, h, fmt, cs, raw);
    const D3D12_RANGE none{0, 0};
    ws.rb->Unmap(0, &none);
    return ok;
}

// On demand: the next presented frame. Ok / Failed (timeout, readback) / Unsupported (-> BitBlt fallback).
GrabStatus freshFrame(Frame& raw) {
    const uint64_t gen0 = g_snapGen.load(std::memory_order_acquire);
    const uint32_t err0 = g_errSeq.load(std::memory_order_acquire);
    requestSnapshot(false, 0.f, 0.f, kFreshWaitMs + 150);
    const uint64_t deadline = realMs() + kFreshWaitMs;
    bool got = false, err = false;
    while (!g_shutdown.load(std::memory_order_acquire)) {
        if (g_snapGen.load(std::memory_order_acquire) > gen0) {
            got = true;
            break;
        }
        if (g_errSeq.load(std::memory_order_acquire) != err0) {
            err = true;
            break;
        }
        if (realMs() >= deadline) break;
        Sleep(2);
    }
    if (err) {
        markUnusable(errName(g_lastErr.load()));
        return GrabStatus::Unsupported;
    }
    if (!got) {
        g_wantSnapshot.store(false, std::memory_order_release);
        if (++g_freshTimeouts >= 3) {
            g_freshTimeouts = 0;
            markUnusable("no D3D12 game swapchain served 3 requests");
            return GrabStatus::Unsupported;
        }
        return GrabStatus::Failed;
    }
    g_freshTimeouts = 0;
    SnapInfo si[2];
    snapInfos(si);
    const SnapInfo& n = si[0].gen >= si[1].gen ? si[0] : si[1];
    if (n.gen <= gen0) return GrabStatus::Failed;
    return readbackSlot(n.slot, n.gen, raw) ? GrabStatus::Ok : GrabStatus::Failed;
}

// Called with g_captureLock held.
void shutdownLocked() {
    g_wantSnapshot.store(false, std::memory_order_release);
    if (installed()) {
        if (unpatchAll()) {
            g_hookState.store(int(HookState::None), std::memory_order_release);
            // A thread may have loaded the slot just before the restore: let it enter, then drain (a Present
            // blocked on vsync inside the original can take a frame or two).
            Sleep(5);
            const uint64_t end = realMs() + 300;
            while (g_inHook.load(std::memory_order_acquire) != 0 && realMs() < end) Sleep(1);
            if (g_inHook.load(std::memory_order_acquire) != 0) logLine("shutdown: a hooked call is still in flight");
            else logLine("D3D12 hooks removed");
        } else {
            logLine("shutdown: another hook is chained on ours; leaving pass-through hooks in place");
        }
    }
    AcquireSRWLockExclusive(&g_d3dLock);  // waits for a Present that is inside snapshotLocked()
    const bool psIdle = pollFence(g_ps.fence, g_ps.fenceVal, 200);
    const bool wsIdle = !g_ws.inFlight || pollFence(g_ws.fence, g_ws.val, 200);
    if (!psIdle || !wsIdle) logLine("shutdown: GPU copy did not finish; leaking its objects instead of freeing them");
    releasePresentSide(g_ps, psIdle);
    releaseWorkerSide(g_ws, wsIdle);
    if (ID3D12CommandQueue* e = g_eclQueue.exchange(nullptr)) e->Release();
    g_needEclQueue.store(false);
    g_dropSnapshots.store(false);
    ReleaseSRWLockExclusive(&g_d3dLock);
    g_seenSeq.store(0);
    g_seenSeqAtMs.store(0);
    g_unusableUntilMs.store(0);
    g_nextInstallMs.store(0);
    g_installFailures = 0;
    g_freshTimeouts = 0;
    g_loggedActive.store(false);
    if (g_hookState.load() == int(HookState::GaveUp) && !g_probeHung) g_hookState.store(int(HookState::None));
}

}  // namespace dx
#endif  // _WIN32

GrabStatus captureRaw(Frame& out);

// Raw grab -> 16:9 HD frame + its quality; returns the edge score (-1 on failure, *stOut says why).
double grabHd(Frame& hd, Quality* qOut, GrabStatus* stOut = nullptr) {
    Frame raw;
    const GrabStatus st = captureRaw(raw);
    if (stOut) *stOut = st;
    if (st != GrabStatus::Ok) return -1.0;
    if (!toHd(raw, hd)) return -1.0;
    Quality q = frameQuality(hd);
    if (qOut) *qOut = q;
    return q.edge;
}

float dist2d(float ax, float ay, float bx, float by) {
    float dx = ax - bx, dy = ay - by;
    return std::sqrt(dx * dx + dy * dy);
}

}  // namespace

// =====================================================================================================
// Portable image helpers
// =====================================================================================================
void centerCrop16x9(int w, int h, int& x, int& y, int& cw, int& ch) {
    x = 0, y = 0, cw = w, ch = h;
    if (w <= 0 || h <= 0) return;
    int targetH = int(std::lround(w * 9.0 / 16.0));
    if (std::abs(targetH - h) <= 2) return;
    if (targetH < h) {
        y = (h - targetH) / 2;
        ch = targetH;
        return;
    }
    int targetW = int(std::lround(h * 16.0 / 9.0));
    x = (w - targetW) / 2;
    cw = targetW;
}

bool resampleBgra(const Frame& src, int cx, int cy, int cw, int ch, int dw, int dh, Frame& out) {
    if (src.empty() || cw <= 0 || ch <= 0 || dw <= 0 || dh <= 0 || cx < 0 || cy < 0 || cx + cw > src.w ||
        cy + ch > src.h)
        return false;
    std::vector<Tap> tx, ty;
    std::vector<int> sx, sy;
    buildTaps(cw, dw, cx, tx, sx);
    buildTaps(ch, dh, cy, ty, sy);
    // horizontal: rows cy..cy+ch -> tmp (dw x ch)
    std::vector<uint8_t> tmp(size_t(dw) * size_t(ch) * 4);
    const size_t sstride = size_t(src.w) * 4;
    for (int y = 0; y < ch; ++y) {
        const uint8_t* row = &src.bgra[size_t(cy + y) * sstride];
        uint8_t* o = &tmp[size_t(y) * size_t(dw) * 4];
        for (int d = 0; d < dw; ++d) {
            float b = 0, g = 0, r = 0;
            for (int k = sx[size_t(d)]; k < sx[size_t(d) + 1]; ++k) {
                const uint8_t* p = row + size_t(tx[size_t(k)].idx) * 4;
                const float w = tx[size_t(k)].w;
                b += p[0] * w, g += p[1] * w, r += p[2] * w;
            }
            o[d * 4 + 0] = clamp8(b), o[d * 4 + 1] = clamp8(g), o[d * 4 + 2] = clamp8(r), o[d * 4 + 3] = 255;
        }
    }
    // vertical: tmp -> out (dw x dh); tap indices are absolute source rows, tmp row = idx - cy
    out.w = dw;
    out.h = dh;
    out.bgra.assign(size_t(dw) * size_t(dh) * 4, 0);
    const size_t tstride = size_t(dw) * 4;
    for (int d = 0; d < dh; ++d) {
        uint8_t* o = &out.bgra[size_t(d) * tstride];
        std::vector<float> acc(size_t(dw) * 3, 0.f);
        for (int k = sy[size_t(d)]; k < sy[size_t(d) + 1]; ++k) {
            const uint8_t* row = &tmp[size_t(ty[size_t(k)].idx - cy) * tstride];
            const float w = ty[size_t(k)].w;
            for (int x = 0; x < dw; ++x) {
                acc[size_t(x) * 3 + 0] += row[x * 4 + 0] * w;
                acc[size_t(x) * 3 + 1] += row[x * 4 + 1] * w;
                acc[size_t(x) * 3 + 2] += row[x * 4 + 2] * w;
            }
        }
        for (int x = 0; x < dw; ++x) {
            o[x * 4 + 0] = clamp8(acc[size_t(x) * 3 + 0]);
            o[x * 4 + 1] = clamp8(acc[size_t(x) * 3 + 1]);
            o[x * 4 + 2] = clamp8(acc[size_t(x) * 3 + 2]);
            o[x * 4 + 3] = 255;
        }
    }
    return true;
}

bool toHd(const Frame& raw, Frame& hd) {
    if (raw.empty()) return false;
    int x, y, cw, ch;
    centerCrop16x9(raw.w, raw.h, x, y, cw, ch);
    return resampleBgra(raw, x, y, cw, ch, kHdW, kHdH, hd);
}

Quality frameQuality(const Frame& f) {
    Quality q;
    if (f.empty()) {
        q.uniform = true;
        return q;
    }
    // Uniform: 120x68 downscale, body rows 12..67, max per-channel std-dev (daemon: < 11 -> uniform).
    Frame lowRes;
    if (resampleBgra(f, 0, 0, f.w, f.h, 120, 68, lowRes)) {
        double sum[3] = {0, 0, 0}, sq[3] = {0, 0, 0};
        int n = 0;
        for (int y = 12; y < 68; ++y)
            for (int x = 0; x < 120; ++x) {
                const uint8_t* p = &lowRes.bgra[(size_t(y) * 120 + size_t(x)) * 4];
                for (int c = 0; c < 3; ++c) {
                    sum[c] += p[c];
                    sq[c] += double(p[c]) * p[c];
                }
                ++n;
            }
        for (int c = 0; c < 3; ++c) {
            double m = sum[c] / n;
            q.maxStd = std::max(q.maxStd, std::sqrt(std::max(0.0, sq[c] / n - m * m)));
        }
    }
    q.uniform = q.maxStd < kUniformStd;
    // Edge energy: 480x270 grey (ITU-R 601 luma, like PIL "L"), FIND_EDGES kernel, crop (2,2,478,268).
    Frame g;
    if (!resampleBgra(f, 0, 0, f.w, f.h, 480, 270, g)) return q;
    std::vector<float> L(480u * 270u);
    double lsum = 0;
    for (size_t i = 0; i < L.size(); ++i) {
        const uint8_t* p = &g.bgra[i * 4];
        L[i] = (p[2] * 299.f + p[1] * 587.f + p[0] * 114.f) / 1000.f;
        lsum += L[i];
    }
    q.mean = lsum / double(L.size());
    double esum = 0;
    int en = 0;
    for (int y = 2; y < 268; ++y)
        for (int x = 2; x < 478; ++x) {
            float c = L[size_t(y) * 480 + size_t(x)] * 9.f;
            float s = 0;
            for (int dy = -1; dy <= 1; ++dy)
                for (int dx = -1; dx <= 1; ++dx) s += L[size_t(y + dy) * 480 + size_t(x + dx)];
            float v = c - s;  // 8*center - neighbours
            esum += v < 0 ? 0 : (v > 255 ? 255 : v);
            ++en;
        }
    q.edge = esum / en;
    q.ok = !q.uniform && q.edge >= kMinEdge && q.mean >= kMinMean;
    return q;
}

// =====================================================================================================
// Capture + live cache
// =====================================================================================================
namespace {
// g_captureLock held. D3D12 Present readback when usable, else (only then) the screen BitBlt.
GrabStatus captureRaw(Frame& out) {
    if (g_shutdown.load()) return GrabStatus::Failed;
    if (g_testSource) return g_testSource(out) ? GrabStatus::Ok : GrabStatus::Failed;
#ifdef _WIN32
    if (dx::active()) {
        const GrabStatus st = dx::freshFrame(out);
        if (st != GrabStatus::Unsupported) return st;  // black / loading frames are left to the quality gate
    }
    HWND h = findGameWindow();
    if (!h) return GrabStatus::NoWindow;
    Frame f;
    const GrabStatus st = grabScreenRect(h, f);
    if (st != GrabStatus::Ok) return st;
    double mean = 0.0;
    if (looksUniform(f, &mean) && mean < 16.0) {
        // The compositor does not expose the game's swapchain to screen reads: no shot at all (never a black
        // JPEG, never a fallback that touches the game window).
        if (!g_loggedBlack.exchange(true)) logLine("BitBlt returned black frame; screenshot disabled cleanly");
        return GrabStatus::Black;
    }
    out = std::move(f);  // a uniform non-black frame (white fade...) is rejected by the quality gate
    return GrabStatus::Ok;
#elif defined(DEARDIARY_PENGVIN)
    ddp::RawFrame raw;  // the next presented frame, read back by the host
    if (!ddp::grabFrame(raw)) return GrabStatus::Failed;
    out.w = raw.w;
    out.h = raw.h;
    out.bgra = std::move(raw.bgra);
    return GrabStatus::Ok;
#else
    (void)out;
    return GrabStatus::Failed;
#endif
}
}  // namespace

// On demand only: the next presented frame (D3D12 hook) or one screen BitBlt of the game's client rectangle.
bool captureGameFrame(Frame& out) {
    ensureD3D12Hooks();
    Guard cg(g_captureLock);
    return captureRaw(out) == GrabStatus::Ok;
}

bool init() {
    g_shutdown.store(false);
#ifdef _WIN32
    Guard g(g_captureLock);
    return ensureGdiplus();  // the D3D12 hooks are installed lazily by the worker (ensureD3D12Hooks)
#else
    return true;
#endif
}

bool ensureD3D12Hooks() {
#ifdef _WIN32
    if (dx::installed()) return true;
    if (g_testSource || g_shutdown.load() || dx::g_hookState.load() == int(dx::HookState::GaveUp)) return false;
    if (realMs() < dx::g_nextInstallMs.load()) return false;
    Guard cg(g_captureLock);
    if (dx::installed()) return true;
    if (g_shutdown.load() || realMs() < dx::g_nextInstallMs.load()) return false;
    switch (dx::installHooks()) {
        case dx::InstallResult::Ok:
            dx::g_hookState.store(int(dx::HookState::Installed), std::memory_order_release);
            dx::g_installFailures = 0;
            logLine("D3D12 Present/ResizeBuffers/ExecuteCommandLists hooks installed");
            return true;
        case dx::InstallResult::NotYet:
            dx::g_nextInstallMs.store(realMs() + 5000);  // d3d12.dll not loaded by the game yet
            return false;
        case dx::InstallResult::Hung:  // a probe thread is stuck in the driver: never start a second one
            dx::g_probeHung = true;
            dx::g_hookState.store(int(dx::HookState::GaveUp));
            logLine("D3D12 hook install gave up (probe hung): screen BitBlt only");
            return false;
        case dx::InstallResult::Failed:
            if (++dx::g_installFailures >= dx::kMaxInstallFailures) {
                dx::g_hookState.store(int(dx::HookState::GaveUp));
                logLine("D3D12 hook install gave up: screen BitBlt only");
            } else {
                dx::g_nextInstallMs.store(realMs() + 10000);
            }
            return false;
    }
    return false;
#else
    return false;
#endif
}

const char* activeBackend() {
    if (g_testSource) return "test";
#ifdef _WIN32
    if (dx::active()) return "d3d12";
#elif defined(DEARDIARY_PENGVIN)
    return "PengVIn card grab";
#endif
    return "bitblt";
}

uint64_t presentCount() {
#ifdef _WIN32
    return dx::g_presentSeq.load(std::memory_order_relaxed);
#elif defined(DEARDIARY_PENGVIN)
    return ddp::frameCount();
#else
    return 0;
#endif
}

void setLogSink(void (*sink)(const char* line)) { g_logSink.store(sink, std::memory_order_release); }

void shutdown() {
    g_shutdown.store(true);
    Guard cg(g_captureLock);  // waits for an in-flight grab/encode only
#ifdef _WIN32
    dx::shutdownLocked();  // unhook, drain, wait for the GPU copies (bounded), release the COM objects
#endif
    {
        Guard g(g_cacheLock);
        freeFrame(g_live.live);
        g_live = LiveState{};
    }
#ifdef _WIN32
    if (g_gdipStarted) {
        Gdiplus::GdiplusShutdown(g_gdipToken);
        g_gdipStarted = false;
        g_haveJpegClsid = false;
        g_gdipToken = 0;
    }
#endif
}

void invalidateLiveFrame() {
    Guard g(g_cacheLock);
    freeFrame(g_live.live);
    g_live.hasLive = false;
}

#ifdef _WIN32
namespace {
// Pre-pause frame from the GPU snapshots (g_captureLock held). The in-world flag lags the real pause by up to
// ~400 ms, so snapshots taken >= kPauseLagMs before the last in-world tick are certainly pre-pause: newest of
// those first; the more recent ones (maybe the pause menu already) only after, oldest first, quality-gated.
bool liveFromSnapshots(float fallbackX, float fallbackY, uint64_t worldSince, uint64_t lastInWorld) {
    dx::SnapInfo si[2];
    dx::snapInfos(si);
    const uint64_t now = realMs();
    const uint64_t cutoff = lastInWorld > kPauseLagMs ? lastInWorld - kPauseLagMs : 0;
    std::vector<dx::SnapInfo> safe, late;
    for (const dx::SnapInfo& s : si) {
        if (s.gen == 0 || s.atMs < worldSince || now - s.atMs > kLiveMaxAgeMs) continue;
        (s.atMs <= cutoff ? safe : late).push_back(s);
    }
    std::sort(safe.begin(), safe.end(), [](const dx::SnapInfo& a, const dx::SnapInfo& b) { return a.atMs > b.atMs; });
    std::sort(late.begin(), late.end(), [](const dx::SnapInfo& a, const dx::SnapInfo& b) { return a.atMs < b.atMs; });
    safe.insert(safe.end(), late.begin(), late.end());
    for (const dx::SnapInfo& s : safe) {
        if (g_shutdown.load()) return false;
        Frame raw, hd;
        if (!dx::readbackSlot(s.slot, s.gen, raw) || !toHd(raw, hd)) continue;
        if (!frameQuality(hd).ok) continue;
        const uint64_t age = realMs() - s.atMs, c = clockMs();
        Guard g(g_cacheLock);
        g_live.live.w = hd.w;
        g_live.live.h = hd.h;
        g_live.live.bgra.swap(hd.bgra);
        g_live.hasLive = true;
        g_live.liveAt = c > age ? c - age : 0;
        g_live.lpx = s.hasPos ? s.px : fallbackX;
        g_live.lpy = s.hasPos ? s.py : fallbackY;
        return true;
    }
    return false;
}
}  // namespace
#endif

#ifdef DEARDIARY_PENGVIN
namespace {
// liveFromSnapshots() on the frames read back by the host: the newest one that is certainly from before the pause
// first, then the later ones, quality-gated.
void liveFromHostSnapshots(float fallbackX, float fallbackY, uint64_t worldSince, uint64_t lastInWorld) {
    Guard cg(g_captureLock);
    const uint64_t cutoff = lastInWorld > kPauseLagMs ? lastInWorld - kPauseLagMs : 0;
    std::vector<ddp::RawFrame> frames = ddp::takeSnapshots();
    std::sort(frames.begin(), frames.end(), [cutoff](const ddp::RawFrame& a, const ddp::RawFrame& b) {
        const bool safeA = a.atMs <= cutoff, safeB = b.atMs <= cutoff;
        if (safeA != safeB) return safeA;
        return safeA ? a.atMs > b.atMs : a.atMs < b.atMs;
    });
    for (ddp::RawFrame& s : frames) {
        if (g_shutdown.load()) return;
        const uint64_t age = realMs() - s.atMs;
        if (s.atMs < worldSince || age > kLiveMaxAgeMs) continue;
        Frame raw, hd;
        raw.w = s.w;
        raw.h = s.h;
        raw.bgra = std::move(s.bgra);
        if (!toHd(raw, hd) || !frameQuality(hd).ok) continue;
        const uint64_t c = clockMs();
        const bool hasPos = std::isfinite(s.px) && std::isfinite(s.py);
        Guard g(g_cacheLock);
        g_live.live.w = hd.w;
        g_live.live.h = hd.h;
        g_live.live.bgra.swap(hd.bgra);
        g_live.hasLive = true;
        g_live.liveAt = c > age ? c - age : 0;
        g_live.lpx = hasPos ? s.px : fallbackX;
        g_live.lpy = hasPos ? s.py : fallbackY;
        return;
    }
}
}  // namespace
#endif

// In world this records the position and (D3D12 path, kPrearmIntervalMs > 0) asks the Present hook for one
// GPU-only VRAM snapshot every kPrearmIntervalMs: no CPU readback, no window message, no flash. On the
// in-world -> out-of-world edge (pause menu / fade / S-L GUI opening) exactly one pre-pause frame is read back
// from those snapshots; without the D3D12 path, one screen BitBlt is taken instead. Either way it becomes the
// live frame only if it passes the quality gate (pause-menu blur, fades and black frames are rejected).
void updateLiveFrameIfDue(bool inWorld, float px, float py) {
    if (g_shutdown.load()) return;
    ensureD3D12Hooks();  // lazy, rate limited; worker thread (P0-3)
    float sx = 0.f, sy = 0.f;
    uint64_t worldSince = 0, lastInWorld = 0;
    bool prearm = false;
    {
        Guard g(g_cacheLock);
        const bool posOk = std::isfinite(px) && std::isfinite(py);
        // P2-27: a cached frame far from where the player is now (Load, teleport) is useless.
        if (g_live.hasLive && posOk && dist2d(px, py, g_live.lpx, g_live.lpy) > kLiveMaxDistM) {
            freeFrame(g_live.live);
            g_live.hasLive = false;
        }
        if (inWorld) {
            const uint64_t now = realMs();
            if (!g_live.wasInWorld) g_live.worldSinceReal = now;
            g_live.wasInWorld = true;
            g_live.lastInWorldReal = now;
            if (posOk) {
                g_live.haveWorldPos = true;
                g_live.wpx = px;
                g_live.wpy = py;
                if (kPrearmIntervalMs > 0 && now - g_live.lastPrearmReal >= kPrearmIntervalMs) {
                    g_live.lastPrearmReal = now;
                    prearm = true;
                }
            }
        } else {
            if (!g_live.wasInWorld) return;  // still out of world: nothing to do (no retries, no polling)
            g_live.wasInWorld = false;       // edge consumed: one shot per pause
            if (!g_live.haveWorldPos) return;
            sx = g_live.wpx;
            sy = g_live.wpy;
            worldSince = g_live.worldSinceReal;
            lastInWorld = g_live.lastInWorldReal;
        }
    }
#ifdef _WIN32
    if (inWorld) {
        if (prearm && !g_testSource && dx::active()) dx::requestSnapshot(true, px, py, 500);
        return;
    }
    if (!g_testSource && dx::installed() && kPrearmIntervalMs > 0) {
        Guard cg(g_captureLock);
        if (g_shutdown.load()) return;
        if (liveFromSnapshots(sx, sy, worldSince, lastInWorld)) return;
        // D3D12 usable but no good pre-pause snapshot: what is on screen now is the pause menu, do not grab it.
        if (dx::active()) return;
    }
#elif defined(DEARDIARY_PENGVIN)
    if (inWorld) {
        if (prearm && !g_testSource) ddp::requestSnapshot(px, py);
        return;
    }
    if (!g_testSource) {
        // Same rule as the D3D12 snapshots: what is on screen now is the pause menu, do not grab it.
        liveFromHostSnapshots(sx, sy, worldSince, lastInWorld);
        return;
    }
#else
    (void)prearm, (void)worldSince, (void)lastInWorld;
    if (inWorld) return;
#endif
    Frame hd;
    Quality q;
    double score;
    {
        Guard cg(g_captureLock);
        if (g_shutdown.load()) return;
        score = grabHd(hd, &q);
    }
    if (score < 0 || !q.ok || g_shutdown.load()) return;  // failed / black / pause blur: keep the old frame
    Guard g(g_cacheLock);
    g_live.live.w = hd.w;
    g_live.live.h = hd.h;
    g_live.live.bgra.swap(hd.bgra);
    g_live.hasLive = true;
    g_live.liveAt = clockMs();
    g_live.lpx = sx;
    g_live.lpy = sy;
}

bool takeLiveFrameFor(float px, float py, Frame& out, uint64_t* ageMs) {
    Guard g(g_cacheLock);
    if (!g_live.hasLive) return false;
    const uint64_t age = clockMs() - g_live.liveAt;
    if (age > kLiveMaxAgeMs) {
        freeFrame(g_live.live);
        g_live.hasLive = false;
        return false;
    }
    if (std::isfinite(px) && std::isfinite(py) && dist2d(px, py, g_live.lpx, g_live.lpy) > kLiveMaxDistM) {
        freeFrame(g_live.live);  // P2-27
        g_live.hasLive = false;
        return false;
    }
    out = g_live.live;
    if (ageMs) *ageMs = age;
    return true;
}

#ifdef DEARDIARY_PENGVIN
static constexpr wchar_t kPathSep = L'/';
#else
static constexpr wchar_t kPathSep = L'\\';
#endif

std::string saveShotForEntry(const std::wstring& shotsDir, const std::string& entryId, bool isManualSave, float px,
                             float py) {
    if (g_shutdown.load() || !isSafeName(entryId) || shotsDir.empty()) return "";
    ensureD3D12Hooks();  // lazy, rate limited (worker thread)
    Frame hd;
    bool have = isManualSave && takeLiveFrameFor(px, py, hd);
    Guard cg(g_captureLock);
    if (g_shutdown.load()) return "";
    if (!have) {
        // On demand now (QuickSave / checkpoint / snapshot / no usable cache): next presented frame via the D3D12
        // hook, else a screen BitBlt; best of 2 attempts. BitBlt black (compositor hides the swapchain), not
        // foreground, our card over the game -> "" (no shot).
        double best = -1;
        bool bestUniform = true;
        for (int i = 0; i < 2; ++i) {
            Frame f;
            Quality q;
            GrabStatus st = GrabStatus::Failed;
            double s = grabHd(f, &q, &st);
            if (st == GrabStatus::Black || st == GrabStatus::NoWindow || st == GrabStatus::NotForeground) break;
            if (s > best) {
                best = s;
                bestUniform = q.uniform;
                hd = std::move(f);
            }
            if (q.ok) break;
            if (i == 0) sleepMs(300);
        }
        if (best < 0 || hd.empty() || bestUniform) return "";
    }
    Frame thumb;
    if (!resampleBgra(hd, 0, 0, hd.w, hd.h, kThumbW, kThumbH, thumb)) return "";
    ensureDir(shotsDir);
    std::wstring base = shotsDir;
    if (!base.empty() && base.back() != L'\\' && base.back() != L'/') base += kPathSep;
    const std::wstring wid(entryId.begin(), entryId.end());  // ASCII-only (isSafeName)
    if (!encodeJpeg(hd, base + wid + L"_hd.jpg", kHdQuality)) return "";
    if (!encodeJpeg(thumb, base + wid + L".jpg", kThumbQuality)) return "";
    return "shots/" + entryId + ".jpg";
}

// ---------------------------------------------------------------- Leonida minimap (ex daemon, PIL)
#ifdef _WIN32
namespace {
std::wstring widen(const std::string& s) {
    if (s.empty()) return std::wstring();
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0);
    std::wstring w(size_t(n > 0 ? n : 0), L'\0');
    if (n > 0) MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), &w[0], n);
    return w;
}
Gdiplus::Color regionColor(const std::string& r, bool& known) {
    struct RC { const char* n; BYTE r, g, b; };
    static const RC kRc[] = {{"Vice City", 235, 105, 165},   {"Leonida Keys", 64, 214, 200}, {"Towns", 230, 195, 95},
                             {"Grassrivers", 95, 200, 130},  {"Mount Kalaga", 235, 145, 85}, {"Port Gellhorn", 110, 165, 245},
                             {"Ambrosia", 195, 140, 245}};
    for (const RC& c : kRc)
        if (r == c.n) {
            known = true;
            return Gdiplus::Color(255, c.r, c.g, c.b);
        }
    known = false;
    return Gdiplus::Color(255, 140, 175, 215);
}
// First installed family of a short list (Windows / Proton / Wine); null = use the generic sans serif.
std::unique_ptr<Gdiplus::FontFamily> pickFamily() {
    for (const wchar_t* n : {L"Segoe UI", L"Arial", L"Tahoma", L"DejaVu Sans", L"Liberation Sans"}) {
        std::unique_ptr<Gdiplus::FontFamily> f(new Gdiplus::FontFamily(n));
        if (f->GetLastStatus() == Gdiplus::Ok && f->IsAvailable()) return f;
    }
    return nullptr;
}
void drawShadowedText(Gdiplus::Graphics& g, const std::wstring& t, const Gdiplus::Font& font, float x, float y,
                      const Gdiplus::Color& col, const Gdiplus::StringFormat& sf) {
    Gdiplus::SolidBrush shadow(Gdiplus::Color(255, 5, 8, 16)), fill(col);
    g.DrawString(t.c_str(), int(t.size()), &font, Gdiplus::PointF(x + 1.f, y + 1.f), &sf, &shadow);
    g.DrawString(t.c_str(), int(t.size()), &font, Gdiplus::PointF(x, y), &sf, &fill);
}
}  // namespace
#endif

bool renderMinimapJpeg(const std::wstring& path, const std::vector<MapPoint>& pts, double minX, double maxX, double minY,
                       double maxY) {
    if (pts.empty() || !(maxX > minX) || !(maxY > minY)) return false;
#ifdef _WIN32
    Guard cg(g_captureLock);
    if (!ensureGdiplus()) return false;
    const int W = kMinimapW, H = kMinimapH;
    Frame f;
    {
        Gdiplus::Bitmap bmp(W, H, PixelFormat32bppRGB);
        if (bmp.GetLastStatus() != Gdiplus::Ok) return false;
        {
            Gdiplus::Graphics g(&bmp);
            g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
            g.SetTextRenderingHint(Gdiplus::TextRenderingHintAntiAliasGridFit);
            g.Clear(Gdiplus::Color(255, 9, 18, 34));
            auto toPx = [&](double x, double y) {
                return Gdiplus::PointF(float((x - minX) / (maxX - minX) * W), float((1.0 - (y - minY) / (maxY - minY)) * H));
            };
            Gdiplus::Pen grid(Gdiplus::Color(255, 18, 34, 58), 1.f);
            for (double gx = std::ceil(minX / 2000.0) * 2000.0; gx < maxX; gx += 2000.0) {
                const float px = toPx(gx, minY).X;
                g.DrawLine(&grid, px, 0.f, px, float(H));
            }
            for (double gy = std::ceil(minY / 2000.0) * 2000.0; gy < maxY; gy += 2000.0) {
                const float py = toPx(minX, gy).Y;
                g.DrawLine(&grid, 0.f, py, float(W), py);
            }
            Gdiplus::SolidBrush halo1(Gdiplus::Color(255, 22, 37, 60)), halo2(Gdiplus::Color(255, 29, 48, 76));
            for (const MapPoint& p : pts) {
                const Gdiplus::PointF q = toPx(p.x, p.y);
                g.FillEllipse(&halo1, q.X - 14.f, q.Y - 14.f, 28.f, 28.f);
            }
            for (const MapPoint& p : pts) {
                const Gdiplus::PointF q = toPx(p.x, p.y);
                g.FillEllipse(&halo2, q.X - 7.f, q.Y - 7.f, 14.f, 14.f);
            }
            std::map<std::string, std::vector<Gdiplus::PointF>> regionPts, districtPts;
            for (const MapPoint& p : pts) {
                const Gdiplus::PointF q = toPx(p.x, p.y);
                bool known = false;
                Gdiplus::SolidBrush b(regionColor(p.region, known));
                g.FillEllipse(&b, q.X - 2.f, q.Y - 2.f, 4.f, 4.f);  // PIL fills the inclusive [-1.5, +1.5] box: ~4 px
                if (!p.region.empty()) regionPts[p.region].push_back(q);
                if (!p.district.empty()) districtPts[p.district].push_back(q);
            }

            std::unique_ptr<Gdiplus::FontFamily> fam = pickFamily();
            const Gdiplus::FontFamily* useFam = fam ? fam.get() : Gdiplus::FontFamily::GenericSansSerif();
            Gdiplus::Font font(useFam, 13.f, Gdiplus::FontStyleBold, Gdiplus::UnitPixel);
            Gdiplus::Font fontSm(useFam, 11.f, Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);
            Gdiplus::StringFormat sf;
            sf.SetAlignment(Gdiplus::StringAlignmentCenter);
            sf.SetLineAlignment(Gdiplus::StringAlignmentCenter);

            std::vector<std::pair<std::string, const std::vector<Gdiplus::PointF>*>> regs;
            for (const auto& kv : regionPts) regs.push_back({kv.first, &kv.second});
            std::stable_sort(regs.begin(), regs.end(),
                             [](const auto& a, const auto& b) { return a.second->size() > b.second->size(); });
            for (const auto& r : regs) {
                if (r.second->size() < 12) continue;
                double cx = 0, cy = 0;
                for (const Gdiplus::PointF& q : *r.second) cx += q.X, cy += q.Y;
                cx /= double(r.second->size());
                cy /= double(r.second->size());
                std::wstring label = widen(r.first);
                for (wchar_t& c : label) c = wchar_t(towupper(c));
                bool known = false;
                Gdiplus::Color col = regionColor(r.first, known);
                if (!known) col = Gdiplus::Color(255, 200, 215, 235);
                drawShadowedText(g, label, font, float(cx), float(cy), col, sf);
            }
            auto kl = districtPts.find("Key Lento");
            if (kl != districtPts.end() && kl->second.size() >= 5) {
                double cx = 0, cy = 0;
                for (const Gdiplus::PointF& q : kl->second) cx += q.X, cy += q.Y;
                cx /= double(kl->second.size());
                cy = cy / double(kl->second.size()) + 14.0;
                drawShadowedText(g, L"KEY LENTO", fontSm, float(cx), float(cy), Gdiplus::Color(255, 115, 230, 220), sf);
            }
            Gdiplus::SolidBrush north(Gdiplus::Color(255, 190, 210, 235));
            g.DrawString(L"N", 1, &font, Gdiplus::PointF(float(W - 18), 16.f), &sf, &north);
            Gdiplus::PointF tri[3] = {{float(W - 18), 25.f}, {float(W - 22), 33.f}, {float(W - 14), 33.f}};
            g.FillPolygon(&north, tri, 3);
        }
        Gdiplus::Rect rc(0, 0, W, H);
        Gdiplus::BitmapData bd;
        if (bmp.LockBits(&rc, Gdiplus::ImageLockModeRead, PixelFormat32bppRGB, &bd) != Gdiplus::Ok) return false;
        f.w = W;
        f.h = H;
        f.bgra.resize(size_t(W) * size_t(H) * 4);
        for (int y = 0; y < H; ++y)
            std::memcpy(&f.bgra[size_t(y) * size_t(W) * 4], static_cast<const uint8_t*>(bd.Scan0) + ptrdiff_t(y) * bd.Stride,
                        size_t(W) * 4);
        bmp.UnlockBits(&bd);
    }
    return encodeJpeg(f, path, kMinimapQuality);
#elif defined(DEARDIARY_PENGVIN)
    Frame f;
    f.w = kMinimapW;
    f.h = kMinimapH;
    return ddp::renderMinimapBgra(pts, minX, maxX, minY, maxY, f.w, f.h, f.bgra) && encodeJpeg(f, path, kMinimapQuality);
#else
    (void)path;
    return false;  // drawing needs GDI+; the Linux test build only checks the inputs
#endif
}

namespace testing {
void setFrameSource(std::function<bool(Frame&)> src) { g_testSource = std::move(src); }
void setClock(std::function<uint64_t()> clockMsFn) { g_testClock = std::move(clockMsFn); }
void setEncoder(std::function<bool(const Frame&, const std::wstring&, int)> enc) { g_testEncoder = std::move(enc); }
void reset() {
    g_testSource = nullptr;
    g_testClock = nullptr;
    g_testEncoder = nullptr;
    g_shutdown.store(false);
    g_loggedBlack.store(false);
    Guard g(g_cacheLock);
    freeFrame(g_live.live);
    g_live = LiveState{};
}
}  // namespace testing

}  // namespace deardiary_capture
