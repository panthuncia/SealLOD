# Displacement bounds in culling

What culling adds to a displaced mesh's bounds, and whether preprocessing could make it tighter. The first part describes the code; the
second is a study, and nothing in it is implemented.

## Today

`ClodMeshTemplate::displacementBound` is the largest offset the template's materials move its surface by, in object units. Culling adds it,
times the instance's scale, to the radius of the object, node and cluster spheres in the frustum and occlusion tests, for the camera and for
shadow views. LOD selection does not use it. A template without displacement has 0.

Nobody sets the bound by hand. SlabCore's `DisplacementBound` computes it from the material by interval arithmetic: for
`mix(min, max, saturate(height)) * scale` it is `max(|min|, |max|) * scale`. So the artist sets the displacement range, as they must for the
look, and the bound follows. The height itself counts as anything in [0, 1], because no one tells the evaluator what the texture holds.
A material whose height is not clamped has no bound, and is not displaced.

`MeshManager` rewrites the template row when the material's values, the mesh's material or the instance's material change
(`BrTemplateDisplacement.h`). A hierarchy root's bound is the largest of its palette's.

## Other engines

From general knowledge, not checked against their current sources: engines expand the bounds by a maximum displacement that comes from
material or object settings. Unreal's Nanite tessellation takes a magnitude and a centre from the material; Unity's HDRP takes an amplitude
or a minimum and maximum. Both treat the texture as using its full range. That is what this renderer does now.

## A tight range from preprocessing

### Per texture

The displacement reads channel 0 of the height texture. If the preprocessor stored that channel's smallest and largest value, the evaluator
could use them in place of [0, 1].

- **Which values.** The range has to be of the texels as the GPU decodes them. Height maps are block compressed (BC7), and its error can go
  past the source's range, so the range is taken from the decoded blocks, over every mip. Bilinear, trilinear and anisotropic filtering
  average texels and stay inside it. A border address mode adds the border colour to the range.
- **Cost.** One decode and one pass over each height texture when it is written, which is small next to the encoding, and nothing per
  frame. Existing files need a decode each, once.
- **Storage.** The `.dstexcache` header has no room, and its size is checked, so a new field means a new `kVersion`: every processed texture
  is rebuilt, not only the height maps. `FileTrailer::reserved` is free: 32 bits hold two 16-bit values (rounded outwards), and 0 in the
  files there are now reads as "not stated". That needs no version. The preprocessor could fill it in where it already checks files
  (`VerifyFile`), given which textures are heights. The trailer's hash does not cover the field, so it needs a check of its own, or the
  hash has to include it. The runtime reads headers through an index and does not open the files, so the index
  (`ProcessedTextureCacheIndex.cpp`) has to carry the range: its own format changes, and only the index is rebuilt.
- **Reaching the evaluator.** `DisplacementBound` sees a graph and an instance's values. It needs the ranges of the instance's texture roles
  as another input, in the way `HostValueRanges` gives it the host's scales, and a rule for the texture read node. The bound then depends
  on which texture is bound, so binding another one has to recompute it, as a value change does now. It lives in memory only.

What the range does not have to know:

| Case | Effect |
|---|---|
| UV transforms, wrapping, mirroring | None: the range covers every texel. |
| Texture streaming | None, if the range covers all mips. |
| Heights made at run time, or files with no range | [0, 1], as today. |
| Animated scale, min or max | The host states a range for its values already; the texture's range multiplies in. A value animated in the shader with no stated range has no bound, as today. |
| Animated UVs | None. |
| Terrain blends | Convex weights keep the blend inside the hull of the layers' ranges. A layer set changes per tile, so the bound would be the hull of the set in use. Height-sharpened weights are still convex. Stochastic (Gaussian) sampling goes through its lookup table, so there the table's range counts, not the source texture's. |
| Object atlases (`AtlasBakedHeight`) | The bake writes a new texture, which has its own range. `kObjectReyesAtlasCacheSchemaVersion` rises only if the range is stored in that cache. |

### Per cluster

Where a mesh and its material are known together, the preprocessor could find the texels each cluster's triangles cover and store a range
per cluster, and per node for the levels above.

- **Cost.** Every triangle of every LOD is rasterized in UV space over the height texture's mips, with a filter's margin. That is real work
  per mesh and material pair, not per mesh.
- **Storage.** Two bytes per cluster and node, in the CLod pages or beside them. In the pages it raises `kSchemaVersion`
  (`CLodCache.h`) and rebuilds every mesh cache and the static scene recipes that name them.
- **Problems.** The mesh cache does not depend on materials, and the same mesh is used with many. An instance with another material, an edited
  UV transform, an animated UV or a run-time height makes the stored range wrong, not just loose, so each needs a detected fallback to the
  texture's range. World-aligned, triplanar and stochastic mappings can never use it.

### What it would gain

Displacement goes along the normals, which point every way over a cluster, so only `max(|low|, |high|)` counts. Moving the sphere does not
help.

- With `min = -s/2, max = s/2` (Community Shaders' object displacement), a texture that uses 0.2 to 0.8 lowers the bound from 0.5 s to 0.3 s.
  One texel near 0 or 1 in any mip leaves it as it is, and height maps are usually normalized to use the full range.
- With `min = 0, max = s`, only the largest value counts, and it is close to 1 in a normalized map.
- The object and node spheres are far larger than the displacement in ordinary content, so their tests hardly change. Clusters near the
  camera, whose radius is close to the displacement, are where a tighter bound rejects more. Those are at the edges of the view and of
  occluders, and Reyes tests its patches again with the displacement added.

These are estimates from the arithmetic. No scene was measured.

One gain is not about tightness: with a range for the texel, a displacement that is not clamped has a bound too, so materials that are drawn
flat today could be displaced.

## Recommendation

1. Keep the computed bound. It is correct and needs no artist setting.
2. Do not build per-cluster ranges. They tie mesh caches to materials and go wrong when a material changes.
3. Measure before building per-texture ranges: read the ranges of the height maps in the content once with a small tool, and count the
   clusters kept only because of the bound in a displaced scene. Build it if the ranges are often narrow, or if unclamped height materials
   turn up. Then store the range in the trailer and the index, and do not raise the cache's version.
