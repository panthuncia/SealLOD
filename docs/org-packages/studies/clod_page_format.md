# The CLod page format: one description, generated writer and readers

Read-only study, 2026-12-21. Everything below comes from reading the code. Nothing was built, run or reproduced.
Paths are relative to `BasicRenderer/Plugins/ClusterLOD` unless they start with `BR/` (`BasicRenderer/`) or `SARP/` (repository root).
Sketched code is illustrative and has not been compiled.

## 0. Answer in short

- The triangle page's layout is written down in four C++ places and one hand-kept HLSL mirror. About a dozen shader files decode it, several with literal offsets.
- Recommendation: a declarative schema file, plus a small generator of our own written in C++. Its outputs are checked in, and a test fails when they are stale. It emits C++ structs, a layout planner, a writer, a validating reader, and HLSL accessors.
- File syntax: JSON with comments. The repository already has a C++ generator that reads JSON, and `nlohmann_json` is already a dependency of this module. YAML would work equally well at the cost of one new dependency for maintainers. The syntax matters far less than having one source.
- Do it in stages. The first stages must give byte-identical caches and identical DXIL. The format changes only after the hand-written code is gone.

## 1. Inventory

### 1.1 Page blob (read by the GPU)

Two kinds, told apart by the first word: triangle `TRCL` 0x4C435254 and voxel `VXCL` 0x4C435856. Little-endian, at most 256 KiB (`CLOD_PAGE_SIZE`, `include/CLod/clodPageFormat.h`), placed in slabs of at most 64 MiB (`CLodPagePool.h:37`).

**Triangle page, in stream order. Every section starts on 4 bytes.**

| Section | Record | Present when | Notes |
|---|---|---|---|
| header | 16 x u32, 64 B (`ClusterLODShaderTypes.h:102`) | always | section offsets, attribute mask, UV set count |
| descriptors | 64 B per meshlet (:126) | always | packed words: triangleCount:16 / refinedGroup+1:16; kind:8 / flags:8 / boneCount:16; bitsX/Y/Z:8 each / vertexCount:8 |
| host words | u32 per meshlet | attribute bit 7 | address implied: right after the descriptors (:156) |
| UV descriptors | 32 B per meshlet per set (:163) | uvSetCount > 0 | bitsU:8 / bitsV:8 / components:8; two "reserved" words are used as block offsets |
| positions | float3 | always | "position format 1", held in a field named `compressedPositionQuantExp` |
| normals | u32, octahedral snorm16 x 2 | bit 0 | |
| tangent frames | u32: angle:16, sign:1 | bit 4 | the angle's basis comes from the normal |
| colours | u32 RGBA8 | bit 3 | |
| joints, weights | 32 B each per vertex | bits 1, 2 | |
| UV directory, UV bitstreams | u32 per set; then bits | uvSetCount > 0 | **bit-packed, widths per meshlet and set**; each set padded to a word |
| bones | u32 | skinned | |
| triangles | 3 bytes per triangle | always | **unaligned** |
| UV remap blocks | own sub-format, magic UVMP, version 3 | bit 5 | `ClusterLODUvRemap.h`, `clodUvRemap.hlsli` |
| normal spread blocks | "NS" / count:8 / version:8, then bytes | bit 6 | `ClusterLODNormalSpread.h`, `clodNormalSpread.hlsli` |

**Voxel page:** 64 B header (:78), 64 B cluster records (:329), 32 B cube records (:343), 28 B attribute samples (:355, indexed by popcount), bones.

**Writers**

| Site | What it holds |
|---|---|
| `src/Build/ClusterLODClustering.cpp:1332-1408` | sizing, used for binning |
| `src/Build/ClusterLODClustering.cpp:1575-1925` | layout and write of group pages |
| `src/Build/ClusterLODBuildState.h:9-105` | `ComputePageBlobSize`: the layout again |
| `src/Build/ClusterLODPagePacking.cpp:87-271`, `:396-720` | reads group pages back, then lays out and writes mesh-wide pages: the layout again |
| `src/Build/ClusterLODPagePacking.cpp:722-898` | the same for voxel pages |
| `src/Build/ClusterLODVoxelPacking.cpp:145-304`, `:306`, `:316-465` | voxel write, size, split |
| `src/Build/ClusterLODMergeHierarchy.cpp:593-629` | patches refined groups inside finished pages |

