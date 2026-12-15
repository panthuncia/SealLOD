#pragma once
// Overlay sources (Materials_Overhaul_Plan.md §7, OP7.1; OP7.6): surfaces of world position composed over the stored surface of
// the objects that opt in, after material evaluation, by the compose pass (MaterialEvaluation.h Stage::Compose,
// materialOverlayCompose.hlsl), with a weight a policy computes per pixel. No program's identity depends on them.
//
//   - A source has a name (its id is the FNV-1a 32 of it), an operator (MixOver or LayerOver), a static shape (OD19: the
//     closures and covers its surface can have; the compose pass's plans are made for it, ProgramRuntime::SetComposeSources) and a
//     near limit: pixels deeper than it (linear view depth, world units; Community Shaders' 1024) do not compose.
//   - Its HLSL is two functions in an include file (OP7.6, the blend study's R1: the weight first, the surface only where the
//     weight is above 0):
//         bool <distanceFunction>(MaterialsOverlayQuery q, MaterialsOverlayRecord r, out float distance, out float3 normal)
//     the sample's signed vertical distance below the source's surface (world +Y; what the policies read) and the source's
//     surface normal there (world, unit; the view-depth policy's local plane); false: no source here;
//         bool <surfaceFunction>(MaterialsOverlayQuery q, MaterialsOverlayRecord r, out MaterialsTree t)
//     the source's surface at the sample (a canonical tree; MaterialsTreeFromClosure for one closure).
//     materialOverlayTypes.hlsli declares the types; the set writes the dispatch over its sources (DispatchText), which a host
//     writes as a generated file (ProgramSourceStore::WriteOverlayDispatch) and names in MATERIALS_OVERLAY_DISPATCH when it
//     compiles the compose pass's field pipelines (MaterialEvaluation.h Options::fieldDefines).
//   - An object opts in by a record keyed by (its stable scene id, kOverlayRecordProgram) in the per-instance record table
//     (MaterialDynamicRecord.h): the source, the weight policy and its parameters, and the source's own parameters
//     (PackOverlayRecord). An object without one is not composed (the sources' default is opt-out; Materials_Blend_Approach_Study.md
//     owner answer 2, the default's flip is R5's). Setting or clearing a record is data: it compiles nothing.
//
// Weight policies (OverlayWeight is the CPU twin of surfaceOverlayPolicy.hlsli):
//   Constant  w = weight
//   Height    w = weight * saturate((d - offset) / band), a step at 0 when band <= 0; d the sample's vertical distance below
//             the source's surface. offset -band fades the source in over `band` above its surface (the band-above look, a
//             deposit). (The program's blend.height export is not read: owner answer 4, until a material needs it.)
//   ViewDepth the same ramp of d_v, the distance from the sample to the source's surface along the view ray (OP7.6b, R4; the
//             blend study §5.2): d_v = d n.y / (n . v), the source locally the plane of its normal n at the sample, v toward the
//             viewer (OverlayViewDistance). Exact on a flat source, approximate on a curved one within a band. offset 0 and a
//             band b give Community Shaders' terrain blend: the source over the part of an object that lies up to b behind its
//             surface along the view, the object above it untouched (the CS look; it needs that buried part visible: the host's
//             depth push, BasicRenderer's terrain near the camera).
//
// Record flags (row 0's flags word, OverlayBinding::flags):
//   kOverlayFlagLightAtSource  the composed pixel is lit where the view ray meets the source's surface (ViewDepth only): the
//                              compose pass gives the host that position (MaterialsHostComposeResolve), which a host with a
//                              resolved scene depth writes there (the CS look's buried part lit as the terrain in front of it).
//
// CPU-only; depends on SlabCore alone.

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "SlabCore/MaterialProgram.h"

namespace materials {

	enum class OverlayPolicy : uint32_t { Constant = 0, Height = 1, ViewDepth = 2 };

	// Overlay record flags (row 0's third word).
	inline constexpr uint32_t kOverlayFlagLightAtSource = 1u;
	// The view-depth policy's floor on n . v (surfaceOverlayPolicy.hlsli MATERIALS_OVERLAY_VIEW_COSINE_FLOOR).
	inline constexpr float kOverlayViewCosineFloor = 1.0e-3f;

	// The program key of overlay records in the per-instance record table (no program slot reaches it).
	inline constexpr uint32_t kOverlayRecordProgram = 0xFFFFFFFEu;
	// An overlay record's rows: (source id, policy, flags, thickness), the policy's (weight, offset, band, 0), the source's
	// parameters A and B.
	inline constexpr uint32_t kOverlayRecordRows = 4u;

	struct OverlaySourceDesc {
		std::string name;
		slab::OverlayOperator op = slab::OverlayOperator::MixOver;
		slab::NormalForm shape; // weights are ignored
		std::string include;          // the HLSL file holding the functions (an include path a host's compiler resolves)
		std::string distanceFunction; // the distance function (see the top of this file)
		std::string surfaceFunction;  // the surface function (see the top of this file)
		float nearLimit = 1024.0f;    // the deepest pixel it composes over (linear view depth, world units)
		// The provider resource sets its functions read (as ProviderRegistration::resources; OP8.2): the host declares them on the
		// compose pass while the source is registered.
		std::vector<std::string> resources;
	};

	// An instance's opt-in.
	struct OverlayBinding {
		std::string source;
		OverlayPolicy policy = OverlayPolicy::Constant;
		float weight = 1.0f;      // the policy's scale (Constant: the weight); LayerOver's coverage
		float offset = 0.0f;      // Height
		float band = 0.0f;        // Height
		float thickness = 0.0f;   // LayerOver: the top's thickness (meters)
		uint32_t flags = 0u;      // kOverlayFlag*
		std::array<float, 4> sourceA{};
		std::array<float, 4> sourceB{};
	};

	uint32_t OverlaySourceId(std::string_view name);
	// The binding's record (kOverlayRecordRows rows).
	std::vector<std::array<uint32_t, 4>> PackOverlayRecord(const OverlayBinding &binding);
	// The distance a policy ramps over (see the top of this file), float arithmetic as the GPU's
	// (surfaceOverlayPolicy.hlsli MaterialsOverlayPolicyDistance): the vertical distance d for Constant and Height, d_v along the
	// view for ViewDepth. normal is the source's (unit), view the unit vector from the sample toward the viewer.
	float OverlayPolicyDistance(OverlayPolicy policy, float distance, std::array<float, 3> normal, std::array<float, 3> view);
	// The policy's weight at a policy distance (OverlayPolicyDistance), float arithmetic as the GPU's.
	float OverlayWeight(OverlayPolicy policy, float weight, float offset, float band, float distance);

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
		// The dispatch's text: the sources' includes and
		//     float MaterialsOverlayNearLimit(uint sourceId)      the source's near limit; 0: no such source
		//     bool MaterialsOverlayDistance(uint sourceId, MaterialsOverlayQuery q, MaterialsOverlayRecord r, out float distance,
		//         out float3 normal, out uint op)
		//     bool MaterialsOverlaySurface(uint sourceId, MaterialsOverlayQuery q, MaterialsOverlayRecord r, out MaterialsTree t)
		std::string DispatchText() const;

	  private:
		std::vector<OverlaySourceDesc> m_sources;
	};

} // namespace materials
