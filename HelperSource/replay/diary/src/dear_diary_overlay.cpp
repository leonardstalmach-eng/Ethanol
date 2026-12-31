// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 githmagl - Dear Diary, https://github.com/githmagl/dear-diary (additional terms: NOTICE.md)
// Kerosene - Save Diary Native Overlay Window:
// Independent Win32 layered (WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOPMOST | WS_EX_NOACTIVATE)
// GDI+ overlay drawn directly over the right-hand detail card of GTA VI's native Save/Load screen.
//
// Why an independent layered window instead of ViceHook's drawRect/drawImage:
//   ViceHook only runs plugin script fibers (and flushes its overlay list) when a gameplay script
//   calls PLAYER_PED_ID. In the Main Menu and inside the ESC Pause -> Game -> Save/Load menu,
//   gameplay scripts are paused, so ViceHook's draw() never executes there. This lightweight
//   GDI+ layered window (the same Win32 mechanism ViceHook itself uses via UpdateLayeredWindow)
//   updates live at 30 Hz directly from savediary's own thread in Main Menu, Pause, and Save/Load.
//
// Interactive GUI (search bar, inline label editor, clickable pager):
//   The window stays click-through and never takes focus: no WM_NCHITTEST / activation tricks, which
//   behave differently under Wine/Proton and gamescope. Every paint publishes the screen rectangles of
//   the card's controls; dear_diary.cpp's low-level mouse / keyboard hooks ask hitTest() and swallow the
//   clicks and keystrokes meant for the card, so GTA VI (whose layer reads the keyboard through
//   GetAsyncKeyState) never sees them, while the native slot list on the left keeps every click.
//
// v3.0 hardening:
//   * P0-3  the window class is registered with THIS module's HINSTANCE and unregistered in destroy(), so a
//           Kerosene hot reload (Insert) never creates a window whose wndProc lives in an unloaded DLL.
//   * P2-22 the overlay / hit-test thread is made per-monitor DPI aware (V2, resolved dynamically from
//           user32: Windows 10 1703+ / Wine), so the card and the hit rectangles are in physical pixels,
//           the same space as the low-level mouse hook's coordinates.
//   * P2-23 the screenshot and map JPEGs are decoded once into in-memory bitmaps (cache keyed by path +
//           mtime/size, the file is not kept open) and the blinking caret only takes part in the change key
//           while a text field is being edited: no full repaint every 530 ms (Steam Deck).
#include "dear_diary_replay_ui.h"
#include <windows.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

using std::max;
using std::min;
#include <objidl.h>
#include <gdiplus.h>

namespace savediary_overlay {
namespace style = deardiary_replay_ui::style;

// Keep CardData and the hit-test interface byte-identical with the copy in dear_diary.cpp.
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

namespace {

ULONG_PTR g_gdipToken = 0;
HWND g_hwnd = nullptr;
bool g_classReg = false;
HINSTANCE g_classInst = nullptr;  // module that owns kClassName (this DLL)
std::wstring g_lastKey;
RECT g_lastRect = {};
bool g_shown = false;

// Controls published by the last paint, in screen coordinates (read by the input hook thread)
struct HitRect {
    LONG l, t, r, b;
    int hit;
};
SRWLOCK g_hitLock = SRWLOCK_INIT;
std::vector<HitRect> g_hitRects;
RECT g_hitCard = {};
bool g_hitValid = false;

constexpr wchar_t kClassName[] = L"KeroseneSaveDiaryOverlay";

void invalidateHits() {
    AcquireSRWLockExclusive(&g_hitLock);
    g_hitValid = false;
    g_hitRects.clear();
    ReleaseSRWLockExclusive(&g_hitLock);
}

void publishHits(const std::vector<HitRect>& local, int cardX, int cardY, int cardW, int cardH) {
    AcquireSRWLockExclusive(&g_hitLock);
    g_hitRects.clear();
    for (const HitRect& h : local) {
        g_hitRects.push_back(HitRect{h.l + cardX, h.t + cardY, h.r + cardX, h.b + cardY, h.hit});
    }
    g_hitCard = RECT{cardX, cardY, cardX + cardW, cardY + cardH};
    g_hitValid = true;
    ReleaseSRWLockExclusive(&g_hitLock);
}

struct FindGameCtx {
    DWORD pid;
    HWND best;
    LONG bestArea;
};

BOOL CALLBACK enumGameWinProc(HWND h, LPARAM lp) {
    auto* ctx = reinterpret_cast<FindGameCtx*>(lp);
    if (h == g_hwnd) return TRUE;
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    if (pid != ctx->pid) return TRUE;
    if (!IsWindowVisible(h) || IsIconic(h)) return TRUE;
    LONG_PTR ex = GetWindowLongPtrW(h, GWL_EXSTYLE);
    if (ex & WS_EX_LAYERED) return TRUE;  // skip ViceHook's own layered overlay window
    RECT rc{};
    if (!GetClientRect(h, &rc)) return TRUE;
    LONG w = rc.right - rc.left;
    LONG hgt = rc.bottom - rc.top;
    if (w < 640 || hgt < 360) return TRUE;
    LONG area = w * hgt;
    if (area > ctx->bestArea) {
        ctx->bestArea = area;
        ctx->best = h;
    }
    return TRUE;
}

bool getGameScreenRect(RECT* out) {
    FindGameCtx ctx{GetCurrentProcessId(), nullptr, 0};
    EnumWindows(enumGameWinProc, reinterpret_cast<LPARAM>(&ctx));
    if (!ctx.best) return false;
    RECT cr{};
    if (!GetClientRect(ctx.best, &cr)) return false;
    POINT tl{cr.left, cr.top}, br{cr.right, cr.bottom};
    ClientToScreen(ctx.best, &tl);
    ClientToScreen(ctx.best, &br);
    out->left = tl.x;
    out->top = tl.y;
    out->right = br.x;
    out->bottom = br.y;
    return (out->right - out->left) >= 640 && (out->bottom - out->top) >= 360;
}

// ---- P2-23: decoded image cache (worker thread only: update() / renderCard() / destroy()) ----
struct CachedImage {
    std::wstring path;
    uint64_t stamp = 0;               // last-write time ^ size of the decoded file
    Gdiplus::Bitmap* bmp = nullptr;   // in-memory 32bpp PARGB copy (the file is closed right after decoding)
    bool failed = false;              // decode failed for (path, stamp): don't retry every paint
};
CachedImage g_shotCache;
CachedImage g_mapCache;

uint64_t imageFileStamp(const std::wstring& path) {
    WIN32_FILE_ATTRIBUTE_DATA a{};
    if (path.empty() || !GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &a)) return 0;
    const uint64_t t = (uint64_t(a.ftLastWriteTime.dwHighDateTime) << 32) | a.ftLastWriteTime.dwLowDateTime;
    return (t ^ (uint64_t(a.nFileSizeHigh) << 32) ^ a.nFileSizeLow) | 1ull;
}

void freeCachedImage(CachedImage& c) {
    delete c.bmp;
    c = CachedImage{};
}

// Decoded image for path (nullptr if missing / undecodable). Re-decodes only when the path or the file's
// mtime / size change; the source file handle is released at once (the storage may rewrite or prune it).
Gdiplus::Bitmap* cachedImage(CachedImage& c, const std::wstring& path) {
    if (path.empty()) return nullptr;
    const uint64_t stamp = imageFileStamp(path);
    if (stamp == 0) return nullptr;
    if (c.path == path && c.stamp == stamp) return c.failed ? nullptr : c.bmp;
    freeCachedImage(c);
    c.path = path;
    c.stamp = stamp;
    Gdiplus::Bitmap* out = nullptr;
    {
        Gdiplus::Bitmap src(path.c_str());
        const UINT w = src.GetLastStatus() == Gdiplus::Ok ? src.GetWidth() : 0;
        const UINT h = src.GetLastStatus() == Gdiplus::Ok ? src.GetHeight() : 0;
        if (w > 0 && h > 0 && w <= 8192 && h <= 8192) {
            out = new Gdiplus::Bitmap(INT(w), INT(h), PixelFormat32bppPARGB);
            if (out->GetLastStatus() == Gdiplus::Ok) {
                Gdiplus::Graphics g(out);
                g.SetCompositingMode(Gdiplus::CompositingModeSourceCopy);
                g.DrawImage(&src, Gdiplus::Rect(0, 0, INT(w), INT(h)));
            } else {
                delete out;
                out = nullptr;
            }
        }
    }  // src destroyed here: file closed
    c.bmp = out;
    c.failed = (out == nullptr);
    return out;
}

// ---- P2-22: per-monitor DPI awareness for the calling thread (user32 export resolved at run time) ----
using SetThreadDpiAwarenessContextFn = void*(WINAPI*)(void*);
void makeThreadDpiAwareImpl() {
    static SetThreadDpiAwarenessContextFn fn = []() -> SetThreadDpiAwarenessContextFn {
        HMODULE u32 = GetModuleHandleW(L"user32.dll");
        return u32 ? reinterpret_cast<SetThreadDpiAwarenessContextFn>(
                         reinterpret_cast<void*>(GetProcAddress(u32, "SetThreadDpiAwarenessContext")))
                   : nullptr;
    }();
    if (!fn) return;  // pre-1703 Windows: the process-wide awareness applies
    // DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2 = -4, fallback PER_MONITOR_AWARE = -3
    if (!fn(reinterpret_cast<void*>(intptr_t(-4)))) fn(reinterpret_cast<void*>(intptr_t(-3)));
}

LRESULT CALLBACK wndProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCHITTEST) return HTTRANSPARENT;
    if (msg == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    return DefWindowProcW(h, msg, wp, lp);
}

