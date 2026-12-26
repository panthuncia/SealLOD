# CLod appearance: stage 6

> **Rebuilt 2026-12-08.** The original of this document was never committed and is lost. This version was rebuilt on
> 2026-12-08 from the code and from the documents that link to it ([clod-simplification-validation.md](clod-simplification-validation.md),
> [clod-evaluation.md](clod-evaluation.md), [clod-cache-tool.md](clod-cache-tool.md)). It states what the code does and what those
> documents and the code's comments record. Measurements that only the original held are not reproduced. Where a section says
> "measured on Bistro" without numbers, the code records the finding but not the figures.

Stage 6 of the appearance-preserving simplification plan
([../../docs/clod_appearance_simplification_plan.md](../../docs/clod_appearance_simplification_plan.md)) follows stages 1-5
([clod-simplification-validation.md](clod-simplification-validation.md)). Stages 1-5 keep the source parameterization: a coarse
triangle draws the source material through its corners' UVs and normals. Stage 6 is about appearance that does not depend on
that: texture damage measured as colour, UV remaps that read the source texture where the source surface had it, and filtered
normals.

What exists, in the order it was built:

| Increment | What it does | Default |
|---|---|---|
| Texture term | The appearance channel also counts texture displaced against the original | On |
| `quality.texture` | CLodEval measures sampled base colour at runtime cuts against the leaves' texture | (analysis) |
| Step 1: colour weighting | Each displaced sample of the texture term counts by the colour difference it draws | Off |
| Step 2: UV remap blocks | Coarse triangles that cross UV charts carry source UVs in their page; material evaluation reads them | Off |
| Step 3: normal spread | Coarse clusters carry the spread of source normals they hide; material evaluation widens roughness by it | Off |
| Step 4: texture-aware validation | Stage 5's chart test weighs displaced samples by colour | On |

## Design: independent appearance

### Why

Stage 5's measurements set the floor. Below about 400k drawn triangles on Bistro, every further reduction found there crosses UV
charts (topology + UV, optimal + loose: 251k, 151k). A triangle simplification that keeps the texture mapping stops at the chart
network. There is also an interior UV floor at every level, a tenth of a UV unit mean even when nothing moves: coarse triangles
interpolate UVs linearly over detail whose UVs are not linear
([clod-simplification-validation.md](clod-simplification-validation.md), end of "Results on Bistro" under the follow-ups).

Going lower needs appearance that does not depend on the source parameterization. The stage 5 notes name the options: per-patch
baked or re-parameterized textures, filtered normals and filtered albedo. They also set two requirements:

- Stage 6 measurements compare against the leaves' **texture**, not their UVs. UV drift cannot tell a slide across a uniform wall
  from one that drags a door's paint over its frame.
- The builder needs texture data it did not get before: importers passed no material, and the CLod cache key had none.

### Remap and baked atlases

Two ways to give a coarse surface the source's texture:

- **Remap.** Store, per coarse triangle, where on the source texture each point of it should read. The material is then sampled
  through the stored UVs. No texels are duplicated. Mip filtering still works from the source texture.
- **Baked atlas.** Resample the source appearance into a new texture tile per coarse triangle. This frees the coarse surface from
  the source charts entirely, but costs texel memory for every baked level.

CLodEval's `texture_bakes` simulate both offline (see [quality.texture](#qualitytexture)): a colour bake (BC7, one byte per texel
plus a third for mips) and a remap bake (two 16-bit UNORM per texel, no mips). They report recovered colour and bytes; they are not
a runtime path.

