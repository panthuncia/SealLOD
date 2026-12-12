#pragma once

// The canonical surface: the per-pixel targets material evaluation and surface contributors write and the closure lighting
// reads (BasicRenderer docs/material/Materials_Module_Plan.md ยง3.1, stage 4).
//
// Two groups of planes:
//   - V1, the SARP canonical surface contract (SARP include/SARP/RenderModule/Surface.h): base colour, normal/roughness, F0/AO,
//     emissive, motion, device depth, identity, the two payloads and the per-pixel records. Their names are SARP's
//     ("sarp.surface.*") and never change (MM8). Layout 7 retired the payloads as coat storage: they stay in the contract,
//     created, but nothing in the module writes or reads them.
//   - The module's private planes (layout 7, docs/material/Materials_Storage_Layout.md): the header ("br.surface.slab-header",
//     a name the capture tools key raw files on), the record offset of a complex pixel and the per-frame record pool with its
//     allocation cursor.
//
// Writers, in frame order: material evaluation (canonicalSurface.hlsl, terrain region evaluation), then surface contributors
// (MaterialsWriteSurface through the materials.surface.write interface: SARP grass, hair). The lighting passes read the
// surface after the last of them.

#include <ORGModuleServices/Modules/ShaderInterfaceService.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace org {
class Resource;
}

namespace materials::surface {

// The resource names (the host's resource registry keys; shaders name them through the host's token map).
inline constexpr std::string_view BaseColorOpacity = "sarp.surface.base-color-opacity";
inline constexpr std::string_view NormalRoughness = "sarp.surface.normal-roughness";
inline constexpr std::string_view SpecularAo = "sarp.surface.specular-ao";
inline constexpr std::string_view Emissive = "sarp.surface.emissive";
inline constexpr std::string_view Motion = "sarp.surface.motion";
inline constexpr std::string_view DeviceDepth = "sarp.surface.device-depth";
inline constexpr std::string_view Identity = "sarp.surface.identity";
inline constexpr std::string_view Records = "sarp.surface.records";
inline constexpr std::string_view SlabHeader = "br.surface.slab-header";
// Layout 7's record storage: a complex pixel's record offset (R32_UInt), the per-frame pool of record words and the pool's
// allocation cursor (word 0; material evaluation's Reset stage clears it).
inline constexpr std::string_view RecordOffset = "materials.surface.record-offset";
inline constexpr std::string_view RecordPool = "materials.surface.record-pool";
inline constexpr std::string_view RecordCursor = "materials.surface.record-cursor";

// SARPSurfaceRecordV1's size: the records buffer is one 32-byte record per pixel.
inline constexpr uint32_t kRecordStride = 32u;
// The record pool is content-sized (Materials_Program_Bins.md ง4): the host owns it and the cursor as persistent buffers, not
// frame targets, and grows the pool from the words frames asked for (cursor word 0 after the frame: every bin's and every
// wave's records, whether they fit or not). A simple pixel takes no pool word, so a frame of simple pixels leaves the pool at
// its initial size. Records that do not fit are stored as their simple projection until the pool has grown.
//   - kRecordPoolInitialWords: the pool's size before any frame asked for more.
//   - RecordPoolWordsFor(demand): the size the host grows to for a demand above the current size (half again, so a scene
//     that grows slowly does not grow the pool every frame), in whole 64 KiB steps.
inline constexpr uint32_t kRecordPoolInitialWords = 16384u; // 64 KiB
inline constexpr uint32_t RecordPoolWordsFor(uint64_t demand) {
    const uint64_t grown = demand + demand / 2u;
    const uint64_t step = 16384u;
    const uint64_t words = ((grown + step - 1u) / step) * step;
    return words > 0xFFFFFFFFull ? 0xFFFFFFFFu : static_cast<uint32_t>(words < kRecordPoolInitialWords ? kRecordPoolInitialWords : words);
}
// The cursor: word 0 the allocation cursor (Reset clears it; the classification scan moves it past the program bins' records),
// word 1 where the bins' records start this frame.
inline constexpr uint32_t kRecordCursorWords = 4u;

enum class Format : uint32_t {
    R8G8B8A8_UNorm,
    R16G16B16A16_Float,
    R16G16_Float,
    R32_Float,
    R32_UInt,
    R32G32_UInt,
    R32G32B32A32_UInt,
    Structured, // SARPSurfaceRecordV1 per pixel
    PoolWords,  // uint words, content-sized (the host's: CreateTargets does not make it)
    Counter,    // uint, kRecordCursorWords (the host's: CreateTargets does not make it)
};

enum class Group : uint32_t {
    V1,   // SARP's contract
    Slab, // the materials module's private planes
};

// Who touches a plane, as flags.
enum Use : uint32_t {
    kEvaluationWrite = 1u << 0,  // material evaluation and terrain region evaluation write it (unordered access)
    kContributorWrite = 1u << 1, // MaterialsWriteSurface writes it (the materials.surface.write interface)
    kLightingRead = 1u << 2,     // the closure lighting reads it (the deferred, IBL and stochastic hosts' surface loads)
};

struct Target {
    std::string_view name;
    std::string_view debugName;
    Format format = Format::R8G8B8A8_UNorm;
    Group group = Group::V1;
    uint32_t uses = 0; // Use flags
    // The plane's last segment in the materials module's export names (ExportName): "BaseColorOpacity".
    std::string_view exportPlane;
};

// Every surface plane, the records buffer last.
std::span<const Target> Targets();

// The names of the planes whose uses include every flag in `uses`, in Targets() order.
std::vector<std::string_view> TargetNames(uint32_t uses);

// The materials module's export name of a plane for one classification instance (materials::Module, MaterialsModule.h): the
// primary classification's planes are "Materials::Surface::<plane>", another's "Materials::<classification>::Surface::<plane>".
// A host binds them to its own names (BasicRenderer: the names above, and its hit surface's).
std::string ExportName(std::string_view classification, bool primary, const Target& target);
// Whether the module makes the plane per build at the render extent (a Frame export): every plane but the record pool and
// its cursor, which are content-sized.
inline bool IsFrameTarget(const Target& target) { return target.format != Format::PoolWords && target.format != Format::Counter; }

// Creates every plane at width x height (render resolution) and the records buffer, unmaterialized and aliasable, and hands each
// to `sink` under its name. The host registers them with its graph (they are frame resources: recreated on a resize). The record
// pool and its cursor are not among them: the host keeps them across frames and sizes the pool from content (above).
using ResourceSink = std::function<void(std::string_view name, std::shared_ptr<org::Resource> resource)>;
void CreateTargets(uint32_t width, uint32_t height, const ResourceSink& sink);

// The surface contributor interface: what a pass outside material evaluation declares to write the surface through
// MaterialsWriteSurface (the V1 targets less the payloads, the identity, the records and the slab header; a contributor's pixel
// is simple or domain, so it has no record). kWriteInclude defines MaterialsWriteSurface; the host implements its
// MaterialsHostSurfaceWriteTargets (surfaceTargets.hlsli).
inline constexpr std::string_view kWriteInterface = "materials.surface.write";
inline constexpr std::string_view kWriteInclude = "MaterialsShaders/include/materialSurfaceWrite.hlsli";
std::vector<org::modules::ShaderInterfaceResource> WriteInterfaceResources();

// Registers materials.surface.write (kWriteInclude).
void RegisterShaderInterfaces(org::modules::IShaderInterfaceService& service);

} // namespace materials::surface
