# Ethanol performance on the M5

## Switching missions in 2.4.4

An isolated M5 test using the release replay plug-ins and compatibility setting completed two switches without restarting the game. These are elapsed times from the plug-in receiving a request to the game confirming the checkpoint. They exclude the initial game launch. A scene can take longer to appear.

| From | To | Seconds |
|---|---|---:|
| Company Cars 04 | Gone Fishing 02 | 58.9 |
| Gone Fishing 02 | Company Cars 04 | 67.4 |

This was one round trip with scripted controller input for player selection and movement. A separate launcher test reopened the picker after the Company Cars scene. Earlier trials had two load crashes and one wait at an idle character. The preview waits for stable gameplay and uses the engine’s compatibility setting for thread-local storage in replay. These results cover two checkpoints. Other saves, missions or hardware can behave differently. If the character is idle in free roam, move briefly.

## Story Quick Resume

On an Apple M5, a companion build with the 2.4.3 renderer and the same launcher suspension code resumed **five times in one live Story session**. We used a copy of a save in the city, a 1280 × 720 window, 67% render scale, frame generation off and default traffic and pedestrian density. The release app uses the Integrated preview identity and release labels.

| Cycle | Suspended (s) | Window visible (s) | Game in front (s) | Result |
|---:|---:|---:|---:|:---|
| 1 | 42.56 | 0.115 | 0.557 | PASS |
| 2 | 19.21 | 0.127 | 0.451 | PASS |
| 3 | 3.59 | 0.096 | 0.507 | PASS |
| 4 | 42.36 | 0.043 | 0.495 | PASS |
| 5 | 22.36 | 0.043 | 0.479 | PASS |

The timings are approximate. We sampled process state about every 250 ms and window visibility about every 130 ms. The two return times start at the launcher’s wake signal. They measure window state only. The test did not measure the first playable frame or controller latency.

Each pause required all three GPU queues to finish. During each hold the game window disappeared, the renderer stopped and its Metal counter stayed flat. Each wake returned focus to the same process and produced multiple fresh city rendering samples. The test logged no crash or GPU timeout. The suspended renderer retained roughly 15–17 GiB of memory.

This single session did not cover longer holds, Mac sleep, mission transitions or Online. Save in game before quitting.

## Earlier FPS and frame generation tests

> The following measurements come from earlier local builds. They do not establish the frame rate of 2.4.3. Allow for a shader warmup on first launch.

**Start with Window mode and keep the game in front.** On one M5 MacBook Pro, Online averaged **28.25 FPS on foot** near spawn and **21.8 FPS while driving** in a separate, much shorter test. Neither test established a steady 30 FPS.

These tests ran on 22 and 30 December 2026 on a MacBook Pro with a 10-core M5 GPU and 32 GB of unified memory. They used earlier local engine and client builds. The review ZIP has not been benchmarked in game. **FPS here counts frames rendered by the game.** Generated frames are excluded.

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

All Online runs on 30 December used 720p output, MetalFX at 67% render scale, default population and a 30 FPS cap. Online keeps frame generation and the Story menu off, even with FLUID selected.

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