**C++ readers**

- `src/Cache/CLodPageDecoder.cpp` is the shared reader (triangle :71-144, voxel :341-386).
- Hand decoders that bypass it: `ClusterLODSkinningSidecar.cpp:71-97`, `CLodStreamingPageResidency.cpp:43-345`, `ClusterLODErrorChannels.cpp:393-395, 1049`, `ClusterLODValidation.cpp:218`.
- Outside the module: `BR/src/Assets/Import/NIF/NifLoader.cpp:2374-2409`, `BR/src/Assets/Import/USD/USDGeometryConversion.cpp:1412-1428`, and `SARP/src/RendererHost/Preprocessing/OpacityMicromapBake.cpp:556-587` (this one uses the shared reader).
- Tests: `CLodCacheFormatTests.cpp`, `MergeHierarchyTests.cpp:270-503` (hand decode, and rewriting pages), `CLodEvalTests.cpp`.
- No Python file mentions the format.

**HLSL readers**

- Mirror of the structs: `shaders/include/clodStructs.hlsli`.
- Accessors: `clodPageAccess.hlsli`, `clodClusterFormat.hlsli`.
- Own decoding: `clodResolveMeshlet.hlsli`, `clodRasterCluster.hlsli:261-345`, `clodFetch.hlsli:393-451`, `reyesBuildRasterWork.hlsl:18-112`, `reyesPatchRaster.hlsl:31-204`, `clodRayTracingHits.hlsli:68-73`, `clodOpacityMicromap.hlsli:279-294`, `rayTracingSceneBuild.hlsl:75-95, 732-737`, `workGraphCulling.hlsl:1940, 4995`.
- Literal offsets: `clodMaterialPalette.hlsli:21, 31` (60 and 64), `voxelSoftwareRaster.hlsl:319-336` (28), `clodPageAccess.hlsli:78` (20).
- Roughly 7 triangle-index decoders, 4 normal decoders, 5 joint/weight decoders, 3 bit readers.

### 1.2 Disk container and cache pack

- `.clodbin`: `src/Cache/CLodCache.cpp:1010-1075`. Header (magic CLOD, a literal `4` repeated at :686, :718, :763), a directory of 16-byte locators, page blobs. No checksum. Written in place rather than to a temporary file and renamed.
- Cache pack: `src/Cache/CachePack.cpp:32-50`, magic SARPACK1, version 2, entries aligned to 64 bytes. The verdict file is SARPVRD1 (:304).

### 1.3 Group and hierarchy metadata

- `.clodmeta`: `Serialize` `CLodCache.cpp:528-595`, `Deserialize` :597-678. Two hand-ordered lists of raw struct copies with optional tagged sections. `kSchemaVersion = 85` (`CLodCache.h:52`).
- A **second serializer of the same data**: `NifLoader.cpp:2261-2297` / `:2336-2372`, inside the NIF payload.
- `ClusterLODGroup` embeds meshoptimizer's `clodBounds`, so a third-party struct's layout is part of our file format.
- `ClusterLODNode`, `NodeRange`, `NodeRangeAlloc`, `GroupDiskLocator`, `GroupChunk`, `GroupSegment` and `PartRecord` are written raw. I saw no size assertions on them.

### 1.4 Merge hierarchy

No page format of its own. It sets refined groups and host words in ordinary pages and adds metadata sections (part records, material bases).

### 1.5 Opacity micromaps

`.clodomm`: `src/Cache/CLodOpacityMicromapCache.cpp`, magic CLOM, version 3, 32 B group entries, blobs aligned to 256. It validates itself well (:254-307).

### 1.6 Structs shared by CPU and GPU but not stored