HINSTANCE selfModule() {
    HMODULE h = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(&wndProc), &h);
    return h ? h : GetModuleHandleW(nullptr);
}

bool ensureInit() {
    static DWORD s_dpiThread = 0;
    if (s_dpiThread != GetCurrentThreadId()) {  // overlay thread (the DLL worker), before any window / rect math
        makeThreadDpiAwareImpl();
        s_dpiThread = GetCurrentThreadId();
    }
    if (!g_gdipToken) {
        Gdiplus::GdiplusStartupInput si;
        if (Gdiplus::GdiplusStartup(&g_gdipToken, &si, nullptr) != Gdiplus::Ok) return false;
    }
    if (!g_classReg) {
        // P0-3: class owned by this module (not the exe), so it can be unregistered in destroy(). A class
        // left behind by a previous instance of this module is replaced: its wndProc may point into an
        // unloaded image.
        const HINSTANCE inst = selfModule();
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = wndProc;
        wc.hInstance = inst;
        wc.lpszClassName = kClassName;
        bool ok = RegisterClassExW(&wc) != 0;
        if (!ok && GetLastError() == ERROR_CLASS_ALREADY_EXISTS) {
            UnregisterClassW(kClassName, inst);
            ok = RegisterClassExW(&wc) != 0;
        }
        if (ok) {
            g_classReg = true;
            g_classInst = inst;
        }
    }
    if (!g_hwnd && g_classReg) {
        g_hwnd = CreateWindowExW(
            WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOPMOST | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW,
            kClassName, L"", WS_POPUP, 0, 0, 10, 10, nullptr, nullptr, g_classInst, nullptr);
    }
    return g_hwnd != nullptr;
}

void pumpMessages() {
    MSG msg;
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
}

const Gdiplus::FontFamily* uiFamily(const Gdiplus::FontFamily& fam) {
    return fam.IsAvailable() ? &fam : Gdiplus::FontFamily::GenericSansSerif();
}

// Height of one text row for a given pixel size (same metric used to measure and to draw)
float rowHeight(Gdiplus::Graphics& g, float pt, bool bold) {
    Gdiplus::FontFamily fam(style::family);
    Gdiplus::Font font(uiFamily(fam), pt, bold ? Gdiplus::FontStyleBold : Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);
    return font.GetHeight(&g);
}

void drawTextLeft(Gdiplus::Graphics& g, const std::wstring& s, float x, float y, float maxW,
                  float pt, Gdiplus::Color col, bool bold = false) {
    if (s.empty() || maxW <= 1.f) return;
    Gdiplus::FontFamily fam(style::family);
    Gdiplus::Font font(uiFamily(fam), pt, bold ? Gdiplus::FontStyleBold : Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);
    Gdiplus::SolidBrush br(col);
    Gdiplus::StringFormat fmt;
    fmt.SetTrimming(Gdiplus::StringTrimmingEllipsisCharacter);
    fmt.SetFormatFlags(Gdiplus::StringFormatFlagsNoWrap);
    Gdiplus::RectF r(x, y, maxW, pt * 1.6f);
    g.DrawString(s.c_str(), -1, &font, r, &fmt, &br);
}

void drawTextRight(Gdiplus::Graphics& g, const std::wstring& s, float x, float y, float w,
                   float pt, Gdiplus::Color col) {
    if (s.empty() || w <= 1.f) return;
    Gdiplus::FontFamily fam(style::family);
    Gdiplus::Font font(uiFamily(fam), pt, Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);
    Gdiplus::SolidBrush br(col);
    Gdiplus::StringFormat fmt;
    fmt.SetAlignment(Gdiplus::StringAlignmentFar);
    fmt.SetTrimming(Gdiplus::StringTrimmingEllipsisCharacter);
    fmt.SetFormatFlags(Gdiplus::StringFormatFlagsNoWrap);
    Gdiplus::RectF r(x, y, w, pt * 1.6f);
    g.DrawString(s.c_str(), -1, &font, r, &fmt, &br);
}

// Single-line text width in pixels (0 if empty)
float measureTextW(Gdiplus::Graphics& g, const std::wstring& s, float pt, bool bold) {
    if (s.empty()) return 0.f;
    Gdiplus::FontFamily fam(style::family);
    Gdiplus::Font font(uiFamily(fam), pt, bold ? Gdiplus::FontStyleBold : Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);
    Gdiplus::StringFormat fmt(Gdiplus::StringFormat::GenericTypographic());
    fmt.SetFormatFlags(Gdiplus::StringFormatFlagsNoWrap | Gdiplus::StringFormatFlagsNoClip |
                       Gdiplus::StringFormatFlagsMeasureTrailingSpaces);
    Gdiplus::RectF box;
    g.MeasureString(s.c_str(), -1, &font, Gdiplus::PointF(0.f, 0.f), &fmt, &box);
    return box.Width;
}

