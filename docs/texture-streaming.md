# Material texture streaming

A streamed material texture keeps only the mips its surfaces need, within a VRAM budget. Each texture holds a window,
mips `[top, last]`, loaded whole by its residency job (`TextureStreamingManager::RequestPipelineResidency`). The
residency policy decides `top`: one footprint per texture coordinate base, a 4 Hz policy tick with settle and slack rules, and a
budget controller that pulls demand back before anything overflows. It uses the same model as the Community Shaders
DXVK texture streamer (`external_refs/cs-dxvk-org`, `docs/development/texture-streaming.md` there).

Measurements on Zorah are in [performance/texture-streaming-results.md](performance/texture-streaming-results.md).

## Feedback

All demand is a **footprint**: log2 of the UV one screen pixel covers. It needs no texture's size, so one value serves
every texture sampled through the same coordinates: `top = log2(largest side) + footprint`, rounded to the finer mip.

The feedback buffer (`Builtin::Material::TextureStreamingFeedbackBuffer`) holds one word per streamed texture, at
`2 * streamingTextureID`: the texture's requested top mip + 1, written by samplers outside a material program. It keeps
the minimum (finest) value through a wave-reduced `InterlockedMin`, and the worker resets it every frame. The odd words
held a material's footprint until stage 14f of the materials cutover (`material/Materials_Cutover.md`), which deleted the
per-material path: materials report per coordinate base, as below.

**Material programs** write one footprint per (instance row, coordinate base) to their own
buffer (`Materials::Programs::Footprints`, contract in `Plugins/Materials/shaders/include/materialFootprint.hlsli`).
Their samples write nothing. `BrMaterialProgramTable` reads the buffer back every 8 commits, turns each texture role's
base footprint plus its static log2 offset (SlabCore `AnalyzeFeedback`) into a footprint for the role's texture, and
hands those to `ReportTextureFootprints`, which joins them to the next policy tick.

**Samplers outside a material program** keep writing their texture's word: terrain layers and RVT page generation,
Reyes displacement, ray tracing's alpha (`ClodHostRtSampleAlpha`, `Include/materials/clodHostRayMaterial.hlsli`) and the OMM bake's test mip. Their requested mips join the
same demand, converted to a footprint (`FootprintForTop`).

**Alpha tests write nothing.** Depth, shadow and visibility raster include overdraw and shadow texels; what is seen asks
through its material program, and alpha-tested textures keep their minimum resident size
(`AlphaTestedMaterialTextureMaxResidentTopMip`) whatever the budget.

## The policy tick

`RunResidencyPolicyTick` runs on the streaming worker every 250 ms (`TextureStreamingPolicy.h` holds the pure parts).
Readbacks that land between ticks fold into the finest report per texture.

Each texture holds its last report:

-   **On screen** for 1 s after it (`kVisibleTicks`).
-   **Held** for the next 7 s (`kHoldTicks` = 8 s in all): out of view, but kept for a turn of the camera.
-   After that it wants its coarsest allowed window: the last mip, or a binding's cap (alpha-tested coverage, terrain's
    `maximumResidentTopMip`).

Then, per texture with a window:

-   **Upgrades** wait one tick, or start at once when 3 or more mips short. What is on screen goes first, then the
    furthest short, up to `materialTextureStreamingRateMB` per second.
-   **Downgrades** need the window to be a mip finer than wanted for 5 s. So a surface out of view lets go of its
    detail about 13 s after it was last seen, and one that is still seen but further away after 5 s.
-   **Over the allowance**, the wait is off and the largest surplus goes first, down to what is wanted.
-   A window asked for and not resident after 10 s is asked again.

## Readiness

A streamed texture shows its bootstrap mip until a footprint reaches the policy and its window loads. Readiness counts
that as pending work (`MaterialTextureStreamingReadinessStats::pendingDemandTextureCount`, added to the readiness
snapshot's `pendingTextureReloads`):

-   Live material program rows whose streamed textures have had no footprint yet. A row stops counting when a readback
    asked for after it went live shows it, or after two such readbacks without it (off screen).
-   Textures a footprint since the last tick asks for finer mips than that tick's demand and window give.
-   Textures on screen whose window is coarser than wanted, with the upgrade in flight or not yet started.

The demo sampler, `WaitUntilStable` and SARP's readiness all read it. From a program going live to its window, expect about
0.6 s: a readback (every 8 commits), the next tick, and the load.

## The budget

The windows fit an **allowance**, which the process's memory shares give (`br::VideoMemoryShares()`, ORGModuleServices
`docs/memory-budget.md`): 92% of the budget, less everything that is neither a window nor idle in one of CLod's caches, and at
least 2% of it. Idle geometry therefore goes before a texture loses detail. The minimum keeps a full GPU from blurring every
texture to free almost nothing: once a scene has loaded, its windows often take a few dozen MiB. The budget is the OS's
local-memory budget for the process, or `materialTextureStreamingBudgetMB` where that is smaller. That setting is the budget of
everything that follows the shares, not of textures alone. What others take is smoothed: a rise counts within a second, a fall
takes tens, because a replaced window stays allocated until its last frame retires. The policy reports the windows' bytes, and
what demand would take on top without any pull-back.

