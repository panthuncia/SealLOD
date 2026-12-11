#pragma once
// BasicRenderer's half of the materials module's classification and evaluation passes (materials::evaluation,
// Plugins/Materials/include/Materials/MaterialEvaluation.h; docs/material/Materials_Module_Plan.md stage 8): the bins are the
// published material state's bins (MaterialBinKeys.h: a compiled program's, or terrain's), a program key is a bin key with the
// evaluation dimensions the renderer adds, and a pixel's geometry comes from CLod's visibility fetch (shaders/host/materials/).
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include <Materials/MaterialEvaluation.h>

#include "BasicRenderer/Pipeline/MaterialBinKeys.h"
#include "BasicRenderer/Runtime/Detail/MaterialEvaluationBuildInputs.h"

namespace org {
    class Buffer;
    class ResourceGroup;
}

namespace br::render {
    struct PublishedMaterialState;

    // The pass options for the graph being built: the module host, the staged shader root, BR's declarations and frames.
    // terrainRegionInGraph: the graph being built has the terrain region passes (TerrainRegionMaterialEvaluationTechnique), so
    // the main evaluation leaves terrain to them.
    ::materials::evaluation::Options MakeBrMaterialEvaluationOptions(const MaterialEvaluationBuildInputs& inputs, bool terrainRvtEnabled,
        bool terrainRegionInGraph);

    // The hit classification (stage 7; docs/material/Materials_Cutover.md): the module's seven passes over reflection ray hits
    // (RayTracedReflectionsPass.h's hit buffer, `hits`). A hit lists under its program's bin while its material row is live on a
    // program whose ray hit variant is built (Materials::Programs::RayHitBins); each program bin evaluates through that variant
    // (kMaterialProgramRayHitGeometry). The classification's buffers and the surface targets are the host's under
    // BrRayHitResourceName; the record pool and its cursor are shared, and its records follow the primary ones (appendRecords).
    ::materials::evaluation::Options MakeBrMaterialHitEvaluationOptions(std::shared_ptr<org::ResourceGroup> clodSlabs,
        std::shared_ptr<org::Buffer> hits, bool terrainRvtEnabled);
    // The name the hit classification's stand-in for a module resource is registered under (the record pool, its cursor and
    // the bins' record words are shared: their own names).
    std::string BrRayHitResourceName(std::string_view moduleName);

    // The defines of the evaluation program for a shader key: a program bin's key (BrMaterialProgramDefines), or a terrain key
    // with its colour-only and RVT telemetry bits (kMaterialTerrainEvaluationKeys lists the ones the preprocess warms).
    std::vector<org::modules::PipelineShaderDefine> BrMaterialEvaluationProgramDefines(MaterialBinKey shaderKey);

    // The program for a shader key, requested from the renderer's program cache (the one the Evaluate pass uses). Ready once built.
    org::modules::ModulePipeline RequestBrMaterialEvaluationProgram(MaterialBinKey shaderKey);

    // The evaluation programs of a published material state, in publication order: each program bin, and each terrain bin below
    // the slots in use (colour-only under the colour output, RVT telemetry under its debug switch) unless terrain region
    // evaluation shades them. `consume(binKey, shaderKey, slot)`.
    void VisitMaterialEvaluationPrograms(const PublishedMaterialState& materials, bool terrainEvaluation, uint32_t outputType,
        const std::function<void(MaterialBinKey, MaterialBinKey, uint32_t)>& consume);
} // namespace br::render
