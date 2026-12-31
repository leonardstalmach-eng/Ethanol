// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 githmagl - Dear Diary, https://github.com/githmagl/dear-diary (additional terms: NOTICE.md)
// Dear Diary — Native RAGE 9 Runtime TXD (Texture Dictionary) manager for fwui UIImage previews.
#include "dear_diary_txd.h"

#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstring>
#include <mutex>
#include <vector>

#if !defined(_WIN32) && !defined(DEARDIARY_PENGVIN)

namespace deardiary_txd {
void init(uint64_t, void (*)(const char*, ...)) {}
void preparePreview(const PreviewRequest&) {}
void invalidate() {}
void tickOnGameThread() {}
void shutdownOnGameThread() {}
bool isReady() { return false; }
}  // namespace deardiary_txd

#else

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#ifndef DEARDIARY_PENGVIN
#include <objidl.h>
#include <gdiplus.h>
#endif

#include "dear_diary_platform.h"
#include "dear_diary_rva.h"

namespace deardiary_txd {
namespace {

using LogFn = void (*)(const char*, ...);

// Mirrors RAGE 9 TextureDesc (0x0E bytes, verified from 0x14501F4A0 & 0x142478140).
#pragma pack(push, 1)
struct RageTextureDesc {
    uint16_t width;      // +0x00
    uint16_t height;     // +0x02
    uint16_t depth;      // +0x04 (1 for 2D)
    uint8_t dimType;     // +0x06 (1 = 2D)
    uint8_t format;      // +0x07 (0x1C = DXGI_FORMAT_R8G8B8A8_UNORM)
    uint8_t tileMode;    // +0x08 (0xFF = default)
    uint8_t samples;     // +0x09 (0 = non-MSAA)
    uint8_t mipLevels;   // +0x0A (1)
    uint8_t isDepth;     // +0x0B (0)
    uint8_t isStencil;   // +0x0C (0)
    uint8_t flags;       // +0x0D (0)
};
#pragma pack(pop)
static_assert(sizeof(RageTextureDesc) == 0x0E, "RageTextureDesc must be 14 bytes");

// Mirrors subresource descriptor passed at [rsp+0x20] to 0x145204E60 (verified from 0x142258CF0..0x142258D49).
struct RagePixelSubresource {
    const void* pData;      // +0x00
    uint64_t rowPitch;      // +0x08
    uint64_t pad10[2];      // +0x10..+0x1F
    uint64_t pad20;         // +0x20
};

// Mirrors RAGE 9 RuntimeTxd object (0x20 bytes, verified from 0x1423D79E6..0x1423D79F4).
struct RageRuntimeTxd {
    uint64_t unk00 = 0;
    uint32_t slotIdx = 0x3FFFFFu;
    uint32_t pad0C = 0;
    void* pgDict = nullptr;
    uint8_t unk18 = 0;
    uint8_t pad19[7] = {};
};
static_assert(sizeof(RageRuntimeTxd) == 0x20, "RageRuntimeTxd must be 32 bytes");

using Hash64Fn = uint64_t (DD_GAMEABI*)(uint32_t seed, const char* str);
using Hash32Fn = uint32_t (DD_GAMEABI*)(uint32_t seed, const char* str);
using RuntimeTxdCreateFn = void (DD_GAMEABI*)(RageRuntimeTxd* self, uint64_t txdNameHash64);
using RuntimeTxdAddTexFn = void (DD_GAMEABI*)(RageRuntimeTxd* self, const uint32_t* texHash32, void* grcTex);
using RuntimeTxdReplaceTexFn = void (DD_GAMEABI*)(RageRuntimeTxd* self, const uint32_t* texHash32, void* grcTex);
using RuntimeTxdDestroyFn = void (DD_GAMEABI*)(RageRuntimeTxd* self);
using CreateTexFromPixelsFn = void* (DD_GAMEABI*)(const char* name, const RageTextureDesc* desc, uint32_t unk8, uint32_t usage,
                                        const RagePixelSubresource* subres, uint32_t bindFlags, uint8_t unk30,
                                        const void* zero16, uint64_t unk40, void* existingTex);
using GrcTexReleaseFn = void (DD_GAMEABI*)(void* grcTex);

uint64_t g_gameBase = 0;
LogFn g_log = nullptr;
std::mutex g_mu;
std::string g_lastPreparedKey;
std::vector<uint8_t> g_stagedRgba;  // kPreviewWidth * kPreviewHeight * 4
bool g_stagedDirty = false;
std::atomic<bool> g_ready{false};
std::atomic<bool> g_faulted{false};

// Game-thread-only TXD state
RageRuntimeTxd g_txd{};
void* g_grcTex = nullptr;  // the one grcTexture* the pages hold; each preview swaps its picture (uploadRgbaSeh)
bool g_txdCreated = false;
bool g_texAdded = false;
uint64_t g_txdHash64 = 0;
uint32_t g_texHash32 = 0;

void logf(const char* fmt, ...) {
    if (!g_log) return;
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    g_log("%s", buf);
}

#ifdef DEARDIARY_PENGVIN
bool renderCompositeRgba(const PreviewRequest& req, std::vector<uint8_t>& outRgba) {
    return ddp::renderPreviewRgba(req, kPreviewWidth, kPreviewHeight, outRgba);
}
#else
std::wstring utf8ToWide(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0);
    if (n <= 0) return {};
    std::wstring w(size_t(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), &w[0], n);
    return w;
}

// Composes screenshot (896x504) + Leonida minimap with live pin + crisp details card below into RGBA8 (896x840).
bool renderCompositeRgba(const PreviewRequest& req, std::vector<uint8_t>& outRgba) {
    constexpr int W = kPreviewWidth;
    constexpr int H = kPreviewHeight;
    constexpr int ShotH = 504;
    Gdiplus::Bitmap bmp(W, H, PixelFormat32bppARGB);
    if (bmp.GetLastStatus() != Gdiplus::Ok) return false;

    {
        Gdiplus::Graphics g(&bmp);
        g.SetSmoothingMode(Gdiplus::SmoothingModeHighQuality);
        g.SetInterpolationMode(Gdiplus::InterpolationModeHighQualityBicubic);
        g.SetTextRenderingHint(Gdiplus::TextRenderingHintAntiAliasGridFit);

        // 1. Dark Rockstar-style background gradient
        Gdiplus::LinearGradientBrush bgBrush(Gdiplus::Point(0, 0), Gdiplus::Point(0, H),
                                             Gdiplus::Color(245, 18, 20, 26), Gdiplus::Color(245, 10, 12, 16));
        g.FillRectangle(&bgBrush, 0, 0, W, H);

        // 2. Save/Mission screenshot (top 896x504, center-cropped to 16:9)
        bool drewShot = false;
        if (!req.shotPath.empty()) {
            Gdiplus::Bitmap shot(req.shotPath.c_str());
            if (shot.GetLastStatus() == Gdiplus::Ok && shot.GetWidth() > 0 && shot.GetHeight() > 0) {
                const float iw = float(shot.GetWidth()), ih = float(shot.GetHeight());
                const float zoom = std::max(float(W) / iw, float(ShotH) / ih);
                const float sw = float(W) / zoom, sh = float(ShotH) / zoom;
                g.DrawImage(&shot, Gdiplus::RectF(0.f, 0.f, float(W), float(ShotH)), (iw - sw) * 0.5f,
                            (ih - sh) * 0.5f, sw, sh, Gdiplus::UnitPixel);
                drewShot = true;
            }
        }
        if (!drewShot) {
            Gdiplus::FontFamily ff(L"Segoe UI");
            Gdiplus::Font font(&ff, 22.f, Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);
            Gdiplus::SolidBrush tb(Gdiplus::Color(170, 200, 208, 220));
            Gdiplus::StringFormat sf;
            sf.SetAlignment(Gdiplus::StringAlignmentCenter);
            sf.SetLineAlignment(Gdiplus::StringAlignmentCenter);
            g.DrawString(req.english ? L"Preview unavailable" : L"Anteprima non disponibile", -1, &font,
                         Gdiplus::RectF(0.f, 0.f, float(W), float(ShotH) * 0.85f), &sf, &tb);
        }

        // Subtle dark vignette at bottom of screenshot
        Gdiplus::LinearGradientBrush vig(Gdiplus::Point(0, ShotH - 130), Gdiplus::Point(0, ShotH),
                                         Gdiplus::Color(0, 0, 0, 0), Gdiplus::Color(165, 0, 0, 0));
        g.FillRectangle(&vig, 0, ShotH - 130, W, 130);

        // 3. Leonida minimap picture-in-picture (bottom-right of screenshot) with live pin
        if (!req.mapPath.empty()) {
            Gdiplus::Bitmap mapImg(req.mapPath.c_str());
            if (mapImg.GetLastStatus() == Gdiplus::Ok && mapImg.GetWidth() > 0 && mapImg.GetHeight() > 0) {
                constexpr float mw = 232.f, mh = 174.f, pad = 16.f;
                const float mx = float(W) - mw - pad;
                const float my = float(ShotH) - mh - pad;

                Gdiplus::SolidBrush shadow(Gdiplus::Color(180, 0, 0, 0));
                g.FillRectangle(&shadow, mx - 3.f, my - 3.f, mw + 6.f, mh + 6.f);
                g.DrawImage(&mapImg, Gdiplus::RectF(mx, my, mw, mh));

                if (req.hasCoords && req.mapMaxX > req.mapMinX && req.mapMaxY > req.mapMinY) {
                    const double u = std::clamp((req.x - req.mapMinX) / (req.mapMaxX - req.mapMinX), 0.0, 1.0);
                    const double v = std::clamp(1.0 - (req.y - req.mapMinY) / (req.mapMaxY - req.mapMinY), 0.0, 1.0);
                    const float px = mx + float(u) * mw;
                    const float py = my + float(v) * mh;

                    Gdiplus::Color pinColor = req.isCheckpoint ? Gdiplus::Color(255, 255, 185, 45)
                                            : req.starred      ? Gdiplus::Color(255, 255, 210, 60)
                                                               : Gdiplus::Color(255, 255, 78, 130);
                    Gdiplus::SolidBrush halo(Gdiplus::Color(95, pinColor.GetR(), pinColor.GetG(), pinColor.GetB()));
                    Gdiplus::SolidBrush core(pinColor);
                    Gdiplus::Pen ring(Gdiplus::Color(255, 255, 255, 255), 2.f);
                    g.FillEllipse(&halo, px - 12.f, py - 12.f, 24.f, 24.f);
                    g.FillEllipse(&core, px - 5.5f, py - 5.5f, 11.f, 11.f);
                    g.DrawEllipse(&ring, px - 5.5f, py - 5.5f, 11.f, 11.f);
                }

                Gdiplus::Pen border(Gdiplus::Color(210, 235, 238, 245), 1.5f);
                g.DrawRectangle(&border, mx, my, mw, mh);
            }
        }

        // 4. Crisp native-style details card below screenshot (y = ShotH .. H)
        {
            Gdiplus::SolidBrush cardBg(Gdiplus::Color(235, 16, 18, 24));
            g.FillRectangle(&cardBg, 0, ShotH, W, H - ShotH);
            // Accent divider line
            Gdiplus::LinearGradientBrush divBrush(Gdiplus::Point(0, ShotH), Gdiplus::Point(W, ShotH),
                                                  Gdiplus::Color(255, 255, 86, 148), Gdiplus::Color(180, 90, 180, 255));
            g.FillRectangle(&divBrush, 0, ShotH, W, 3);

            Gdiplus::FontFamily ff(L"Segoe UI");
            Gdiplus::Font titleFont(&ff, 26.f, Gdiplus::FontStyleBold, Gdiplus::UnitPixel);
            Gdiplus::Font bodyFont(&ff, 20.f, Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);
            Gdiplus::SolidBrush titleBrush(Gdiplus::Color(255, 248, 250, 255));
            Gdiplus::SolidBrush bodyBrush(Gdiplus::Color(235, 210, 216, 228));
            Gdiplus::SolidBrush starBrush(Gdiplus::Color(255, 255, 205, 65));

            float ty = float(ShotH) + 18.f;
            if (!req.title.empty()) {
                std::wstring wt = utf8ToWide(req.title);
                if (req.starred) wt = L"\x2605 " + wt;
                g.DrawString(wt.c_str(), -1, &titleFont, Gdiplus::RectF(22.f, ty, float(W) - 44.f, 38.f), nullptr,
                             req.starred ? &starBrush : &titleBrush);
                ty += 42.f;
            }
            if (!req.detailText.empty()) {
                std::wstring wd = utf8ToWide(req.detailText);
                g.DrawString(wd.c_str(), -1, &bodyFont,
                             Gdiplus::RectF(22.f, ty, float(W) - 44.f, float(H) - ty - 14.f), nullptr, &bodyBrush);
            }
        }

        // Crisp 1px outer frame
        Gdiplus::Pen outer(Gdiplus::Color(90, 255, 255, 255), 1.f);
        g.DrawRectangle(&outer, 0.5f, 0.5f, float(W) - 1.f, float(H) - 1.f);
    }

    // Lock bits and swizzle BGRA -> RGBA8 (DXGI_FORMAT_R8G8B8A8_UNORM)
    Gdiplus::Rect rc(0, 0, W, H);
    Gdiplus::BitmapData bd{};
    if (bmp.LockBits(&rc, Gdiplus::ImageLockModeRead, PixelFormat32bppARGB, &bd) != Gdiplus::Ok) return false;

    outRgba.resize(size_t(W) * size_t(H) * 4u);
    const uint8_t* srcBase = static_cast<const uint8_t*>(bd.Scan0);
    for (int y = 0; y < H; ++y) {
        const uint8_t* s = srcBase + size_t(y) * size_t(bd.Stride);
        uint8_t* d = outRgba.data() + size_t(y) * size_t(W) * 4u;
        for (int x = 0; x < W; ++x) {
            d[x * 4 + 0] = s[x * 4 + 2];  // R
            d[x * 4 + 1] = s[x * 4 + 1];  // G
            d[x * 4 + 2] = s[x * 4 + 0];  // B
            d[x * 4 + 3] = s[x * 4 + 3];  // A
        }
    }
    bmp.UnlockBits(&bd);
    return true;
}
#endif

// grcTexture fields that make up its picture; the rest is the same in every preview (same shape, format and flags).
constexpr size_t kTexTexels = 0x18, kTexResource = 0x20, kTexDescriptor = 0x68;  // the last one in its view, at +0x50
uint64_t& texField(void* grcTex, size_t offset) { return *reinterpret_cast<uint64_t*>(static_cast<char*>(grcTex) + offset); }

struct Retired {
    void* grcTex;
    uint32_t frame;
    uint64_t atMs;
};
std::mutex g_textures;  // held by the thread that makes or lets go of textures
std::vector<Retired> g_retired;

uint32_t frameNumber(uint64_t base) {
    return __atomic_load_n(reinterpret_cast<const uint32_t*>(base + deardiary_rva::kFrameNumberRva), __ATOMIC_RELAXED);
}

bool releaseTexSeh(GrcTexReleaseFn releaseTex, void* tex) {
    bool ok = true;
    DD_TRY { releaseTex(tex); } DD_EXCEPT { ok = false; }
    return ok;
}

// Lets go of the old pictures no frame in flight can still be reading.
void releaseRetired(uint64_t base, bool all) {
    if (g_retired.empty()) return;
    const uint32_t frame = frameNumber(base);
    const uint64_t nowMs = GetTickCount64();
    auto releaseTex = reinterpret_cast<GrcTexReleaseFn>(base + deardiary_rva::kGrcTextureReleaseRva);
    while (!g_retired.empty() && (all || (frame - g_retired.front().frame >= 10 && nowMs >= g_retired.front().atMs + 1000))) {
        void* tex = g_retired.front().grcTex;
        g_retired.erase(g_retired.begin());
        if (!releaseTexSeh(releaseTex, tex)) logf("txd: an old preview could not be let go");
    }
}

bool uploadRgbaSeh(uint64_t base, const uint8_t* rgba, uint16_t w, uint16_t h, uint32_t* outException,
                   void** outRetired) {
    if (outRetired) *outRetired = nullptr;
    bool ok = false;
    DD_TRY {
        if (!g_txdCreated) {
            auto hash64 = reinterpret_cast<Hash64Fn>(base + deardiary_rva::kHash64Rva);
            auto hash32 = reinterpret_cast<Hash32Fn>(base + deardiary_rva::kHash32Rva);
            auto txdCreate = reinterpret_cast<RuntimeTxdCreateFn>(base + deardiary_rva::kRuntimeTxdCreateRva);
            g_txdHash64 = hash64(2, kTxdName);
            g_texHash32 = hash32(0, kTexName);
            g_txd = RageRuntimeTxd{};
            txdCreate(&g_txd, g_txdHash64);
            g_txdCreated = true;
            g_texAdded = false;
        }

        RageTextureDesc desc{};
        desc.width = w;
        desc.height = h;
        desc.depth = 1;
        desc.dimType = 1;    // 2D texture
        desc.format = 0x1C;  // DXGI_FORMAT_R8G8B8A8_UNORM
        desc.tileMode = 0xFF;
        desc.samples = 0;
        desc.mipLevels = 1;

        RagePixelSubresource sub{};
        sub.pData = rgba;
        sub.rowPitch = uint64_t(w) * 4ull;

        alignas(16) uint8_t zero16[16] = {};
        auto createTex = reinterpret_cast<CreateTexFromPixelsFn>(base + deardiary_rva::kCreateTextureFromPixelsRva);
        // A new texture, not arg #10 (existingTex): the rebuild in place clears the view's descriptor (0x144FAFF15) until
        // it is done, and the render thread reads through it meanwhile (0x144D9F055).
        void* grcTex = createTex(nullptr, &desc, 0, 2, &sub, 8, 0, zero16, 0, nullptr);
#ifdef DEARDIARY_PENGVIN
        // The title fills the texels without Map/Unmap: where an earlier picture had this address and shape, PengVIn
        // would go on showing that one.
        if (grcTex && !ddp::texelsRewritten(uintptr_t(texField(grcTex, kTexTexels)), size_t(w) * h * 4u)) {
            static bool told = false;
            if (!told) logf("txd: PengVIn could not be told of the new preview: an old one may stay on screen");
            told = true;
        }
#endif
        if (grcTex && g_grcTex) {
            // The texture the pages hold takes the new picture; the new one takes the old picture with it to its end.
            static constexpr size_t kSwapFields[] = {kTexTexels, kTexResource, kTexDescriptor};
            for (size_t field : kSwapFields)
                texField(grcTex, field) = __atomic_exchange_n(&texField(g_grcTex, field), texField(grcTex, field), __ATOMIC_ACQ_REL);
            if (outRetired) *outRetired = grcTex;
        }
        if (grcTex && !g_texAdded) {
            g_grcTex = grcTex;
            auto addTex = reinterpret_cast<RuntimeTxdAddTexFn>(base + deardiary_rva::kRuntimeTxdAddTexRva);
            addTex(&g_txd, &g_texHash32, g_grcTex);
            g_texAdded = true;
        }
        ok = grcTex != nullptr;
    } DD_EXCEPT {
        if (outException) *outException = GetExceptionCode();
        ok = false;
    }
    return ok;
}

void destroyTxdSeh(uint64_t base) {
    DD_TRY {
        if (g_txdCreated) {
            auto txdDestroy = reinterpret_cast<RuntimeTxdDestroyFn>(base + deardiary_rva::kRuntimeTxdDestroyRva);
            txdDestroy(&g_txd);
            g_txd = RageRuntimeTxd{};
            g_txdCreated = false;
            g_texAdded = false;
        }
        if (g_grcTex) {
            auto releaseTex = reinterpret_cast<GrcTexReleaseFn>(base + deardiary_rva::kGrcTextureReleaseRva);
            releaseTex(g_grcTex);
            g_grcTex = nullptr;
        }
    } DD_EXCEPT {
        g_txdCreated = false;
        g_texAdded = false;
        g_grcTex = nullptr;
    }
}

}  // namespace

