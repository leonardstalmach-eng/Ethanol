# Ethanol performance on the M5

**Start with Window mode and keep the game in front.** On one M5 MacBook Pro, Online averaged **28.25 FPS on foot** near spawn and **21.8 FPS while driving** in a separate, much shorter test. Neither test established a steady 30 FPS.

These measurements are from earlier local engine and client tests. The 2.3.9 review ZIP has not been benchmarked in game. The results below come from 30 December 2026 on a MacBook Pro with a 10-core M5 GPU and 32 GB of unified memory. All tests shown used MetalFX with frame generation off.

## Choosing a Story preset

| Preset | Output | Render scale | People and traffic | Standing FPS | Sprinting FPS | Sprint low FPS |
|---|---:|---:|---:|---:|---:|---:|
| NORMAL | 720p | 67% | 50% | 28.1 | 25.3 | 22.4 |
| SPRINT | 720p | 67% | 10% | 29.4 | 25.7 | 23.4 |
| BOOST | 1080p | 50% | 25% | 25.4 | 22.2 | 20.4 |

**NORMAL** is a good starting point. **SPRINT** cuts people and traffic to 10% and averaged just 0.4 FPS more on the sprint. **BOOST** offers higher output resolution at a lower frame rate.

Each preset ran twice in a window with the same daytime save, menu enabled and camera turns during the sprint. NORMAL used a two-frame queue limit. Both SPRINT and BOOST were tested before that change, so the results cannot isolate its effect. Other preset figures in the launcher date from 22 December 2026.

## Online

All Online runs used 720p output, 67% render scale, default population and a 30 FPS cap. The Story menu was off.

| Test | Time measured | Average FPS | Lowest interval FPS | P95 frame time |
|---|---:|---:|---:|---:|
| On foot, Window in front | 111.9 s | 28.25 | 26.35 | 33.6–44.9 ms |
| On foot, Full in front | 30.7 s | 24.00 | 19.97 | 48.9–73.2 ms |
| Driving, Window | 20.57 s | 21.8 | 21.3 | 58.8–63.8 ms |

**On foot.** The test used the stable client (0.4.0) in a populated session and included a short walk near spawn. A first windowed sample reached 29.97 FPS over 40.6 seconds. The longer repeat above covered 22 intervals. Scene load and player counts varied between runs.

**Driving.** A local session used the beta client (0.4.1 beta 2) with one player, midday lighting and full street density. The route followed nearby traffic. Two runs yielded four qualifying intervals, totaling 449 frames. The test required continuous driver-seat ownership, speed and matching movement. Counts near spawn included parked cars and do not establish how busy the entire route was. Local hosting and overlapping build work added load. Both qualifying runs used an experimental shader startup setting. Neither run with the default setting produced a complete driving interval. This short sample cannot establish an improvement or predict a public session.

## Reading the numbers

Average FPS divides total rendered frames by elapsed time across complete intervals of roughly five seconds. The low is the slowest interval average. Online intervals had to start and end after confirmed spawn with more than 3,000 draw calls at both ends.

P95 is the time within which 95% of frames finished. The table shows the range across intervals. A frame at 30 FPS has **33.33 ms** available, so an average near 30 can still hide noticeable pauses.
