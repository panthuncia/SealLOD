#include <ExampleMaterialKinds/ExampleKinds.h>

#include <ORGMaterials/MaterialKinds.h>
#include <ORGMaterials/Slab/SlabSurface.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <string>

namespace example_kinds {

	using namespace org::materials::slab;

	namespace {

		// ---- EXTERNAL_TWO_TONE ----

		Vec3 ColourA(const SurfaceClosure& c) { return Clamp01(Vec3{ c.payload[0], c.payload[1], c.payload[2] }); }
		Vec3 ColourB(const SurfaceClosure& c) { return Clamp01(Vec3{ c.payload[4], c.payload[5], c.payload[6] }); }

		class ExternalTwoToneKindModel final : public ClosureKindModel {
		public:
			ClosureKind Id() const override { return kExternalTwoToneId; }
			std::string_view Name() const override { return kExternalTwoToneName; }
			std::string_view HlslType() const override { return "SlabClosureExternalTwoTone"; }
			std::string_view HlslInclude() const override { return "ExampleKindsShaders/externalTwoTone.hlsli"; }

			SurfaceResponse EvaluateLocal(const SlabTables&, const SurfaceClosure& c, Vec3 l, Vec3 v) const override {
				SurfaceResponse r;
				if (l.z <= 0.0 || v.z <= 0.0) return r;
				const double t = (1.0 - l.z) * (1.0 - v.z);
				const Vec3 a = ColourA(c);
				r.diffuse = (a + (ColourB(c) - a) * t) * kInvPi;
				return r;
			}

			SurfaceResponse Albedo(const SlabTables&, const SurfaceClosure& c, double muV) const override {
				SurfaceResponse r;
				if (muV <= 0.0) return r;
				const Vec3 a = ColourA(c);
				r.diffuse = a + (ColourB(c) - a) * ((1.0 - muV) / 3.0);
				return r;
			}

			SurfaceResponse AverageAlbedo(const SlabTables&, const SurfaceClosure& c) const override {
				const Vec3 a = ColourA(c);
				return { a + (ColourB(c) - a) * (1.0 / 9.0), Vec3{} };
			}

			bool LobeEligible(const SurfaceClosure& c, uint32_t lobe) const override {
				return lobe == kDiffuseLobe && (std::max)(MaxComponent(ColourA(c)), MaxComponent(ColourB(c))) > 0.0;
			}

			Vec3 SampleLocal(const SlabTables&, const SurfaceClosure&, Vec3, double u0, double u1, uint32_t) const override { return SampleCosine(u0, u1); }

			double PdfLocal(const SlabTables&, const SurfaceClosure&, Vec3 l, Vec3, uint32_t) const override { return l.z > 0.0 ? l.z * kInvPi : 0.0; }

			ClosureShape Shape(const SlabTables&, const SurfaceClosure& c) const override {
				ClosureShape shape;
				shape.roughness = 1.0;
				const Vec3 a = ColourA(c);
				shape.diffuseColor = a + (ColourB(c) - a) * (1.0 / 9.0);
				return shape;
			}

			double GuideInverseEss(const SlabTables&, const SurfaceClosure&, double) const override { return 1.0; }

			uint32_t RecordWords() const override { return 8; }

			// parameters: A's r, g, b, then B's (the defaults where absent), each clamped to [0, 1].
			KindWords EncodeRecord(std::span<const double> parameters) const override {
				static constexpr float kDefaults[6] = { 0.8f, 0.3f, 0.2f, 0.2f, 0.4f, 0.9f };
				float v[6];
				for (size_t i = 0; i < 6; ++i) v[i] = std::clamp(i < parameters.size() ? float(parameters[i]) : kDefaults[i], 0.0f, 1.0f);
				return { std::bit_cast<uint32_t>(v[0]), std::bit_cast<uint32_t>(v[1]), std::bit_cast<uint32_t>(v[2]), 0u,
					std::bit_cast<uint32_t>(v[3]), std::bit_cast<uint32_t>(v[4]), std::bit_cast<uint32_t>(v[5]), 0u };
			}

