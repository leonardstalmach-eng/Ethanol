# Story Quick Resume GPU timeout fix

A suspension can interrupt an in-flight GPU fence wait. The launcher and D3D shim already recognized the wake event, but the renderer’s 15-second timeout included the time its process spent stopped. That could terminate the game on the first frame back.

The launcher now waits for the hidden-window acknowledgement and the renderer’s GPU-drained acknowledgement. The renderer checks for Story requests from the existing 100 ms stall monitor. On the next frame boundary it settles outstanding submissions and waits for a separate fence on each of the graphics, compute and copy queues. It holds the submission and presentation locks across the pause. The launcher checks the exact ticket and a fresh acknowledgement twice, then stops the process. A busy renderer, missing response or stale ticket cancels the pause. The gate releases on cancellation, wake, or timeout if the launcher disappears.

The stall monitor also excludes verified suspension from its diagnostic stack-dump timer. The patch applies to both the relay and regular fence waits. For a polling interval that returns a timeout, it checks the launch-specific Story wake file. Each waiter can discount its own oversleep while keeping one full second of wait time, any delay since the wake and every prior stall. A successful wait avoids checking the filesystem. Missing markers, symlinks, stale timestamps, device removal, failed waits and Online sessions retain normal error handling. The launcher still writes the same marker immediately before continuing the process.

## Check the fix

The [2.4.3 engine source](https://github.com/leonardstalmach-eng/Ethanol/releases/download/v2.4.3/Ethanol-Engine-Source-2.4.3.tar.gz) contains the complete buildable workspace. Its `patches/quick-resume.diff` records the changes to the six GPU source files since 2.4.2. The patch is already applied in the archive. The two Rust modules in this directory match the versions in `vodka/crates/larp-gpu/src/host/`.

Run `bash EngineFix/test.sh` from the client checkout with a Rust 2024 compiler to test wake timing and invalid markers. Set `RUSTC` to an absolute compiler path if needed. Follow [the build guide](../docs/build.md) to rebuild the app. Use a matching renderer and launcher together.

For a live check, load a copy of a Story save, let the city finish loading and suspend the same session several times. Include holds longer than 15 seconds. Verify that the process stops, the window disappears and the same process resumes with continued city draws and no GPU wait error. See the [five-cycle report](../docs/performance.md#story-quick-resume). Save before quitting. Quick Resume keeps the session in RAM and cannot restore it after a restart.
