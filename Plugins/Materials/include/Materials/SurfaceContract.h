#pragma once

// The canonical surface: the per-pixel targets material evaluation and surface contributors write and the closure lighting
// reads (BasicRenderer docs/material/Materials_Module_Plan.md §3.1, stage 4).
//
// Two groups of planes:
//   - V1, the guide planes every lighting host reads: base colour, normal/roughness, F0/AO, emissive, motion, device depth, and
//     the host's identity planes (Identity, R32G32_UInt, and Records, ModuleOptions::surfaceRecordStride bytes a pixel). The
//     module makes the identity planes but never writes or reads them: the host's identity hook does (OD22,
//     surfaceTargets.hlsli's MATERIALS_HOST_SURFACE_IDENTITY), and a host without one leaves them unwritten.
//   - The module's private planes (layout 7, docs/material/Materials_Storage_Layout.md): the header, the record offset of a
//     complex pixel and the per-frame record pool with its allocation cursor.
//
// The module names every plane by its export name (ExportName, "Materials::Surface::<plane>" for the primary classification) and
// its shaders read it by a classification-neutral slot (SlotName, "Materials::Slot::<plane>"), which each pass maps to its own
// classification's plane. The host's resource names are the host's: it binds the exports to them (org::ModuleBindings), maps them
// in the evaluation passes it builds (evaluation::Options::resourceName) and passes its naming (HostNaming) to the helpers below
// that name host resources. No naming is process-wide: two hosts (BasicRenderer and another renderer linking the module) name
// their surfaces each their own.
//
// Writers, in frame order: material evaluation (materialEvaluate.hlsl's compiled programs), then surface contributors
// (MaterialsWriteSurface through the materials.surface.write interface). The lighting passes read the surface after the last of
// them.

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

// The planes, by their last export-name segment (Target::exportPlane).
namespace plane {
inline constexpr std::string_view BaseColorOpacity = "BaseColorOpacity";
inline constexpr std::string_view NormalRoughness = "NormalRoughness";
inline constexpr std::string_view SpecularAo = "SpecularAo";
inline constexpr std::string_view Emissive = "Emissive";
inline constexpr std::string_view Motion = "Motion";
inline constexpr std::string_view DeviceDepth = "DeviceDepth";
inline constexpr std::string_view Identity = "Identity";
inline constexpr std::string_view SlabHeader = "SlabHeader";
// Layout 7's record storage: a complex pixel's record offset (R32_UInt), the per-frame pool of record words and the pool's
// allocation cursor (word 0; material evaluation's Reset stage clears it).
inline constexpr std::string_view RecordOffset = "RecordOffset";
inline constexpr std::string_view RecordPool = "RecordPool";
inline constexpr std::string_view RecordCursor = "RecordCursor";
inline constexpr std::string_view Records = "Records";
} // namespace plane

// The record pool is content-sized (Materials_Program_Bins.md §4): the host owns it and the cursor as persistent buffers, not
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
    Structured, // the host's identity record per pixel (ModuleOptions::surfaceRecordStride bytes)
    PoolWords,  // uint words, content-sized (the host's: CreateTargets does not make it)
    Counter,    // uint, kRecordCursorWords (the host's: CreateTargets does not make it)
};

enum class Group : uint32_t {
    V1,   // the guide planes and the host's identity planes
    Slab, // the materials module's private planes
};

// Who touches a plane, as flags.
enum Use : uint32_t {
    kEvaluationWrite = 1u << 0,  // material evaluation writes it (unordered access)
    kContributorWrite = 1u << 1, // MaterialsWriteSurface writes it (the materials.surface.write interface)
    kLightingRead = 1u << 2,     // the closure lighting reads it (the deferred, IBL and stochastic hosts' surface loads)
    kContributorRecordWrite = 1u << 3, // MaterialsWriteSurfaceForm stores a record through it (materials.surface.write.records)
};

struct Target {
    std::string_view debugName;
    Format format = Format::R8G8B8A8_UNorm;
    Group group = Group::V1;
    uint32_t uses = 0; // Use flags
    // The plane's last segment in the materials module's export names (ExportName): "BaseColorOpacity" (plane::*).
    std::string_view exportPlane;
};

// Every surface plane, the records buffer last.
std::span<const Target> Targets();
// The plane named `exportPlane` (plane::*); throws for another name.
const Target& TargetOf(std::string_view exportPlane);

