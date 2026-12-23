# Reproducible captures

How to get the same image from two launches of the demo, and what still differs. Measured in the materials cutover's
determinism stage (docs/material/Materials_Cutover.md, stage DT), 2026-12-10.

## What makes two launches differ

- **The frame index.** Many inputs follow the renderer's frame count: the camera jitter (a Halton sequence of 16; none while the path tracer accumulates),
  `PerFrameCB.frameIndex` (noise seeds), and the virtual shadow maps' own frame index (page management and the SMRT
  receiver hash). A script that waits a number of its own frames still captures at a different renderer frame in each
  launch, because loading takes a different number of frames. On the parallax panel this alone gives 0.18% mean
  absolute luminance difference between launches (median of 91 pairs, max 0.195%). Turning the jitter off does not
  help (0.13-0.24%): the other seeds remain.
- **Streaming timing.** Textures and CLod pages arrive at different frames, so temporal history (DLSS, accumulation)
  differs. On Bistro this is about 0.3% at a fixed frame, mostly foliage and emissive bulbs.
- **Frame time.** Material time, wind and animation advance by wall-clock frame time.

## Capture at a fixed frame

Pass `at_frame` to `capture.hdr` (TESTING.md "HDR capture"). The job waits for that renderer frame and reads it. Pick a
frame after loading settles; the job fails if the frame has passed when it is requested, or if it times out first.

```csharp
await ctx.WaitUntilStable();
await ctx.Commands.RunJob("capture.hdr", new { path = "cap/{target}.bin", targets = new[] { "hdr" }, at_frame = 700ul,
    timeout_seconds = 20.0 });
```

Measured (raster, DLSS, 2560x1600, launches of one build):

| Scene | Without `at_frame` | With `at_frame` |
|---|---|---|
| Parallax panel | median 0.18%, max 0.195% (14 launches) | median 0.004%, max 0.032% (10 launches, frame 700) |
| Bistro | 1.9% (2 launches) | median 0.30%, max 0.36% (8 launches, frame 1800) |
| Displaced panel, terrain RVT | | 9 of 10 at 0.002-0.03%; one launch that started late differed by 20% (open) |

SARP's renderer host has the same argument on `frame.capture` (SARP `docs/live_pso_profiling.md`), with the same frame
count and the same failure rules. There, take one capture first: the first capture adds copy sites and rebuilds the frame
graph, so it may not read the frame it names.

Readback copies take their requests when the frame is prepared, on the render thread (since cutover stage 5a). Before,
they took them while recording, on the submission thread a frame behind, so one capture could read some targets from
frame N and the rest from N+1. The change moved the frame an `at_frame` capture reads by one: do not pair captures from
before it with captures after it.

## `renderer.deterministic`

`renderer.deterministic {"enabled": true}` turns on the mode the statistical profiler samples in: frame time held at
zero (material time, wind and animation stop), camera jitter off, camera input stopped, texture streaming feedback
frozen. `{"enabled": false}` leaves it and restores the jitter from the `enableJitter` setting.

It freezes streaming wherever it is. On Bistro, turned on right after `WaitUntilStable`, it made launches differ more
(median 3.3%), because each launch froze a different set of mips. Use it only on scenes whose streaming has settled,
or when time-driven motion is the difference you need to remove. `at_frame` is the first tool.

## Checking a run

- "frame graph build N failed" in the log means a setting change did not apply. Compare only runs without it.
- The renderer logs "frame waits for publications" every 2 s while a publication blocks frames. After 5 s it names
  the root, and for the material table it adds the commit state, the blocked material row, and the texture residency
  behind it.
