// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 githmagl - Dear Diary, https://github.com/githmagl/dear-diary (additional terms: NOTICE.md)
// Dear Diary v3.0 - in-process game screenshot capture, no KDE portal, no spectacle, no /dev/shm, no external
// tool: works the same on Windows, Linux/Proton (vkd3d-proton + DXVK dxgi) and Steam Deck.
//
// * Primary source (zero flash): D3D12 backbuffer readback on IDXGISwapChain::Present. Lazily (first worker
//   tick, never from DllMain: P0-3) a hidden probe window + D3D12 device + DIRECT queue + flip swapchain are
//   created once, only to read the shared class vtables, then released. Patched slots (VirtualProtect, restored
//   in shutdown()): IDXGISwapChain::Present (8), ResizeBuffers (13), IDXGISwapChain1::Present1 (22),
//   IDXGISwapChain3::SetColorSpace1 (38) + ResizeBuffers1 (39), ID3D12CommandQueue::ExecuteCommandLists (10).
//   The present queue is IDXGISwapChain::GetDevice(ID3D12CommandQueue) (works on Windows and DXVK); the
//   ExecuteCommandLists hook only supplies a DIRECT queue on the same device if that fails.
//   - Normal frames: the Present hook reads one atomic bool and calls the original (no lock, no COM call).
//   - On request, inside the next Present (render thread, never blocks): backbuffer PRESENT -> COPY_SOURCE,
//     CopyResource into a private VRAM snapshot texture (2-slot ring), back to PRESENT, Signal(fence). GPU-only.
//   - The worker thread (never Present) copies a snapshot into a READBACK buffer on the same queue, waits on its
//     own fence (bounded), Map()s it and converts to BGRA: R8G8B8A8 / B8G8R8A8 / B8G8R8X8 (+ _SRGB),
//     R10G10B10A2 (SDR: >>2, HDR10 PQ/BT.2020 after SetColorSpace1: PQ decode + 2020->709 + soft shoulder),
//     R16G16B16A16_FLOAT (scRGB, same shoulder). Unsupported format -> screen BitBlt fallback.
//   - Pre-pause frame: while in world the worker asks for one GPU-only snapshot every kPrearmIntervalMs (a
//     VRAM->VRAM copy, no CPU readback). The in-world flag lags the real pause by up to ~400 ms (UI heartbeat),
//     so on the in-world -> out-of-world edge the newest snapshot taken >= kPauseLagMs before the last in-world
//     tick is read back (then the others, quality-gated): it shows the world, not the pause menu.
//     kPrearmIntervalMs = 0 = pure on-demand (the edge grab then sees the pause menu; the gate rejects blur).
//   - Our own S/L card and ViceHook's overlay are separate windows: they are never in the backbuffer, and the
//     game does not need to be in the foreground.
// * Fallback only while the D3D12 path is not usable (hooks not installed / no Present in the last 2 s /
//   unsupported swapchain): BitBlt of the game's client rectangle from the SCREEN DC (GetDC(nullptr)). Nothing
//   is ever sent to the game window: no PrintWindow, no GetDC(hwnd), no WM_PRINT / WM_PAINT / WM_ERASEBKGND
//   (PrintWindow on the D3D12/Wine window caused the periodic white flash). Skipped when another process owns
//   the foreground or our S/L card covers the game. Black screen read (Xwayland rootless) -> no shot.
// * Any resolution / aspect: frames are centre-cropped to 16:9 (Steam Deck 1280x800 -> 1280x720) and
//   resampled to HD 1920x1080 (q92) + thumbnail 960x540 (q88), area filter down / bilinear up.
// * Pre-pause live frame: one 1920x1080 BGRA buffer in RAM (never on disk), kept only if it passes the quality
//   gate (not uniform, not dark, enough edge energy: pause-menu blur / fades / black frames are rejected). It is
//   tagged with the in-world position of its snapshot: a manual save more than kLiveMaxDistM away (e.g. right
//   after a Load) does not reuse it (P2-27).
// * Threading: callable from any thread (internally serialized). Call init()/shutdown() from the worker
//   thread or kerosene_addon_shutdown - NEVER from DllMain (GdiplusStartup/Shutdown, D3D12/DXGI device and
//   window creation are not loader-lock safe; P0-3). shutdown() restores the vtables (only if nobody chained a
//   hook on top of ours: then they stay as pass-through), waits for in-flight hook calls and GPU copies
//   (bounded, ~hundreds of ms worst case) and releases every COM object; joins no thread.
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace deardiary_capture {

constexpr uint32_t kLiveMaxAgeMs = 60000;        // manual saves reuse frames at most this old
constexpr float kLiveMaxDistM = 60.f;            // ... taken at most this far from the save position
constexpr int kHdW = 1920, kHdH = 1080, kThumbW = 960, kThumbH = 540;
constexpr int kHdQuality = 92, kThumbQuality = 88;
// Quality gate, calibrated by the daemon on real frames: pause/fade blur <= 4.3, in-world >= 10.5.
constexpr double kMinEdge = 7.0;
constexpr double kMinMean = 14.0;
constexpr double kUniformStd = 11.0;
// D3D12 path: GPU-only pre-pause snapshot cadence while in world (0 = pure on-demand), in-world flag lag.
constexpr uint32_t kPrearmIntervalMs = 1000;
constexpr uint32_t kPauseLagMs = 450;

struct Frame {
    int w = 0, h = 0;
    std::vector<uint8_t> bgra;  // top-down, 4 bytes per pixel (B, G, R, X)
    bool empty() const { return w <= 0 || h <= 0 || bgra.size() < size_t(w) * size_t(h) * 4; }
};

struct Quality {
    bool ok = false;
    bool uniform = false;
    double edge = 0.0;    // mean FIND_EDGES energy on a 480x270 grey downscale
    double mean = 0.0;    // mean luma
    double maxStd = 0.0;  // max per-channel std-dev on a 120x68 downscale (body rows)
};

bool init();      // starts GDI+ (idempotent). Lazily called by the functions below too.
void shutdown();  // unhooks D3D12/DXGI, releases GPU objects, frees the RAM frames, GdiplusShutdown. Idempotent.

// Installs the D3D12 Present hooks if not done yet (worker thread only, never DllMain; rate limited, cheap
// once installed). updateLiveFrameIfDue() / saveShotForEntry() call it lazily. true = hooks installed.
bool ensureD3D12Hooks();
// "d3d12" (Present readback usable right now), "bitblt" (screen fallback), "test" (frame source override).
const char* activeBackend();
// Present calls seen by the D3D12 hooks so far (0 while not installed). Any thread, one relaxed atomic load: lets
// the host tell "the game renders but its scripts are frozen" (pause menu) from a whole-process stall.
uint64_t presentCount();
// Optional log sink (one line, no "\n", no prefix needed). Called from the worker thread only, never from the
// Present hook. nullptr = OutputDebugString only.
void setLogSink(void (*sink)(const char* line));

// Worker tick (every 250-1000 ms, also when not in world: that is how the in-world -> paused edge is seen).
// In world it only records the position; it never grabs periodically.
void updateLiveFrameIfDue(bool inWorld, float px, float py);

// Writes shots\<entryId>.jpg (960x540) + shots\<entryId>_hd.jpg (1920x1080); returns "shots/<entryId>.jpg"
// or "" on failure. Manual saves reuse the live frame when fresh (<= 60 s) and near (<= 60 m); otherwise
// (QuickSave, checkpoint, snapshot, empty cache) one on-demand capture is taken right now: the next presented
// frame via the D3D12 hook, else one screen BitBlt ("" if black/uniform, or for BitBlt if the game is not in the
// foreground). NaN px/py = position unknown (age check only).
std::string saveShotForEntry(const std::wstring& shotsDir, const std::string& entryId, bool isManualSave, float px,
                             float py);

void invalidateLiveFrame();  // e.g. the DLL saw a Load: drop the cached frame immediately

// ---------------------------------------------------------------- building blocks (unit-tested)
bool captureGameFrame(Frame& out);  // next presented frame (D3D12) or screen BitBlt, native res; false on failure
void centerCrop16x9(int w, int h, int& x, int& y, int& cw, int& ch);
bool resampleBgra(const Frame& src, int cx, int cy, int cw, int ch, int dw, int dh, Frame& out);
bool toHd(const Frame& raw, Frame& hd);  // 16:9 centre crop + resample to 1920x1080
Quality frameQuality(const Frame& f);
bool takeLiveFrameFor(float px, float py, Frame& out, uint64_t* ageMs = nullptr);

// Leonida minimap (replaces the daemon's PIL generate_leonida_minimap): 640x480, 2 km grid, landmark halos,
// dots coloured by region, region labels, Key Lento, north arrow. JPEG q90 written atomically (.ddtmp).
// Bounds are the world rectangle mapped onto the image (the same numbers go into leonida_map.meta).
// Windows only (GDI+); returns false elsewhere.
constexpr int kMinimapW = 640;
constexpr int kMinimapH = 480;
constexpr int kMinimapQuality = 90;
struct MapPoint {
    double x = 0, y = 0;
    std::string region, district;
};
bool renderMinimapJpeg(const std::wstring& path, const std::vector<MapPoint>& pts, double minX, double maxX, double minY,
                       double maxY);

namespace testing {
void setFrameSource(std::function<bool(Frame&)> src);  // replaces the window grab
void setClock(std::function<uint64_t()> clockMs);
void setEncoder(std::function<bool(const Frame&, const std::wstring& path, int quality)> enc);
void reset();
}  // namespace testing

}  // namespace deardiary_capture