// The materials module's export name of a plane for one classification instance (materials::Module, MaterialsModule.h): the
// primary classification's planes are "Materials::Surface::<plane>", another's "Materials::<classification>::Surface::<plane>".
// The record pool and cursor are one per module, the primary's names. A host binds them to its own names.
std::string ExportName(std::string_view classification, bool primary, const Target& target);
// The primary classification's export name of a plane (plane::*).
std::string ExportName(std::string_view exportPlane);
// The shader slot a plane is read by in the module's shaders, whichever classification a pass serves: "Materials::Slot::<plane>"
// (surfaceTargets.hlsli). Every pass that runs them declares its classification's resource for the plane and names it under the
// slot (org::PassBuilder::NameUse; evaluation::Pass does this). No slot is an export, so no binding answers to one.
std::string SlotName(const Target& target);
inline constexpr std::string_view kSlotPrefix = "Materials::Slot::";
// Whether the module makes the plane per build at the render extent (a Frame export): every plane but the record pool and
// its cursor, which are content-sized.
inline bool IsFrameTarget(const Target& target) { return target.format != Format::PoolWords && target.format != Format::Counter; }

// A host's resource name for each plane of its primary surface, for the helpers that name host resources rather than the
// module's exports (TargetNames, WriteInterfaceResources, RegisterShaderInterfaces, DeclareClosureLighting). Each call takes the
// naming of the host (or pass) it serves; an empty naming names a plane by its primary export name (a host that binds the
// exports under the module's own names). Materials_Cutover.md W13.
using HostNaming = std::function<std::string(const Target&)>;
std::string HostName(const Target& target, const HostNaming& naming);

// The host names (HostName) of the planes whose uses include every flag in `uses`, in Targets() order.
std::vector<std::string> TargetNames(uint32_t uses, const HostNaming& naming);

// Creates every plane at width x height (render resolution) and the records buffer (`recordStride` bytes a pixel),
// unmaterialized and aliasable, and hands each to `sink`. The module provides them as its surface exports (frame resources:
// recreated on a resize). The record pool and its cursor are not among them: the host keeps them across frames and sizes the
// pool from content (above).
using ResourceSink = std::function<void(const Target& target, std::shared_ptr<org::Resource> resource)>;
void CreateTargets(uint32_t width, uint32_t height, uint32_t recordStride, const ResourceSink& sink);
// One of them. Throws for a plane that CreateTargets does not make (IsFrameTarget).
std::shared_ptr<org::Resource> CreateTarget(const Target& target, uint32_t width, uint32_t height, uint32_t recordStride);

// The surface contributor interface: what a pass outside material evaluation declares to write the surface through
// MaterialsWriteSurface (the V1 targets, the identity planes and the slab header: a simple or domain pixel, no record).
// kWriteInclude defines MaterialsWriteSurface; the host implements its MaterialsHostSurfaceWriteTargets (surfaceTargets.hlsli).
// The resources carry the host names (HostName under `naming`).
inline constexpr std::string_view kWriteInterface = "materials.surface.write";
inline constexpr std::string_view kWriteInclude = "MaterialsShaders/include/materialSurfaceWrite.hlsli";
std::vector<org::modules::ShaderInterfaceResource> WriteInterfaceResources(const HostNaming& naming);

// A contributor's full surface (OP8.4; Materials/ContributorProgram.h): a pass whose program may give a complex pixel declares
// this beside kWriteInterface and stores the kernel's fitted form with a record from the pool's tail (MaterialsWriteSurfaceForm,
// kRecordWriteInclude): the record offset target, the record pool and its cursor. The host implements
// MaterialsHostSurfaceRecordTargets (MaterialsHost/materials_surface_records.hlsli). A pass that declares it runs after the
// frame's classification (which resets the cursor) and before the closure lighting reads the surface.
inline constexpr std::string_view kRecordWriteInterface = "materials.surface.write.records";
inline constexpr std::string_view kRecordWriteInclude = "MaterialsShaders/include/materialSurfaceWriteForm.hlsli";
std::vector<org::modules::ShaderInterfaceResource> RecordWriteInterfaceResources(const HostNaming& naming);

// Registers materials.surface.write (kWriteInclude) and materials.surface.write.records (kRecordWriteInclude) with the host's
// service, their resources under the host's naming.
void RegisterShaderInterfaces(org::modules::IShaderInterfaceService& service, const HostNaming& naming);

} // namespace materials::surface