- `CLodGpuTypes.h` and `include/CLod/RootConstants/*.h`. The latter, and `clodPageFormat.h`, are already single files read by both compilers.
- The GPU copy of `ClusterLODGroup` reuses three integer fields for other values, two of them floats copied in with memcpy (`CLodGeometryStore.cpp:938-939`). The HLSL struct uses different names for them.

## 2. Duplicated knowledge and defects

### 2.1 Bugs

Severity is my judgement from the code. None was reproduced.

| # | Bug | Evidence | Effect |
|---|---|---|---|
| B1 | Refined group overflows 16 bits with no check | `ClusterLODClustering.cpp:1696-1699` shifts `tag + 1` left by 16. Merge hierarchy does check (`ClusterLODMergeHierarchy.cpp:625, 651`) | A mesh with 65,535 or more groups silently gets wrong refined groups. The HLSL voxel cull header (`clodStructs.hlsli:547-548`) truncates the same way, although voxel records hold 32 bits |
| B2 | Tangent basis differs between writer and shader | Writer uses the unquantised normal (`ClusterLODClustering.cpp:1122, 334-339`). Shader uses the decoded normal (`clodResolveMeshlet.hlsli:117-143`). Both switch helper axis at abs(z) = 0.999 | A normal near the threshold can decode in the other basis: a wrong tangent at that vertex |
| B3 | Missing colours become white or black | First writer fills white (`ClusterLODClustering.cpp:1803`). Repacking skips the copy and leaves zero (`ClusterLODPagePacking.cpp:584`) | Latent: needs a page mixing groups with and without colours |
| B4 | The NIF payload's serializer omits fields | `NifLoader.cpp:2261-2297` has no materialSlotCount, assemblyTransformMaterialBases, externalParts, paletteParts, or remap/spread counts | Data is lost silently if such a mesh takes that path. I did not establish that any NIF does today |
| B5 | Corrupt metadata can throw rather than miss | `CLodCache.cpp:443-447` and `:474`: count times size, and offset plus length, can wrap past the bounds check | An exception from a damaged file |
| B6 | A corrupt cache entry never heals | `CLodCache.cpp:1133-1138` refuses to save over metadata that exists but did not load | The mesh is rebuilt on every run |
| B7 | Micromap staleness compares the container's **size** | `CLodOpacityMicromapCache.cpp:259` | A rebuilt container of equal size is accepted with old micromaps, unless the identity also changed |
| B8 | Page checks treat voxel pages as triangle pages | `CLodStreamingPageResidency.cpp:43-73`, called at :1818-1846 with no magic check. `sourceGroupLocalIndex` then reads the voxel record's `uvDensity.y` | False error messages, no wrong rendering. Only on the paths that carry page bytes in memory; the memory-mapped path has none. I found no such message in the logs under `SARP/build` |
| B9 | Oversized group page is only an `assert` | `ClusterLODClustering.cpp:1923` | No check in release builds |
| B10 | Repacking hides failures | `ClusterLODPagePacking.cpp:916-932` drops a page whose build returned nothing; `copyBytes` skips out-of-range copies | Missing or zeroed geometry with no error |

### 2.2 Wrong or dead statements

- `CLOD_MESHLET_DESCRIPTOR_SIZE` is 48 (`clodPageFormat.h:15`); the struct is 64. Nothing uses it.
- `clodPageFormat.h:6` cites a `CLodPageFormatSync` test and a second copy of the file. Neither exists.
- `positionBitOffset` holds bytes. `positionBitstreamOffset` points at floats. `compressedPositionQuantExp` is a format number.
- `minQx/y/z` and `bitsX/Y/Z` are never written, yet are loaded and passed through many shader functions.
- `reserved0/1` of the UV descriptor and `reserved2` of the voxel cluster are in use. The HLSL comment for the UV bits word omits `components`.
- `firstCluster` and `firstCube` are nonzero only in group pages; repacking writes zero.
- No caller found: `CLodDecodeNormal`, `CLodDecodeColor`, `LoadPageMeshletCount`, `CLodLoadMeshletHostWord`, `ReadPackedBits32_BA`.

### 2.3 Where the sides can drift silently

