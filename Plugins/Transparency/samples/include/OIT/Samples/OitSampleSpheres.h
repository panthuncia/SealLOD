#pragma once

#include <cstdint>
#include <functional>
#include <vector>

#include "Render/RenderGraph/RenderGraphExtension.h"

namespace org::modules { class IModuleHost; }

// A transparency sample provider : geometry that is not CLod's, composited through the
// transparency module. It draws a ring of tinted glass spheres (ray-traced impostors) in the module's three phases
// (OitAnchors.h), declares the module's resources by their oit::res names and its host imports by oit::in names
// (OitResourceNames.h), and its shaders (samples/shaders/oitSampleSpheres.hlsl, staged as OitShaders/samples/) use only oit.fragment.v1 and oit.view.v1.
// It needs the transparency module's extension in the graph (in BasicRenderer that comes with CLod's transparent technique)
// and composites beside CLod's transparent raster. Give its extension the host's transparency bindings (BasicRenderer:
// MakeBrOitBindings) and the epoch the transparency module runs in. BasicRenderer's demo adds it with BR_DEMO_OIT_SAMPLE.

struct OitSampleSpheresParams {
    float center[3] = { 0.0f, 0.0f, 0.0f }; // world-space centre of the ring
    float ringRadius = 1.0f;
    float sphereRadius = 0.35f;
    float alpha = 0.35f;                     // opacity at normal incidence (more at grazing angles)
    uint32_t count = 6;
    bool operator==(const OitSampleSpheresParams&) const = default;
};

struct OitSampleSpheresOptions {
    OitSampleSpheresParams params;
    // Required. The host's module services; the passes declare their pipelines through its IModulePipelineService.
    org::modules::IModuleHost* host = nullptr;
    // Whether this build composites through AVBOIT (the host's setting; false emits no passes). Absent: always.
    std::function<bool()> enabled;
};

class OitSampleSpheresExtension final : public org::IRenderGraphExtension {
public:
    explicit OitSampleSpheresExtension(OitSampleSpheresOptions options) : m_options(std::move(options)) {}

    void GatherStructuralPasses(org::RenderGraph& rg, std::vector<org::ExternalPassDesc>& outPasses) override;

private:
    OitSampleSpheresOptions m_options;
};
