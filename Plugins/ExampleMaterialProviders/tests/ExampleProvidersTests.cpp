// The example module's providers (OP8.3): its provider library reads as the three shapes it declares, with the names, resources
// and requirements the module's C++ and HLSL use, and the CPU twins hold their closed forms. The HLSL against a renderer runs in
// BasicRenderer's providers scenarios (Scripting/Scenarios/Materials/Providers.cs). The test links the materials module only to
// read the library, as a host does; the module itself does not.
//
//   ExampleProvidersTests <example_providers.mtlx>

#include <ExampleMaterialProviders/ExampleProviderTwins.h>

#include <ORGMaterials/ProviderLibrary.h>
#include <ORGMaterials/Graph/MaterialProviders.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>

namespace {

	int g_failures = 0;

	void Require(bool condition, const std::string& what) {
		if (condition) return;
		std::fprintf(stderr, "FAIL: %s\n", what.c_str());
		++g_failures;
	}

	bool Near(double a, double b, double tolerance = 1e-6) { return std::abs(a - b) <= tolerance; }

	void TestLibrary(const char* path) {
		using namespace example_providers;
		using org::materials::graph::ProviderShape;
		const org::materials::ProviderLibrary library = org::materials::LoadProviderLibrary(path, kShaderPrefix);
		Require(!library.HasErrors() && library.providers.size() == 3u, std::string("the library reads, three providers:\n")
			+ org::materials::graph::FormatDiagnostics(library.diagnostics));
		if (library.providers.size() != 3u) return;
		const auto find = [&](std::string_view name) -> const org::materials::graph::ProviderRegistration* {
			for (const auto& p : library.providers)
				if (p.name == name) return &p;
			return nullptr;
		};
		const auto* ripple = find(kRippleProvider);
		const auto* wetness = find(kWetnessProvider);
		const auto* mask = find(kMaskStream);
		Require(ripple && ripple->shape == ProviderShape::Function && ripple->hlslFile == std::string(kShaderPrefix) + "exampleProviders.hlsli"
				&& ripple->hlslFunction == "ExampleRipple" && (ripple->requirements.bits & org::materials::graph::kRequirePosition) != 0u,
			"example.ripple: a function provider, its HLSL under the module's prefix, reading the position");
		Require(wetness && wetness->shape == ProviderShape::ResourceView && wetness->exportName == res::Wetness
				&& wetness->fallbackResource == res::WetnessFallback && wetness->stateResource == res::WetnessState
				&& org::materials::graph::ParseViewAddressing(wetness->addressing) == org::materials::graph::ViewAddressing::WorldPlanar
				&& wetness->resources.size() == 1u && wetness->resources[0] == kWetnessResources,
			"example.wetness: a world-planar view over the module's exports, in its resource set");
		Require(mask && mask->shape == ProviderShape::GeometryStream, "example.mask: a geometry stream");
	}

	void TestTwins() {
		using namespace example_providers;
		double v = -1.0;
		Require(RippleTwin({ 0.0, 5.0, 0.0 }, v) && Near(v, 1.0), "the ripple is 1 on the axis");
		Require(RippleTwin({ kRippleWavelength / 2.0, 0.0, 0.0 }, v) && Near(v, 0.0), "the ripple is 0 half a wavelength out");
		Require(RippleTwin({ 0.0, 0.0, kRippleWavelength }, v) && Near(v, 1.0), "the ripple is 1 a wavelength out");
		Require(!RippleTwin({ kRippleRadius, 0.0, 0.1 }, v), "no ripple past the radius");
		const auto rows = WetnessPlanarRows();
		const auto planar = [&](double x, double z, int row) { return rows[row][0] * x + rows[row][2] * z + rows[row][3]; };
		Require(Near(planar(-kWetnessExtent / 2.0, 0.0, 0), 0.0) && Near(planar(kWetnessExtent / 2.0, 0.0, 0), 1.0)
				&& Near(planar(0.0, -kWetnessExtent / 2.0, 1), 0.0) && Near(planar(0.0, kWetnessExtent / 2.0, 1), 1.0),
			"the planar rows map the extent's square to [0, 1]^2");
		float lo = 1.0f, hi = 0.0f;
		for (uint32_t y = 0; y < kWetnessResolution; ++y)
			for (uint32_t x = 0; x < kWetnessResolution; ++x) {
				const float w = WetnessTexelTwin(x, y, 0.0f);
				lo = std::min(lo, w);
				hi = std::max(hi, w);
			}
		Require(lo >= 0.0f && hi <= 1.0f && hi - lo > 0.9f, "the wetness pattern spans [0, 1]");
		Require(kWetnessFallback > 0.0f && kWetnessFallback < 1.0f, "the fallback is a mid value");
	}

} // namespace

int main(int argc, char** argv) {
	if (argc < 2) {
		std::fprintf(stderr, "usage: ExampleProvidersTests <example_providers.mtlx>\n");
		return 2;
	}
	TestLibrary(argv[1]);
	TestTwins();
	if (g_failures) {
		std::fprintf(stderr, "%d failure(s)\n", g_failures);
		return 1;
	}
	std::printf("ExampleProvidersTests: passed\n");
	return 0;
}