The runtime path built is the remap, as blocks in the cluster's own triangle page
([Step 2](#step-2-uv-remap-blocks-for-chart-crossing-groups-implemented)). No baked atlas is built.

### Filtered normals

A coarse surface that stands for a bumpy, curved or folded one draws a single sharp highlight where its leaves, seen through a
pixel, draw a spread of them. Stage 3's appearance channel measures the normal residual, which says how wrong a Lambertian term is,
but the drawn surface keeps the material's own roughness. The filtered-normal path stores the second moment of the source normals
about the coarse normal and widens the material's roughness by it (Toksvig / LEAN-style). See
[Step 3](#step-3-roughness-from-the-normal-spread-a-coarse-surface-hides-implemented).

### Material appearance for the builder

The builder never decodes images and does not know the importer. An importer that can describe its materials passes, per
primitive, a `ClusterLODMaterialAppearance`
([ClusterLODBuildTypes.h](../Plugins/ClusterLOD/include/CLod/ClusterLODBuildTypes.h)) through
`clod::MeshIngest::SetMaterialAppearance`:

- the base colour factor (linear RGBA), whether there is a base colour texture, and the UV set it reads;
- the texture's `KHR_texture_transform` as a 2x3 affine matrix;
- whether vertex colours multiply the base colour, the alpha mode (masked or not) and the cutoff;
- `contentHash`, a hash of all of the above and of the image's content;
- `decodeBaseColor`, which decodes the image as RGBA8 sRGB with its mip chain. The builder calls it at most once per build.

Only the glTF importer fills it today (`DescribePrimitiveAppearance` in
[GlTFGeometryExtractor.cpp](../BasicRenderer/src/Assets/Import/GlTF/GlTFGeometryExtractor.cpp)). It reads `KHR_texture_basisu`'s
KTX2 image when the texture has one, as the loader draws it, else the plain image. Images are read as encoded, hashed by content
once per process, and decoded on demand. A decoded image is shared by the builds holding it and freed after them.

The importer describes materials only when the effective settings need them (`ClusterLODMaterialAppearanceWanted`: the colour
weight, the remap, or the colour-weighted chart test). Since the colour-weighted chart test is a default, the glTF importer
describes materials for the default build.

A mesh keeps the binary texture test, and the build log says why, when the importer gave no material, the base colour reads a UV
set other than 0, the primitive has vertex colours, or the image does not decode.

**Cache identity.** `MeshCacheIdentity::appearanceHash`
([CLodCacheIdentity.h](../Plugins/ClusterLOD/include/CLod/CLodCacheIdentity.h)) carries `contentHash`. When it is non-zero the
cache key's subset gets a suffix `|appearance=<hash>` (`AppearanceSuffix` in
[CLodCacheLoader.cpp](../Plugins/ClusterLOD/src/Cache/CLodCacheLoader.cpp)), so a changed texture rebuilds what was weighted by it.
With 0 the key is as it always was. CLodEval's `CachedMesh::Name` drops the suffix, so builds with and without it compare mesh by
mesh.

## Where it lives

| Piece | File |
|---|---|
| Settings, material appearance, activity predicates | [ClusterLODBuildTypes.h](../Plugins/ClusterLOD/include/CLod/ClusterLODBuildTypes.h) (`ClusterLODBuilderSettings`, `ClusterLODMaterialAppearance`, `ClusterLODTextureColorActive`, `ClusterLODUvRemapActive`, `ClusterLODNormalSpreadActive`, `ClusterLODTopologyTextureColorActive`, `ClusterLODMaterialAppearanceWanted`) |
| Asset settings document keys | [DefaultCLodSettings.cpp](../Plugins/ClusterLOD/src/Build/DefaultCLodSettings.cpp) |
| Texture term, colour weighting, remap and spread measurement | [ClusterLODErrorChannels.h](../Plugins/ClusterLOD/src/Build/ClusterLODErrorChannels.h) / [.cpp](../Plugins/ClusterLOD/src/Build/ClusterLODErrorChannels.cpp) (`MeasureClusterLODErrorChannels`, `ColorSampleWeight`) |
| Wiring, material gates, logging | `BuildClusterLODArtifactsFromGeometry` in [ClusterLODClustering.cpp](../Plugins/ClusterLOD/src/Build/ClusterLODClustering.cpp) |
| CPU texture sampling and CIE76 | [ClusterLODTextureColor.h](../Plugins/ClusterLOD/include/CLod/ClusterLODTextureColor.h) |
| KTX2 decoding | [ClusterLODTextureDecode.h](../Plugins/ClusterLOD/include/CLod/ClusterLODTextureDecode.h) |
| UV remap block layout and reference evaluation | [ClusterLODUvRemap.h](../Plugins/ClusterLOD/include/CLod/ClusterLODUvRemap.h) |
| UV remap construction | [ClusterLODUvRemapBuilder.h](../Plugins/ClusterLOD/src/Build/ClusterLODUvRemapBuilder.h) / [.cpp](../Plugins/ClusterLOD/src/Build/ClusterLODUvRemapBuilder.cpp) |
| UV remap in shaders | [clodUvRemap.hlsli](../Plugins/ClusterLOD/shaders/include/clodUvRemap.hlsli); read in [clodFetch.hlsli](../Plugins/ClusterLOD/shaders/include/clodFetch.hlsli) |
| Normal spread block layout and widening | [ClusterLODNormalSpread.h](../Plugins/ClusterLOD/include/CLod/ClusterLODNormalSpread.h) |
| Normal spread in shaders | [clodNormalSpread.hlsli](../Plugins/ClusterLOD/shaders/include/clodNormalSpread.hlsli); BasicRenderer's application in [clodNormalSpreadApply.hlsli](../BasicRenderer/shaders/Include/materials/clodNormalSpreadApply.hlsli) |
| Page attribute bits | `CLOD_PAGE_ATTRIBUTE_UV_REMAP`, `CLOD_PAGE_ATTRIBUTE_NORMAL_SPREAD` in [ClusterLODShaderTypes.h](../Plugins/ClusterLOD/include/CLod/ClusterLODShaderTypes.h) |
| Runtime settings | `clodNormalSpreadRoughnessScale`, `clodNormalSpreadRoughnessCap` in [CLodCommon.h](../Plugins/ClusterLOD/include/CLod/Runtime/CLodCommon.h) |
| Cache schema, metadata, key | [CLodCache.h](../Plugins/ClusterLOD/include/CLod/CLodCache.h), [CLodCache.cpp](../Plugins/ClusterLOD/src/Cache/CLodCache.cpp), [CLodCacheIdentity.h](../Plugins/ClusterLOD/include/CLod/CLodCacheIdentity.h) |
| glTF material appearance | [GlTFGeometryExtractor.cpp](../BasicRenderer/src/Assets/Import/GlTF/GlTFGeometryExtractor.cpp) |
| Evaluation | [TextureAnalyzers.cpp](../Plugins/ClusterLOD/tools/CLodEval/src/Analyzers/TextureAnalyzers.cpp), [SpecularAnalyzers.cpp](../Plugins/ClusterLOD/tools/CLodEval/src/Analyzers/SpecularAnalyzers.cpp), [SourceTextures.h](../Plugins/ClusterLOD/tools/CLodEval/src/Core/SourceTextures.h), [Suite.h](../Plugins/ClusterLOD/tools/CLodEval/src/Suite.h) |
| Tests | [CLodEvalTests.cpp](../CLodCore/tests/CLodEvalTests.cpp), [CLodCacheFormatTests.cpp](../BasicRenderer/tests/CLodCacheFormatTests.cpp) |

## The texture term of the appearance channel

Stage 3's appearance channel is `sqrt(Q_N)`, `Q_N` the area-integrated squared shading-normal chord of S(g), the representation
that replaces group g's clusters at a cut ([clod-simplification-validation.md](clod-simplification-validation.md), "Stage 3"). With
`lodErrorChannelsTexture > 0` the channel becomes

```
sqrt(Q_N + w * Q_T)
```

`w` is `lodErrorChannelsTexture` (default 1). `Q_T` is the area of S(g) whose UV set 0 texture is **displaced** against the
original, measured at the side-aware match (`MeasureTextureDisplacement` with the chart test). A sample is displaced when:

- its triangle interpolates UVs across UV charts (its corners lie in different charts);
- its chart is not the matched original's (charts are the source's UV-connected components); or
- its texcoord slides farther than `lodErrorChannelsTextureSlide` (default 8) times g's error from the original's texcoord.

Like `Q_N`, `Q_T` is an integrated squared intensity error (a displaced point counts as error 1), so it projects like a distance
and the runtime selects with it through `clodLodAppearanceWeight`, as with stage 3. Nothing else changes: the monotone envelope,
the storage in the traversal nodes and the selection rule are stage 3's. The runtime weight defaults to 0, so a default renderer
does not select by the channel at all.

UV set 0 is the set glTF pages store and materials sample. A mesh without UV sets uses the record texcoord. A mesh without
texcoords measures nothing. `lodErrorChannelsTexture = 0` measures nothing and stores exactly what `lodErrorChannels` alone does.
The term needs every build vertex's chart, grown by replacement commits as the chart test's are, and each group vertex's build
vertex id. Neither changes what is built: charts only label vertices, and the ids are kept beside the group streams.

`lodErrorChannelsSamples` (default 1) sets the area samples per triangle of the channel measurement and its texture term. See
[Build cost](#build-cost).

Each build logs `ClusterLOD texture channel: ...` with the measured and displaced areas, and `ClusterLOD texture colour: ...` when
the colour weight is on.

### Colour weighting (step 1)

The binary term charges a crossing between two charts of the same uniform or tiled texture as much as one that puts the wrong
paint on a door. With `lodErrorChannelsTextureColor > 0`, each displaced sample counts

```
min(1, dE / lodErrorChannelsTextureColor)
```

instead of 1. `dE` is the CIE76 difference between the material's base colour (factor times texture, linear light, through the
texture transform) at the simplified UV and at the original's UV. Both are filtered at the mip where the group's error is one
texel of their own triangle's texcoord scale, times `lodErrorChannelsTextureColorFootprint` (default 1: a pixel of a one-pixel
LOD threshold; a runtime threshold of t pixels matches a footprint of 1/t). `Q_T` is then the colour-weighted area.

