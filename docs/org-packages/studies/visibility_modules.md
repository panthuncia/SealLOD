# ORG-VirtualShadowMaps, ORG-Transparency, ORG-DepthPyramid: consumer and architecture study

Read-only, by reading and grep. Nothing was built or run; each module's own CMake boundary audit was run as a script and passes.
Paths are relative to `BasicRenderer/` (BR). `P/` is `Plugins/`, `V` is `P/VirtualShadows` (head d57bd4b), `T` is
`P/Transparency` (f3f118e), `D` is `P/DepthPyramid` (a44d3b5), `C` is `P/ClusterLOD`, OMS is `ORGModuleServices`.
`V/src/PageManagement/` files are named `VirtualShadowMap<Name>Pass.cpp`; below `<Name>Pass` is short for that.
Line numbers are as of 2026-12-21.

## 0. Verdict

| | VSM | OIT | DepthPyramid |
|---|---|---|---|
| Links | ORG, OMS | ORG, OMS (the contract target needs only std) | ORG, OMS |
| Needs CLod to build? | No | No | No |
| Needs CLod to run? | **Yes, by accident**: CLod declares its settings (B1) | No | No |
| Reusable today? | No, not without copying BR code | Yes; a debug target and shader are forced on the host | Yes, up to 4096 padded texels |
| Host HLSL | `VsmHost/vsm_view.hlsli` (one macro) | `OitHost/oit_debug.hlsli` | none |
| Host C++ of substance | clipmap cameras, local face selection, persistent atlas, registry, state | frame, bindings, two insert points | a texture list |
| Own tests | audit only | audit only | audit only |
| Size without vendored code | ~13,900 lines | ~3,700 | ~700 |

OIT and DepthPyramid are in good shape. VSM is where the work is. None of the three reads environment variables or owns a
singleton. VSM reads `org::runtime::GetOpenRenderGraphSettings().numFramesInFlight` (V/src/VsmAtlas.cpp) and logs through spdlog.

## 1. Bugs and hazards

"Certain" means the code says so. No effect below was observed in a run.

**B1. VSM throws in a host without CLod.** It reads 15 settings it never declares, each with `.value()`, so the host gets
`std::bad_optional_access` with no setting name.
- Reads: V/src/VsmServices.cpp:60-64; SetupPass:205, 310, 456, 458, 460, 598, 600; AdmitPagesPass:71-73; AllocatePagesPass:65;
  ClearPagesPass:48; V/src/VsmExtension.cpp:305.
- `MakeSettingDescs` (V/src/VsmSettings.cpp) declares only the 11 receiver settings. CLod declares the others:
  C/src/Runtime/VirtualGeometry/Integration/CLodSettings.cpp:190-227, with defaults from `SARP_CLOD_VSM_*` variables.
- `VsmServices.h` calls the settings service optional. Without one, the build throws.
- Confidence: certain. Fix: proposal Q1.

**B2. DepthPyramid does not fill the coarse mips of a texture padded above 4096.** One SPD dispatch makes 12 mips from at most
4096x4096; its last group reduces only 64x64 texels of mip 6 (D/shaders/FidelityFX/ffx_spd.h:762-836). At 5120 wide the padding
gives 8192, so mips 7 and up are written only for the top left 4096 texels. Nothing checks: D/src/DepthPyramid.cpp:161 sets up
one dispatch, and only a comment (D/include/DepthPyramid/DepthPyramid.h:42) and the 12-mip clamp (:153) mention the limit.
- Effect: CLod's occlusion test loads mips up to the camera's `numDepthMips - 1` (`clodOcclusionCulling.hlsli`, about :80-108),
  so large objects at the right or bottom can be compared with unwritten texels and be culled wrongly, or kept needlessly.
- OMS `shaders/Hzb.hlsl` describes this overflow and splits the chain.
- Confidence: certain for the missing texels; the visible effect depends on what they hold.

**B3. A slowly moving sun never resets the shadow cache.** SetupPass:410-411 compares the light direction with the *previous
frame's*, with a threshold of cos 0.9999 (0.81 degrees), and :441 updates the previous direction every frame. Any drift slower
than 0.81 degrees per frame passes for ever. Cached pages keep depth rendered under an older rotation, while page tags and the
receiver's rebase (vsmReceiver.hlsli:1100-1130) assume the current one.
- I found no other invalidation for rotation, and BR's LightManager does not quantize the direction.
- Confidence: certain for the logic, medium for the visible effect. I did not establish how SARP's sun moves.
- Fix: compare with the direction the cache was last reset for. **Cost:** a moving sun then re-renders everything at each
  threshold step, so the threshold is an owner decision (question 1).