- **Section order and presence rules:** four C++ copies.
- **Field offsets:** the C++ struct, HLSL byte-offset macros, HLSL `Load4` lists, and literals.
- **Validation gaps:** `TrianglePage::Parse` does not check UV descriptors (unless remap or spread is present), UV bitstreams, colours, tangents, joints, weights or bones. The C++ reader has no accessor for the last four, so no CPU test can notice drift there.
- **Missing attributes:** the shader's normal readers do not check the attribute bit. Without normals they would read the page header. I did not confirm whether such pages are ever produced.
- **Cache identity:** `ComputeBuildConfigHash` (`CLodCache.cpp:1302-1401`) is a hand-kept list of anonymous numbers, some for features that are gone. It hashes the meshlet size but **not `CLOD_PAGE_SIZE`**. Every other layout change relies on someone remembering to bump a number. The NIF, USD and terrain caches have a source fingerprint (`cmake/SourceFingerprint.cmake`); the CLod cache does not.

## 3. Constraints on any solution

1. **Shader cost.** Decoding runs in mesh shaders, software raster and material evaluation. Accessors must issue the same loads as today. One stream needs several forms:
   - UV pairs: two single reads in some passes, one `Load3` in material evaluation (`clodResolveMeshlet.hlsli:70`).
   - Triangles: single, `Load2`, and a 32-lane wave form that must stay out of mesh shaders because it stalled the GPU (`clodClusterFormat.hlsli:51-53`).
   - Descriptors: whole, or only bounds plus one word for culling.
2. **Raw loads only.** Use `Load` to `Load4` with shifts. Avoid `Load<struct>`: it may change the DXIL and its layout rules differ between targets. The shaders already have a Vulkan branch (`rayTracingSceneBuild.hlsl:1866`). Raw loads mean the same thing in DXIL and SPIR-V.
3. **Bit positions fit 32 bits** because slabs are at most 64 MiB. A larger slab would break `byte * 8`.
4. **Reads past the end.** The `Load3` form can read up to two words past a stream. The schema must state a read-past allowance, and the validator must account for it.
5. **Limits:** 256 KiB pages, 128 vertices per meshlet (8-bit indices), 16-bit triangle count and refined group.
6. **Pages stream unchanged.** They are copied or mapped straight from disk. No conversion at load, so the disk layout is the GPU layout.
7. **Old caches** are rejected and rebuilt, never migrated. A format change therefore costs users a rebuild.
8. **Consumers** may have no Python. Only tests use it now (`BR/CMakeLists.txt:2202`, `Materials/CMakeLists.txt:443`).
9. **Shaders compile at run time** from a staged folder. That folder can be older than the executable, so the two should be able to check they agree.

## 4. Options

### How the repository generates code today

| Mechanism | Where | Relevance |
|---|---|---|
| `resource_codegen`: C++ program, JSON in, C++ (and optionally HLSL) out, run by a custom command at build time | `BR/generators/resource_codegen.cpp`, `BR/CMakeLists.txt:1223-1297` | Same language and input as proposed; it only emits names |
| **Checked-in outputs with a `--check` test**, from a C++ tool and from a Python script | `MaterialsLibraryFunctionsCheck`, `MaterialsNodeImportCheck` (`Materials/CMakeLists.txt:436-447`) | Exactly the delivery proposed here |
| Plain headers read by C++ and HLSL | `clodPageFormat.h`, `RootConstants/*.h` | Good for constants, not streams |
| Source fingerprint | `cmake/SourceFingerprint.cmake` | Complements a schema hash |

### Comparison

