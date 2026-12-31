// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 githmagl - Dear Diary, https://github.com/githmagl/dear-diary (additional terms: NOTICE.md)
// Dear Diary — Native RAGE 9 Runtime TXD (Texture Dictionary) manager for fwui UIImage previews.
//
// Registers a runtime TextureDictionary ("dd_diary_txd") with a single dynamic texture ("dd_preview")
// in the game's g_TxdStore so native fwui UIImage elements inside Pause > Partita > Carica can display
// each save's screenshot + Leonida minimap with live pin natively, with zero external overlays.
//
// Threading model:
//   - requestPreview(...) is called from any thread (typically the worker thread or UI handler) and
//     decodes the JPEG screenshot + minimap via GDI+ into an RGBA8 staging buffer (896x504).
//   - tickOnGameThread(gameBase) MUST be called from the game/Kerosene fiber thread: it uploads the
//     staged RGBA8 pixels via CreateTextureFromPixels + RuntimeTxd::AddTexture/ReplaceTexture.
//   - shutdownOnGameThread() cleanly destroys the runtime TXD before DLL unload / hot-reload.
#pragma once

#include <cstdint>
#include <string>

namespace deardiary_txd {

// Texture dictionary and texture names referenced by UIImage in the native fwui layout.
constexpr const char* kTxdName = "dd_diary_txd";
constexpr const char* kTexName = "dd_preview";

// Output composite preview dimensions (screenshot 896x504 on top + crisp details card below).
constexpr uint16_t kPreviewWidth = 896;
constexpr uint16_t kPreviewHeight = 840;

struct PreviewRequest {
    std::string key;           // unique cache key (e.g. saveId)
    std::wstring shotPath;     // full path to 960x540 save screenshot JPEG (may be empty)
    std::wstring mapPath;      // full path to leonida_map.jpg (may be empty)
    std::string title;         // card headline (UTF-8)
    std::string detailText;    // multi-line details rendered crisply below screenshot (UTF-8)
    double x = 0.0;
    double y = 0.0;
    double mapMinX = 0.0, mapMaxX = 0.0, mapMinY = 0.0, mapMaxY = 0.0;
    bool hasCoords = false;
    bool starred = false;
    bool isCheckpoint = false;
    bool english = false;
};

// Initializes the module (stores gameBase and log callback). Safe to call multiple times.
void init(uint64_t gameBase, void (*logFn)(const char*, ...));

// Prepares an RGBA8 composite (screenshot + minimap pin) on the calling thread (worker-safe) and
// queues it for upload on the next tickOnGameThread(). No-op if `req.key` matches the current preview.
void preparePreview(const PreviewRequest& req);

// Clears the cached key so the next preparePreview() forces a re-render.
void invalidate();

// MUST be called on the game/Kerosene script fiber thread. Lazily creates the RuntimeTxd and uploads
// any newly staged RGBA8 buffer into "dd_diary_txd" / "dd_preview".
void tickOnGameThread();

// MUST be called on the game/Kerosene fiber thread during shutdown/hot-reload. Releases the TXD.
void shutdownOnGameThread();

// Returns true once the runtime TXD has been successfully registered in g_TxdStore.
bool isReady();

}  // namespace deardiary_txd
