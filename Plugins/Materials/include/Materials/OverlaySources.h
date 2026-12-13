#pragma once
// Overlay sources (Materials_Overhaul_Plan.md §7, OP7.1): surfaces composed over a program's at run time, in the kernel
// (materialKernel.hlsli's compose step), with a weight a policy computes per sample.
//
//   - A source has a name (its id is the FNV-1a 32 of it, as the compiler's overlay plans hold it), a domain, an operator
//     (MixOver or LayerOver) and a static shape (OD19: the closures and covers its surface can have). The shapes of every
//     registered source are the compiler's `overlays` for every program, so each program carries an overlay plan per
//     (source, operator, preset): registering sources changes program identity.
//   - Its HLSL is one function in an include file:
//         bool <function>(MaterialsOverlayQuery q, MaterialsOverlayRecord r, out MaterialsOverlaySample o)
//     which writes the source's surface at the sample (a MaterialsForm, MaterialsOverlayFormFromClosure for one closure) and
//     its signed distance below the source's surface (what the height policy reads); false: no source here.
//     materialOverlay.hlsli declares the types; the set writes the dispatch over its sources (DispatchText), which a host
//     writes as a generated file (ProgramSourceStore::WriteOverlayDispatch) and names in MATERIALS_OVERLAY_DISPATCH.
//   - Domains: Field sources are functions of world position (every consumer composes them, rays included); Screen sources read
//     screen-space data and exist only where the host defines MATERIALS_OVERLAY_SCREEN (primary visibility).
//   - An instance opts in by a record keyed by (its object's stable scene id, kOverlayRecordProgram) in the per-instance record
//     table (MaterialDynamicRecord.h): the source, the weight policy and its parameters, and the source's own parameters
//     (PackOverlayRecord). An object without one is not composed.
//
// Weight policies (OverlayWeight is the CPU twin of surfaceOverlayPolicy.hlsli):
//   Constant  w = weight
//   Height    w = weight * saturate((d - offset - heightScale * h) / band), a step at 0 when band <= 0; d the sample's distance
//             below the source's surface, h the program's blend.height export (0 without one). offset 0 fades a mesh in over
//             `band` below the source's surface (Community Shaders' terrain blend); offset -band over `band` above it (a deposit).
//
// CPU-only; depends on SlabCore alone.

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "SlabCore/MaterialProgram.h"

namespace materials {

	enum class OverlayDomain : uint32_t { Field = 0, Screen = 1 };
	enum class OverlayPolicy : uint32_t { Constant = 0, Height = 1 };

	// The program key of overlay records in the per-instance record table (no program slot reaches it).
	inline constexpr uint32_t kOverlayRecordProgram = 0xFFFFFFFEu;
	// An overlay record's rows: (source id, policy, flags, thickness), the policy's (weight, offset, band, height scale), the
	// source's parameters A and B.
	inline constexpr uint32_t kOverlayRecordRows = 4u;

	struct OverlaySourceDesc {
		std::string name;
		OverlayDomain domain = OverlayDomain::Field;
		slab::OverlayOperator op = slab::OverlayOperator::MixOver;
		slab::NormalForm shape; // weights are ignored
		std::string include;        // the HLSL file holding `function` (an include path a host's compiler resolves)
		std::string function;       // the sample function (see the top of this file)
	};

	// An instance's opt-in.
	struct OverlayBinding {
		std::string source;
		OverlayPolicy policy = OverlayPolicy::Constant;
		float weight = 1.0f;      // the policy's scale (Constant: the weight); LayerOver's coverage
		float offset = 0.0f;      // Height
		float band = 0.0f;        // Height
		float heightScale = 1.0f; // Height: the blend.height export's scale
		float thickness = 0.0f;   // LayerOver: the top's thickness (meters)
		std::array<float, 4> sourceA{};
		std::array<float, 4> sourceB{};
	};

	uint32_t OverlaySourceId(std::string_view name);
	// The binding's record (kOverlayRecordRows rows).
	std::vector<std::array<uint32_t, 4>> PackOverlayRecord(const OverlayBinding &binding);
	// The policy's weight (see the top of this file), float arithmetic as the GPU's.
	float OverlayWeight(OverlayPolicy policy, float weight, float offset, float band, float heightScale, float distance, float blendHeight);

	// One opaque dielectric slab: the shape of a source that is one slab (overlayPlane.hlsli's).
	slab::NormalForm OverlaySlabShape();
	// The module's plane source (MaterialsShaders/include/overlayPlane.hlsli), a Field source: a horizontal plane (world +Y up) at
	// height A.x with one slab, base colour B.rgb, roughness A.y, normal the sample's (A.z > 0.5) or +Y.
	OverlaySourceDesc PlaneOverlaySource(std::string name, slab::OverlayOperator op = slab::OverlayOperator::MixOver);

	class OverlaySourceSet {
	  public:
		// False (error set) when the name is taken, empty, its id collides with another source's, or the shape is empty.
		bool Add(OverlaySourceDesc source, std::string *error = nullptr);
		bool Empty() const { return m_sources.empty(); }
		const std::vector<OverlaySourceDesc> &Sources() const { return m_sources; }
		const OverlaySourceDesc *Find(std::string_view name) const;
		// The compiler's overlays (CompileOptions::overlays), in registration order.
		std::vector<slab::mg::OverlayShape> Shapes() const;
		// The most closures of a source's shape (MATERIALS_KERNEL_OVERLAY_MAX_CLOSURES).
		uint32_t MaxClosures() const;
		// The dispatch's text: the sources' includes and
		//     bool MaterialsOverlayDispatch(uint sourceId, MaterialsOverlayQuery q, MaterialsOverlayRecord r,
		//         out MaterialsOverlaySample o, out uint op)
		// Screen sources inside #if defined(MATERIALS_OVERLAY_SCREEN).
		std::string DispatchText() const;

	  private:
		std::vector<OverlaySourceDesc> m_sources;
	};

} // namespace materials