| Option | For | Against |
|---|---|---|
| **Own schema and generator** | Expresses exactly our layouts; can emit several HLSL forms; can also emit a planner, validator and documentation | We own a generator |
| Kaitai Struct | A real YAML format language for existing binary formats | Its documentation gives writing support for Java and Python only, not C++ [1][2]. No HLSL target that I know of |
| bitproto | Handles bit fields | Generates C, Go and Python only [3]. Messages, not pages of sections with run-time widths |
| FlatBuffers, Cap'n Proto | Mature, zero-copy | They impose their own layout, so byte identity is impossible. No HLSL target and no run-time bit widths, to my knowledge (not looked up) |
| C++ `constexpr` descriptor or X-macros | No parser; one language | Something must still print HLSL, so a tool remains. Conditional sections and streams get hard to read. Other tools cannot read it |
| Shared HLSL/C++ headers | Simplest; precedent here | Shares records only. Section order, presence, writer, validator and bit streams stay by hand. **That is where the duplication is** |
| Slang | Modules, generics, reflection | Reflection needs its compiler API, not the command line [4]. It does not write C++ page writers, and it would replace the shader compiler for every consumer |

### Recommendation

Our own schema, with a small C++ generator in this module (`tools/CLodFormatGen`), and checked-in outputs guarded by a test.

- **It covers the whole problem:** section order and streams, not only structs.
- **Consumers need nothing:** they compile checked-in files. No Python, no parser, no generator run, no trouble when cross-compiling.
- **It matches existing practice:** a C++ generator reading JSON, and the materials module's `--check` tests.
- **Changes are easy to review:** the generated diff shows exactly what moved.

**JSON or YAML.** The generator would read JSON and allow comments, which `nlohmann_json` supports. YAML reads a little better, but needs a new library such as yaml-cpp and has implicit typing traps. Because outputs are checked in, that cost would fall on maintainers only.

**What the schema cannot express, by design:** how values are chosen (quantisation error, bit widths, binning), the arithmetic of UV remap grids, or which access form is fastest in a given pass. Those stay hand-written and call generated code.

## 5. Sketch

### 5.1 Schema: today's header and two streams

`format/clod_page.format.json`. Current names are kept so the first step changes no callers.

```jsonc
{
  "format": "clod_page",
  "endian": "little",
  "constants": { "pageSizeLimit": 262144, "maxMeshletVertices": 128 },

  "enums": {
    "PageAttribute": { "bits": { "NORMAL": 0, "JOINTS": 1, "WEIGHTS": 2, "COLOR": 3, "TANGENT_FRAME": 4,
                                 "UV_REMAP": 5, "NORMAL_SPREAD": 6, "HOST_WORDS": 7 } }
  },

  "records": {
    "CLodPageHeader": { "size": 64, "fields": [
      { "name": "formatAndKind",              "type": "u32", "const": "0x4C435254" },
      { "name": "meshletCount",               "type": "u32", "countOf": "descriptors" },
      { "name": "descriptorOffset",           "type": "u32", "offsetOf": "descriptors" },
      { "name": "boneIndexStreamOffset",      "type": "u32", "offsetOf": "bones" },
      { "name": "compressedPositionQuantExp", "type": "u32", "const": 1, "doc": "position format: 1 = float3" },
      { "name": "attributeMask",              "type": "u32", "enum": "PageAttribute" },
      { "name": "uvSetCount",                 "type": "u32" },
      { "name": "uvDescriptorOffset",         "type": "u32", "offsetOf": "uvDescriptors" },
      { "name": "positionBitstreamOffset",    "type": "u32", "offsetOf": "positions" },
      { "name": "normalArrayOffset",          "type": "u32", "offsetOf": "normals" },
      { "name": "colorArrayOffset",           "type": "u32", "offsetOf": "colors" },
      { "name": "jointArrayOffset",           "type": "u32", "offsetOf": "joints" },
      { "name": "weightArrayOffset",          "type": "u32", "offsetOf": "weights" },
      { "name": "uvBitstreamDirectoryOffset", "type": "u32", "offsetOf": "uvDirectory" },
      { "name": "triangleStreamOffset",       "type": "u32", "offsetOf": "triangles" },
      { "name": "tangentFrameArrayOffset",    "type": "u32", "offsetOf": "tangentFrames" }
    ] }
    // CLodMeshletDescriptor and CLodMeshletUvDescriptor likewise. A packed word is a u32 with parts:
    // { "name": "triangleCountAndRefinedGroup", "type": "u32", "bits": [
    //     { "name": "triangleCount", "width": 16 },
    //     { "name": "refinedGroup",  "width": 16, "bias": 1, "none": -1, "onOverflow": "error" } ] }
  },

  // The list order is the file order. An absent section's header offset is 0.
  "page": { "kind": "triangle", "header": "CLodPageHeader", "sections": [
    { "name": "descriptors", "align": 4, "record": "CLodMeshletDescriptor" },
    // hostWords, uvDescriptors, positions, normals, tangentFrames, colors, joints, weights ...
    { "name": "uvDirectory", "align": 4, "record": "u32", "count": "uvSetCount", "when": "uvSetCount > 0" },
    { "name": "uvBits", "align": 4, "perSet": "uvSetCount", "offsetIn": "uvDirectory", "when": "uvSetCount > 0",
      "bitstream": {
        "slice":   { "per": "meshlet", "firstBit": "uvDescriptor.uvBitOffset", "count": "meshlet.vertexCount" },
        "element": [ { "name": "u", "width": "uvDescriptor.bitsU" }, { "name": "v", "width": "uvDescriptor.bitsV" } ],
        "maxWidth": 32, "padEnd": 4 },
      "hlsl": [ "single", "pairLoad3" ] },
    // bones ...
    { "name": "triangles", "align": 4,
      "bytes": { "slice": { "per": "meshlet", "firstByte": "meshlet.triangleByteOffset", "count": "meshlet.triangleCount" },
                 "element": [ "u8", "u8", "u8" ], "lessThan": "meshlet.vertexCount" },
      "hlsl": [ "single", "load2", "wave32" ] }
  ] }
}
```

