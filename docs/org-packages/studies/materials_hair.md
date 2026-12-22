# ORG-Materials and ORG-Hair: consumer and architecture study

Everything here comes from reading code. Nothing was built or run, and no bug was reproduced.
Paths are relative to `BasicRenderer/`; `M` = `Plugins/Materials`, `H` = `Plugins/Hair`.
"Item 3" and "item 4" are the remaining items of the handoff's "Library reuse decisions" (standalone build; small items).

## 1. Bugs and hazards

| # | What | Evidence | Confidence |
|---|---|---|---|
| B1 | **An interrupted offline compile leaves an archive that is accepted but lists programs that were never compiled.** `UpdateWarmCache` plans first; the plan writes the coverage, resource and displacement sets. Each write goes through `UpdateArchiveLocked`, which stamps the archive with the *current* identity and keeps the old compiled side's `programs`. `host.compile` runs next, and the real entries are written last. If the process dies during the compile, after a generator or kind-schema change, the next launch accepts the archive and `Archived(program)` is true for programs whose shaders do not exist. BR's family bind policy trusts that answer, so it binds the material's own program and compiles it on demand. | `M/src/ProgramWarmCache.cpp:236-241, 303-304`; `M/src/ProgramSourceStore.cpp:606-637`; reader `BasicRenderer/src/Integrations/Materials/Store/MaterialManager.cpp:961` | High for the code path |
| B2 | **Usage records are deleted before the archive that absorbs them is written.** `TakeUsage` removes each file while reading, including files it failed to read. An interruption or an exception from the host's compile loses them until a launch records them again. | `M/src/ProgramSourceStore.cpp:677-698`; called at `ProgramWarmCache.cpp:73` | High |
| B3 | **Importing before kind registration drops features, and the module does not report it.** The library builders ask `F82Available()`, `SubsurfaceAvailable()` and so on, and build a simpler graph when the answer is no. Reporting is left to each loader. BR's glTF loader warns (`GlTFLoader.cpp:1504-1551`), and BR registers early as a workaround (`BasicRenderer/src/BasicRenderer.cpp:2462-2464`). `MaterialsCompileReport` does not register the built-ins, so it can report another program than a renderer runs. | `M/SlabCore/src/MaterialLibrary.cpp:127-230, 354-501, 1187` | Certain for builder graphs; the effect on `.mtlx` input was not checked |
| B4 | **The archive identity and the registered-kinds HLSL depend on registration order.** The hash walks schemas in registration order. A tool and a host that register the same kinds in another order reject each other's archive and get different text for every lit shader. | `M/src/ProgramSetArchive.cpp:169-186`; `M/src/MaterialKinds.cpp` (`GenerateRegisteredKindsHlsl`) | Certain by code; latent, BR has one order |
| B5 | **`SharedProgramCache` is keyed by pipeline service only.** A second `Options` with other `programDefines` on the same host silently gets the first one's pipelines. | `M/src/MaterialEvaluation.cpp:133-144` | Certain by code; needs a host with two classifications |
| B6 | **A damaged generated program file is never repaired.** `Ensure` fails with "exists with other bytes (a generated file is never rewritten)", so that material fails at every launch until someone deletes the file. The name is a hash of the text, so a rewrite is safe. | `M/src/MaterialProgramSources.cpp:55` | High |
| B7 | Fixed `<target>.tmp` names: two processes that share a folder can collide, and one write fails. Other writers in the module already use unique names. `WriteRegisteredKindsHlsl` is not atomic at all. | `M/src/ProgramSourceStore.cpp:26-49`; `M/src/MaterialKinds.cpp:119` | Medium |
| B8 | `EnsureBinCapacity` doubles in a `uint32_t` and never checks `kMaxBins`. It does not terminate above 2^31, and accepts more bins than the two-level scan supports. | `M/src/MaterialsModule.cpp:215`; limit at `M/include/ORGMaterials/MaterialEvaluation.h:45` | Certain; needs absurd or wrong input |
| B9 | `RegisterShaderRoots` does not check that the staged folders exist, and reports a failed kinds write only through a flag in its result. | `M/src/ShaderRoots.cpp:36-69` | Certain; hurts first-time consumers |
| B10 | Graph deserialization range-checks types and node classes, but not colour space, missing-texture rule, origin, read, alpha mode or derivative. A damaged file that passes the outer checks can carry invalid enums. | `M/SlabCore/src/MaterialGraphSerial.cpp` | High; low impact |
| B11 | Hair's CPU rod solver calls `getenv` in a public header, once inside a per-point loop. How often that path runs was not checked. | `H/include/Hair/HairRodCpu.h:732, 1377` | Certain; low impact |
| B12 | `SaveGroomFile` truncates in place. The reader detects a short file through its stored size. | `H/src/GroomFile.cpp` | Certain; low impact |

