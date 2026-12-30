# Ethanol performance on the M5

## WinMac Online preview

On 30 December 2026 a MacBook Pro with a 10-core M5 GPU and 32 GB of memory reached a freeroam spawn on a public VI:MP server. The game used WinMac 0.1.22, 1280 × 720, MetalFX at 67%, full requested traffic, people and draw distance, and a 30 FPS target without frame generation. These were short connection tests with a separate test profile, muted audio and a scripted start-screen press.

- GPTK 4.0 beta 4 with Stable 0.4.0 received a welcome, spawn and 25 subsequent reports of packets exchanged. The server reported 19 of 64 players at connection. The Mac menu helper reported ready.
- GPTK 3.0 with Beta 0.4.1-beta.2 reached a local test spawn. On a different public server, Stable received a welcome and menu readiness but the server declared no freeroam spawn.
- The initial tests skipped shader preparation and showed severe stutters, including intervals under 1 FPS and others around 8 FPS after loading. The preview now enables automatic shader preparation on the Online cache. Allow several minutes on first launch.

### Warmed public join with GPTK 3.0

A follow-up used the Swift launcher path, a separate Scarlett path, VI:MP Stable and the same picture settings. On this Mac the initial shader preparation took 216.7 seconds. WinMac reported 23,501 translations, 2,192 cached entries and 196 unsupported entries. The next launch reused 2,681 compute pipelines. Its archive scan took about two seconds. New graphics pipelines can still compile as the scene changes.

The public server reported **20/64** players at connection. VI:MP logged its welcome, the freeroam spawn, menu readiness and 65 subsequent reports with traffic in both directions. The launcher showed **In game** and returned to Ready on stop. No chat, input latency or driving test was performed.

| Near spawn, stationary | Frames | Seconds | Average FPS | Lowest five-second sample |
|---|---:|---:|---:|---:|
| All complete intervals after spawn | 1,590 | 60.20 | 26.41 | 16.71 |
| Last six intervals, included above | 844 | 30.08 | 28.06 | 24.76 |

The averages divide the difference in WinMac’s cumulative rendered frame counter by the elapsed time between the first and last included summaries. The first summary after spawn was the baseline, so the partial interval containing loading is excluded. Frame generation was off. WinMac does not provide the legacy draw count used in the older benchmarks below. The first pass and the follow-up used different caches, servers or session conditions. The change in FPS cannot be attributed entirely to prewarming.

The two toolkits ran different sessions. These tests cannot rank them or establish driving performance. A 30 FPS reading at startup is not evidence of 30 FPS in play.

## Legacy engine results

**Start with Window mode and keep the game in front.** On one M5 MacBook Pro, Online averaged **28.25 FPS on foot** near spawn and **21.8 FPS while driving** in a separate, much shorter test. Neither test established a steady 30 FPS.

These tests ran on 22 and 30 December 2026 on a MacBook Pro with a 10-core M5 GPU and 32 GB of unified memory. They used earlier local engine and client builds. The following tables are for earlier versions of the legacy engine. **FPS here counts frames rendered by the game.** Generated frames are excluded.

## Choosing a Story preset

These three presets ran on 30 December with MetalFX and frame generation off. Render scale sets the size of the picture before upscaling. The engine reported 864 × 480 input at 720p and 67%, and 960 × 544 at 1080p and 50%.

| Preset | Output | Render scale | People and traffic | Standing FPS | Sprinting FPS | Sprint low FPS |
|---|---:|---:|---:|---:|---:|---:|
| NORMAL | 720p | 67% | 50% | 28.1 | 25.3 | 22.4 |
| SPRINT | 720p | 67% | 10% | 29.4 | 25.7 | 23.4 |
| BOOST | 1080p | 50% | 25% | 25.4 | 22.2 | 20.4 |

**NORMAL** is a good starting point. **SPRINT** cuts people and traffic to 10% and averaged just 0.4 FPS more on the sprint. **BOOST** offers higher output resolution at a lower frame rate.

Each preset ran twice in a window with the same daytime save, menu enabled and camera turns during the sprint. NORMAL used a two-frame queue limit. Both SPRINT and BOOST were tested before that change, so the results cannot isolate its effect. Other preset figures in the launcher date from 22 December 2026.

## What 2× frame generation changes

In Story, try **FLUID** for smoother camera motion. For a more direct response when steering or aiming, start with **NORMAL**. To compare them on your Mac, use the same route, window size, population and upscaler. Set **Frame generation** to **Off** for one run and **2×** for the next.

Upscaling fills in pixels within a frame. The tested engine used FSR frame generation with either MetalFX or FSR upscaling. It inserts an extra image between rendered frames without a new game update. This can add a slight delay. Switching upscaling off also disables generation.