void init(uint64_t gameBase, void (*logFn)(const char*, ...)) {
    g_gameBase = gameBase;
    g_log = logFn;
    g_faulted.store(false, std::memory_order_release);
}

void preparePreview(const PreviewRequest& req) {
    if (g_faulted.load(std::memory_order_acquire)) return;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        if (!req.key.empty() && req.key == g_lastPreparedKey) return;
    }
    std::vector<uint8_t> rgba;
    if (!renderCompositeRgba(req, rgba)) return;
    std::lock_guard<std::mutex> lk(g_mu);
    g_stagedRgba = std::move(rgba);
    g_lastPreparedKey = req.key;
    g_stagedDirty = true;
}

void invalidate() {
    std::lock_guard<std::mutex> lk(g_mu);
    g_lastPreparedKey.clear();
}

void tickOnGameThread() {
    if (!g_gameBase || g_faulted.load(std::memory_order_acquire)) return;
#ifdef DEARDIARY_PENGVIN
    if (!ddp::onTitleThread()) return;  // the script tick uploads it instead
#endif
    std::unique_lock<std::mutex> turn(g_textures, std::try_to_lock);
    if (!turn) return;  // the script tick and the worker, one at a time
    releaseRetired(g_gameBase, false);
    std::vector<uint8_t> rgba;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        if (!g_stagedDirty || g_stagedRgba.size() != size_t(kPreviewWidth) * size_t(kPreviewHeight) * 4u) return;
        rgba.swap(g_stagedRgba);
        g_stagedDirty = false;
    }
    uint32_t exc = 0;
    void* retiredTex = nullptr;
    const bool ok = uploadRgbaSeh(g_gameBase, rgba.data(), kPreviewWidth, kPreviewHeight, &exc, &retiredTex);
    if (retiredTex) g_retired.push_back({retiredTex, frameNumber(g_gameBase), GetTickCount64()});
    if (ok) {
        if (!g_ready.exchange(true, std::memory_order_acq_rel)) {
            logf("txd: runtime TXD '%s' / '%s' registered (%ux%u RGBA8, txdHash=0x%016llX texHash=0x%08X)",
                 kTxdName, kTexName, unsigned(kPreviewWidth), unsigned(kPreviewHeight),
                 (unsigned long long)g_txdHash64, g_texHash32);
        }
    } else if (exc != 0) {
        g_faulted.store(true, std::memory_order_release);
        g_ready.store(false, std::memory_order_release);
        logf("txd: SEH exception 0x%08X during runtime TXD upload — disabling TXD preview for session", exc);
    }
}

void shutdownOnGameThread() {
#ifdef DEARDIARY_PENGVIN
    const bool canCallTitle = ddp::onTitleThread();  // else the title frees it when it ends
#else
    const bool canCallTitle = true;
#endif
    std::lock_guard<std::mutex> turn(g_textures);
    if (g_gameBase && canCallTitle) releaseRetired(g_gameBase, true);
    if (g_gameBase && g_txdCreated && canCallTitle) {
        destroyTxdSeh(g_gameBase);
        logf("txd: runtime TXD '%s' destroyed", kTxdName);
    }
    g_ready.store(false, std::memory_order_release);
    std::lock_guard<std::mutex> lk(g_mu);
    g_stagedRgba.clear();
    g_lastPreparedKey.clear();
    g_stagedDirty = false;
}

bool isReady() { return g_ready.load(std::memory_order_acquire); }

}  // namespace deardiary_txd

#endif  // _WIN32
