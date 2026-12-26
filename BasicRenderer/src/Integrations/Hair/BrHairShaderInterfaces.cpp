#include "Integrations/Hair/BrHairShaderInterfaces.h"

#include "ORGHair/HairExtension.h"
#include <ORGMaterials/Materials.h>
#include <ORGMaterials/SurfaceContract.h>

#include <BasicRenderer/Assets/ContributorProgram.h>
#include "Integrations/Materials/BrSurfaceNames.h"
#include <BasicRenderer/Extensions/BuiltinResources.h>
#include <ORGModuleServices/Modules/ModulePipelineService.h>
#include <ORGModuleServices/Modules/ShaderInterfaceService.h>
#include <ORGModuleServices/Programs/ShaderIncludePrefixes.h>
#include <Resources/GloballyIndexedResource.h>

#include <spdlog/spdlog.h>

#include <cstdint>
#include <cstdlib>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace br::render {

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
ShaderInterfaceResource OptionalCbv(std::string_view name) { return Resource(name, ShaderInterfaceAccess::ConstantBuffer, true); }

// The linear depth map has a mip chain the renderer builds later; hair reads and writes mip 0 only, as it declared before.
constexpr std::pair<uint32_t, uint32_t> kMip0 = { 0u, 1u };

// The roles hair's fetch answers (hairProgramHost.hlsli): the sample's roughness and occlusion in one texel, its emission in
// another.
constexpr const char* kSurfaceRole = "br.hair.surface";
constexpr const char* kEmissionRole = "br.hair.emission";

// The surface path's material (hairResolve.hlsl's placeholder) as orgm_openpbr_surface: base colour 1 times vertex colour (the
// groom's colour), roughness and occlusion from the surface role, emission from the emission role, F0 0.04, opaque. The
// values are the sample's, so one program serves every groom.
org::materials::graph::library::OpenPBRSurfaceArguments HairArguments()
{
    org::materials::graph::library::OpenPBRSurfaceArguments a;
    a.name = "br.hair";
    a.baseColor = { 1.0, 1.0, 1.0 };
    a.vertexColor = true;
    a.metalness = 0.0;
    a.roughness = 1.0;
    a.roughnessTexture.file = kSurfaceRole;
    a.roughnessTexture.channels = { 0, 1, 2, 3 };
    a.diffuseRoughness = 0.0;
    a.dielectricF0 = { 0.04, 0.04, 0.04 };
    a.emission = { 1.0, 1.0, 1.0 };
    a.emissionTexture.file = kEmissionRole;
    a.occlusionTexture.file = kSurfaceRole;
    a.occlusionTexture.channels = { 1, 1, 1, 1 };
    a.occlusionStrength = 1.0;
    a.alphaMode = org::materials::graph::AlphaMode::Opaque;
    a.twoSided = false;
    return a;
}

std::string Narrow(const std::wstring& text)
{
    std::string out;
    out.reserve(text.size());
    for (const wchar_t c : text) out.push_back(static_cast<char>(c));
    return out;
}

// The program's defines for hair's resolve, or none (the sample's values as they are) when it is off or does not compile.
std::vector<std::pair<std::string, std::string>> HairProgramDefines()
{
    if (const char* value = std::getenv("BR_HAIR_MATERIAL_PROGRAM"); value && value[0] == '0') {
        spdlog::info("hair: no material program (BR_HAIR_MATERIAL_PROGRAM=0); the resolve writes the sample's values");
        return {};
    }
    // Through the module's API with BasicRenderer's host (as SARP's grass; Materials_Cutover.md W97). Hair stays one slab: no
    // records (host.options.records false).
    br::render::ContributorProgramHost host = br::render::GetContributorProgramHost();
    host.options.usageName = "hair";
    const ::org::materials::ContributorProgram program =
        ::org::materials::RegisterContributorProgram(org::materials::graph::library::BuildOpenPBRSurface(HairArguments()), *host.providers, host.options);
    if (!program.ok) {
        spdlog::warn("hair: no material program ({}); the resolve writes the sample's values", program.error);
        return {};
    }
    uint32_t surfaceRole = 0xFFFFFFFFu;
    uint32_t emissionRole = 0xFFFFFFFFu;
    for (uint32_t role = 0; role < program.roles.size(); ++role) {
        if (program.roles[role] == kSurfaceRole) surfaceRole = role;
        if (program.roles[role] == kEmissionRole) emissionRole = role;
    }
    std::string block;
    for (size_t i = 0; i + 3 < program.block.size(); i += 4) {
        if (!block.empty()) block += ",";
        block += std::format("uint4({}u,{}u,{}u,{}u)", program.block[i], program.block[i + 1], program.block[i + 2], program.block[i + 3]);
    }
    const size_t rows = program.block.size() / 4;
    std::vector<std::pair<std::string, std::string>> defines;
    for (const auto& define : program.defines) defines.emplace_back(Narrow(define.name), Narrow(define.value));
    defines.emplace_back("BR_HAIR_MATERIAL_PROGRAM", "1");
    defines.emplace_back("MATERIALS_PROGRAM_HOST_FILE", "\"HairHost/hairProgramHost.hlsli\"");
    defines.emplace_back("BR_HAIR_PROGRAM_BLOCK_ROWS", std::to_string(rows == 0 ? 1 : rows));
    defines.emplace_back("BR_HAIR_PROGRAM_BLOCK", rows == 0 ? std::string("uint4(0u,0u,0u,0u)") : block);
    defines.emplace_back("BR_HAIR_PROGRAM_SURFACE_ROLE", std::to_string(surfaceRole) + "u");
    defines.emplace_back("BR_HAIR_PROGRAM_EMISSION_ROLE", std::to_string(emissionRole) + "u");
    spdlog::info("hair: material program {:016x} ({} defines, roles {} and {})", program.key, defines.size(), surfaceRole, emissionRole);
    return defines;
}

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

