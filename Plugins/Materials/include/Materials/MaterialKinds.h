#pragma once

// Kind registration (P5b.5; BasicRenderer's docs/material/Materials_Module_Plan.md stage 11): a module outside the materials
// module adds closure, cover and variant kinds. A kind is a SlabCore model (SlabCore/SlabKinds.h ClosureKindModel,
// CoverKindModel or VariantKindModel, ids 16-31) and an HLSL struct implementing the matching interface in a file under the
// module's own shader prefix. Register before the host compiles its first shader; the host then closes registration and
// points kKindsShaderPrefix at the registered kinds' dispatch (WriteRegisteredKindsHlsl), so every slab consumer (deferred,
// stochastic, path tracing, forward) dispatches to them without being edited.
//
// Storage holds registered closure kinds only, as closure 0's extension (header bits 20-24, the materials.surface.slab-ext
// plane): a material names one through its description's extension kind, with constant parameters the kind encodes into its
// 16-byte record. Registered cover and variant kinds dispatch and are tested like the built-ins, but nothing stores them yet.

#include <SlabCore/SlabKinds.h>

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace materials {

// The prefix the registered kinds' dispatch is included under (slabKinds.hlsli includes
// "MaterialsKinds/slabRegisteredKinds.hlsli"). With nothing registered it names the module's stub, which the host stages in
// MaterialsKinds/ beside the module's shader folder (materials_stage_module_shaders).
inline constexpr std::string_view kKindsShaderPrefix = "MaterialsKinds/";
inline constexpr std::string_view kRegisteredKindsFile = "slabRegisteredKinds.hlsli";

// Where a registered kind's HLSL lives: the include prefix its HlslInclude starts with and the folder that prefix names.
struct KindShaderRoot {
    std::string prefix;              // e.g. "MyModuleKinds/"
    std::filesystem::path directory; // the folder holding the files under that prefix
};

// Register a kind and the shader root its HLSL is under (an empty prefix registers none: the kind's include resolves through
// a root the host already has). Throws as SlabCore's registry does: after CloseKindRegistration, for an id outside 16-31, or a
// taken id or name. The model must outlive the process's use of the registry.
// A closure kind's node definition is registered with it (SlabCore MaterialGraph.h RegisteredKindSchema: br_slab's base inputs,
// then the model's RecordInputs), so documents and the material library build its closures through one schema. Throws
// std::invalid_argument when a different schema is already registered for its id.
void RegisterClosureKind(const slab::ClosureKindModel& kind, KindShaderRoot root);
void RegisterCoverKind(const slab::CoverKindModel& kind, KindShaderRoot root);
void RegisterVariantKind(const slab::VariantKindModel& kind, KindShaderRoot root);

// The shader roots registered with kinds, in registration order (one per distinct prefix).
std::vector<KindShaderRoot> RegisteredKindShaderRoots();

// Writes the registered kinds' dispatch (SlabCore's GenerateRegisteredKindsHlsl) to directory/kRegisteredKindsFile when it
// differs from what is there, creating the folder. Returns false when it cannot write it.
bool WriteRegisteredKindsHlsl(const std::filesystem::path& directory);

} // namespace materials