**B4. An overflowing invalidation queue skips local lights.** On overflow the pass covers the 22 clipmaps only
(InvalidatePagesPass:115-119), and the shader returns after that branch without processing the bounds
(vsmPageManagement.hlsl:1451 on). Spot and point pages keep stale casters. Certain; rare (more than 65,536 bounds in a frame).

**B5. `InvalidationQueue(capacity)` accepts more than the upload buffer holds.** V/src/VsmWriter.cpp:26 takes any capacity; the
buffers hold `VsmMaxInvalidationInputs` = 65,536 (V/src/VsmExtension.cpp:225, InvalidatePagesPass:39). The default fits, so only
a consumer hits this. Certain. Fix: clamp or throw.

**B6. Leaving `Frame::directionalClipmapCount` at 0 silently removes sun shadows.** The default is 0 (V/include/VSM/VsmFrame.h:55).
MarkPagesPass:77 and ResolveMarkedBlocksPass:60 use this field, while SetupPass uses the first directional light's view list. A
host that fills only the light gets no marked pages and no message. Certain. Fix: Q3.

**B7. Writers and VSM can hold different `State` objects.** If a host passes `writers` but leaves `state` null, the build makes
its own `State` (V/src/VsmExtension.cpp:84), and the writers read one nobody updates. Certain; BR passes both. Fix: take the
state from the registry, or throw.

**B8. `Reduce::Nearest` cannot give right results at the borders.** The shader forces padding to 0, and the reduction is a min, so
border texels become 0 (DepthPyramid.h:34 admits the padding "reads as 0", but its advice to clear the padding cannot work because
the shader ignores what is there). The name is also wrong: for reversed depth, min is the *farthest* value. Certain; no users.

**B9. Smaller hazards.**
- OIT creates its early-depth tile command buffer with one element, aliasable, then resizes it in the pass's update
  (T/src/OitAvboitExtension.cpp:495) although the size is known at construction. ORG guards backing changes
  (`RequireBackingMutationAllowed`). It works in BR; low to medium confidence that it can misbehave.
- `GetNumUAVMipLevels() - 1u` underflows for a texture with no UAV mips (DepthPyramid.cpp:153). Low severity.
- VSM's sun counters are stored only while a directional light exists (SetupPass, about :393-407), so they stay stale once it is
  gone. Hair reads `activeClipmapCount` (BasicRenderer/src/Integrations/Hair/BrHairExtension.cpp:65). Effect not traced.
- D's SPD counter has no `DeviceMemoryBarrier` where OMS's has one. Low confidence that it matters.

**Also:** `V/src/PageManagement/VirtualShadowMapSetupHistory.h` is untracked (dated 17 December) and nothing includes it. Its
comment describes keeping the setup history with the atlas, so that a rebuilt graph keeps its shadow cache. The committed setup
pass keeps that history in its own members, so by reading, a graph rebuild starts the cache over. Someone should finish or
delete it (question 6).

## 2. What a new consumer must do

### VSM
1. Link `ORGVirtualShadows::Core`; include `<VSM/...>`; stage shaders with `vsm_stage_module_shaders`.
2. Declare the 15 missing settings (B1).
3. Keep a persistent `DirectionalAtlas` and call `EnsureDirectionalAtlas` before every graph build.
4. Make a `WriterRegistry`, a `State`, `BuildOptions`, a `Build` and an `Extension`, and keep them consistent (B7).
5. Bind `VsmIn::View::PrimaryLinearDepth` and the anchor `vsm.frame-begin`; list the receiver pass names.
6. Register a `VsmHost/` shader root containing `vsm_view.hlsli`.
7. **Build the page-aligned clipmap cameras and page offsets, and choose the local light faces.** The module has no code for this.
   BR's is in BasicRenderer/src/Utilities/Utilities.cpp:543 (`setupDirectionalClipmaps`), Lighting/Lights/LightManager.cpp:255-340
   and 372-470, and Lighting/Lights/LocalShadowSelection.{h,cpp}. This is the largest obstacle.
