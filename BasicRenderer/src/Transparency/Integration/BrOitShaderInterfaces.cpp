#include "Transparency/Integration/BrOitShaderInterfaces.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>

#include <ORGModuleServices/Modules/ShaderInterfaceService.h>

#include "BuiltinResources.h"
#include "Resources/GloballyIndexedResource.h"
#include "BasicRenderer/Extensions/Transparency/OitShaderInterfaces.h"

namespace br::render {

	namespace {
		using org::modules::ShaderInterface;
		using org::modules::ShaderInterfaceAccess;
		using org::modules::ShaderInterfaceResource;

		ShaderInterfaceResource Srv(std::string_view name) { return { .name = std::string(name), .access = ShaderInterfaceAccess::ShaderResource }; }
	} // namespace

	// What BR's lightFragmentColor reads (lights and their grid, the environment, the OpenPBR energy tables, blue noise), in the
	// order CLod's passes declared these by name before the interface existed, with the same access: whole resources, the
	// default view, except the OpenPBR dielectric energy table, a texture array the lighting samples through a full array view.
	// Not listed, because the passes already declare them under their own contracts: the frame constants and cameras (the
	// context and camera CLod passes in), the virtual shadow map (CLodVsm, when shadows are on) and the debug target.
	void RegisterBrOitShaderInterfaces(org::modules::IShaderInterfaceService& service)
	{
		ShaderInterface shading;
		shading.id = std::string(oit::kShaderInterfaceShading);
		shading.include = "host/oit_shading.hlsli";
		shading.resources = {
			Srv(Builtin::Light::BufferGroup),
			Srv(Builtin::Environment::PrefilteredCubemapsGroup),
			Srv(Builtin::Environment::InfoBuffer),
			Srv(Builtin::Light::ActiveLightIndices),
			Srv(Builtin::Light::InfoBuffer),
			Srv(Builtin::Light::DirectionalLightCascadeBuffer),
			Srv(Builtin::Light::GridCells),
			Srv(Builtin::Light::GridIndices),
			Srv(Builtin::OpenPBR::FuzzLTC),
			Srv(Builtin::OpenPBR::IdealMetalEnergyComplement),
			Srv(Builtin::OpenPBR::IdealMetalAverageEnergyComplement),
			Srv(Builtin::OpenPBR::OpaqueDielectricAverageEnergyComplement),
			Srv(Builtin::Noise::BlueNoise2D),
		};
		ShaderInterfaceResource dielectricEnergy = Srv(Builtin::OpenPBR::OpaqueDielectricEnergyComplement);
		dielectricEnergy.viewType = static_cast<uint32_t>(org::SRVViewType::Texture2DArrayFull);
		shading.resources.push_back(std::move(dielectricEnergy));
		service.RegisterInterface(std::move(shading));
	}

} // namespace br::render
