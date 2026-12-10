#pragma once
// BasicRenderer's half of the materials module's classification and evaluation passes (materials::evaluation,
// Plugins/Materials/include/Materials/MaterialEvaluation.h; docs/material/Materials_Module_Plan.md stage 8): the bins are the
// published material state's compile-flag slots, a program key is a material evaluation shader key (MaterialEvalVariants.h),
// and a pixel's geometry comes from CLod's visibility fetch (shaders/host/materials/).
#include <cstdint>
#include <functional>
#include <vector>

#include <Materials/MaterialEvaluation.h>

#include "BasicRenderer/Pipeline/DrawWorkload.h"
#include "BasicRenderer/Runtime/Detail/MaterialEvaluationBuildInputs.h"

namespace br::render {
    struct PublishedMaterialState;

    // The pass options for the graph being built: the module host, the staged shader root, BR's declarations and frames.
    // terrainRegionInGraph: the graph being built has the terrain region passes (TerrainRegionMaterialEvaluationTechnique), so
    // the main evaluation leaves terrain to them.
    materials::evaluation::Options MakeBrMaterialEvaluationOptions(const MaterialEvaluationBuildInputs& inputs, bool terrainRvtEnabled,
        bool terrainRegionInGraph);

    // The defines of the evaluation program for a shader key (the material's compile flags, GetMaterialEvaluationShaderKey).
    std::vector<org::modules::PipelineShaderDefine> BrMaterialEvaluationProgramDefines(MaterialCompileFlags shaderKey);

    // The program for a shader key, requested from the renderer's program cache (the one the Evaluate pass uses). Ready once built.
    org::modules::ModulePipeline RequestBrMaterialEvaluationProgram(MaterialCompileFlags shaderKey);

    // The evaluation programs of a published material state, in publication order: each active compile-flag slot below the
    // slots in use, as its shader key (color-only under the colour output), skipping terrain materials when terrain region
    // evaluation shades them. `consume(flags, shaderKey, slot)`.
    void VisitMaterialEvaluationPrograms(const PublishedMaterialState& materials, bool terrainEvaluation, uint32_t outputType,
        const std::function<void(MaterialCompileFlags, MaterialCompileFlags, uint32_t)>& consume);
} // namespace br::render