8. Post a `vsm::Frame` each frame.
9. Write at least one writer (`vsm::IWriter`). CLod, SARP's grass and hair are examples.

Conventions the README should state: right-handed views looking down -z, row vectors, positive linear depth with `0x7F7FFFFF` for
"no surface", only the first directional light and first primary view are used, camera indices below 512, marking uses last frame's
depth and camera, and the shaders need `WaveMatch` and 64-bit structured buffer elements.

### OIT
Link `ORGTransparency::Avboit` (or only the contract, to write a provider or another technique); pass the module host, render size
and `enabled`; give two insert points; bind `HDRColor` and `DebugTarget` (`LinearDepth` is optional); post an `oit::Frame`; supply
`OitHost/oit_debug.hlsli`.
- The debug target and the debug shader are needed even by a host with no debug views.
- An absent `renderSize` silently means 1x1 (OitAvboitExtension.cpp:208). An absent `enabled` silently means no passes.

### DepthPyramid
Link `ORGDepthPyramid::DepthPyramid`; pass the host, the shader directory and a texture function. The best example of the three.

### All three
- No host sample or test runs without BR. Hair has one to copy: `P/Hair/samples/PlainOrgHost`.
- CMake's standalone default is `external/OpenRenderGraph` and `external/ORGModuleServices`; neither directory exists in the repos.
- No licence file or changelog.

## 3. API and code

**VSM names.** About 100 constants, structs and functions with a `Vsm` prefix sit in the *global* namespace (VsmLayout.h,
VsmSettingNames.h). Types are in `vsm::` and resource names in `Vsm::`, which differ only in case. There are two resolution structs
with the same fields: `vsm::ResolutionConfig` and `::VsmResolutionConfig`; CLod copies one into the other field by field
(C/include/CLod/Runtime/CLodCommon.h, `CLodVirtualShadowDefaultState`) and repeats the VSM's settings read there.

**CLod names left in VSM.** 17 files in V/src/PageManagement use pipeline or buffer names starting `CLod.VirtualShadow`. Also:
usage hint "Cluster LOD virtual shadow maps" (VsmAtlas.cpp:20, VsmExtension.cpp:389), assert texts (VsmLayout.h:306, 310),
`CLodReceiverHistory` (VsmLayout.h:669), every setting id (`clod...`), and the README's "Status" section, which is a migration note.

**VSM public surface.** `VsmExtension.h` exposes `FrameResources` and `Build` with about 35 internal resources. Pass constructors
take up to 15 positional `shared_ptr`s, so swapping two buffers compiles. `VsmLayout.h` (759 lines) mixes the writer ABI, setting
defaults and internal structs.

**Hand-written CPU/GPU pairs.** `VsmStats` (about 100 fields), `VsmFrameInfo`, `VsmClipmapInfo`, `VsmSliceCamera` and OIT's structs
(OitAvboitTypes.h, avboitTypes.hlsli) are written twice. Only sizes are asserted, so two swapped fields go unnoticed. Constants have
already drifted: `kVsmDefaultDirectionalLodBias` is 0.0 in HLSL (unused) and 1.2 in C++. Root-constant headers are already shared
between C++ and HLSL; that is the pattern to extend.

**Fake generality.** `VsmSanitizeVirtualResolution` ignores its argument and the page table is always 128x128, yet 12 passes look the
resolution settings up by name each frame, mostly for that number.

**Manifests.** VSM declares imports but no exports; OIT declares exports but no imports. ORG checks required imports up front and
names the module and pass (OpenRenderGraph RenderGraph.cpp, `ValidateModuleImports`), so OIT gives up that check.

**Two depth pyramids.** OMS has `Passes/HzbPass` with `shaders/Hzb.hlsl`: tested, handles sizes above 4096, has a far value and
max/min, and has no user in BR or the plugins. D adds in-place reduction, arrays, cubes and several textures. The vendored `ffx_*.h`
files exist in three identical copies (BR, OMS, D).

**Repeated scaffolding.** 13 `*BoundaryAudit.cmake` scripts and the `*_stage_module_shaders` functions are near copies. VSM's audit is
weaker than the others, and `VSM_PENDING_DIRS` in V/CMakeLists.txt:202-206 has no setter that I found.

