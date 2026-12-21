#pragma once
// BasicRenderer's program host as one registered shader interface (org::materials::kProgramHostInterface; Materials_Overhaul_Plan.md
// OP6b.5): MaterialsHost/materials_program_host.hlsli, named by MATERIALS_PROGRAM_HOST_FILE, and the program storage it reads:
// the row records, the module's program tables (Materials::Programs::*) and the footprint feedback. Every consumer takes the
// list from here: material evaluation over pixels and ray hits and the path tracer's program hits declare the interface, the
// program bins and forward buckets take its define, and CLod's shade (forward/AVBOIT) and displacement interfaces list its
// resources (RegisterBrCLodShaderInterfaces). CLod's fetch and the scene the host reads beside it are declared by each pass.
#include <vector>

#include <ORGModuleServices/Modules/ShaderInterfaceService.h>

namespace br::render {

    // The interface, as registered.
    const org::modules::ShaderInterface& BrProgramHostInterface();
    // Its resources for the point host (MATERIALS_HOST_POINT_ONLY: CLod's displacement), which reads no per-instance records
    // and reports no footprints.
    std::vector<org::modules::ShaderInterfaceResource> BrProgramHostPointResources();
    // Registers the interface.
    void RegisterBrMaterialsShaderInterfaces(org::modules::IShaderInterfaceService& service);

} // namespace br::render