- Masked materials: a sample whose alpha falls on the other side of the cutoff counts 1, and one invisible in both counts 0.
- Unmatched samples of triangles that mix charts count 1.
- A material with no texture weighs by its factor alone: a uniform colour, so crossings cost nothing.
- `lodErrorChannelsTextureColorAll` weighs every matched sample by its colour difference, not only displaced ones (texture that
  slides less than the tolerance, or is interpolated non-linearly, also draws the wrong colour). Off by default.

The colour weight is off by default (`lodErrorChannelsTextureColor = 0`): the default texture term is binary, and nothing is read
or hashed for it. The colour-weighted chart test (step 4) is the default use of the same machinery.

The log line counts weighed samples by `dE` band: under 1, under 3, under the reference, at or over it, and unmatched.

### KTX2 base colour

The builder's colour tests and CLodEval's `quality.texture` decode KTX2 base colour images through one path,
`clod_texture::DecodeKtx2` ([ClusterLODTextureDecode.h](../Plugins/ClusterLOD/include/CLod/ClusterLODTextureDecode.h)), so both see
the same pixels. PNG and JPEG are decoded by the callers with stb_image, and their mip chains are box-filtered in linear light
(`clod_texture::BuildMips`).

The decoded result holds what the renderer samples from a base colour texture:

- the bytes as stored, read as sRGB colour and linear alpha (the renderer views 8-bit base colour formats through their sRGB twin,
  whatever the file's transfer function says);
- the file's own mip levels, which the GPU filters between, extended to 1x1 with `BuildMips` when the chain stops short.

Supported: BC1, BC2, BC3 and BC7 (UNORM or sRGB), R8G8B8A8 and B8G8R8A8 (UNORM or sRGB), and Basis Universal (ETC1S or UASTC,
transcoded to RGBA8), with Zstandard or zlib supercompression. BC4/5/6H, one- and two-channel formats, 16-bit and float formats,
arrays, cubes and volumes do not decode, and their meshes keep the binary term.

`kKtx2DecoderRevision` (currently 1) is the decoder's revision. For a KTX2 the decoder reads (`Ktx2DecoderIdentity` checks only the
header), the importer mixes the revision into the image hash, so caches built before the decoder read that file (when it fell
back to binary) are not reused. Other images keep their hash as it was. Bump the revision when the decoded pixels of some KTX2
change.

Out of memory is not treated as undecodable. An image that cannot be read for lack of memory fails its primitive, which is retried,
instead of hashing as unreadable and keying the primitive differently from a run that read it
([clod-cache-tool.md](clod-cache-tool.md)).

## quality.texture

CLodEval's `quality.texture` ([TextureAnalyzers.cpp](../Plugins/ClusterLOD/tools/CLodEval/src/Analyzers/TextureAnalyzers.cpp))
measures sampled base colour, not UVs. It reads the source asset's materials (`Core/SourceTextures.h`: glTF, .glb or .gltf,
images embedded, in buffers or beside the file; base colour factor, texture, `KHR_texture_transform` and alpha mode). The decoded
mip chains, sampling and CIE76 are the generator's own (`ClusterLODTextureColor.h`), so the builder's colour-weighted term and
this analyzer measure colour identically. Running and naming rules (the suite asset's `name` must be the source file's stem) are in
[clod-evaluation.md](clod-evaluation.md#texture-appearance).

**Sampling.** Each simplified triangle is sampled at four points (the centroid and the three points at weights (2/3, 1/6, 1/6)),
up to 150,000 simplified triangles per mesh, and at an even stride past that. Each sample is matched to the nearest same-facing
leaf.

**Filtering follows the cut.** At cut T (mesh units) a one-pixel threshold draws a segment when a pixel is about T wide, so both
colours are read at the mip level where T is one texel: the coarse triangle's own UV scale for its colour (what the GPU's
derivatives would pick), and the matched leaf's for the reference. Leaves drawn as themselves count as exact. Cuts run over powers
of two from 2^-14 to 2^8, under the stored errors and under every suite `cut_rule`.

**Metrics** (CIE76 thresholds 3 and 10; about 2.3 is just noticeable side by side):