The preset list labels the projected output **est.** It doubles the rendered rate and rounds. For FLUID that gives an estimated **59 FPS** standing and **53 FPS** sprinting. The estimates assume generation stayed active and every frame reached the display. They can overstate the result if the engine lacks its generation component or upscaling falls back. These tests did not measure the display’s actual output or input latency.

### Matching Story presets · 22 December 2026

Both presets used **720p, MetalFX at 67%, 50% people and 50% traffic**. Each row averages two runs from the same test series. The low is the lowest reported sprint sample across both runs.

| Preset | Generation | Standing FPS | Sprinting FPS | Sprint low FPS |
|---|---|---:|---:|---:|
| NORMAL | Off | 30.8 | 28.3 | 26.0 |
| FLUID | 2× | 29.7 | 26.7 | 23.2 |

FLUID averaged **1.6 fewer rendered FPS** while sprinting. Repeat runs on this Mac could differ by 1–3 FPS, so the cost can vary. The launcher still lists this FLUID result alongside a newer NORMAL measurement. Use the same-day pair above for comparison.

### Other on/off checks · 22 December 2026

A separate series compared upscalers at 720p and 67% scale on the city sprint. A 1080p test measured the same stationary view at noon. Each cell shows the two readings or the reported range in rendered FPS.

| Scene | Upscaler | Off | 2× |
|---|---|---:|---:|
| 720p sprint | MetalFX 67% | 28.9, 30.0 | 30.2, 29.3 |
| 720p sprint | FSR 67% | 30.9, 28.5 | 29.1, 29.2 |
| 1080p standing | FSR 50% | 27.9–28.9 | 25.4–26.9 |

The 720p differences were small relative to run variation. At 1080p the GPU had less headroom and the 2× readings were lower. The notes do not record density separately for every run. The tester also saw grain on cloth and moving edges with FSR upscaling and preferred MetalFX. That observation concerns the upscaler. The tests did not isolate visual artifacts caused by frame generation.

### Earlier 1080p configuration · 30 December 2026

With **1080p, FSR at 67%, 2× generation and both densities at 50%**, two runs averaged **18.4 FPS standing** and **17.7 FPS sprinting**. The slowest sprint interval averaged 17.1 FPS. The sprint covered 1,370 rendered frames in 77.31 seconds. P95 frame times ranged from 60.9 to 71.8 ms, so none of the 15 intervals met the 33.33 ms target.

There was no matching run with generation off at this scale. BOOST changes the upscaler, scale and street density as well as generation. The difference between those results cannot tell you the cost of 2× alone.

## Online

All legacy Online runs on 30 December used 720p output, MetalFX at 67% render scale, default population and a 30 FPS cap. Online keeps frame generation and the Story menu off, even with FLUID selected.

| Test | Time measured | Average FPS | Lowest interval FPS | P95 frame time |
|---|---:|---:|---:|---:|
| On foot, Window in front | 111.9 s | 28.25 | 26.35 | 33.6–44.9 ms |
| On foot, Full in front | 30.7 s | 24.00 | 19.97 | 48.9–73.2 ms |
| Driving, Window | 20.57 s | 21.8 | 21.3 | 58.8–63.8 ms |

**On foot.** The test used the stable client (0.4.0) in a populated session and included a short walk near spawn. A first windowed sample reached 29.97 FPS over 40.6 seconds. The longer repeat above covered 22 intervals. Scene load and player counts varied between runs.

**Driving.** A local session used the beta client (0.4.1 beta 2) with one player, midday lighting and full street density. The route followed nearby traffic. Two runs yielded four qualifying intervals, totaling 449 frames. The test required continuous driver-seat ownership, speed and matching movement. Counts near spawn included parked cars and do not establish how busy the entire route was. Local hosting and overlapping build work added load. Both qualifying runs used an experimental shader startup setting. Neither run with the default setting produced a complete driving interval. This short sample cannot establish an improvement or predict a public session.

## Reading the numbers

The **30 December** results divide total rendered frames by elapsed time across complete intervals of roughly five seconds. The low is the slowest interval average. Story measurements exclude loading and the transition into the sprint. Online intervals had to start and end after confirmed spawn with more than 3,000 draw calls at both ends.

The **22 December** figures use the earlier sampling method. The FPS reading covered about one second in five, so those numbers can miss brief slowdowns. Compare results within each series.

P95 is the time within which 95% of frames finished. The table shows the range across intervals. A frame at 30 FPS has **33.33 ms** available, so an average near 30 can still hide noticeable pauses.
