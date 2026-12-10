#include <ExampleMaterialKinds/ExternalDiffuse.h>

#include <Materials/MaterialKinds.h>

#include <algorithm>
#include <bit>
#include <cmath>

namespace example_kinds {

	using namespace slab;

	namespace {

		constexpr double kC1 = 0.5 - 2.0 / (3.0 * kPi);
		constexpr double kC2 = 2.0 / 3.0 - 28.0 / (15.0 * kPi);

		double EnergyScale(double sigma) { return 1.0 / (1.0 + kC1 * sigma); }

		// G(mu) of E_FON (EON paper, eq. 23), with (Si / mu)(1 - Si^3) written as Si mu (1 + Si + Si^2) / (1 + Si), which has no
		// cancellation at grazing mu.
		double AlbedoG(double mu) {
			mu = std::clamp(mu, 1.0e-6, 1.0);
			const double si = std::sqrt((std::max)(0.0, 1.0 - mu * mu));
			return si * (std::acos(mu) - si * mu) + (2.0 / 3.0) * (si * mu * (1.0 + si + si * si) / (1.0 + si) - si);
		}

		Vec3 ClosureAlbedo(const SurfaceClosure& c) { return Clamp01(Vec3{ c.payload[0], c.payload[1], c.payload[2] }); }
		double Sigma(const SurfaceClosure& c) { return std::clamp(c.payload[3], 0.0, 1.0); }

		class ExternalDiffuseKindModel final : public ClosureKindModel {
		public:
			ClosureKind Id() const override { return kExternalDiffuseId; }
			std::string_view Name() const override { return kExternalDiffuseName; }
			std::string_view HlslType() const override { return "SlabClosureExternalDiffuse"; }
			std::string_view HlslInclude() const override { return "ExampleKindsShaders/externalDiffuse.hlsli"; }

			SurfaceResponse EvaluateLocal(const SlabTables&, const SurfaceClosure& c, Vec3 l, Vec3 v) const override {
				SurfaceResponse r;
				if (l.z <= 0.0 || v.z <= 0.0) return r;
				const double sigma = Sigma(c);
				const double s = Dot(l, v) - l.z * v.z;
				const double sOverT = s > 0.0 ? s / (std::max)(l.z, v.z) : s;
				r.diffuse = ClosureAlbedo(c) * (kInvPi * EnergyScale(sigma) * (1.0 + sigma * sOverT));
				return r;
			}

			SurfaceResponse Albedo(const SlabTables&, const SurfaceClosure& c, double muV) const override {
				SurfaceResponse r;
				if (muV <= 0.0) return r;
				const double sigma = Sigma(c), a = EnergyScale(sigma);
				r.diffuse = ClosureAlbedo(c) * (a + sigma * a * AlbedoG(muV) * kInvPi);
				return r;
			}

			SurfaceResponse AverageAlbedo(const SlabTables&, const SurfaceClosure& c) const override {
				const double sigma = Sigma(c);
				return { ClosureAlbedo(c) * (EnergyScale(sigma) * (1.0 + kC2 * sigma)), Vec3{} };
			}

			bool LobeEligible(const SurfaceClosure& c, uint32_t lobe) const override { return lobe == kDiffuseLobe && MaxComponent(ClosureAlbedo(c)) > 0.0; }

			Vec3 SampleLocal(const SlabTables&, const SurfaceClosure&, Vec3, double u0, double u1, uint32_t) const override { return SampleCosine(u0, u1); }

			double PdfLocal(const SlabTables&, const SurfaceClosure&, Vec3 l, Vec3, uint32_t) const override { return l.z > 0.0 ? l.z * kInvPi : 0.0; }

			ClosureShape Shape(const SlabTables&, const SurfaceClosure& c) const override {
				ClosureShape shape;
				shape.roughness = 1.0;
				shape.diffuseColor = ClosureAlbedo(c);
				return shape;
			}

			double GuideInverseEss(const SlabTables&, const SurfaceClosure&, double) const override { return 1.0; }

			// parameters: sigma (0.5 when absent), then the tint's r, g, b (1 when absent; one value is grey).
			std::array<uint32_t, 4> EncodeRecord(std::span<const double> parameters) const override {
				const float sigma = float(std::clamp(parameters.size() > 0 ? parameters[0] : 0.5, 0.0, 1.0));
				float tint[3] = { 1.0f, 1.0f, 1.0f };
				for (size_t i = 0; i < 3; ++i) {
					if (parameters.size() > 1 + i) tint[i] = float(std::clamp(parameters[1 + i], 0.0, 1.0));
					else if (parameters.size() == 2) tint[i] = float(std::clamp(parameters[1], 0.0, 1.0));
				}
				return { std::bit_cast<uint32_t>(sigma), std::bit_cast<uint32_t>(tint[0]), std::bit_cast<uint32_t>(tint[1]), std::bit_cast<uint32_t>(tint[2]) };
			}

			// The record's parameters as the node definition publishes them, with EncodeRecord's defaults for missing ones. A material
			// with two parameters (sigma and a grey tint) has no form in these inputs: its converter keeps the fixed path.
			std::vector<KindRecordInput> RecordInputs() const override {
				return { { "sigma", 1, false, { 0.5, 0.0, 0.0, 0.0 } }, { "tint", 3, true, { 1.0, 1.0, 1.0, 0.0 } } };
			}

			SurfaceClosure FromBase(const SurfaceClosure& base, const std::array<uint32_t, 4>& record) const override {
				const Vec3 tint = { std::bit_cast<float>(record[1]), std::bit_cast<float>(record[2]), std::bit_cast<float>(record[3]) };
				const Vec3 albedo = SlabClosureParameters(base).diffuseAlbedo * tint;
				return MakeExternalDiffuseClosure(albedo, std::bit_cast<float>(record[0]), base.normal, base.weight, base.cover);
			}

			std::vector<SurfaceClosure> ExampleClosures() const override {
				return { MakeExternalDiffuseClosure({ 0.8, 0.6, 0.4 }, 0.0), MakeExternalDiffuseClosure({ 0.9, 0.9, 0.9 }, 0.5),
					MakeExternalDiffuseClosure({ 1.0, 1.0, 1.0 }, 1.0), MakeExternalDiffuseClosure({ 0.2, 0.7, 0.3 }, 0.8) };
			}
		};

		const ExternalDiffuseKindModel kExternalDiffuse;

	} // namespace

	const ClosureKindModel& ExternalDiffuseKind() { return kExternalDiffuse; }

	SurfaceClosure MakeExternalDiffuseClosure(Vec3 albedo, double sigma, Vec3 normal, double weight, int cover) {
		SurfaceClosure c;
		c.kind = kExternalDiffuseId;
		c.payload = { albedo.x, albedo.y, albedo.z, sigma, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0 };
		c.normal = normal;
		c.weight = weight;
		c.cover = cover;
		return c;
	}

	void RegisterExampleKinds(const std::filesystem::path& shaderDirectory) {
		::materials::RegisterClosureKind(kExternalDiffuse, { std::string(kShaderPrefix), shaderDirectory });
	}

} // namespace example_kinds
