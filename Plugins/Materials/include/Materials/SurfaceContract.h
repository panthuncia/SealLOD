#pragma once

// The canonical surface: the per-pixel targets material evaluation and surface contributors write and the closure lighting
// reads (BasicRenderer docs/material/Materials_Module_Plan.md §3.1, stage 4).
//
// Two groups of planes:
//   - V1, the SARP canonical surface contract (SARP include/SARP/RenderModule/Surface.h): base colour, normal/roughness, F0/AO,
//     emissive, motion, device depth, identity, the two payloads and the per-pixel records. Their names are SARP's
//     ("sarp.surface.*") and never change (MM8).
//   - The slab planes, private to the materials module: the header (slabStorage.hlsli) and the fuzz and glint records. Their names
//     ("br.surface.slab-*") stay as they are because the capture tools key raw files on them (MM8).
//
// Writers, in frame order: material evaluation (canonicalSurface.hlsl, terrain region evaluation), then surface contributors
// (MaterialsWriteSurface through the materials.surface.write interface: SARP grass, hair). The lighting passes read the
// surface after the last of them.

#include <ORGModuleServices/Modules/ShaderInterfaceService.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <span>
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
inline constexpr std::string_view Payload0 = "sarp.surface.payload0";
inline constexpr std::string_view Payload1 = "sarp.surface.payload1";
inline constexpr std::string_view Records = "sarp.surface.records";
inline constexpr std::string_view SlabHeader = "br.surface.slab-header";
inline constexpr std::string_view SlabFuzz = "br.surface.slab-fuzz";
inline constexpr std::string_view SlabGlint = "br.surface.slab-glint";
// Closure 0's registered kind record (layout 6, P5b.5): the module's own plane, where the header's extension kind is set.
inline constexpr std::string_view SlabExt = "materials.surface.slab-ext";

// SARPSurfaceRecordV1's size: the records buffer is one 32-byte record per pixel.
inline constexpr uint32_t kRecordStride = 32u;

enum class Format : uint32_t { R8G8B8A8_UNorm, R16G16B16A16_Float, R16G16_Float, R32_Float, R32_UInt, R32G32_UInt, R32G32B32A32_UInt, Structured };

enum class Group : uint32_t {
    V1,   // SARP's contract
    Slab, // the materials module's private planes
};

// Who touches a plane, as flags.
enum Use : uint32_t {
    kEvaluationWrite = 1u << 0,  // material evaluation and terrain region evaluation write it (unordered access)
    kContributorWrite = 1u << 1, // MaterialsWriteSurface writes it (the materials.surface.write interface)
    kLightingRead = 1u << 2,     // the closure lighting reads it (LoadSlabLightingSurface and the deferred/IBL/stochastic hosts)
};

struct Target {
    std::string_view name;
    std::string_view debugName;
    Format format = Format::R8G8B8A8_UNorm;
    Group group = Group::V1;
    uint32_t uses = 0; // Use flags
};

// Every surface plane, the records buffer last.
std::span<const Target> Targets();

// The names of the planes whose uses include every flag in `uses`, in Targets() order.
std::vector<std::string_view> TargetNames(uint32_t uses);

// Creates every plane at width x height (render resolution) and the records buffer, unmaterialized and aliasable, and hands each
// to `sink` under its name. The host registers them with its graph (they are frame resources: recreated on a resize).
using ResourceSink = std::function<void(std::string_view name, std::shared_ptr<org::Resource> resource)>;
void CreateTargets(uint32_t width, uint32_t height, const ResourceSink& sink);

// The surface contributor interface: what a pass outside material evaluation declares to write the surface through
// MaterialsWriteSurface (the V1 targets less the payloads, the identity, the records and the slab header).
inline constexpr std::string_view kWriteInterface = "materials.surface.write";
std::vector<org::modules::ShaderInterfaceResource> WriteInterfaceResources();

// Registers materials.surface.write. `include` is the path under a registered shader prefix that defines MaterialsWriteSurface
// (the host's adapter until the material inputs move into the module).
void RegisterShaderInterfaces(org::modules::IShaderInterfaceService& service, std::string_view include);

} // namespace materials::surface