			std::vector<KindRecordInput> RecordInputs() const override {
				return { { "color_a", 3, true, { 0.8, 0.3, 0.2, 0.0 } }, { "color_b", 3, true, { 0.2, 0.4, 0.9, 0.0 } } };
			}

			SurfaceClosure FromBase(const SurfaceClosure& base, const KindWords& record) const override {
				const auto at = [&](size_t i) { return double(std::bit_cast<float>(record[i])); };
				return MakeExternalTwoToneClosure({ at(0), at(1), at(2) }, { at(4), at(5), at(6) }, base.normal, base.weight, base.cover);
			}

			std::vector<SurfaceClosure> ExampleClosures() const override {
				// A white case (A = B = 1: exactly Lambertian, albedo 1), which the layered furnace holds at 1 under every cover.
				return { MakeExternalTwoToneClosure({ 0.8, 0.3, 0.2 }, { 0.2, 0.4, 0.9 }), MakeExternalTwoToneClosure({ 1.0, 1.0, 1.0 }, { 1.0, 1.0, 1.0 }),
					MakeExternalTwoToneClosure({ 0.0, 0.0, 0.0 }, { 1.0, 0.9, 0.8 }), MakeExternalTwoToneClosure({ 1.0, 0.5, 0.0 }, { 0.0, 0.5, 1.0 }) };
			}
		};

		const ExternalTwoToneKindModel kExternalTwoTone;

		// ---- EXAMPLE_BRUSH ----

		// The direction's octahedral code, in float arithmetic so the HLSL twin (exampleBrush.hlsli ExampleBrushEncodeDirection)
		// writes the same bits: two 16-bit snorms (round half up of 32767 x), x in the low half. A zero direction is +z.
		uint32_t EncodeDirection(float x, float y, float z) {
			float l1 = std::abs(x) + std::abs(y) + std::abs(z);
			if (!(l1 > 1.0e-20f)) {
				x = 0.0f, y = 0.0f, z = 1.0f, l1 = 1.0f;
			}
			float px = x / l1, py = y / l1;
			if (z < 0.0f) {
				const float ox = (1.0f - std::abs(py)) * (px >= 0.0f ? 1.0f : -1.0f);
				const float oy = (1.0f - std::abs(px)) * (py >= 0.0f ? 1.0f : -1.0f);
				px = ox, py = oy;
			}
			const int32_t qx = int32_t(std::floor(std::clamp(px, -1.0f, 1.0f) * 32767.0f + 0.5f));
			const int32_t qy = int32_t(std::floor(std::clamp(py, -1.0f, 1.0f) * 32767.0f + 0.5f));
			return (uint32_t(qx) & 0xFFFFu) | ((uint32_t(qy) & 0xFFFFu) << 16);
		}

		Vec3 DecodeDirection(uint32_t word) {
			double px = double(int16_t(uint16_t(word & 0xFFFFu))) / 32767.0, py = double(int16_t(uint16_t(word >> 16))) / 32767.0;
			const double z = 1.0 - std::abs(px) - std::abs(py);
			if (z < 0.0) {
				const double ox = (1.0 - std::abs(py)) * (px >= 0.0 ? 1.0 : -1.0);
				const double oy = (1.0 - std::abs(px)) * (py >= 0.0 ? 1.0 : -1.0);
				px = ox, py = oy;
			}
			return Normalize(Vec3{ px, py, z });
		}

		class ExampleBrushExtensionModel final : public ExtensionKindModel {
		public:
			ExtensionKind Id() const override { return kExampleBrushId; }
			std::string_view Name() const override { return kExampleBrushName; }
			std::string_view HlslType() const override { return "SlabExtensionExampleBrush"; }
			std::string_view HlslInclude() const override { return "ExampleKindsShaders/exampleBrush.hlsli"; }
			uint32_t Units() const override { return 1; }

