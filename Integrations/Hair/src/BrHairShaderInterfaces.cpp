#include "HairIntegration/BrHairShaderInterfaces.h"

#include "Hair/HairExtension.h"

#include <BasicRenderer/Extensions/BuiltinResources.h>
#include <BasicRenderer/Extensions/ShaderCompilationTypes.h>

#include <ORGModuleServices/Programs/ShaderIncludePrefixes.h>
#include <Resources/GloballyIndexedResource.h>

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace br::hair {

namespace {

using org::modules::ShaderInterface;
using org::modules::ShaderInterfaceAccess;
using org::modules::ShaderInterfaceResource;

ShaderInterfaceResource Resource(std::string_view name, ShaderInterfaceAccess access, bool optional = false,
    std::optional<std::pair<uint32_t, uint32_t>> mips = std::nullopt)
{
    ShaderInterfaceResource resource;
    resource.name = std::string(name);
    resource.access = access;
    resource.optional = optional;
    resource.mips = mips;
    return resource;
}

ShaderInterfaceResource Srv(std::string_view name) { return Resource(name, ShaderInterfaceAccess::ShaderResource); }
ShaderInterfaceResource OptionalSrv(std::string_view name) { return Resource(name, ShaderInterfaceAccess::ShaderResource, true); }
ShaderInterfaceResource OptionalSrvView(std::string_view name, uint32_t viewType)
{
    ShaderInterfaceResource resource = OptionalSrv(name);
    resource.viewType = viewType;
    return resource;
}
ShaderInterfaceResource Uav(std::string_view name) { return Resource(name, ShaderInterfaceAccess::UnorderedAccess); }
ShaderInterfaceResource Cbv(std::string_view name) { return Resource(name, ShaderInterfaceAccess::ConstantBuffer); }
ShaderInterfaceResource OptionalCbv(std::string_view name) { return Resource(name, ShaderInterfaceAccess::ConstantBuffer, true); }

// The linear depth map has a mip chain the renderer builds later; hair reads and writes mip 0 only, as it declared before.
constexpr std::pair<uint32_t, uint32_t> kMip0 = { 0u, 1u };

bool HasIncludePrefix(std::string_view prefix)
{
    for (const auto& entry : org::services::ShaderIncludePrefixes()) {
        if (entry.prefix == prefix) {
            return true;
        }
    }
    return false;
}

} // namespace

void RegisterBrHairShaderInterfaces(org::modules::IShaderInterfaceService& service, const std::filesystem::path& shaderDir)
{
    // The renderer's HLSL for the interfaces, staged beside the hair shaders (Integrations/Hair/CMakeLists.txt).
    br::RegisterShaderIncludePrefix("HairHost/", shaderDir / "HairHost");
    // The module ABI headers the hair shaders and those files include. The renderer does not ship them; a host that does
    // has the prefix registered already, and keeps its own.
    if (!HasIncludePrefix("ORGModuleServices/")) {
        br::RegisterShaderIncludePrefix("ORGModuleServices/", shaderDir / "ORGModuleServices");
    }

    {
        ShaderInterface view;
        view.id = std::string(kHairViewInterface);
        view.include = "HairHost/hairView.v1.hlsli";
        view.resources = {
            Srv(Builtin::CameraBuffer),
            Cbv(Builtin::PerFrameBuffer),
        };
        service.RegisterInterface(std::move(view));
    }
    {
        ShaderInterface scene;
        scene.id = std::string(kHairSceneInterface);
        scene.include = "HairHost/hairScene.v1.hlsli";
        scene.resources = {
            Srv(Builtin::PerObjectBuffer),
            Srv(Builtin::SkeletonResources::SkinningInstanceInfo),
            Srv(Builtin::SkeletonResources::BoneTransforms),
        };
        service.RegisterInterface(std::move(scene));
    }
    {
        // The light lists, grid and environment, and the CLod virtual shadow map's resources, which exist only while that
        // shadow path is active (lighting.hlsli reads them when LIGHTING_NO_VIRTUAL_SHADOW_MAPS is not defined).
        ShaderInterface lighting;
        lighting.id = std::string(kHairLightingInterface);
        lighting.include = "HairHost/hairLighting.v1.hlsli";
        lighting.resources = {
            Cbv(Builtin::PerFrameBuffer),
            Srv(Builtin::CameraBuffer),
            Srv(Builtin::Light::BufferGroup),
            Srv(Builtin::Light::ActiveLightIndices),
            Srv(Builtin::Light::InfoBuffer),
            Srv(Builtin::Light::DirectionalLightCascadeBuffer),
            Srv(Builtin::Light::GridCells),
            Srv(Builtin::Light::GridIndices),
            Srv(Builtin::Environment::InfoBuffer),
            Srv(Builtin::Noise::BlueNoise2D),
            OptionalSrv(Builtin::Shadows::VsmClipmapInfo),
            OptionalSrv(Builtin::Shadows::VsmPhysicalPageInfo),
            OptionalSrv(Builtin::Shadows::VsmPhysicalPages),
            OptionalCbv(Builtin::Shadows::VsmFrame),
            OptionalSrv(Builtin::Shadows::VsmSliceCameras),
            // Read as a Texture2DArray<uint> (all mips and slices).
            OptionalSrvView(Builtin::Shadows::VsmPageTable, static_cast<uint32_t>(org::SRVViewType::Texture2DArrayFull)),
        };
        service.RegisterInterface(std::move(lighting));
    }
    {
        ShaderInterface surfaceWrite;
        surfaceWrite.id = std::string(kHairSurfaceWriteInterface);
        surfaceWrite.include = "HairHost/hairSurfaceWrite.v1.hlsli";
        surfaceWrite.resources = {
            Uav(Builtin::Surface::BaseColorOpacity),
            Uav(Builtin::Surface::NormalRoughness),
            Uav(Builtin::Surface::SpecularAo),
            Uav(Builtin::Surface::Emissive),
            Uav(Builtin::Surface::Motion),
            Uav(Builtin::Surface::Identity),
            Uav(Builtin::Surface::Records),
            Resource(Builtin::PrimaryCamera::LinearDepthMap, ShaderInterfaceAccess::UnorderedAccess, false, kMip0),
            Uav(Builtin::PrimaryCamera::ProjectedDepthTexture),
            Uav(Builtin::Surface::DeviceDepth),
        };
        service.RegisterInterface(std::move(surfaceWrite));
    }
    {
        ShaderInterface surfaceRead;
        surfaceRead.id = std::string(kHairSurfaceReadInterface);
        surfaceRead.include = "HairHost/hairSurfaceRead.v1.hlsli";
        surfaceRead.resources = {
            Resource(Builtin::PrimaryCamera::LinearDepthMap, ShaderInterfaceAccess::ShaderResource, false, kMip0),
            Srv(Builtin::PrimaryCamera::ProjectedDepthTexture),
            Srv(Builtin::Surface::DeviceDepth),
            Srv(Builtin::Surface::Motion),
            Srv(Builtin::Surface::NormalRoughness),
        };
        service.RegisterInterface(std::move(surfaceRead));
    }
    {
        // The VSM writer's descriptors reach hair through root constants; nothing is named.
        ShaderInterface shadowCaster;
        shadowCaster.id = std::string(kHairShadowCasterInterface);
        shadowCaster.include = "HairHost/hairShadowCaster.v1.hlsli";
        service.RegisterInterface(std::move(shadowCaster));
    }
    {
        // The frame state's descriptor reaches hair through a root constant. The define turns the procedural wind term on
        // in hairDrag.hlsli; without it hair leaves the term out.
        ShaderInterface wind;
        wind.id = std::string(kHairWindInterface);
        wind.include = "HairHost/hairWind.v1.hlsli";
        wind.defines = { { "HAIR_HOST_HAS_WIND", "1" } };
        service.RegisterInterface(std::move(wind));
    }
}

} // namespace br::hair