| Metric | Means |
|---|---|
| `texture.cut.triangles` | Triangles drawn at the cut, textured meshes only |
| `texture.cut.delta_e_mean` | Area-weighted dE over everything drawn |
| `texture.cut.simplified_delta_e_mean` | The same over drawn simplified area only |
| `texture.cut.delta_e_over_area_fraction` (`over=3,10`) | Drawn area beyond that dE |
| `texture.cut.alpha_mismatch_area_fraction` | Masked materials: drawn area whose alpha is on the other side of the cutoff from the reference |
| `texture.cut.normal.delta_e_mean`, `texture.cut.normal.delta_e_over_area_fraction` | The same against the along-normal reference (below), unbaked cuts only |
| `texture.cut.mesh_delta_e_mean` | Per mesh, unbaked, under the stored errors, where it draws simplified triangles |
| `texture.cut.bake_bytes` | With a bake: its bytes at the cut |
| `texture.unmatched_samples`, `texture.normal_crossed_samples` | Samples without a leaf facing their way; samples whose along-normal reference found a crossing |
| `texture.textured_meshes`, `texture.untextured_meshes`, `texture.meshes_without_uvs`, `texture.cut_excluded_meshes` | Counts |

To compare builds at equal cost, interpolate against `appearance.cut.triangles` at the same rule and cut.

**Along-normal reference** (step 2 refinement). On layered geometry (a door frame in front of a recessed panel) the nearest
same-facing leaf point can be a surface a viewer does not see from the coarse surface. Each sample therefore also takes the
frontmost leaf crossed by the line along the coarse face normal, within the larger of the segment's error and three times the
nearest distance either way, facing the same way within 60 degrees. It is the rule remap layout 2 builds with, implemented
independently over the leaves. The two references disagree most where remaps apply; neither is a rendered image.

**Remap blocks** in the pages are read as material evaluation reads them (`clod_uv_remap::Evaluate`, filtered with the remap's
own UV scale). A mesh with blocks emits `texture.remap.meshes`, `texture.remap.area_fraction`,
`texture.remap.nearest_area_fraction`, and the remapped samples' dE at their segment's finest cut with and without the block
(`texture.remap.delta_e_mean` against `texture.remap.plain_delta_e_mean`, the beyond-dE-3 fractions, and the `texture.remap.normal.*`
forms). See [clod-evaluation.md](clod-evaluation.md#texture-appearance).

**Simulated bakes.** A suite's `texture_bakes` entries (`TextureBake` in `Core/SourceTextures.h`) are an offline prototype of
baked per-group appearance:

| Key | Default | Meaning |
|---|---|---|
| `name` | (required) | Tag value `bake=<name>` |
| `texel_scale` | 1 | Texel size in segment enter errors (never finer than the matched source texel) |
| `min_depth` | 1 | Bake only simplified segments at least this deep |
| `min_delta_e` | 0 | Bake only segments whose unbaked dE is at least this (0: all) |
| `mode` | `color` | `color`: texels hold colour (a baked atlas, BC7 with mips). `remap`: texels hold the matched leaf's UV (two 16-bit UNORM, no mips), and the material is sampled through them |

Each baked triangle gets a square tile of `ceil(longest edge / texel)` texels, at most 1024. Each texel is resampled from the
leaves at its own matched point and footprint, read nearest at the mip level the cut selects. Bakes do not change selection, so
they are swept under the stored errors only. They emit `texture.bake.bytes`, `texture.bake.ideal_bytes` (area over texel area,
without tile rounding) and `texture.bake.triangles`.

## Step 2: UV remap blocks for chart-crossing groups (implemented)

With `lodErrorChannelsTexture > 0` and `lodErrorChannelsTextureRemap > 0`, a group whose simplified output has at least that share
of its measured area displaced gets UV remap blocks for its damaged triangles. Material evaluation samples UV set 0 through the
block instead of interpolating the coarse corners' UVs, so the material's own textures are read where the original surface had
them. The group's `Q_T` is then measured again through the remap: what the remap cannot resolve (sub-triangles straddling a chart
boundary, and correspondence the matching gets wrong) is the damage left for selection.

Material gate: the importer's material is needed. It must not be alpha-masked, because raster, shadow and ray alpha tests read the
corners' UVs, and it must have a base colour texture (otherwise nothing is drawn wrong). Remaps are dropped with the error channels
on meshes with voxel groups or a forked DAG, since they were judged by the channels' texture term.

### Grid triangles (layout 1)

Each damaged triangle gets source UVs on a regular barycentric grid of n nodes per edge. Node (i, j), i + j < n, sits at
barycentrics (i, j) / (n - 1) of the stored corners. Each node is matched to the original along the triangle's normal
(`MatchUvRemapPoint`): the nearest original triangle crossed by the line through the point, among those facing the same way within
60 degrees and within reach, as cage-ray texture bakers do. Without a crossing, the nearest same-facing point within twice the
reach. The grid spacing is `lodErrorChannelsTextureRemapTexel` (default 4) group errors, never finer than a source texel, with at
most `lodErrorChannelsTextureRemapMaxNodes` (default 17, range 2-64) nodes per edge.

Per grid triangle the block stores the node UVs (16-bit UNORM pairs over the block's UV range), one bit per sub-triangle (1:
interpolate its three nodes; 0: they straddle a chart boundary), and a 4-bit step code per node naming the grid neighbour in its
own chart that gives the node's local UV gradient. A straddling sub-triangle extrapolates from its node of largest weight along
those gradients, so the texture continues up to where the nearest node changes instead of freezing at one texel.

### Region triangles (layout 2)

`lodErrorChannelsTextureRemapLayout = 2` adds region triangles. Each region is the part of the triangle that a run of source
triangles of one chart and one affine mapping covers, seen along the coarse normal, with an exact affine map from the stored
corners' barycentrics to source UV. Correspondence is the frontmost crossing along the normal within reach either way
(`MatchUvRemapFrontmost`): what a viewer looking at the coarse surface sees, so where a frame and a recessed panel both lie within
reach, the frame wins wherever it covers. With more than one region, each cell of an n grid holds a line between two regions, so a
chart boundary is a straight line inside each cell and each side uses the source's own mapping, with no straddling sub-triangles.
Cells are packed as half words when every cell fits (at most 16 regions).