Fix for B1 and B2 together: collect the three sets and the entries, do one archive write after the compile, then delete the
usage files that were absorbed. The generated dispatch `.hlsli` files must still be written before the compile; only the archive
write moves. About 3 files, no API or shader-text change. Test: a `host.compile` that throws, then check that the old archive
still reads as stale and that the usage files are still there.

## 2. ORG-Materials: what a consumer meets

### 2.1 Offline compiler or codegen only
Works today: `ORGMaterials::Core` builds without ORG (`ORGMATERIALS_BUILD_ORG=OFF`) and its CPU tests run standalone.
The call order is: register kinds, close registration, load a graph, `RegisterHostProviders`
(`M/SlabCore/src/MaterialProviders.cpp:252`), `CompileMaterial`, `GenerateProgramHlsl`, optionally `ProgramSourceStore`.

What gets in the way:
- **MaterialX.** `MaterialsMtlx` is built only `if(TARGET MaterialXFormat)`. The library folder comes from
  `MATERIALX_LIBRARIES_DIR` on `MaterialXCore` (`M/CMakeLists.txt:316`), a property that only BR's
  `cmake/MaterialX.cmake:76` sets. With upstream or vcpkg MaterialX the value is `NOTFOUND` and is used unchecked. Without
  MaterialX the loader disappears with no message. **Item 3 does not mention this.**
- **Kinds.** The only function that registers, closes and writes the kinds dispatch as one unit is `RegisterShaderRoots`, which is
  in the Org target. Its only dependency there is the module services' prefix table. An offline host repeats the steps by hand (B3).
- **No tool emits HLSL.** `M/tools/MaterialsCompileReport.cpp` prints a report and uses a `detail/` header.
- **No recipe.** Neither the README nor the host contract shows this path.
- `SLAB_REFERENCE_CACHE` and the `%TEMP%/slab_reference_tables` default are missing from the README's process-wide state list.

### 2.2 Renderer with its own G-buffer
The host supplies module services (OMS has default implementations: `DefaultModuleHost.h`, `DefaultModulePipelineService.h`,
`DefaultPublicationService.h`), the `MaterialsHost/` HLSL hooks (Host_Contract section 2), and builds the seven evaluation passes itself.

- **The size of the job is hidden.** BR's side (`src/Integrations/Materials` plus `shaders/host/materials`) is about 12,000
  lines, against about 1,550 for Hair. Part of that is BR's material store, but `BrMaterialPrograms.cpp` (2,079 lines) mixes
  CLod, Reyes and voxel buckets with things every host needs: proxy until built, pipeline readiness, gate bins, the coalescing
  readback, footprints, late provider registration.
- **The own-G-buffer route exists but nobody can find it.** Include `materialKernel.hlsli` and call
  `MaterialsEvaluateFittedKernel` (`M/shaders/include/materialKernel.hlsli:319`); the SurfaceLite preset gives one closure in 36 bytes.
  Or use `RegisterContributorProgram`. Neither the README nor the host contract names the kernel or SurfaceLite.
- **There is no path from nothing to a drawn material.** There are no fallback hooks and no sample. Hair has both.

