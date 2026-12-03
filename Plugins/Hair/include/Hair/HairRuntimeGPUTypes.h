#ifndef BR_HAIR_RUNTIME_GPU_TYPES_H
#define BR_HAIR_RUNTIME_GPU_TYPES_H

// Runtime-only structs shared by HairPlugin and the hair shaders: what the plugin uploads per instance, a root's frame,
// the guides' simulated state, and what the select, evaluate and raster passes share. Like HairGPUTypes.h this compiles as C++ and HLSL, with the same layout rules. Nothing
// here is stored in a .groom file, so a change needs no schema bump.
//
// HLSL includes HairGPUTypes.h before this file (hairStructs.hlsli).

#ifdef __cplusplus
#include "Hair/HairGPUTypes.h"

namespace br::hair {

// HLSL's float4 and uint3, for HairVolumeGPU (Float4 is HairRodShared.h's too: whichever comes first defines it).
#ifndef BR_HAIR_FLOAT4_DEFINED
#define BR_HAIR_FLOAT4_DEFINED
struct Float4 {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    float w = 0.0f;
};
#endif
struct UInt3 {
    std::uint32_t x = 0u;
    std::uint32_t y = 0u;
    std::uint32_t z = 0u;
};
using float4 = Float4;
using uint3 = UInt3;
#endif

// One groom attached to one scene entity. The bases are rows of the plugin's pooled buffers; a groom's aggregates
// share its cluster rows, its root bindings share its strand rows and its guide strand indices share its guide rows.
struct HairInstanceGPU {
    uint clusterBase; // HairClusterHeader, HairClusterAggregate
    uint clusterCount;
    uint strandBase; // HairStrandRecord, HairRootBinding
    uint strandCount;
    uint guideBase; // HairGuideBinding, guide strand index
    uint guideCount;
    uint pointBase; // HairPackedPoint
    uint pointCount;
    // The instance's first cluster in the cluster state buffer (HAIR_CLUSTER_STATE_*): what its clusters showed of
    // themselves in the last frames. HAIR_INVALID_INDEX: it has none, and its clusters always count as in front.
    uint clusterSeenBase;
    uint perObjectIndex;       // the entity's row of Builtin::PerObjectBuffer: model and previous model matrix
    uint skinningInstanceSlot; // row of SkinningInstanceInfo; HAIR_INVALID_INDEX: the roots follow the entity rigidly
    uint attachBone;           // every root follows this joint; HAIR_INVALID_INDEX: each root's own joints and weights
    float3 baseColor;          // the surface path's placeholder material, which the resolve writes: linear base colour
    float roughness;           // and perceptual roughness. The layered path does not read them.
    // HairGuidePoint: the instance's guide state, one row per point of every guide. The rows are lent to an instance
    // while it is simulated or keeps a shape (HairRuntime's guide rows); HAIR_INVALID_INDEX while it has none, and then
    // HAIR_SIM_FLAG_ENABLED is never set.
    uint guidePointBase;
    // Step S11d: its colliders, colliderListCount (at most HAIR_MAX_COLLIDERS_PER_INSTANCE) entries of Hair.ColliderLists from
    // colliderListBase, each a row of Hair.ColliderStates (the scene's colliders, in world space this frame) with
    // HAIR_COLLIDER_LIST_OWN when the collider follows the instance's own entity.
    uint colliderListBase;
    uint colliderListCount;
    uint simFlags;       // HAIR_SIM_FLAG_*
    // sFrac, the instance's fractional simulation level this frame (HairGuideIsSimulated): above 0 its level 0 guides
    // are simulated, and a guide of level k >= 1 when simLevel >= k + its HairGuideBinding::randomOffset. At the
    // groom's level count every guide is. 0 while HAIR_SIM_FLAG_ENABLED is set: the guides blend back to the rigid pose.
    float simLevel;
    // The fibre's material on the layered path (HairBsdfShared.h): Chiang's parameters, as HairBsdfMaterial has them,
    // and how far a strand's own material may be from them. A strand's absorption is sigmaA times
    // 1 + melaninVariation * r and its longitudinal roughness betaM times 1 + roughnessVariation * r', r and r' in
    // [-1, 1) and fixed for the strand.
    float melaninVariation;
    float roughnessVariation;
    uint guideRestBase; // HairGuideRodRest: the asset's rows, at its HairGuidePointRange offsets (the rod solver's)
    float3 sigmaA;
    float betaM;
    float betaN;
    float alpha; // radians
    float eta;
    // The rod solver's, from the groom's physical material (GroomPhysicalMaterial, HairRod.h): its bend rows' compliance at
    // segments of HAIR_ROD_REFERENCE_LENGTH (s^2; it goes with l^4), GJ / EI, Coulomb friction against the colliders, and
    // the old drag's rate at which a point's velocity goes to the air's (1/s; HairSimFrameGPU::dragModel HAIR_DRAG_MODEL_RATE).
    float rodBendCompliance;
    float rodTwistRatio;
    float staticFriction;
    float kineticFriction;
    float drag;
    // Step S11e (hair.cover; docs/hair.md, "Covering hair (helmets, hats)"): the slot of its collider list that covers it (a helmet's or a
    // hat's), HAIR_INVALID_INDEX for none (these two were step S11d's pads), and HAIR_COVER_*.
    uint coverSlot;
    uint coverFlags;
    // The collective grid (step S5; HairGridShared.h, hairGrid.hlsl): its first cell in Hair.SimGrid, lent for the frame
    // to the simulated instances in turn (an instance whose base or resolution changed between two frames skips the
    // gather once: Hair.GridState); a cube of gridResolution cells a side (0: no grid), each gridVoxel metres, centred on
    // gridCentre (groom space: the middle of the groom's bounds, through the entity's transform) with its origin on whole
    // voxels: it translates with the character and does not turn with it. gridMassScale: mass units (HairGridShared.h) a
    // metre of fibre in groom space stands for, HAIR_GRID_POINT_UNITS over the groom's mean guide point.
    uint gridCellBase;
    uint gridResolution;
    float3 gridCentre;
    float gridVoxel;
    float gridMassScale;
    // Step S7: the asset's first row of Hair.Ties (HairTie), and the ties hair.tie has released (bit per tie).
    uint tieBase;
    uint tieReleased;
    uint coverPinBase; // step S11e: its first row of Hair.CoverPins (one a guide by rank), HAIR_INVALID_INDEX for none (step S11d's pad)
    // Step S9: its first guide row of Hair.SimScratch (HAIR_ROD_SCRATCH_STRIDE float4 a row), lent for the frame to the instances
    // the rod or the cosserat solver simulates, as many rows as the guides the simulate pass covers have; HAIR_INVALID_INDEX:
    // none (an instance of the far tier, simulated by the fast solver). Its crowd tier (HAIR_SIM_TIER_*); how far its
    // render strands are drawn by guided interpolation (hair.sim pgi), 0 to 1, ramped over a tier change so that the
    // strands fade between frame skinning and guided interpolation instead of jumping; a pad.
    uint simScratchBase;
    uint simTier;
    float pgiTierWeight;
    // Stage 4 M0: physical drag (HairDragShared.h; HairDragCoefficients from the groom's material and the medium, hair.medium),
    // per unit mass of one fibre: mu / lambda (1/s), Re per m/s, the share of gravity buoyancy takes off, and the added mass
    // across over the fibre's mass.
    float dragBuoyancy;
    float dragViscousRate;
    float dragReynoldsPerSpeed;
    float dragAddedMass;
    // Stage 4 M1: the share of the free air's velocity relative to the hair that reaches this instance's guides when it has
    // no grid this frame (the far tier): the root mean square of its asset's transmittance over the guide points, as last
    // measured on a gridded instance; 1 before any.
    float airFarTransmittance;
    // Stage 4 M2 (docs/hair.md, "Local airflow (M2)"): how far the guides read the local air field instead of M1's shielded air,
    // 0 to 1, ramped over hair.medium air_fade_seconds as the instance enters or leaves the field (the near tier, with the
    // physical drag and airflow on); the seconds the field steps this frame (0: it holds, this frame); HAIR_AIR_FIELD_*; a pad.
    float airFieldWeight;
    float airFieldSeconds;
    uint airFieldFlags;
    // Step S10a (docs/hair.md, "Physical drag and media (M0)"): the drag's exposure, the share of its fibres' isolated drag a lock
    // of the groom takes (hair.medium exposure; by default measured from the groom's fibre spacing, GroomDragExposure). It scales
    // the drag rates only: the fibre's mass and solid volume the air passes infer from dragViscousRate and dragReynoldsPerSpeed
    // are the fibre's own.
    float dragExposure;
    // Step S10b (docs/hair.md, "Guide contacts"; hair.sim guide_contacts, near tier only): its first row of the contact pool
    // (Hair.Contacts' HAIR_CONTACT_SLOTS slots and Hair.ContactLoad's two rows a guide point, a guide point's row at its asset
    // offset from it), held from frame to frame; HAIR_INVALID_INDEX: no contacts. contactRadiusScale: the metres a guide's lock
    // radius (Hair.GuideContactRadii, groom units) is at the entity's scale, wider by the square root of the share of guides
    // simulated (a guide of fewer stands for a wider lock) and by hair.sim contact_radius. contactMassScale: a guide point's
    // mass in the contacts' units (the groom's mean guide point) per unit of its fibre length (Hair.GuideRestPoints' w), times
    // the groom's fibre over the simulated guides' (they carry the whole groom's weight whatever the level).
    uint contactBase;
    float contactRadiusScale;
    float contactMassScale;
    // Step S11e, the cover's region in the covering collider's mesh space (its entity's units; with HAIR_COVER_*): points above the rim
    // plane (dot(p - coverCenter, coverAxis) in (coverRim, coverTop)) within the ellipsoid of semi-axes coverRadii (the cavity under the
    // shell's inner surface) grown by coverReach are captured in the equip; pinned points are squashed into the ellipsoid shrunk by
    // coverMargin; the evaluate pass hides drawn segments above the rim within it grown by coverShell (HAIR_COVER_CULL). coverFrom and
    // coverTo: the blend's smoothstepped share (equip, or release) at the frame's start and end.
    float coverReach;
    float coverFrom;
    float coverTo;
    float coverTop;
    float coverShell;
    float3 coverCenter;
    float coverRim;
    float3 coverRadii;
    float coverMargin;
    float3 coverAxis;
    uint coverPad;
};

// HairInstanceGPU::coverFlags (step S11e). One phase at a time: EQUIP (points in the region are captured into the instance's pin mask
// and moved into the cavity over the blend), HELD (the mask is fixed; pinned points ride the covering collider), RELEASE (pinned points
// go back to their rigid pose on the head over the blend; then the cover ends). START: the equip's first frame (the stored mask is
// dropped). CULL: the evaluate pass hides drawn segments under the cover (an opaque helmet).
#define HAIR_COVER_EQUIP 1u
#define HAIR_COVER_HELD 2u
#define HAIR_COVER_RELEASE 4u
#define HAIR_COVER_START 8u
#define HAIR_COVER_CULL 16u
#define HAIR_COVER_PHASES (HAIR_COVER_EQUIP | HAIR_COVER_HELD | HAIR_COVER_RELEASE)

// HairInstanceGPU::airFieldFlags (stage 4 M2).
#define HAIR_AIR_FIELD_RESET 1u // this frame the field starts again: the free air everywhere, the bodies' velocity in them
#define HAIR_AIR_FIELD_LIVE 2u  // the instance has a field (its grid holds one); with airFieldSeconds 0 it holds

// HairInstanceGPU::simFlags.
#define HAIR_SIM_FLAG_ENABLED 1u // the guide state is live and the other strands follow it; off: every strand follows its root rigidly
#define HAIR_SIM_FLAG_RESET 2u   // this frame: put every guide back on its rest pose, at rest
// With HAIR_SIM_FLAG_RESET: the instance was simulated before and its guide rows hold the shape it was left in. A guide
// the solver owned then, and that the level still asks for, starts at rest in that shape: every point keeps its offset
// from its rigid pose. The other guides are evaluated from those.
#define HAIR_SIM_FLAG_KEEP_SHAPE 4u
// Not simulated because no view needs it (HairRuntime's OnScreenExtent), though its size on screen would ask for it. Set
// without HAIR_SIM_FLAG_ENABLED. None of its strands should be drawn: the evaluate pass counts those that are
// (HAIR_COUNTER_UNSEEN_STRANDS_DRAWN).
#define HAIR_SIM_FLAG_UNSEEN 8u
// The guides are the rod or the cosserat solver's: their rows have material frames (Hair.GuideFrames), and the evaluate
// pass turns a strand's offsets with them, twist included.
#define HAIR_SIM_FLAG_ROD 16u
// Step S4f: the groom's guides have their own geometry (BuiltGroom::guideRestPoints differ from their strands' points):
// a guide's own strand is then skinned to it by curve parameter like any other strand, not copied point for point.
#define HAIR_SIM_FLAG_OWN_GUIDES 32u
// Step S5: the instance's guides are on their rest pose as this frame starts (it was reset in the last simulated frame): the
// grid pass takes this frame's largest cell mass as the rest frame's (the pressure's threshold).
#define HAIR_SIM_FLAG_GRID_REST 64u
// Step S7: the groom has a rig (ties, pins, bundles): its guides' HairGuideConstraint rows are live (the rod solver's
// pins and ties; the evaluate pass's tie parameters).
#define HAIR_SIM_FLAG_RIG 128u
// Step S9, the crowd's far tier: the instance's guides are simulated by the fast solver although the frame's solver keeps
// material frames (HAIR_SIM_FLAG_ROD stays set): the fast solver then carries the frames onto its segments every frame
// (time-parallel transport, no twist), so the guide-level and evaluate passes read live frames whichever tier it is in, and a
// change of tier moves nothing. Step S17b: also an instance that chose the fast solver (HairInstanceInfo::solver), in any tier.
#define HAIR_SIM_FLAG_FAST_TIER 256u
// Step S9: its Hair.SimScratch rows are not where they were in the frame before (they are lent per frame): the cosserat
// solver's velocity history there starts again.
#define HAIR_SIM_FLAG_SCRATCH_MOVED 512u
// Step S9: the instance left the far tier this frame: the frame's solver takes its guides from the fast solver, whose frames
// were carried without twist dynamics; they start again parallel transported along the strand (no twist), as a promoted
// guide's do, so the rod's twist rows do not release what the carrying wound up.
#define HAIR_SIM_FLAG_TIER_ENTER 2048u
// Step S9: its guides never sleep (a rig's ties under the fast solver, or hair.sim sleep off).
#define HAIR_SIM_FLAG_NO_SLEEP 1024u
// Step S10b: guide contacts this frame (HairInstanceGPU::contactBase): the contact pass found and solved them, and the simulate
// pass takes their loads; with CONTACT_RESET its contact rows are new (or the instance was reset): every slot starts empty.
#define HAIR_SIM_FLAG_CONTACTS 4096u
#define HAIR_SIM_FLAG_CONTACT_RESET 8192u
// Step S11d: its collider list changed this frame (a collider added or replaced, a field built the first time): a collider put into
// the hair pushes its points out by its depth, which the broad phase's growth does not bound, so every guide takes every collider
// this frame (as one beside a collider placed by the teleport rule does).
#define HAIR_SIM_FLAG_COLLIDERS_PLACED 16384u

// HairInstanceGPU::simTier (step S9; docs/hair.md, "Crowd tiers and memory (S9)").
#define HAIR_SIM_TIER_NEAR 0u // the frame's solver (rod by default) with the grid, and guided interpolation when that is on
#define HAIR_SIM_TIER_MID 1u  // the frame's solver with a coarser grid, frame skinning
#define HAIR_SIM_TIER_FAR 2u  // the fast solver (frames carried), no grid

// A strand root's frame in world space. Nothing stores these from frame to frame: every pass that needs a root's frame
// works it out (hairRootFrame.hlsli).
struct HairRootFrame {
    float3 position;
    uint writtenFrame; // the self-check's rows only: low 32 bits of the frame number of the dispatch that wrote the row
    float3 normal;     // unit
    float pad0;
    float3 tangent; // unit; perpendicular to the normal up to what skinning and the model matrix do to the rest frame
    float pad1;
};

// A root's frame this frame and the one the previous frame's matrices give.
struct HairRootFramePair {
    HairRootFrame current;
    HairRootFrame previous;
};

// One root the self-check (hair.selfcheck) asks the GPU for: the root-check pass writes row i of the check buffer from
// row i of this list.
struct HairRootCheckSample {
    uint instanceIndex; // HairInstanceGPU
    uint strandRow;     // groom-relative
};

#define HAIR_ROOT_CHECK_CAPACITY 4096u

// One point of a guide, in world space. A guide (by rank) owns 2^k + 1 consecutive rows from
// guidePointBase + its HairGuidePointRange's offset, k being its cluster's vertex level; row 0 is its root.
// While its instance is simulated every guide's rows are live: a simulated guide's hold its simulated state, and any
// other guide's hold what its parents give it (the guide-level pass), kept so that the solver can take it over as it is.
struct HairGuidePoint {
    float3 position;         // where the point is: simulated, evaluated from the guide's parents, or a blend of the two
    float scratch0;          // the solver's own, within one dispatch
    float3 solverPrevious;   // where the last substep started: velocity is (position - solverPrevious) / solverSeconds
    float scratch1;
    float3 previousPosition; // `position` at the end of the previous frame
    float solverSeconds;     // the length of that substep: a guide takes more, shorter substeps in a frame its root jumps in
    float3 rigid;            // the rest point through this frame's root frame: where the point is without simulation
    float guideBlend;        // row 0 only: seconds into the guide's promotion or demotion blend
    float3 previousRigid;    // the same through the previous frame's root frame
    uint guideState;         // row 0: HAIR_GUIDE_STATE_*. Row 1: HAIR_GUIDE_STAMP of the frame the guide's rows were last written in
};

// What a guide's row 1 holds in guideState: the instance the rows were written for and the frame they were written in
// (its low 22 bits), by the simulate pass or the guide-level pass. Guide rows are lent to instances and taken back, so
// the passes check this and count a mismatch: the evaluate pass that the rows a drawn strand reads were written this
// frame for its instance (HAIR_COUNTER_STALE_GUIDES_DRAWN), the simulate and guide-level passes that the rows a guide
// goes on from were written for its instance in the frame before (HAIR_SIM_METRIC_STALE_GUIDES). A guide has at least
// two points.
#define HAIR_GUIDE_STAMP(instanceIndex, frameNumber) ((((uint)(instanceIndex)) << 22u) | (((uint)(frameNumber)) & 0x3FFFFFu))

// HairGuidePoint::guideState, in a guide's row 0. A guide the simulation level asks for is promoted: simulated from the
// state its rows hold. One it no longer asks for is demoted: still simulated while its state is pulled onto what its
// parents give it, then not. Both blends pull the simulated state toward the evaluated one after each frame's steps, by
// a share that falls from 1 to 0 over a promotion and rises from 0 to 1 over a demotion (HairGuideBlendPull).
#define HAIR_GUIDE_STATE_SIMULATED 1u // the solver owns the rows
#define HAIR_GUIDE_STATE_PROMOTING 2u // simulated, in its promotion blend
#define HAIR_GUIDE_STATE_DEMOTING 4u  // simulated, in its demotion blend
#define HAIR_GUIDE_STATE_CHANGED 8u   // became simulated this frame, or stopped being simulated in the frame before
// Step S9, sleep: the guide's rows did not change this frame and hold no motion (position = previous position, frames
// likewise); set by the simulate pass on a simulated guide that has been at rest long enough with nothing that would move
// it, and by the guide-level pass on an evaluated guide whose parents (or, at level 0, root) are asleep.
#define HAIR_GUIDE_STATE_ASLEEP 16u
// Step S10e: in the guide's last simulated frame a guarded part that ended above the tolerance had started inside a collider
// (HAIR_ROD_GUARD_INSIDE: points it cannot bring out, a root inside one). Its next frame's substep count leaves out its
// fastest point, whose speed the projections inflate in that state (to 64 substeps a frame).
#define HAIR_GUIDE_STATE_FRUSTRATED 32u
// Step S9: a simulated guide's quiet steps in a row (fastest point under HairSimFrameGPU::sleepSpeed, nothing moving it),
// saturating, in bits 16-23.
#define HAIR_GUIDE_STATE_QUIET_SHIFT 16u
#define HAIR_GUIDE_STATE_QUIET_MASK 0xFF0000u

// The most guide levels the runtime handles (the builder's defaults make 4).
#define HAIR_MAX_GUIDE_LEVELS 8u

// Where a guide's rows are, by rank: parallel to the guide bindings, relative to the instance's guidePointBase.
struct HairGuidePointRange {
    uint offset;
    uint count; // 2^k + 1
};

// Step S11d (docs/hair.md, "Colliders"): a collider of the scene, stored once whatever the instances it touches: a capsule from a
// to b in its entity's mesh space (a sphere when they meet), or a mesh field (kind HAIR_COLLIDER_KIND_FIELD: its row `field` of
// Hair.MeshColliders, in the same space). It follows that entity's transform (Builtin::PerObjectBuffer row objectIndex) and, with
// `bone`, that joint of its pose (skinningInstanceSlot); its pose the frame before is the one the simulation bound then
// (Hair.SimPrevious row previousRow; all zeros there: the renderer's previous model). The CPU writes the rows (Hair.SceneColliders),
// the collider pass (hairColliders.hlsl) turns them into Hair.ColliderStates each frame.
struct HairSceneColliderGPU {
    float3 a;
    float radius;
    float3 b;
    uint kind; // HAIR_COLLIDER_KIND_*
    uint objectIndex;
    uint previousRow;
    uint skinningInstanceSlot; // HAIR_INVALID_INDEX: not skinned (bone unused)
    uint bone;                 // HAIR_INVALID_INDEX: the entity's transform
    uint field;                // a field's row of Hair.MeshColliders
    uint pad0;
    uint pad1;
    uint pad2;
};

#define HAIR_COLLIDER_KIND_CAPSULE 0u
#define HAIR_COLLIDER_KIND_FIELD 1u

// Step S11d: a scene collider this frame, in the world (the collider pass's; one row per HairSceneColliderGPU). Its transform's pose
// at the frame's start (the one the simulation bound the frame before; the pose path's start) and at its end (rotation x y z w,
// translation, uniform scale); a capsule's ends at both (a0, b0; a1, b1: the chord the frame's substeps lerp when the transform
// does not turn) and its ends in mesh space (aLocal, bLocal: the pose path's, when it turns); a field's a0/a1 are its mesh space's
// origin. `travel`: the furthest an end (a field: its box's corner, or its own skinning) goes over the frame, 0 unless MOVED. The
// swept box: both ends (corners) at both poses, grown by the radius and the pose path's bulge off the chord (HairBroadBulge).
struct HairColliderStateGPU {
    float3 a0;
    float radius; // world (the end pose's scale)
    float3 b0;
    uint kind;
    float3 a1;
    uint field;
    float3 b1;
    uint flags; // HAIR_COLLIDER_STATE_*
    float4 startRotation;
    float3 startTranslation;
    float startScale;
    float4 endRotation;
    float3 endTranslation;
    float endScale;
    float3 aLocal;
    float travel;
    float3 bLocal;
    float teleport; // how far its transform's origin went over the frame (HAIR_SIM_COLLIDER_TELEPORT)
    float3 sweptLow;
    float skinTravel; // a field's own skinning's share of `travel` (what is left of it when the teleport rule places the field)
    float3 sweptHigh;
    float pad0;
};

#define HAIR_COLLIDER_STATE_MOVED 1u // its transform changed at all this frame (step S11a's HairTransformMoved) or its field was skinned anew
#define HAIR_COLLIDER_STATE_POSED 2u // its transform turned or scaled: it takes the pose path at every substep
#define HAIR_COLLIDER_STATE_READY 4u // a capsule, or a field that holds its cells and is solid (not HAIR_MESH_COLLIDER_FLAG_MEASURE_ONLY)
#define HAIR_COLLIDER_STATE_FIELD_MEASURED 8u // a field read only by the evaluate pass's clearance metric (hair.mesh_collider solve false)

// Step S11d: an entry of an instance's collider list (Hair.ColliderLists): the collider's row, and this bit when it follows the
// instance's own entity (its transform, or its attach bone's): it then starts the frame at the guide's root shift and is never
// placed by the teleport rule (as the instance's own colliders always were).
#define HAIR_COLLIDER_LIST_OWN 0x80000000u
#define HAIR_COLLIDER_LIST_ROW 0x7FFFFFFFu

// Step S8a (docs/hair.md, "Mesh collision (S8a)"): a mesh field, a signed distance field of a scene entity's collision proxy
// (Extensions/MeshCollisionProxy.h) in that entity's mesh space, built on the GPU by the mesh field pass (hairMeshField.hlsl). Step
// S11d: one per entity (and settings), shared by every instance whose collider list names it (a HairSceneColliderGPU of kind
// field), queried as one more collider by the simulate pass and by the evaluate pass's clearance metric. The field is
// HairMeshFieldShared.h's: resolutionX * Y * Z cells (x fastest), cell (i, j,
// k) centred at origin + (i + 0.5, j + 0.5, k + 0.5) * voxel, each a uint2 of Hair.MeshFields (asuint(signed distance, mesh
// units), nearest proxy triangle). A skinned entity's field is built again in every frame its pose changed while an
// instance that lists it is simulated, into the other of two slots: previousFieldBase then holds the frame before's, and a query lerps
// the two by the substep's frame share; otherwise both name the same cells.
struct HairMeshColliderGPU {
    float3 origin;
    float voxel;
    uint resolutionX;
    uint resolutionY;
    uint resolutionZ;
    uint fieldBase;
    uint previousFieldBase;
    uint vertexBase;    // Hair.MeshVertices (HairMeshVertexGPU)
    uint vertexCount;
    uint triangleBase;  // Hair.MeshTriangles (HairMeshTriangleGPU)
    uint triangleCount;
    uint skinnedBase;   // Hair.MeshSkinned: a float4 a vertex (its mesh-space position) as built this frame
    uint previousSkinnedBase; // and as built the frame before (skinnedBase when it was not built again)
    uint objectIndex;   // the entity's row of Builtin::PerObjectBuffer
    uint previousRow;   // its entity's row of Hair.SimPrevious (step S11d: the scene collider's previousRow; for dumps)
    uint skinningInstanceSlot; // HAIR_INVALID_INDEX: not skinned (the rest positions are the field's)
    uint flags;         // HAIR_MESH_COLLIDER_FLAG_*
    float travel;       // mesh units: the furthest any proxy vertex moved in mesh space since the frame before (skinning)
    float closeRadius;  // step S10c, mesh units: the field closed by this (HairMeshCloseReach; 0: not closed)
    uint pad0;
    uint pad1;
    uint pad2;
};

#define HAIR_MESH_COLLIDER_FLAG_READY 1u // the field holds this collider's cells (built at least once at this box)
// Measured, not collided with (hair.mesh_collider solve false): the evaluate pass's clearance metric reads it, the simulate pass
// does not (a comparison of capsules against the mesh they stand for).
#define HAIR_MESH_COLLIDER_FLAG_MEASURE_ONLY 2u

// A proxy vertex at rest (mesh space) and its first four skin influences.
struct HairMeshVertexGPU {
    float3 position;
    uint pad0;
    uint joints[4];
    float weights[4];
};

// A proxy triangle: its corners (collider-relative vertex rows).
struct HairMeshTriangleGPU {
    uint a;
    uint b;
    uint c;
    uint pad0;
};

// Step S11d: an instance's collider list holds at most this many (a guide's broad phase keeps them in a uint mask). The scene's
// colliders are HairCapacities::sceneColliders.
#define HAIR_MAX_COLLIDERS_PER_INSTANCE 32u

// Step S15a, the split kernels (hairSimulateSplitState.hlsli): a guide's thread state (HAIR_SPLIT_THREAD_WORDS uints and two float3) and
// a simulation group's record of its group memory (uints: HAIR_SPLIT_GUIDE_FIELDS a guide, then the group's own words).
#define HAIR_SPLIT_THREAD_WORDS 51u
#define HAIR_SPLIT_GUIDE_FIELDS 56u
// A group of g guides has HAIR_SPLIT_RECORD_WORDS(g) words (64 guides, the team kernel's groups: D3D12's 32 KB of group memory leaves no room for
// more); the split kernels hold at most HairCapacities::splitGuides guides a frame. 
#define HAIR_SPLIT_RECORD_WORDS(guides) (HAIR_SPLIT_GUIDE_FIELDS * (guides) + 32u + (guides))
// The rounds of part kernels (at most HAIR_SPLIT_MAX_ROUNDS, and the Finish kernel's after them): a block of dispatch arguments each
// (three D3D12_DISPATCH_ARGUMENTS: tail, cooperative solve, serial solve), in two buffers by the round's parity.
#define HAIR_SPLIT_MAX_ROUNDS 64u
#define HAIR_SPLIT_ARGS_BLOCK 12u
#define HAIR_SPLIT_ARGS_WORDS ((HAIR_SPLIT_MAX_ROUNDS + 1u) * HAIR_SPLIT_ARGS_BLOCK)

// Step S16c, the team kernel's guide order (hairSimulateOrder.hlsli; hair.sim team_order): Hair.SimOrder, two uints a guide row
// (HairCapacities::guidePoints) from HairInstanceGPU::guidePointBase: the guide's cost in the frame before (by rank) and the rank of the guide a
// group slot takes (by slot). A cost's bucket: quarter octaves from HAIR_ORDER_COST_FLOOR (bucket 1) up; 0 is a guide that took no frame.
#define HAIR_ORDER_WORDS(guideRows) (2u * (guideRows))
#define HAIR_ORDER_BUCKETS 64u
#define HAIR_ORDER_COST_FLOOR 16u

// One thread group of a simulation dispatch that covers several instances: its 64 threads work on guides
// [firstRank, firstRank + count) of one instance. The CPU writes the frame's groups (HairFramePlan says which rows each
// dispatch covers), so a dispatch's size follows the guides that have work and not the instances in the scene.
struct HairSimGroup {
    uint instanceIndex; // HairInstanceGPU
    uint firstRank;
    uint count; // at most 64
    uint guides; // step S16c: the simulate dispatch's rows: the guides its groups of the instance cover (the instance's last row's end)
};

// A guide takes as many substeps in a frame as keep its root's travel per substep, its fastest point's and every
// collider's (the furthest either end of its axis goes), under this many metres, and at least the ones asked for
// (HairSimFrameGPU), up to HAIR_SIM_MAX_SUBSTEPS: a root, a collider or a point that covers a segment's length in one
// substep tears at the strand, and a collider that moves further than its radius in one passes through a point
// (docs/hair.md, "Simulation machinery").
#define HAIR_SIM_SUBSTEP_TRAVEL 0.008f
#define HAIR_SIM_MAX_SUBSTEPS 64u
// Step S10e: a body (or another entity's mesh field) whose origin goes further in a frame than the substeps can follow is put
// where it is instead of swept through the hair (hairSimulate.hlsl).
#define HAIR_SIM_COLLIDER_TELEPORT (HAIR_SIM_SUBSTEP_TRAVEL * HAIR_SIM_MAX_SUBSTEPS)

// The one row of the simulation's frame buffer, uploaded every frame.
struct HairSimFrameGPU {
    uint stepCount;      // fixed steps to take this frame: 0 when the frame's time has not filled a step yet
    uint substeps;       // per step
    float stepSeconds;   // one fixed step
    float time;          // simulated seconds before this frame's steps: the gust's clock
    float3 gravity;      // m/s^2
    uint fastRestRows;   // step S17e: the fast solver's rest rows start this far into Hair.GuideRestPoints (its second half; the retired damping's slot)
    float3 wind;         // m/s
    float gustAmplitude; // the wind's speed varies by this share of itself
    float gustFrequency; // Hz
    float stretchCompliance; // XPBD, s^2 (per unit mass): 0 is inextensible
    float bendCompliance;    // retired in step S17c (the fast solver takes the groom's: HairInstanceGPU::rodBendCompliance)
    float friction;          // retired in step S17c (the fast solver takes the groom's kinetic friction)
    float collisionMargin;   // metres kept between a point and a collider's surface
    float teleportDistance;  // a root that moved further than this in one frame puts its guide back on the rest pose
    float shapeCompliance;   // XPBD, s^2: of the pull toward the rigid pose at the tip; it falls to 0 at the root
    float promoteSeconds;    // simulation LOD: how long a promoted guide's blend from its evaluated state takes
    float demoteSeconds;     // and a demoted guide's blend back onto it
    uint frameNumber;        // HairFrameGPU's: the frame the root frames of this frame's guides were written in
    uint solver;             // HAIR_SOLVER_*
    // The rod solver's (hairRod.hlsli). shapeCompliance above is its anchored pull; its material is the instance's.
    float inertiaScale;          // share of the root's acceleration the strand feels: 1 is physical, 0 moves with the root
    float maxSpeed;              // m/s: a point's speed relative to its root's motion is clamped to this; 0: no clamp
    float rodBendCompliance;     // > 0: every instance's bend compliance at 1 cm segments (s^2) in place of its material's
    // The simulation trace (Hair.SimTrace, hair.trace): HAIR_SIM_TRACE_MODE_*, and the speed above which the first guide
    // is taken in HAIR_SIM_TRACE_MODE_AUTO.
    uint traceMode;
    float traceSpeed;            // m/s
    // The cosserat solver's (hairCosserat.hlsli): its sweeps a substep, its stretch stiffness over 4 k~_bt / l^2, the exact
    // stretch solves after the sweeps, and HAIR_COSSERAT_FLAG_*.
    uint cosseratIterations;
    float cosseratStretchRatio;
    uint cosseratStretchPasses;
    uint cosseratFlags;
    uint testFlags; // HAIR_SIM_TEST_*
    // The collective grid (step S5), in a frame the grid pass runs: the PIC share (HairGridPicShare of hair.sim grid_pic over
    // the simulated seconds since the grid last acted), the pressure step (hair.sim grid_pressure, m/s^2, times those seconds:
    // m/s), the pressure's threshold, a multiple of the largest cell mass of the instance's rest frame (Hair.GridState), and
    // this frame's own seconds (the entity's motion over it gives the instance's reference velocity, hairGrid.hlsli). 0 and 0:
    // the grid is measured only, and the simulate pass does not read it.
    float gridPicShare;
    float gridPressureStep;
    float gridThreshold;
    float gridFrameSeconds;
    // Step S9: the fast solver's shape pull for the instances of the far tier (shapeCompliance above is then the frame's
    // solver's); sleep: the speed (m/s) under which a guide's fastest point counts as at rest (0: no guide sleeps), and the
    // quiet steps in a row after which it sleeps (bits 0-7) and HAIR_SIM_SLEEP_* (above them).
    float fastShapeCompliance;
    float sleepSpeed;
    uint sleepControl;
    // Stage 4 M0: the drag (HAIR_DRAG_MODEL_*), where the air's velocity comes from (HAIR_WIND_SOURCE_*: hair.sim wind, or the
    // ProceduralWind plugin's field through Builtin::DynamicWind::FrameState when it is in the graph and blowing), and the
    // air speed (m/s) its field gives at strength 1 and exposure 1 (its strength is a forcing scale, not a speed).
    uint dragModel;
    uint windSource;
    float proceduralWindSpeed;
    // Stage 4 M1 (docs/hair.md, "Volumetric wind and shielding (M1)"), with the physical drag only: HAIR_SIM_AIR_*; the artist
    // scale on the fibres' optical depth (hair.medium shield_scale; 0: no shielding, the grid's air pass does not run) and the
    // medium's kinematic viscosity (m^2/s).
    uint airFlags;
    float airShieldScale;
    float airKinematicViscosity;
    float airDensity; // kg/m^3: the medium's (the momentum the air loses, a measure)
    // Stage 4 M2 (docs/hair.md, "Local airflow (M2)"): vorticity confinement's strength (epsilon, of the voxel), the pressure
    // solve's red-black Gauss-Seidel sweeps and over-relaxation, and the speed (m/s) under which the air counts as still: a
    // field quieter than it, with still hair and no wind, does not step, and a guide whose points see air faster than it
    // relative to them does not sleep.
    float airVorticity;
    uint airPressureIterations;
    float airOverRelaxation;
    float airSleepSpeed;
    // Stage 4 M3: the sponge's strength next to the far field (1/s at the outermost solved layer; 0: none). docs/hair.md says why.
    float airSponge;
    // Step S10d (docs/hair.md, "Collective grid (S5)"): HAIR_SIM_GRID_*.
    uint gridFlags;
};
// HairSimFrameGPU::gridFlags (step S10d).
#define HAIR_SIM_GRID_SKIP_HELD 1u // a point its colliders pushed on in the last substep (a normal reaction) takes no PIC change
// HairSimFrameGPU::airFlags (stage 4 M1).
#define HAIR_SIM_AIR_DRAG_IN_SOLVE 1u // the drag in the rod solve's mass (HairDragSolveWeight): its solve, the stretch passes, the pull
// Stage 4 M3 (docs/hair.md, "Anisotropic porous coupling (M3)"), with the local air field: the grid splats the orientation tensor
// of the field's instances, their exchange takes the resistance tensor, and their guides the fibre array's drag.
#define HAIR_SIM_AIR_POROUS 2u
// Step S10a (hair.medium exposure "groom"): each guide point's drag takes its guide's exposure (GroomDragExposure; the high half
// of Hair.GuideRodRest's `mass`, HairRodRestExposure) instead of the instance's HairInstanceGPU::dragExposure, and the porous
// field's grid splats the orientation tensor weighted by it (the exchange then takes the cell's mean, the tensor's trace over
// its fibre volume).
#define HAIR_SIM_AIR_GUIDE_EXPOSURE 4u
// HairSimFrameGPU::dragModel (stage 4 M0).
#define HAIR_DRAG_MODEL_PHYSICAL 0u // HairDragShared.h: Lamb's and White's cylinder drag across, half the viscous part along, buoyancy
#define HAIR_DRAG_MODEL_RATE 1u     // stage 3's: the groom's exponential rate (GroomPhysicalMaterial::drag), half of it along, no buoyancy
// HairSimFrameGPU::windSource (stage 4 M0).
#define HAIR_WIND_SOURCE_HAIR 0u       // hair.sim wind with its gust (HairWind)
#define HAIR_WIND_SOURCE_PROCEDURAL 1u // the ProceduralWind field where the plugin is present and blowing (strength above 0), else HairWind
// HairSimFrameGPU::sleepControl's flags (step S9).
#define HAIR_SIM_SLEEP_STEPS_MASK 0xFFu
#define HAIR_SIM_SLEEP_WAKE_ALL 0x100u // a global control changed this frame (gravity, the wind, its gust): every guide wakes
#define HAIR_SIM_SLEEP_GUSTY 0x200u    // the wind changes every frame (a gust on a wind): no guide sleeps

// The collective grid's state per instance (Hair.GridState, step S5), written by the grid pass: where its grid was in the
// frame it was filled in (the frame number, the cell base and resolution it had then, the origin), that frame's seconds
// (HairSimFrameGPU::gridFrameSeconds) and the largest cell mass of the instance's rest frame, the
// first it was filled in after a reset (the pressure's threshold is a multiple of it). The simulate pass gathers from the
// grid only when it was filled this frame at the base and resolution the instance has now.
struct HairGridStateGPU {
    float3 origin;
    float frameSeconds;
    uint frame;
    uint cellBase;
    uint resolution;
    uint restMassMax;
    // Stage 4 M2: the origin the air field's cells were last written at (the field shifts to the grid's origin when it steps:
    // the advection's remap); whether its last step left it quiet (the splat pass sets it from airDisturbanceMax: no
    // disturbance of the free air over hair.medium air_sleep_speed); the fastest hair in the grid this frame (the measure pass;
    // mm/s, the world's velocity, not less the reference); the fastest disturbance the field's last step left (mm/s).
    float3 airOrigin;
    uint airQuiet;
    uint hairSpeedMax;
    uint airDisturbanceMax;
    uint airPad0;
    uint airPad1;
};

// HairSimFrameGPU::testFlags: for tests and measurements, off unless asked for.
// Count the point substeps in which a collider passed through a point (HAIR_SIM_METRIC_TUNNELS; hairSimulate.hlsl's HairTunnelled;
// the rod solver's only).
#define HAIR_SIM_TEST_COUNT_TUNNELS 1u
// The rod solver without its sag-free rest state: the groomed shape is the rest shape and gravity bends it, so what
// holds a strand up is its stiffness and what it lies on (docs/hair.md, "The rest state").
#define HAIR_SIM_TEST_PLAIN_REST 2u
// The rod solver's friction as step S1 built it, after the solve only, and not static friction inside the solve as
// well (hair.sim rod_stick false, the default; docs/hair.md, "The rod solver" has why both are there).
#define HAIR_SIM_TEST_NO_STICK 4u
// Bits 8 to 256 were steps S4b to S4d's options (exact bend rows, contact admission, the fold-aware bend, the bounded
// stretch correction, the pose path, the smoothed path); since step S4e the rod always has all of them but the smoothed
// path, which is gone. Older traces may still carry the bits.
// Step S4e (docs/hair.md, "The rod solver"), off unless asked for, with rod_stick: friction through the
// rod's solve and its stretch passes (hair.sim rod_friction_solve): a held point that leaves its friction cone slides with
// kinetic friction as an impulse of the next solve, held points are anchors of the stretch passes, and a stretch row
// between two points the solve cannot move is left out with its residual as a demand on their holding.
#define HAIR_SIM_TEST_FRICTION_SOLVE 512u
// Step S10a (docs/hair.md, "The rod solver"; hair.sim rod_guarded): the guarded substep (HairRodShared.h's HAIR_ROD_GUARD_*):
// a forecast that halves a substep before its solve, extra stretch passes while they make progress, and a substep taken back
// whole and halved when it still ends above the strain tolerance. Off: the arithmetic is the plain substep's, bit for bit.
#define HAIR_SIM_TEST_GUARDED 1024u
// Step S10e (docs/hair.md, "Mesh collision"; hair.sim rod_field_faces): a point on one face of a mesh field's valley that the
// rod's solve takes into the field under a face more than 10 degrees away (S10e: 30) has that face admitted as a second contact normal
// (hairRod.hlsli, HAIR_ROD_FACE_ADMITTED).
#define HAIR_SIM_TEST_FIELD_FACES 2048u
// Step S11b (hair.sim broad_check, BR_HAIR_BROAD_CHECK): also test the colliders each guide's broad phase left out, where contacts
// are tested, and count the contacts they would have made (HAIR_SIM_METRIC_BROAD_MISSES); nothing else changes.
#define HAIR_SIM_TEST_BROAD_CHECK 4096u
// Step S12a (hair.sim rod_goal_outside, BR_HAIR_ROD_GOAL_OUTSIDE; off by default): the rod's shape pull goal is put out of the guide's
// colliders it lies in (HAIR_ROD_GOAL_SWEEPS, hairSimulate.hlsl's HairRodGoalOutside). Off: the goal is the rigid pose, as before.
#define HAIR_SIM_TEST_GOAL_OUTSIDE 8192u
// Step S12a (hair.sim rod_frame_velocity, BR_HAIR_ROD_FRAME_VELOCITY; on by default): a rod guide whose points moved less over the
// frame than the sleep speed would take them, while its last substep was faster, ends the frame with its motion over the frame as its
// velocity (a substep-scale cycle that leaves the drawn frame-end state still: it can then sleep). Off: as before.
#define HAIR_SIM_TEST_FRAME_VELOCITY 16384u
// Step S12c (hair.sim rod_segment_contact, BR_HAIR_ROD_SEGMENT_CONTACT; off by default): segment contact against capsules for the rod
// (hairSimulate.hlsl's HairRodSegmentContacts): a segment a capsule thinner than it comes into is pushed out by its two points, and
// before the solve those points take the push's side as a contact plane. Off: points only collide, as before.
#define HAIR_SIM_TEST_SEGMENT_CONTACT 32768u
// Step S12c (hair.sim rod_segment_contact_post, with rod_segment_contact; off): the segments pushed out again after the last stretch
// pass (positions only). Measured: no segment ends a frame inside, but the pushes the stretch passes do not see raise peaks (a 4 mm
// capsule through hair: 7.3 m/s and 1.1% strain against 1.8 m/s and 0.21% without).
#define HAIR_SIM_TEST_SEGMENT_CONTACT_POST 65536u
// Steps S16b-S16d (hair.sim rod_frames_settle, rod_stretch_skip; on, the team and split kernels in a frame with sorted guides): end the frames' update after a step that
// turned no frame more than HAIR_ROD_TWIST_SETTLE; leave out a stretch pass after the first while the guide's largest |strain| after its
// last pass is at most HAIR_ROD_STRETCH_SKIP and no collision pass moved it since. Both change results (at the 1e-4 rad and 2e-5 level).
#define HAIR_SIM_TEST_FRAMES_SETTLE 131072u
#define HAIR_SIM_TEST_STRETCH_SKIP 262144u
// Step S17e (hair.sim fast_sag_free false, a test): the fast solver without its sag-free rest state, on the rod's rows' stiffness (S17d2's).
#define HAIR_SIM_TEST_FAST_PLAIN_REST 524288u

// HairSimFrameGPU::cosseratFlags.
#define HAIR_COSSERAT_FLAG_SAG_FREE 1u // the sag-free rest state (prestressed directors, turned rest joints)
#define HAIR_COSSERAT_FLAG_FUSED 2u    // one sweep an iteration over positions and orientations together (hairCosserat.hlsli)

// The simulation trace (Hair.SimTrace, float4 rows; hair.trace, hair.dump {buffer: "sim_trace"}): every substep of one
// guide, for finding out what a guide that will not come to rest is doing. HAIR_SIM_TRACE_HEADER_ROWS rows of header,
// then HAIR_SIM_TRACE_POINT_ROWS rows a point a substep, the substeps one after another, until the buffer is full.
//   header row 0 (uint bits): state (HAIR_SIM_TRACE_STATE_*), instance row, guide rank, point count;
//   header row 1 (uint bits): substeps written, the frame the guide was taken in, the frame of the last substep written,
//     the header's rows (HAIR_SIM_TRACE_HEADER_ROWS; 0 in traces before step S4c, which had 2 header rows, no meta rows
//     and 8 rows a point).
//   header rows 2 .. (HAIR_SIM_TRACE_META_ROWS of them; step S4c, the rod solver's, written as the trace starts): what a CPU
//     replay needs to rebuild the guide without its groom (HairRodReplay.cpp in the tests):
//     meta 0: bend compliance at 1 cm (s^2), GJ / EI, force scale (gravity over the build gravity; 0 without the sag-free
//             rest state), the entity's scale;  1: collision margin, mu_s, mu_k, drag (1/s);
//     2: shape pull compliance, test flags (HAIR_SIM_TEST_*, uint bits), max speed, inertia scale;  3: gravity, substep seconds;
//     4: the root's orientation (groom rest space -> world, quaternion v, w);  5: the fallback direction, collider count (uint bits);
//     6 + 2c, 7 + 2c (c < HAIR_MAX_COLLIDERS_PER_INSTANCE): collider c in the world, a and radius, b and its frame (uint bits);
//     22 + 3i .. 24 + 3i (point i): its groom-space rest point and stiffness factor (HairGuideRodRest's), its rest row's
//     bend and tension, its rigid position in the world and the rest row's twist (before the entity's scale).
//   a point's rows in a substep: 0 position after integration and the shape pull, w substep seconds;
//     1 after the colliders' projection before the rod solve, w the frame number (uint bits);
//     2 after the solve (the rod's combined solve; `current`'s bend sweep), w the substep within the frame;
//     3 at the substep's end, w the smallest gap to a collider's surface plus the margin there (1e6 without colliders);
//     4 solverPrevious at the end (velocity = (row 3 - row 4) / substep seconds), w 1 when the point is on a collider's surface (its contact band);
//     5 the rod solve's first contact normal (0 for a free point), w the normal part of the move the last solve gave the
//       point before the contact filter took it out (positive: away from the collider; such a contact is let go of);
//     6 the rod solve's multipliers (bend, bend, stretch, twist rows of this point);
//     7 the material frame of the segment that starts at the point, at the substep's end (zero for the last point);
//     8, 9, 10 (step S4c) after the rod's stretch passes 1, 2 and 3, w the point's normal reaction so far (metres);
//     11 (step S4c) the last solve's normal reaction (metres), the point's contact state (1 held by static friction, 2 slid,
//       4 admitted by the solve: a contact the solve crossed), the solves the substep took, the contacts it admitted;
//     12 (step S10a, rod with physical drag) the air the point's integration took (m/s, after shielding or the local field),
//       w the drag rate across at the substep's start (1/s, with the exposure);
//     13 (step S10a) the drag's change of the point's velocity over the substep (m/s; the move less the old one and gravity's
//       part, over h), w the speed of the air relative to the point at the substep's start (m/s).
//   (Traces before step S10a had 12 rows a point.)
#define HAIR_SIM_TRACE_MODE_OFF 0u
#define HAIR_SIM_TRACE_MODE_GUIDE 1u  // the guide hair.trace names, from the frame after the command
#define HAIR_SIM_TRACE_MODE_AUTO 2u   // the first guide whose fastest point ends a frame above traceSpeed
#define HAIR_SIM_TRACE_MODE_STRAIN 3u // the first guide whose largest segment strain ends a frame above traceSpeed (step S4c)
#define HAIR_SIM_TRACE_STATE_ARMED 0u
#define HAIR_SIM_TRACE_STATE_TRACING 1u
#define HAIR_SIM_TRACE_STATE_FULL 2u
#define HAIR_SIM_TRACE_META 2u        // the first meta row
#define HAIR_SIM_TRACE_META_ROWS 224u
#define HAIR_SIM_TRACE_META_COLLIDERS 6u
#define HAIR_SIM_TRACE_COLLIDERS 8u // the trace's meta rows hold the first eight of the instance's colliders
#define HAIR_SIM_TRACE_META_POINTS 22u
#define HAIR_SIM_TRACE_HEADER_ROWS 226u // 2 + HAIR_SIM_TRACE_META_ROWS
#define HAIR_SIM_TRACE_POINT_ROWS 14u
#define HAIR_SIM_TRACE_ROWS 1048576u // 16 MB

// HairSimFrameGPU::solver.
#define HAIR_SOLVER_FAST 0u     // ("current" before step S17c) XPBD: one bend sweep, the anchored shape pull, the exact stretch solve (hairSimulate.hlsl)
#define HAIR_SOLVER_ROD 2u     // Kirchhoff rod with material frames and twist, sag-free, collisions in the solve (hairRod.hlsli)
#define HAIR_SOLVER_COSSERAT 3u // Stable Cosserat Rods: Gauss-Seidel position and closed-form orientation sweeps (hairCosserat.hlsli)

// The one row of the frame-state buffer, uploaded every frame that has an active instance.
struct HairFrameGPU {
    uint frameNumber;
    float lodErrorPixels; // strands of a cluster are all drawn while they are at least this far apart on screen
    float maxWidthScale;  // wMax: the most a drawn strand is widened to make up for dropped ones
    float minDetail;      // lMin: the lowest detail level a cluster takes
    float forceDetail;    // > 0: every cluster takes this detail level, whatever its distance
    float segmentPixels;  // vertex LOD: the length on screen a drawn segment aims for
    uint visibleClusterCapacity; // rows of the visible-cluster list
    uint poolVertexCapacity;     // rows of the strand pool
    uint coverageMode;       // HAIR_COVERAGE_*: how the rasterizer treats a strand thinner than its one-pixel footprint
    uint coverageAccumulate; // not 0: the rasterizer adds every segment's coverage into the coverage target
    float detailExponent;    // the detail level is (strand spacing / lodErrorPixels) to this power: 1 spacing, 2 area
    uint renderPath;         // HAIR_PATH_*: how hair gets into the frame
    // The layered path (HAIR_PATH_LAYERED).
    float depthAlpha;         // composite: a pixel whose hair alpha is at least this takes hair's depth and motion vector
    float coverageSaturation; // raster: the coverage target stops taking adds at this many pixels' worth; 0: never
    float reactiveStrength;   // composite: scale of the upscaler's reactive mask; 0: the mask is all zero
    float reactivePixels;     // ... a hair pixel is fully reactive when hair and background motion differ by this many pixels
    float ambientScale;       // shade: scale of the environment term
    uint lightLookup;         // shade: HAIR_LIGHTS_*
    uint shadeMask;           // shade: HAIR_SHADE_*, what a vertex's colour is the sum of
    // The density volumes (HairVolumeGPU): the layered path's self-shadowing and multiple scattering.
    uint volumeFlags;         // HAIR_VOLUME_FLAG_*; 0: no volume is built or read, and hair is lit as without one
    uint volumeSteps;         // shade: samples of a march toward a light
    uint volumeEnvironmentSteps; // ... and toward one of the environment's directions
    float volumeBias;         // shade: voxels a march skips at its start, where the vertex's own neighbours are
    float volumeDensityFactor; // shade: Zinke et al.'s d_f and d_b, the share of a fibre's surroundings that holds hair
    uint volumeScalpDepth;    // voxelize: voxels of the opaque shell marked under every root; 0: none
    uint volumeInstanceCount; // rows of the volume buffer in use: one per instance row
    // Shadow casting (hairShadow.hlsl): hair in the sun's virtual shadow map.
    uint shadowFlags;           // HAIR_SHADOW_FLAG_*; 0: hair casts no shadow, and hair is lit exactly as without
    float shadowDetailScale;    // a shadow texel counts as this many when the shadow view picks its level of detail
    float shadowForceDetail;    // > 0: every cluster takes this detail level in the shadow view
    uint shadowClusterCapacity; // rows of the shadow cluster list
    uint shadowPoolCapacity;    // rows of the shadow pool
    float shadowReceiverBias;   // shade: metres an opaque occluder inside a groom's box must be nearer the sun than a vertex to shadow it
    // The culled rasterizer (hairRasterCulled.hlsl), the layered path's.
    uint rasterFlags;           // HAIR_RASTER_FLAG_*; 0: the direct rasterizer (hairRaster.hlsl) draws the layered path
    uint rasterItemCapacity;    // rows of the first pass's item list
    uint saturationUnits;       // HAIR_RASTER_FLAG_OCCLUDE_SATURATED: the near coverage (HAIR_COVERAGE_UNIT) at which a pixel hides what is behind its split depth
    // Select: a cluster that drew no pixel in the last frames (behind the head, or behind hair that hides it) is drawn
    // at this fraction of its detail level. Its scale moves toward that by detailRateDown a frame, and back to 1 by
    // detailRateUp a frame once it draws a pixel.
    float hiddenDetail;
    uint clusterSeenCapacity;   // clusters the cluster state buffer holds
    float hintDecay;            // the first pass's guess keeps this share a frame of how far it is past the newest tile depth; 0: the last frame's depths alone
    float detailRateUp;
    float detailRateDown;
    uint guideView; // step S4f: not 0, the select pass keeps each cluster's guide strands only (HAIR_DEBUG_VIEW_GUIDES)
    // Step S8b: physically guided interpolation of render strands (HairInterpShared.h), main view, rod guides only.
    uint pgiFlags;       // HAIR_PGI_FLAG_*; 0: every render strand is frame skinned (HairSkinToGuideFrames)
    float pgiDrift;      // the drift correction's share toward the frame-skinned strand
    float pgiPenalty;    // the penalty's gain; 0: no penalty
    float pgiMargin;     // metres off the colliders' surfaces the penalty keeps a strand
    float pgiNearLevels; // a cluster drawn within this many vertex levels of its stored level is guided; one level below that it fades to skinned
    uint pgiPad0;
    uint pgiPad1;
};

// HairFrameGPU::pgiFlags.
#define HAIR_PGI_FLAG_ENABLED 1u
// The guides' turn a segment takes: from their interpolated frames at its middle and the last one's (HairGuideFrameAt), not
// from their joints' turns interpolated (HairGuideTurnAt).
#define HAIR_PGI_FLAG_FRAMES 2u
// Step S9 (hair.sim pgi_fast): one sweep, previous positions from the frame-skinned strand's moved by this frame's guided offset,
// and the frame-skinned strand sampled coarsely (hairSelectEvaluate.hlsl).
#define HAIR_PGI_FLAG_FAST 4u
// HAIR_PGI_FLAG_FAST: the frame-skinned strand (the drift's target and the previous positions' base) is sampled every this many
// stored points, or every drawn vertex when they are further apart, and taken along the chord in between.
#define HAIR_PGI_SAMPLE_POINTS 4u

// HairFrameGPU::rasterFlags.
#define HAIR_RASTER_FLAG_CULLED 1u            // the culled rasterizer draws the layered path
// A footprint pixel a strand covers whole (coverage 1) adds HAIR_COVERAGE_OPAQUE to the pixel's coverage, not 1: nothing
// shows through it, so whatever is behind it adds nothing, wherever among the pixel's strands it is.
#define HAIR_RASTER_FLAG_OPAQUE_COVERAGE 2u
#define HAIR_RASTER_FLAG_OCCLUDE_OPAQUE 4u    // ... and it lowers the pixel's hidden depth to its own: hair behind it is skipped
// A pixel whose coverage in front of its split depth reaches saturationUnits lowers its hidden depth to the split depth.
#define HAIR_RASTER_FLAG_OCCLUDE_SATURATED 8u
// Which chunks the first pass draws; the others wait for the late pass, which tests them against the hidden depths the
// first pass left. Neither: the first pass draws every chunk and there is no late pass.
#define HAIR_RASTER_FLAG_FIRST_PREVIOUS 16u   // chunks of clusters seen in the last frames that the last frame's hidden depths do not hide
#define HAIR_RASTER_FLAG_FIRST_PREFIX 32u     // every chunk of the first eighth of each cluster's drawn strands
#define HAIR_RASTER_FLAG_PROFILE 64u          // count loop iterations by wave, for the lane occupancy
// The culled rasterizer has just taken over from the direct one: the cluster state is not this frame's, and the select
// pass leaves every cluster's detail scale as it is.
#define HAIR_RASTER_FLAG_HOLD_DETAIL 256u
#define HAIR_RASTER_FLAG_SKIP_LATE 128u       // for measurement only: the late pass draws nothing, so hair the first pass left out is missing

// The culled rasterizer cuts a segment into chunks of this many pixels along its major axis, aligned to the screen, and
// keeps the largest hidden depth of every tile of this many pixels each way.
#define HAIR_RASTER_TILE_SHIFT 3u
#define HAIR_RASTER_TILE_SIZE 8u
// An item of the first pass: a pool row in the low bits and one of its chunks above them.
#define HAIR_RASTER_ITEM_ROW_BITS 22u
// A row's late chunks are a mask: bit i is chunk i, and the last bit every chunk from that one on.
#define HAIR_RASTER_LATE_BITS 32u
#define HAIR_COVERAGE_OPAQUE 16.0f
// A depth field no hair depth reaches: "nothing is hidden", "everything is in front of the split".
#define HAIR_DEPTH_BITS_FAR 0x7FFFFFFFu
// Hair.Occlusion's low word is the pixel's split depth, with this bit set once hair has lowered the hidden depth: the
// pixel's hair is opaque from there on, and the composite takes its remainder as saturated without a coverage sum.
#define HAIR_OCCLUSION_SATURATED 0x80000000u
// Hair.SplitGuess: the next frame's split depth in the low 31 bits, and this bit while the guess is not to come nearer.
#define HAIR_SPLIT_GUESS_HOLD 0x80000000u
// HairVisibleCluster::flags.
#define HAIR_VISIBLE_FLAG_SEEN 1u // the cluster drew a pixel within the last two frames (or has no state)

// The cluster state buffer: HAIR_CLUSTER_STATE_WORDS uints per cluster of every instance, from
// (HairInstanceGPU::clusterSeenBase + cluster) * HAIR_CLUSTER_STATE_WORDS. The rasterizer stamps a cluster that draws a
// pixel the hidden depths do not hide, and the select pass keeps the scale it draws the cluster's detail level with.
#define HAIR_CLUSTER_STATE_WORDS 4u
#define HAIR_CLUSTER_STATE_SEEN 0u   // frame number of the last pixel drawn
#define HAIR_CLUSTER_STATE_SCALE 2u  // asuint of the detail scale, (0, 1]

// HairFrameGPU::shadowFlags.
#define HAIR_SHADOW_FLAG_ENABLED 1u  // hair is drawn into the sun's shadow map this frame
#define HAIR_SHADOW_FLAG_TEMPORAL 2u // the coverage dither changes every frame; off: it is the texel's and the strand's own
#define HAIR_SHADOW_FLAG_OPAQUE 4u   // every footprint texel is written: a strand shadows as if a texel wide

// A shadow segment tests at most this many texels in one clipmap.
#define HAIR_SHADOW_MAX_TEXELS_PER_SEGMENT 1024u

// HairFrameGPU::shadeMask: the lobes of the lights' response (the low bits are HAIR_LOBE_*, HairBsdfShared.h) and the
// environment term. All of them but in the debug views that show one alone.
#define HAIR_SHADE_ENVIRONMENT 8u
#define HAIR_SHADE_ALL 15u
// Debug views of the density volume's part in a vertex's colour, in the same field: the colour written is then not a lit
// colour.
#define HAIR_SHADE_DEBUG_SHIFT 8u
#define HAIR_SHADE_DEBUG_MASK 0xFu
#define HAIR_SHADE_DEBUG_NONE 0u
#define HAIR_SHADE_DEBUG_TRANSMITTANCE 1u  // what reaches the vertex of the first light through the hair, forward scattered light included
#define HAIR_SHADE_DEBUG_FIBRE_COUNT 2u    // the fibres between the vertex and the first light: black none, through red and yellow to white at 16
#define HAIR_SHADE_DEBUG_SCATTER_GLOBAL 3u // lit by the lights' forward scattered light alone (global multiple scattering)
#define HAIR_SHADE_DEBUG_SCATTER_LOCAL 4u  // lit by the lights through the backscattering lobe alone (local multiple scattering)
#define HAIR_SHADE_DEBUG_DENSITY 5u        // the volume's density at the vertex

// HairFrameGPU::volumeFlags.
#define HAIR_VOLUME_FLAG_ENABLED 1u         // volumes are built this frame and the shade pass marches them
#define HAIR_VOLUME_FLAG_DUAL_SCATTERING 2u // shade: forward scattered light and the backscattering lobe; off: the fibres in front only shadow
#define HAIR_VOLUME_FLAG_TRILINEAR 4u       // voxelize: a deposit is shared by the 8 voxels around it; off: the nearest takes it
#define HAIR_VOLUME_FLAG_JITTER_FRAME 8u    // shade: a march's offset changes every frame; off: it is the vertex's own

// The density volume of one instance: a box around its groom, in the entity's space, cut into cubic voxels. Row i of the
// volume buffer belongs to instance row i. It is planned on the CPU every frame from the groom's size on screen
// (HairRuntime.cpp's PlanVolumes) and filled from the frame's strand pool (hairVolume.hlsl). resolution.x is 0 for an
// instance without one (out of view, over the budget, the feature off): its hair is lit as without a volume.
//
// A voxel is one uint of the voxel buffer, at voxelBase + x + resolution.x * (y + resolution.y * z):
//   bits 30..0  fibre density: the summed length times diameter of the drawn strands' segments in the voxel over the
//               voxel's volume, in 1 / HAIR_VOLUME_DENSITY_UNIT per metre. The diameters are the pool's, which carry the
//               LOD's width scale, so a groom drawn with fewer, wider strands leaves the same density.
//   bit  31     scalp: the voxel is under a strand's root, inside whatever the hair grows on. A march that reads one
//               ends there: nothing comes through.
struct HairVolumeGPU {
    // World to voxel coordinates: voxel = (dot(worldToGrid0.xyz, p) + worldToGrid0.w, ...). Voxel (i, j, k) covers
    // [i, i + 1) on each axis.
    float4 worldToGrid0;
    float4 worldToGrid1;
    float4 worldToGrid2;
    uint3 resolution;
    uint voxelBase;
    float voxelSize; // metres along each axis, in world space
    uint pad0;
    uint pad1;
    uint pad2;
};

#define HAIR_VOLUME_DENSITY_UNIT 4096.0f
#define HAIR_VOLUME_DENSITY_MASK 0x7FFFFFFFu
#define HAIR_VOLUME_SCALP_BIT 0x80000000u
// A segment's deposit is made at this many points along it at most: one per voxel it is long.
#define HAIR_VOLUME_MAX_DEPOSITS_PER_SEGMENT 4u
// The fibres a ray crosses per metre are the density times the sine of the angle between the ray and the fibres. The
// volume keeps no directions: this is the mean of that sine over directions, pi / 4.
#define HAIR_VOLUME_ISOTROPIC_SINE 0.785398163f
// The scalp shell starts this many voxels under a root, so that no voxel a root's own vertex can be in is marked.
#define HAIR_VOLUME_SCALP_OFFSET 2.0f
// A march's first samples, where the hair nearest the vertex is and the density changes most from voxel to voxel, are
// interpolated between the eight voxels around them; the others read the one voxel they are in.
#define HAIR_VOLUME_INTERPOLATED_SAMPLES 2u

// HairFrameGPU::renderPath. Surface: the nearest (accepted) segment of a pixel is resolved into the canonical surface
// and lit by the renderer's deferred pass as an opaque surface (hairResolve.hlsl). Layered: the nearest three segments of
// a pixel are kept with the summed coverage, every drawn strand vertex is lit by the hair light loop (hairShade.hlsl),
// and the layers are blended over the lit frame (hairComposite.hlsl).
#define HAIR_PATH_SURFACE 0u
#define HAIR_PATH_LAYERED 1u

// HairFrameGPU::lightLookup: where the shade pass takes a vertex's lights from. List: every active light, tested by its
// range. Grid: the forward run of the vertex's froxel in the light grid, which only a recipe with ClusterLodAlphaTechnique
// builds; without it a vertex in front of the nearest opaque surface gets no light at all.
#define HAIR_LIGHTS_LIST 0u
#define HAIR_LIGHTS_GRID 1u

// The hair layers a pixel keeps on the layered path: the visibility target is the nearest, then two more.
#define HAIR_LAYER_COUNT 3u

// HairFrameGPU::coverageMode. Off: a covered pixel is written, whatever share of it the strand covers. Otherwise a pixel
// is written with the probability of the strand's coverage there, from a random number per pixel, strand and frame.
#define HAIR_COVERAGE_OFF 0u
#define HAIR_COVERAGE_WHITE 1u       // a hash of the pixel, the strand and the frame
#define HAIR_COVERAGE_INTERLEAVED 2u // interleaved gradient noise over the pixels, shifted each frame and by a hash of the strand

// The coverage target: one uint per pixel, the sum of the coverage of every segment over the pixel in front of the opaque
// surface, in these units (65536 is one whole pixel's worth, so a far strand's thousandth of a pixel still counts).
#define HAIR_COVERAGE_UNIT 65536.0f
// The frame's coverage counter is in these units of a pixel, coarse so that a view full of hair fits 32 bits. Each segment
// adds its own sum, rounded up or down at random in proportion (a far segment's sum is far below one unit).
#define HAIR_COVERAGE_COUNTER_UNIT 32.0f

// One cluster the select pass kept for this frame: what the evaluate pass, the rasterizer and anything reading the hair
// visibility target need to find its strands. Row i of the visible-cluster list is visible cluster i.
struct HairVisibleCluster {
    uint instanceIndex;   // HairInstanceGPU
    uint clusterIndex;    // groom-relative: add the instance's clusterBase
    uint strandCount;     // drawn strands: the cluster's first strandCount (HairLodStrandCountShared)
    uint poolVertexBase;  // strand s, vertex j is pool row poolVertexBase + s * (2^vertexLevel + 1) + j
    float detailLevel;    // l in (0, 1]
    float boundaryWeight; // width factor of the last drawn strand (HairLodBoundaryWeight)
    uint vertexLevel;     // drawn level: every drawn strand has 2^vertexLevel segments; at most the cluster's stored level
    float geomorph;       // [0, 1): how far the odd vertices have moved to the midpoint of their neighbours
    uint seenSlot;        // the cluster's row of the cluster state; HAIR_INVALID_INDEX: none
    uint flags;           // HAIR_VISIBLE_FLAG_*
    // A hidden cluster is drawn at a fraction of its detail level (HairFrameGPU::hiddenDetail). Its drawn strands keep the
    // width they have at the level it would have in view, widthDetail: they are a subset of the strands it would draw,
    // not fewer and wider ones. What the density volume takes from each is scaled by densityScale to make up for the
    // others. Otherwise widthDetail is detailLevel and densityScale 1.
    float widthDetail;
    float densityScale;
};

// One evaluated strand vertex in world space, for this frame and for the previous frame's root frames. The pool holds
// the drawn vertices of the visible clusters back to back; a parallel uint buffer gives each row's segment id.
struct HairPoolVertex {
    float3 position;
    float width; // diameter, LOD width scaling and the boundary strand's fade applied
    float3 previousPosition;
    float previousWidth;
};

// The hair visibility target: one 64-bit key per pixel (an R32G32_UInt texture read as uint64_t), written with
// InterlockedMin so the nearest segment wins. 0xFFFFFFFFFFFFFFFF is "no hair".
//
//   bits 63..33  depth: asuint(linear view depth) >> 1, exactly the depth field of the opaque visibility buffer
//                (visibilityPacking.hlsli), so the two compare directly
//   bit  32      unused, 0
//   bits 31..0   the segment id:
//     bits 31..16  visible-cluster index (row of the visible-cluster list)
//     bits 15..10  strand index within the cluster (0 is its lowest rank)
//     bits  9..0   segment index along the strand, from the root, at the cluster's drawn vertex level
//
// The segment id is also what the pool's parallel buffer holds for the first vertex of each segment; a strand's last
// vertex starts no segment and holds HAIR_INVALID_INDEX.
#define HAIR_VIS_SEGMENT_BITS 10u
#define HAIR_VIS_STRAND_BITS 6u
#define HAIR_VIS_CLUSTER_BITS 16u
#define HAIR_VIS_CLUSTER_SHIFT (HAIR_VIS_SEGMENT_BITS + HAIR_VIS_STRAND_BITS)
#define HAIR_VIS_DEPTH_SHIFT 33u
// So no real segment id is HAIR_INVALID_INDEX, the list holds one cluster fewer than its index field could name.
#define HAIR_MAX_VISIBLE_CLUSTERS 65535u

// Cluster bounds cover strand centrelines at rest. The frustum test grows the sphere by this share of its radius, for
// strands that will move under simulation, and by this many metres, for strand width.
#define HAIR_CULL_RADIUS_MARGIN 0.25f
#define HAIR_CULL_WIDTH_MARGIN 0.01f

// The rasterizer tests at most this many pixels for one segment; a segment that needs more is cut short and counted.
#define HAIR_RASTER_MAX_PIXELS_PER_SEGMENT 4096u

// What the debug overlay colours hair pixels by (HairDebugView).
#define HAIR_DEBUG_VIEW_OFF 0u
#define HAIR_DEBUG_VIEW_CLUSTER 1u // one colour per cluster
#define HAIR_DEBUG_VIEW_DETAIL 2u  // the cluster's detail level l: red at 0, green at 1
#define HAIR_DEBUG_VIEW_STRAND 3u  // one colour per strand
#define HAIR_DEBUG_VIEW_RANK 4u    // the strand's rank in its groom: white is kept longest
#define HAIR_DEBUG_VIEW_VERTEX_LEVEL 5u // the cluster's drawn vertex level and geomorph
#define HAIR_DEBUG_VIEW_COVERAGE 6u     // the coverage target, over black: grey up to one pixel's worth, then towards red
// The layered path's, over black, from what the composite wrote (the composite information target).
#define HAIR_DEBUG_VIEW_LAYERS 7u       // layers a pixel holds: 1 blue, 2 green, 3 yellow, 3 with coverage beyond them red
#define HAIR_DEBUG_VIEW_ALPHA 8u        // the composited hair alpha as a grey level
#define HAIR_DEBUG_VIEW_REACTIVE 9u     // the reactive mask the composite wrote for the upscaler, as a grey level
// The layered path's, drawn by the shade pass and not by the overlay: hair lit by one part of its response alone.
#define HAIR_DEBUG_VIEW_LOBE_R 10u      // the lights' R lobe
#define HAIR_DEBUG_VIEW_LOBE_TT 11u     // the lights' TT lobe
#define HAIR_DEBUG_VIEW_LOBE_TRT 12u    // the lights' TRT lobe
#define HAIR_DEBUG_VIEW_ENVIRONMENT 13u // the environment term
#define HAIR_DEBUG_VIEW_DIRECT 14u      // the lights, all three lobes, without the environment
// The density volume's. The first is drawn by the overlay over the whole frame, the others by the shade pass.
#define HAIR_DEBUG_VIEW_DENSITY 15u        // the largest density along each pixel's ray through the volumes; scalp voxels blue
#define HAIR_DEBUG_VIEW_TRANSMITTANCE 16u  // HAIR_SHADE_DEBUG_TRANSMITTANCE
#define HAIR_DEBUG_VIEW_FIBRE_COUNT 17u    // HAIR_SHADE_DEBUG_FIBRE_COUNT
#define HAIR_DEBUG_VIEW_SCATTER_GLOBAL 18u // HAIR_SHADE_DEBUG_SCATTER_GLOBAL
#define HAIR_DEBUG_VIEW_SCATTER_LOCAL 19u  // HAIR_SHADE_DEBUG_SCATTER_LOCAL
#define HAIR_DEBUG_VIEW_VERTEX_DENSITY 20u // HAIR_SHADE_DEBUG_DENSITY
// Step S4f: the guides alone (each cluster's guide strands, every guide drawn whatever the LOD; HairFrameGPU::guideView),
// coloured by HAIR_GUIDE_METRIC_*: blue at 0 through green and yellow to red at the metric's scale.
#define HAIR_DEBUG_VIEW_GUIDES 21u
// Hair.GuideDebug (float4 a guide, written by the simulate pass at a frame's end): the fastest point (m/s), the largest
// segment strain at any substep's end, the points in contact, the substeps taken. HAIR_GUIDE_METRIC_FILE: Hair.GuideMetric,
// a value a guide the CPU loaded (hair.debug metric_file: a column of HairGroomCheck's per-guide file).
#define HAIR_GUIDE_METRIC_SPEED 0u
#define HAIR_GUIDE_METRIC_STRAIN 1u
#define HAIR_GUIDE_METRIC_CONTACT 2u
#define HAIR_GUIDE_METRIC_SUBSTEPS 3u
#define HAIR_GUIDE_METRIC_FILE 4u

// The composite information target (R8G8_UNorm): x the composited hair alpha, y these bits over 255.
#define HAIR_COMPOSITE_INFO_LAYER_MASK 3u // occupied layers, 0 to 3
#define HAIR_COMPOSITE_INFO_REMAINDER 4u  // coverage beyond the third layer
#define HAIR_COMPOSITE_INFO_DEPTH 8u      // the pixel took hair's depth and motion vector

// Rows of the counter buffer (uint).
#define HAIR_COUNTER_EVALUATE_DISPATCHES 0u // one per evaluate dispatch that ran on the GPU; never reset
// Reset every frame.
// Evaluate: drawn strands of a simulated instance that read guide rows not written this frame for that instance
// (HAIR_GUIDE_STAMP), or whose instance has no guide rows. 0 unless the CPU's lending of guide rows and the passes disagree.
#define HAIR_COUNTER_STALE_GUIDES_DRAWN 1u
#define HAIR_COUNTER_UNSEEN_STRANDS_DRAWN 2u // evaluate: drawn strands of instances the CPU found in no view (HAIR_SIM_FLAG_UNSEEN); 0 likewise
// Raster and shade-list passes, layered path: the rows of the shade list, the pool vertices the shade pass lights.
#define HAIR_COUNTER_SHADE_LIST 3u
// Selection: reset every frame the select pass runs (not while the LOD is frozen).
#define HAIR_COUNTER_CLUSTERS_TESTED 4u
#define HAIR_COUNTER_CLUSTERS_VISIBLE 5u  // also the visible-cluster list's allocator: it can pass the capacity
#define HAIR_COUNTER_STRANDS_SELECTED 6u
#define HAIR_COUNTER_SEGMENTS_SELECTED 7u
#define HAIR_COUNTER_POOL_VERTICES 8u     // also the strand pool's allocator: it can pass the capacity
#define HAIR_COUNTER_OVERFLOW_CLUSTERS 9u // visible clusters dropped because the pool or the list was full
// Raster: reset every frame.
#define HAIR_COUNTER_PIXELS_COVERED 10u   // pixels of segments' footprints in front of the opaque surface, counted for each segment
#define HAIR_COUNTER_COVERAGE_SUM 11u     // the coverage of those, summed, in 1 / HAIR_COVERAGE_COUNTER_UNIT of a pixel
#define HAIR_COUNTER_SEGMENTS_DRAWN 12u   // segments that wrote at least one pixel
#define HAIR_COUNTER_PIXELS_WRITTEN 13u   // InterlockedMin writes: a pixel under several segments counts for each
#define HAIR_COUNTER_PIXELS_OCCLUDED 14u  // covered pixels rejected by the opaque depth
#define HAIR_COUNTER_SEGMENTS_CAPPED 15u  // segments cut short at HAIR_RASTER_MAX_PIXELS_PER_SEGMENT
#define HAIR_COUNTER_PIXELS_RESOLVED 16u  // resolve: hair pixels written into the surface targets; reset every frame
// Selection: one bit per instance (HairInstanceGPU row), set when one of its clusters passes the frustum test. Reset with
// the selection counters.
// The layered path: reset every frame.
#define HAIR_COUNTER_LAYER_REJECTED 17u   // raster: covered pixels behind the pixel's third layer, which skipped the layer writes
#define HAIR_COUNTER_COVERAGE_SKIPPED 18u // raster: covered pixels whose coverage add was skipped at HairFrameGPU::coverageSaturation
#define HAIR_COUNTER_LAYER_PIXELS 19u     // composite, 3 rows: pixels holding exactly 1, 2 and 3 layers
#define HAIR_COUNTER_REMAINDER_PIXELS 22u // composite: three-layer pixels with coverage beyond the third layer
// Composite: what the remainder term added to the hair alpha, summed over pixels, and the hair alpha itself, in
// 1 / HAIR_ALPHA_COUNTER_UNIT of a pixel.
#define HAIR_COUNTER_REMAINDER_ALPHA 23u
#define HAIR_COUNTER_ALPHA_SUM 24u
#define HAIR_COUNTER_DEPTH_PIXELS 25u     // composite: pixels that took hair's depth and motion vector
#define HAIR_COUNTER_SHADED_VERTICES 26u  // shade: pool vertices lit: the shade list's rows that are this frame's
// Shade: the sun's virtual shadow map lookups of those vertices, and the ones that did not find the page the vertex
// asks for: read from a coarser clipmap, found no page at all (lit), or read a texel nothing was drawn into (lit).
#define HAIR_COUNTER_SHADOW_LOOKUPS 27u
#define HAIR_COUNTER_SHADOW_COARSER 28u
#define HAIR_COUNTER_SHADOW_MISSING 29u
#define HAIR_COUNTER_SHADOW_CLEARED 30u
// The density volumes: reset every frame.
#define HAIR_COUNTER_VOLUME_SEGMENTS 31u  // voxelize: pool segments deposited into a volume
#define HAIR_COUNTER_VOLUME_DEPOSITS 32u  // voxelize: the voxel adds they made
#define HAIR_COUNTER_VOLUME_OUTSIDE 33u   // voxelize: segments of an instance with a volume whose middle is outside its box
#define HAIR_COUNTER_VOLUME_VERTICES 34u  // shade: lit vertices whose instance has a volume
#define HAIR_COUNTER_VOLUME_MARCHES 35u   // shade: marches from those, toward lights and environment directions
#define HAIR_COUNTER_VOLUME_STEPS 36u     // shade: the voxel reads of those marches
// Shadow casting (hairShadow.hlsl): reset every frame.
#define HAIR_COUNTER_SHADOW_CLUSTERS_TESTED 37u  // shadow select: clusters looked at
#define HAIR_COUNTER_SHADOW_CLUSTERS 38u         // ... and kept; also the shadow cluster list's allocator: it can pass the capacity
#define HAIR_COUNTER_SHADOW_STRANDS 39u          // drawn strands of the kept clusters
#define HAIR_COUNTER_SHADOW_SEGMENTS 40u         // ... and their segments
#define HAIR_COUNTER_SHADOW_POOL_VERTICES 41u    // also the shadow pool's allocator: it can pass the capacity
#define HAIR_COUNTER_SHADOW_OVERFLOW 42u         // kept clusters dropped because the shadow pool or list was full
#define HAIR_COUNTER_SHADOW_UNSEEN_STRANDS 43u   // shadow evaluate: strands of instances no view shows, drawn on their rigid pose
#define HAIR_COUNTER_SHADOW_STALE_GUIDES 44u     // shadow evaluate: as HAIR_COUNTER_STALE_GUIDES_DRAWN; 0 likewise
#define HAIR_COUNTER_SHADOW_SEGMENTS_DRAWN 45u   // shadow raster: (segment, clipmap) pairs that wrote at least one texel
#define HAIR_COUNTER_SHADOW_TEXELS_COVERED 46u   // footprint texels on pages that take depth this frame, counted for each segment
#define HAIR_COUNTER_SHADOW_TEXELS_WRITTEN 47u   // ... and those accepted and written
#define HAIR_COUNTER_SHADOW_SEGMENTS_CAPPED 48u  // segments cut short at HAIR_SHADOW_MAX_TEXELS_PER_SEGMENT
#define HAIR_COUNTER_SHADOW_PAGES_ADMITTED 49u   // the shadow map's own: pages it draws this frame (cached pages redrawn)
#define HAIR_COUNTER_SHADOW_PAGES_INVALIDATED 50u // ... and page table entries invalidated by bounds this frame, hair's among them
#define HAIR_COUNTER_SHADOW_CLIPMAP_MASK 51u     // the clipmaps any kept cluster is drawn into, a bit each
#define HAIR_COUNTER_SHADOW_FIRST 37u
// The culled rasterizer (hairRasterCulled.hlsl): reset every frame.
#define HAIR_COUNTER_RASTER_ITEMS 52u         // chunks of the first pass; also the item list's allocator: it can pass the capacity
#define HAIR_COUNTER_RASTER_ITEMS_OVERFLOW 53u // chunks sent to the late pass because the item list was full
#define HAIR_COUNTER_CHUNKS 54u               // chunks of the frame's on-screen segments
#define HAIR_COUNTER_CHUNKS_LATE 55u          // ... of them left for the late pass
#define HAIR_COUNTER_CHUNKS_LATE_DRAWN 56u    // ... of those the late pass did not find hidden, and drew
#define HAIR_COUNTER_PIXELS_TESTED 57u        // pixels the two passes' loops looked at
#define HAIR_COUNTER_COVERAGE_ADDS 58u        // coverage adds
#define HAIR_COUNTER_HIDDEN_WRITES 59u        // hidden depths lowered by a strand that covers its pixel whole
#define HAIR_COUNTER_PIXELS_SATURATED 60u     // pixels whose near coverage reached the saturation
#define HAIR_COUNTER_LATE_PIXELS_WRITTEN 61u  // layer writes of the late pass: hair the first pass's choice missed
#define HAIR_COUNTER_HAIR_TILES 62u           // tiles a segment's chunk touched
#define HAIR_COUNTER_CLUSTERS_UNSEEN 63u      // select: kept clusters that drew no pixel in the last frames
#define HAIR_COUNTER_WAVE_ITERATIONS 64u      // HAIR_RASTER_FLAG_PROFILE: loop iterations of the two passes' waves, times the wave's lanes
#define HAIR_COUNTER_CLUSTERS_REDUCED 65u     // select: kept clusters drawn at a detail scale below 1
// Step S17a, select's counting dispatches (HAIR_SELECT_COUNT): the pool rows the frame's visible clusters ask for at their own
// detail (strand counts rounded up), and two strands' rows of each (the most rounding can add). When the first is past the pool,
// every cluster's detail is scaled by (capacity - second) / first, so the frame fits whole instead of dropping clusters.
#define HAIR_COUNTER_POOL_DEMAND 66u
#define HAIR_COUNTER_POOL_SLACK 67u
#define HAIR_COUNTER_INSTANCE_MASK_FIRST 68u
#define HAIR_COUNTER_INSTANCE_MASK_WORDS 32u // 1,024 instances
#define HAIR_COUNTER_COUNT 100u
#define HAIR_ALPHA_COUNTER_UNIT 64.0f
#define HAIR_COUNTER_FRAME_FIRST 1u
#define HAIR_COUNTER_SELECTION_FIRST 4u
#define HAIR_COUNTER_RASTER_FIRST 10u

// The simulation's metrics (uint): HAIR_SIM_METRIC_COUNT rows per instance, from row instance * HAIR_SIM_METRIC_COUNT.
// Set to their start values every frame by an upload, written by the simulate and evaluate passes, read back after it.
// "float bits" rows hold asuint of a non-negative float, so InterlockedMax orders them.
#define HAIR_SIM_METRIC_GUIDES 0u           // guides the simulate pass measured
#define HAIR_SIM_METRIC_STRETCH_MAX 1u      // float bits: largest |length / rest length - 1| of a guide segment
#define HAIR_SIM_METRIC_STRETCH_SUM 2u      // sum over guides of the guide's mean of that, in HAIR_SIM_METRIC_STRETCH_UNIT
#define HAIR_SIM_METRIC_SPEED_MAX 3u        // float bits: fastest guide point, m/s
#define HAIR_SIM_METRIC_SPEED_SUM 4u        // sum over guides of the guide's mean point speed, in HAIR_SIM_METRIC_SPEED_UNIT
#define HAIR_SIM_METRIC_COLLIDER_DISTANCE 5u // smallest signed distance of a guide point to a collider's surface, as
                                             // (int)(metres / HAIR_SIM_METRIC_DISTANCE_UNIT) + HAIR_SIM_METRIC_DISTANCE_BIAS; starts at all ones
#define HAIR_SIM_METRIC_GUIDE_ROOTS 6u      // drawn strands that are simulated guides (evaluate pass)
#define HAIR_SIM_METRIC_GUIDE_ROOT_ERROR 7u // float bits: furthest any of them has its first vertex from its root frame, metres
#define HAIR_SIM_METRIC_STRAND_ROOTS 8u     // drawn strands interpolated from guides
#define HAIR_SIM_METRIC_STRAND_ROOT_ERROR 9u // float bits: the same for them
#define HAIR_SIM_METRIC_RESET_GUIDES 10u    // guides put back on the rest pose this frame (a reset or a teleport)
#define HAIR_SIM_METRIC_DEVIATION_SUM 11u   // sum over guides of the guide's mean distance from its rigid pose, in HAIR_SIM_METRIC_DEVIATION_UNIT
#define HAIR_SIM_METRIC_STRETCHED_GUIDES 12u // guides with a segment more than HAIR_SIM_METRIC_STRETCH_LIMIT off its rest length
#define HAIR_SIM_METRIC_ROOT_SHIFT 13u      // float bits: furthest a root was from the frame's previous root frame when the frame began, metres
// Simulation LOD. A guide's motion is the furthest any of its points moved this frame relative to its root's own move:
// what the frame did to its shape. It is taken once the guide's rows are final for the frame.
#define HAIR_SIM_METRIC_SIMULATED_POINTS 14u  // points of the guides simulated this frame
#define HAIR_SIM_METRIC_BLENDING_GUIDES 15u   // simulated guides in a promotion or demotion blend
#define HAIR_SIM_METRIC_PROMOTED_GUIDES 16u   // guides that became simulated this frame
#define HAIR_SIM_METRIC_DEMOTED_GUIDES 17u    // guides whose demotion blend ended this frame: not simulated from the next
#define HAIR_SIM_METRIC_TRANSITION_MOTION 18u // float bits: largest motion of a guide that changed state this frame or the
                                              // frame before, or is in a blend
#define HAIR_SIM_METRIC_STEADY_MOTION 19u     // float bits: largest motion of any other guide, simulated or evaluated
#define HAIR_SIM_METRIC_EVALUATED_GUIDES 20u  // guides not simulated: evaluated from their parents (level 0: on the rigid pose)
#define HAIR_SIM_METRIC_RESUMED_GUIDES 21u    // guides that started this frame from the shape their rows held (HAIR_SIM_FLAG_KEEP_SHAPE)
#define HAIR_SIM_METRIC_STALE_GUIDES 22u      // guides that went on from rows not written for this instance in the frame before (HAIR_GUIDE_STAMP); 0 unless the lending and the passes disagree
#define HAIR_SIM_METRIC_STRAND_COLLIDER_DISTANCE 23u // evaluate pass, main view: smallest signed distance of a drawn vertex (from a strand's
                                                     // third stored point on) to a collider's surface, encoded as HAIR_SIM_METRIC_COLLIDER_DISTANCE
#define HAIR_SIM_METRIC_LEVEL_GUIDES 24u      // HAIR_MAX_GUIDE_LEVELS rows: guides simulated this frame, by level
#define HAIR_SIM_METRIC_STRAND_INSIDE_VERTICES 32u // evaluate pass, main view: those drawn vertices inside a collider
#define HAIR_SIM_METRIC_CLAMPED_POINTS 33u    // rod solver: point substeps whose speed the velocity clamp cut
#define HAIR_SIM_METRIC_STRAND_INSIDE_STRANDS 34u // evaluate pass, main view: drawn strands with a vertex inside a collider
#define HAIR_SIM_METRIC_COMPRESSION_MAX 35u   // float bits: largest (rest length - length) / rest length of a guide segment
// HAIR_SIM_METRIC_STRAIN_BINS rows: guide segments by |length - rest length| / rest length. Bin 0 holds strains under
// HAIR_SIM_METRIC_STRAIN_FIRST, bin b >= 1 those from FIRST * 2^((b - 1) / 2) up to the next bin's, the last bin
// everything above. For percentiles over every simulated segment of the frame.
#define HAIR_SIM_METRIC_STRAIN_HISTOGRAM 36u
#define HAIR_SIM_METRIC_STRAIN_BINS 40u
#define HAIR_SIM_METRIC_STRAIN_FIRST 1.0e-6f
// The rod solver's contacts and frames (hairRod.hlsli), summed over the frame's guides and substeps: contacts the solve
// released because it wanted to move them off their collider (unilateral contact), solves taken again after a release,
// and the frames' Newton iterations; and the largest turn the last iteration of a substep still made (float bits,
// radians: how far from torque equilibrium the frames were left).
#define HAIR_SIM_METRIC_CONTACT_RELEASES 76u
#define HAIR_SIM_METRIC_CONTACT_RESOLVES 77u
#define HAIR_SIM_METRIC_TWIST_ITERATIONS 78u
#define HAIR_SIM_METRIC_TWIST_RESIDUAL 79u
// Collider travel (docs/hair.md, "The rod solver"): the most substeps a guide took in the frame; and, with
// HAIR_SIM_TEST_COUNT_TUNNELS, the point substeps in which a collider passed through a guide point (and collider pairs).
#define HAIR_SIM_METRIC_SUBSTEPS_MAX 80u
#define HAIR_SIM_METRIC_TUNNELS 81u
// Contact admission (step S4c, HAIR_SIM_TEST_ADMIT): contacts a solve crossed (a free point it took into a collider) and
// took in as rows of the next solve; and the deepest any point ended the substep's last solve inside a collider, before
// the projections (float bits, metres; measured with or without admission).
#define HAIR_SIM_METRIC_CONTACT_ADMISSIONS 82u
#define HAIR_SIM_METRIC_SOLVE_PENETRATION 83u
// Step S4d (the rod solver's): the largest |strain| of a guide segment at any substep's end (float bits; STRETCH_MAX is
// the frame's end), stretch passes that raised the largest strain (with rod_stretch_bound, or the refinement's test) and
// of those the ones the bound took shorter and left out, guides that took refined substeps (rod_refine_substeps), and the
// substeps they added.
#define HAIR_SIM_METRIC_SUBSTEP_STRAIN_MAX 84u
#define HAIR_SIM_METRIC_STRETCH_RAISED 85u
#define HAIR_SIM_METRIC_STRETCH_SHORTENED 86u
#define HAIR_SIM_METRIC_STRETCH_DISCARDED 87u
// (Rows 88 and 89 were step S4d's selective refinement's, gone in step S4e.) Step S10g (measurement only): the parts each wave's
// slowest guide attempted (accepted plus taken back; the plain substeps without the guard), summed over waves (a wave runs at
// its slowest guide, so this over the summed parts per guide is the divergence), and the guides whose frame ended futile
// (HAIR_GUIDE_STATE_FRUSTRATED set for the next frame).
#define HAIR_SIM_METRIC_WAVE_PARTS 88u
#define HAIR_SIM_METRIC_GUARD_FUTILE 89u
// Step S4e (rod_friction_solve): held points that slid with kinetic friction in the solve, that a stretch pass let slide,
// and sliding points whose friction the solve's move would have taken back past their hold (turned against the slide).
#define HAIR_SIM_METRIC_FRICTION_SLIDES 90u
#define HAIR_SIM_METRIC_STRETCH_RELEASES 91u
#define HAIR_SIM_METRIC_FRICTION_OVERSHOOTS 92u
// Step S4f: guides whose state stopped being finite this frame, put back on their rest pose (hairSimulate.hlsl).
#define HAIR_SIM_METRIC_NONFINITE_RESETS 93u
// Step S5, the collective grid. The grid pass, over the cells: occupied cells (holding HAIR_GRID_OCCUPIED_UNITS or more),
// cells over the pressure's threshold, the largest cell mass and the grid's total mass (units), and the largest cell mass
// of the rest frame (the threshold's base). The simulate pass: guide points it gave a velocity change, and the sums of
// the PIC's and the pressure's changes over them in HAIR_SIM_METRIC_SPEED_UNIT.
#define HAIR_SIM_METRIC_GRID_CELLS 94u
#define HAIR_SIM_METRIC_GRID_DENSE_CELLS 95u
#define HAIR_SIM_METRIC_GRID_MASS_MAX 96u
#define HAIR_SIM_METRIC_GRID_MASS_SUM 97u
#define HAIR_SIM_METRIC_GRID_REST_MASS_MAX 98u
#define HAIR_SIM_METRIC_GRID_POINTS 99u
#define HAIR_SIM_METRIC_GRID_PIC_SUM 100u
#define HAIR_SIM_METRIC_GRID_PRESSURE_SUM 101u
// Step S7: the ties. The largest distance a free tie's member point ended a substep's projections past its radius
// (asuint float, m); the clamps' vertical reaction and the weight of the hair past them, summed over the guides of the
// frame's last substep (units of HAIR_SIM_METRIC_TIE_UNIT m per unit mass: their ratio is the share of the hair's weight
// the ties carry); the largest slide of a sliding tie's point (asuint float, m).
#define HAIR_SIM_METRIC_TIE_CONTAINMENT 102u
#define HAIR_SIM_METRIC_TIE_LOAD 103u
#define HAIR_SIM_METRIC_TIE_WEIGHT 104u
#define HAIR_SIM_METRIC_TIE_SLIDE 105u
#define HAIR_SIM_METRIC_TIE_UNIT 1.0e-8f
// Step S8b, evaluate pass, main view, interpolated (not guide) strands: the depth below the colliders' surfaces summed over
// the drawn vertices inside (HAIR_SIM_METRIC_DISTANCE_UNIT); strands guided (weight above 0) and their segments solved again
// for the penalty; the distance of their drawn vertices from where frame skinning puts them, summed (HAIR_SIM_METRIC_OFFSET_UNIT)
// and largest (float bits); per strand, its drawn vertices' mean move from the previous frame's evaluation (HAIR_SIM_METRIC_MOTION_UNIT,
// held to HAIR_SIM_METRIC_MOTION_CAP a strand) summed, and the largest move of a vertex (float bits); per strand,
// |drawn length / rest length - 1| (HAIR_SIM_METRIC_LENGTH_UNIT, held to HAIR_SIM_METRIC_LENGTH_CAP) summed, and the largest.
#define HAIR_SIM_METRIC_STRAND_INSIDE_DEPTH 106u
#define HAIR_SIM_METRIC_PGI_STRANDS 107u
#define HAIR_SIM_METRIC_PGI_PENALTIES 108u
#define HAIR_SIM_METRIC_PGI_OFFSET_SUM 109u
#define HAIR_SIM_METRIC_PGI_OFFSET_MAX 110u
#define HAIR_SIM_METRIC_VERTEX_MOTION_SUM 111u
#define HAIR_SIM_METRIC_VERTEX_MOTION_MAX 112u
#define HAIR_SIM_METRIC_LENGTH_ERROR_SUM 113u
#define HAIR_SIM_METRIC_LENGTH_ERROR_MAX 114u
#define HAIR_SIM_METRIC_OFFSET_UNIT 1.0e-5f
#define HAIR_SIM_METRIC_MOTION_UNIT 1.0e-8f
#define HAIR_SIM_METRIC_MOTION_CAP 20000.0f
#define HAIR_SIM_METRIC_LENGTH_UNIT 1.0e-5f
#define HAIR_SIM_METRIC_LENGTH_CAP 20000.0f
// Step S9, sleep: simulated guides asleep this frame (simulate pass), guides that woke (were asleep in the frame before), and
// evaluated guides asleep (guide-level pass).
#define HAIR_SIM_METRIC_SLEEPING_GUIDES 115u
#define HAIR_SIM_METRIC_WOKEN_GUIDES 116u
#define HAIR_SIM_METRIC_SLEEPING_EVALUATED 117u
// Stage 4 M1, at each frame's start (simulate pass), over the guide points the air reaches through a grid: their count and
// transmittance sum (HAIR_SIM_METRIC_AIR_UNIT), the same for the points downwind of the grid's centre (behind the head in a
// wind), and the drag per unit mass on the points the air reaches with at least half its relative velocity (outer) and less
// (inner), with the inner points' count (HAIR_SIM_METRIC_AIR_FORCE_UNIT, m/s^2, a guide's sums capped at HAIR_SIM_METRIC_SUM_CAP).
#define HAIR_SIM_METRIC_AIR_POINTS 118u
#define HAIR_SIM_METRIC_AIR_TRANSMITTANCE_SUM 119u
#define HAIR_SIM_METRIC_AIR_LEEWARD_POINTS 120u
#define HAIR_SIM_METRIC_AIR_LEEWARD_SUM 121u
#define HAIR_SIM_METRIC_AIR_INNER_POINTS 122u
#define HAIR_SIM_METRIC_AIR_INNER_FORCE 123u
#define HAIR_SIM_METRIC_AIR_OUTER_FORCE 124u
// The momentum balance (newtons, HAIR_SIM_METRIC_AIR_NEWTON_UNIT): what the air loses crossing the grid's cells (the air pass:
// each cell's rho (U_in^2 - U_out^2) / 2 voxel^2, its own path), and what the guide points take from it along the relative flow
// (the simulate pass, at the frame's start: each point's mass times its drag along the free relative flow; a guide's sum at 0
// at least).
#define HAIR_SIM_METRIC_AIR_LOST 125u
#define HAIR_SIM_METRIC_AIR_TAKEN 126u
// The shielded points' sum of T^2 (HAIR_SIM_METRIC_AIR_UNIT): its root mean square is the far tier's scalar (the drag goes as
// T^2 where it is quadratic, so that scalar keeps the groom's total wind force).
#define HAIR_SIM_METRIC_AIR_SQUARES_SUM 127u
#define HAIR_SIM_METRIC_AIR_UNIT 1.0e-3f
#define HAIR_SIM_METRIC_AIR_FORCE_UNIT 0.1f
#define HAIR_SIM_METRIC_AIR_NEWTON_UNIT 1.0e-6f
// Stage 4 M2, the local airflow (hairAir.hlsl's measure pass, after each air step; docs/hair.md, "Local airflow (M2)"): the
// air steps taken this frame, the cells solved (interior, not solid) and the solid ones; the divergence after the projection
// and before it, as a speed (|div| voxel): the sum of squares (HAIR_SIM_METRIC_AIR_DIVERGENCE_UNIT^2, a cell's capped at
// HAIR_SIM_METRIC_AIR_DIVERGENCE_CAP) and the largest (HAIR_SIM_METRIC_AIR_DIVERGENCE_UNIT / 10); the air's kinetic energy
// relative to the free air (HAIR_SIM_METRIC_AIR_ENERGY_UNIT, J) and the fastest such disturbance (mm/s); the wake: the cells
// one to three head radii downwind of the first collider within a head radius of its axis, and the sum of their speed over the
// free air's (HAIR_SIM_METRIC_AIR_UNIT); the pressure solve's last sweep's largest change of phi, a residual (1e-9 m^2/s).
#define HAIR_SIM_METRIC_AIR_FIELD_STEPS 128u
#define HAIR_SIM_METRIC_AIR_FIELD_CELLS 129u
#define HAIR_SIM_METRIC_AIR_FIELD_SOLID 130u
#define HAIR_SIM_METRIC_AIR_DIVERGENCE_SQUARES 131u
#define HAIR_SIM_METRIC_AIR_DIVERGENCE_MAX 132u
#define HAIR_SIM_METRIC_AIR_DIVERGENCE_BEFORE_SQUARES 133u
#define HAIR_SIM_METRIC_AIR_ENERGY 134u
#define HAIR_SIM_METRIC_AIR_SPEED_MAX 135u
#define HAIR_SIM_METRIC_AIR_WAKE_CELLS 136u
#define HAIR_SIM_METRIC_AIR_WAKE_SUM 137u
#define HAIR_SIM_METRIC_AIR_FIELD_POINTS 138u   // simulate pass: guide points that read the field (weight above 0)
#define HAIR_SIM_METRIC_AIR_RELATIVE_MAX 139u  // simulate pass: the fastest air relative to a point that read it (mm/s)
#define HAIR_SIM_METRIC_AIR_DIVERGENCE_FINAL_SQUARES 140u // after the exchange too (the field the guides read)
#define HAIR_SIM_METRIC_AIR_DIVERGENCE_UNIT 1.0e-3f
#define HAIR_SIM_METRIC_AIR_DIVERGENCE_CAP 1000000u
#define HAIR_SIM_METRIC_AIR_ENERGY_UNIT 1.0e-7f
// Stage 4 M3: the momentum the field's guide points took from the air over the frame's substeps (the drag's actual change of
// their velocity, gravity left out, times their mass, along the free air relative to the hair about each point at the frame's
// start, over the frame's seconds; signed, HAIR_SIM_METRIC_AIR_NEWTON_UNIT): HAIR_SIM_METRIC_AIR_TAKEN is a snapshot at the frame's
// start (the across rate on the whole relative velocity), this is what the substeps did.
#define HAIR_SIM_METRIC_AIR_TAKEN_STEPS 141u
// Step S10a, the guarded substep (HAIR_SIM_TEST_GUARDED): the parts the guides took (summed over guides; the plain substeps are
// not counted), the halvings the forecast asked for, the parts taken back and halved, the extra stretch passes, and the parts
// accepted at one tick still above the tolerance.
#define HAIR_SIM_METRIC_GUARD_SUBSTEPS 142u
#define HAIR_SIM_METRIC_GUARD_SPLITS 143u
#define HAIR_SIM_METRIC_GUARD_RETRIES 144u
#define HAIR_SIM_METRIC_GUARD_EXTRA_PASSES 145u
#define HAIR_SIM_METRIC_GUARD_CAPPED 146u
// Step S10b, guide contacts (hairContact.hlsl): contacts held after the frame's pass, those with a normal force, those sliding,
// made and let go this frame; segment listings the node pool or HAIR_CONTACT_SEGMENT_CELLS dropped, cell lists cut at
// HAIR_CONTACT_CELL_VISITS, candidates no slot was left for, pairs tested; the forces' vertical parts summed and the simulated
// guides' free points' weight (HAIR_SIM_METRIC_CONTACT_WEIGHT_UNIT of a mean guide point's weight each).
#define HAIR_SIM_METRIC_CONTACTS 147u
#define HAIR_SIM_METRIC_CONTACTS_LOADED 148u
#define HAIR_SIM_METRIC_CONTACTS_SLIDING 149u
#define HAIR_SIM_METRIC_CONTACTS_CREATED 150u
#define HAIR_SIM_METRIC_CONTACTS_RELEASED 151u
#define HAIR_SIM_METRIC_CONTACT_LISTINGS_DROPPED 152u
#define HAIR_SIM_METRIC_CONTACT_VISITS_CUT 153u
#define HAIR_SIM_METRIC_CONTACT_SLOTS_FULL 154u
#define HAIR_SIM_METRIC_CONTACT_CANDIDATES 155u
#define HAIR_SIM_METRIC_CONTACT_LIFT 156u
#define HAIR_SIM_METRIC_CONTACT_WEIGHT 157u
#define HAIR_SIM_METRIC_CONTACT_WEIGHT_UNIT 1.0e-3f
// Step S11a: guides whose frame turned futile by a point squeezed between two colliders (HAIR_ROD_GUARD_SQUEEZE_*; a part of
// HAIR_SIM_METRIC_GUARD_FUTILE), and guides covered this frame (point 1 inside a collider: a run of points held on the root's
// frame, HAIR_ROD_COVER_BAND).
#define HAIR_SIM_METRIC_GUARD_SQUEEZED 158u
#define HAIR_SIM_METRIC_COVERED_GUIDES 159u
// Step S11b, the collider broad phase (hairSimulate.hlsl): guides that took substeps and the colliders their broad phase kept,
// summed; with hair.sim broad_check, the contacts the colliders it left out would have made (must be 0) and the closest any came
// (distance units, biased, as HAIR_SIM_METRIC_COLLIDER_DISTANCE); the substeps the frame asked of each guide that took any, by
// HAIR_SIM_METRIC_SUBSTEP_BIN (up to 4, 8, 16, 32, 64).
#define HAIR_SIM_METRIC_BROAD_GUIDES 160u
#define HAIR_SIM_METRIC_BROAD_COLLIDERS 161u
#define HAIR_SIM_METRIC_BROAD_MISSES 162u
#define HAIR_SIM_METRIC_BROAD_CLOSEST 163u
#define HAIR_SIM_METRIC_SUBSTEP_BINS 164u
#define HAIR_SIM_METRIC_SUBSTEP_BIN_COUNT 5u
#define HAIR_SIM_METRIC_SUBSTEP_BIN(count) ((count) <= 4u ? 0u : (count) <= 8u ? 1u : (count) <= 16u ? 2u : (count) <= 32u ? 3u : 4u)
// Step S11c: the guides the rest test (HairRestGuide, hairSimulateShared.hlsli) left to the solver's frame (hair.sim dispatch
// "inline"; 0 with "ranks").
#define HAIR_SIM_METRIC_ACTIVE_GUIDES 169u
// Step S11e, covering hair (hair.cover): guides with points pinned by a cover and those points (the simulate pass); drawn segments the
// evaluate pass hid under it, drawn vertices it squashed into the cavity, and of those the ones that were outside the shell's outer
// surface above the rim (poking out before the squash).
#define HAIR_SIM_METRIC_COVER_GUIDES 170u
#define HAIR_SIM_METRIC_COVER_POINTS 171u
#define HAIR_SIM_METRIC_COVER_CULLED 172u
#define HAIR_SIM_METRIC_COVER_CLAMPED 173u
#define HAIR_SIM_METRIC_COVER_POKING 174u
// Step S12a (hair.sim rod_frame_velocity): guides that ended the frame with their velocity over it (a substep-scale cycle).
#define HAIR_SIM_METRIC_FRAME_VELOCITY_GUIDES 175u
// Step S12b (measurement): each rod guide's serial work in a frame that took substeps, its largest over the instance's guides
// (HAIR_SIM_METRIC_WORK_MAX + field) and its sum (HAIR_SIM_METRIC_WORK_SUM + field). Fields: parts attempted (guarded parts,
// retries and forecast splits; substeps unguarded), solves, stretch passes, the bound's strain sweeps, frames steps, the frames'
// energy sweeps, sweeps over the guide's points of every kind, and those sweeps times its point count.
#define HAIR_SIM_METRIC_WORK_MAX 176u
#define HAIR_SIM_METRIC_WORK_SUM 184u
#define HAIR_SIM_METRIC_WORK_FIELDS 8u
// Step S12c: with count_tunnels (measurement), guide segments from point 1 on that end the frame inside a capsule by more than 0.1 mm,
// and the deepest (HAIR_SIM_METRIC_DISTANCE_UNIT); with rod_segment_contact, the segment pushes it made.
#define HAIR_SIM_METRIC_SEGMENT_INSIDE 192u
#define HAIR_SIM_METRIC_SEGMENT_DEPTH 193u
#define HAIR_SIM_METRIC_SEGMENT_CONTACTS 194u
#define HAIR_SIM_METRIC_COUNT 196u
// A strain's bin, and the strain at a bin's lower edge (bin >= 1).
#define HAIR_SIM_METRIC_STRAIN_BIN(strain) \
    ((strain) < HAIR_SIM_METRIC_STRAIN_FIRST ? 0u : min(1u + (uint)(2.0f * log2((strain) / HAIR_SIM_METRIC_STRAIN_FIRST)), HAIR_SIM_METRIC_STRAIN_BINS - 1u))
#define HAIR_SIM_METRIC_STRETCH_LIMIT 0.02f
#define HAIR_SIM_METRIC_STRETCH_UNIT 1.0e-7f // a guide's mean stretch error is counted in these, capped at HAIR_SIM_METRIC_SUM_CAP
#define HAIR_SIM_METRIC_SPEED_UNIT 1.0e-5f   // metres per second
#define HAIR_SIM_METRIC_DEVIATION_UNIT 1.0e-5f // metres
#define HAIR_SIM_METRIC_SUM_CAP 400000.0f    // so 8,192 guides cannot overflow a row
#define HAIR_SIM_METRIC_DISTANCE_UNIT 1.0e-6f
#define HAIR_SIM_METRIC_DISTANCE_BIAS 0x80000000u

// The probe buffer (hair.probe), in uints: what the frame's targets hold at hair pixels, for the CPU to check.
//   [0] rows the probe pass found (it can pass the capacity), [1] width and [2] height of the hair visibility target,
//   [3] HAIR_PROBE_STRIDE, then from HAIR_PROBE_MATRIX_FIRST four row-major 4x4 float matrices of the main camera:
//   view, unjittered projection, previous view, previous unjittered projection.
//   From HAIR_PROBE_HEADER_WORDS, HAIR_PROBE_ROW_WORDS a row: pixel (x | y << 16), segment id, then floats: the key's
//   depth, the linear depth target, the projected depth target, the surface device depth target, the motion vector's x
//   and y, the length of the surface normal and the surface roughness.
#define HAIR_PROBE_STRIDE 4u // one pixel in this many, each way
#define HAIR_PROBE_MATRIX_FIRST 8u
#define HAIR_PROBE_HEADER_WORDS 72u
#define HAIR_PROBE_ROW_WORDS 10u
#define HAIR_PROBE_ROW_CAPACITY 131072u

#ifdef __cplusplus
static_assert(sizeof(HairInstanceGPU) == 320u);
static_assert(sizeof(HairGridStateGPU) == 64u);
static_assert(sizeof(HairGuidePoint) == 80u);
static_assert(sizeof(HairGuidePointRange) == 8u); // a plain two-uint stream, like HairPackedPoint
static_assert(sizeof(HairSceneColliderGPU) == 64u);
static_assert(sizeof(HairColliderStateGPU) == 192u);
static_assert(sizeof(HairMeshColliderGPU) == 96u);
static_assert(sizeof(HairMeshVertexGPU) == 48u);
static_assert(sizeof(HairMeshTriangleGPU) == 16u);
static_assert(sizeof(HairSimGroup) == 16u);
static_assert(sizeof(HairSimFrameGPU) == 212u);
static_assert(HAIR_SIM_METRIC_STRAIN_HISTOGRAM + HAIR_SIM_METRIC_STRAIN_BINS <= HAIR_SIM_METRIC_COUNT);
static_assert(HAIR_SIM_METRIC_LEVEL_GUIDES + HAIR_MAX_GUIDE_LEVELS == HAIR_SIM_METRIC_STRAND_INSIDE_VERTICES);
static_assert(HAIR_SIM_METRIC_STRAND_INSIDE_VERTICES < HAIR_SIM_METRIC_COUNT);
static_assert(sizeof(HairRootFrame) == 48u);
static_assert(sizeof(HairRootFramePair) == 96u);
static_assert(sizeof(HairRootCheckSample) == 8u);
static_assert(sizeof(HairFrameGPU) == 192u);
static_assert(sizeof(HairVolumeGPU) == 80u);
static_assert(HAIR_COUNTER_INSTANCE_MASK_FIRST + HAIR_COUNTER_INSTANCE_MASK_WORDS == HAIR_COUNTER_COUNT);
static_assert(sizeof(HairVisibleCluster) == 48u);
static_assert(sizeof(HairPoolVertex) == 32u);
static_assert((1u << HAIR_VIS_STRAND_BITS) == HAIR_MAX_STRANDS_PER_CLUSTER);
static_assert(HAIR_MAX_VERTEX_LEVEL <= HAIR_VIS_SEGMENT_BITS); // a strand has at most 2^HAIR_MAX_VERTEX_LEVEL segments
static_assert(HAIR_VIS_CLUSTER_SHIFT + HAIR_VIS_CLUSTER_BITS == 32u);

} // namespace br::hair
#endif

#endif // BR_HAIR_RUNTIME_GPU_TYPES_H