The coarsest cell grid whose lines give the wrong region over at most `lodErrorChannelsTextureRemapCellMiss` (default 0.01) of
the triangle is taken. When none does, the grid missing least is taken, however much it misses: a line per cell between the two
largest regions gets only the cells' third regions wrong, where the node grid (at the group's spacing, often 4 nodes per edge on
the large triangles that see most charts) straddles charts in every sub-triangle and smears its extrapolation over the whole
triangle. The code records this against the Bistro door wedges. The grid stays where regions do not fit.

### Storage

A block lives in its cluster's own triangle page, after the triangle stream, so it streams and stays resident with the cluster. The
page's `CLOD_PAGE_ATTRIBUTE_UV_REMAP` bit says some cluster of it has one, and the cluster's UV set 0 descriptor holds the block's
page-relative byte offset in `reserved0` (0: none). There is one block layout, `clod_uv_remap::kVersion = 3`, for grid and region
triangles alike; the kind is a bit per triangle entry. Versions 1 and 2 (the grid-only and the first refinement layouts) were
retired with cache schema 84, and `ValidateBlock` rejects them. The full layout is in the header comment of
[ClusterLODUvRemap.h](../Plugins/ClusterLOD/include/CLod/ClusterLODUvRemap.h).

Page binning does not leave room for blocks unless asked: `lodErrorChannelsTextureRemapReserve` (bytes per simplified triangle,
default 0) keeps that much free in pages of meshes that can take blocks. A triangle that needs a remap but does not fit its page
is counted (`remapTrianglesOverBudget`) and left unremapped.

`ClusterLODPrebuiltData::uvRemapClusters` and `uvRemapBytes` count the blocks. CLodEval's `memory.pages` reports them as stream
`uv_remap`.

### Evaluation in shaders

`clod_uv_remap::Evaluate` is the reference; [clodUvRemap.hlsli](../Plugins/ClusterLOD/shaders/include/clodUvRemap.hlsli) follows
it. The resolve sets `g_clodUvRemapTriangle` to the meshlet-local triangle it shades, with a flag when it swapped corners 1 and 2
for a back face. `clodFetch.hlsli` then reads UV set 0 of a cluster whose descriptor has a block through the remap, with
derivatives through the remap. Path-traced hits do the same with ray-cone derivatives
([../../docs/path_tracing.md](../../docs/path_tracing.md)). Shadow and any-hit alpha tests do not read remaps, which is why masked
materials get none.

Each build with remaps logs `ClusterLOD texture remap: ...` (groups, clusters, triangles, nodes, bytes, `Q_T` and displaced area
before and after) and, with layout 2, `ClusterLOD texture remap regions: ...`.

## Step 3: roughness from the normal spread a coarse surface hides (implemented)

With `lodNormalSpread`, every simplified cluster gets a normal spread block
([ClusterLODNormalSpread.h](../Plugins/ClusterLOD/include/CLod/ClusterLODNormalSpread.h)): one byte per vertex saying how far the
original surface's shading normals spread around the cluster's own interpolated normal there.

**What is measured.** At area samples of every triangle of a simplified cluster, the squared chord between the stored (decoded)
coarse normal and the original's normal at the side-aware match, `|n_c - n_s|^2 = 2 (1 - cos theta)`, about `theta^2` for small
angles. This is the error channels' measurement, which runs for the spread even without `lodErrorChannels`. Each sample is averaged
over the source a pixel covers where the cluster starts to draw: a disc of radius `lodNormalSpreadFootprint / 2` (default 1)
times the group's error, in the triangle's plane, by the 7-point disc rule (0: the point alone). Each footprint point is first
capped at `lodNormalSpreadSampleCap` (default 0.1; 0: no cap). Each vertex takes the hat-weighted area mean over its triangles:
`v`, the second moment of the source normals about the drawn normal (their spread plus any bias).

