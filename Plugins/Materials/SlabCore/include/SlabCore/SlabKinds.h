#pragma once

// Closure and cover kinds, and distribution variants (docs/material/Slab_Implementation_Plan.md P5b): the contract every slab BSDF and every cover
// implements, so a new material type is a new kind rather than an edit to the surface API. The GPU twin is
// shaders/Include/slab/slabKinds.hlsli, which GenerateKindsHlsl writes from this registry: the kind ids, the HLSL interfaces
// ISlabClosureKind, ISlabCoverKind and ISlabDistributionVariant (DXC rejects a kind struct that misses a method or changes a signature), the kinds'
// includes and a switch per method. SlabSurfaceTests fails when the checked-in file differs from the generator's output; run it with
// SLAB_WRITE_KINDS_HLSL=1 to rewrite the file.
//
// A closure is a kind id, a payload of three float4 (the kind's own parameters, packed as its Make function packs them, the
// same on both sides), a shading normal, an area weight and the innermost cover above it. Every closure kind has two lobes:
// lobe 0 answers in the specular channel, lobe 1 in the diffuse one. A cover is a kind id, a payload, a normal, a coverage,
// the area of its Layer and the cover above it (a fuzz over a coat: covers nest); its kind answers the transmission one way
// and the interreflection with what lies beneath it. The surface (SlabSurface.h) owns everything between kinds: the
// transfer, the lobe mixture, the guide.
//
// Registered kinds (P5b.5; docs/material/Materials_Module_Plan.md stage 11). Ids 0-15 are the built-in kinds below; a module
// registers more, ids 16-31 (SlabKindIds.h), before the renderer compiles its first shader: RegisterClosureKind,
// RegisterCoverKind and RegisterVariantKind, then CloseKindRegistration. KindOf and the *Kinds() lists cover both. On the GPU
// the checked-in slabKinds.hlsli dispatches the built-ins and sends every other id to the registered dispatch, which
// GenerateRegisteredKindsHlsl writes for the registry as it stands (MaterialsKinds/slabRegisteredKinds.hlsli, under a shader
// prefix the host points at the generated file; with no registered kind, the module's checked-in stub). A registered
// kind's HlslInclude is a full include path under a prefix its module registers ("MyModule/myKind.hlsli").
//
// A registered closure kind is stored in deferred storage as an extension of the base closure (layout 6, SlabStorage.h): the
// pixel's closure 0 is built as a Slab closure from the V1 surface and then turned into the registered kind by FromBase, with
// the kind's 16-byte record (EncodeRecord, from the material's parameters; constant per material). Registered cover and
// variant kinds are dispatched and tested like the built-ins, but storage has no field for them yet (Materials_Module_Plan.md
// §8, stage 11).

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "SlabCore/SlabCompose.h"
#include "SlabCore/SlabGlint.h"
#include "SlabCore/SlabKindIds.h"
#include "SlabCore/SlabMath.h"
#include "SlabCore/SlabReference.h"
#include "SlabCore/SlabTables.h"

namespace slab {

	inline constexpr int kSurfaceNoCover = -1;
	inline constexpr uint32_t kLobesPerClosure = 2;
	inline constexpr uint32_t kSpecularLobe = 0;
	inline constexpr uint32_t kDiffuseLobe = 1;

	// Three float4, as the GPU holds them (p0, p1, p2).
	using KindPayload = std::array<double, 12>;

	struct SurfaceClosure {
		ClosureKind kind = ClosureKind::Slab;
		KindPayload payload{};
		Vec3 normal{ 0.0, 0.0, 1.0 };
		double weight = 1.0;
		int cover = kSurfaceNoCover; // index into the surface's covers
	};

	struct SurfaceCover {
		CoverKind kind = CoverKind::Dielectric;
		KindPayload payload{};
		Vec3 normal{ 0.0, 0.0, 1.0 };
		double coverage = 0.0;
		double weight = 1.0; // the Layer's area: the closures beneath sum to at most this
		int parent = kSurfaceNoCover; // the cover above this one, when Layers nest
	};

	// A distribution variant (P5b.2): replaces D in one closure's specular lobe by D S, S a modulation of the half vector with
	// mean 1, so that closure's F, G, albedos, sampler and layering stay the smooth lobe's. A kind id, a payload and the closure
	// it modulates; a surface holds at most kSurfaceMaxVariants.
	struct SurfaceVariant {
		VariantKind kind = VariantKind::Glint;
		KindPayload payload{};
		uint32_t closure = 0; // index into the surface's closures
	};

