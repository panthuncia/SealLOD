// A masked (alpha-tested) material that displaces its surface must stay cut out. The rasters of displaced patches test no coverage,
// so its program must not displace: with a displacement case the program table publishes its rows' displacement, and Reyes takes their
// clusters from the rasters that test. The description is built, compiled, generated and added to the runtime as a material is.
// Exit codes: 0 pass, 1 the bug is there, 2 the setup or a control is broken. CPU only.

#include "Integrations/Materials/MaterialDescriptionGraph.h"

#include <BasicRenderer/Assets/Material.h>
#include <BasicRenderer/Assets/MaterialDescription.h>

#include <ORGMaterials/Graph/MaterialCompiler.h>
#include <ORGMaterials/Graph/MaterialHlsl.h>
#include <ORGMaterials/Graph/MaterialLibrary.h>
#include <ORGMaterials/Graph/MaterialProviders.h>
#include <ORGMaterials/ProgramRuntime.h>
#include <ORGMaterials/ProgramSetArchive.h>
#include <ORGMaterials/ProgramWarmCache.h>

#include <cstdint>
#include <cstdio>
#include <exception>
#include <stdexcept>
#include <string>
#include <utility>

namespace {
namespace graph = org::materials::graph;

struct Outcome {
	graph::AlphaMode alphaMode = graph::AlphaMode::Opaque;
	bool hasSlice = false;              // the generated program can evaluate its displacement
	std::uint32_t displacementCase = 0; // what the program table publishes
	std::uint32_t variants = 0;         // what the preprocessor compiles
};

Outcome Run(bool masked)
{
	MaterialDescription description;
	description.name = masked ? "masked_displaced" : "opaque_displaced";
	if (masked) {
		description.blendState = BlendState::BLEND_STATE_MASK;
		description.alphaCutoff = 0.5f;
		description.opacity.sourcePath = "mask.png";
	}
	description.heightMap.sourcePath = "height.png";
	description.heightMap.uvSetName = "__object_reyes_atlas_height";
	description.objectSurfaceSamplingMode = ObjectSurfaceSamplingMode::AtlasBakedHeight;
	description.enableGeometricDisplacement = true;
	description.geometricDisplacementOptIn = true;
	description.geometricDisplacementMin = -0.25f;
	description.geometricDisplacementMax = 0.75f;

	graph::ProviderRegistry providers;
	graph::RegisterHostProviders(providers);
	for (const char* name : { br::materials::kParallaxScaleInput, br::materials::kParallaxFadeInput, br::materials::kDisplacementScaleInput }) {
		graph::ProviderRegistration provider;
		provider.name = name;
		provider.type = { graph::BaseType::Float, graph::Space::None };
		if (provider.name == br::materials::kDisplacementScaleInput) provider.domain = graph::ProviderDomain::Field; // a setting, as the renderer registers it
		providers.Register(std::move(provider));
	}
	graph::CompileOptions options;
	options.families.push_back(graph::library::OpenPBRSurfaceFamily());

	const br::materials::MaterialDescriptionGraph built = br::materials::BuildMaterialDescriptionGraph(description);
	const graph::CompileResult compiled = graph::CompileMaterial(built.graph, providers, options);
	if (!compiled.Ok() || !compiled.program) throw std::runtime_error("does not compile: " + graph::FormatDiagnostics(compiled.diagnostics));
	org::materials::ProgramSource source;
	source.material = description.name;
	source.program = compiled.program;
	source.instance = compiled.instance;
	source.source = graph::GenerateProgramHlsl(*compiled.program, providers);
	if (!source.source.ok) throw std::runtime_error("does not generate");

	Outcome out;
	out.alphaMode = compiled.program->alphaMode;
	out.hasSlice = source.source.displacementKey != 0u;
	out.variants = org::materials::NeededVariants(*compiled.program, source.source, false);
	org::materials::ProgramRuntime runtime;
	out.displacementCase = runtime.Program(runtime.Add(std::move(source))).displacementCase;
	return out;
}
} // namespace

int main()
{
	try {
		const Outcome opaque = Run(false);
		const Outcome masked = Run(true);
		if (opaque.alphaMode != graph::AlphaMode::Opaque || !opaque.hasSlice || opaque.displacementCase == 0u ||
			(opaque.variants & org::materials::kProgramVariantReyes) == 0u) {
			std::puts("CONTROL failed: the opaque material does not displace");
			return 2;
		}
		if (masked.alphaMode != graph::AlphaMode::Mask || !masked.hasSlice) {
			std::puts("CONTROL failed: the masked material is not masked, or has no displacement to leave out");
			return 2;
		}
		std::puts("CONTROL ok");
		if (masked.displacementCase != 0u || (masked.variants & org::materials::kProgramVariantReyes) != 0u) {
			std::printf("BUG clodraster-F1: expected a masked material to have no displacement case and no Reyes variant, got case %08x, variants %#x\n",
				masked.displacementCase, masked.variants);
			return 1;
		}
		std::puts("PASS");
		return 0;
	} catch (const std::exception& error) {
		std::printf("CONTROL failed: %s\n", error.what());
		return 2;
	}
}
