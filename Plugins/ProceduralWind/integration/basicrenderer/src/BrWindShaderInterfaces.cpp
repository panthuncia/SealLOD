#include "ProceduralWindIntegration/BrWindShaderInterfaces.h"

#include "ProceduralWind/ProceduralWindExtension.h"

#include <BasicRenderer/Extensions/ShaderCompilationTypes.h>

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

void RegisterBrWindShaderInterfaces(org::modules::IShaderInterfaceService& service, const std::filesystem::path& shaderDir)
{
    // The module's shaders and its exported contract. The extension registers the same root for the same directory when its
    // shader directory is given; the renderer's forwarding dynamicWindShared.hlsli needs it even without the extension.
    if (!HasIncludePrefix("WindShaders/")) {
        br::RegisterShaderIncludePrefix("WindShaders/", shaderDir);
    }
    // The renderer's HLSL for the interfaces, staged beside the wind shaders (CMakeLists.txt).
    br::RegisterShaderIncludePrefix("WindHost/", shaderDir / "WindHost");
    // The module ABI headers the wind shaders and those files include. The renderer does not ship them; a host that does has
    // the prefix registered already, and keeps its own.
    if (!HasIncludePrefix("ORGModuleServices/")) {
        br::RegisterShaderIncludePrefix("ORGModuleServices/", shaderDir / "ORGModuleServices");
    }

    // What the interfaces' HLSL reads is wind's imports, bound in BrWindBindings.cpp (the instance transforms, the cameras and the
    // frame constants), which the HLSL reads by the renderer's names.
    {
        ShaderInterface scene;
        scene.id = std::string(kWindSceneInterface);
        scene.include = "WindHost/windScene.v1.hlsli";
        service.RegisterInterface(std::move(scene));
    }
    {
        ShaderInterface view;
        view.id = std::string(kWindViewInterface);
        view.include = "WindHost/windView.v1.hlsli";
        service.RegisterInterface(std::move(view));
    }
}

} // namespace br::wind