### 2.3 Remaining BR and Skyrim assumptions
- `"br.proxy"` (`M/src/ProxyProgram.cpp:30, 51`); `br.parallax_scale`, `br.parallax_fade`, `br.displacement_scale` in the Skyrim library
  (`M/libraries/skyrim/src/SkyrimMaterial.cpp:684-696`); `BR_TEST_THREADS`; the `BR_materials_*` glTF extension names.
- `ProgramVariantBits` in the public `ProgramSetArchive.h` is BR's list of variants (Reyes, voxel, ray hit, path trace, forward).
  Another host needs opaque host bits.
- `libraries/skyrim` is always added (`M/CMakeLists.txt:85-86`), with no option.
- Public headers contain about 258 lines with plan ids (OPn, Dn, Wn) and 124 references to BR's `docs/material`.
- Magics `BRMG` and `BRPL`: harmless, leave them.

### 2.4 API and docs
The README and `Host_Contract.md` are accurate: every version in the README's table matched the code. Compile options have usable defaults.
- Headers that look internal: `MaterialNodeImport.h`, `MaterialNodeDefs.h`, `MaterialDerivatives.h`, `SlabStorage.h`, `SlabCompiler.h`,
  the two reference headers, and `detail/ComposePlans.h` through `ProgramRuntime.h`. Confirm with a consumer before moving them.
- `ProgramSourceStore` holds program files, dispatches, resource sets, archive, usage and pruning in one class.
- No licence file in Materials, Hair, ClusterLOD, ORGModuleServices or BR. The openpbr header is Apache-2.0, so vendoring it needs its
  notice. Checked-in files derived from MaterialX need one too.

### 2.5 Is item 3 well scoped?
Its listed parts are right. It misses:
1. MaterialX sourcing and a clear error (2.1).
2. The seven GPU tests. They are in `BasicRenderer/tests`, but include only module headers and `SlabGpuHarness.h` (626 lines: D3D12, DXGI,
   the DXC header). The README says they need to live in BR; they do not. Someone who edits module shaders standalone has no test.
3. BR paths in `MaterialsModuleTests` (`M/CMakeLists.txt`, about 255-290).
4. An acceptance test. "It configures" is weaker than "a sample draws". The paused reuse plan had this (R7, R11, G4), and the CLod
   adapter (R10); neither item 3 nor item 4 took them over.
5. An option for the Skyrim library, licences, and ssh-only submodule URLs.

Item 4 is small and fine. The handoff gives no list of the test switches to retire, so it needs one. I did not check which
switches gate profiles use.

## 3. Declared twice, by hand

### 3.1 CPU and GPU pairs (all values I compared match today)
| Concept | C++ | HLSL |
|---|---|---|
| Requirement bits, slot classes | `Graph/MaterialProviders.h:35, 54-66` | `materialProgram.hlsli:94-113` |
| Span flags, instance row | `MaterialInstanceData.h` | `materialProgram.hlsli:117-138` |
| Binding span entry | `MaterialBindingSpans.h:42` | `slabBindingSpan.hlsli:16` |
| Dynamic record hash | `MaterialDynamicRecord.h` | `materialDynamicRecord.hlsli:26-39` |
| Fit op codes (packer also duplicated in C++: `MaterialHlslProgram.cpp:74`, `ComposePlans.cpp:33`) | `Slab/SlabFit.h:115` | `surfaceFit.hlsli:21-26` |
| Surface header bits | `SlabRecord.cpp:15-34` | `surfaceHeader.hlsli:8-34` |
| Surface record body | `SlabRecord.cpp:451, 686` | `surfaceRecord.hlsli` |
| Compose plans | `ComposePlans.cpp`, `detail/ComposePlans.h` | `materialOverlayCompose.hlsl:43, 79-130` |
| Overlay record | `OverlaySources.h` | `materialOverlayTypes.hlsli:18-33`, `materialOverlay.hlsli:20-44` |
| Footprints | `MaterialFeedback.h:41, 70` | `materialFootprint.hlsli:18-20` |
| Compose lists, pixel ref | `MaterialEvaluation.h` | `composeList.hlsli:19-23`, `materialClassification.hlsli:29, 55` |

