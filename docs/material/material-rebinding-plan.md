# Material rebinding: plan

Written 2026-12-27, from the code at BR `55659e5d`. Nothing here is built. It answers the owner's decision on D26 and W310:
support a bind that changes anything, instead of warning about the ones that do not work.

Paths are relative to `BasicRenderer/BasicRenderer/src` unless they start with a module or `SARP`.

## 1. Goal

At run time:

1. An object's material (one mesh of it, or all) can be replaced by any other material.
2. A material's program can be replaced by any other program, for every user of the material.

"Any other" includes a change of blend mode, alpha test, sides, displacement, transmission, closure kind, emission, closure
count, storage tier, and what shadows and rays see. The picture goes from the complete old material to the complete new one
between two frames. If the new one cannot be made, the old one stays and the caller is told why.

Not in scope: turning a mesh into strand hair or the reverse (section 9), and changing geometry.

## 2. Summary of the design

- **Never change what a drawn material row means in a way that needs more than one table.** Prepare the new material in a new
  row that nothing draws, wait until everything it needs is built and published, then point the draws at it.
- **The switch is one change of the draw records and draw lists.** They already name the mesh template, the template names the
  material record, and the draw lists hold the phase. So phase, raster bucket, material and shadow behaviour change together.
- **A program change is a material change.** `material.program` makes a new material whose source is the program's graph, and
  moves the old material's users to it. There is then one path, and D26 disappears instead of being patched.
- **A diff picks the cheap path.** A change of values or textures keeps the row and is repacked in place, as today.

Much of this exists. `Scene::SetMeshInstanceMaterialOverride` (`Scene/Scene.cpp`) already replaces one mesh instance's material
with a new row, a new material record and newly counted draws, and SARP uses it. What it lacks is readiness, an atomic
draw replacement, static placements, palettes, and any report to the caller.

## 3. What is derived from a material today

"Fixed" means that nothing recomputes it when only a program is bound to the material.

