#pragma once

#include <memory>

#include "Render/RenderGraph/ModuleBindings.h"

namespace org { class IRenderGraphExtension; class ResourceGroup; }
namespace org::clod { class ICLodRayTracingScene; }
namespace org::stochasticdi { struct Frame; }
struct UpdateContext;

// BasicRenderer's use of the stochastic lighting module (Plugins/StochasticLighting): MegaLights-style direct lighting for
// every light, the sun included, in ShadowingMode::StochasticRayTraced. BasicRenderer implements the module's three HLSL
// interfaces in shaders/host/stochastic/stochastic_{surface,lights,visibility}.hlsli (its canonical surface and OpenPBR light loop, its
// LightInfo table and light grid, CLod's ray tracing scene) and declares what they read here.
namespace br::render {

	// The extension, its options from the settings now (reference, accumulate, denoise, downsample, samples per pixel). Shadow
	// rays trace rayTracing's scene; slabs is the geometry its alpha test reads (may be null).
	std::unique_ptr<org::IRenderGraphExtension> MakeBrStochasticExtension(std::shared_ptr<org::clod::ICLodRayTracingScene> rayTracing,
		std::shared_ptr<org::ResourceGroup> slabs);

	// The module's frame (org::stochasticdi::Frame) from an UpdateContext and the per-frame settings. Made once per frame by
	// MakeBrModuleFrames.
	std::shared_ptr<const org::stochasticdi::Frame> MakeBrStochasticFrame(const UpdateContext& update);

	// The module's inputs (org::stochasticdi::in) bound to BasicRenderer's resources: the primary camera's linear depth, the surface
	// motion, normal and albedo textures, and Builtin::StochasticLighting::Diffuse and ::Specular for its output.
	org::ModuleBindings MakeBrStochasticBindings();

} // namespace br::render