	struct SurfaceResponse {
		Vec3 diffuse;
		Vec3 specular;
		Vec3 Total() const { return diffuse + specular; }
	};

	// What lighting asks of a closure beyond its BSDF: the perceptual roughness of its specular lobe (the guide's shape, the
	// prefiltered environment's level), and the colours the ambient-occlusion approximations multiply.
	struct ClosureShape {
		double roughness = 1.0;
		Vec3 diffuseColor;
		Vec3 specularColor;
	};

	// One of a registered closure kind's own parameters, as its node definition publishes it: a record input of the kind's schema
	// (MaterialGraph.h RegisteredKindSchema). Its components are consecutive EncodeRecord parameters, in declaration order. A
	// parameter a material leaves out takes defaultValue, which should be what EncodeRecord assumes for a missing parameter.
	struct KindRecordInput {
		std::string_view name;
		uint32_t components = 1; // 1: float; 2, 3, 4: vector2, vector3 (color3 when color), vector4
		bool color = false;
		std::array<double, 4> defaultValue{};
	};

	class ClosureKindModel {
	public:
		virtual ~ClosureKindModel() = default;
		virtual ClosureKind Id() const = 0;
		virtual std::string_view Name() const = 0;        // SLAB_CLOSURE_KIND_<NAME>
		virtual std::string_view HlslType() const = 0;    // the struct implementing ISlabClosureKind
		virtual std::string_view HlslInclude() const = 0; // its file, beside slabKinds.hlsli

		// The BSDF per channel, no cosine, local frame (normal on +z); zero when either direction is below the horizon.
		virtual SurfaceResponse EvaluateLocal(const SlabTables& t, const SurfaceClosure& c, Vec3 l, Vec3 v) const = 0;
		// The directional albedo of each channel at mu_v (closed form; SlabSurfaceTests bounds it against quadrature).
		virtual SurfaceResponse Albedo(const SlabTables& t, const SurfaceClosure& c, double muV) const = 0;
		// The albedo averaged over the views, cosine weighted: what a cover above sees bounce back.
		virtual SurfaceResponse AverageAlbedo(const SlabTables& t, const SurfaceClosure& c) const = 0;
		// Whether the lobe can scatter at all (a lobe that cannot gets no samples).
		virtual bool LobeEligible(const SurfaceClosure& c, uint32_t lobe) const = 0;
		// A direction from the lobe's sampler for view v (local frame), u in [0, 1)^2, and that sampler's density at l.
		virtual Vec3 SampleLocal(const SlabTables& t, const SurfaceClosure& c, Vec3 v, double u0, double u1, uint32_t lobe) const = 0;
		virtual double PdfLocal(const SlabTables& t, const SurfaceClosure& c, Vec3 l, Vec3 v, uint32_t lobe) const = 0;
		virtual ClosureShape Shape(const SlabTables& t, const SurfaceClosure& c) const = 0;
		// 1 / Ess(mu_v) of the guide's GGX proxy at Shape's roughness: normalizes D G2 / (4 mu_v) to integrate to 1.
		virtual double GuideInverseEss(const SlabTables& t, const SurfaceClosure& c, double muV) const = 0;

		// Registered closure kinds only (ids 16 and up). The 16-byte record of a material's parameters (as many floats as the
		// kind defines; missing ones take the kind's defaults), and the closure the kind makes of a base Slab closure (its
		// diffuse albedo, F0, F90, roughness, EON sigma, normal, weight and cover; MakeSlabClosure's payload) and that record.
		// The HLSL struct defines the same as a method, SlabSurfaceClosure FromBase(SlabSurfaceClosure base, uint4 record).
		// It also defines uint4 EncodeRecord(float4 parameters, uint count), the record of the first count parameters bit for bit as
		// EncodeRecord gives it for those parameters rounded to float (material programs encode on the GPU; SlabKindGenericGpuTests).
		virtual std::array<uint32_t, 4> EncodeRecord(std::span<const double> parameters) const { (void)parameters; return {}; }
		virtual SurfaceClosure FromBase(const SurfaceClosure& base, const std::array<uint32_t, 4>& record) const { (void)record; return base; }
		// Registered closure kinds only. The kind's own parameters, in EncodeRecord order (at most 4 floats in all): with the base
		// Slab inputs FromBase starts from, they make the kind's node definition (MaterialGraph.h RegisteredKindSchema), which the
		// materials module registers with the kind.
		virtual std::vector<KindRecordInput> RecordInputs() const { return {}; }