| State | Derived by | Stored in | When it can change today |
|---|---|---|---|
| Technique: `alphaBlend`, `alphaTest`, render phases, raster flags | `PickTechnique` (description), `DeriveMaterialRowTraits` (graph sources) | `Material::m_technique` | Fixed at creation. Exception: `SetTerrainSetIndex` edits its raster flags |
| Draw workloads (phase, blend bits, CLod only, skinned caster) | `ForEachMeshDrawWorkload` | Scene draw counts, `ObjectManager`'s active draw sets, indirect workloads | Fixed when the object is added. An override re-adds the object |
| Material row (slot) | `MaterialManager::IncrementMaterialUsageCount` | `MaterialManager`, one per material in use | One per `Material`; reused after its last user retires |
| Host row (`PerMaterialCB`) | `CaptureMaterialData` | Materials fragment, base table | Any flush |
| Coverage row: alpha test, sides, cutoff, reads, micromap identity, ray translucency | `BuildCoverageRow` from the description or the bound program (`SetSlotCoverage`) | Materials fragment, coverage table | At a bind. "Blended" in it is always the technique's |
| Mesh material record: row and raster bucket | `Scene::AcquireMaterialUse`, `ComposeRuntimeRasterFlags` | Per-mesh buffer (Geometry fragment); an override has its own record | Fixed at registration, except by an override (W21) |
| Raster bucket | `AcquireRasterBucket(flags)` | Registry, published with the material state | Fixed in the record. The row record's `forwardBuckets` can redirect it: blended programs, programmable coverage, raster keys |
| Raster key (alpha test and sides only) | `UpdateRowRasterKeys` | Row record (Modules fragment) | At a bind. Not for a blended or displaced material |
| Program, instance, evaluation bin | `BrMaterialProgramTable::BindRow`, `Bind` | Binding words, row records, instance pool (Modules fragment) | Any bind; the old program stays until the new one is live |
| Closure count, record size, tier | The program's fit | Per-bin record words | With the program |
| Emission, closure kinds | The program | The program; a kind must be registered at start-up | With the program |
| Displacement | The program's displacement case, its bound, the Reyes fetch variant | Row record; the dispatch in every displacing pass | With the program, when the active dispatch has the case |
| Displaced raster trait | `MaterialRasterFlagsGeometricDisplacement` | The mesh record's bucket | Fixed. Reyes patches keep the mesh record's bucket (W21) |
| Object Reyes height | Description with an atlas UV set (`SupportsObjectReyesGeometricDisplacement`) | Host row, mesh UV sets | Needs the mesh's baked atlas |
| Voxel fetch variant | Rows seen with voxel geometry (`NoteVoxelMaterialRow`) | Program table | Added when seen, never removed |
| Mesh streams a program reads | `NoteMeshStreams`, `SetBrMaterialRowStreams` | Stream table | With the program; a stream the mesh lacks reads its default |
| Hierarchy palettes | `MeshManager::AcquireMaterialPaletteRows` | Immutable record ranges, shared by content, never freed | Fixed per template |
| Static mesh templates | `CreateStaticTemplates` | Template rows; placements share them | Fixed. Static placements have no override |
| Texture streaming registration, including "alpha tested" | `TrackMaterialTextureAssets` | `TextureStreamingManager` | When the asset list changes. Not when only the alpha test does |
| Ray tracing instance flags: opaque, cull | `rayTracingSceneBuild.hlsl`, from the coverage row | Rebuilt by the GPU | Follows the row. Geometry pages hold no opacity |
| Micromaps | Baked offline for one identity; checked per instance against the row's | CLAS micromap cache | Another identity simply gets none: correct, slower |
| Path tracer hit groups | One per program (`PathTracePrograms`) | State object and group table | Rebuilt as programs come; the proxy shades until then |
| Graph-wide switches: transparent CLod geometry present, translucent rows, transmitting programs, coverage dispatch, provider resources | Counters and ids checked in `RendererFrameUpdate.cpp` | The render graph | Each requests a new graph the first time |
| Cached shadow pages | `BrMaterialShapes` (program shapes), object re-adds | Virtual shadow maps | See section 7 |

### 3.1 What goes wrong today

1. **Phases (D26).** `ApplyMaterialProgramBind` compares the program's blending with the technique's, counts the rows and warns.
2. **Three places decide "blended".** The technique, the program's `alphaMode`, and `techniqueBlend` in the upload signature.
   A blended program on an opaque material therefore also stays opaque for rays unless it transmits.
3. **Binds are not atomic.** The coverage row and raster key follow the program from the bind, while the pixels keep the old
   program until the new one is live. They are also in different published fragments (Materials and Modules), and the published
   state lets each fragment advance alone. For some frames a surface can have the new holes and the old colour.
4. **A new row starts incomplete.** A row whose program is still building draws through the proxy program. A blended one draws
   nothing (`kForwardBucketHeld`). A streamed texture holds only its bootstrap mip until its first footprint arrives.
   `SetMeshInstanceMaterialOverride` switches at once, so SARP's live materials show all three.
5. **The object can be missing for a frame.** Replacing an object's meshes calls `RemoveObject`, which seals a cut of the object
   buffers, and later `AddObjectsBulk`, which seals another. The publishing worker may take a cut between the two. This follows
   from the code; I have not seen it in a run.
6. **Scripted binds go by name.** Every material in use with that name changes, and a material that starts being used later
   with that name does not.

### 3.2 What SARP's live materials can do

`SARP/src/RendererHost/Assets/MaterialBridge.h` builds a whole new `Material` for each distinct binding (key: textures and
shader values), on a worker, and keeps it five seconds after its last user. `DynamicSceneRuntime::UpdateMaterialBindings`
compares a hash of the object's bindings, asks for the new material, and leaves the old one drawn until it is delivered. A late
delivery for superseded bindings is dropped. So blend, alpha test and sides already change correctly, per object.