**Why it widens roughness.** For a distribution of normals, `v` is the mean squared slope, which is what a Beckmann or GGX
`alpha^2` of an equivalent microfacet lobe holds. Convolving the material's lobe with it adds: `alpha'^2 = alpha^2 + v`.

**Storage.** The byte is `sqrt(min(v, 1))` as UNORM8, which keeps resolution where `v` is small. The block follows the triangle
stream and any UV remap block in the cluster's page; `CLOD_PAGE_ATTRIBUTE_NORMAL_SPREAD` marks the page and the cluster's UV set 0
descriptor holds the offset in `reserved1`, so pages without UV sets carry none. Layout: one word (`kBlockMagic` "NS", vertex
count, `kVersion = 1`), then the bytes padded to a word. Clusters whose every byte is 0 (leaves, flat or exactly represented
surface) store no block. Meshes with voxel groups or a forked DAG drop their spread, as they drop the channels.
`ClusterLODPrebuiltData::normalSpreadClusters` and `normalSpreadBytes` count the blocks; `memory.pages` reports stream
`normal_spread`.

**Shading.** The shader decodes the three corners, interpolates `v` with the barycentrics (variances add linearly), and widens:

```
alpha'^2 = alpha^2 + min(scale * v, cap * alpha^2)
```

`scale` is `clodNormalSpreadRoughnessScale` (default 1, `ORGCLOD_NORMAL_SPREAD_ROUGHNESS` headless; 0 shades with the material's
roughness alone). `cap` is `clodNormalSpreadRoughnessCap` (default 1, at most doubling `alpha^2`;
`ORGCLOD_NORMAL_SPREAD_ROUGHNESS_CAP`). `WidenPerceptualRoughness` is the C++ reference. BasicRenderer applies it to the specular
and coat roughness in raster material evaluation and path-traced hit shading
([clodNormalSpreadApply.hlsli](../BasicRenderer/shaders/Include/materials/clodNormalSpreadApply.hlsli)). Shadow rays and alpha
tests are unaffected. Caches without blocks are unaffected at any setting.

**The two caps,** both from Bistro, as the code records them:

- Per sample (`lodNormalSpreadSampleCap`): "uncapped, the few points that land on another sheet or a crease's far face make the
  stored spread several times what a single widened lobe can stand for."
- At shading (`clodNormalSpreadRoughnessCap`): "One lobe can stand for spread about as wide as itself; past that the source's
  normals are several separate highlights, and widening further only dims the drawn one."

The figures behind these findings are not recorded outside the original document.

**Diagnostics.** `clodDebugMaterialRoughness` and `clodDebugMaterialMetallic` (default -1, off;
`ORGCLOD_DEBUG_MATERIAL_ROUGHNESS` / `_METALLIC`) replace every surface's perceptual roughness or metalness before the widening,
for judging specular appearance on scenes without glossy materials.

**Measurement.** CLodEval's `quality.specular`
([SpecularAnalyzers.cpp](../Plugins/ClusterLOD/tools/CLodEval/src/Analyzers/SpecularAnalyzers.cpp)) compares the coarse lobe,
plain, widened by the stored spread, and widened by an oracle spread measured at the point, against the mixture of the leaves'
lobes inside a pixel-sized footprint. Widening never changes selection, so the three compare at exactly the same triangles. Its
metrics are listed in [clod-evaluation.md](clod-evaluation.md#specular-appearance).

The build logs `ClusterLOD normal spread: ...` with clusters, vertices, bytes, sampled area, mean `v` and vertices by byte band
(0, 1-15, 16-63, 64-255).

## Step 4: texture-aware validation (implemented)

Stage 5's topology candidates pass a texture check before they are accepted
([clod-simplification-validation.md](clod-simplification-validation.md), "Stage 5" and "3. Texel and chart tests for the texture
check"). With the chart test, a sample counts as displaced when its triangle mixes UV charts or its chart is not the matched
original's, and a candidate is rejected when the displaced area exceeds `simplifyTopologyTextureArea` (default 0.02).

With `simplifyTopologyTextureColor > 0` (default 10), each displaced sample counts `min(1, dE / simplifyTopologyTextureColor)` of
its area instead of all of it. `dE` is the CIE76 difference of the importer's base colour (factor times texture, filtered at the
candidate's error, footprint 1) drawn at the candidate's texcoord and at the original's. For masked materials a cutout flip
counts 1. A crossing between charts that look alike therefore passes, and one that moves visibly different texture still fails.

It is active when topology, the chart test and the texture check are all on and the colour threshold is above 0
(`ClusterLODTopologyTextureColorActive`). It needs the importer's material, with the same gates as step 1 (UV set 0, no vertex
colours, a decodable image); without it the test stays binary for that mesh. The build logs
`ClusterLOD topology texture colour: source=... reference_delta_e=... accepted_by_colour=...`, where `source` is `texture`,
`factor`, or `binary (...)` with the reason.

## Defaults and the single cache format

### The recommended build

The builder defaults are the recommended build (`ClusterLODBuilderSettings` in
[ClusterLODBuildTypes.h](../Plugins/ClusterLOD/include/CLod/ClusterLODBuildTypes.h)).
[clod-simplification-validation.md](clod-simplification-validation.md) dates the switch to 2026-11-17 and records stages 1-5 as
they were introduced, each off by default at the time.

On by default:

- no sloppy fallback (`disableSloppyFallback`), except as the last resort for groups that would otherwise stay stuck
  (`sloppyLastResort`, with `sloppyLastResortFit`);
- permissive simplification (`simplifyPermissive`);
- stage 2 replacement vertices (`simplifyUpdate`) with the UV transfer follow-up (`simplifyUpdateUvTransfer`);
- stage 3 error channels (`lodErrorChannels`) with stage 6's texture term (`lodErrorChannelsTexture = 1`);
- stage 5 topology changes (`simplifyTopology`) across normal and UV seams (`simplifyTopologyRelaxUv`), guarded by the chart test
  (`simplifyTopologyTextureCharts`) and its colour weighting (`simplifyTopologyTextureColor = 10`, step 4);
- facing bins for the side-aware match (`simplifyMatchFacingBins = 8`; see [Build cost](#build-cost)).

Off by default: stage 1 validation (`simplifyValidation`), stage 4 optimal placement (`simplifyOptimal`), measured error
(`simplifyUpdateMeasuredError`), the texture term's colour weight (`lodErrorChannelsTextureColor`), UV remap blocks
(`lodErrorChannelsTextureRemap`) and normal spread (`lodNormalSpread`).

On the runtime side nothing selects by the channels unless asked: `clodLodAppearanceWeight` and `clodLodGeometricChannel` default
to 0.

Every field can be set back through the asset settings document (`config/asset_settings.json`, key `clod`, field names as in the
struct) or its `ORGCLOD_*` variable (`ApplyClusterLODBuilderEnvironmentOverrides`). To measure against the build
without a default feature, set its variable to `0`.

### The cache key

The build key (`ComputeBuildConfigHash` in [CLodCache.cpp](../Plugins/ClusterLOD/src/Cache/CLodCache.cpp)) covers the oldest builder
revision in use, the schema version, the page layout's hash (generated from the format's schema) and the **effective** value of every
setting that changes the output (`HashBuilderSettings`): the struct defaults, then the asset's rule in the settings document, then the
environment. A variable or a rule that sets a default keys the same caches as leaving it unset, and changing a default invalidates the
caches built under the old one. Bump `kBuilderRevision` when the output changes for the same settings and layout: the
metadata records it, and `OutdatedByBuilder` says which older entries the change concerns (those are rebuilt). The material
appearance enters through the mesh's identity (`|appearance=<hash>`, above), and settings a host passes in enter there too
(`BuilderSettingsCacheKey`), not the build key.

### The single cache format (schema 87)

The cache schema is `kSchemaVersion = 87` ([CLodCache.h](../Plugins/ClusterLOD/include/ORGClusterLOD/CLodCache.h)). A binary reads only
its own version: older caches are rejected and rebuilt.

- **87**: page locators carry their page's checksum, checked when the page is read (a page that does not match counts as a failed
  load), and node skinning infos say when a node has static parts beside its bones, as an animated triangle cluster does with
  `CLOD_CLUSTER_CULL_FLAG_RIGID_COMPONENT`. A damaged entry is noted in `cache/clod/damaged_entries.txt`; the next run that imports
  the mesh builds it again (`CLodCache::MarkDamaged`), and a merged mesh is built again by the next preprocess.
- **86**: the metadata stores the vertex format the mesh was built from (flags and sizes), so a mesh made from its entry alone is
  skinned exactly when a fresh build is.
- **84**: one metadata layout for every mesh. The appearance block counts (`uvRemapClusters`, `uvRemapBytes`,
  `normalSpreadClusters`, `normalSpreadBytes`) are always written, zero for a mesh without blocks. Whether a cluster has a block
  is its page's attribute bits and its UV set 0 descriptor, not these counts. The remap blocks have one layout
  (`clod_uv_remap::kVersion` 3).
- **85**: meshlet descriptor word 15 is always the material slot (0 for a mesh without slots), and host words
  (`ClusterLODBuilderSettings::clusterHostWord`) moved to a per-page array after the core descriptors
  (`CLOD_PAGE_ATTRIBUTE_HOST_WORDS`), which shifts every later stream of such a page.

So a build with remaps or spread differs from one without only in its pages' content and the counts, not in the format.

## Build cost

The defaults cost more build time and memory than the old ones. Most of the time goes to the side-aware match against the original
surface, which the normal fit, the error channels, the texture term and validation share. The settings below trade it.

### The side-aware match

`SimplifyTriangleBvh::MatchFacing` takes, among the original triangles about as near as the nearest, the one whose face agrees best
with the sample's, so coincident opposite sheets resolve to the side the sample faces. Candidates lie within
`simplifyMatchReach` (default 1.1) times the nearest distance. Over overlapping or dense source (a sample far above triangles much
smaller than its distance) that shell can hold thousands of candidates. Two limits exist (`SetMatchShell` in
[ClusterLODSimplifyValidation.h](../Plugins/ClusterLOD/src/Build/ClusterLODSimplifyValidation.h)):

- `simplifyMatchCandidates` (at most 32; default 0, no limit) keeps only that many of the nearest, and the traversal stops looking
  past the farthest kept.
- `simplifyMatchFacingBins` (default 8) keeps the exact match while its 32-entry buffer can hold the candidates. A gather that
  would overflow keeps from then on the nearest candidate of each facing direction (cells of an 8x8 octahedral map, 64
  directions; 16 gives 256), and skips subtrees that cannot add a direction or a nearer candidate. Every face then selects among at
  most bins² candidates. 0 is the exact match.

The match comes in parts for callers that combine queries: `GatherNear` (the traversal, independent of the face), `SelectFacing`,
`GatherNearJoint` (several reaches and the nearest distance in one traversal) and `MatchFacingCache` (memoized per exact point).
They return exactly what `MatchFacing` and `NearestDistanceSquared` return.
`ORGCLOD_QUERY_STATS=1` counts traversals by site (fit, channels, texture, other).

### Samples and fit

- `lodErrorChannelsSamples` (default 1) and `simplifyValidationSamples` (default 4): area samples per triangle of the channel
  measurement with its texture term, and of validation with the topology texture check. 1 or 2 take one or two of the four
  (`AreaSampleTaken`), rotating with the triangle's index so a surface's triangles still cover all four positions; each sample then
  stands for the triangle's area over the count.
- `simplifyUpdateFitSamples` (default 31, all five): the normal fit's sample points on each triangle around a vertex, as bits (1
  the vertex, 2 towards it from the centre, 4 and 8 the edge midpoints, 16 the centre).
- `simplifyUpdateRefitCheck` (degrees, default 0: every vertex fitted): an unmoved vertex whose original normal at its own position
  stays within this of its current normal is taken as unchanged without the full fit.

### Memory

`CLodCacheTool` admits primitives by an estimate of `--bytes-per-triangle` (default 1800) against `--memory-budget-gb`. 1800 bytes
is the default build's peak committed memory per admitted triangle on Zorah's dense meshes: about 1.7 kB private and 1.5 kB working
set, against about 0.6 kB with the old defaults ([clod-cache-tool.md](clod-cache-tool.md)). The run's summary line "At most N M
triangles admitted at once: B bytes/triangle of peak working set" measures it for the scene at hand. The glTF build orders
primitives by about 2.1 us per triangle plus 4 us per vertex (Zorah, all cores busy), as recorded in
[GlTFGeometryExtractor.cpp](../BasicRenderer/src/Assets/Import/GlTF/GlTFGeometryExtractor.cpp).

## Settings

Build settings: field of `ClusterLODBuilderSettings` (also the asset settings key) and environment variable. All are hashed by
effective value.

| Setting | Variable (`ORGCLOD_` +) | Default | Meaning |
|---|---|---|---|
| `lodErrorChannelsTexture` | `ERROR_CHANNELS_TEXTURE` | 1 | Weight of `Q_T` against `Q_N`; 0 off. Needs `lodErrorChannels` |
| `lodErrorChannelsTextureSlide` | `ERROR_CHANNELS_TEXTURE_SLIDE` | 8 | Slide tolerance in group errors |
| `lodErrorChannelsTextureColor` | `ERROR_CHANNELS_TEXTURE_COLOR` | 0 | Step 1: reference dE; 0 binary |
| `lodErrorChannelsTextureColorFootprint` | `ERROR_CHANNELS_TEXTURE_COLOR_FOOTPRINT` | 1 | Filter footprint in group errors |
| `lodErrorChannelsTextureColorAll` | `ERROR_CHANNELS_TEXTURE_COLOR_ALL` | off | Weigh every sample, not only displaced ones |
| `lodErrorChannelsTextureRemap` | `ERROR_CHANNELS_TEXTURE_REMAP` | 0 | Step 2: displaced share that earns remaps; 0 none |
| `lodErrorChannelsTextureRemapTexel` | `ERROR_CHANNELS_TEXTURE_REMAP_TEXEL` | 4 | Grid spacing in group errors |
| `lodErrorChannelsTextureRemapMaxNodes` | `ERROR_CHANNELS_TEXTURE_REMAP_MAX_NODES` | 17 | Nodes per edge at most (2-64) |
| `lodErrorChannelsTextureRemapLayout` | `ERROR_CHANNELS_TEXTURE_REMAP_LAYOUT` | 1 | 1 grid; 2 chart regions |
| `lodErrorChannelsTextureRemapCellMiss` | `ERROR_CHANNELS_TEXTURE_REMAP_CELL_MISS` | 0.01 | Layout 2: miss share accepted for a cell grid |
| `lodErrorChannelsTextureRemapReserve` | `ERROR_CHANNELS_TEXTURE_REMAP_RESERVE` | 0 | Bytes per simplified triangle kept free in pages |
| `lodNormalSpread` | `NORMAL_SPREAD` | off | Step 3: write normal spread blocks |
| `lodNormalSpreadFootprint` | `NORMAL_SPREAD_FOOTPRINT` | 1 | Averaging disc in group errors (diameter); 0 the point |
| `lodNormalSpreadSampleCap` | `NORMAL_SPREAD_SAMPLE_CAP` | 0.1 | Per-point cap of the squared chord; 0 none |
| `simplifyTopologyTextureColor` | `SIMPLIFY_TOPOLOGY_TEXTURE_COLOR` | 10 | Step 4: reference dE of the chart test; 0 binary |
| `lodErrorChannelsSamples` | `ERROR_CHANNELS_SAMPLES` | 1 | Build cost: area samples of the channels |
| `simplifyValidationSamples` | `SIMPLIFY_VALIDATION_SAMPLES` | 4 | Build cost: area samples of validation and the texture check |
| `simplifyMatchReach` | `SIMPLIFY_MATCH_REACH` | 1.1 | Build cost: match shell |
| `simplifyMatchCandidates` | `SIMPLIFY_MATCH_CANDIDATES` | 0 | Build cost: nearest candidates kept |
| `simplifyMatchFacingBins` | `SIMPLIFY_MATCH_FACING_BINS` | 8 | Build cost: facing bins |
| `simplifyUpdateFitSamples` | `SIMPLIFY_UPDATE_FIT_SAMPLES` | 31 | Build cost: fit sample points |
| `simplifyUpdateRefitCheck` | `SIMPLIFY_UPDATE_REFIT_CHECK` | 0 | Build cost: refit shortcut angle |

The stage 1-5 settings these build on are in [clod-simplification-validation.md](clod-simplification-validation.md); the
defaults that differ from there are listed under [Defaults](#defaults-and-the-single-cache-format).

Runtime settings:

| Setting | Headless variable | Default | Meaning |
|---|---|---|---|
| `clodLodAppearanceWeight` | `ORGCLOD_LOD_APPEARANCE_WEIGHT` | 0 | Stage 3's weight; selects by the texture term too |
| `clodNormalSpreadRoughnessScale` | `ORGCLOD_NORMAL_SPREAD_ROUGHNESS` | 1 | Scale of `v` in the widening |
| `clodNormalSpreadRoughnessCap` | `ORGCLOD_NORMAL_SPREAD_ROUGHNESS_CAP` | 1 | Widening cap in multiples of `alpha^2`; 0 off |
| `clodDebugMaterialRoughness`, `clodDebugMaterialMetallic` | `ORGCLOD_DEBUG_MATERIAL_ROUGHNESS`, `_METALLIC` | -1 | Diagnostics: override every material's value |

CLodEval suite keys: `texture_bakes` (above), `specular_footprint` (default 1) and `specular_spread_cap` (default 1). The suites
[clod-evaluation.md](clod-evaluation.md) names for this stage (`config/clod_eval/stage6b.json` for the colour weight,
`stage6c.json` for remaps, `stage6e.json`) are not in the tree as of 2026-12-08.

## Open items

These follow from the code and the linking documents. Others the original recorded are lost.

- **No baked atlas.** Only the remap reached the runtime. Colour and remap atlases exist only as CLodEval's simulated bakes.
- **Below the chart network.** Remaps make chart-crossing triangles read the right texture, but whether that lets Bistro go below
  the stage 5 floor of about 400k drawn triangles at acceptable dE is not recorded here.
- **Selection is off by default.** The texture term is stored by default, but `clodLodAppearanceWeight` is 0, so the default
  renderer does not select by it.
- **Remaps are opt-in and gated.** Alpha-masked materials get none, because alpha tests read the corners' UVs. Pages leave no room
  for blocks unless `lodErrorChannelsTextureRemapReserve` is set, so some damaged triangles go unremapped.
- **Material coverage.** Only the glTF importer describes materials, and only the base colour of UV set 0 without vertex colours
  is weighed. Other textures (normal, roughness, emissive) are not measured. Only the formats listed under
  [KTX2 base colour](#ktx2-base-colour) decode.
- **Correspondence.** The nearest and along-normal references disagree most where remaps apply. Neither is a rendered image; live
  crops remain the judge of visible damage ([clod-evaluation.md](clod-evaluation.md#texture-appearance)).
- **Normal spread is one lobe.** Spread wider than the lobe itself is capped, because past that the source shows several
  highlights that one widened lobe cannot draw.
- **Voxel and forked meshes** keep no channels, remaps or spread.

## Tests

In [CLodEvalTests.cpp](../CLodCore/tests/CLodEvalTests.cpp): `TestTextureChannel`, `TestSourceTextures`,
`TestSourceTexturesKtx2`, `TestTextureColor`, `TestTopologyTextureColor`, `TestUvRemapBlock`, `TestTextureRemap`,
`TestUvRemapRegions`, `TestTextureRemapRegions`, `TestNormalSpreadBlock` and `TestNormalSpread`.
[CLodCacheFormatTests.cpp](../BasicRenderer/tests/CLodCacheFormatTests.cpp) checks that the appearance block counts round-trip
through the metadata and that spread blocks validate in their pages. `CLOD_EVAL_TEST_FILTER=<substring>` runs only the matching
tests.
