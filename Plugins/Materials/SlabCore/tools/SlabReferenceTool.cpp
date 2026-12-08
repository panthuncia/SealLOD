// Command-line access to the f64 slab reference (docs/material/Slab_Implementation_Plan.md P0.3), for scripts that predict
// what a renderer should produce.
//
//   SlabReferenceTool albedo [--diffuse r,g,b] [--f0 r,g,b] [--f90 r,g,b] [--roughness r] [--diffuse-roughness s]
//                            [--steps N] [--grid G]
//       Directional albedo E(mu) of one slab, for N view cosines from 1/(2N) to 1 - 1/(2N): CSV "mu,r,g,b,spec_r,spec_g,spec_b".
//       E(mu) is what a pixel of that slab shows in a white furnace of radiance 1 (no other geometry). Total and specular
//       part; the diffuse part is the difference. Defaults are the slab defaults (albedo 0.8, F0 0.04, roughness 0.5).

#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>

#include <SlabCore/SlabReference.h>

namespace {

	bool ParseVec3(const char* text, slab::Vec3& out)
	{
		double r = 0, g = 0, b = 0;
		const int read = std::sscanf(text, "%lf,%lf,%lf", &r, &g, &b);
		if (read == 1) {
			out = slab::Splat(r);
			return true;
		}
		if (read != 3) return false;
		out = { r, g, b };
		return true;
	}

	int Usage()
	{
		std::fprintf(stderr,
			"usage: SlabReferenceTool albedo [--diffuse r,g,b] [--f0 r,g,b] [--f90 r,g,b] [--roughness r] [--diffuse-roughness s]"
			" [--steps N] [--grid G]\n");
		return 2;
	}

} // namespace

int main(int argc, char** argv)
{
	if (argc < 2 || std::string_view(argv[1]) != "albedo") return Usage();
	slab::SlabParameters parameters;
	int steps = 64;
	int grid = 192;
	for (int i = 2; i < argc; ++i) {
		const std::string_view option = argv[i];
		if (i + 1 >= argc) return Usage();
		const char* value = argv[++i];
		bool ok = true;
		if (option == "--diffuse") ok = ParseVec3(value, parameters.diffuseAlbedo);
		else if (option == "--f0") ok = ParseVec3(value, parameters.f0);
		else if (option == "--f90") ok = ParseVec3(value, parameters.f90);
		else if (option == "--roughness") parameters.roughness = std::atof(value);
		else if (option == "--diffuse-roughness") parameters.diffuseRoughness = std::atof(value);
		else if (option == "--steps") steps = std::atoi(value);
		else if (option == "--grid") grid = std::atoi(value);
		else ok = false;
		if (!ok) return Usage();
	}
	if (steps < 1 || grid < 8) return Usage();

	const slab::SlabReferenceModel model(parameters);
	std::printf("mu,r,g,b,spec_r,spec_g,spec_b\n");
	for (int step = 0; step < steps; ++step) {
		const double mu = (step + 0.5) / steps;
		const slab::Vec3 total = model.DirectionalAlbedo(slab::DirectionFromCosine(mu), static_cast<uint32_t>(grid));
		const slab::Vec3 specular = model.SpecularDirectionalAlbedo(mu);
		std::printf("%.6f,%.8f,%.8f,%.8f,%.8f,%.8f,%.8f\n", mu, total.x, total.y, total.z, specular.x, specular.y, specular.z);
	}
	return 0;
}