It cannot: wait for programs or texture mips, replace all parts of an object together, go back to the model's own material when a
part loses its binding, change static placements, or give an object displacement (no atlas for protocol materials).

## 4. The rebind path

### 4.1 One description, one derived state

Add `MaterialRenderState`, a small comparable struct made by one function from a material's source and its compiled program:

    route:     render phases, blended, alpha tested, two-sided, displaced, depth offset, coverage kind
    raster:    bucket flags per geometry key (unskinned, skinned)
    program:   hash, displacement case, coverage case, streams, resource sets, closure count, record words
    coverage:  the coverage row and its micromap identity
    rays:      translucent, transmits, constants for shadow rays
    values:    instance block and texture bindings

`PickTechnique`, the row traits and `ApplyMaterialProgramBind` each compute part of this today. They become one derivation, and
the blended bit comes from it alone. If the program cannot be compiled yet, the route still comes from the graph
(`DeriveMaterialRowTraits` needs no compile).

### 4.2 The diff

| Class | What differs | What happens |
|---|---|---|
| 0 | Nothing | The request completes at once |
| 1 | Values or textures, coverage row equal | Same row, instance repacked (`ReplaceInstance`). As today |
| 2 | Program, with route, raster, coverage and rays equal | Same row for a whole-material change. The old program stays until the new one is live. As today |
| 3 | Anything else | New row, then the draws are switched |

Classes 1 and 2 are safe in place because everything they change is in the Modules fragment, which is published as one. Class 3
is not limited to phase changes: a new alpha cutoff with a new colour also goes there, because the two are in different
fragments. A per-object rebind is always class 3, unless source and target are the same material.

One addition is needed in class 1: a texture replaced by one that is not resident must keep the old one bound until it is.

### 4.3 Steps of a class 3 rebind

1. **Request.** Any thread. Returns a handle. A newer request for the same target supersedes an older unfinished one.
2. **Build.** On a worker: graph, compile, derive the state, check the target meshes (section 8), diff.
3. **Reserve.** Take a use of the new material. This gives it a row, a coverage row, texture registrations and a program binding
   by the ordinary admission path. Nothing draws the row. Its raster buckets are acquired here too.
4. **Prepare.** Ask for every pipeline and variant the target's geometry can meet, and for the textures at the mips the old
   material uses now. New graph-wide switches (section 3, second to last row) are raised here, so that any new graph is attached
   before the switch.
5. **Ready.** All of section 4.4 holds.
6. **Switch.** Write new material records and template rows, then retarget the draws in one cut (section 4.5).
7. **Retire.** The old use goes to `SceneRetirementQueue`, which already waits until the published draw set no longer names it
   and the frames that read it have finished.

Cost is proportional to the draws that change. Nothing is scanned per frame: a request is checked when something it waits for
completes, or once per material commit while any request is open.

### 4.4 What "ready" means

- The row's own program is live: not the proxy. A family parent counts, since it draws the same material.
- For the geometry the target has: the raster pipelines of its bucket (view and shadow, hardware and software); the forward
  bucket if blended; the coverage bucket if programmable; the Reyes variant and an active dispatch with its case if displaced;
  the voxel variant if the hierarchy has voxels.
- With ray tracing on: the ray hit variant. With path tracing on: its closest hit in the state object in use.
- The attached graph has the passes and resources it needs.
- Every texture has its real image, at the mips asked for or the best its budget allows. A streaming row gets no footprint
  before it is drawn, so waiting for footprints would never end. Seed the request from the old row's last footprints, scaled by
  texture size, and use mip 0 for a height map, as `DisplacementTextures` does.
- The published renderer state contains the row, its row record and its bucket.

Add `BrMaterialProgramTable::RowReadiness(row, needs)`, which returns the missing items. The same text goes into the status, so
a stuck rebind says what it waits for. A test hook can hold each item.