The conditions and counts are a tiny fixed grammar: a field name, a comparison with a number, or an attribute bit. It should not grow into an expression language.

### 5.2 Generated C++ writer

One planner replaces the layout copies in sizing, group pages, repacking and `ComputePageBlobSize`.

```cpp
struct TrianglePageCounts { uint32_t meshlets, vertices, triangles, bones, uvSetCount, attributeMask;
                            std::span<const uint64_t> uvBitsPerSet; };
struct TrianglePagePlan   { CLodPageHeader header; std::vector<uint32_t> uvSetOffsets; uint32_t totalBytes; };

// The only place that knows section order, presence and alignment. Fails when over CLOD_PAGE_SIZE.
std::expected<TrianglePagePlan, FormatError> PlanTrianglePage(const TrianglePageCounts&);

class TrianglePageWriter {
public:
    TrianglePageWriter(const TrianglePagePlan&, std::span<std::byte> page);
    std::expected<void, FormatError> Descriptor(uint32_t meshlet, const CLodMeshletDescriptor&);
    void Triangles(uint32_t firstByte, std::span<const uint8_t> indices);
    void UvBits(uint32_t set, uint64_t& bitCursor, uint32_t u, uint32_t bitsU, uint32_t v, uint32_t bitsV);
    std::expected<void, FormatError> Finish();   // every section filled to its planned size
};

// Packed words can only be made through checked functions. This would have caught B1.
std::expected<uint32_t, FormatError> PackTriangleCountAndRefinedGroup(uint32_t triangleCount, int32_t refinedGroup);
```

Quantisation stays in `ClusterLODClustering.cpp`; it passes finished integers.

### 5.3 Generated C++ reader and validator

```cpp
class TrianglePageView {
public:
    // Checks magic, position format, unknown attribute bits, the range and alignment of every present section,
    // every meshlet's slice of every stream (including UV widths and bones), and triangle index < vertex count.
    static std::expected<TrianglePageView, FormatError> Parse(std::span<const std::byte> page);
    const CLodPageHeader& Header() const;
    CLodMeshletDescriptor Descriptor(uint32_t meshlet) const;
    std::array<uint8_t, 3> Triangle(const CLodMeshletDescriptor&, uint32_t triangle) const;
    std::array<uint32_t, 2> UvBits(const CLodMeshletUvDescriptor&, uint32_t set, uint32_t vertex) const;
    // Also colours, tangent frames, joints, weights and bones, which have no C++ accessor today.
};
```