Each tick the controller (`StepPullback`) sums what the windows would take at the current pull-back, from each texture's
computed window sizes, with no VRAM reading involved, so it does not wind up while the windows catch up:

1.  Over the allowance, it adds up to a mip per tick to **held** demand (textures not reported in the last second).
2.  Once held demand is at its coarsest, it does the same to what is **on screen**, up to
    `materialTextureStreamingVisibleOffset` mips (default 16: the budget holds whatever it costs, save for the minimum above).
3.  Under the allowance, after 5 s, it steps back a quarter mip per tick while the step would fit 95% of the allowance.

## Failed loads

A texture whose first load fails keeps its placeholder for good, and nothing waits for it. When only a change of window fails
(no memory, a read error), the texture keeps the window it has and the policy asks again after 10 s, doubling to 320 s
(`RetryTicks`). Such a texture does not count as pending work.

## How shaders find the image

A material texture with a streaming ID samples the image its row in the texture image table
(`Builtin::Material::TextureStreamingMetadataBuffer`) publishes, else the material's own descriptor
(`ResolveMaterialTextureDescriptor`, `materialTextureBinding.hlsli`). Per pixel that is a dependent chain: the material
record, then the row, then the sample.

Shaders find the table itself through the per-frame buffer (`PerFrameCB::textureImageTableDescriptorIndex`, written by the
frame from `TextureStreamingManager::PublishedImageTableDescriptorIndex`), not through the pass's binding. The table's
resolver is late bound (`PublishedStateResourceResolver::MakeLateBound`): passes still declare
`Builtin::Material::TextureStreamingMetadataBuffer`, but it resolves to a fixed stand-in, so a new table is not a binding
change and kept recordings stay current. The declaration still carries the table's upload waits. A pass whose shader reads
the table must declare `Builtin::PerFrameBuffer`. `BASICRENDERER_TEXTURE_TABLE_LATE_BOUND=0` binds the table as before (for
A/B; shaders still read the per-frame index).

A published table owns the images its rows name. When a texture is destroyed, the worker writes its row empty
(`RetireDeadTextureImageRows`), and the image is freed once the last frame that reads an older table has retired.

Material programs bind their textures through their instance rows and resolve them the same way. The per-row resolved
descriptor table the fixed material evaluation read (`ResolveMaterialTextureDescriptorsPass`) went with that evaluation's
table in Materials_Cutover.md stage 14e.

## Settings and switches

| Name | Default | Purpose |
| --- | --- | --- |
| `materialTextureStreamingBudgetMB` / `SARP_TEXTURE_STREAMING_BUDGET_MB` | 0 | The process's budget in MiB, for tests; it only lowers the OS's, and 0 leaves that |
| `materialTextureStreamingVisibleOffset` / `SARP_TEXTURE_STREAMING_VISIBLE_OFFSET` | 16 | How many mips what is on screen may step down over the budget |
| `materialTextureStreamingRateMB` / `SARP_TEXTURE_STREAMING_RATE_MB` | 1024 | Upgrades started per second, in MiB |
| `SARP_TEXTURE_FEEDBACK_FORCE_MIP=<n>` | | Every texture at mip n (within its caps), still held to the budget |
| `SARP_TEXTURE_STREAMING_LOG_SECONDS` | 10 | How often the policy logs its budget line |
| `SARP_TEXTURE_STREAMING_REQUESTS_FILE=<path>` | | With each budget line, rewrite `<path>`: one line per on-screen texture with its pipeline key, largest side, wanted window before pull-back and resident window (tab separated). Compare two runs of one view by key |

The policy's last tick is in `MaterialTextureStreamingStats::budget`, and in the log:

```
Texture streaming: budget B MiB, VRAM use U MiB, not windows or idle N MiB, allowance A MiB; windows R MiB
resident, C MiB committed, W MiB wanted (V MiB on screen, X MiB unconstrained); pull-back held h on screen v; ...
```