			double Modulation(const SurfaceExtension& e, double, Vec3 h, const LocalFrame& frame) const override {
				if (h.z <= 0.0) return 0.0;
				const Vec3 d = frame.ToLocal({ e.payload[1], e.payload[2], e.payload[3] });
				const double tt = d.x * d.x + d.y * d.y, hh = h.x * h.x + h.y * h.y;
				if (tt < 1.0e-12 || hh < 1.0e-12) return 1.0; // the direction along the normal, or h on it: no azimuth
				// The amplitude fades out as the direction nears the normal (its projection below 1% of its length).
				const double c = h.x * d.x + h.y * d.y;
				return 1.0 + e.payload[0] * (std::min)(tt * 1.0e4, 1.0) * (2.0 * c * c / (tt * hh) - 1.0);
			}

			std::vector<KindRecordInput> ParameterInputs() const override {
				return { { "amplitude", 1, false, { 0.5, 0.0, 0.0, 0.0 } }, { "direction", 3, false, { 1.0, 0.0, 0.0, 0.0 } } };
			}

			// parameters: the amplitude (0.5 when absent), clamped to [0, kExampleBrushMaxAmplitude], then the direction's x, y, z
			// ((1, 0, 0) where absent).
			KindWords Encode(std::span<const double> p) const override {
				const float a = std::clamp(p.size() > 0 ? float(p[0]) : 0.5f, 0.0f, kExampleBrushMaxAmplitude);
				const float x = p.size() > 1 ? float(p[1]) : 1.0f, y = p.size() > 2 ? float(p[2]) : 0.0f, z = p.size() > 3 ? float(p[3]) : 0.0f;
				return { 0u, std::bit_cast<uint32_t>(a), EncodeDirection(x, y, z), 0u, 0u, 0u, 0u, 0u };
			}

			KindPayload PayloadOf(const KindWords& w) const override {
				const Vec3 d = DecodeDirection(w[2]);
				return { double(std::bit_cast<float>(w[1])), d.x, d.y, d.z, 0, 0, 0, 0, 0, 0, 0, 0 };
			}

			std::vector<SurfaceExtension> ExampleExtensions() const override {
				return { MakeExampleBrushExtension(0.6, { 1.0, 0.5, 0.3 }), MakeExampleBrushExtension(0.9, { 0.2, -1.0, -0.4 }),
					MakeExampleBrushExtension(0.5, { 0.0, 0.0, 1.0 }) };
			}
		};

		const ExampleBrushExtensionModel kExampleBrush;

	} // namespace

	const ClosureKindModel& ExternalTwoToneKind() { return kExternalTwoTone; }

	SurfaceClosure MakeExternalTwoToneClosure(Vec3 a, Vec3 b, Vec3 normal, double weight, int cover) {
		SurfaceClosure c;
		c.kind = kExternalTwoToneId;
		c.payload = { a.x, a.y, a.z, 0.0, b.x, b.y, b.z, 0.0, 0.0, 0.0, 0.0, 0.0 };
		c.normal = normal;
		c.weight = weight;
		c.cover = cover;
		return c;
	}

	const ExtensionKindModel& ExampleBrushExtension() { return kExampleBrush; }

	SurfaceExtension MakeExampleBrushExtension(double amplitude, Vec3 direction, uint32_t closure, double strength) {
		SurfaceExtension e;
		e.kind = kExampleBrushId;
		e.payload = kExampleBrush.PayloadOf(kExampleBrush.Encode(std::vector<double>{ amplitude, direction.x, direction.y, direction.z }));
		e.closure = closure;
		e.strength = strength;
		return e;
	}

	void RegisterExampleKinds(const std::filesystem::path& shaderDirectory) {
		const ::org::materials::KindShaderRoot root{ std::string(kShaderPrefix), shaderDirectory };
		::org::materials::RegisterClosureKind(ExternalDiffuseKind(), org::materials::slab::kind_modules::kExamples, root);
		::org::materials::RegisterClosureKind(kExternalTwoTone, org::materials::slab::kind_modules::kExamples, root);
		::org::materials::RegisterExtensionKind(kExampleBrush, org::materials::slab::kind_modules::kExamples, root);
	}

} // namespace example_kinds