### 4.5 The atomic switch

Add `ObjectManager::RetargetDraws(span<DrawRetarget>)`. Each entry names a draw record, its new mesh template index, and its old
and new workload keys. Under the one mutation lock it writes the records, bumps their generations, moves their draw list
entries, and seals once.

- Transform rows are untouched, so motion vectors stay right. Re-adding an object with instance transforms today sets the
  previous transform to the current one.
- The draw records already wait for the Geometry root that holds their templates (`RecordGeometryRequirementLocked`).
- The indirect state names an exact draw record root, so lists and records should arrive together. Stage 2 must prove this with
  a test, since a list that trails its records hides the object for a frame.
- A list for a workload that never existed needs its capacity and command buffer first. That belongs to step 4.
- One call can carry any number of objects, so a multi-part object, or every user of a material, switches in one frame.

The object path uses it when only materials changed. A real mesh change should also become one cut (a `ReplaceObjectsBulk`),
which removes the hole in 3.1 item 5.

### 4.6 Alternatives not taken

- **Register every draw in all phases and choose on the GPU.** Simple to switch, but every pass culls draws it never shows.
- **Change the row in place and publish Materials, Modules and DrawRecords together.** This ties three independently paced
  publications to each other for a rare event, and stalls texture streaming while they wait.
- **Remove the object and add it again.** This is today's path. It loses motion, can leave a hole, and does not scale to statics.

## 5. Shared materials and overrides

- **One user changes.** The object gets an override record. The mesh's own record and other users are not touched. This is what
  `AcquireMaterialUse` does now.
- **The material changes for all.** Every user of the old row moves to the new row in one retarget. This needs an index from
  material to users. `MeshMaterialUse` is created and dropped at exactly the right points to maintain one. Today
  `BrCLodInstanceChanges::FindShapedObjects` walks every drawn object to find a material's users, and could use the index too.
- **Identity.** A material the caller holds must survive a program change. Add `MaterialRef`: a stable handle whose current
  `Material` can be replaced. Objects that say "use this ref" follow it; objects with an override do not. Users that arrive
  while a rebind is open get the current version, and are included in the switch.
- **A mesh's own record.** It is shared by all instances without an override. It is rewritten only when no published draw names
  it; otherwise the users get a new record.
- **Palettes.** Rebinding one slot of a merged root makes a new palette range and a new template for the affected roots. Palette
  ranges are never freed today, so they need a use count first, or repeated rebinds leak records.
- **Static placements.** Templates are shared by many placements. Changing one placement gives it a template of its own and
  retargets its records. The same call works, because a static draw record also names only a template and a transform. The
  stored removal data of the group must be updated in the same step, or unloading the cell removes the wrong list entries.
  A streamed-out cell comes back from its recipe with the original material, so overrides are kept by placement id and applied
  while the cell is prepared.
- **Per-object values** (`SetInstanceMaterialValue`, overlays) stay with the object. Dynamic material values follow the ref: a
  slot the new program lacks is ignored, as today.

## 6. Compile policy

The rule stands: nothing compiles because a frame drew it. A rebind can still name a program nobody announced, so there are two
parts.

**Declaration.** A material ref, mesh or asset may declare its candidates: `DeclareMaterialCandidates(ref, sources)`. It means
"this may become any of these". Declared candidates:

- are compiled by the preprocess with all variants for the declared geometry (skinned, voxel, displaced), and their raster
  keys, forward and coverage buckets;
- are part of the first displacement and coverage dispatch, so binding one does not grow it (D30);
- set the graph-wide switches from the start: if any candidate is blended, translucent or transmitting, the graph has what it needs;
- optionally keep their pipelines and textures warm (`prefetch`), so the switch takes one or two frames.