void RegisterBrHairShaderInterfaces(org::modules::IModuleHost& host, const std::filesystem::path& shaderDir,
    const std::filesystem::path& hostShaderDir)
{
    auto* interfaces = host.GetService<org::modules::IShaderInterfaceService>();
    auto* pipelines = host.GetService<org::modules::IModulePipelineService>();
    if (!interfaces || !pipelines) return;
    auto& service = *interfaces;
    // The renderer's HLSL for the interfaces (shaders/host/hair/).
    org::modules::RegisterModuleShaderRoot(*pipelines, org::hair::kHairHostShaderPrefix, hostShaderDir);
    // The module ABI headers the hair shaders and those files include. A host that ships them (the renderer does) has the
    // prefix registered already, and keeps its own.
    if (!HasIncludePrefix("ORGModuleServices/")) {
        org::modules::RegisterModuleShaderRoot(*pipelines, "ORGModuleServices/", shaderDir / "ORGModuleServices");
    }

    // hair.view, hair.scene and hair.surface.read read hair's imports (BrHairBindings.cpp binds them), which hair's
    // passes declare: the registrations give only the files.
    const auto registerFile = [&](std::string_view id, std::string include) {
        ShaderInterface shaderInterface;
        shaderInterface.id = std::string(id);
        shaderInterface.include = std::move(include);
        service.RegisterInterface(std::move(shaderInterface));
    };
    registerFile(org::hair::kHairViewInterface, "HairHost/hairView.hlsli");
    registerFile(org::hair::kHairSceneInterface, "HairHost/hairScene.hlsli");
    registerFile(org::hair::kHairSurfaceReadInterface, "HairHost/hairSurfaceRead.hlsli");
    {
        // The light lists and environment, and the CLod virtual shadow map's resources, which exist only while that
        // shadow path is active (lighting.hlsli reads them when LIGHTING_NO_VIRTUAL_SHADOW_MAPS is not defined). The camera
        // and the per-frame constants it also reads are hair's view imports, which every hair pass declares.
        ShaderInterface lighting;
        lighting.id = std::string(org::hair::kHairLightingInterface);
        lighting.include = "HairHost/hairLighting.hlsli";
        lighting.resources = {
            Srv(Builtin::Light::BufferGroup),
            Srv(Builtin::Light::ActiveLightIndices),
            Srv(Builtin::Light::InfoBuffer),
            Srv(Builtin::Light::DirectionalLightCascadeBuffer),
            Srv(Builtin::Environment::InfoBuffer),
            Srv(Builtin::Environment::IrradianceSHBuffer),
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
        // The light grid, which exists only while clustered lighting is on.
        ShaderInterface lightGrid;
        lightGrid.id = std::string(org::hair::kHairLightGridInterface);
        lightGrid.include = "HairHost/hairLighting.hlsli";
        lightGrid.resources = { OptionalSrv(Builtin::Light::GridCells), OptionalSrv(Builtin::Light::GridIndices) };
        service.RegisterInterface(std::move(lightGrid));
    }
    {
        ShaderInterface surfaceWrite;
        surfaceWrite.id = std::string(org::hair::kHairSurfaceWriteInterface);
        surfaceWrite.include = "HairHost/hairSurfaceWrite.hlsli";
        // The surface through materials.surface.write (MaterialsShaders/include/materialSurfaceWrite.hlsli) under BasicRenderer's
        // surface names (W13), and the depth hair writes itself.
        surfaceWrite.resources = ::org::materials::surface::WriteInterfaceResources(br::render::BrSurfaceHostNaming());
        surfaceWrite.resources.insert(surfaceWrite.resources.end(), {
            Resource(Builtin::PrimaryCamera::LinearDepthMap, ShaderInterfaceAccess::UnorderedAccess, false, kMip0),
            Uav(Builtin::PrimaryCamera::ProjectedDepthTexture),
            Uav(Builtin::Surface::DeviceDepth),
        });
        // The material program the surface comes from (hairSurfaceWrite.hlsli; Materials_Cutover.md stage 12), and the slab
        // tables its kernel reads.
        surfaceWrite.defines = HairProgramDefines();
        if (!surfaceWrite.defines.empty()) {
            surfaceWrite.resources.insert(surfaceWrite.resources.end(), {
                Srv(::org::materials::res::Slab::GgxAlbedo),
                Srv(::org::materials::res::Slab::FonAlbedo),
                Srv(::org::materials::res::Slab::SpecularMoments),
                Srv(::org::materials::res::Slab::FuzzTable),
                Srv(::org::materials::res::Slab::DielectricAlbedo),
            });
        }
        service.RegisterInterface(std::move(surfaceWrite));
    }
    {
        // The VSM writer's descriptors reach hair through root constants; nothing is named.
        ShaderInterface shadowCaster;
        shadowCaster.id = std::string(org::hair::kHairShadowCasterInterface);
        shadowCaster.include = "HairHost/hairShadowCaster.hlsli";
        service.RegisterInterface(std::move(shadowCaster));
    }
    {
        // The frame state's descriptor reaches hair through a root constant. The define turns the procedural wind term on
        // in hairDrag.hlsli; without it hair leaves the term out.
        ShaderInterface wind;
        wind.id = std::string(org::hair::kHairWindInterface);
        wind.include = "HairHost/hairWind.hlsli";
        wind.defines = { { "HAIR_HOST_HAS_WIND", "1" } };
        service.RegisterInterface(std::move(wind));
    }
}

} // namespace br::render