		// Representative closures of this kind, local frame (normal +z), for the generic kind tests (SlabKindGenericTests,
		// SlabKindGenericGpuTests): the furnace, sampling, layering and GPU-against-CPU checks run over every kind's examples.
		virtual std::vector<SurfaceClosure> ExampleClosures() const = 0;
	};

	class CoverKindModel {
	public:
		virtual ~CoverKindModel() = default;
		virtual CoverKind Id() const = 0;
		virtual std::string_view Name() const = 0;
		virtual std::string_view HlslType() const = 0;    // the struct implementing ISlabCoverKind
		virtual std::string_view HlslInclude() const = 0;

		// tau(mu): the cover's transmission one way at mu = n_c . direction, given it is present.
		virtual Vec3 Transmission(const SlabTables& t, const SurfaceCover& c, double mu) const = 0;
		// The interreflection g per channel and for emission, from the area-weighted average albedos beneath it.
		virtual CoverScale Interreflection(const SlabTables& t, const SurfaceCover& c, Vec3 belowDiffuse, Vec3 belowSpecular) const = 0;
		// The perceptual roughness of its top interface, for guides that take the top surface alone.
		virtual double Roughness(const SlabTables& t, const SurfaceCover& c) const = 0;
		// The mean round trip through it, given it is present: tau(L) tau(V) averaged over cosine-weighted directions, without
		// its interreflection. What an outer cover's interreflection sees of the closures beneath this one.
		virtual Vec3 MeanRoundTrip(const SlabTables& t, const SurfaceCover& c) const = 0;

		// Representative covers of this kind (normal +z, present: coverage 1), for the generic kind tests.
		virtual std::vector<SurfaceCover> ExampleCovers() const = 0;
	};

	class VariantKindModel {
	public:
		virtual ~VariantKindModel() = default;
		virtual VariantKind Id() const = 0;
		virtual std::string_view Name() const = 0;
		virtual std::string_view HlslType() const = 0;    // the struct implementing ISlabDistributionVariant
		virtual std::string_view HlslInclude() const = 0;

		// S(h): the factor on D at the half vector h (the closure's local frame), whose GGX alpha is alpha (Shape's roughness
		// squared). Zero below the horizon.
		virtual double Modulation(const SurfaceVariant& d, double alpha, Vec3 h) const = 0;

		// Representative variants of this kind on closure 0, for the generic kind tests.
		virtual std::vector<SurfaceVariant> ExampleVariants() const = 0;
	};

	const ClosureKindModel& KindOf(ClosureKind kind);
	const CoverKindModel& KindOf(CoverKind kind);
	inline const ClosureKindModel& KindOf(const SurfaceClosure& c) { return KindOf(c.kind); }
	inline const CoverKindModel& KindOf(const SurfaceCover& c) { return KindOf(c.kind); }
	const VariantKindModel& KindOf(VariantKind kind);
	inline const VariantKindModel& KindOf(const SurfaceVariant& d) { return KindOf(d.kind); }
	std::span<const ClosureKindModel* const> ClosureKinds();
	std::span<const CoverKindModel* const> CoverKinds();
	std::span<const VariantKindModel* const> VariantKinds();

	// Registration (ids 16-31). The registry keeps the reference: a kind must outlive every use. Throws std::invalid_argument for
	// an id outside 16-31, an id or name already taken, and std::logic_error once registration is closed.
	void RegisterClosureKind(const ClosureKindModel& kind);
	void RegisterCoverKind(const CoverKindModel& kind);
	void RegisterVariantKind(const VariantKindModel& kind);
	// Ends registration: the renderer calls it before its first shader compile, since the generated dispatch is part of every
	// shader that lights a slab. Idempotent.
	void CloseKindRegistration();
	bool KindRegistrationClosed();
	bool HasRegisteredKinds();
	// A closure kind by its Name() (built-in or registered), or nullptr.
	const ClosureKindModel* FindClosureKind(std::string_view name);
	inline bool IsRegisteredKindId(uint32_t id) { return id >= kFirstRegisteredKindId && id <= kLastRegisteredKindId; }