A candidate may be a material source, a family ("any glTF material", through the family's maximal program), or a closed set
listed by the host, as `ProtocolMaterialProgramSet` does for SARP. That set is not compiled by default (`docs/preprocessing.md`),
and must be if live content returns.

**An undeclared target.** The old material stays drawn while the program compiles on workers, off the frame. The bind logs one
warning that names the missing declaration, counts it in the stats, and records known usage, so the next preprocess compiles it.
`ProgramRuntime::Register` already records usage when the bind has its graph. A strict mode refuses instead; tests use it.

This is not a first-use compile, because no frame waits and none shows a partial result. A dispatch that grows still recompiles
every displacing pass in the background, which can take long; the status says so.

**Limit found.** Program indices are never reused, and blended or programmable coverage programs need an index below 1023
(`kMaterialRasterMaxForwardProgramSlot`). A long session that keeps binding new programs runs out. The rebind must fail with
that reason, and reuse of retired raster slots is a small task in stage 4.

## 7. Cached shadows, history and ray tracing

**Shadow pages.** Compare the two states' silhouettes: coverage row, sides, displacement and its bound, transmission, and whether
it casts. If they are equal, invalidate nothing. Otherwise invalidate the object's pages under the larger of the two bounds,
from the first frame that binds the new draw set, then once more as settled. `BrCLodInstanceChanges` has this mechanism for moved
objects, keyed by a published write sequence. Add material switches to it, keyed by the draw set's sequence. It does not see
static placements; those use the invalidation path being added for static arrivals and departures (D281).

An object re-added today is reported as moved, so its shadow is already refreshed. `RetargetDraws` skips the re-add and must
therefore report by itself. This is the easiest thing to forget; it has its own test.

**Displacement and bounds.** Culling must use the new bound from the first frame that draws it. The bound is in the row record,
which is published before the switch. Any copy in a mesh template (D300's work) is written with the new template. The invalidation
uses the old bound as well.

**Temporal history.** Depth and motion do not change when only a material does, so the usual rejection tests can keep old
colour. I found no history test by material in the shaders I searched. Proposal: list the switched objects for one frame, so
that lighting history takes a short history length on their pixels, and the upscaler's reactive mask marks them. That mask has
one owner at a time (hair uses it) and DLSS Ray Reconstruction ignores it, so stage 5 must combine masks and test each upscaler.

**Path tracer.** Accumulation restarts by itself: its key includes the Materials and Modules fragments and the draw record
writes. This also means that preparing a row restarts it, before the switch. That costs samples and is not wrong.

**Acceleration structures.** Triangle opacity is an instance flag read from the row, and geometry pages do not depend on the
material, so no geometry rebuild is needed. The instances are correct once the draw record changes. Two effects remain. A new
alpha test has micromaps only if some were baked for that identity. And a displaced object leaves the ray traced scene to
raster, as displaced objects do now, so its reflections change.

## 8. Failure

| Cause | Result |
|---|---|
| Graph or program does not compile, or a shader variant fails | Failed, with the first diagnostic |
| Texture missing or unreadable | Failed. Option: accept the fallback texture |
| Mesh lacks what the material needs: Reyes atlas for a baked height, tangents, a UV set | Failed, naming it. A missing named stream reads its default and is only a warning, as today |
| Closure kind not registered | Failed: kinds register at start-up |
| No free program slot, or a table is full | Failed |
| Target object removed | Cancelled |
| Superseded by a newer request | Superseded |
| Waiting too long | Stays pending; logs once after a limit what is missing. Never switches early |

In every case the old material stays drawn, complete, and all reservations are released. With several targets in one request,
all switch or none do. A pipeline that fails after the switch (a new setting's variant) is the ordinary pipeline failure path.

## 9. Kinds: hair, eyes, terrain

- **Closure kinds.** Any kind registered through `RegisterClosureKind` on mesh geometry is an ordinary program change.
- **Hair.** Strand hair is drawn by the hair module from grooms and lights its own pixels (the header's domain bit). A strand
  material cannot go on a mesh. The request fails with that reason. Hair cards are meshes and are ordinary materials.
- **Eyes.** I found no separate eye kind in the materials module. An eye is a program, so it needs nothing special.
- **Terrain.** Terrain rows hold their terrain set in the row, and `SetTerrainSetIndex` edits the technique in place. Binding
  another program to terrain stays allowed in place; moving terrain material to an ordinary mesh fails. Replacing the in-place
  edit by the derivation of 4.1 is part of stage 1.

## 10. API

C++ (names to be settled in review):

```cpp
struct MaterialRebind {
    std::vector<MaterialTarget> targets;   // object id + mesh index (or all), static placement id, or a MaterialRef for all its users
    MaterialSource to;                     // a Material, a MaterialRef, or a graph source
    bool allowFallbackTextures = false;
    bool requireDeclared = false;          // refuse a target that was not declared
};
MaterialRebindHandle Renderer::RebindMaterial(MaterialRebind request, std::function<void(const MaterialRebindResult&)> done = {});
void Renderer::DeclareMaterialCandidates(MaterialTarget target, std::vector<MaterialSource> candidates, bool prefetch = false);
```

The handle gives a state (compiling, loading textures, waiting for pipelines, switching, done, failed, cancelled, superseded),
what is missing, and `Cancel()`. `done` runs once, after the first frame that draws the new material is submitted, or on failure.

`SetMeshInstanceMaterialOverride` stays for scenes that are not active and for first materials. On an active scene it becomes a
rebind with one target, so SARP gets readiness without a change to its protocol. Clearing an override is a rebind to the mesh's
own material; SARP should use that when a part loses its binding.

Commands and C# scripting:

- `material.rebind {object | id | material, mesh?, to: {material | file, name}, strict?}` returns a job id, for `RunJob` to await.
- `material.program` keeps its arguments and becomes a rebind of the named material's ref to a `Document` graph source. That
  source kind exists and derives phases from the graph. It must keep two scripted features: procedural textures, as a source
  option, and the baked mask of class 2 coverage.
- `material.unbind` becomes a rebind to the source the ref started with.
- `material.declare`, and `material.rebinds`, which lists open requests with what they wait for.
- C#: `entity.Material(mesh).Set(...)`, `await rebind.WhenDone()`.

## 11. Serialization (D258)

The rebind source and a serialized material should be the same thing: `MaterialSource`, a value with no GPU state. It holds the
graph (`SerializeMaterialGraph` exists and is versioned), or one of the library argument blocks; the compile options and tier by
name; each texture as an asset identity with colour space, sampler and channel use; the instance values; the mesh's
requirements (streams, UV sets, atlas); the family binding policy; the declared candidates; and its name and source identity.

A cached material would add a list of the shaders it needs: the program hash and variant bits, which are the program-set
archive's keys (`ProgramSetArchive.h`). It should not store derived state such as phases, coverage rows or slots. They are
cheap to derive, and storing them would create a second truth. Still to be planned there: the format for the glTF and Skyrim
argument blocks, versioning against library changes, one identity for equal materials, and how SARP's texture override rules
apply to a stored network.

For this plan the requirement is small: `MaterialSource` must be plain data, comparable and hashable, with textures by identity.

## 12. Tests

CPU (`tests/Regression`, and the module's own tests):

- Derivation: for each importer kind, the derived state equals today's technique and coverage. One table over opaque, masked,
  blended, two-sided, displaced and transmitting.
- Diff: each field changed alone gives the expected class. Equal states give class 0.
- `RetargetDraws`: after a retarget, exactly one sealed cut, records and lists agree, transform rows unchanged, and removing the
  object afterwards leaves every list empty. A control keeps the mesh and material the same.
- Sharing: rebinding one of two users leaves the other's record bytes unchanged. Rebinding the material moves both.
- Lifetime: the old row is not reused while a published draw set names it. A thousand rebinds return rows, records, palettes and
  buckets to their starting counts.
- Failure: each cause in section 8 leaves the bindings byte-equal. Supersede, cancel, and removal of the target in each state.
- Readiness: with each item held by the test hook, no switch happens. When released, one does.

GPU scenario (`Scripting/Scenarios/Materials/Rebind.cs`, under 60 seconds):

- A cycle through opaque, masked, blended, glass, displaced, two-sided and back, on a rigid, a skinned and a voxel-distance object,
  in raster and path tracing. After each switch the image must equal a scene created with that material.
- Capture every frame around a switch: each must match the old or the new image. No proxy frame, no hole, no mix.
- A shadow receiver under a caster that goes from opaque to a cutout and back, with the sun and a local light still.
- An undeclared program: the log has the warning, no frame has a missing pipeline, and the second launch compiles nothing.
- SARP: the protocol fixture alternates bindings of its objects.

## 13. Stages

Sizes are lines of code with tests, roughly. Each stage leaves the tree working and is useful alone.

| Stage | Content | Size | Risk |
|---|---|---|---|
| 1. One derivation | `MaterialRenderState`, the single blended bit, the diff, plain-data `MaterialSource`. No change in behaviour; compared with today's values on all test content | 700-1000 | Low to medium: many callers |
| 2. Atomic retarget | `RetargetDraws`, replace in one cut, shadow reports for retargeted objects. `SetMeshInstanceMaterialOverride` uses it | 600-900 | High: publication order and list generations. Start after the current `ObjectManager` work (D158) lands |
| 3. Readiness and handles | `RowReadiness`, texture seeding, the request state machine, failure reasons, `RebindMaterial` for objects, `material.rebind` | 900-1300 | Medium: a condition that never comes true shows as "nothing happens" |
| 4. Shared materials | Users index, `MaterialRef`, all-user switch, `material.program` and `unbind` on it, raster slot reuse. Closes D26, W310, and W21's record part | 700-1000 | Medium: several gate scenarios use `material.program` |
| 5. History | Switched-object list, lighting history, combined reactive mask | 300-500 | Medium: visual, needs each denoiser and upscaler |
| 6. Declarations | Candidates, preprocess, initial dispatch cases, strict mode, prefetch | 500-800 | Medium: preprocess time and program count |
| 7. Palettes and statics | Counted palette ranges, static retarget, overrides kept over streaming | 800-1200 | High: streaming code, and unit tests do not cover it. Needs D281 |

Order: 1, 2, 3, 4 give the owner's request for ordinary objects. Stage 6 can come before 5. Stage 7 should wait for a user of it.

Until stage 4, D26 and W310 stay open. No cached format changes before stage 6, which may add candidates to the program-set
archive and would then raise its version.

## 14. Owner's decisions

1. **An undeclared program: compile in the background with the old material drawn, or refuse?** Recommended: background, with a
   warning and recorded usage; strict mode for tests and shipping hosts that want it. Refusing makes scripting and editing
   awkward, and the background route never costs a frame its picture.
2. **How long may a switch wait for textures?** Recommended: until the mips the old material had, with no time limit, and a log
   line after 5 seconds. The alternative is a limit, after which it switches with coarser mips. That is quicker and visibly blurry.
3. **Does `material.program` keep changing every material with the name?** Recommended: yes, for the scenarios' sake, now
   including materials that arrive later, since it acts on the ref. `material.rebind` is for single objects.
4. **Should static placements be supported now?** Recommended: no. Design the retarget so that they can be, and do stage 7 when
   SARP or an editor needs it. It is the riskiest stage, and SARP renders only static content today, whose materials do not change.
5. **Cut or cross-fade?** Recommended: a clean cut. A fade needs both materials evaluated on the same pixels; a host that wants
   one can blend inside a program.
6. **Should a displaced material on a mesh without an atlas fail, or bind without displacement?** Recommended: fail by default,
   with an option to accept it flat, so that a missing bake is noticed.