**Single-occurrence names, deletable after a last grep:** HLSL `kVsmDefaultDirectionalLodBias`, `kVsmDefaultPageTableResolution`,
`kVsmDefaultPhysicalPageCount`, `kVsmMaxReceiverPageCount`, `kVsmMovedInstanceBitWordCount`,
`kVsmPhysicalPageAllocationGenerationMask`; C++ `VsmBlockCountPerAxis`, `VsmDynamicContentMask`, `VsmLocalMipCount`,
`VsmPredictedPageBitsetWordCount`, `VsmReceiverSubpagesPerAxis`.

## 4. Quick wins, in order

File counts are rough.

**Q1. VSM declares and defaults all its settings.** Fixes B1.
- Change: move the 15 declarations from CLodSettings.cpp to VsmSettings.cpp; read through one helper that falls back to the default.
  The `SARP_CLOD_VSM_*` overrides become BR's or SARP's job when it registers the settings. Settings the VSM never reads (debug light
  lists, source angle, local face limit, predictive invalidation) go to their readers, BR and CLod.
- Files: 6 to 8. API: no break if the ids stay. Performance: none.
- Risk: `CLodCommon.h` binds inline globals to `CLodVirtualShadowDefaultState()` during static initialization, and that reads
  these settings through CLod. Check how CLod resolves a setting before a host is installed before moving the declarations.
- Verify: a CPU test that builds with an empty settings service; BR's settings dump is unchanged.

**Q2. DepthPyramid: refuse what it cannot do, then support it.** Fixes B2 and B8.
- Change: first, an error for padded sizes above 4096 and for textures without UAV mips. Then split the dispatch as OMS does. Replace
  `Nearest`/`Farthest` with `Min`/`Max` plus a padding value.
- Files: 3 to 4. API: the enum is renamed (one user, BR). Performance: none up to 4096; one more dispatch above.
- Verify: read back every mip of a 5120x2880 ramp against a CPU reduction.

**Q3. Remove VSM's silent failures.** Fixes B4 to B7.
- Change: derive the clipmap count from the light's views and drop the frame field; include local faces on overflow; clamp the queue;
  take the state from the registry.
- Files: about 8. API: one frame field goes. Performance: the overflow frame costs more, no other.
- Verify: extend the writer registry tests; force an overflow with a spot light and check its pages.

**Q4. Compare the sun with the cache's own direction.** Fixes B3.
- Change: store the direction at reset. Files: 1. API: none.
- Performance risk: **real** with a moving sun; measure before choosing the threshold.
- Verify: turn the sun 0.1 degrees per frame and compare with caching disabled.

**Q5. Drop the `VsmHost/` hook.** Its one macro returns the depth texture's descriptor index, which BR implements by reading the
module's own logical name `VsmIn::View::PrimaryLinearDepth`. The module can do that itself.
- Files: about 5, including BR's `vsmHostView.hlsli`. API: hosts delete a file. Performance: none; shader keys change once.
- Verify: compile all VSM and receiver shaders; an unchanged gate image.

**Q6. Make OIT's debug output optional, and declare OIT's imports and VSM's exports.**
- Change: a no-op debug header by default; declare `DebugTarget` only when it is bound; throw on a missing `renderSize`.
- Files: about 5. API: only loosens, except the throw. Performance: none.
- Verify: build a graph without a debug target; unbind `HDRColor` and expect ORG's import error.

**Q7. Clean the leftovers.** The CLod labels, README status, stale comments, unused constants, B9's buffer size, and the
page-table resolution as a constant instead of 12 lookups.
- Files: about 25, mechanical. API: none. Performance: slightly fewer lookups per frame.
- Risk: CLod's own files use the same `CLod.VirtualShadow` prefix, and telemetry or gate scripts may match pass names. Grep the
  exact names first. Verify: compare the pass list and the gate.

## 5. Structural work, in order

**S1. Move clipmap building and local face selection into VSM.** Problem: step 7 of the VSM list.
- Change: a CPU-only part (`BuildDirectionalClipmaps`, local face selection with its hysteresis, cube face guard texels) with plain
  inputs. BR's LightManager calls it. Move the matching half of BR's `VirtualShadowBudgetTests`, which today links all of BR.
- Files: about 10. API: adds. Performance: none (same code). Risk: medium, since page offsets must stay bit identical.
- Verify: unit tests on recorded inputs from the old functions; an unchanged VSM gate.