Input ids, kinds, registered kinds and the MaterialX stdlib are already generated and checked by tests. Extending that generator to the
constants, masks and flat structs is the natural step. The record's encode and decode bodies should stay by hand: they are algorithms, and
the GPU tests compare both sides.

### 3.2 Serializers
| Format | Writer and reader | Verdict |
|---|---|---|
| Program archive, usage | `M/src/ProgramSetArchive.cpp:22, 37, 90, 110, 197-285` | Share the byte reader and writer |
| Material graph | `M/SlabCore/src/MaterialGraphSerial.cpp` | Same; add the enum checks (B10) |
| Provider library | writer `M/src/ProviderLibrary.cpp:60` (free functions), reader `M/src/ProviderLibrary.cpp:73` | Same |
| Skyrim arguments | `M/libraries/skyrim/src/SkyrimMaterial.cpp:41, 77` | Same |
| Reference tables | `M/SlabCore/src/SlabReference.cpp:129-170` | Self-checking cache; leave |
| Groom file | `H/src/GroomFile.cpp`, one `ForEachArray` table drives both directions, with stride and bounds checks | **Good; a model for others** |

The **CLod-style schema generator** would fit 3.1's flat structs and masks. It fits the archive and graph poorly: they are recursive,
variable-length, versioned, CPU-only and rebuilt on mismatch. One shared bounded reader and writer in Core covers them.
Outside the modules, BR has at least four more hand-written reader/writer pairs (`NifLoader.cpp:1172, 1348`, `USDMaterialCache.cpp:31, 49`,
`RendererShaderStore.cpp:169`, `StaticSceneRecipe.cpp:137`), and OMS has one (`ShaderStore.cpp:95, 109`).

### 3.3 HLSL duplicated between packages
Comparing top-level function names (a regex, so approximate) found no module function re-implemented in BR or the other plugins; the shared names are host hooks.
Three host files do repeat the same stub table macros (`Include/materials/clodHostRasterMaterial.hlsli:33-36`,
`clodHostRayMaterial.hlsli:39-42`): small, could be one module header.

## 4. ORG-Hair (another session owns it: proposals only)

Good: `samples/PlainOrgHost` runs the module on plain ORG with a golden image; five of the seven shader interfaces have fallbacks; C++ and HLSL share one set of struct headers;
the groom format is table-driven. This is the package closest to usable by others.

What a consumer meets:
- Alembic is required even to load a finished `.groom` at runtime.
- Tests, `HairGroomCheck` and the sample always build; there is no option.
- The README (33 lines) says the defaults are the repository's submodules, but there is no `.gitmodules`. The real documentation is
  BR's `docs/hair.md` (4,632 lines).
- The sample takes DXC and the Agility SDK from a sibling BR checkout.
- `HairCapacities` defaults to about 475 MB of GPU memory, allocated at the first groom and never resized. Grooms can only be cleared all together.
- Names are still `br::hair`, `"Hair/..."` and `BR_HAIR_*`, unlike Materials after its rename.

Code: `HairRuntime.cpp` is 5,394 lines, with `UpdateFrame` at 970 (from 4402) and `PlanColliders` at 515 (from 3883). `RegisterHairCommands` is 782 lines (`HairCommands.cpp:1039`).
Public `HairRuntime.h` (1,689 lines) mixes settings, stats, debug and plan types. The CPU reference solver is a public 1,754-line header.

## 5. Proposals, in order

"Text" = changes HLSL that shaders include, so expect recompiles. Editing a fingerprinted C++ file also makes the matching import caches rebuild.

