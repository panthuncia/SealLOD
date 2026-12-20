#pragma once

// Kind registration (P5b.5, OP8.1; BasicRenderer's docs/material/Materials_Module_Plan.md stage 11): a module outside the
// materials module adds closure kinds (with their cover role) and closure extensions. A kind is a SlabCore model
// (SlabCore/SlabKinds.h ClosureKindModel or ExtensionKindModel, ids 16-31) and an HLSL struct implementing the matching
// interface in a file under the module's own shader prefix. Register before the host compiles its first shader; the host then
// closes registration and points kKindsShaderPrefix at the registered kinds' dispatch (WriteRegisteredKindsHlsl), so every
// slab consumer (deferred, stochastic, path tracing, forward) dispatches to them without being edited.
//
// Storage (layout 9, SlabCore/SlabRecord.h): a registered closure kind is a base Slab payload and its record (16 or 32 bytes);
// a registered extension is its kind id in the record's extension table and its payload (16 or 32 bytes). A cover is a
// closure kind's role (ClosureKindModel::CoverModel), registered with its closure kind; there is no standalone cover kind.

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
// An extension's node definition is registered with it (SlabCore MaterialGraph.h RegisteredExtensionSchema: br_ext_<name>, an
// operator on a surface with the model's ParameterInputs). Throws as slab::RegisterExtensionKind does, and
// std::invalid_argument when a different schema is already registered for its node.
void RegisterExtensionKind(const slab::ExtensionKindModel& kind, KindShaderRoot root);

// The module's glTF extension kinds (OP9.5b; SlabCore SlabKinds.h): THIN_FILM (Fresnel, KHR_materials_iridescence) and
// ANISOTROPY (Frame, KHR_materials_anisotropy), with their br_ext_thin_film and br_ext_anisotropy nodes. Opt-in, as any
// registered kind: a host that registers them compiles the Fresnel and Frame lighting dispatch into every slab-lighting shader
// (and a second extension slot), one that does not keeps its shaders as they were and the glTF importer keeps those
// materials' base. Idempotent; before the host closes registration.
void RegisterGltfExtensionKinds();
// The module's built-in extension kinds (OP10 Q2): the two glTF ones, F82 (Fresnel, OP10.2: OpenPBR's F82-tint with Hoffman
// 2023's exponent, node br_ext_f82), INTERIOR (Interior, OP10.4: the medium beneath a closure, node br_ext_interior) and
// DIFFUSE_TRANSMISSION (Interior, OP10.5: thin-walled Lambert transmission, node br_ext_diffuse_transmission) and SUBSURFACE
// (Interior, OP10.6: a volumetric subsurface, OpenPBR's parameters converted, node br_ext_subsurface) and SPECULAR_TRANSMISSION
// (Interior, OP10.9: dielectric transmission through the specular interface, node br_ext_specular_transmission).
// materials::RegisterShaderRoots registers them for every host. Idempotent; before the host closes registration.
void RegisterBuiltInExtensionKinds();
// THIN_MEDIUM (D139, pre-OP11): the thin scattering medium, a closure kind with its own cover role (SlabCore SlabThinMedium.h
// ThinMediumKind, id 19; node br_thin_medium: br_slab's base inputs, then albedo, thickness and mean_free_path). Opt-in, as any
// registered closure kind: a host that registers it compiles the registered closure kinds' dispatch, with a cover role, into
// every slab consumer; one that does not keeps its shaders as they were. Its table rides in the dielectric albedo texture
// (LookupTables), registered or not. Idempotent; before the host closes registration.
void RegisterThinMediumKind();
// Whether THIN_FILM and ANISOTROPY are registered.
bool GltfExtensionKindsRegistered();

// The shader roots registered with kinds, in registration order (one per distinct prefix).
std::vector<KindShaderRoot> RegisteredKindShaderRoots();

// Writes the registered kinds' dispatch (SlabCore's GenerateRegisteredKindsHlsl) to directory/kRegisteredKindsFile when it
// differs from what is there, creating the folder. Returns false when it cannot write it.
bool WriteRegisteredKindsHlsl(const std::filesystem::path& directory);

} // namespace materials