`CLodPageDecoder` keeps its public interface and wraps this, so its users do not change.

### 5.4 Generated HLSL

```hlsl
// Generated from clod_page.format.json. Do not edit.
#define CLOD_PAGE_LAYOUT_HASH_LO 0x........u
#define CLOD_PAGE_LAYOUT_HASH_HI 0x........u
#define CLOD_PAGE_HEADER_TRIANGLE_STREAM_OFFSET_BYTE_OFFSET 56u

CLodPageHeader CLodPageHeader_Load(ByteAddressBuffer slab, uint page)       // four Load4, as LoadPageHeader does now
{
    const uint4 d0 = slab.Load4(page + 0u);
    const uint4 d1 = slab.Load4(page + 16u);
    // ...
}

uint3 CLodTriangles_Load(ByteAddressBuffer slab, uint stream, uint i);       // body of CLodDecodeTriangle
uint3 CLodTriangles_LoadCompact(ByteAddressBuffer slab, uint stream, uint i);// Load2 form
uint3 CLodTriangles_LoadWave32(ByteAddressBuffer slab, uint stream, uint blockBase, uint lane); // compute only

uint2 CLodUvBits_LoadPair3(ByteAddressBuffer slab, uint firstBit, uint bitsU, uint bitsV, uint vertex)
{
    const uint startBit  = firstBit + vertex * (bitsU + bitsV);
    const uint bitOffset = startBit & 31u;
    const uint3 words    = slab.Load3((startBit >> 5u) * 4u);
    const uint second    = bitOffset + bitsU;
    const bool inFirst   = second < 32u;
    return uint2(ExtractBits32FromPair(words.x, words.y, bitOffset, bitsU),
                 ExtractBits32FromPair(inFirst ? words.x : words.y, inFirst ? words.y : words.z, second & 31u, bitsV));
}
```

The bodies are today's functions, moved into generator templates. Decoding to floats (`uvMin + encoded * uvScale`, octahedral normals) can stay in hand-written HLSL, or move to one plain shared file.

### 5.5 Identity

- The generator normalises the parsed schema (no comments, documentation or list of HLSL forms) and hashes it: the **layout hash**.
- `ComputeBuildConfigHash` takes the layout hash in place of its anonymous format numbers. The page size and all limits are in it automatically.
- `kBuilderRevision` stays for changes that write different values into the same layout. Better, add a source fingerprint of the builder files, as the other caches have. The script lives in BasicRenderer, so it would have to move into the module or a shared one. Its price: any edit to a listed file makes the next run cold.
- The host compares the staged shader header's hash with the compiled one at start-up. That catches a stale shader folder.
- A page only needs its magic. The container header can carry the hash at its next version.

### 5.6 Build

```text
format/clod_page.format.json          source
tools/CLodFormatGen/                  C++ generator, EXCLUDE_FROM_ALL, needs nlohmann_json
include/CLod/Generated/ClodPageFormat.h           checked in
src/Generated/ClodPageFormat.cpp                  checked in
shaders/include/generated/clodPageFormat.hlsli    checked in, staged like the other includes
docs/clod_page_format_reference.md                checked in, optional
ctest CLodFormatGenCheck              runs the generator with --check
```

A developer changes the schema and builds the `CLodFormatRegenerate` target. A normal build never runs the generator. If the owner prefers outputs that are not checked in, the `br_generate_header` pattern works, at the cost of every consumer building the tool first.

## 6. Stages

Each stage can be committed on its own. File counts are rough.