**S2. One plain ORG host for these modules, as sample and test.** Without it, B1 and B6 could not have been noticed.
- Change: following HairPlainOrgHost: a depth pyramid over a synthetic depth, one VSM writer drawing a box under one sun, one OIT
  provider. It skips without hardware. Files: about 6 new. API: none. Performance: none. Best done after Q1 and S1.
- Verify: it runs in ctest without BR.

**S3. One source for CPU/GPU layouts.**
- Change: shared headers in the style of the root constants, or the generator chosen for CLod's page format if it covers plain
  structs. Do not start a second scheme. Add offset checks at once as a stopgap.
- Files: about 12. API: include paths may move. Performance: none if layouts stay. Verify: compare offsets and the compiled shaders.

**S4. One entry point and persistent state for VSM.**
- Change: move the atlas and setup history to ORG `KeptState`, as OIT did; one options struct makes registry, state and extension;
  hide `FrameResources` and `Build`; pass resources to passes as a struct, not 15 pointers.
- Files: 25 to 30. **Breaks API.** Performance: memory must still be shared between graphs, or VRAM doubles.
- Verify: VRAM report before and after; a graph rebuild must not reset the cache.

**S5. Names, as in the ORG-Materials pass.**
- Change: move the global `Vsm*` names into one namespace, delete the duplicate structs, put internals in `detail/`, split a
  graph-free target for writers' types. Do it together with S4, so consumers break once.
- Files: 60 to 80, including CLod, hair, SARP's grass and BR. **Breaks API**, mechanically. HLSL resource names can stay.
- Performance: none. Verify: build everything; generated shaders are unchanged.

**S6. One depth pyramid.** Keep DepthPyramid's interface and OMS's shader and dispatch planner; delete the other pass.
- Files: about 8. API: `HzbPass` goes or becomes the shared core. Performance: compare GPU time, as OMS's extra barriers may cost
  a little. Verify: Q2's test. If this is done soon, do it in place of Q2's second half.

**S7. Shared CMake helpers in OMS** for shader staging, audits and the standalone bootstrap.
- Files: about 30 across all modules. API: none for C++. Performance: none. Verify: identical staged trees; a planted violation
  fails each audit.

## 6. Looks bad, but leave it, because...

- **`vsmPageManagement.hlsl` is 2,266 lines with about 22 entry points.** Each compiles alone. Splitting is cosmetic and
  invalidates shader caches.
- **OIT's compile-time quality constants.** Fixed slices and downsampling let the shaders unroll. Share the constants (S3); do not
  make them settings.
- **OIT's contract and target split.** Clean, and already reviewed in the boundary survey.
- **DepthPyramid's vendored FidelityFX copy.** Harmless, and it keeps the package self-contained; it goes only as part of S6.
- **VSM's writer contract** (`IWriter`, `PassBuilder`, anchors). Three independent writers use it.
- **BR's debug views 25 to 32 as plain numbers in its OIT bindings.** Fragile, but the values match and it is BR's code.
- **The four-channel SPD intermediate for one scalar.** A small groupshared saving; not worth a change alone.

## 7. Questions for the owner

1. How far may the sun turn before the shadow cache resets? A smaller step is more correct and costs full re-renders. Or should the
   host quantize the sun direction?
2. May the `clod...` setting ids become `vsm...`? That breaks saved settings and scripts unless the old ids are aliased.
3. Must rendering above 4096 padded texels work now, or is an error enough for the moment?
4. Which depth pyramid stays: the module with OMS's shader inside (my recommendation), or OMS's pass?
5. Should clipmap building and local face selection live in VSM (my recommendation), or in a separate helper package?
6. Is the untracked `VirtualShadowMapSetupHistory.h` wanted work or a leftover?

## 8. Not checked

- Nothing was compiled or run. No bug above was reproduced.
- Standalone CMake configuration of each repository; Vulkan.
- ORG's behaviour for a resize during update of an aliased buffer (B9).
- Whether `vsmWriter.hlsli` compiles alone, as its comment promises: it uses `ResourceDescriptorIndex` without including
  `orgModuleAbi.hlsli`. Also which copy of the OMS headers wins, since VSM stages its own and the other two do not.
- How local faces are treated by the normal (not overflowing) invalidation path.
- `vsmReceiver.hlsli` and most of `vsmPageManagement.hlsl` line by line.
- How CLod resolves settings during static initialization (Q1).
