#pragma once
// BasicRenderer's half of the materials module's classification and evaluation passes (org::materials::evaluation,
// Plugins/Materials/include/ORGMaterials/MaterialEvaluation.h; docs/material/Materials_Module_Plan.md stage 8): the bins are the
// published material state's bins (MaterialBinKeys.h: each a compiled program's, terrain's since OP7.2 too), a program key is a
// bin key, and a pixel's geometry comes from CLod's visibility fetch (shaders/host/materials/).
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include <ORGMaterials/MaterialEvaluation.h>

#include "BasicRenderer/Pipeline/MaterialBinKeys.h"
#include "BasicRenderer/Runtime/Detail/MaterialEvaluationBuildInputs.h"

namespace org {
    class Buffer;
    class ResourceGroup;
    struct ModuleBindings;
}
namespace org::materials { class Module; }

namespace br::render {
    struct PublishedMaterialState;

    // The pass options for the graph being built: the module host, the staged shader root, BR's declarations and frames.
    ::org::materials::evaluation::Options MakeBrMaterialEvaluationOptions(const MaterialEvaluationBuildInputs& inputs, bool terrainRvtEnabled);

    // The hit classification (stage 7; docs/material/Materials_Cutover.md): the module's seven passes over reflection ray hits
    // (RayTracedReflectionsPass.h's hit buffer, `hits`). A hit lists under its program's bin while its material row is live on a
    // program whose ray hit variant is built (its row record's rayHitBin); each program bin evaluates through that variant
    // (kMaterialProgramRayHitGeometry). The classification's buffers and the surface targets are the host's under
    // BrRayHitResourceName; the record pool and its cursor are shared, and its records follow the primary ones (appendRecords).
    ::org::materials::evaluation::Options MakeBrMaterialHitEvaluationOptions(std::shared_ptr<org::ResourceGroup> clodSlabs,
        std::shared_ptr<org::Buffer> hits, bool terrainRvtEnabled);
    // The name the hit classification's stand-in for a module resource (its own surface export, a primary surface export or a
    // primary surface plane's host name) is registered under: "br.reflection-hits/" and the primary's host name
    // (BrSurfaceResourceName). The record pool, its cursor and the bins' record words are shared: the primary's names.
    std::string BrRayHitResourceName(std::string_view moduleName);

    // The materials module (org::materials::Module, ORGMaterials/MaterialsModule.h) as BasicRenderer runs it: two classification
    // instances, the visibility buffer's (kBrMaterialsMainClassification) and the reflection hits' (kBrMaterialsHitClassification).
    // Made once, on the renderer's thread after its texture factory (the module makes its lookup tables then).
    inline constexpr std::string_view kBrMaterialsMainClassification = "Main";
    inline constexpr std::string_view kBrMaterialsHitClassification = "RayHits";
    std::shared_ptr<::org::materials::Module> CreateBrMaterialsModule();
    // Its bindings: each surface export to BasicRenderer's name for it (the primary surface to Builtin::Surface's, the hit surface
    // to BrRayHitResourceName's). The lookup tables keep the module's names.
    org::ModuleBindings MakeBrMaterialsBindings();

    // The defines of the evaluation program for a shader key: its program bin's (BrMaterialProgramDefines), with those of the
    // evaluation's debug dimensions (MaterialBinKeys.h kMaterialProgramHostDebugViews, kMaterialProgramHostRvtTelemetry).
    std::vector<org::modules::PipelineShaderDefine> BrMaterialEvaluationProgramDefines(MaterialBinKey shaderKey);

    // The program for a shader key, requested from the renderer's program cache (the one the Evaluate pass uses). Ready once built.
    org::modules::ModulePipeline RequestBrMaterialEvaluationProgram(MaterialBinKey shaderKey);

    // The evaluation programs of a published material state, in publication order: each program bin below the slots in use,
    // with the debug dimensions for a program with a host debug node (its debug views under a debug output type, RVT telemetry
    // under its debug switch). `consume(binKey, shaderKey, slot)`.
    void VisitMaterialEvaluationPrograms(const PublishedMaterialState& materials, uint32_t outputType,
        const std::function<void(MaterialBinKey, MaterialBinKey, uint32_t)>& consume);
} // namespace br::render