| Stage | Content | Files | Risk | Proof |
|---|---|---|---|---|
| **0. Fix and pin** | Fix the bugs that do not touch bytes (B1 as an error, B5, B6, B8, B9, B10). Remove false constants and comments. Add missing accessors to the C++ reader. Add golden pages and a page dump tool | 10-12 | Low | Tests; cache tree unchanged for valid meshes |
| **1. Schema and generator** | Triangle and voxel pages. Generated files exist beside the manual code | 8-10 new | Low | Static assertions on every offset and size; new and old readers agree on every page of a full cache |
| **2. C++ readers** | `CLodPageDecoder` wraps the view; the hand decoders, NIF and USD checks, and tests move to it | 10-12 | Low to medium: stricter checks may reject pages accepted now | Every cached page parses; analysis outputs equal |
| **3. C++ writers** | Planner in sizing, clustering, packing and voxel packing. Delete the copies. Patching goes through a generated setter | 6-7 | **Medium to high**: the binning depends on sizes | Two full builds from the same input: whole trees byte-identical |
| **4. HLSL** | One family at a time: header and descriptors, triangles, UVs, vertex attributes, voxels. Then delete the mirrors and literals | 15-20 shaders | **High for performance** | Compare DXIL for every variant, and SPIR-V where built. Where it differs, read the difference and time the pass |
| **5. Identity** | Layout hash into the build configuration hash; start-up check | 3-4 | Low, but **every CLod cache rebuilds once** | A schema edit misses the cache; a comment edit does not |
| **6. Format changes** | Remove the dead quantisation words, give reserved fields real names, fix B2 and B3, and so on | per change | Per change | Normal quality and performance gates |
| **7. Metadata (optional)** | Same generator for `.clodmeta`, container and micromap headers. Replace the NIF loader's second serializer with a call into the module (B4) | 6-8 | Medium | Round trip; tree identical before any change |

Notes on the proofs:

- First run the **unchanged** builder twice and compare. If the trees differ, page order is not deterministic, and the comparison must be per page, by content.
- Compare DXIL without debug information and source names, because file names change.
- Changing an included file recompiles its shaders even when the DXIL comes out equal, so expect one shader recompile per step of stage 4.
- B2 and B3 change bytes, so they belong in stage 6. If they must be fixed sooner, do it as separate commits before stage 1.
- The NIF payload cache embeds this data and has its own version. Stage 7 must bump it.

### What the schema should not cover

- Clustering, simplification, binning, page-fill targets, or the choice of bit widths.
- UV remap and normal spread **evaluation**. Their block headers can be described; the grid arithmetic should stay as code. I would leave their contents out until stages 1-5 are done.
- GPU-only queues, root constants and streaming state: never stored, and the shared-header approach suits them.
- Opacity micromap data, whose bit layout the graphics API defines.
- The cache pack, which is a generic archive.
- Migration of old caches.

## 7. Questions for the owner

1. Is JSON with comments acceptable, or do you want YAML and one extra maintainer dependency?
2. Checked-in generated files (recommended), or generated in every build?
3. Will consumers read pages in **their own** shaders or tools? If so, the generated names become a public interface and need a compatibility promise.
4. Must a cache built by one release load in the next, or is "rebuild on any change" still acceptable with outside consumers?
5. Should B2 and B3 be fixed now, with a one-time cache rebuild, or wait for the first format change?
6. Do you need meshes with more than 65,534 groups? If so, the refined group needs more bits in stage 6. Otherwise a build error is enough.

## 8. Not checked

- Nothing was built or run. No bug was reproduced, no cache page was decoded, no DXIL was compared.
- Whether two builds of the same mesh are byte-identical today.
- Whether real content reaches B1, B3 or B4, and whether pages without normals exist.
- How often real normals fall near the B2 threshold.
- Whether equal-sized rebuilt containers occur in practice (B7).
- Whether the module's shaders all compile to SPIR-V today.
- FlatBuffers and Cap'n Proto statements are from general knowledge. The Kaitai, bitproto and Slang statements come from search summaries of the pages below, not a full reading.

## Sources

1. [Kaitai Struct serialization guide](https://doc.kaitai.io/serialization.html)
2. [Kaitai Struct 0.11 release notes](https://kaitai.io/news/2025/09/07/kaitai-struct-v0.11-released.html)
3. [bitproto documentation](https://bitproto.readthedocs.io/)
4. [Slang reflection guide (mirror)](https://shader-slanggithubio-aidanfnv-wip.readthedocs.io/en/latest/external/slang/docs/user-guide/09-reflection.html)