### Quick wins
| # | Change | Files | API | Text or caches | Verify |
|---|---|---|---|---|---|
| Q1 | One archive write after the compile; delete usage afterwards (B1, B2) | ~3 | no | none | Test with a throwing compile |
| Q2 | Core function that registers built-ins, closes registration and writes the kinds folder; `RegisterShaderRoots`, tools and offline hosts use it. A diagnostic from the builders when a feature is dropped (B3, B9) | ~8 | adds | none if text stays identical | Byte-compare the generated kinds file |
| Q3 | MaterialX: the module owns the CMake helper or takes `ORGMATERIALS_MATERIALX_LIBRARIES_DIR`; clear errors. Put it in item 3 | ~3 | build only | none | Configure with, without and with upstream MaterialX |
| Q4 | Rewrite damaged program files; one shared atomic-write helper with unique names (B6, B7) | ~5 | no | none | Corrupt a file in a test |
| Q5 | Two recipes in the module's docs: offline compile, and own G-buffer through the kernel. Say what the host must write | docs | no | none | Compile the snippets as tests |
| Q6 | Sort kinds by id in the identity and the generated text (B4) | ~2 | no | One cold rebuild only if BR's order is not already sorted; check first | Register in two orders, compare |
| Q7 | Reject a second `programDefines` in `SharedProgramCache`; bound the bin capacity (B5, B8) | ~3 | stricter | none | Unit tests |
| Q8 | `ORGMATERIALS_BUILD_SKYRIM` option; licences and notices | ~4 | build only | none | Configure both ways |
| Q9 | Hair: options for tests and sample, Alembic importer as an optional target, README fix | ~3 | build only | none | Configure without Alembic |

### Structural
| # | Change | Cost and risk | Verify |
|---|---|---|---|
| S1 | **Materials fallback hooks and a PlainOrgHost sample**, modelled on Hair's. It is the only real proof of item 3, and shows which host work is generic | Medium; additive | Golden image on WARP or hardware |
| S2 | Move the seven GPU tests and harness into the module | Low; mostly CMake | Same results from both builds |
| S3 | `MaterialsCompile` tool: `.mtlx` in, HLSL and a layout description out | Low; additive | Output equals the runtime's program |
| S4 | A helper that builds the seven passes, then move the generic parts of `BrMaterialPrograms` into the module (~10 files) | High: touches bind policy and frame work. Do it after S1 shows the seam | Existing gates, plus profiler timings |
| S5 | Generate the constants and flat structs of 3.1; make `ProgramVariantBits` opaque host bits | Medium. **Text**: one cold recompile, so batch it | Generated values equal today's; GPU tests |
| S6 | Shared bounded byte reader and writer in Core for four formats | Low; bytes must not change | Round trip against files written before |
| S7 | Hair (owner session): align names, split the public header into settings, stats and plan, split `HairRuntime.cpp` by subsystem, consumer docs into the module, capacity presets | Medium; the rename breaks its API | Sample golden image and hair gates |
| S8 | Replace plan ids in public comments with the reason itself | Low value alone. Do it with S5, since fingerprints hash source bytes | Text diff is comments only |

A CLod-to-Materials adapter (old R10) belongs with the CLod study.

### Looks bad, but leave it
- The groom format, and Hair's shared struct headers: already single-source.
- A schema generator for the graph and archive: see 3.2.
- The process-wide kind registry: kinds are compiled into shader text, so one set per process is honest.
- `MaterialCompiler.cpp` (3,034 lines) and the long derivative switches: large, but one subject each.
- The baked `.inc` tables (up to 1.08 MB): generated data that saves startup work.
- Example kinds in the reserved id table: documented, and changing ids invalidates caches.

## 6. Questions for the owner
1. Which licence for the ORG-* repositories, and will their submodule URLs be public https?
2. Should a drawing sample (S1) be item 3's acceptance test, before install and export?
3. Does the Materials module own how MaterialX is fetched, or does the consumer supply it?
4. Move the generic host logic (S4) now, or after the Community Shaders integration shows what it needs?
5. Rename the remaining `br.*` inputs and `BR_materials_*` extension names? Assets may already use the latter.
6. When can Hair's rename happen with the session that owns it?

## 7. Not checked
- Nothing was run: no bug reproduced, no standalone configure, no timings.
- Hair's shaders and solver correctness; how hot `HairRodCpu.h:1377` is.
- The Community Shaders fork (no local checkout).
- Which test switches gate profiles use, and the detail of W207's switches.
- Whether BR's registration order is already sorted by id (decides Q6's cost).
- Whether an ordinary `CompileMaterial` ever builds the reference tables in `%TEMP%`.
- Semantic (not name-based) HLSL duplication.