// Word-wrapped text block: how many rows (1..maxRows) `s` needs inside width w
int measureRows(Gdiplus::Graphics& g, const std::wstring& s, float w, float pt, bool bold, int maxRows) {
    if (s.empty()) return 0;
    if (w <= 1.f) return 1;
    Gdiplus::FontFamily fam(style::family);
    Gdiplus::Font font(uiFamily(fam), pt, bold ? Gdiplus::FontStyleBold : Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);
    Gdiplus::StringFormat fmt;
    Gdiplus::SizeF box;
    INT chars = 0, lines = 0;
    g.MeasureString(s.c_str(), -1, &font, Gdiplus::SizeF(w, pt * 1.35f * 8.f), &fmt, &box, &chars, &lines);
    return max(1, min(maxRows, int(lines)));
}

// Draws a word-wrapped block of up to `rows` rows (ellipsis only past the last allowed row)
void drawTextBlock(Gdiplus::Graphics& g, const std::wstring& s, float x, float y, float w, int rows,
                   float pt, Gdiplus::Color col, bool bold) {
    if (s.empty() || rows <= 0 || w <= 1.f) return;
    Gdiplus::FontFamily fam(style::family);
    Gdiplus::Font font(uiFamily(fam), pt, bold ? Gdiplus::FontStyleBold : Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);
    Gdiplus::SolidBrush br(col);
    Gdiplus::StringFormat fmt;
    fmt.SetTrimming(Gdiplus::StringTrimmingEllipsisWord);
    // No StringFormatFlagsLineLimit: when a glyph (★ ▶ •) comes from a fallback font with a taller
    // line box, LineLimit silently drops the whole line. A clip keeps the block inside its rows.
    const float rowH = font.GetHeight(&g);  // == rowHeight()
    const Gdiplus::RectF r(x, y, w, rowH * float(rows) + rowH * 0.5f);
    Gdiplus::Region oldClip;
    g.GetClip(&oldClip);
    g.SetClip(Gdiplus::RectF(x - 1.f, y - 1.f, w + 2.f, rowH * float(rows) + rowH * 0.3f), Gdiplus::CombineModeIntersect);
    g.DrawString(s.c_str(), -1, &font, r, &fmt, &br);
    g.SetClip(&oldClip);
}

// Single-line text vertically centred in [y, y+h], starting at x, clipped to [clipX, clipX+clipW].
// Uses the same typographic format as measureTextW, so caret positions match the drawn glyphs.
void drawTextTypo(Gdiplus::Graphics& g, const std::wstring& s, float x, float y, float h, float clipX, float clipW,
                  float pt, Gdiplus::Color col, bool bold) {
    if (s.empty() || clipW <= 1.f) return;
    Gdiplus::FontFamily fam(style::family);
    Gdiplus::Font font(uiFamily(fam), pt, bold ? Gdiplus::FontStyleBold : Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);
    Gdiplus::SolidBrush br(col);
    Gdiplus::StringFormat fmt(Gdiplus::StringFormat::GenericTypographic());
    fmt.SetFormatFlags(Gdiplus::StringFormatFlagsNoWrap | Gdiplus::StringFormatFlagsNoClip |
                       Gdiplus::StringFormatFlagsMeasureTrailingSpaces);
    fmt.SetLineAlignment(Gdiplus::StringAlignmentCenter);
    Gdiplus::Region oldClip;
    g.GetClip(&oldClip);
    g.SetClip(Gdiplus::RectF(clipX, y, clipW, h), Gdiplus::CombineModeIntersect);
    g.DrawString(s.c_str(), -1, &font, Gdiplus::RectF(x, y, 100000.f, h), &fmt, &br);
    g.SetClip(&oldClip);
}

void iconMagnifier(Gdiplus::Graphics& g, float cx, float cy, float s, Gdiplus::Color c) {
    Gdiplus::Pen pen(c, max(1.4f, s * 0.13f));
    pen.SetStartCap(Gdiplus::LineCapRound);
    pen.SetEndCap(Gdiplus::LineCapRound);
    const float r = s * 0.28f;
    const float ox = cx - s * 0.08f, oy = cy - s * 0.08f;
    g.DrawEllipse(&pen, ox - r, oy - r, r * 2.f, r * 2.f);
    g.DrawLine(&pen, ox + r * 0.72f, oy + r * 0.72f, cx + s * 0.36f, cy + s * 0.36f);
}

void iconStar(Gdiplus::Graphics& g, float cx, float cy, float r, bool filled, Gdiplus::Color c) {
    Gdiplus::PointF pts[10];
    for (int i = 0; i < 10; ++i) {
        const float a = (-90.f + 36.f * float(i)) * 3.14159265f / 180.f;
        const float rad = (i % 2 == 0) ? r : r * 0.45f;
        pts[i] = Gdiplus::PointF(cx + std::cos(a) * rad, cy + std::sin(a) * rad);
    }
    if (filled) {
        Gdiplus::SolidBrush br(c);
        g.FillPolygon(&br, pts, 10);
    } else {
        Gdiplus::Pen pen(c, max(1.2f, r * 0.16f));
        pen.SetLineJoin(Gdiplus::LineJoinRound);
        g.DrawPolygon(&pen, pts, 10);
    }
}

void iconCross(Gdiplus::Graphics& g, float cx, float cy, float s, Gdiplus::Color c) {
    Gdiplus::Pen pen(c, max(1.4f, s * 0.14f));
    pen.SetStartCap(Gdiplus::LineCapRound);
    pen.SetEndCap(Gdiplus::LineCapRound);
    const float h = s * 0.28f;
    g.DrawLine(&pen, cx - h, cy - h, cx + h, cy + h);
    g.DrawLine(&pen, cx - h, cy + h, cx + h, cy - h);
}

void iconPencil(Gdiplus::Graphics& g, float cx, float cy, float s, Gdiplus::Color c) {
    // Body along the diagonal (top-right -> bottom-left) + a filled tip
    Gdiplus::Pen pen(c, max(1.6f, s * 0.20f));
    const float h = s * 0.34f;
    g.DrawLine(&pen, cx + h, cy - h, cx - h * 0.35f, cy + h * 0.35f);
    Gdiplus::PointF tip[3] = {Gdiplus::PointF(cx - h * 0.62f, cy + h * 0.05f),
                              Gdiplus::PointF(cx - h * 0.05f, cy + h * 0.62f),
                              Gdiplus::PointF(cx - h * 0.95f, cy + h * 0.95f)};
    Gdiplus::SolidBrush br(c);
    g.FillPolygon(&br, tip, 3);
}

void iconTriangle(Gdiplus::Graphics& g, float cx, float cy, float s, bool left, Gdiplus::Color c) {
    const float w = s * 0.26f, h = s * 0.30f;
    Gdiplus::PointF pts[3];
    if (left) {
        pts[0] = Gdiplus::PointF(cx + w * 0.6f, cy - h);
        pts[1] = Gdiplus::PointF(cx + w * 0.6f, cy + h);
        pts[2] = Gdiplus::PointF(cx - w, cy);
    } else {
        pts[0] = Gdiplus::PointF(cx - w * 0.6f, cy - h);
        pts[1] = Gdiplus::PointF(cx - w * 0.6f, cy + h);
        pts[2] = Gdiplus::PointF(cx + w, cy);
    }
    Gdiplus::SolidBrush br(c);
    g.FillPolygon(&br, pts, 3);
}

