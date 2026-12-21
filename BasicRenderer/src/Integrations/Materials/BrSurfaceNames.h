#pragma once
// BasicRenderer's names for the materials module's surface planes (ORGMaterials/SurfaceContract.h): the Builtin::Surface names its
// graph registers them under, which keep the SARP canonical surface contract's strings ("sarp.surface.*", SARP
// include/SARP/RenderModule/Surface.h). The module names a plane by its export name (Materials::Surface::<plane>) and its shaders
// read it by its slot (Materials::Slot::<plane>, which the module's passes map); these
// are the host's, bound in MakeBrMaterialsBindings, mapped in the evaluation passes' resourceName and passed to the module's
// helpers that name host resources (BrSurfaceHostNaming: org::materials::surface::HostNaming, per call).
#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>

#include <ORGMaterials/SurfaceContract.h>

#include "BuiltinResources.h"

namespace br::render {

    // The host name of a plane (org::materials::surface::plane::*).
    inline std::string_view BrSurfaceHostName(std::string_view exportPlane) {
        namespace plane = ::org::materials::surface::plane;
        struct Entry {
            std::string_view plane;
            std::string_view host;
        };
        static constexpr Entry kEntries[] = {
            { plane::BaseColorOpacity, Builtin::Surface::BaseColorOpacity },
            { plane::NormalRoughness, Builtin::Surface::NormalRoughness },
            { plane::SpecularAo, Builtin::Surface::SpecularAo },
            { plane::Emissive, Builtin::Surface::Emissive },
            { plane::Motion, Builtin::Surface::Motion },
            { plane::DeviceDepth, Builtin::Surface::DeviceDepth },
            { plane::Identity, Builtin::Surface::Identity },
            { plane::SlabHeader, Builtin::Surface::SlabHeader },
            { plane::RecordOffset, Builtin::Surface::RecordOffset },
            { plane::RecordPool, Builtin::Surface::RecordPool },
            { plane::RecordCursor, Builtin::Surface::RecordCursor },
            { plane::Records, Builtin::Surface::Records },
        };
        for (const Entry& entry : kEntries)
            if (entry.plane == exportPlane) return entry.host;
        throw std::invalid_argument("BrSurfaceHostName: no surface plane '" + std::string(exportPlane) + "'");
    }

    // BasicRenderer's naming of its primary surface, for the module's helpers that name host resources (TargetNames,
    // WriteInterfaceResources, RegisterShaderInterfaces, DeclareClosureLighting).
    inline ::org::materials::surface::HostNaming BrSurfaceHostNaming() {
        return [](const ::org::materials::surface::Target& target) { return std::string(BrSurfaceHostName(target.exportPlane)); };
    }

    // A module resource name with the primary surface's export names (Materials::Surface::<plane>) replaced by the host's.
    inline std::string BrSurfaceResourceName(std::string_view moduleName) {
        constexpr std::string_view prefix = "Materials::Surface::";
        if (moduleName.starts_with(prefix)) return std::string(BrSurfaceHostName(moduleName.substr(prefix.size())));
        return std::string(moduleName);
    }

    // The bytes of a pixel's SARPSurfaceRecordV1 (shaders/Include/structs.hlsli), the identity record BasicRenderer's hook
    // writes (shaders/host/materials/materials_surface.hlsli).
    inline constexpr uint32_t kBrSurfaceRecordStride = 32u;

} // namespace br::render
