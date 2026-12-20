#pragma once

// Closure kinds, their cover role, and closure extensions (docs/material/Slab_Implementation_Plan.md P5b; Materials_Overhaul_Plan.md
// §11.4, Q3 (c)): the contract every slab BSDF and every cover implements, so a new material type is a new kind rather than an
// edit to the surface API. The GPU twin is shaders/Include/slab/slabKinds.hlsli, which GenerateKindsHlsl writes from this
// registry: the kind ids, the HLSL interfaces ISlabClosureKind, ISlabCoverKind and ISlabDistributionVariant (DXC rejects a kind
// struct that misses a method or changes a signature), the kinds' includes and a switch per method. SlabSurfaceTests fails when
// the checked-in file differs from the generator's output; run it with SLAB_WRITE_KINDS_HLSL=1 to rewrite the file.
//
// A closure is a kind id, a payload of three float4 (the kind's own parameters, packed as its Make function packs them, the
// same on both sides), a shading normal, an area weight and the innermost cover above it. Every closure kind has two lobes:
// lobe 0 answers in the specular channel, lobe 1 in the diffuse one. A cover is a kind id, a payload, a normal, a coverage,
// the area of its Layer and the cover above it (a fuzz over a coat: covers nest); its kind answers the transmission one way
// and the interreflection with what lies beneath it. A cover is never stored: it is the role of a closure that lies in a
// Layer's top (ClosureKindModel::MakeCover; Materials_Normal_Form.md §2). The surface (SlabSurface.h) owns everything between
// kinds: the transfer, the lobe mixture, the guide.
//
// An extension (ExtensionKindModel) is a typed modulation of one closure's lobe, at most kMaxExtensionsPerClosure per closure:
// a kind id, a declared payload size in 16-byte units and an interface (Distribution: a mean-1 factor on the specular D, as
// the built-in Glint; Fresnel: a per-channel factor on the specular, its F over the closure's Schlick F; Frame: the closure's
// tangent frame and a factor on the specular in it). Its strength s scales it toward the smooth lobe: S' = 1 + s (S - 1). The
// fit's last resort for an extension (DropExtension) drops a Distribution one and bakes a Fresnel or Frame one into the
// closure's F0, F90 and roughness (Bake).
//
// Registered kinds (P5b.5, OP8.1). Ids 0-15 are the built-in kinds below; a module registers more, ids 16-31 (SlabKindIds.h),
// before the renderer compiles its first shader: RegisterClosureKind (which registers the kind's CoverModel() too, when it has
// one) and RegisterExtensionKind, then CloseKindRegistration. KindOf and the *Kinds() lists cover both. On the GPU the
// checked-in slabKinds.hlsli dispatches the built-ins and sends every other id to the registered dispatch, which
// GenerateRegisteredKindsHlsl writes for the registry as it stands (MaterialsKinds/slabRegisteredKinds.hlsli, under a shader
// prefix the host points at the generated file; with no registered kind, the module's checked-in stub). A registered kind's
// HlslInclude is a full include path under a prefix its module registers ("MyModule/myKind.hlsli").
//
// A registered closure kind is stored in deferred storage as a base Slab payload and the kind's record of RecordWords() words
// (4 or 8; layout 9, SlabRecord.h): the closure is built as a Slab closure and turned into the registered kind by FromBase
// with that record (EncodeRecord, from the material's parameters; constant per material). A registered extension is stored
// as its Encode words (Units() x 4), in the record's extension part.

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
	// Every closure kind has three lobes (OP10.4): the specular and the diffuse reflect, the transmission lobe crosses the surface
	// (l below the closure's horizon). A kind whose transmission lobe can scatter says so (ClosureKindModel::Transmits): the Slab
	// kind does since OP10.5 (diffuse transmission, a Lambert across the surface; SlabClosureTransmission).
	inline constexpr uint32_t kLobesPerClosure = 3;
	inline constexpr uint32_t kSpecularLobe = 0;
	inline constexpr uint32_t kDiffuseLobe = 1;
	inline constexpr uint32_t kTransmissionLobe = 2;

	// Three float4, as the GPU holds them (p0, p1, p2).
	using KindPayload = std::array<double, 12>;

	struct SurfaceClosure {
		ClosureKind kind = ClosureKind::Slab;
		KindPayload payload{};
		Vec3 normal{ 0.0, 0.0, 1.0 };
		double weight = 1.0;
		int cover = kSurfaceNoCover; // index into the surface's covers
		// T(1): its medium's one-way normal-incidence transmittance over its crossing, which the surface sets when the closure
		// lies in a Layer's top (MakeClosureCover); 0 for an opaque closure. What its kind's cover role reads
		// (MakeCover). The GPU closure has no such slot: its cover role takes T(1) beside it.
		Vec3 transmittance{};
	};

	struct SurfaceCover {
		CoverKind kind = CoverKind::Dielectric;
		KindPayload payload{};
		Vec3 normal{ 0.0, 0.0, 1.0 };
		double coverage = 0.0;
		double weight = 1.0; // the Layer's area: the closures beneath sum to at most this
		int parent = kSurfaceNoCover; // the cover above this one, when Layers nest
	};

	// A closure extension (OP8.1): a kind id, a payload (what the kind's evaluation reads, ExtensionKindModel::PayloadOf of its
	// stored words), the closure it modulates and its strength. A Distribution extension replaces D in that closure's specular
	// lobe by D S', S a modulation of the half vector with mean 1 and S' = 1 + strength (S - 1), so the closure's F, G,
	// albedos, sampler and layering stay the smooth lobe's. A closure carries at most kMaxExtensionsPerClosure.
	struct SurfaceExtension {
		ExtensionKind kind = ExtensionKind::Glint;
		KindPayload payload{};
		uint32_t closure = 0;  // index into the surface's closures
		double strength = 1.0; // Materials_Fit.md §2; 0 is the smooth lobe
	};


	// Per channel: the diffuse and specular reflection, and the transmission (OP10.4: light that crosses the surface, l below the
	// closure's horizon and v above it; zero for every built-in kind until OP10.5).
	struct SurfaceResponse {
		Vec3 diffuse;
		Vec3 specular;
		Vec3 transmission;
		Vec3 Total() const { return diffuse + specular + transmission; }
	};

	// The medium beneath a closure (OP10.4, the INTERIOR extension; Materials_Overhaul_Plan.md §11.7): homogeneous, with absorption
	// and scattering coefficients per channel (1/m), a Henyey-Greenstein anisotropy g, and whether the closure is thin-walled (the
	// medium has no depth: light crossing the surface leaves through the same surface's other side, OpenPBR §7). Its mean free path
	// is 1 / (sigmaA + sigmaS) per channel. A closure without one has no interior: transmission into it is not continued.
	//
	// OP10.5: an interior may also be a thin sheet that scatters diffusely (thin-walled diffuse transmission, the
	// DIFFUSE_TRANSMISSION extension; OpenPBR §7's thin-walled subsurface, KHR_materials_diffuse_transmission). Then
	// diffuseTransmissionWeight t is the share of the closure's diffuse that crosses the surface instead of reflecting, and
	// diffuseTransmission its albedo across, t times the transmission colour: the surface scales the Slab closure's diffuse albedo
	// by 1 - t and gives it a Lambertian transmission lobe of albedo diffuseTransmission (SlabSurfaceModel, FoldDiffuseTransmission).
	struct SurfaceInterior {
		Vec3 sigmaA;
		Vec3 sigmaS;
		double g = 0.0;
		bool thinWalled = false;
		Vec3 diffuseTransmission;
		double diffuseTransmissionWeight = 0.0;
		// OP10.6: a volumetric subsurface (the SUBSURFACE extension): w of the closure's diffuse is subsurface scattering in the medium
		// above (sigmaA, sigmaS, g from OpenPBR's conversion of the multiple-scattering albedo A, the mean free path and g). The
		// closure's diffuse albedo already holds the local fallback, mix(base, A, w) (the lowering sets it); subsurfaceAlbedo is A,
		// recovered from the coefficients (SubsurfaceMultipleScatteringAlbedo), so the path tracer's random walk can take w A out of
		// the diffuse and send w into the medium instead. 0 for every other interior.
		double subsurfaceWeight = 0.0;
		Vec3 subsurfaceAlbedo;
		// OP10.9: specular transmission (the SPECULAR_TRANSMISSION extension): weight t of the closure's diffuse is replaced by
		// dielectric transmission through its specular interface, tinted by its colour (specularTransmission is t times it), with
		// dispersion 20 / V_d (0 is none). Thick when the closure also has a volume (hasVolume: an interior that is not thin-walled
		// and is not a transmission extension itself), thin-walled otherwise.
		Vec3 specularTransmission;
		double specularTransmissionWeight = 0.0;
		double dispersion = 0.0;
		bool hasVolume = false;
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

	class CoverKindModel;
	struct LocalFrame; // SlabSurface.h

	class ClosureKindModel {
	public:
		virtual ~ClosureKindModel() = default;
		virtual ClosureKind Id() const = 0;
		virtual std::string_view Name() const = 0;        // SLAB_CLOSURE_KIND_<NAME>
		virtual std::string_view HlslType() const = 0;    // the struct implementing ISlabClosureKind
		virtual std::string_view HlslInclude() const = 0; // its file, beside slabKinds.hlsli

		// The BSDF per channel, no cosine, local frame (normal on +z), over the sphere of l (OP10.4): l above the horizon answers
		// in the diffuse and specular channels, l below it in the transmission channel; zero when v is below the horizon.
		virtual SurfaceResponse EvaluateLocal(const SlabTables& t, const SurfaceClosure& c, Vec3 l, Vec3 v) const = 0;
		// The directional albedo of each channel at mu_v (closed form; SlabSurfaceTests bounds it against quadrature): the
		// reflection in diffuse and specular, the transmission (over the lower hemisphere) in transmission.
		virtual SurfaceResponse Albedo(const SlabTables& t, const SurfaceClosure& c, double muV) const = 0;
		// The albedo averaged over the views, cosine weighted: what a cover above sees bounce back.
		virtual SurfaceResponse AverageAlbedo(const SlabTables& t, const SurfaceClosure& c) const = 0;
		// Whether the lobe (kSpecularLobe, kDiffuseLobe, kTransmissionLobe) can scatter at all (a lobe that cannot gets no samples).
		virtual bool LobeEligible(const SurfaceClosure& c, uint32_t lobe) const = 0;
		// A direction from the lobe's sampler for view v (local frame), u in [0, 1)^2, and that sampler's density at l. The
		// transmission lobe's directions lie below the horizon; it is asked only when eligible.
		virtual Vec3 SampleLocal(const SlabTables& t, const SurfaceClosure& c, Vec3 v, double u0, double u1, uint32_t lobe) const = 0;
		virtual double PdfLocal(const SlabTables& t, const SurfaceClosure& c, Vec3 l, Vec3 v, uint32_t lobe) const = 0;
		// Whether any closure of this kind can transmit (LobeEligible can be true for kTransmissionLobe). The registry's count of
		// such kinds decides whether lighting compiles the transmission lobe at all (SLAB_TRANSMITTING_CLOSURE_KIND_COUNT): with
		// none, the GPU surface has two lobes per closure and its code is what it was before OP10.4.
		virtual bool Transmits() const { return false; }
		virtual ClosureShape Shape(const SlabTables& t, const SurfaceClosure& c) const = 0;
		// 1 / Ess(mu_v) of the guide's GGX proxy at Shape's roughness: normalizes D G2 / (4 mu_v) to integrate to 1.
		virtual double GuideInverseEss(const SlabTables& t, const SurfaceClosure& c, double muV) const = 0;

		// Registered closure kinds only (ids 16 and up). The record of a material's parameters, RecordWords() words (4 or 8, 16 or
		// 32 bytes; registration rejects others; words past it are zero), from as many floats as the kind defines (missing ones
		// take the kind's defaults), and the closure the kind makes of a base Slab closure (its diffuse albedo, F0, F90,
		// roughness, EON sigma, normal, weight and cover; MakeSlabClosure's payload) and that record. The HLSL struct defines
		// the same as a method, SlabSurfaceClosure FromBase(SlabSurfaceClosure base, uint4 record0, uint4 record1) (record1 zero
		// for a 4-word kind). It also defines EncodeRecord over float parameters, the record of the first count parameters bit
		// for bit as EncodeRecord gives it for those parameters rounded to float (material programs encode on the GPU;
		// SlabKindGenericGpuTests).
		virtual uint32_t RecordWords() const { return 4; }
		virtual KindWords EncodeRecord(std::span<const double> parameters) const { (void)parameters; return {}; }
		virtual SurfaceClosure FromBase(const SurfaceClosure& base, const KindWords& record) const { (void)record; return base; }
		// Registered closure kinds only. The kind's own parameters, in EncodeRecord order (at most RecordWords() floats in all):
		// with the base Slab inputs FromBase starts from, they make the kind's node definition (MaterialGraph.h
		// RegisteredKindSchema), which the materials module registers with the kind.
		virtual std::vector<KindRecordInput> RecordInputs() const { return {}; }

		// The cover role (Q3 (c)): the cover `closure` (of this kind, its transmittance T(1) set) makes when it lies in a Layer's
		// top, of coverage `coverage` (1: given the closure is present), in a Layer of area `weight`, under cover `parent`. The
		// default is the Slab kind's rule, reading the closure as a Slab closure: a medium closure is a Dielectric cover of its
		// interface (F0, F90, roughness) and T(1); an opaque one a Dielectric cover transmitting nothing. The Fuzz kind makes a
		// Fuzz cover. A registered kind keeps the default role or has its own cover kind (CoverModel()), which registration
		// registers with it, and then overrides this. A kind that keeps the default role is never asked: the surface makes the
		// Slab rule's cover of the closure's base Slab closure (MakeClosureCover), since its own payload is the kind's.
		virtual SurfaceCover MakeCover(const SurfaceClosure& closure, double coverage, double weight, int parent) const;
		virtual const CoverKindModel* CoverModel() const { return nullptr; }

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
		// The one-way transmission averaged over cosine-weighted directions, 2 int tau(mu) mu dmu, given it is present: what the
		// diffuse lobes beneath it see of image-based light (surfaceLighting.hlsli MaterialsLightingCoverMeanTransmission). By
		// default Transmission at kCoverMeanTransmissionNodes (four-point Gauss-Legendre), which the generated dispatch writes for
		// a kind without its own (OwnMeanTransmission false). A kind whose Transmission is expensive gives its own (D176) and
		// implements the HLSL method float3 MeanTransmission(SlabSurfaceCover c).
		virtual Vec3 MeanTransmission(const SlabTables& t, const SurfaceCover& c) const;
		virtual bool OwnMeanTransmission() const { return false; }

		// Representative covers of this kind (normal +z, present: coverage 1), for the generic kind tests.
		virtual std::vector<SurfaceCover> ExampleCovers() const = 0;
	};

	class ExtensionKindModel {
	public:
		virtual ~ExtensionKindModel() = default;
		virtual ExtensionKind Id() const = 0;
		virtual std::string_view Name() const = 0;
		virtual std::string_view HlslType() const = 0;    // the struct implementing the interface's HLSL interface
		virtual std::string_view HlslInclude() const = 0;
		virtual ExtensionInterface Interface() const { return ExtensionInterface::Distribution; }
		// The stored payload's size in 16-byte units, 1 or 2 (registration rejects others).
		virtual uint32_t Units() const { return 1; }
		// Whether the extension at its parameter "weight" 0 is no extension (the closure is lit as without it): the generated code
		// then leaves it off where the weight's material constants are zero (a runtime gate, MaterialHlsl.h HlslGate; D193 (b)).
		virtual bool AbsentAtZeroWeight() const { return false; }

		// Distribution: S(h), the factor on D at the half vector h (the closure's local frame), whose GGX alpha is alpha (Shape's
		// roughness squared); mean 1, zero below the horizon. The strength is applied by the surface (S' = 1 + s (S - 1)), not here.
		// frame is that local frame (MakeLocalFrame of the closure's normal, SlabSurface.h; HLSL SlabMakeFrame), for a kind whose
		// payload holds world-space quantities (a direction to project into the tangent plane, OP8.1c).
		virtual double Modulation(const SurfaceExtension& e, double alpha, Vec3 h, const LocalFrame& frame) const {
			(void)e, (void)alpha, (void)h, (void)frame;
			return 1.0;
		}

		// Fresnel (OP9.5b): the per-channel factor on the closure's specular at cosTheta = l . h, the extension's F over the
		// closure's own Schlick F(f0, f90, cosTheta) (f0 Shape's specular colour; f90 the Slab payload's, 1 for other kinds).
		// The surface applies the strength (F' = 1 + s (F - 1)). Zero-weight parameters give 1.
		virtual Vec3 FresnelFactor(const SurfaceExtension& e, Vec3 f0, Vec3 f90, double cosTheta) const {
			(void)e, (void)f0, (void)f90, (void)cosTheta;
			return Splat(1.0);
		}
		// Frame (OP9.5b): the closure's frame with this extension, from `frame` (MakeLocalFrame of the closure's normal): the same
		// normal, its tangent turned. Applied before the closure's local frame: every extension on the closure, and the Frame
		// extension's own factor, read directions in it. Built-in and registered closure kinds are isotropic, so their BSDF does
		// not change with it.
		virtual LocalFrame TangentFrame(const SurfaceExtension& e, const LocalFrame& frame) const;
		// Frame: the factor on the closure's specular for l and v in that frame (local, normal +z), whose GGX alpha is alpha.
		// The surface applies the strength.
		virtual double FrameModulation(const SurfaceExtension& e, double alpha, Vec3 l, Vec3 v) const {
			(void)e, (void)alpha, (void)l, (void)v;
			return 1.0;
		}
		// Frame (OP10.1): the GGX alphas (along the turned frame's t, then b) of the lobe the extension makes of a closure whose
		// isotropic alpha is alpha, at full strength. The surface's sampler draws the specular from its visible normals (strength s:
		// alpha + s (alphas - alpha)) and image-based light filters along its major axis. Isotropic by default.
		virtual std::array<double, 2> LobeAlphas(const SurfaceExtension& e, double alpha) const {
			(void)e;
			return { alpha, alpha };
		}
		// Fresnel (OP10.2): the factor on the closure's single-scattering directional albedo at muV in image-based light's split
		// sum, roughness the closure's perceptual roughness: what the extension's F over Schlick's F(f0, f90) averages to over the
		// reflected lobe. The surface applies the strength. By default the factor filtered over the lobe's spread of l . h
		// (SlabSurface.cpp; HLSL each kind's own); F82 reads its pre-integrated term (SlabTables.h ggxF82).
		virtual Vec3 ImageFactor(const SurfaceExtension& e, Vec3 f0, Vec3 f90, double muV, double roughness) const;
		// Fresnel and Frame: the fit's last resort (DropExtension) bakes the extension at strength s into the closure's Slab
		// parameters (F0, F90, roughness); the others pass through. A Distribution extension is dropped (the default).
		virtual SlabParameters Bake(const SurfaceExtension& e, double strength, const SlabParameters& p) const {
			(void)e, (void)strength;
			return p;
		}
		// Interior (OP10.4): the medium beneath the closure, at full strength. The surface applies the strength, which scales its
		// coefficients (ScaledInterior: a merged interior's density is its area-weighted mean, the fit's rule); the fit never drops an
		// Interior extension (DropExtension takes another, or none).
		virtual SurfaceInterior Interior(const SurfaceExtension& e) const {
			(void)e;
			return {};
		}

		// The extension's own parameters, as its node definition publishes them (MaterialGraph.h RegisteredExtensionSchema): at
		// most kExtensionParameterFloats (8) floats, consecutive Encode parameters in declaration order.
		virtual std::vector<KindRecordInput> ParameterInputs() const { return {}; }
		// The stored words of a material's parameters (missing ones take the defaults): the first 4 x Units() words; the rest
		// zero. Word 0 bits 26-31 are reserved for the strength (the encoder writes it; Encode leaves them 0), except the Glint's,
		// whose strength is in word 1 bits 26-31 (layout 7's place). The HLSL struct defines the same over float parameters,
		// bit for bit for parameters rounded to float.
		virtual KindWords Encode(std::span<const double> parameters) const {
			(void)parameters;
			return {};
		}
		// What the kind's evaluation reads (SurfaceExtension::payload) from its stored words, the strength bits ignored.
		virtual KindPayload PayloadOf(const KindWords& words) const {
			(void)words;
			return {};
		}

		// Representative extensions of this kind on closure 0, for the generic kind tests.
		virtual std::vector<SurfaceExtension> ExampleExtensions() const = 0;
	};

	// The four-point Gauss-Legendre nodes and weights on [0, 1] of the default CoverKindModel::MeanTransmission (the sum of
	// tau(node) 2 node weight).
	inline constexpr std::array<double, 4> kCoverMeanTransmissionNodes{ 0.0694318442, 0.3300094782, 0.6699905218, 0.9305681558 };
	inline constexpr std::array<double, 4> kCoverMeanTransmissionWeights{ 0.1739274226, 0.3260725774, 0.3260725774, 0.1739274226 };

	const ClosureKindModel& KindOf(ClosureKind kind);
	const CoverKindModel& KindOf(CoverKind kind);
	inline const ClosureKindModel& KindOf(const SurfaceClosure& c) { return KindOf(c.kind); }
	inline const CoverKindModel& KindOf(const SurfaceCover& c) { return KindOf(c.kind); }
	const ExtensionKindModel& KindOf(ExtensionKind kind);
	inline const ExtensionKindModel& KindOf(const SurfaceExtension& e) { return KindOf(e.kind); }
	std::span<const ClosureKindModel* const> ClosureKinds();
	std::span<const CoverKindModel* const> CoverKinds();
	std::span<const ExtensionKindModel* const> ExtensionKinds();

	// Registration (ids 16-31). The registry keeps the reference: a kind must outlive every use. Throws std::invalid_argument for
	// an id outside 16-31, an id or name already taken, a closure kind's RecordWords() other than 4 or 8 or RecordInputs() past
	// it, an extension's Units() other than 1 or 2 or ParameterInputs() past kExtensionParameterFloats, and std::logic_error once
	// registration is closed. RegisterClosureKind also registers kind.CoverModel() when it is not null (ids 16-31, the same
	// checks).
	void RegisterClosureKind(const ClosureKindModel& kind);
	void RegisterExtensionKind(const ExtensionKindModel& kind);
	// Ends registration: the renderer calls it before its first shader compile, since the generated dispatch is part of every
	// shader that lights a slab. Idempotent.
	void CloseKindRegistration();
	bool KindRegistrationClosed();
	bool HasRegisteredKinds();
	// A closure kind by its Name() (built-in or registered), or nullptr.
	const ClosureKindModel* FindClosureKind(std::string_view name);
	// An extension kind by its Name() (built-in or registered), or nullptr.
	const ExtensionKindModel* FindExtensionKind(std::string_view name);
	inline bool IsRegisteredKindId(uint32_t id) { return id >= kFirstRegisteredKindId && id <= kLastRegisteredKindId; }

	// slabKinds.hlsli as the built-in kinds define it.
	std::string GenerateKindsHlsl();
	// MaterialsKinds/slabRegisteredKinds.hlsli for the registry as it stands. First its limits (guard
	// SLAB_REGISTERED_KIND_LIMITS_HLSLI; SLAB_REGISTERED_KIND_LIMITS_ONLY stops there): SLAB_REGISTERED_CLOSURE_KIND_COUNT,
	// SLAB_REGISTERED_EXTENSION_KIND_COUNT, SLAB_REGISTERED_RECORD_WORDS (4, or 8 when a kind's record is 32 bytes),
	// SLAB_EXTENSION_SLOTS (1 with no registered extension kind: the glint's slot alone, else 2), SLAB_EXTENSION_SLOT_UNITS (the
	// widest extension's units), SLAB_REGISTERED_FRESNEL_EXTENSION_COUNT and SLAB_REGISTERED_FRAME_EXTENSION_COUNT (lighting
	// compiles those interfaces' dispatch only when some kind has them), SlabRegisteredClosureKindRecordWords and
	// SlabRegisteredExtensionKindUnits. Then the dispatch: the kinds' ids and includes, SlabRegisteredClosureKind* (the
	// ISlabClosureKind methods, FromBase, EncodeRecord, MakeCover: false for a kind keeping the default cover role),
	// SlabRegisteredCoverKind*, SlabRegisteredExtensionKind* (Interface, one dispatch per interface's methods over the kinds of
	// that interface, Bake, PayloadOf and Encode). With no registered kind it is the module's checked-in stub.
	std::string GenerateRegisteredKindsHlsl();

	// The Slab closure kind: the slab BSDF (GGX specular with Kulla and Conty's reciprocal multiple-scattering compensation over
	// EON diffuse scaled by the specular's energy complement). Payload: (diffuseAlbedo, roughness) (f0, diffuseRoughness) (f90, 0).
	SurfaceClosure MakeSlabClosure(const SlabParameters& p, Vec3 normal = { 0.0, 0.0, 1.0 }, double weight = 1.0, int cover = kSurfaceNoCover);
	SlabParameters SlabClosureParameters(const SurfaceClosure& c);
	// A Slab closure's diffuse transmission albedo (OP10.5) lives in its payload's p2.w, which the Slab payload leaves unused: three
	// 8-bit codes of sqrt(albedo), red low, as one integer-valued float (exact in float32, so the GPU's packing is the same; 0 is
	// none). The surface sets it from the closure's Interior extensions (FoldDiffuseTransmission); storage never holds it.
	double PackSlabTransmission(Vec3 albedo);
	Vec3 UnpackSlabTransmission(double packed);
	Vec3 SlabClosureTransmission(const SurfaceClosure& c);
	// A Slab closure with its Interior extensions' diffuse transmission folded in: the diffuse albedo times 1 - t, the transmission
	// albedo in p2.w (both at the extensions' strengths). Other kinds are returned as they are.
	SurfaceClosure FoldDiffuseTransmission(const SurfaceClosure& c, double weight, Vec3 albedo);
	// OP10.9: a Slab closure with specular transmission folded in: the diffuse albedo times 1 - weight, and p2.w = -(1 + code), the
	// code three 6-bit sqrt(albedo) codes (red low), bit 18 thin-walled, bits 19-23 the dispersion in sixteenths (to 31 / 16).
	// Specular transmission takes the place of diffuse transmission when a closure has both (W228). PackSlabSpecularTransmission
	// gives p2.w; SlabClosureSpecularTransmission reads it back (albedo 0 when p2.w holds none).
	SurfaceClosure FoldSpecularTransmission(const SurfaceClosure& c, double weight, Vec3 albedo, bool thin, double dispersion);
	double PackSlabSpecularTransmission(Vec3 albedo, bool thin, double dispersion);
	struct SlabSpecularTransmission {
		Vec3 albedo;
		bool thin = true;
		double dispersion = 0.0;
	};
	SlabSpecularTransmission SlabClosureSpecularTransmission(const SurfaceClosure& c);
	// The path tracer's side of the interface for the CPU twin (as slabClosureSlab.hlsli's g_SlabTransmissionInside): true while a
	// thick closure is evaluated from inside its object, where it is the bare dielectric interface at 1 / ior. Per thread.
	void SetSlabTransmissionInside(bool inside);
	bool SlabTransmissionInside();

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
	// crosses them (coloured, the fuzz closure's) and pass the rest, untinted: tau(mu) = 1 - A(mu). From below, light that
	// meets the layer again returns color E_avg of it downward and escapes 1 - E_avg; the interreflection sums those passes.
	// Payload: (color, roughness) (0, 0) (0, 0); its coverage is the fuzz weight.
	SurfaceCover MakeFuzzCover(const FuzzParameters& p, double coverage, Vec3 normal = { 0.0, 0.0, 1.0 }, double weight = 1.0, int parent = kSurfaceNoCover);
	FuzzParameters FuzzCoverParameters(const SurfaceCover& c);

	// The Glint extension (SlabGlint.h), a Distribution extension of one unit: Kemppinen et al. 2025's glinty NDF over a
	// closure's GGX. Payload: (cell.x, cell.y, fraction.x, fraction.y) (sigma.xx, sigma.xy, sigma.yy, microRoughness) (level,
	// blend, 0, 0), the context as deferred storage holds it. Its stored words are EncodeGlint's, strength in word 1 bits 26-31.
	SurfaceExtension MakeGlintExtension(const GlintContext& c, uint32_t closure, double strength = 1.0);
	GlintContext GlintExtensionContext(const SurfaceExtension& e);

	// The materials module's glTF extension kinds (OP9.5b; SlabExtensionsGltf.cpp, HLSL slabExtensionThinFilm.hlsli and
	// slabExtensionAnisotropy.hlsli in the module's shaders/include/). Registered kinds (ids kThinFilmExtensionId,
	// kAnisotropyExtensionId): a host registers them (materials::RegisterGltfExtensionKinds) before it compiles, or the glTF
	// importer keeps the base without them.
	//
	// THIN_FILM, a one-unit Fresnel extension: KHR_materials_iridescence's thin film (Belcour and Barla 2017, as the glTF
	// sample renderer evaluates it), F = mix(Schlick(f0, f90), I(f0, cosTheta), factor) over the closure's F. Parameters
	// (node br_ext_thin_film): factor, thickness (nm), ior (the film's). Stored words: 1 asfloat(factor in [0, 1]), 2 thickness
	// (nm, clamped to [0, 2000]), 3 the film's IOR (clamped to [1, 3]). Payload p0 = (factor, thickness, ior, 0).
	//
	// ANISOTROPY, a one-unit Frame extension: KHR_materials_anisotropy. The frame's tangent is the stored direction projected into
	// the closure's tangent plane; the factor is the anisotropic GGX's D G2 (alpha_t = mix(alpha, 1, strength^2) along it,
	// alpha_b = alpha) over the isotropic one's. Parameters (node br_ext_anisotropy): strength, direction (world). Stored words:
	// 1 asfloat(strength in [0, 1]), 2 the direction octahedral (two 16-bit snorms, x low). Payload p0 = (strength, direction).
	//
	// F82 (OP10.2), a one-unit Fresnel extension: OpenPBR 1.1's F82-tint model (Kutz et al. 2021) with Hoffman 2023's
	// generalisation, F = mix(f0, f90, (1 - mu)^p) - a mu (1 - mu)^6, a = mix(f0, f90, (6/7)^p) (1 - tint) / ((1/7) (6/7)^6), over the
	// closure's Schlick F. Parameters (node br_ext_f82): color82 (the tint at mu = 1/7, [0, 1]), exponent (p, 5). Stored words:
	// 1 the tint (three 10-bit unorms, red low), 2 asfloat(exponent, clamped to [1, 20]). Payload p0 = (tint, exponent).
	//
	// INTERIOR (OP10.4), a one-unit Interior extension: the medium beneath its closure (SurfaceInterior). Parameters (node
	// br_ext_interior): absorption (sigma_a per channel, 1/m), scattering (sigma_s per channel, 1/m), anisotropy (g, [-1, 1]),
	// thin_walled (0 or 1). Stored words: 0 bit 0 thin-walled, bits 1-16 g (offset 16-bit: round(32767 g) + 32767); 1 sigma_a red
	// and green, 2 sigma_a blue and sigma_s red, 3 sigma_s green and blue, each coefficient 16 bits, low first: its float's bits
	// 15-30 rounded (the exponent and 8 mantissa bits, 0.2% relative; (asuint(x) + 0x4000) >> 15 of x clamped to [0, 1e12], exact
	// in integer arithmetic on both sides). Payload p0 = (sigma_a, g), p1 = (sigma_s, thin-walled). 16 bytes, not §11.7's 32: one unit keeps every closure's extension slots at one unit
	// (SLAB_EXTENSION_SLOT_UNITS), and the coefficients and g are all the interior needs (the mean free path is 1 / sigma_t).
	const ExtensionKindModel& ThinFilmExtension();
	const ExtensionKindModel& AnisotropyExtension();
	const ExtensionKindModel& F82Extension();
	//
	// DIFFUSE_TRANSMISSION (OP10.5), a one-unit Interior extension: a thin-walled interior that scatters diffusely, the closure's
	// diffuse transmission (SurfaceInterior's diffuseTransmission). Parameters (node br_ext_diffuse_transmission): weight (t, the
	// share of the diffuse that crosses, [0, 1]), color (the transmitted light's colour, [0, 1]). Stored words: 1 the weight as a
	// unorm16 in bits 0-15, 2 the colour as three 10-bit unorms of sqrt(c), red low. Payload p0 = (colour, weight). Its interior
	// is thin-walled with no medium: a path through it continues on the far side, outside.
	const ExtensionKindModel& InteriorExtension();
	const ExtensionKindModel& DiffuseTransmissionExtension();
	SurfaceExtension MakeDiffuseTransmissionExtension(double weight, Vec3 color, uint32_t closure = 0, double strength = 1.0);
	SurfaceExtension MakeF82Extension(Vec3 tint, double exponent = 5.0, uint32_t closure = 0, double strength = 1.0);
	SurfaceExtension MakeInteriorExtension(const SurfaceInterior& interior, uint32_t closure = 0, double strength = 1.0);
	// SUBSURFACE (OP10.6), a one-unit Interior extension: a volumetric subsurface under a Slab closure. Parameters (node
	// br_ext_subsurface): weight (w, [0, 1]), color (A, the multiple-scattering albedo, OpenPBR's subsurface_color), radius (the mean
	// free path per channel, metres: OpenPBR's subsurface_radius x subsurface_radius_scale), anisotropy (g). Encode converts them
	// (SubsurfaceMediumFromOpenPbr, its HLSL twin in slabExtensionSubsurface.hlsli) and stores INTERIOR's words (sigma_a, sigma_s, g;
	// thin-walled clear) with w as a unorm9 in word 0's bits 17-25 (26-31 are the slot's strength in storage). Payload as INTERIOR's, p1.w = w. Lighting skips it (an Interior
	// extension): the local fallback is the closure's diffuse albedo, which the lowering mixed.
	const ExtensionKindModel& SubsurfaceExtension();
	SurfaceExtension MakeSubsurfaceExtension(double weight, Vec3 albedo, Vec3 meanFreePath, double g, uint32_t closure = 0, double strength = 1.0);
	// SPECULAR_TRANSMISSION (OP10.9), a one-unit Interior extension: dielectric transmission through a Slab closure's specular
	// interface. Parameters (node br_ext_specular_transmission): weight (t, [0, 1]), color (the tint, [0, 1]), dispersion (20 / V_d,
	// [0, 31 / 16]). Stored words: 1 the weight as a unorm16 in bits 0-15 and the dispersion in sixteenths in bits 16-20, 2 the
	// colour as three 10-bit unorms, red low. Payload p0 = (colour, weight), p1.x = dispersion.
	const ExtensionKindModel& SpecularTransmissionExtension();
	SurfaceExtension MakeSpecularTransmissionExtension(double weight, Vec3 color, double dispersion = 0.0, uint32_t closure = 0, double strength = 1.0);
	// An Interior extension's medium at its strength: the coefficients and the diffuse transmission times the strength, g and
	// thin-walled as they are.
	SurfaceInterior ScaledInterior(const SurfaceExtension& e);
	// The F82 model's F at mu (unclamped below: an extreme tint can take it slightly under zero, which the factor clamps).
	Vec3 F82Fresnel(Vec3 f0, Vec3 f90, Vec3 tint, double exponent, double mu);
	SurfaceExtension MakeThinFilmExtension(double factor, double thicknessNm, double ior, uint32_t closure = 0, double strength = 1.0);
	SurfaceExtension MakeAnisotropyExtension(double anisotropy, Vec3 direction, uint32_t closure = 0, double strength = 1.0);
	// KHR_materials_iridescence's I(cosTheta) for a film of `ior` and `thicknessNm` over a base of normal-incidence Fresnel f0, in
	// air (the sample renderer's evalIridescence, its sensitivity fit and XYZ to Rec.709 matrix).
	Vec3 ThinFilmFresnel(double ior, double thicknessNm, Vec3 f0, double cosTheta);
	// The anisotropic GGX's alphas for an isotropic alpha and a KHR anisotropy strength: (alpha_t, alpha_b).
	std::array<double, 2> AnisotropicAlphas(double alpha, double anisotropy);

	// A closure's kind closure (MakeSlabClosure, MakeFuzzClosure, or a registered kind's FromBase of its base and record).
	SurfaceClosure MakeKindClosure(const SlabParameters& p, Vec3 normal = { 0.0, 0.0, 1.0 }, double weight = 1.0, int cover = kSurfaceNoCover);
	// The cover a closure of parameters p makes in a top (its kind's MakeCover), its medium crossed over `crossing` meters.
	SurfaceCover MakeClosureCover(const SlabParameters& p, double crossing, double coverage = 1.0, Vec3 normal = { 0.0, 0.0, 1.0 }, double weight = 1.0,
		int parent = kSurfaceNoCover);
	// A medium's normal-incidence transmittance through `thickness` meters (1 at no thickness); 0 for an opaque closure.
	Vec3 ClosureMediumTransmittance(const SlabParameters& p, double thickness);

	// Shared by kinds: the visible-normal GGX reflection density of l for view v (local frame), and the cosine sampler.
	double GgxReflectionPdf(double alpha, Vec3 l, Vec3 v);
	// The closures' specular sampler (OP10.1): visible normals of the anisotropic GGX (ax along the local x, ay along y) by
	// spherical caps (Dupuy and Benyoub 2023) with Tokuyoshi and Eto 2024's bound, which draws fewer reflections below the
	// horizon (variance 0.15-0.7x Heitz 2018's on isotropic rough lobes, 0.84-0.99x on anisotropic ones; the plan's §11.7
	// OP10.1 notes), and its reflection density of l (local frame). An isotropic lobe passes ax = ay.
	Vec3 SampleGgxVisibleNormalBounded(Vec3 v, double ax, double ay, double u0, double u1);
	double GgxBoundedReflectionPdf(double ax, double ay, Vec3 l, Vec3 v);
	Vec3 SampleCosine(double u0, double u1);

} // namespace slab
