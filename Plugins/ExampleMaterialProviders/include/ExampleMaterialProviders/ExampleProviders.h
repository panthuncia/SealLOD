#pragma once

// The example module's material providers (OP8.3; BasicRenderer's docs/material/Materials_Overhaul_Plan.md §11.4): what a module
// outside the materials module supplies to programs, one of each provider shape a module can own (plan §3.3):
//
//   example.ripple   Function: concentric rings about the world origin, read from the world position (shaders/exampleProviders.hlsli,
//                    ExampleRipple; CPU twin RippleTwin, ExampleProviderTwins.h). No value past kRippleRadius: the declaration's default.
//   example.wetness  Resource view, world-planar: a texture the module's own compute pass writes each frame (shaders/
//                    exampleWetness.hlsl), over the plane y = const, with a fallback texel and a per-frame availability word
//                    (the materials module's generated accessor reads them: MaterialsShaders/include/materialProviderView.hlsli).
//   example.mask     Geometry stream: a mesh's named one-component attribute set of that name, which the host answers per mesh.
//
// The module links no materials library: the providers are declared in a provider library (shaders/example_providers.mtlx), data
// the host registers with its materials registry (BasicRenderer: RegisterProviderLibrary's path), and the HLSL is the module's.
// The wetness view's resources are the module's exports (MakeExtension's manifest), each a persistent resource the module owns:
//   ExampleProviders::Wetness          Texture2D<float4>, kWetnessResolution square, R32G32B32A32 float: the wetness in .x
//   ExampleProviders::WetnessFallback  Texture2D<float4>, 1 x 1: kWetnessFallback in .x
//   ExampleProviders::WetnessState     StructuredBuffer<uint4>, 3 rows: [0].x 1 when Wetness is valid this frame; [1] and [2]
//                                      the planar rows U and V (floats): uv = (dot(float4(P, 1), U), dot(float4(P, 1), V))
// A host maps the resource set example.wetness (kWetnessResources) to them (WetnessInterfaceResources) on the passes that run
// programs. The pass writes the state and the fallback every frame, the texture only while wetness is on (Runtime).

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include <ExampleMaterialProviders/ExampleProviderTwins.h>
#include <ORGModuleServices/Modules/ShaderInterfaceService.h>

#include "Render/RenderGraph/RenderGraphExtension.h"

namespace org::modules { class IModuleHost; }

namespace example_providers {

	// What the host switches at run time, and what the pass counts. Process-wide (every graph's pass instance shares it).
	struct Runtime {
		std::atomic<bool> wetness{ true };       // the texture is written and valid; false: the view reads the fallback
		std::atomic<float> phase{ 0.0f };        // the wetness pattern's phase
		std::atomic<uint64_t> frames{ 0 };       // frames the pass prepared (a graph replaying a kept recording skips that)
		std::atomic<uint64_t> availableFrames{ 0 }; // of those, frames the texture was valid
	};
	Runtime& GetRuntime();

	struct Options {
		// Required: the host's module services (the pass declares its pipeline through its IModulePipelineService).
		org::modules::IModuleHost* host = nullptr;
		// The folder the host staged the shaders in, registered as kShaderPrefix. Empty: the host registered the root itself.
		std::filesystem::path shaderDirectory;
		// Where the pass goes: before anything that runs programs in the frame.
		org::ExternalInsertPoint where = org::ExternalInsertPoint::Begin();
		// What the instance adds: the wetness pass, and the exports (manifest and provider). A host whose frame is several graphs
		// adds the pass to the graph that runs first and the exports to every graph whose passes read the view (BasicRenderer: two
		// extensions, the pass in the visibility epoch, the exports in every epoch, so the path tracer's graph has them too).
		bool pass = true;
		bool exports = true;
	};

	// The wetness pass and the exports' provider, as Options says. Every instance (one per graph a host builds) shares one set of
	// resources.
	std::unique_ptr<org::IRenderGraphExtension> MakeExtension(Options options);

	// The resource set kWetnessResources' resources, as a host's shader interface lists them: the three exports, shader resources,
	// each optional (a graph without the module reads the view as absent).
	std::vector<org::modules::ShaderInterfaceResource> WetnessInterfaceResources();

} // namespace example_providers
