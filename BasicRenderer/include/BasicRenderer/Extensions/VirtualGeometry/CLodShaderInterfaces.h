#pragma once

#include <cstdint>
#include <initializer_list>
#include <string_view>

namespace org { class RenderPassBuilder; }

// CLod's shader interfaces (org::modules::IShaderInterfaceService): the host material code CLod's shaders call, which the host
// implements. CLod owns the ids and versions them (a change to the functions or to what a pass expects of them is a new id).
// The host registers each id it implements with the resources its HLSL reads by name, the access each needs, and the include
// path; CLod's passes declare exactly that list (DeclareCLodShaderInterfaces), so CLod never names the host's material data.
//
// Today (contract step 1) the lists are exactly what CLod's passes declared by name before, so no declaration changes. The HLSL
// is unchanged: CLod's shaders include the host/clod_material*.hlsli paths, and some (clodResolveCommon.hlsli, utilities.hlsli,
// terrainCommon.hlsli) still read the host's buffers directly. Stage 5 moves those remaining raw reads behind these interfaces.
//
// A host that implements none of them gets no declarations for them: the passes declare nothing of the host's material data
// (logged once per id). The shaders still read the host's names, so until stage 5 such a host must name those resources
// itself; BasicRenderer always registers all of them (RegisterBrCLodShaderInterfaces).
namespace clod {

	// host/clod_material.hlsli: binning and cluster setup (ClodHostMaterialBin, ClodHostRasterBucket, ClodHostRasterMaterial,
	// the host's material row accessor). Passes that only resolve a slot to the host's material row.
	inline constexpr std::string_view kShaderInterfaceMaterial = "clod.material.v1";
	// host/clod_material_raster.hlsli: raster flags and the rasterizers' alpha tests (hardware and software raster, culling,
	// raster bucketing, Reyes classification). The alpha tests read the material row and its textures' residency and record
	// texture streaming feedback.
	inline constexpr std::string_view kShaderInterfaceMaterialRaster = "clod.material.raster.v1";
	// host/clod_material_ray.hlsli: the ray tracing any-hit alpha test, micromap identity and the alpha-test mip requests the
	// BVH build makes.
	inline constexpr std::string_view kShaderInterfaceMaterialRay = "clod.material.ray.v1";
	// host/clod_material_displacement.hlsli: Reyes geometric displacement of non-terrain patches (the displacement material and
	// the textures it samples).
	inline constexpr std::string_view kShaderInterfaceMaterialDisplacement = "clod.material.displacement.v1";
	// host/clod_material_displacement.hlsli, terrain part: terrain patches displaced from the host's terrain material (with the
	// layers' shading parameters) and its runtime virtual texture, whose page requests and statistics the displacement writes.
	// Separate from clod.material.displacement.v1 because Reyes split displaces without it; a host without terrain does not
	// register it.
	inline constexpr std::string_view kShaderInterfaceMaterialDisplacementTerrain = "clod.material.displacement.terrain.v1";
	// The host material reads CLod's resolve-side shaders make outside the files above today: clodResolveCommon.hlsli and
	// utilities.hlsli material evaluation (deep visibility resolve, Reyes split, the hardware raster's visibility output; AVBOIT
	// and voxel resolve read the same code). Stage 5 gives these an interface file and moves the reads behind it.
	inline constexpr std::string_view kShaderInterfaceMaterialResolve = "clod.material.resolve.v1";
	// The compact material evaluation rows clodResolveCommon.hlsli reads under VISUTIL_USE_COMPACT_MATERIAL_EVAL. Only the two
	// Reyes patch rasterizers declare them today, and their HLSL does not read them; kept so their declarations stay exact.
	// Stage 5 drops it or gives it a reader.
	inline constexpr std::string_view kShaderInterfaceMaterialResolveCompact = "clod.material.resolve.compact.v1";

	inline constexpr std::string_view kShaderInterfaces[] = {
		kShaderInterfaceMaterial, kShaderInterfaceMaterialRaster, kShaderInterfaceMaterialRay,
		kShaderInterfaceMaterialDisplacement, kShaderInterfaceMaterialDisplacementTerrain, kShaderInterfaceMaterialResolve,
		kShaderInterfaceMaterialResolveCompact,
	};

	// How a pass uses the interfaces it declares.
	enum class CLodShaderInterfaceUse : uint8_t {
		Full,      // every resource the host lists
		ReadsOnly, // the shader-resource and constant-buffer ones: the pass's use never writes what the interface lists
	};

	// Declares on a pass the resources the host lists for each id (through CLodShaderInterfaceService, CLodHost.h), each
	// resource once. An id the host does not implement declares nothing (logged once); the return is then false. CLod's
	// transparent passes also declare the transparency module's oit.shading.v1 (OitShaderInterfaces.h) through it.
	bool DeclareCLodShaderInterfaces(org::RenderPassBuilder& builder, std::initializer_list<std::string_view> ids,
		CLodShaderInterfaceUse use = CLodShaderInterfaceUse::Full);

} // namespace clod
