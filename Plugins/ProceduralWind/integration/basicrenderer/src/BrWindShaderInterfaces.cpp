#include "ProceduralWindIntegration/BrWindShaderInterfaces.h"

#include "ProceduralWind/ProceduralWindExtension.h"

#include <ORGModuleServices/Modules/ModulePipelineService.h>
#include <ORGModuleServices/Modules/ShaderInterfaceService.h>
#include <ORGModuleServices/Programs/ShaderIncludePrefixes.h>

#include <string>
#include <string_view>
#include <utility>

namespace br::wind {

namespace {

using org::modules::ShaderInterface;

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

void RegisterBrWindShaderInterfaces(org::modules::IModuleHost& host, const std::filesystem::path& shaderDir)
{
    auto* service = host.GetService<org::modules::IShaderInterfaceService>();
    auto* pipelines = host.GetService<org::modules::IModulePipelineService>();
    if (!service || !pipelines) return;
    // The module's shaders and its exported contract. The extension registers the same root for the same directory when its
    // shader directory is given; the renderer's forwarding dynamicWindShared.hlsli needs it even without the extension.
    org::modules::RegisterModuleShaderRoot(*pipelines, kWindShaderPrefix, shaderDir, { "WindIn::", "Wind::" });
    // The renderer's HLSL for the interfaces, staged beside the wind shaders (CMakeLists.txt).
    org::modules::RegisterModuleShaderRoot(*pipelines, kWindHostShaderPrefix, shaderDir / "WindHost");
    // The module ABI headers the wind shaders and those files include. A host that ships them (the renderer does) has the
    // prefix registered already, and keeps its own.
    if (!HasIncludePrefix("ORGModuleServices/")) {
        org::modules::RegisterModuleShaderRoot(*pipelines, "ORGModuleServices/", shaderDir / "ORGModuleServices");
    }

    // What the interfaces' HLSL reads is wind's imports, bound in BrWindBindings.cpp (the instance transforms, the cameras and the
    // frame constants), which the HLSL reads by the renderer's names.
    {
        ShaderInterface scene;
        scene.id = std::string(kWindSceneInterface);
        scene.include = std::string(kWindHostShaderPrefix) + "windScene.v1.hlsli";
        service->RegisterInterface(std::move(scene));
    }
    {
        ShaderInterface view;
        view.id = std::string(kWindViewInterface);
        view.include = std::string(kWindHostShaderPrefix) + "windView.v1.hlsli";
        service->RegisterInterface(std::move(view));
    }
}

} // namespace br::wind