	// slabKinds.hlsli as the built-in kinds define it.
	std::string GenerateKindsHlsl();
	// MaterialsKinds/slabRegisteredKinds.hlsli for the registry as it stands: the registered kinds' ids and includes, their
	// dispatch (SlabRegisteredClosureKind*, SlabRegisteredCoverKind*, SlabRegisteredVariantKind*), SlabExtensionClosureFromBase and
	// SlabExtensionEncodeRecord.
	// With no registered kind it is the module's checked-in stub.
	std::string GenerateRegisteredKindsHlsl();

	// The Slab closure kind: the slab BSDF (GGX specular with Turquin's compensation over EON diffuse scaled by the specular's
	// energy complement). Payload: (diffuseAlbedo, roughness) (f0, diffuseRoughness) (f90, 0).
	SurfaceClosure MakeSlabClosure(const SlabParameters& p, Vec3 normal = { 0.0, 0.0, 1.0 }, double weight = 1.0, int cover = kSurfaceNoCover);
	SlabParameters SlabClosureParameters(const SurfaceClosure& c);

	// The Dielectric cover kind: a clear or tinted dielectric interface (P3.5's cover summary). Payload: (transmittance T(1),
	// roughness) (f0, 0) (f90, 0); the IOR is the one whose normal-incidence Fresnel is mean(f0).
	struct DielectricCoverParameters {
		Vec3 transmittance = Splat(1.0);
		Vec3 f0 = Splat(0.04);
		Vec3 f90 = Splat(1.0);
		double roughness = 0.0; // perceptual
		double darkening = 1.0; // OpenPBR coat_darkening: lerp(1, interreflection scale, darkening) beneath; 1 physical
	};
	SurfaceCover MakeDielectricCover(const DielectricCoverParameters& p, double coverage, Vec3 normal = { 0.0, 0.0, 1.0 }, double weight = 1.0,
		int parent = kSurfaceNoCover);
	DielectricCoverParameters DielectricCoverParametersOf(const SurfaceCover& c);

	// The Fuzz closure kind: the fuzz layer's own reflection, a sheen lobe (Zeltner, Burley and Chiang 2022, "Practical
	// Multiple-Scattering Sheen Using Linearly Transformed Cosines", as OpenPBR 1.1's fuzz uses it). Lobe 0 is the sheen,
	// color R(mu_v) D_LTC(l) / mu_l, in a frame turned so v lies in the xz plane; lobe 1 is empty. The LTC maps the upper
	// hemisphere onto itself, so the lobe integrates to color R(mu_v) exactly and samples exactly. Payload: (color, roughness)
	// (0, 0) (0, 0).
	struct FuzzParameters {
		Vec3 color = Splat(1.0);
		double roughness = 0.5; // the fuzz roughness, OpenPBR's fuzz_roughness
	};
	SurfaceClosure MakeFuzzClosure(const FuzzParameters& p, Vec3 normal = { 0.0, 0.0, 1.0 }, double weight = 1.0, int cover = kSurfaceNoCover);
	FuzzParameters FuzzClosureParameters(const SurfaceClosure& c);

	// The Fuzz cover kind: what the fuzz layer does to everything beneath it. The fibres reflect E(mu) = R(mu) of what
	// crosses them (coloured, the fuzz closure's) and pass the rest, untinted: tau(mu) = 1 - R(mu). From below, light that
	// meets the layer again returns color E_avg of it downward and escapes 1 - E_avg; the interreflection sums those passes.
	// Payload: (color, roughness) (0, 0) (0, 0); its coverage is the fuzz weight.
	SurfaceCover MakeFuzzCover(const FuzzParameters& p, double coverage, Vec3 normal = { 0.0, 0.0, 1.0 }, double weight = 1.0, int parent = kSurfaceNoCover);
	FuzzParameters FuzzCoverParameters(const SurfaceCover& c);

	// The Glint variant (SlabGlint.h): Kemppinen et al. 2025's glinty NDF over a closure's GGX. Payload: (cell.x, cell.y,
	// fraction.x, fraction.y) (sigma.xx, sigma.xy, sigma.yy, microRoughness) (level, blend, 0, 0), the context as deferred
	// storage holds it.
	SurfaceVariant MakeGlintVariant(const GlintContext& c, uint32_t closure);
	GlintContext GlintVariantContext(const SurfaceVariant& d);

	// Shared by kinds: the visible-normal GGX reflection density of l for view v (local frame), and the cosine sampler.
	double GgxReflectionPdf(double alpha, Vec3 l, Vec3 v);
	Vec3 SampleCosine(double u0, double u1);

} // namespace slab