// Text field with optional caret: scrolls left so the end of the text (and the caret) stays visible
void drawInputText(Gdiplus::Graphics& g, const std::wstring& text, const std::wstring& placeholder, float x, float y,
                   float w, float h, float pt, bool bold, bool caret, Gdiplus::Color textCol, Gdiplus::Color phCol,
                   Gdiplus::Color caretCol) {
    const float caretW = max(1.5f, pt * 0.09f);
    float tw = measureTextW(g, text, pt, bold);
    float ox = x;
    if (tw + caretW + 2.f > w) ox = x + w - tw - caretW - 2.f;
    if (!text.empty()) {
        drawTextTypo(g, text, ox, y, h, x, w, pt, textCol, bold);
    } else if (!placeholder.empty()) {
        drawTextTypo(g, placeholder, x + caretW + 3.f, y, h, x, w, pt, phCol, false);
        tw = 0.f;
    }
    if (caret) {
        const float rh = rowHeight(g, pt, bold);
        const float cy = y + (h - rh) * 0.5f + rh * 0.12f;
        Gdiplus::SolidBrush cb(caretCol);
        g.FillRectangle(&cb, ox + tw + 1.f, cy, caretW, rh * 0.76f);
    }
}

void drawMinimap(Gdiplus::Graphics& g, float mx, float my, float mw, float mh,
                 const CardData& d, Gdiplus::Color pinCol) {
    Gdiplus::SolidBrush bg{Gdiplus::Color(style::strip)};
    g.FillRectangle(&bg, mx, my, mw, mh);

    if (Gdiplus::Bitmap* mapImg = cachedImage(g_mapCache, d.mapPath)) {
        g.DrawImage(mapImg, Gdiplus::RectF(mx, my, mw, mh));
    }

    if (d.hasPos && d.mapMaxX > d.mapMinX && d.mapMaxY > d.mapMinY) {
        float nx = (d.posX - d.mapMinX) / (d.mapMaxX - d.mapMinX);
        float ny = 1.0f - (d.posY - d.mapMinY) / (d.mapMaxY - d.mapMinY);
        nx = max(0.03f, min(0.97f, nx));
        ny = max(0.04f, min(0.96f, ny));
        float px = mx + nx * mw;
        float py = my + ny * mh;

        Gdiplus::SolidBrush halo(Gdiplus::Color(80, pinCol.GetR(), pinCol.GetG(), pinCol.GetB()));
        Gdiplus::SolidBrush whiteBr(Gdiplus::Color(255, 255, 255, 255));
        Gdiplus::SolidBrush pinBr(pinCol);
        g.FillEllipse(&halo, px - 12.f, py - 12.f, 24.f, 24.f);
        g.FillEllipse(&whiteBr, px - 6.5f, py - 6.5f, 13.f, 13.f);
        g.FillEllipse(&pinBr, px - 4.0f, py - 4.0f, 8.f, 8.f);
    }


}

struct InfoLine {
    const std::wstring* text;
    float pt;
    float step;  // vertical advance (already scaled)
    Gdiplus::Color col;
    bool bold;
};

// ---- Pager -------------------------------------------------------------------------------------
struct PagerLayout {
    bool on = false;
    float btnH = 0.f, numW = 0.f, arrowW = 0.f, gap = 0.f, numPt = 0.f, textPt = 0.f;
    std::vector<int> items;  // page numbers, 0 = ellipsis
    std::wstring text;       // "Pagina 2/7  ·  98 salvataggi" (dropped when the row is too narrow)
};

struct FooterLayout {
    float h = 0.f;
    float labelW = 0.f;
    int cpRows = 0, filterRows = 0, pageRows = 0;
    float cpRowH = 0.f, filterRowH = 0.f, pageRowH = 0.f;
    float cpPt = 0.f, filterPt = 0.f, pagePt = 0.f, labelPt = 0.f;
    PagerLayout pager;
};

const wchar_t* cpLabel(const CardData& d) {
    return d.checkpointBannerKind == 2 ? (d.english ? L"RESUME" : L"RIPRENDI") : L"CHECKPOINT";
}

}  // namespace

// Page buttons to show: all pages when they fit in maxNums slots, else first / last page, a window around
// the current one and ellipses (0). Always exactly min(total, maxNums) items (maxNums >= 5).
std::vector<int> pagerItems(int page, int totalPages, int maxNums) {
    std::vector<int> out;
    const int total = max(1, totalPages);
    page = max(1, min(page, total));
    maxNums = max(5, maxNums);
    if (total <= maxNums) {
        for (int i = 1; i <= total; ++i) out.push_back(i);
        return out;
    }
    if (page <= maxNums - 3) {
        for (int i = 1; i <= maxNums - 2; ++i) out.push_back(i);
        out.push_back(0);
        out.push_back(total);
    } else if (page >= total - (maxNums - 4)) {
        out.push_back(1);
        out.push_back(0);
        for (int i = total - (maxNums - 3); i <= total; ++i) out.push_back(i);
    } else {
        const int m = maxNums - 4;
        const int first = page - (m - 1) / 2;
        out.push_back(1);
        out.push_back(0);
        for (int i = first; i < first + m; ++i) out.push_back(i);
        out.push_back(0);
        out.push_back(total);
    }
    return out;
}

int hitTest(int screenX, int screenY) {
    int hit = kHitNone;
    AcquireSRWLockShared(&g_hitLock);
    if (g_hitValid && screenX >= g_hitCard.left && screenX < g_hitCard.right && screenY >= g_hitCard.top &&
        screenY < g_hitCard.bottom) {
        hit = kHitCard;
        for (const HitRect& h : g_hitRects) {
            if (screenX >= h.l && screenX < h.r && screenY >= h.t && screenY < h.b) {
                hit = h.hit;
                break;
            }
        }
    }
    ReleaseSRWLockShared(&g_hitLock);
    return hit;
}

namespace {

PagerLayout layoutPager(Gdiplus::Graphics& g, const CardData& d, float rowW, float scale) {
    PagerLayout p;
    p.on = true;
    const float us = max(scale, 0.80f);  // touch / mouse target floor on 7" 800p panels
    p.btnH = 31.f * us;
    p.gap = 4.f * us;
    p.numPt = 16.f * us;
    p.textPt = 15.f * us;
    p.arrowW = p.btnH;
    const int total = max(1, d.totalPages);
    const std::wstring widest = std::to_wstring(total);
    p.numW = max(p.btnH, measureTextW(g, widest, p.numPt, true) + 12.f * us);
    wchar_t buf[96];
    swprintf(buf, 96, d.english ? L"Page %d of %d  ·  %d saves" : L"Pagina %d di %d  ·  %d salvataggi", max(1, min(d.page, total)), total, max(0, d.totalMatching));
    p.text = buf;
    float textW = measureTextW(g, p.text, p.textPt, false) + 10.f * us;
    auto slotsFor = [&](float tw) {
        const float room = rowW - tw - 2.f * (p.arrowW + p.gap);
        return int(std::floor((room + p.gap) / (p.numW + p.gap)));
    };
    int slots = slotsFor(textW);
    if (slots < min(total, 5)) {
        swprintf(buf, 96, L"%d di %d", max(1, min(d.page, total)), total);  // compact text
        p.text = buf;
        textW = measureTextW(g, p.text, p.textPt, false) + 10.f * us;
        slots = slotsFor(textW);
        if (slots < min(total, 5)) {
            p.text.clear();
            slots = slotsFor(0.f);
        }
    }
    p.items = pagerItems(d.page, total, max(5, min(7, slots)));
    return p;
}

// Footer = up to 4 independent lines (checkpoint, filter/notice, pager, page / key hints). Each text line
// may wrap to 2 rows; the height is the exact sum, so nothing is ever clipped or drawn on top of another line.
FooterLayout layoutFooter(Gdiplus::Graphics& g, const CardData& d, float textW, float scale) {
    FooterLayout f;
    const float fs = max(scale, 0.80f);  // footer text floor: still legible on a 7" 1280x800 panel
    f.labelPt = 14.f * fs;
    f.cpPt = 15.f * fs;
    f.filterPt = 15.f * fs;
    f.pagePt = 15.f * fs;
    f.cpRowH = rowHeight(g, f.cpPt, true);
    f.filterRowH = rowHeight(g, f.filterPt, true);
    f.pageRowH = rowHeight(g, f.pagePt, false);
    const float gap = 7.f * scale;
    int lines = 0;
    float h = 0.f;
    if (!d.checkpointBanner.empty() && d.checkpointBannerKind != 0) {
        f.labelW = measureTextW(g, cpLabel(d), f.labelPt, true) + 16.f * scale;
        f.cpRows = measureRows(g, d.checkpointBanner, textW - f.labelW - 8.f * scale, f.cpPt, true, 2);
        h += max(f.cpRowH * float(f.cpRows), f.cpRowH);
        ++lines;
    }
    if (!d.filterBanner.empty()) {
        f.filterRows = measureRows(g, d.filterBanner, textW, f.filterPt, true, 2);
        h += f.filterRowH * float(f.filterRows);
        ++lines;
    }
    if (d.interactive) {
        f.pager = layoutPager(g, d, textW, scale);
        h += f.pager.btnH;
        ++lines;
    }
    if (!d.pageFooter.empty()) {
        f.pageRows = measureRows(g, d.pageFooter, textW, f.pagePt, false, 2);
        h += f.pageRowH * float(f.pageRows);
        ++lines;
    }
    f.h = lines ? (h + gap * float(lines - 1) + 18.f * scale) : 0.f;
    return f;
}

// Search bar geometry (card-local): field + ★ + ✕ square buttons on one row
struct SearchBarLayout {
    float y = 0.f, h = 0.f, fieldX = 0.f, fieldW = 0.f, starX = 0.f, clearX = 0.f, btnW = 0.f, pt = 0.f;
};

SearchBarLayout layoutSearchBar(float pad, float imgW, float barH, float scale) {
    SearchBarLayout s;
    const float us = max(scale, 0.80f);
    s.h = 38.f * us;
    s.y = barH + 7.f * scale;
    s.btnW = s.h;
    const float gap = 5.f * us;
    s.clearX = pad + imgW - s.btnW;
    s.starX = s.clearX - gap - s.btnW;
    s.fieldX = pad;
    s.fieldW = s.starX - gap - pad;
    s.pt = 18.f * us;
    return s;
}

void renderCard(const RECT& gameRc, const CardData& d, const wchar_t* dumpPngPath) {
    const int gw = gameRc.right - gameRc.left;
    const int gh = gameRc.bottom - gameRc.top;

    // GTA VI lays its pause / Save-Load UI out in a 16:9 frame. On taller screens (16:10 Steam Deck
    // 1280x800, 3:2, 4:3) that frame spans the full width and is centred vertically; on 16:9 and
    // wider we keep the ratios measured on the full window (native mission card at x=0.605..0.98).
    const float aspect = float(gw) / float(max(1, gh));
    float uiX = float(gameRc.left), uiY = float(gameRc.top), uiW = float(gw), uiH = float(gh);
    if (aspect < 16.f / 9.f - 0.02f) {
        uiH = uiW * 9.f / 16.f;
        uiY = float(gameRc.top) + (float(gh) - uiH) * 0.5f;
    }
    // Layout scale follows the limiting dimension; floor keeps text readable on 7" 800p panels.
    const float scale = max(0.70f, min(float(gh) / 1080.f, float(gw) / 1920.f));
    const float us = max(scale, 0.80f);  // interactive controls floor (mouse / touch targets)
    const int margin = max(4, int(8.f * scale));

    int cardW = max(int(340.f * scale), int(uiW * 0.378f));
    cardW = min(cardW, gw - 2 * margin);
    int cardX = int(uiX + uiW * 0.600f);
    if (cardX + cardW > int(gameRc.right) - margin) cardX = int(gameRc.right) - margin - cardW;
    if (cardX < int(gameRc.left) + margin) cardX = int(gameRc.left) + margin;
    const int cardY = int(uiY + uiH * 0.140f);
    const int maxCardH = max(120, int(uiY + uiH * .945f) - margin - cardY);

    const float pad = 16.f * scale;
    const float barH = 1.f;
    const float hdrH = 38.f * scale;  // single-row header (slots without a Dear Diary entry)
    const float imgW = float(cardW) - pad * 2.f;
    float imgH = imgW * (9.f / 16.f);
    const float mapW = min(imgW * .42f, 280.f * us);
    const float mapH = d.hasPos && !d.mapPath.empty() ? mapW * .75f : 0.f;
    const float infoX = pad + mapW + pad;
    const float infoW = float(cardW) - infoX - pad;

    // Search bar on top of every card variant (interactive only)
    const SearchBarLayout sb = layoutSearchBar(pad, imgW, barH, scale);
    const float topH = d.interactive ? (sb.y + sb.h + 7.f * scale) : barH;

    // Two-row header for saves with an entry: [label or title | Etichetta button] / [subtitle | timestamp]
    const float rowAY = topH + 6.f * scale;
    const float rowAH = 32.f * us;
    const float rowBY = rowAY + rowAH;
    const float rowBH = 24.f * us;
    const float hdr2H = 6.f * scale + rowAH + rowBH + 2.f * scale;

    // Info lines beside the minimap (empty lines are skipped, so the block never has holes)
    const Gdiplus::Color white(style::paper), amber(style::amber), dim(style::muted), ink(style::ink),
                         strip(style::strip), hover(style::hover), line(style::line);
    const InfoLine info[] = {
        {&d.placeTitle, 21*us, 30*us, white, true},
        {&d.zoneLine, 17*us, 26*us, dim, false},
        {&d.distLine, 16*us, 25*us, dim, false},
        {&d.stateLine, 16*us, 25*us, white, false},
        {&d.baseSaveLine, 15*us, 24*us, amber, false},
    };
    float infoH = 6.f * scale;
    for (const InfoLine& l : info) if (!l.text->empty()) infoH += l.step;

    const std::wstring actLabel = L"M I S S I O N I";
    const float actLabelPt = 14*us, actPt = 16*us;
    float actLabelW = 0.f, actRowH = 0.f, actH = 0.f;
    int actRows = 0;

    // Measure footer & wrapped rows with a screen-compatible Graphics before the bitmap size is known
    HDC screenDC = GetDC(nullptr);
    FooterLayout foot;
    {
        Gdiplus::Graphics mg(screenDC);
        mg.SetTextRenderingHint(Gdiplus::TextRenderingHintAntiAliasGridFit);
        foot = layoutFooter(mg, d, imgW, scale);
        if (d.hasEntry && !d.activeMissions.empty()) {
            actLabelW = measureTextW(mg, actLabel, actLabelPt, true) + 16.f * scale;
            actRowH = rowHeight(mg, actPt, false);
            actRows = measureRows(mg, d.activeMissions, imgW - actLabelW - 8.f * scale, actPt, false, 2);
            actH = max(actRowH * float(actRows), actRowH);
        }
    }
    const float footerH = foot.h;
    const float actBlockH = actH > 0.f ? actH + pad * 0.6f : 0.f;

    float cardHf = 0.f;
    if (d.hasEntry) {
        const float fixedH = topH + hdr2H + pad * 0.25f + pad + actBlockH + max(mapH, infoH) + pad + footerH;
        // Shrink the screenshot (never the footer / header) if the card would leave the screen
        const float minImgH = 90.f * scale;
        if (fixedH + imgH > float(maxCardH)) imgH = max(minImgH, float(maxCardH) - fixedH);
        cardHf = fixedH + imgH;
    } else if (d.isExistingSlot) {
        cardHf = topH + 92.f * scale + footerH;
    } else {
        cardHf = topH + hdrH + pad * 0.25f + max(mapH, infoH) + pad + footerH;
    }
    const int cardH = max(40, int(std::ceil(cardHf)));
    std::vector<HitRect> hits;  // card-local, most specific first
    auto addHit = [&](float x, float y, float w, float h, int hit) {
        hits.push_back(HitRect{LONG(std::floor(x)), LONG(std::floor(y)), LONG(std::ceil(x + w)), LONG(std::ceil(y + h)), hit});
    };
    auto hovered = [&](int hit) { return d.hoverHit != 0 && d.hoverHit == hit; };

    // Create 32-bit premultiplied ARGB DIB section
    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = cardW;
    bmi.bmiHeader.biHeight = -cardH;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    HDC memDC = CreateCompatibleDC(screenDC);
    void* bits = nullptr;
    HBITMAP bmp = CreateDIBSection(screenDC, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    HGDIOBJ oldBmp = SelectObject(memDC, bmp);

    {
        Gdiplus::Graphics g(memDC);
        g.SetSmoothingMode(Gdiplus::SmoothingModeHighQuality);
        g.SetInterpolationMode(Gdiplus::InterpolationModeHighQualityBicubic);
        g.SetTextRenderingHint(Gdiplus::TextRenderingHintAntiAliasGridFit);
        g.Clear(Gdiplus::Color(0, 0, 0, 0));

        auto fill = [&](float x, float y, float w, float h, Gdiplus::Color color) {
            Gdiplus::SolidBrush b(color);
            g.FillRectangle(&b, x, y, w, h);
        };
        auto divider = [&](float y) { fill(pad, std::floor(y), imgW, 1.f, line); };
        fill(0, 0, float(cardW), float(cardH), Gdiplus::Color(style::surface));

        // One header strip shared by the search field and the two filter actions.
        if (d.interactive) {
            const bool typing = d.inputMode == 1;
            const int hSearch = hitPack(kHitSearch, 0), hStar = hitPack(kHitStarOnly, 0), hClear = hitPack(kHitClear, 0);
            const bool selected = typing || hovered(hSearch);
            const auto searchColor = selected ? ink : white;
            fill(0, 0, float(cardW), topH, strip);
            if (selected) fill(sb.fieldX, sb.y, sb.fieldW, sb.h, white);
            if (typing || !d.searchQuery.empty()) fill(sb.fieldX, sb.y+sb.h-2*us, sb.fieldW, 2*us, amber);
            iconMagnifier(g, sb.fieldX+sb.h*.5f, sb.y+sb.h*.5f, sb.h*.6f, searchColor);
            const float tx = sb.fieldX + sb.h, tw = sb.fieldW - sb.h - 8*us;
            if (typing)
                drawInputText(g, d.inputText, d.english ? L"Place, label or mission" : L"Luogo, etichetta o missione", tx, sb.y, tw, sb.h,
                              sb.pt, false, d.caretOn, ink, Gdiplus::Color(255,87,87,87), ink);
            else
                drawTextTypo(g, d.searchQuery.empty() ? style::search : d.searchQuery, tx, sb.y, sb.h,
                             tx, tw, sb.pt, searchColor, !d.searchQuery.empty());
            addHit(sb.fieldX, sb.y, sb.fieldW, sb.h, hSearch);

            const bool canClear = !d.searchQuery.empty() || d.starredOnly || (typing && !d.inputText.empty());
            if (hovered(hStar)) fill(sb.starX, sb.y, sb.btnW, sb.h, hover);
            iconStar(g, sb.starX+sb.btnW*.5f, sb.y+sb.h*.5f, sb.h*.3f, d.starredOnly, d.starredOnly ? amber : white);
            if (canClear && hovered(hClear)) fill(sb.clearX, sb.y, sb.btnW, sb.h, hover);
            iconCross(g, sb.clearX+sb.btnW*.5f, sb.y+sb.h*.5f, sb.h*.6f, canClear ? white : Gdiplus::Color(90,255,255,255));
            addHit(sb.starX, sb.y, sb.btnW, sb.h, hStar);
            addHit(sb.clearX, sb.y, sb.btnW, sb.h, hClear);
            divider(topH);
        }

        auto drawInfo = [&](float y) {
            const bool map = !d.mapPath.empty() && d.hasPos;
            if (map) drawMinimap(g, pad, y, mapW, mapH, d, amber);
            const float x = map ? infoX : pad;
            y += 4.f * scale;
            for (const InfoLine& l : info) {
                if (l.text->empty()) continue;
                drawTextLeft(g, *l.text, x, y, map ? infoW : imgW, l.pt, l.col, l.bold);
                y += l.step;
            }
        };
        if (d.hasEntry) {
            const int hEdit = hitPack(kHitEditLabel, 0);
            const bool editing = d.inputMode == 2;
            float titleW = imgW;
            if (d.interactive && d.canEditLabel && !editing) {
                const wchar_t* label = d.english ? L"Label (F7)" : L"Etichetta (F7)";
                const float pt = 15*us, bw = rowAH + measureTextW(g, label, pt, true) + 10*us;
                const float bx = pad + imgW - bw;
                const auto color = hovered(hEdit) ? ink : dim;
                if (hovered(hEdit)) fill(bx, rowAY, bw, rowAH, white);
                iconPencil(g, bx+rowAH*.5f, rowAY+rowAH*.5f, rowAH*.55f, color);
                drawTextTypo(g, label, bx+rowAH, rowAY, rowAH, bx, bw, pt, color, true);
                addHit(bx, rowAY, bw, rowAH, hEdit);
                titleW -= bw + 10*us;
            }
            if (editing) {
                fill(pad, rowAY, imgW, rowAH, white);
                drawInputText(g, d.inputText, d.english ? L"Label" : L"Etichetta", pad+8*us, rowAY, imgW-16*us,
                              rowAH, 18*us, true, d.caretOn, ink, ink, ink);
                addHit(pad, rowAY, imgW, rowAH, hEdit);
            } else {
                const float gap = d.starred ? rowAH : 0;
                if (d.starred) iconStar(g, pad+gap*.4f, rowAY+rowAH*.5f, rowAH*.34f, true, amber);
                const auto& title = d.customLabel.empty() ? d.headerLeft : d.customLabel;
                drawTextLeft(g, title, pad+gap, rowAY+(rowAH-rowHeight(g, 21*us, true))*.5f,
                             titleW-gap, 21*us, white, true);
            }
            const float subPt = 15*us, by = rowBY + (rowBH-rowHeight(g, subPt, false))*.5f;
            const float hrW = min(imgW*.45f, measureTextW(g,d.headerRight,subPt,false) + 16*us);
            drawTextRight(g, d.headerRight, pad+imgW-hrW, by, hrW, subPt, dim);
            const std::wstring subtitle = !d.customLabel.empty() || editing ? d.headerLeft :
                d.showingArmedCp ? L"CHECKPOINT" : d.isQuicksave ? (d.english ? L"QUICKSAVE" : L"SALVATAGGIO RAPIDO") :
                d.isAutosave ? (d.english ? L"AUTOSAVE" : L"SALVATAGGIO AUTOMATICO") : (d.english ? L"MANUAL SAVE" : L"SALVATAGGIO MANUALE");
            drawTextLeft(g, subtitle, pad, by, imgW-hrW-8*us, subPt, dim);

            const float iy = topH+hdr2H+pad*.25f;
            if (auto* shot = cachedImage(g_shotCache, d.shotPath)) {
                // A short viewport crops the photo at its centre, keeping both edges flush.
                const float iw = float(shot->GetWidth()), ih = float(shot->GetHeight());
                const float zoom = max(imgW/iw, imgH/ih), sw = imgW/zoom, sh = imgH/zoom;
                g.DrawImage(shot, Gdiplus::RectF(pad,iy,imgW,imgH), (iw-sw)/2, (ih-sh)/2, sw, sh, Gdiplus::UnitPixel);
            } else {
                fill(pad, iy, imgW, imgH, strip);
                drawTextLeft(g, d.english ? L"Preview not available" : L"Anteprima non disponibile", pad+14*us, iy+imgH*.46f, imgW-28*us, 17*us, dim);
            }
            if (!d.cpBadge.empty()) {
                const float w = measureTextW(g, d.cpBadge, 15*us, true)+24*us;
                fill(pad, iy, w, 32*us, strip);
                drawTextTypo(g, d.cpBadge, pad+12*us, iy, 32*us, pad, w, 15*us, amber, true);
            }
            if (actH > 0) {
                const float ay = iy+imgH+pad*.6f;
                drawTextLeft(g, actLabel, pad, ay, actLabelW, actLabelPt, amber, true);
                const float tx = pad+actLabelW+8*scale;
                drawTextBlock(g, d.activeMissions, tx, ay, imgW-(tx-pad), actRows, actPt, white, false);
            }
            drawInfo(iy+imgH+actBlockH+pad);
        } else if (d.isExistingSlot) {
            drawTextLeft(g, d.headerLeft, pad, topH+14*scale, imgW, 20*us, white, true);
            drawTextLeft(g, d.placeTitle, pad, topH+46*scale, imgW, 16*us, dim);
        } else {
            drawTextLeft(g, d.headerLeft, pad, topH+9*scale, imgW, 20*us, white, true);
            drawInfo(topH+hdrH+pad*.25f);
        }

        if (footerH > 0.f) {
            const float fy = float(cardH) - footerH;
            fill(0, fy, float(cardW), footerH, strip);
            divider(fy);
            const float gap = 7.f * scale;
            float lineY = fy + 9.f * scale;
            if (foot.cpRows > 0) {
                drawTextLeft(g, cpLabel(d), pad, lineY, foot.labelW, foot.labelPt, amber, true);
                const float tx = pad + foot.labelW + 8.f * scale;
                drawTextBlock(g, d.checkpointBanner, tx, lineY, imgW-(tx-pad), foot.cpRows, foot.cpPt, white, true);
                lineY += foot.cpRowH * float(foot.cpRows) + gap;
            }
            if (foot.filterRows > 0) {
                drawTextBlock(g, d.filterBanner, pad, lineY, imgW, foot.filterRows, foot.filterPt, amber, true);
                lineY += foot.filterRowH * float(foot.filterRows) + gap;
            }
            if (foot.pager.on) {
                // ---- Pager: [◀] 1 … 4 [5] 6 … 20 [▶]      Pagina 5/20 · 287 salvataggi ----
                const PagerLayout& p = foot.pager;
                const int total = max(1, d.totalPages);
                const int cur = max(1, min(d.page, total));
                const bool multi = total > 1;
                if (foot.cpRows || foot.filterRows) divider(lineY - gap*.5f);
                float x = pad;
                auto arrow = [&](bool left) {
                    const int h = hitPack(left ? kHitPagePrev : kHitPageNext, 0);
                    const bool hv = multi && hovered(h);
                    if (hv) fill(x, lineY, p.arrowW, p.btnH, hover);
                    iconTriangle(g, x + p.arrowW * 0.5f, lineY + p.btnH * 0.5f, p.btnH,
                                 left, multi ? white : Gdiplus::Color(70, 255, 255, 255));
                    if (multi) addHit(x, lineY, p.arrowW, p.btnH, h);
                    x += p.arrowW + p.gap;
                };
                arrow(true);
                for (int item : p.items) {
                    if (item == 0) {
                        drawTextTypo(g, L"\x2026", x + p.numW * 0.5f - p.numPt * 0.4f, lineY, p.btnH, x, p.numW,
                                     p.numPt, dim, true);
                    } else {
                        const int h = hitPack(kHitPageNum, item);
                        const bool active = item == cur;
                        const bool hv = hovered(h);
                        if (active || hv) fill(x, lineY, p.numW, p.btnH, active ? white : hover);
                        if (active) fill(x, lineY+p.btnH-2*us, p.numW, 2*us, amber);
                        const std::wstring num = std::to_wstring(item);
                        const float nw = measureTextW(g, num, p.numPt, true);
                        drawTextTypo(g, num, x + (p.numW - nw) * 0.5f, lineY, p.btnH, x, p.numW, p.numPt,
                                     active ? ink : white, true);
                        if (!active) addHit(x, lineY, p.numW, p.btnH, h);
                    }
                    x += p.numW + p.gap;
                }
                arrow(false);
                if (!p.text.empty()) {
                    const float tw = pad + imgW - x;
                    drawTextRight(g, p.text, x, lineY + (p.btnH - rowHeight(g, p.textPt, false)) * 0.5f, tw, p.textPt,
                                  dim);
                }
                lineY += p.btnH + gap;
            }
            if (foot.pageRows > 0) {
                if (foot.pager.on) divider(lineY-gap*.5f);
                drawTextBlock(g, d.pageFooter, pad, lineY, imgW, foot.pageRows, foot.pagePt,
                              white, false);
            }
        }
    }

    if (dumpPngPath) {
#ifdef DD_OVERLAY_SELFTEST
        Gdiplus::Bitmap out(cardW, cardH, cardW * 4, PixelFormat32bppPARGB, static_cast<BYTE*>(bits));
        CLSID png{};
        UINT num = 0, size = 0;
        Gdiplus::GetImageEncodersSize(&num, &size);
        std::vector<BYTE> buf(size);
        auto* enc = reinterpret_cast<Gdiplus::ImageCodecInfo*>(buf.data());
        Gdiplus::GetImageEncoders(num, size, enc);
        for (UINT i = 0; i < num; ++i) {
            if (wcscmp(enc[i].MimeType, L"image/png") == 0) png = enc[i].Clsid;
        }
        out.Save(dumpPngPath, &png, nullptr);
#endif
    } else {
        POINT ptDst{cardX, cardY};
        SIZE szWnd{cardW, cardH};
        POINT ptSrc{0, 0};
        BLENDFUNCTION bf{};
        bf.BlendOp = AC_SRC_OVER;
        bf.SourceConstantAlpha = 255;
        bf.AlphaFormat = AC_SRC_ALPHA;

        SetWindowPos(g_hwnd, HWND_TOPMOST, cardX, cardY, cardW, cardH, SWP_NOACTIVATE | SWP_SHOWWINDOW);
        UpdateLayeredWindow(g_hwnd, screenDC, &ptDst, &szWnd, memDC, &ptSrc, 0, &bf, ULW_ALPHA);
        g_shown = true;
    }
    if (d.interactive) {
        publishHits(hits, cardX, cardY, cardW, cardH);
    } else {
        invalidateHits();
    }

    SelectObject(memDC, oldBmp);
    DeleteObject(bmp);
    DeleteDC(memDC);
    ReleaseDC(nullptr, screenDC);
}

}  // namespace

void update(const CardData& d) {
    if (!d.visible) {
        if (g_hwnd && g_shown) {
            ShowWindow(g_hwnd, SW_HIDE);
            g_shown = false;
            g_lastKey.clear();
        }
        invalidateHits();
        pumpMessages();
        return;
    }

    if (!ensureInit()) return;
    RECT gameRc{};
    if (!getGameScreenRect(&gameRc)) {
        if (g_shown) {
            ShowWindow(g_hwnd, SW_HIDE);
            g_shown = false;
        }
        invalidateHits();
        pumpMessages();
        return;
    }

    // Build a change key so we only repaint when the selected slot, data, GUI state or game window rect changes.
    // P2-23: the caret blinks only while a field is being edited; the image stamps (checked at most once a
    // second per path) repaint the card when a shot is rewritten under the same name.
    const bool caretKey = d.inputMode != 0 && d.caretOn;
    static std::wstring s_stampShotPath, s_stampMapPath;
    static uint64_t s_shotStamp = 0, s_mapStamp = 0, s_stampAtMs = 0;
    const uint64_t nowMs = GetTickCount64();
    if (d.shotPath != s_stampShotPath || d.mapPath != s_stampMapPath || nowMs - s_stampAtMs >= 1000) {
        s_stampShotPath = d.shotPath;
        s_stampMapPath = d.mapPath;
        s_shotStamp = imageFileStamp(d.shotPath);
        s_mapStamp = imageFileStamp(d.mapPath);
        s_stampAtMs = nowMs;
    }
    wchar_t keyBuf[360];
    swprintf(keyBuf, 360, L"%d|%d|%d|%d|%d|%d|%d|%d|%d|%d|%.0f|%.0f|%ld|%ld|%ld|%ld|%d|%d|%d|%d|%d|%d|%d|%d|%d|%d|%llx|%llx|",
             int(d.english), int(d.isExistingSlot), int(d.hasEntry), int(d.hasPos), int(d.starred), int(d.isQuicksave),
             int(d.isAutosave), int(d.showingArmedCp), d.checkpointBannerKind, d.slotNum,
             d.posX, d.posY, gameRc.left, gameRc.top, gameRc.right, gameRc.bottom,
             int(d.interactive), int(d.canEditLabel), d.inputMode, int(caretKey), d.hoverHit, int(d.starredOnly),
             d.page, d.totalPages, d.totalMatching, int(d.inputMode != 0), (unsigned long long)s_shotStamp,
             (unsigned long long)s_mapStamp);
    std::wstring key = std::wstring(keyBuf) + d.headerLeft + L"|" + d.headerRight + L"|" + d.shotPath + L"|" +
                       d.placeTitle + L"|" + d.zoneLine + L"|" + d.distLine + L"|" + d.stateLine + L"|" +
                       d.coordsLine + L"|" + d.baseSaveLine + L"|" + d.cpBadge + L"|" + d.pageFooter + L"|" +
                       d.filterBanner + L"|" + d.checkpointBanner + L"|" + d.customLabel + L"|" +
                       d.activeMissions + L"|" + d.searchQuery + L"|" + d.inputText;

    if (!g_shown || key != g_lastKey || memcmp(&gameRc, &g_lastRect, sizeof(RECT)) != 0) {
        renderCard(gameRc, d, nullptr);
        g_lastKey = std::move(key);
        g_lastRect = gameRc;
    }
    pumpMessages();
}

// Idempotent. Call on the thread that created the window (the DLL worker, on exit); a second call from
// kerosene_addon_shutdown only retries UnregisterClassW once the window is gone.
void destroy() {
    invalidateHits();
    if (g_hwnd) {
        if (DestroyWindow(g_hwnd)) {
            g_hwnd = nullptr;
        } else if (!IsWindow(g_hwnd)) {
            g_hwnd = nullptr;  // already destroyed with its thread
        }
        g_shown = false;
    }
    g_lastKey.clear();
    if (g_classReg && !g_hwnd) {
        // P0-3: no class with a wndProc in this module survives an unload
        if (UnregisterClassW(kClassName, g_classInst) || GetLastError() == ERROR_CLASS_DOES_NOT_EXIST) {
            g_classReg = false;
            g_classInst = nullptr;
        }
    }
    // P2-23: decoded bitmaps are GDI+ objects: free them before GdiplusShutdown
    freeCachedImage(g_shotCache);
    freeCachedImage(g_mapCache);
    if (g_gdipToken) {
        Gdiplus::GdiplusShutdown(g_gdipToken);
        g_gdipToken = 0;
    }
}

void makeThreadDpiAware() { makeThreadDpiAwareImpl(); }

#ifdef DD_OVERLAY_SELFTEST
// Test-only entry point (tools harness, never in DearDiary.asi): paints the card for a virtual game rect
// into a PNG and publishes the hit rectangles exactly like a live paint.
bool selftestRender(const RECT& gameRc, const CardData& d, const wchar_t* pngPath) {
    if (!g_gdipToken) {
        Gdiplus::GdiplusStartupInput si;
        if (Gdiplus::GdiplusStartup(&g_gdipToken, &si, nullptr) != Gdiplus::Ok) return false;
    }
    renderCard(gameRc, d, pngPath);
    return true;
}
bool selftestCardRect(RECT* out) {
    AcquireSRWLockShared(&g_hitLock);
    const bool ok = g_hitValid;
    if (ok) *out = g_hitCard;
    ReleaseSRWLockShared(&g_hitLock);
    return ok;
}
#endif

}  // namespace savediary_overlay
