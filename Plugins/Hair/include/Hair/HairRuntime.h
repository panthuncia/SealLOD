#pragma once

#include "Hair/GroomBuilder.h"
#include "Hair/HairRuntimeGPUTypes.h"
#include "Hair/ProceduralGroom.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

class Renderer;
class VirtualShadowInvalidationQueue; // BasicRenderer/Extensions/VirtualShadowCasterProvider.h
namespace org { class Buffer; }
namespace org { class Resource; }
namespace org::services { class BufferImage; }

namespace br::hair {

struct HairGpuBuffers; // src/HairGpuBuffers.h

// Rows of the pooled GPU buffers. They are made once, at these sizes, when the first groom is loaded, and never
// resized. A groom that does not fit the asset buffers, or an instance past `instances`, is refused. At the defaults
// they take about 475 MB.
struct HairCapacities {
    std::uint32_t clusters = 16384u;   // HairClusterHeader (80 B) + HairClusterAggregate (208 B)
    std::uint32_t strands = 262144u;   // HairStrandRecord (48 B) + HairRootBinding (80 B)
    std::uint32_t guides = 65536u;     // HairGuideBinding (32 B) + guide strand index (4 B)
    std::uint32_t points = 8388608u;   // HairPackedPoint (8 B)
    std::uint32_t instances = 1024u;   // HairInstanceGPU (208 B) + HairGridStateGPU (32 B)
    // Per frame, for the main view. A visible cluster that does not fit either is dropped and counted (HairGpuCounters).
    std::uint32_t visibleClusters = HAIR_MAX_VISIBLE_CLUSTERS; // HairVisibleCluster (32 B); the visibility key's limit
    // HairPoolVertex (32 B) + segment id (4 B) + lit colour (8 B, the layered path's): the drawn vertices of a frame.
    std::uint32_t poolVertices = 4194304u;
    // HairGuidePoint (80 B): guide state, lent to the instances that are simulated or keep a shape (HairGuideRowStats).
    // An instance that cannot get rows is not simulated: its strands follow their roots rigidly, and it is counted.
    std::uint32_t guidePoints = 1048576u;
    // HairGuideRodRest (32 B): the rod solver's rest state, one row per guide point of every loaded groom.
    std::uint32_t guideRest = 1048576u;
    std::uint32_t simGroups = 131072u;     // HairSimGroup (16 B): a frame's simulation thread groups, 64 guides each
    // Step S15a: guides the split kernels can take in a frame (Hair.SplitGroups, HAIR_SPLIT_RECORD_WORDS a group, and Hair.SplitThreads,
    // HAIR_SPLIT_THREAD_WORDS uints and two float3 a guide: 30 MB at 65,536). A frame with more takes the team kernel.
    std::uint32_t splitGuides = 65536u;
    std::uint32_t ties = 4096u;            // step S7: HairTie (48 B), every loaded groom's
    // uint (4 B): the voxels of the frame's density volumes, shared out every frame among the instances a view shows
    // (HairVolumeSettings). When they do not go round, every volume is made coarser.
    std::uint32_t volumeVoxels = 2097152u;
    // Per frame, for the shadow view (HairShadowSettings): the clusters it keeps (HairVisibleCluster, 32 B, and a
    // clipmap mask, 4 B) and their evaluated strands (HairPoolVertex, 32 B, and a segment id, 4 B). What does not fit
    // is dropped for the frame and counted, as in the main view.
    std::uint32_t shadowClusters = HAIR_MAX_VISIBLE_CLUSTERS;
    std::uint32_t shadowPoolVertices = 1048576u;
    // The culled rasterizer (HairRasterMode::Culled). uint (4 B) each: the first pass's items (a pool row and one of its
    // chunks; what does not fit is drawn by the late pass), and the state of every cluster of every instance (16 B; an
    // instance past them has none, and its clusters always count as in front). Each pool row also has a late mask (uint).
    std::uint32_t rasterItems = 8388608u;
    std::uint32_t clusterStamps = 262144u;
    // The collective grids (step S5): cells of HAIR_GRID_CHANNELS int32 (20 B), lent each frame to the simulated instances
    // in turn. An instance past them has no grid that frame (HairSimStatus::gridStarved).
    std::uint32_t gridCells = 1048576u;
    // Stage 4 M2: the grid cells (from the first) where an instance with a local air field can have its grid; the air passes'
    // working rows (Hair.AirWork, two float4, 32 B, a cell) cover these. A 64-cell field is 262,144 cells, a 32-cell one 32,768.
    std::uint32_t airCells = 393216u;
    // Step S10b, guide contacts (hair.sim guide_contacts, the near tier): contact rows (a guide point each: HAIR_CONTACT_SLOTS slots
    // of 32 B in Hair.Contacts and 32 B of loads in Hair.ContactLoad), held by an instance from frame to frame while it has
    // contacts (one that does not fit has none, HairSimStatus::contactStarved); the hash's buckets (uint, 4 B) and the nodes
    // its segment listings take each frame (uint4, 16 B; a listing past them is dropped and counted).
    std::uint32_t contactRows = 327680u;
    std::uint32_t contactBuckets = 262144u;
    std::uint32_t contactNodes = 1048576u;
    // Step S9: guide rows of the rod and cosserat solvers' scratch (HAIR_ROD_SCRATCH_STRIDE float4, 208 B since step S10e, a row), lent each
    // frame to the instances those solvers simulate, as many rows as the guides the simulate pass covers. An instance past
    // them is simulated in the far tier that frame (the fast solver; HairSimStatus::scratchStarved). Step S17d2: the fast solver's
    // instances take rows too (four of the thirteen float4 a point: its direct bend solve's factors), from the top down. Step S10c: 327,680
    // (60 MB), so one groom at the builder's limits (4,096 guides of 65 points: 266,240 rows) fits with room for others.
    std::uint32_t simScratchRows = 327680u;
    // Step S8a's mesh colliders (hair.mesh_collider): their proxies' vertices (HairMeshVertexGPU, 48 B, and two skinned slots
    // of a float4, 32 B) and triangles (HairMeshTriangleGPU, 16 B), every collider's; their fields' cells (uint2, 8 B: two
    // slots for a skinned collider); and the field pass's scratch for the one field it builds at a time (two uint, 8 B a
    // cell: a collider's box is coarsened to fit it). A collider that does not fit is refused. Step S11d: fields are shared
    // per entity, `meshFields` of them (HairMeshColliderGPU, 96 B), and their cells raised from 2,097,152 (16 MB, about one
    // skinned 4 mm bust) to 8,388,608 (64 MB: about five skinned 4 mm busts, or sixteen at 6 mm).
    std::uint32_t meshVertices = 65536u;
    std::uint32_t meshTriangles = 131072u;
    std::uint32_t meshFieldCells = 8388608u;
    std::uint32_t meshScratchCells = 1048576u;
    std::uint32_t meshFields = 64u;
    // Step S11d: the scene's colliders (HairSceneColliderGPU, 64 B, and HairColliderStateGPU, 192 B, the collider pass's), every
    // instance's own and the scene's together; and the entities they follow (a Hair.SimPrevious row each, 64 B). A collider
    // past them is left out and counted (HairSimStatus::collidersDropped).
    std::uint32_t sceneColliders = 4096u;
    std::uint32_t colliderEntities = 1024u;
    std::uint32_t coverGuides = 65536u; // step S11e: Hair.CoverPins rows (8 B a guide of a covered instance)
};

// Step S8a: one mesh collider's field the mesh field pass builds this frame (HairFramePlan::meshFields).
struct HairMeshFieldBuild {
    std::uint32_t row = 0u;       // its row of Hair.MeshColliders
    std::uint32_t vertices = 0u;
    std::uint32_t triangles = 0u;
    std::uint32_t cells = 0u;
    std::uint32_t columns = 0u;   // the box's columns along z (the winding sum's threads)
    std::uint32_t firstJump = 0u; // the jump flood's first step (HairMeshFirstJump of the box's longest side)
    bool close = false;           // step S10c: the field is closed (HairMeshColliderGPU::closeRadius > 0)
    bool operator==(const HairMeshFieldBuild&) const = default;
};

// The simulation controls (hair.sim). Guides are simulated with a fixed timestep; the other strands follow them.
// The guide solver (hair.sim `solver`).
enum class HairSolver : std::uint32_t {
    Fast = HAIR_SOLVER_FAST,         // XPBD: one bend sweep, the anchored shape pull, the exact stretch solve ("current" before S17c)
    Rod = HAIR_SOLVER_ROD,         // Kirchhoff rod: material frames, twist, sag-free rest state, collisions in its solve
    Cosserat = HAIR_SOLVER_COSSERAT, // Stable Cosserat Rods: Gauss-Seidel sweeps of positions and closed-form frames
};
// Stage 4 M0 (docs/hair.md, "Physical drag and media (M0)"): the drag model (hair.medium `drag`) and where the air's
// velocity comes from (hair.sim `wind_source`).
enum class HairDragModel : std::uint32_t {
    Physical = HAIR_DRAG_MODEL_PHYSICAL, // the medium's viscosity and density on each fibre (HairDragShared.h), with buoyancy
    Rate = HAIR_DRAG_MODEL_RATE,         // stage 3's exponential rate per groom (GroomPhysicalMaterial::drag), for comparison
};
enum class HairWindSource : std::uint32_t {
    Hair = HAIR_WIND_SOURCE_HAIR,             // hair.sim wind and its gust, always
    Procedural = HAIR_WIND_SOURCE_PROCEDURAL, // the ProceduralWind plugin's field where it is in the graph and blowing; else as Hair
};

// Steps S16c/S16d: whether the team kernel's guides are sorted by cost into its groups (hair.sim team_order).
enum class HairTeamOrder : std::uint32_t { Off, On, Auto };

// Step S11c: how the rod's simulate pass takes its guides (hair.sim dispatch). Both are one dispatch by rank.
enum class HairSimDispatch : std::uint32_t {
    Inline, // each thread first takes the rest test (HairRestGuide, hairSimulateShared.hlsli): a guide asleep that stays asleep
            // is finished there, without the solver's frame
    Ranks,  // every guide through the solver's frame (before step S11c; for comparisons)
    Team,   // step S12d: as Inline, with the group's threads working on its guides' points together (HairSimulateRodTeamCS); the
            // frames it does not cover take Inline's kernel (HairRuntime.cpp, the frame plan)
    Split,  // step S15a: Team's frame as a chain of kernels, one a phase, the state in memory between them (hairSimulateSplit.hlsli);
            // covers what Team covers
};

struct HairSimSettings {
    bool enabled = false; // off: every strand follows its root rigidly
    HairSolver solver = HairSolver::Rod; // docs/hair.md, "Simulation machinery": fast is the cheap tier
    Float3 gravity{ 0.0f, -9.81f, 0.0f }; // m/s^2
    // Retired in step S17c (hair.sim still accepts them; no solver reads them): the fast solver's drag, bend compliance and
    // friction share, which it now takes from each groom's physical material (GroomPhysicalMaterial) as the rod does.
    float damping = 3.0f;
    float stretchCompliance = 0.0f;       // XPBD, s^2: 0 keeps segments at their rest length
    // XPBD, s^2: how soft the pull of each point toward its rigid pose is at the tip (it stiffens toward the root). Under
    // gravity a free tip settles up to 9.81 * shapeCompliance metres from its rigid pose. It keeps the style.
    float shapeCompliance = 0.01f;
    float bendCompliance = 1.0e-5f; // retired in step S17c (above)
    float stepSeconds = 1.0f / 60.0f; // one fixed step
    std::uint32_t substeps = 4u;      // per step
    // The most steps one frame takes. A frame longer than that many steps loses the rest of its time (HairSimStatus).
    std::uint32_t maxStepsPerFrame = 4u;
    Float3 wind{};                // m/s
    // Stage 4 M0: the fluid every instance moves through (hair.medium; air by default), the drag model, and the wind's source
    // with the air speed the ProceduralWind field gives at strength 1 (m/s; its strength is a forcing scale for foliage).
    HairMedium medium = kHairMediumAir;
    // Stage 4 M0's default stays the rate: physical drag on independent fibres (no shielding yet) stretched curly guides
    // in the stress suite's winds (docs/hair.md, "Physical drag and media (M0)").
    HairDragModel dragModel = HairDragModel::Rate;
    // Stage 4 M1 (docs/hair.md, "Volumetric wind and shielding (M1)"), with the physical drag (hair.medium): shielding, the air
    // through the collective grid's fibres and the body (each cell's transmittance, hairGrid.hlsl's HairGridAirCS), with an
    // artist's scale on the fibres' optical depth; and the drag in the rod solve's mass (HairDragSolveWeight).
    bool shielding = true;
    float shieldScale = 1.0f;
    bool dragInSolve = true;
    // Stage 4 M2 (docs/hair.md, "Local airflow (M2)"), with the physical drag (hair.medium): a persistent local air field for
    // the near tier's instances, in their collective grid (made larger by airMargin, at most airResolution cells a side;
    // airHeroResolution for an instance covering at least airHeroCoverage of the view, 0: none), stepped every airInterval
    // grid frames (a hero's every frame), with vorticity confinement of strength airVorticity (of the voxel) and
    // airPressureIterations red-black Gauss-Seidel sweeps over-relaxed by airOverRelaxation; air slower than airSleepSpeed
    // (m/s) counts as still. The guides fade between it and M1's air over airFadeSeconds as they enter or leave it.
    bool airflow = false;
    std::uint32_t airResolution = 32u;
    std::uint32_t airHeroResolution = 64u;
    float airHeroCoverage = 0.0f;
    float airMargin = 0.25f;
    std::uint32_t airInterval = 1u;
    float airVorticity = 0.3f;
    std::uint32_t airPressureIterations = 20u;
    float airOverRelaxation = 1.7f;
    float airSleepSpeed = 0.02f;
    float airFadeSeconds = 0.25f;
    // Stage 4 M3 (docs/hair.md, "Anisotropic porous coupling (M3)"), with the local air field: the anisotropic porous coupling
    // (the grid's orientation tensor, the resistance tensor k_across (I - Q) + k_along Q in the field's exchange, and the fibre
    // array's drag on the guides that read the field); off: M2's isotropic exchange and M0's drag on independent fibres.
    bool airPorous = true;
    // Stage 4 M3: the local air field's sponge, the far-field condition (the disturbance vanishes far away) that its open sides
    // lack: in the HAIR_AIR_SPONGE_CELLS solved layers next to the far field, where the air flows into the grid, the disturbance
    // decays at airSponge (1/s) times ((layers + 1 - layer) / layers)^2 (0: none; air flowing out, a wake, is left alone).
    // Without it a flow through the grid, in at one side and out at the other, never stops (docs/hair.md, "Anisotropic porous
    // coupling (M3)").
    float airSponge = 20.0f;
    // Step S10a (docs/hair.md, "Physical drag and media (M0)"), with the physical drag: the drag's exposure, the share of a fibre's
    // isolated drag the fibres of a lock take (shadowing each other). Below 0 ("groom"): each guide's own, measured from its
    // groom's fibre spacing at load (GroomDragExposure), the instance row taking the groom's mean; 0 or above: that, everywhere.
    // It scales the drag rates (guides, the air field's exchange, the shielding march), not the fibres' mass or volume. Default
    // "groom" (step S10a): it acts only with the physical drag, which is opt-in.
    float exposure = -1.0f;
    HairWindSource windSource = HairWindSource::Procedural;
    float proceduralWindSpeed = 10.0f;
    float gustAmplitude = 0.5f;   // the wind's speed varies by this share of itself
    float gustFrequency = 0.7f;   // Hz
    float friction = 0.3f; // retired in step S17c (above)
    float collisionMargin = 0.002f; // metres kept between a guide point and a collider's surface
    float teleportDistance = 1.0f;  // a root that moved further than this in one frame puts its guide back on the rest pose
    // > 0: every frame simulates this much time, whatever the frame's own time step. For measuring: the statistical
    // profiler runs frames with a time step of 0, in which the simulation would take no step.
    float frameSeconds = 0.0f;
    // The per-object buffer a frame binds is whichever published version was ready, so a frame can bind the version of
    // the frame before again (a repeat: a moving entity stands still) or one two scene updates on (a skip: it covers two
    // frames' travel). The runtime counts both from the simulated entities' rows (HairSimStatus). With this on, a
    // repeat simulates no time and a skip two frames' time, so the hair follows the scene's updates and not the
    // frames: the simulation then gets the same root motion whatever the publication's timing. Off by default.
    bool followPublication = false;

    // Simulation LOD. An instance's simulation level sFrac follows its coverage: the diameter of its groom's bounds on
    // screen over the height of the view. Above 0 its level 0 guides are simulated, a guide of level k >= 1 when
    // sFrac >= k + its random offset, and every guide at the groom's level count. Between the three coverages below
    // sFrac is linear in the logarithm of the coverage.
    float lodFullCoverage = 1.0f;     // here and above every guide is simulated: sFrac is the level count
    float lodLevel0Coverage = 0.125f; // here only level 0 is: sFrac 1
    float lodOffCoverage = 0.03f;     // here and below nothing is: sFrac 0, and the strands follow their roots rigidly
    float lodRate = 2.0f;             // levels per simulated second: the most sFrac moves toward what its coverage asks for
    float lodForceLevel = -1.0f;      // >= 0: every instance takes this sFrac at once, whatever its coverage; for testing
    // > 0: the most guide points simulated over all instances. When the levels asked for need more, all of them are
    // scaled down by one factor, though never below level 0 alone.
    std::uint32_t lodPointBudget = 0u;
    float promoteSeconds = 0.25f; // how long a newly simulated guide's state is blended from what its parents give it
    float demoteSeconds = 0.25f;  // how long a guide is still simulated while its state is blended back onto that
    // Simulation follows the view. An instance no view shows any part of stops being simulated once it has been out of
    // view this long (a groom at the edge of the view does not start and stop), and has had lodSettleSeconds of
    // simulation since it last started from its rigid pose. Its guide state is kept, and it goes on from that shape when
    // a view shows it again.
    float lodViewGraceSeconds = 0.25f;
    // An instance that starts from its rigid pose is simulated this long whether or not a view shows it, at level 0
    // alone while none does: the hair settles once, unseen, so that a view that turns to it later finds it settled. 0:
    // an instance out of view is never started.
    float lodSettleSeconds = 1.5f;
    // Guide rows (HairGuideRowStats). The most rows of guide state lent out at once; 0: all of HairCapacities::guidePoints.
    std::uint32_t guidePointBudget = 0u;
    // > 0: an instance that stopped with its shape kept gives its rows back once it has not been simulated for this long
    // (simulated seconds), and then starts from its rigid pose when a view shows it. 0: it keeps them until an instance
    // in view needs rows, there are no free ones and it is the smallest on screen of those out of view.
    float guideKeepSeconds = 0.0f;
    // The rod solver's controls (docs/hair.md, "The rod solver"). Its material (stiffness, twist, friction, drag) is each
    // groom's (GroomPhysicalMaterial). An override of every groom's bend rows' compliance at 1 cm segments, s^2, for
    // sweeps (0: each groom's own; a finer strand of the same fibre is stiffer per joint: the compliance goes with the
    // segment length to the fourth); and its anchored shape pull, as shapeCompliance, which keeps strands that rise from
    // the scalp from falling over (the sag-free rest state holds them up, but is only a stable equilibrium with bend far
    // stiffer than hair's).
    float rodBendCompliance = 0.0f;
    float rodShapeCompliance = 0.005f;
    // The cosserat solver's controls (docs/hair.md, "The Cosserat solver"); its material is each groom's, as the rod's.
    // Position and orientation sweeps a substep; its stretch and shear stiffness over 4 EI / (rho A l^2); exact stretch
    // solves after the sweeps (0: none, the solver's own stretch only); its sag-free rest state; its anchored pull.
    std::uint32_t cosseratIterations = 4u;
    float cosseratStretchRatio = 0.25f;
    std::uint32_t cosseratStretchPasses = 1u;
    bool cosseratSagFree = true;
    bool cosseratFused = false; // one sweep an iteration over positions and orientations together (the paper's: two)
    float cosseratShapeCompliance = 0.005f;
    float inertiaScale = 1.0f; // share of the root's acceleration the strands feel; 1 is physical
    float maxSpeed = 20.0f;    // m/s, a point's speed relative to its root's motion is clamped to; 0: none
    // Measurement: count the point substeps in which a collider passed through a point (HairSimMetrics::tunnels). Costs
    // a test of every point against every collider each substep.
    bool countTunnels = false;
    // Step S8b: render strands of near clusters by physically guided interpolation (HairInterpShared.h; docs/hair.md,
    // "Render strands by guided interpolation (S8b)") instead of frame skinning, rod guides only. pgiDrift: the drift
    // correction's share toward the frame-skinned strand; pgiPenalty: the collider penalty's gain (0: none), keeping the
    // strand pgiMargin metres off the mesh collider's surface (the capsules' without one); pgiNearLevels: a cluster drawn
    // within this many vertex levels of its stored level is guided, and one level further it fades to frame skinning.
    // On by default since stage 4 M0 (item 0): it acts on near-tier instances that have a mesh collider only.
    bool pgi = true;
    float pgiDrift = 0.05f;
    float pgiPenalty = 1.0f;
    float pgiMargin = 0.0005f;
    float pgiNearLevels = 1.0f;
    // Measurement: with pgi on, guided in odd frames only and frame skinned in even ones (the simulation is the same either
    // way), so that one run compares the two on the same motion (a metrics row with pgi_strands above 0 is a guided frame).
    bool pgiAlternate = false;
    // The guides' turns a segment takes: "joints" (their joints' turns interpolated by parameter) or "frames" (the turn of
    // their interpolated frames between segment middles).
    bool pgiFrames = false;
    // Step S9: one sweep (this frame's; previous positions from the frame-skinned strand's moved by the guided offset) and the
    // drift's target at the drawn vertices only (HAIR_PGI_FLAG_FAST). False: step S8b's two sweeps at every stored point.
    bool pgiFast = true;
    // Test: false runs the rod solver without its sag-free rest state (HAIR_SIM_TEST_PLAIN_REST): what holds a strand up
    // is then its stiffness and what it lies on, as for a drape over a shoulder supported by friction.
    bool rodSagFree = true;
    // Step S17e, test: false runs the fast solver without its sag-free rest state (HAIR_SIM_TEST_FAST_PLAIN_REST), on the rod's
    // rows' stiffness as before it.
    bool fastSagFree = true;
    // The rod solver holds a point on a collider by static friction inside its solve (step S3). Off by default: with the
    // shape pull on, holding fights the pull and keeps draped hair moving; with the pull off it is what lets a drape over
    // a shoulder come to rest (docs/hair.md, "The rod solver"). Off: step S1's friction, after the solve only
    // (HAIR_SIM_TEST_NO_STICK).
    bool rodStick = false;
    // Since step S4e the rod always has step S4b's and S4c's exact arc bend rows and contact admission, and step S4d's pose
    // path and bounded stretch correction (docs/hair.md, "The rod solver"); their options are gone.
    // Friction through the solve and the stretch passes (step S4e, HAIR_SIM_TEST_FRICTION_SOLVE), with rodStick; off by
    // default. BR_HAIR_ROD_FRICTION_SOLVE sets it at start.
    bool rodFrictionSolve = false;
    // Step S10a (docs/hair.md, "The rod solver"; HAIR_SIM_TEST_GUARDED): the guarded substep, a forecast that halves a substep
    // before its solve, extra stretch passes while they make progress, and a substep taken back whole and halved when it still
    // ends above 0.25% strain. On by default since step S10b (orchestrator's decision). BR_HAIR_ROD_GUARDED sets it at start.
    bool rodGuarded = true;
    // Step S10e (HAIR_SIM_TEST_FIELD_FACES): a mesh field valley's second face as a second contact normal in the rod's solve.
    // On by default (it acts only on mesh colliders). BR_HAIR_ROD_FIELD_FACES sets it at start.
    bool rodFieldFaces = true;
    // Step S12a (HAIR_SIM_TEST_GOAL_OUTSIDE, HAIR_SIM_TEST_FRAME_VELOCITY): the shape pull's goal out of the colliders, and a guide in a
    // substep-scale cycle (still between frames) ending its frame with its velocity over the frame. The goal is an option (off: mixed
    // on the GPU, it moved which guides cycle; docs/hair.md "S12a results"); the frame velocity is on. BR_HAIR_ROD_GOAL_OUTSIDE,
    // BR_HAIR_ROD_FRAME_VELOCITY.
    bool rodGoalOutside = false;
    bool rodFrameVelocity = true;
    bool rodFramesSettle = true;  // steps S16b-S16d (HAIR_SIM_TEST_FRAMES_SETTLE; team and split kernels, frames with sorted guides only)
    bool rodStretchSkip = true;   // ... (HAIR_SIM_TEST_STRETCH_SKIP)
    // Step S12c (HAIR_SIM_TEST_SEGMENT_CONTACT): segment contact against capsules (thin colliders between two points). Off by default;
    // BR_HAIR_ROD_SEGMENT_CONTACT.
    bool rodSegmentContact = false;
    bool rodSegmentContactPost = false; // and again after the last stretch pass (HAIR_SIM_TEST_SEGMENT_CONTACT_POST; measurement)
    // Step S11b (HAIR_SIM_TEST_BROAD_CHECK): test every guide's collider broad phase: the colliders it left out are also tested
    // where contacts are, and the contacts they would have made are counted (HairSimMetrics::broadMisses, which must stay 0;
    // with it on the metrics are read back every frame and a miss is logged as an error). Measurement only, off.
    // BR_HAIR_BROAD_CHECK sets it at start.
    bool broadCheck = false;
    // Step S11c (docs/hair.md, "Simulation"): how the rod's simulate pass is dispatched. BR_HAIR_DISPATCH sets it at start.
    HairSimDispatch dispatch = HairSimDispatch::Team; // step S12d (S11c: Inline)
    // Step S14a (docs/hair.md, "Passes"): the passes before culling (Select through Evaluate) on the plugin's own compute queue
    // (kHairAsyncQueueName), overlapping the renderer's culling and rasterization; the rasterizer's passes wait for them. A change
    // takes effect when the frame graph is next built (any graph rebuild). BR_HAIR_ASYNC sets it at start.
    bool asyncQueue = false;
    // Step S12d (dispatch "team"): a part of the frame with at most this many of a thread group's 64 guides takes the stretch passes, the
    // frames' update and the banded solve with the group's threads on its points; one with more on each guide's thread.
    std::uint32_t teamCooperative = 16u;
    std::uint32_t teamCostly = 0u; // step S12d: % of a part's points near colliders from which it is cooperative whatever its guides (0: never)
    bool teamSort = false; // step S12d: the team kernel takes its collision work sorted by expected cost (hairSimulateTeam.hlsli); measured neutral
    // Step S13b: the team kernel's stretch passes (bit 0) and frames' update (bit 1) in one wave a guide, their tridiagonals solved by
    // parallel cyclic reduction across its lanes (hairSimulateTeam.hlsli, HairTeamCyclicSolve); off: on each guide's thread (measured faster).
    std::uint32_t teamParallel = 0u;
    // Step S16c (dispatch "team" and "split"): each instance's guides sorted into its groups by the work they took the frame before, most
    // first (hairSimulateOrder.hlsli). Exact; faster with more groups than the GPU holds at once, slower with fewer, so (S16d) Auto sorts a
    // frame whose simulate dispatch has more groups than teamResidentGroups. BR_HAIR_TEAM_ORDER (0, 1, auto).
    HairTeamOrder teamOrder = HairTeamOrder::Auto;
    // Step S16d: the team kernel's groups the GPU holds at once; 0 = from the device (DeviceTeamResidentGroups). BR_HAIR_TEAM_RESIDENT_GROUPS.
    std::uint32_t teamResidentGroups = 0u;
    // Step S17h: lanes a guide in the fast solver's kernel (1, 2, 4, 8, 16; docs/hair.md, "The fast solver"): the guide's lanes share its
    // per-point work. 0 (auto): the lanes the fullest fast row leaves idle (64 / its guides, up to 16). BR_HAIR_FAST_LANES.
    std::uint32_t fastLanes = 0u;
    // Step S15a (dispatch "split"): the most rounds of part kernels (solves, tail) the CPU records; the parts a guide has left after them
    // run in one kernel (HairSimulateSplitFinishCS). BR_HAIR_SPLIT_ROUNDS sets it at start.
    std::uint32_t splitRounds = 32u;
    // ... at most: with splitAdaptive the CPU records one more than the most parts a guide took in the last 8 frames read back
    // (Hair.SplitRounds); off: always splitRounds. BR_HAIR_SPLIT_ADAPTIVE sets it at start.
    bool splitAdaptive = true;
    // Step S10b (docs/hair.md, "Guide contacts"): sparse frictional contacts between the guides of a near-tier instance (rod
    // solver): segments of different guides closer than the sum of their lock radii (GuideContactRadii, times contactRadius)
    // push each other apart (unilateral, equal and opposite, friction with a static anchor), found through a hash of cells of
    // contactCell metres. Off by default. BR_HAIR_GUIDE_CONTACTS sets it at start.
    bool guideContacts = false;
    float contactRadius = 1.0f;
    float contactCell = 0.03f;
    // The collective grid (step S5; docs/hair.md, "Collective grid (S5)"): a grid per simulated instance, world-aligned and
    // translating with it, into which every guide splats its mass and its velocity (PIC: absolute, Galilean) once a
    // frame; at the next frame's start each simulated guide point takes a share of the other guides' velocity there (PIC,
    // gridPic per 1/60 s) and is pushed out of cells denser than gridThreshold times the densest cell of the instance's
    // rest frame (compression only, gridPressure m/s^2 at an overpressure of 1 a cell). gridVoxel: cell size, metres, made
    // larger where the groom would need more than gridMaxResolution cells a side. With both coefficients 0 the grid is
    // filled and measured (hair.sim metrics grid_*) and changes nothing.
    bool grid = true;
    float gridPic = 0.3f;
    // Step S10d: a point its colliders pushed on in the last substep (a normal reaction) takes no PIC change. Option, off.
    bool gridPicSkipHeld = false;
    float gridPressure = 0.0f;
    float gridThreshold = 1.25f;
    float gridVoxel = 0.02f;
    std::uint32_t gridMaxResolution = 32u;
    // Step S9, crowd tiers (docs/hair.md, "Crowd tiers and memory (S9)"): with a solver that keeps frames, each simulated
    // instance is near, mid or far by its coverage (the simulation LOD's): near at tierNearCoverage and above (the frame's
    // solver, the grid, guided interpolation when pgi is on), far below tierFarCoverage or beyond tierFarDistance metres
    // (0: no limit) (the frame's solver without a grid, or the fast solver: tierFarFast), mid between (the frame's solver, a grid of at most
    // tierMidGridResolution cells a side). An instance changes tier only once its coverage is tierHysteresis (a share) past
    // the boundary and it has spent tierMinSeconds in its tier; guided interpolation fades over pgiTierSeconds. A rig's
    // instances are never far. Off: every instance is near.
    bool tiers = true;
    float tierNearCoverage = 0.25f;
    float tierFarCoverage = 0.125f;
    float tierFarDistance = 0.0f;
    float tierHysteresis = 0.15f;
    float tierMinSeconds = 0.5f;
    std::uint32_t tierMidGridResolution = 16u;
    float pgiTierSeconds = 0.25f;
    // The far tier's solver (hair.sim tier_far_fast): the frame's solver without a grid (false, the default), or the fast solver carrying the frames (true:
    // cheaper, but a groom leaving the far tier is kicked by the change of solver: docs/hair.md, "Crowd tiers and memory (S9)").
    bool tierFarFast = false;
    // Step S9, sleep: a simulated guide whose fastest point stays under sleepSpeed (m/s) for sleepSeconds with nothing that
    // would move it takes no substeps until something does (its root, its colliders, the grid, a global control, a blend);
    // evaluated guides whose parents sleep are not evaluated again. 0: no guide sleeps.
    float sleepSpeed = 0.002f;
    float sleepSeconds = 0.5f;
    // (Step S4d's selective refinement went in step S4e: it lowered curls' frame-end strain but neither their lingering nor
    // their rest speed.)
    bool operator==(const HairSimSettings&) const = default;
};

// A sphere or a capsule (a != b) in the rest space of an instance's entity: its mesh space, the groom's. It follows
// the instance's attach bone when it has one, and the entity's transform; a `body` collider is in the mesh space of the
// instance's body entity (HairRuntime::SetColliders) and follows that entity instead: shoulders that stay where they
// are while the head turns on them. Step S11d: one with an `entity` is in that entity's mesh space and follows it (any number
// of bodies), and with a `bone` (index) that joint of its pose.
struct HairCollider {
    Float3 a{};
    Float3 b{};
    float radius = 0.0f;
    bool body = false;
    std::string entity;
    std::uint32_t bone = 0xFFFFFFFFu;
};

// One instance's simulation metrics for one frame, read back after it (HAIR_SIM_METRIC_* in HairRuntimeGPUTypes.h).
// Stretch, speed and clearance are over the simulated points of its guides: every point but a guide's first two, which
// are held on the root.
struct HairSimMetrics {
    bool valid = false;
    std::uint32_t instance = 0u;
    std::uint64_t frame = 0u;
    std::uint64_t steps = 0u;          // HairSimStatus::steps as of that frame
    std::uint32_t guides = 0u;
    float stretchMax = 0.0f;           // largest |length / rest length - 1| of a segment
    float stretchMean = 0.0f;          // mean over guides of each guide's mean
    std::uint32_t stretchedGuides = 0u; // guides with a segment more than HAIR_SIM_METRIC_STRETCH_LIMIT (2%) off
    float speedMax = 0.0f;             // m/s
    float speedMean = 0.0f;            // mean over guides of each guide's mean point speed, m/s
    float deviationMean = 0.0f;        // mean over guides of each guide's mean distance from its rigid pose, metres
    bool hasColliders = false;
    float colliderDistance = 0.0f;     // smallest signed distance of a point to a collider's surface, metres
    // The same for the vertices the main view draws (guides and interpolated strands, from a strand's third stored
    // point on), and how many of them were inside a collider. Interpolated strands are not collided themselves.
    bool hasStrandClearance = false;
    float strandColliderDistance = 0.0f;
    std::uint32_t strandInsideVertices = 0u;
    std::uint32_t strandInsideStrands = 0u; // drawn strands with at least one of those vertices
    // Step S8b (interpolated strands of the main view): the mean depth of the vertices inside, metres; strands guided and
    // segments the penalty solved again; the guided vertices' mean and largest distance from frame skinning; the mean over
    // strands of their vertices' mean move from the previous frame's evaluation and the largest move of a vertex; the mean
    // and largest |drawn length / rest length - 1|.
    float strandInsideDepthMean = 0.0f;
    std::uint32_t pgiStrands = 0u;
    std::uint32_t pgiPenalties = 0u;
    float pgiOffsetMean = 0.0f;
    float pgiOffsetMax = 0.0f;
    float vertexMotionMean = 0.0f;
    float vertexMotionMax = 0.0f;
    float lengthErrorMean = 0.0f;
    float lengthErrorMax = 0.0f;
    // Strain (length - rest length) / rest length of the guides' simulated segments: the largest compression, and the
    // 50th, 95th and 99th percentiles of |strain| over every segment of the frame (the upper edge of the histogram bin it
    // falls in: bins a factor sqrt 2 wide from 1e-6), and how many segments that is over.
    float compressionMax = 0.0f;
    float strainP50 = 0.0f;
    float strainP95 = 0.0f;
    float strainP99 = 0.0f;
    std::uint32_t strainSegments = 0u;
    // The evaluate pass: how far the first vertex of a drawn strand was from its root frame before it was put on it.
    std::uint32_t guideRoots = 0u;     // drawn strands that are simulated guides
    float guideRootError = 0.0f;       // metres
    std::uint32_t strandRoots = 0u;    // drawn strands interpolated from guides
    float strandRootError = 0.0f;
    std::uint32_t resetGuides = 0u;    // guides put back on the rest pose in that frame
    std::uint32_t resumedGuides = 0u;  // guides that started in that frame from the shape the instance was left in
    // Guides that went on from rows not written for this instance in the frame before: 0 unless the lending of guide
    // rows and the passes disagree.
    std::uint32_t staleGuides = 0u;
    // Furthest a guide's root was, when the frame began, from the root frame the renderer calls the previous one: above
    // rounding when the frame did not follow the one the guide was last simulated in (a scene version bound twice, or
    // skipped).
    float rootShift = 0.0f;
    // Simulation LOD.
    float simLevel = 0.0f;    // sFrac in that frame; 0 with no guides: the instance was not simulated
    float targetLevel = 0.0f; // what its coverage (or the forced level, or the budget) asked for
    float coverage = 0.0f;    // the diameter of the groom's bounds on screen over the view's height; 0 when not known
    // How much of that is inside a view (HairRuntime.cpp's OnScreenExtent): 0 when no view shows any part of the groom,
    // and very large when the camera is inside its bounds or the bounds are not known on the CPU.
    float viewExtent = 0.0f;
    bool inView = false;      // viewExtent is above 0
    bool holdsRows = false;   // it had guide rows in that frame: it was simulated, or keeps a shape
    bool starved = false;     // a view shows it and its size asks for simulation, but it could not get guide rows: it follows rigidly
    std::uint32_t levelCount = 0u; // the groom's guide levels
    std::array<std::uint32_t, HAIR_MAX_GUIDE_LEVELS> levelGuides{}; // guides simulated, by level; `guides` is their sum
    std::uint32_t simulatedPoints = 0u; // points of the simulated guides
    std::uint32_t evaluatedGuides = 0u; // guides evaluated from their parents
    std::uint32_t blendingGuides = 0u;  // simulated guides in a promotion or demotion blend
    std::uint32_t promotedGuides = 0u;  // guides that became simulated in that frame
    std::uint32_t demotedGuides = 0u;   // guides whose demotion ended in that frame
    // A guide's motion is the furthest any of its points moved in the frame relative to its root's own move. The
    // largest over the guides that changed state in that frame or the one before or are in a blend, and over the others.
    float transitionMotion = 0.0f;
    float steadyMotion = 0.0f;
    // The rod solver (HAIR_SIM_METRIC_CONTACT_RELEASES and after): over the frame's guides and substeps, contacts the
    // solve let go of, solves taken again after a release, the frames' Newton iterations, and the largest turn a
    // substep's last iteration still made (radians).
    std::uint32_t contactReleases = 0u;
    std::uint32_t contactResolves = 0u;
    std::uint32_t twistIterations = 0u;
    float twistResidual = 0.0f;
    // The most substeps a guide took in the frame (its root's, its fastest point's or a collider's travel), and with
    // HairSimSettings::countTunnels the point substeps a collider passed through a point in (docs/hair.md, "The rod solver").
    std::uint32_t substepsMax = 0u;
    std::uint32_t tunnels = 0u;
    // Contact admission (step S4c): contacts the solves crossed and took in, and the deepest a point ended a substep's last
    // solve inside a collider, before the projections (metres).
    std::uint32_t contactAdmissions = 0u;
    float solvePenetration = 0.0f;
    // Step S4d: the largest |strain| at any substep's end; stretch passes that raised the largest strain, of them those the
    // bound took shorter and left out; guides that took refined substeps and the substeps they added.
    float substepStrainMax = 0.0f;
    std::uint32_t stretchRaised = 0u;
    std::uint32_t stretchShortened = 0u;
    std::uint32_t stretchDiscarded = 0u;
    // Step S4e (rod_friction_solve): HAIR_SIM_METRIC_FRICTION_SLIDES, _STRETCH_RELEASES, _FRICTION_OVERSHOOTS.
    std::uint32_t frictionSlides = 0u;
    std::uint32_t stretchReleases = 0u;
    std::uint32_t frictionOvershoots = 0u;
    std::uint32_t nonfiniteResets = 0u; // step S4f: HAIR_SIM_METRIC_NONFINITE_RESETS
    // Step S5, the collective grid (HAIR_SIM_METRIC_GRID_*): its resolution and voxel that frame (0: none), occupied cells,
    // cells over the pressure's threshold, the largest cell mass and the total (kilograms), the rest frame's largest cell
    // mass, the guide points the simulate pass changed, and the mean change it gave them (m/s) by the PIC and the pressure.
    std::uint32_t gridResolution = 0u;
    float gridVoxel = 0.0f;
    float gridKilogramsPerUnit = 0.0f; // a mass unit (HairGridShared.h), for this instance
    std::uint32_t gridCells = 0u;
    std::uint32_t gridDenseCells = 0u;
    float gridMassMax = 0.0f;
    float gridMass = 0.0f;
    float gridRestMassMax = 0.0f;
    std::uint32_t gridPoints = 0u;
    float gridPicMean = 0.0f;
    float gridPressureMean = 0.0f;
    // Step S7: the ties (HAIR_SIM_METRIC_TIE_*): the largest distance a free tie's member ended a substep's projections past
    // its radius (m), the share of the weight of the hair past the ties that their clamps carried in the frame's last substep,
    // and the largest slide of a sliding tie (m).
    float tieContainment = 0.0f;
    float tieLoadShare = 0.0f;
    float tieSlide = 0.0f;
    // Step S9: its tier that frame (HAIR_SIM_TIER_*), its scratch rows, and sleep (HAIR_SIM_METRIC_SLEEPING_GUIDES, _WOKEN_GUIDES,
    // _SLEEPING_EVALUATED): simulated guides asleep, guides that woke, evaluated guides asleep.
    std::uint32_t tier = 0u;
    std::uint32_t scratchRows = 0u;
    // Step S17b: the solver that simulated it that frame (HAIR_SOLVER_*).
    std::uint32_t solver = HAIR_SOLVER_ROD;
    std::uint32_t sleepingGuides = 0u;
    std::uint32_t wokenGuides = 0u;
    std::uint32_t sleepingEvaluated = 0u;
    // Stage 4 M1 (HAIR_SIM_METRIC_AIR_*): the guide points a grid shielded at the frame's start, their mean transmittance, the
    // points downwind of the groom's centre and their mean transmittance, the points the air reaches with less than half its
    // relative velocity (inner), and the mean drag per unit mass (m/s^2) on inner and outer points.
    std::uint32_t airPoints = 0u;
    float airTransmittanceMean = 1.0f;
    float airTransmittanceRms = 1.0f; // what the asset's instances without a grid take
    std::uint32_t airLeewardPoints = 0u;
    float airLeewardMean = 1.0f;
    float airWindwardMean = 1.0f;
    std::uint32_t airInnerPoints = 0u;
    float airInnerForceMean = 0.0f;
    float airOuterForceMean = 0.0f;
    float airFarTransmittance = 1.0f; // what the instance's guides took when it had no grid (its asset's)
    // The momentum balance (N): what the air lost crossing the grid's cells and what the guide points took along the flow.
    float airLost = 0.0f;
    float airTaken = 0.0f;
    // Stage 4 M2, the local air field (HAIR_SIM_METRIC_AIR_FIELD_* and the rest): its weight, steps that frame, cells solved
    // and solid, the divergence's root mean square and largest, as a speed (|div| voxel, m/s), after the projection and before,
    // the air's kinetic energy relative to the free air (J) and the fastest disturbance (m/s), the wake (cells, and their mean
    // speed along the free air over its speed), the guide points that read it and the fastest air relative to one (m/s).
    float airFieldWeight = 0.0f;
    std::uint32_t airFieldSteps = 0u;
    std::uint32_t airFieldCells = 0u;
    std::uint32_t airFieldSolid = 0u;
    float airDivergenceRms = 0.0f;
    float airDivergenceMax = 0.0f;
    float airDivergenceBeforeRms = 0.0f;
    float airDivergenceFinalRms = 0.0f; // after the exchange with the hair, which the next step's projection removes
    float airEnergy = 0.0f;
    float airSpeedMax = 0.0f;
    std::uint32_t airWakeCells = 0u;
    float airWakeSpeed = 0.0f;
    std::uint32_t airFieldPoints = 0u;
    float airRelativeMax = 0.0f;
    float airTakenSteps = 0.0f; // stage 4 M3: HAIR_SIM_METRIC_AIR_TAKEN_STEPS, N
    // Step S10a, the guarded substep: HAIR_SIM_METRIC_GUARD_*.
    std::uint32_t guardSubsteps = 0u;
    std::uint32_t guardSplits = 0u;
    std::uint32_t guardRetries = 0u;
    std::uint32_t guardExtraPasses = 0u;
    std::uint32_t guardCapped = 0u;
    std::uint32_t wavePartsMax = 0u; // step S10g: HAIR_SIM_METRIC_WAVE_PARTS
    std::uint32_t guardFutile = 0u;  // step S10g: HAIR_SIM_METRIC_GUARD_FUTILE
    std::uint32_t guardSqueezed = 0u; // step S11a: HAIR_SIM_METRIC_GUARD_SQUEEZED
    std::uint32_t coveredGuides = 0u; // step S11a: HAIR_SIM_METRIC_COVERED_GUIDES
    std::uint32_t activeGuides = 0u;  // step S11c: HAIR_SIM_METRIC_ACTIVE_GUIDES
    std::uint32_t frameVelocityGuides = 0u; // step S12a: HAIR_SIM_METRIC_FRAME_VELOCITY_GUIDES
    std::uint32_t segmentInside = 0u;   // step S12c: HAIR_SIM_METRIC_SEGMENT_INSIDE (count_tunnels)
    float segmentDepth = 0.0f;          // step S12c: HAIR_SIM_METRIC_SEGMENT_DEPTH, metres
    std::uint32_t segmentContacts = 0u; // step S12c: HAIR_SIM_METRIC_SEGMENT_CONTACTS
    std::uint32_t workMax[HAIR_SIM_METRIC_WORK_FIELDS] = {}; // step S12b: HAIR_SIM_METRIC_WORK_MAX (the slowest guide's serial work)
    std::uint32_t workSum[HAIR_SIM_METRIC_WORK_FIELDS] = {}; // step S12b: HAIR_SIM_METRIC_WORK_SUM
    // Step S11e (hair.cover): HAIR_SIM_METRIC_COVER_GUIDES, _POINTS, _CULLED, _CLAMPED, _POKING.
    std::uint32_t coverGuides = 0u;
    std::uint32_t coverPoints = 0u;
    std::uint32_t coverCulled = 0u;
    std::uint32_t coverClamped = 0u;
    std::uint32_t coverPoking = 0u;
    // Step S11b: of the guides that took substeps (broadGuides), the colliders their broad phase kept (summed), the substeps the
    // frame asked of each by HAIR_SIM_METRIC_SUBSTEP_BIN, and with broadCheck the misses and the closest gap of a collider left out
    // (hasBroadClosest: one was tested).
    std::uint32_t broadGuides = 0u;
    std::uint32_t broadColliders = 0u;
    std::uint32_t substepBins[HAIR_SIM_METRIC_SUBSTEP_BIN_COUNT] = {};
    std::uint32_t broadMisses = 0u;
    bool hasBroadClosest = false;
    float broadClosest = 0.0f;
    // Step S10b, guide contacts: HAIR_SIM_METRIC_CONTACT*; contactLiftShare is the contacts' vertical force over the simulated
    // guides' weight (the share of the weight they pass from guide to guide).
    std::uint32_t contacts = 0u;
    std::uint32_t contactsLoaded = 0u;
    std::uint32_t contactsSliding = 0u;
    std::uint32_t contactsCreated = 0u;
    std::uint32_t contactsReleased = 0u;
    std::uint32_t contactListingsDropped = 0u;
    std::uint32_t contactVisitsCut = 0u;
    std::uint32_t contactSlotsFull = 0u;
    std::uint32_t contactCandidates = 0u;
    float contactLiftShare = 0.0f;
};


struct HairSimStatus {
    HairSimSettings settings;
    std::uint64_t steps = 0u;          // fixed steps taken since the simulation was last enabled or reset
    double simulatedSeconds = 0.0;
    double droppedSeconds = 0.0;       // frame time not simulated because a frame hit maxStepsPerFrame
    std::uint64_t cappedFrames = 0u;   // frames that did
    std::uint32_t lastFrameSteps = 0u;
    // Frames whose per-object buffer repeated the frame before's version, or skipped one, for a simulated entity that
    // was moving (HairSimSettings::followPublication).
    std::uint64_t publicationRepeats = 0u;
    std::uint64_t publicationSkips = 0u;
    // Step S11a: frames in which a mesh field on another entity (neither the instance's nor its body) had a publication's previous
    // model other than the one the frame before bound (what the field took as its previous pose before S11a), and the furthest
    // its origin was from that.
    std::uint64_t fieldPreviousMismatches = 0u;
    float fieldPreviousShiftMax = 0.0f;
    // Step S11b, with HairSimSettings::broadCheck: the broad phase's misses over every frame read back, the frames that had any,
    // and the closest gap of a collider it left out.
    std::uint64_t broadMisses = 0u;
    std::uint64_t broadMissFrames = 0u;
    float broadClosest = 1.0e6f;
    std::uint32_t guidePoints = 0u;    // rows of guide state lent out
    // Step S15a (dispatch "split"): the most parts a guide took in the last frame read back, the part kernels' rounds the CPU records,
    // and the groups whose parts the last read-back frame's Finish kernel took (the rounds were too few).
    std::uint32_t splitPartsSeen = 0u;
    std::uint32_t splitRounds = 0u;
    std::uint32_t splitFinishGroups = 0u;
    // Step S16d: whether the last frame's guides were sorted (team_order), its simulate dispatch's groups, and the resident groups compared.
    bool teamOrdered = false;
    std::uint32_t fastLanes = 1u; // step S17h: the last frame's fast dispatch's lanes a guide
    std::uint32_t simulateGroups = 0u;
    std::uint32_t teamResidentGroups = 0u;
    std::uint32_t gridCells = 0u;      // step S5: grid cells lent out this frame
    std::uint32_t gridStarved = 0u;    // simulated instances with no grid this frame (HairCapacities::gridCells ran out)
    std::uint32_t contactInstances = 0u; // step S10b: instances with guide contacts this frame
    std::uint32_t contactRows = 0u;      // and the contact rows they hold
    std::uint32_t contactStarved = 0u;   // near-tier instances that wanted contacts and found no rows
    std::uint32_t airFieldInstances = 0u; // stage 4 M2: instances with a local air field this frame
    // Step S9: scratch rows lent out this frame, and instances the frame's solver would have simulated that got none (they
    // were simulated in the far tier); simulated instances by tier (near, mid, far) this frame; tier changes so far.
    std::uint32_t scratchRows = 0u;
    std::uint32_t scratchStarved = 0u;
    // Step S17d2: the fast solver's rows (its direct bend solve's factors, lent from the top of the scratch), and fast-solved instances
    // that got none (their guides took S17d's sweep).
    std::uint32_t fastScratchRows = 0u;
    std::uint32_t fastScratchStarved = 0u;
    std::array<std::uint32_t, 3> tierInstances{};
    std::uint64_t tierChanges = 0u;
    std::vector<HairSimMetrics> metrics; // the newest readback of each instance that has one
};

// Guide state is lent to instances out of one buffer (HairCapacities::guidePoints rows), a contiguous range each, as
// many rows as the groom has guide points. An instance takes rows when it starts being simulated and holds them while it
// is simulated or keeps the shape it stopped with. It gives them back:
//   - at once, when it stops with nothing to keep (its level went to 0 and it blended back onto the rigid pose, the
//     simulation was turned off, Clear), and when it has a kept shape but is now too small on screen to be simulated;
//   - after HairSimSettings::guideKeepSeconds without being simulated, when that is set;
//   - when an instance in view needs rows and none are free (or HairSimSettings::guidePointBudget is reached): from
//     the instances no view shows, kept shapes and instances simulated out of view alike (settling unseen, or in the
//     grace after leaving), the smallest on screen first.
// An instance that loses rows that way (an eviction) starts from its rigid pose when a view next shows it. An instance
// in view is never evicted for another, so when instances in view need more rows than there are, the ones that asked
// last follow rigidly until rows come free (starved). An instance that would settle out of view takes free rows only.
// Ranges are first-fit and merged when freed, never moved: a request can fail on fragmentation with enough rows free
// in total, and then evicts as if there were not.
struct HairGuideRowStats {
    std::uint32_t capacityRows = 0u;
    std::uint32_t budgetRows = 0u;        // the smaller of the capacity and HairSimSettings::guidePointBudget
    std::uint32_t rowsInUse = 0u;         // lent out now
    std::uint32_t rowsActive = 0u;        // of those, to instances simulated in the last frame
    std::uint32_t highWaterRows = 0u;     // the most lent out at once, since the buffers were made
    std::uint32_t largestFreeRows = 0u;   // the largest range a request can take now
    std::uint32_t holders = 0u;           // instances holding rows
    std::uint32_t activeHolders = 0u;     // simulated in the last frame
    std::uint32_t starvedInstances = 0u;  // in view, to be simulated, without rows: following rigidly
    std::uint32_t unsettledInstances = 0u; // out of view, would settle unseen, no free rows for it
    std::uint64_t allocations = 0u;       // ranges lent
    std::uint64_t releases = 0u;          // given back with nothing lost
    std::uint64_t evictions = 0u;         // taken back with a kept shape or a running simulation lost
    std::uint64_t evictionsForRows = 0u;  // ... because an instance in view needed rows, or the budget fell
    std::uint64_t evictionsByAge = 0u;    // ... by guideKeepSeconds
    std::uint64_t allocationFailures = 0u; // times an instance in view could not get rows (once per time it starts to starve)
};

// One pooled buffer's use: rows of rowBytes each.
struct HairBufferUse {
    std::string name;
    std::uint32_t rowBytes = 0u;
    std::uint64_t capacityRows = 0u;
    std::uint64_t usedRows = 0u;      // now; for the buffers a frame fills on the GPU, in the newest frame read back
    std::uint64_t highWaterRows = 0u; // the most since the buffers were made; for those buffers, over the frames read back
};

// How the rasterizer treats a strand thinner than its one-pixel footprint: HAIR_COVERAGE_* (HairRuntimeGPUTypes.h).
enum class HairCoverageMode : std::uint32_t {
    Off = HAIR_COVERAGE_OFF,                 // every footprint pixel is written: a strand is at least a pixel wide and opaque
    White = HAIR_COVERAGE_WHITE,             // written with the probability of the strand's coverage: a hash per pixel, strand and frame
    Interleaved = HAIR_COVERAGE_INTERLEAVED, // the same from interleaved gradient noise, shifted per frame and per strand
};

// The LOD controls. They are commands (hair.lod), not settings: a plugin cannot register a setting.
struct HairLodSettings {
    // A cluster draws all its strands while neighbouring strands are at least this many pixels apart, and a share in
    // proportion below that (HairLodDetailLevel).
    float errorPixels = 1.0f;
    // wMax: the most a drawn strand is widened to make up for dropped ones. At HAIR_MAX_STRANDS_PER_CLUSTER a cluster
    // down to its last strand still carries all its coverage.
    float maxWidthScale = 64.0f;
    float minDetail = 0.02f;    // lMin
    float forceDetail = 0.0f;   // > 0: every cluster takes this detail level; for testing
    float segmentPixels = 4.0f; // vertex LOD: the length on screen a drawn segment aims for
    // Keep the last selection (visible clusters, strand counts, vertex levels) while the camera moves. The kept strands
    // are still evaluated and rasterized every frame. A change to the active instances selects once more.
    bool freeze = false;
    HairCoverageMode coverage = HairCoverageMode::White;
    // Add every segment's coverage into the coverage target. Off by default: it costs one more atomic per footprint
    // pixel, which doubles the rasterizer's time with a dense groom filling the view. The `coverage` debug view turns it
    // on while it is shown, and the counters pixelsCovered and coverageSum do not need it.
    bool accumulateCoverage = false;
    // The detail level is (strand spacing on screen / errorPixels) to this power, in [1, 3]. 1: drawn strands fall as one
    // over the distance. 2: as its square, like the area a groom covers; the width scale then has to make up the coverage.
    float detailExponent = 1.0f;
    bool operator==(const HairLodSettings&) const = default;
};

// How hair gets into the frame: HAIR_PATH_* (HairRuntimeGPUTypes.h).
enum class HairRenderPath : std::uint32_t {
    Surface = HAIR_PATH_SURFACE, // the nearest accepted segment of a pixel becomes an opaque surface the deferred pass lights
    Layered = HAIR_PATH_LAYERED, // three layers and the summed coverage, lit per strand vertex and blended over the frame
};

// Where the shade pass takes a vertex's lights from: HAIR_LIGHTS_*.
enum class HairLightLookup : std::uint32_t {
    List = HAIR_LIGHTS_LIST, // every active light, by its range: right in any recipe
    Grid = HAIR_LIGHTS_GRID, // the light grid's forward runs: right only where the recipe builds them (ClusterLodAlphaTechnique)
};

// How the layered path's rasterizer works (hair.render `raster`).
enum class HairRasterMode : std::uint32_t {
    Direct = 0u, // hairRaster.hlsl: one thread per pool row draws its whole segment; every strand of the pool is drawn
    Culled = 1u, // hairRasterCulled.hlsl: chunks of segments, hair behind hair skipped, in two passes
    // The culled one in a frame where a groom in view has strands at least autoWidthPixels wide on screen (there hair
    // hides hair, and it is several times faster), the direct one otherwise (there it is the cheaper of the two).
    Auto = 2u,
};

// Which chunks the culled rasterizer's first pass draws (hair.render `first_pass`); the late pass tests the others
// against the hidden depths the first pass left, and draws those that are not hidden.
enum class HairFirstPass : std::uint32_t {
    All = 0u,      // every chunk; there is no late pass
    Previous = 1u, // the chunks the frame before did not hide, of clusters that drew a pixel lately
    Prefix = 2u,   // the first eighth of each cluster's drawn strands
    Both = 3u,     // either
};

// The rendering controls (hair.render). The path, and the layered path's own controls.
struct HairRenderSettings {
    HairRenderPath path = HairRenderPath::Surface;
    // A pixel whose composited hair alpha is at least this takes hair's depth and motion vector (its nearest layer's);
    // below it the pixel keeps those of what is behind the hair.
    float depthAlpha = 0.5f;
    // The rasterizer stops adding to a pixel's coverage once it holds this many pixels' worth: the alpha that sum gives
    // is then 1 to within exp(-(this - 3)). 0: every covered pixel adds, always.
    float coverageSaturation = 0.0f;
    // Give the upscaler a reactive mask (Extensions/UpscalerReactiveMask.h): where a pixel's hair and what is behind it
    // move differently, by reactiveStrength times the share of the pixel that does not move with the pixel's motion
    // vector, reached in full when the two motions are reactivePixels apart.
    bool reactiveMask = true;
    float reactiveStrength = 1.0f;
    float reactivePixels = 1.0f;
    float ambient = 1.0f; // scale of the environment term
    HairLightLookup lights = HairLightLookup::List;
    // The rasterizer (hairRasterCulled.hlsl has the scheme).
    HairRasterMode raster = HairRasterMode::Auto;
    float autoWidthPixels = 0.75f; // Auto: the strand width on screen, at a groom's middle, from which the culled rasterizer runs
    bool opaqueCoverage = true;    // a strand that covers its pixel whole saturates the pixel's coverage
    bool occludeOpaque = true;     // ... and hides the hair behind it
    bool occludeSaturated = true;  // a pixel whose coverage in front of its split depth saturates hides the hair behind that
    float saturation = 10.0f;      // that saturation, in pixels' worth of coverage
    HairFirstPass firstPass = HairFirstPass::Previous;
    bool rasterProfile = false;    // count the rasterizer's loop iterations by wave (lane occupancy); costs time
    float hintDecay = 0.8f;        // how long the first pass's guess remembers a tile's larger hidden depths: the share kept a frame; 0: the last frame's alone
    bool latePass = true;          // false, for measurement only: the late pass draws nothing (hair can be missing)
    // The share of its strands a cluster keeps in the pool while no pixel shows it (behind the head, under hair that
    // hides it); 1: all. The share moves by detailRateUp or detailRateDown a frame.
    float hiddenDetail = 0.25f;
    float detailRateUp = 0.25f;
    float detailRateDown = 0.02f;
    bool operator==(const HairRenderSettings&) const = default;
};

// The density volumes (hair.volume): the layered path's self-shadowing and multiple scattering. Every frame each
// instance a view shows gets a box of cubic voxels around its groom, sized from the groom's size on screen, which the
// voxelize pass fills from the frame's strand pool and the shade pass marches toward every light (HairVolumeGPU).
struct HairVolumeSettings {
    // Off: no volume is built and hair is lit as without one, by every light in full.
    bool enabled = true;
    // The light the hair in the way scatters forward, and the light the hair around a fibre scatters back (dual
    // scattering, HairScatterShared.h). Off: the fibres in the way only shadow.
    bool dualScattering = true;
    // The size of a voxel on screen, in pixels, at the groom's distance: a volume's resolution follows its groom's size
    // on screen.
    float voxelPixels = 8.0f;
    // The most voxels along a volume's longest side: near the camera a voxel is larger on screen than voxelPixels.
    std::uint32_t maxResolution = 96u;
    // The most voxels over all the frame's volumes; 0: HairCapacities::volumeVoxels. Over it every volume's voxels are
    // made larger by one factor until they fit; if the coarsest volumes (2 voxels along the longest side) still do not fit, the
    // instances smallest on screen get none and are lit as without one.
    std::uint32_t voxelBudget = 0u;
    std::uint32_t steps = 8u;            // samples of a march toward a light
    std::uint32_t environmentSteps = 4u; // ... and toward one of the environment's four directions
    float bias = 1.0f;                   // voxels a march skips at its start
    float densityFactor = 0.7f;          // Zinke et al.'s d_f and d_b
    // The box is the groom's rest bounds grown on every side by this share of their longest side, for hair the
    // simulation moves and for strand width. Hair outside it is not in the volume.
    float margin = 0.1f;
    // Voxels of the opaque shell marked under every root, which stands for the head the hair grows on; 0: none.
    std::uint32_t scalpDepth = 3u;
    bool trilinear = true;       // a deposit is shared by the 8 voxels around it; off: the nearest takes it
    bool jitterPerFrame = false; // a march's offset changes every frame; off: it is the vertex's own, always
    bool operator==(const HairVolumeSettings&) const = default;
};

// Shadow casting (hair.shadows): hair drawn into the sun's virtual shadow map, on the layered path. The shadow view
// keeps the clusters that lie over a shadow page drawn this frame, evaluates them at a level of detail set by the shadow
// texel, and rasterizes them with their coverage dithered (hairShadow.hlsl).
enum class HairShadowCoverage : std::uint32_t {
    Temporal = 0u, // a texel is written with the probability of the strand's coverage, by a pattern new every frame
    Fixed = 1u,    // ... by a pattern that is the texel's and the strand's own, the same every frame
    Opaque = 2u,   // every footprint texel is written: a strand shadows as if a texel wide
};

struct HairShadowSettings {
    // Off: hair is in no shadow map, and is lit exactly as without this.
    bool enabled = true;
    // A shadow texel counts as this many when the shadow view picks a cluster's level of detail: at 2 it draws the
    // strands and vertices the main view would draw at twice the distance.
    float detailScale = 2.0f;
    float forceDetail = 0.0f; // above 0: every cluster takes this detail level in the shadow view. For testing.
    HairShadowCoverage coverage = HairShadowCoverage::Temporal;
    // Metres an opaque occluder inside a groom's box must be nearer the sun than a hair vertex to shadow it, on top of
    // two shadow texels.
    float receiverBias = 0.005f;
    // Within this distance of the camera the shadow map redraws deformable casters every frame (its dynamic layer),
    // hair among them; beyond it hair's shadow is cached and redrawn where a groom moved.
    float dynamicRadius = 16.0f;
    bool operator==(const HairShadowSettings&) const = default;
};

// Shadow casting in the last frame, on the CPU. The GPU's counts are HairGpuCounters'.
struct HairShadowStats {
    bool active = false;                  // hair was drawn into the shadow map (enabled, the layered path, a shadow map)
    std::uint32_t instances = 0u;         // instances the shadow view was given
    std::uint32_t movedInstances = 0u;    // ... of which moved, or were simulated: their pages are invalidated
    std::uint32_t invalidations = 0u;     // bounds enqueued for the shadow map this frame
    std::uint64_t totalInvalidations = 0u;
    std::uint64_t droppedInvalidations = 0u; // the queue was full, or there was none
};

// The density volumes of the last frame.
struct HairVolumeStats {
    std::uint32_t volumes = 0u;         // instances that got one
    std::uint32_t droppedVolumes = 0u;  // instances in view that got none: the budget did not hold the coarsest
    std::uint32_t unknownInstances = 0u; // active instances whose place the CPU did not know (no matrices): none either
    std::uint32_t voxels = 0u;          // voxels in use
    std::uint32_t capacityVoxels = 0u;
    std::uint32_t budgetVoxels = 0u;
    std::uint32_t highWaterVoxels = 0u; // the most in use in a frame
    float coarsening = 1.0f;            // the factor every voxel was enlarged by to fit the budget; 1: none
    std::uint32_t largestResolution = 0u; // the most voxels along a side of any volume
    float smallestVoxel = 0.0f;         // metres
    float largestVoxel = 0.0f;
};

// What the debug overlay colours hair pixels by: HAIR_DEBUG_VIEW_* (HairRuntimeGPUTypes.h). Off draws nothing.
enum class HairDebugView : std::uint32_t {
    Off = HAIR_DEBUG_VIEW_OFF,
    Cluster = HAIR_DEBUG_VIEW_CLUSTER,
    Detail = HAIR_DEBUG_VIEW_DETAIL,
    Strand = HAIR_DEBUG_VIEW_STRAND,
    Rank = HAIR_DEBUG_VIEW_RANK,
    VertexLevel = HAIR_DEBUG_VIEW_VERTEX_LEVEL,
    Coverage = HAIR_DEBUG_VIEW_COVERAGE,
    Layers = HAIR_DEBUG_VIEW_LAYERS, // the layered path's
    Alpha = HAIR_DEBUG_VIEW_ALPHA,   // the layered path's
    Reactive = HAIR_DEBUG_VIEW_REACTIVE, // the layered path's
    // The layered path's, drawn by the shade pass: hair lit by one part of its response alone. The overlay draws nothing.
    LobeR = HAIR_DEBUG_VIEW_LOBE_R,
    LobeTT = HAIR_DEBUG_VIEW_LOBE_TT,
    LobeTRT = HAIR_DEBUG_VIEW_LOBE_TRT,
    Environment = HAIR_DEBUG_VIEW_ENVIRONMENT,
    Direct = HAIR_DEBUG_VIEW_DIRECT,
    // The density volumes'. Density is drawn by the overlay over the whole frame; the others by the shade pass.
    Density = HAIR_DEBUG_VIEW_DENSITY,
    Transmittance = HAIR_DEBUG_VIEW_TRANSMITTANCE,
    FibreCount = HAIR_DEBUG_VIEW_FIBRE_COUNT,
    ScatterGlobal = HAIR_DEBUG_VIEW_SCATTER_GLOBAL,
    ScatterLocal = HAIR_DEBUG_VIEW_SCATTER_LOCAL,
    VertexDensity = HAIR_DEBUG_VIEW_VERTEX_DENSITY,
    Guides = HAIR_DEBUG_VIEW_GUIDES, // step S4f: the guides alone, coloured by HairGuideDebugSettings::metric
};

// Step S4f: what the guide view colours a guide by (HAIR_GUIDE_METRIC_*), and the value drawn red.
struct HairGuideDebugSettings {
    std::uint32_t metric = HAIR_GUIDE_METRIC_SPEED;
    float scale = 0.1f;
};

inline constexpr std::size_t kHairCounterHistoryFrames = 32u;

// The last CaptureDebugView request, or the last CaptureProbe request (its width is then the rows written).
struct HairDebugCapture {
    enum class State { None, Pending, Written, Failed };
    State state = State::None;
    std::string path;
    std::uint32_t width = 0u;
    std::uint32_t height = 0u;
    std::string error;
};

// The GPU counters of one frame, read back after it (HAIR_COUNTER_* in HairRuntimeGPUTypes.h).
struct HairGpuCounters {
    bool valid = false;
    std::uint64_t frame = 0u;                 // the frame they were read after
    std::uint32_t evaluateDispatches = 0u;    // running; it starts at an arbitrary value: compare differences
    std::uint64_t cpuEvaluateDispatches = 0u; // HairStats::evaluateDispatches as of that frame
    // Drawn strands of a simulated instance that read guide rows not written in that frame for that instance, or whose
    // instance had no rows: 0 unless the lending of guide rows and the passes disagree.
    std::uint32_t staleGuidesDrawn = 0u;
    std::uint32_t unseenStrandsDrawn = 0u; // drawn strands of instances not simulated because no view showed them: 0 likewise
    // Selection. While the LOD is frozen these are the counts of the frozen selection.
    std::uint32_t clustersTested = 0u;
    std::uint32_t clustersVisible = 0u;  // kept clusters: at most the capacity of the list
    std::uint32_t instancesVisible = 0u; // instances with a cluster inside the frustum
    std::uint32_t strandsSelected = 0u;
    std::uint32_t segmentsSelected = 0u;
    std::uint32_t poolVertices = 0u;     // pool rows in use: at most its capacity
    std::uint32_t overflowClusters = 0u; // visible clusters dropped because the pool or the list was full
    std::uint32_t poolDemand = 0u;       // step S17a: pool rows the visible clusters asked for at their own detail
    float poolBudget = 1.0f;             // ... and the detail scale the select pass took to fit the pool (1: it did fit)
    // Raster.
    std::uint32_t pixelsCovered = 0u;  // footprint pixels in front of the opaque surface, counted for each segment
    float coverageSum = 0.0f;          // their coverage, summed: the hair's true projected area in pixels, overlaps counted
    std::uint32_t segmentsDrawn = 0u;  // segments that wrote at least one pixel
    std::uint32_t pixelsWritten = 0u;  // visibility writes: a pixel under several segments counts for each
    std::uint32_t pixelsOccluded = 0u; // covered pixels behind the opaque depth
    std::uint32_t segmentsCapped = 0u; // segments cut short at the per-segment pixel limit
    std::uint32_t pixelsResolved = 0u; // hair pixels the resolve wrote into the surface targets
    // The layered path.
    std::uint32_t layerRejected = 0u;   // raster: covered pixels behind their pixel's third layer (no layer write)
    std::uint32_t coverageSkipped = 0u; // raster: covered pixels whose coverage add was skipped at the saturation
    std::array<std::uint32_t, HAIR_LAYER_COUNT> layerPixels{}; // composite: pixels holding exactly 1, 2 and 3 layers
    std::uint32_t remainderPixels = 0u; // composite: three-layer pixels with coverage beyond the third layer
    float remainderAlpha = 0.0f;        // composite: what the remainder term added to the hair alpha, summed over pixels
    float alphaSum = 0.0f;              // composite: the hair alpha, summed over pixels
    std::uint32_t depthPixels = 0u;     // composite: pixels that took hair's depth and motion vector
    std::uint32_t shadeList = 0u;       // shade list: pool vertices the rasterizer marked, gathered for the shade pass
    std::uint32_t shadedVertices = 0u;  // shade: pool vertices lit
    // Shade: the sun's shadow map lookups, and those that read a coarser clipmap than the vertex asks for, found no
    // page (lit), or read a texel nothing was drawn into (lit).
    std::uint32_t shadowLookups = 0u;
    std::uint32_t shadowCoarser = 0u;
    std::uint32_t shadowMissing = 0u;
    std::uint32_t shadowCleared = 0u;
    // The density volumes.
    std::uint32_t volumeSegments = 0u; // voxelize: pool segments deposited into a volume
    std::uint32_t volumeDeposits = 0u; // voxelize: the voxel adds they made
    std::uint32_t volumeOutside = 0u;  // voxelize: segments of an instance with a volume whose middle is outside its box
    // The culled rasterizer.
    std::uint32_t rasterItems = 0u;         // chunks of the first pass (it can pass the item list's capacity)
    std::uint32_t rasterItemsOverflow = 0u; // chunks sent to the late pass because the list was full
    std::uint32_t chunks = 0u;              // chunks of the frame's on-screen segments
    std::uint32_t chunksLate = 0u;          // ... left for the late pass
    std::uint32_t chunksLateDrawn = 0u;     // ... of those, not hidden and drawn
    std::uint32_t pixelsTested = 0u;        // pixels the two passes looked at
    std::uint32_t coverageAdds = 0u;        // coverage adds
    std::uint32_t hiddenWrites = 0u;        // hidden depths lowered by a strand that covers its pixel whole
    std::uint32_t pixelsSaturated = 0u;     // pixels whose near coverage reached the saturation
    std::uint32_t latePixelsWritten = 0u;   // layer writes of the late pass
    std::uint32_t hairTiles = 0u;           // tiles a chunk touched
    std::uint32_t clustersUnseen = 0u;      // select: kept clusters that drew no pixel in the last frames
    std::uint32_t clustersReduced = 0u;     // select: kept clusters drawn at a detail scale below 1
    std::uint32_t waveIterations = 0u;      // with rasterProfile: lane-iterations the passes' waves ran, idle lanes included
    std::uint32_t volumeVertices = 0u; // shade: lit vertices whose instance has a volume
    std::uint32_t volumeMarches = 0u;  // shade: marches from those, toward lights and environment directions
    std::uint32_t volumeSteps = 0u;    // shade: the voxel reads of those marches
    // Shadow casting (hairShadow.hlsl).
    std::uint32_t shadowClustersTested = 0u; // shadow select: clusters looked at
    std::uint32_t shadowClusters = 0u;       // ... kept: over a shadow page drawn this frame
    std::uint32_t shadowStrands = 0u;        // their drawn strands
    std::uint32_t shadowSegments = 0u;       // and segments
    std::uint32_t shadowPoolVertices = 0u;   // rows of the shadow pool used
    std::uint32_t shadowOverflow = 0u;       // kept clusters dropped because the shadow pool or list was full
    std::uint32_t shadowUnseenStrands = 0u;  // strands of instances no view shows, drawn on their rigid pose
    std::uint32_t shadowStaleGuides = 0u;    // as staleGuidesDrawn, for the shadow view: 0 likewise
    std::uint32_t shadowSegmentsDrawn = 0u;  // (segment, clipmap) pairs that wrote a texel
    std::uint32_t shadowTexelsCovered = 0u;  // footprint texels on pages that take depth this frame
    std::uint32_t shadowTexelsWritten = 0u;  // ... accepted and written
    std::uint32_t shadowSegmentsCapped = 0u;
    std::uint32_t shadowPagesAdmitted = 0u;  // the shadow map's own: pages it draws this frame
    std::uint32_t shadowPagesInvalidated = 0u; // ... and page table entries invalidated by bounds this frame
    std::uint32_t shadowClipmapMask = 0u;    // the clipmaps hair was kept for, a bit each
    // The main camera position of that frame, and whether the frame ran the select pass (false: frozen).
    Float3 cameraPosition{};
    bool selected = false;
};

// Where a groom comes from: a file (.groom, .hair or .abc, by extension) or, with an empty path, the procedural
// sphere-cap generator. Everything but a .groom is built in memory with BuildGroom and default settings.
struct HairGroomRequest {
    std::string path;
    ProceduralGroomSettings procedural;
    ProceduralGroomShape proceduralShape = ProceduralGroomShape::SphereCap; // step S7: a ponytail or a braid
    // Step S7: the rig (GroomRig.h), as JSON text: applied to any source but a .groom file (which keeps its own). Empty: a
    // .hair or .abc file's sidecar (<file>.rig.json) when there is one.
    std::string rig;
    // File units to metres for .hair and .abc. 0 picks 0.01 (centimetres, the UE groom schema's unit) for .abc and
    // 0.003 for .hair: the files name no unit, and at that scale the head under Cem Yuksel's models is 18 cm across.
    // Ignored for the other sources.
    float unitScale = 0.0f;
    // Whether a .hair or .abc file is Z-up and is rotated onto +Y up. Unset: .hair yes, .abc no.
    std::optional<bool> zUp;
    // Added to every position of a .hair or .abc file after the scale and the rotation, in metres: where the file's
    // origin goes in the rest space of the entity the groom will be attached to.
    Float3 offset{};
    // Step S8a: degrees a .hair or .abc file's groom is then turned about +Y (about the origin, after the offset), turning
    // +x toward -z: a model faced along +x onto a mesh that faces -z.
    float yawDegrees = 0.0f;
    // How a source that is not a .groom is built.
    GroomBuildSettings build;
    // The guides' physical material: a built groom takes build.material; a .groom file keeps its own unless this is set.
    std::optional<GroomPhysicalMaterial> material;
    // Local stiffening (step S4a, ApplyRodStiffening): above 0 the safety factor, with the metres a groom-space unit is.
    float rodStiffen = 0.0f;
    float rodStiffenScale = 1.0f;
    // The rest-state inverse (step S4b, ApplyRodInverse) with these colliders (groom space) and settings, and with
    // rodStability the stability check and local stiffening after it. After rodStiffen. Without it (step S4e) every groom
    // takes the inverse with no colliders and stiffened to its bounds (the walk, its rest moves held at their bounds, and
    // the rows stiffened until they fit: the walk capped at its bounds alone is not an equilibrium), with rodStiffenScale
    // the metres a groom-space unit is; rodRestWalk true keeps the plain walk (comparisons only).
    bool rodInverse = false;
    bool rodRestWalk = false;
    std::vector<RodCollider> rodInverseColliders;
    RodInverseSettings rodInverseSettings;
    std::optional<RodStabilitySettings> rodStability;
    // Step S8a (hair.load scalp): a scalp mesh for a groom built here, the collision proxy of the meshes imported from the
    // source whose path contains scalpSource (Extensions/MeshCollisionProxy.h; asked for with hair.mesh_proxy before the
    // model was loaded), in its mesh space, which must be the groom's (the groom is attached to an entity of that model).
    // scalpFit moves every strand onto it along the ray from scalpCenter (FitGroomToScalp, with scalpShell); scalpBind
    // builds the groom with it as its ScalpMesh, so that its roots take the mesh's joints and weights (per-root
    // attachment); rodInverseMesh adds it to the rest-state inverse's colliders (with rodInverse).
    std::string scalpSource;
    Float3 scalpCenter{};
    float scalpShell = 0.0f;
    bool scalpFit = true;
    bool scalpBind = true;
    bool rodInverseMesh = false;
    // Step S17b (hair.load solver): the solver the groom's instances take when attached (HairInstanceInfo::solver). Unset: rod.
    std::optional<HairSolver> solver;
};

// Step S8a: an instance's mesh collider (hair.mesh_collider): the collision proxy of a scene entity's meshes as a signed
// distance field in that entity's mesh space (HairMeshColliderGPU). The entity is found by name like the instance's own;
// its meshes must have been imported with a proxy (hair.mesh_proxy, Extensions/MeshCollisionProxy.h). The field's box is
// the proxy's bounds, clipped to the groom's reach (Asset::gridRadius about its bounds' middle) when the collider's entity
// is the instance's own and so shares the groom's space, grown by marginMetres; cells of voxelMetres at the entity's scale
// when first built, coarser where a side would take more than maxResolution cells.
struct HairMeshColliderRequest {
    std::string entity; // empty: removes the instance's mesh colliders
    float voxelMetres = 0.004f;
    std::uint32_t maxResolution = 160u;
    float marginMetres = 0.02f;
    // Step S10c (hair.mesh_collider close): the field closed by this radius (metres; HairMeshCloseReach), so grooves narrower
    // than twice it (behind an ear) are solid; below 0: the field's voxel as built; 0: not closed. 8 mm: a guide segment
    // cannot resolve a narrower groove with point contacts (the bust's ear stands 3 to 10 mm off the head).
    float closeMetres = 0.008f;
    bool solve = true; // false: measured by the strand clearance metric only, not collided with
    bool alwaysBuild = false; // for measuring: build the field in every simulated frame, whether or not the pose changed
    // Step S11d (hair.mesh_collider add): keep the instance's other mesh colliders (several per instance); otherwise this one
    // replaces them. A field is shared by every instance (and scene collider) that asks for the same entity and settings.
    bool add = false;
    bool operator==(const HairMeshColliderRequest& other) const
    {
        return entity == other.entity && voxelMetres == other.voxelMetres && maxResolution == other.maxResolution &&
            marginMetres == other.marginMetres && closeMetres == other.closeMetres && solve == other.solve && alwaysBuild == other.alwaysBuild;
    }
};

// Step S11d (hair.scene_colliders): a collider of the scene that belongs to no instance: a sphere or capsule in `entity`'s mesh
// space (and with `bone` its joint's), or with `field` that entity's mesh field (fieldRequest's settings). Every instance whose
// reach it comes within (a CPU broad phase each frame) takes it into its list.
struct HairSceneColliderRequest {
    std::string entity;
    std::uint32_t bone = 0xFFFFFFFFu;
    Float3 a{};
    Float3 b{};
    float radius = 0.0f;
    bool field = false;
    HairMeshColliderRequest fieldRequest;
};

// Step S11e (hair.cover; docs/hair.md, "Covering hair (helmets, hats)"): a helmet or a hat over an instance's hair. The covering collider
// is the first entry of the instance's collider list on `entity` (a mesh field first, then a capsule). Its region is in that collider's
// mesh space (its entity's units, metres at scale 1): above the plane at `rim` along `axis` from `center` (and below `top`), inside the
// ellipsoid of semi-axes `radii` (the cavity under the shell's inner surface). Over blendSeconds of simulated time the guide points in
// the region grown by `reach` are pinned and moved into the cavity less `margin`; then they ride the collider until the release, which
// takes them back to their groomed pose over releaseSeconds. With `cull` the drawn strands under the shell (the region grown by
// `shell`, its thickness) are not drawn.
struct HairCoverRequest {
    std::string entity;
    Float3 center{};
    Float3 radii{};
    Float3 axis{ 0.0f, 1.0f, 0.0f };
    float rim = 0.0f;
    float top = 1.0e30f;
    float margin = 0.002f;
    float shell = 0.0f;
    float reach = 1.0f;
    float blendSeconds = 0.4f;
    float releaseSeconds = 0.5f;
    bool cull = true;
};

struct HairCoverStatus {
    std::string phase; // "none", "equip", "held" or "release"
    std::string entity;
    float seconds = 0.0f;           // simulated time into the phase
    float share = 0.0f;             // the blend's (smoothstepped) at the last frame's end
    std::uint32_t slot = 0xFFFFFFFFu; // the covering collider's slot of the instance's list last frame (none: not found yet)
    std::uint32_t pinRows = 0u;
};

struct HairMeshColliderStatus {
    std::uint32_t instance = 0u;
    std::string entity;
    std::string state;                  // "pending", "ready" or "failed" (error says why)
    std::string error;
    std::uint32_t proxyTriangles = 0u;  // the proxy as kept (all the entity's meshes)
    std::uint32_t proxyVertices = 0u;
    std::uint32_t sourceTriangles = 0u; // the source meshes' before decimation
    std::uint32_t boundaryEdges = 0u;   // open edges of the proxy (a cut is outside: HairMeshFieldShared.h)
    bool skinned = false;
    float voxelMetres = 0.0f;           // as built, at the entity's scale
    std::array<std::uint32_t, 3> resolution{};
    std::uint64_t builds = 0u;          // field builds so far (a skinned collider builds in each simulated frame its pose changes)
    std::uint64_t cells = 0u;           // its field's cells (twice that in the field buffer when skinned)
    std::uint32_t users = 0u;           // step S11d: the instances whose lists name the field (it is shared per entity and settings)
    std::uint32_t row = 0u;             // its row of Hair.MeshColliders
};

// The material of an instance. Each path has its own.
struct HairMaterial {
    // The surface path's placeholder: the resolve writes it as an ordinary rough dielectric surface.
    Float3 baseColor{ 0.09f, 0.05f, 0.03f }; // linear; dark brown
    float roughness = 0.6f;                  // perceptual
    // The layered path's: the fibre's scattering parameters, Chiang et al. 2016's as pbrt-v4's HairBxDF takes them
    // (HairBsdfShared.h), so a path tracer can use the same material.
    Float3 sigmaA{ 0.838f, 1.394f, 2.74f }; // absorption per fibre diameter, RGB: brown (HairMaterialFromMelanin(2, 0))
    float betaM = 0.3f;                     // longitudinal roughness, [0, 1]
    float betaN = 0.3f;                     // azimuthal roughness, [0, 1]
    float alphaDegrees = 2.0f;              // the cuticle scales' tilt
    float eta = 1.55f;                      // index of refraction
    // Per strand: its absorption is sigmaA times 1 + melaninVariation * r and its betaM is betaM times
    // 1 + roughnessVariation * r', with r and r' in [-1, 1), the strand's own.
    float melaninVariation = 0.15f;
    float roughnessVariation = 0.1f;
};

// A named material for testing (hair.attach's `preset`): "black", "brown", "blond", "red", "grey" or "white". False for
// any other name. It sets sigmaA from an amount of melanin and its redness and leaves the rest of `material` alone.
bool ApplyHairMaterialPreset(std::string_view name, HairMaterial& material);
// The preset names, for an error message.
const char* HairMaterialPresetNames();

enum class HairInstanceState {
    Pending,  // waiting for the next scene update to find its entity
    Attached, // bound to an entity; drawn while the renderer has that entity
    Failed,   // see HairInstanceInfo::error
};

enum class HairAttachMode {
    Rigid,   // the entity's model matrix only
    Bone,    // one named joint of the entity's skeleton
    PerRoot, // each root's own joints and weights (a groom built with a scalp mesh)
};

struct HairInstanceInfo {
    std::uint32_t id = 0u;
    std::uint32_t asset = 0u;
    std::string entity;
    std::string bone;
    HairInstanceState state = HairInstanceState::Pending;
    HairAttachMode mode = HairAttachMode::Rigid;
    HairMaterial material;
    // The guides' physical material (the rod solver's): its groom's when attached, then hair.material's.
    GroomPhysicalMaterial physical;
    // Step S17b (docs/hair.md, "Choosing a solver per groom"): its solver, its groom's (hair.load solver) when attached, then
    // hair.attach's or hair.material's. Rod: the frame's solver (hair.sim solver); Fast: the fast solver, whatever the frame's
    // (since S17g with any rig). Cosserat is not taken here.
    HairSolver solver = HairSolver::Rod;
    bool active = false; // the last frame's passes covered it
    std::uint32_t strands = 0u;
    std::uint32_t guideRows = 0u; // the guide rows it needs to be simulated: its groom's guide points
    // Its first row of guide state while it holds rows (simulated, or keeping a shape); HAIR_INVALID_INDEX otherwise.
    std::uint32_t guideRowBase = HAIR_INVALID_INDEX;
    // Its density volume in the last frame: voxels along each side (0: none) and a voxel's size in metres.
    std::array<std::uint32_t, 3> volumeResolution{};
    float volumeVoxelSize = 0.0f;
    std::string error;
};

// The readback self-check: GPU root frames of a few roots per instance against the same arithmetic on the CPU.
struct HairSelfCheckStatus {
    bool enabled = false;
    std::uint32_t rootsPerInstance = 0u;
    std::uint32_t completedChecks = 0u; // readbacks compared since it was enabled
    // The last completed check.
    std::uint64_t frame = 0u;
    std::uint32_t instances = 0u;        // compared
    std::uint32_t skinnedInstances = 0u; // of those, following a skeleton
    // Not compared: the frame's per-object rows are not on the CPU, or the check list was full.
    std::uint32_t staleInstances = 0u;
    std::uint32_t roots = 0u;
    std::uint32_t previousRoots = 0u; // roots whose previous frame was compared too
    float positionError = 0.0f;         // largest distance, metres
    float directionError = 0.0f;        // largest normal or tangent difference (length of the difference vector)
    float previousPositionError = 0.0f; // the same for the previous-frame rows
    float previousDirectionError = 0.0f;
    // How far the GPU's current and previous positions are apart, at most: that the instances moved between the frames.
    float motion = 0.0f;        // instances following only their entity
    float skinnedMotion = 0.0f; // instances following a skeleton
    // Over every completed check since it was enabled, current and previous rows together.
    float worstPositionError = 0.0f;
    float worstDirectionError = 0.0f;
    float largestMotion = 0.0f;
    float largestSkinnedMotion = 0.0f;
    std::uint32_t totalStaleInstances = 0u;
};

struct HairStats {
    std::uint32_t assets = 0u;
    std::uint32_t instances = 0u;
    std::uint32_t attachedInstances = 0u;
    std::uint32_t activeInstances = 0u;
    std::uint32_t failedInstances = 0u;
    // Rows used in the pooled buffers.
    std::uint32_t clusters = 0u;
    std::uint32_t strands = 0u;
    std::uint32_t guides = 0u;
    std::uint32_t points = 0u;
    std::uint32_t instanceStrands = 0u; // strands summed over instances
    std::uint32_t guidePoints = 0u;     // guide state rows lent out (guideRows.rowsInUse)
    HairCapacities capacities;
    bool buffersCreated = false;
    std::uint64_t bufferBytes = 0u;           // GPU memory of the pooled buffers
    std::vector<HairBufferUse> bufferUse;     // each pooled buffer: its capacity, what is in use and the most that was
    HairGuideRowStats guideRows;
    std::uint64_t assetBytesUploaded = 0u;    // groom arrays, once per asset
    std::uint64_t instanceBytesUploaded = 0u; // instance rows, whenever one changes
    std::uint64_t pendingUploadAssets = 0u;
    // Counted on the CPU: frames the plugin was updated in, and the evaluate dispatches those frames asked for.
    std::uint64_t frames = 0u;
    std::uint64_t evaluateDispatches = 0u;
    // The newest readback of the GPU counters. A Stats call asks for one more readback. With continuous counters on,
    // every frame is read back, and gpuCounterHistory holds the last kHairCounterHistoryFrames of them, oldest first: a
    // readback arrives a few frames after its frame, so a caller polling once a frame finds every frame in it.
    HairGpuCounters gpuCounters;
    bool continuousCounters = false;
    std::vector<HairGpuCounters> gpuCounterHistory;
    HairLodSettings lod;
    HairRenderSettings render;
    HairVolumeSettings volume;
    HairVolumeStats volumeStats;
    HairShadowSettings shadows;
    HairShadowStats shadowStats;
    HairDebugView debugView = HairDebugView::Off;
    bool rasterCulled = false;          // the last frame's layered path was drawn by the culled rasterizer
    float rasterWidthPixels = 0.0f;     // ... and the strand width on screen the Auto rule saw
    std::uint32_t visibilityWidth = 0u; // the hair visibility target
    std::uint32_t visibilityHeight = 0u;
    std::vector<HairBufferUse> targets; // the textures: one row each, rowBytes its size
    HairDebugCapture debugCapture;
    HairDebugCapture probe;
    std::uint32_t dumpsPending = 0u; // DumpBuffer requests not yet written
    std::uint32_t dumpsWritten = 0u;
    std::uint32_t dumpsFailed = 0u;
    HairSelfCheckStatus selfCheck;
    HairSimStatus sim;
    std::vector<HairInstanceInfo> instanceInfo;
};

// The per-object buffer a frame binds as Builtin::PerObjectBuffer (the frame's published version): how many rows it
// has, and their bytes on the CPU when the renderer keeps them.
struct HairFrameObjects {
    std::uint64_t rowCount = 0u;
    std::uint32_t rowStride = 0u;
    std::shared_ptr<const org::services::BufferImage> image;
};

// One instance a frame works on: the select pass dispatches over its clusters.
struct HairInstanceDispatch {
    std::uint32_t instanceIndex = 0u;
    std::uint32_t clusterCount = 0u;
    std::uint32_t guideCount = 0u;
    // Simulation LOD: whether the instance is simulated this frame, and its guide levels (level j owns ranks
    // [guideLevelOffsets[j], guideLevelOffsets[j + 1])).
    std::uint32_t simulated = 0u;
    // The guides the simulate pass looks at this frame: ranks [0, simulateGuides), the levels that can have a guide the
    // solver owns. Every guide in the frame the instance starts or is reset.
    std::uint32_t simulateGuides = 0u;
    std::uint32_t guideLevelCount = 0u;
    std::array<std::uint32_t, HAIR_MAX_GUIDE_LEVELS + 1u> guideLevelOffsets{};
    bool operator==(const HairInstanceDispatch&) const = default;
};

// What the hair passes record for a frame, decided by UpdateFrame.
struct HairFramePlan {
    std::vector<HairInstanceDispatch> instances; // one per instance whose entity the frame draws
    bool select = false;               // run the select pass (false while the LOD is frozen on a valid selection)
    bool simulate = false;             // run the simulate and guide-level passes over the simulated instances' guides
    bool rod = false;                  // the simulate pass runs the rod solver's entry point (HairSimSettings::solver)
    bool cosserat = false;             // ... or the cosserat solver's
    // Rows of the frame's HairSimGroup list. The simulate pass is one dispatch over the first simulateGroups rows; the
    // guide-level pass one dispatch per guide level over rows [levelGroupFirst[j], levelGroupFirst[j + 1]), which hold
    // level j's guides of every simulated instance.
    std::uint32_t simulateGroups = 0u;
    // Step S9: the far tier's instances (and, S17b, those that chose the fast solver), simulated by the fast solver's entry point in a second dispatch over rows
    // [simulateGroups, simulateGroups + fastGroups) of the list.
    std::uint32_t fastGroups = 0u;
    std::uint32_t fastLanesLog2 = 0u; // step S17h: the fast dispatch's lanes a guide (log2): fastGroups << it groups (HairSimSettings::fastLanes)
    bool restInline = false; // step S11c: not HairSimDispatch::Ranks: the rod's and (S17c) the fast solver's threads take the rest test
    bool team = false;       // step S12d: HairSimDispatch::Team and nothing the team kernel leaves to the other: HairSimulateRodTeamCS
    std::uint32_t teamCooperative = 0u; // HairSimSettings::teamCooperative, teamCostly in bits 8-15, teamParallel in bits 16-17, teamSort in bit 31,
                                        // teamOrder in bit 18 (step S16c)
    bool teamOrder = false;             // step S16c: with team, the guides sorted this frame (HairSimSettings::teamOrder; the sort pass records)
    bool split = false;                 // step S15a: with team, the split kernels take the frame (HairSimDispatch::Split)
    std::uint32_t splitRounds = 0u;     // ... and their rounds of part kernels (HairSimSettings::splitRounds)
    std::uint32_t splitRows = 0u;       // ... and the rows of a thread-state field (HairCapacities::splitGuides + 1)
    std::array<std::uint32_t, HAIR_MAX_GUIDE_LEVELS + 1u> levelGroupFirst{};
    // The collective grid (step S5): whether the grid pass records, and the rows of the HairSimGroup list after the
    // guide levels' that cover the frame's grid cells (an instance and HAIR_GRID_GROUP_CELLS cells from firstRank each).
    // Its splat runs over the guide levels' rows: every guide of every simulated instance.
    bool grid = false;
    bool gridAir = false; // stage 4 M1: the grid pass's air pass (shielding with the physical drag)
    std::uint32_t gridGroupFirst = 0u;
    std::uint32_t gridGroups = 0u;
    // Stage 4 M2: the local air fields' step (the grid pass's air passes, hairAir.hlsl), the rows after the grid's that cover the
    // cells of the instances with a field, and the pressure solve's red-black iterations.
    bool airField = false;
    bool contacts = false; // step S10b: the contact pass records (over the guide levels' rows), before the simulate pass
    std::uint32_t contactBuckets = 0u; // and its hash (HairCapacities::contactBuckets, contactNodes; hair.sim contact_cell)
    std::uint32_t contactNodes = 0u;
    float contactCell = 0.03f;
    std::uint32_t airGroupFirst = 0u;
    std::uint32_t airGroups = 0u;
    std::uint32_t airPressureIterations = 0u;
    std::uint32_t evaluateGroups = 0u; // the most clusters the visible list can hold this frame
    bool evaluatePgi = false;          // step S14b: some instance's pgiTierWeight is above 0: the main view evaluates with HairEvaluatePgiCS
    std::uint32_t rasterRows = 0u;     // the most pool rows this frame can use
    HairDebugView debugView = HairDebugView::Off;
    std::uint32_t guideMetric = HAIR_GUIDE_METRIC_SPEED; // the guide view's (step S4f)
    float guideMetricScale = 0.1f;
    HairRenderPath renderPath = HairRenderPath::Surface;
    bool reactiveMask = false; // the layered path's composite writes the upscaler's reactive mask
    bool rasterCulled = false; // the layered path is drawn by the culled rasterizer (its targets exist)
    float rasterWidthPixels = 0.0f; // the widest strand of a groom in view, on screen at the groom's middle (the Auto rule's)
    // The density volumes: the voxels the frame's volumes use (0: none are built, and the voxelize pass records
    // nothing) and the rows of the volume buffer the frame uploaded.
    std::uint32_t volumeVoxels = 0u;
    std::uint32_t volumeRows = 0u;
    // Shadow casting: whether the shadow passes record this frame, and the most clusters and pool rows they can use.
    bool shadows = false;
    std::uint32_t shadowEvaluateGroups = 0u;
    std::uint32_t shadowRasterRows = 0u;
    bool probe = false; // run the probe pass this frame (CaptureProbe)
    std::uint32_t rootCheckCount = 0u; // rows of the self-check's list this frame: the root-check pass writes their frames
    // Step S8a: the mesh colliders whose fields the mesh field pass builds this frame, in order.
    std::vector<HairMeshFieldBuild> meshFields;
    std::uint32_t colliderRows = 0u; // step S11d: Hair.SceneColliders rows the collider pass turns into Hair.ColliderStates
    bool operator==(const HairFramePlan&) const = default;
};

// A perspective view that shows hair, as the simulation's planning needs it (HairRuntime.cpp's OnScreenExtent).
struct HairView {
    std::array<float, 16> view{};                 // world to view, row-major, for row vectors: the renderer's Camera::view
    std::array<std::array<float, 4>, 6> planes{}; // its frustum in view space (Camera::clippingPlanes): inside is dot(xyz, p) + w >= 0
    float projectionScaleX = 0.0f;                // projection[0][0] and [1][1]: a length over its depth, times these, is
    float projectionScaleY = 0.0f;                // its share of half the view's width and height
};

// What a frame's update reads from the renderer.
struct HairFrameInputs {
    std::uint64_t frameNumber = 0u;
    HairFrameObjects objects;
    std::uint32_t renderWidth = 0u; // the size of the opaque visibility buffer: the hair visibility target takes it
    std::uint32_t renderHeight = 0u;
    Float3 cameraPosition{}; // of the main view, for HairGpuCounters
    float deltaSeconds = 0.0f; // the frame's time step: what the simulation's accumulator takes
    // The views that show hair, for deciding which instances are simulated. Hair is in the main view only.
    HairView mainView;
};

// How the runtime writes a buffer: a hair pass's own upload, on the render thread.
using HairUpload = std::function<void(const std::shared_ptr<org::Buffer>& buffer, std::size_t byteOffset,
    const void* data, std::size_t byteCount)>;

// Groom assets and their instances. An asset is the built arrays of one groom, uploaded once into the pooled buffers.
// An instance attaches an asset to a scene entity (found by its Components::Name); it owns nothing in GPU memory but its
// row, and borrows guide state while it is simulated (HairGuideRowStats). Assets and instances are never freed one at a
// time: Clear drops everything.
//
// Threads: Initialize and Shutdown on the thread that runs Renderer::Update (the render thread in the demo).
// UpdateFrame on the render thread, from the root-check pass's Update. Everything else from any thread.
class HairRuntime {
public:
    explicit HairRuntime(HairCapacities capacities = {});
    ~HairRuntime();
    HairRuntime(const HairRuntime&) = delete;
    HairRuntime& operator=(const HairRuntime&) = delete;

    // Registers the scene hook that finds the entities of pending instances. Call once, after Renderer::Initialize.
    void Initialize(Renderer& renderer);
    // Drops the hook and the GPU buffers. Call before Renderer::Cleanup.
    void Shutdown();

    // Loads or generates a groom, builds it when the source is not a .groom, and reserves its rows. The upload happens
    // in the next frame. Returns the asset id, or nothing with `error` set.
    std::optional<std::uint32_t> LoadGroom(const HairGroomRequest& request, std::string& error);
    // A loaded asset's physical material (the defaults for an asset that does not exist).
    GroomPhysicalMaterial AssetPhysicalMaterial(std::uint32_t asset) const;
    // Step S7: an asset's rig: its ties, bundles and guides.
    std::array<std::uint32_t, 3> AssetRig(std::uint32_t asset) const;
    // Step S8a: what hair.load scalp did to an asset: the strands it moved onto the scalp mesh, the largest root move
    // (groom units), and whether its roots are bound to the mesh's joints (per-root attachment).
    std::array<float, 3> AssetScalpFit(std::uint32_t asset) const;
    // What local stiffening did to an asset at load (HairGroomRequest::rodStiffen).
    RodStiffeningStats AssetRodStiffening(std::uint32_t asset) const;
    GroomExposure AssetExposure(std::uint32_t asset) const; // step S10a: GroomDragExposure's measure (guideExposure left empty)
    // What the rest-state inverse did to an asset at load (HairGroomRequest::rodInverse); nullopt when it did not run.
    std::optional<RodInverseApplyStats> AssetRodInverse(std::uint32_t asset) const;
    // Step S17e: what the fast solver's sag-free rest state (ApplyFastRest) did to an asset at load.
    FastRestApplyStats AssetFastRest(std::uint32_t asset) const;
    // Step S6: an asset's guide material factors as loaded (after its rest state) and its checksum (BuiltGroomChecksum).
    struct AssetVariationInfo {
        GroomVariationStats stats;
        std::uint64_t checksum = 0u;
    };
    AssetVariationInfo AssetVariation(std::uint32_t asset) const;
    // Attaches an asset to the entity named `entityName`: the entity itself when it is renderable, otherwise its
    // first renderable child (a model's root names its first part). With `boneName` the roots follow that joint of
    // the entity's skeleton. Without it they follow each root's own skin binding when the groom has one and the
    // entity is skinned, and the entity's transform otherwise. Returns the instance id, or nothing with `error` set;
    // a missing entity or bone is reported later, as the instance's Failed state.
    std::optional<std::uint32_t> AttachGroom(std::uint32_t asset, std::string entityName, std::string boneName,
        const HairMaterial& material, std::string& error);
    // Replaces an instance's material, from the next frame. False with `error` set for no such instance.
    bool SetInstanceMaterial(std::uint32_t instance, const HairMaterial& material, std::string& error);
    // Replaces an instance's physical material (the rod solver's), from the next frame. False with `error` set for no
    // such instance.
    bool SetInstancePhysicalMaterial(std::uint32_t instance, const GroomPhysicalMaterial& material, std::string& error);
    // Step S17b: replaces an instance's solver (HairInstanceInfo::solver: Rod or Current), from the next frame; its guides go on
    // from where they are. False with `error` set for no such instance or another solver.
    bool SetInstanceSolver(std::uint32_t instance, HairSolver solver, std::string& error);
    // Drops every instance and asset. The GPU buffers stay.
    void Clear();

    // Off by default. While on, every few frames `rootsPerInstance` roots of each active instance are read back and
    // compared (HairSelfCheckStatus); each comparison is logged.
    void SetSelfCheck(bool enabled, std::uint32_t rootsPerInstance = 8u);
    HairStats Stats();

    // The LOD controls take effect in the next frame. Values out of range are clamped.
    void SetLodSettings(const HairLodSettings& settings);
    HairLodSettings LodSettings() const;
    // The rendering controls take effect in the next frame. Values out of range are clamped.
    void SetRenderSettings(const HairRenderSettings& settings);
    HairRenderSettings RenderSettings() const;
    // The density volume controls take effect in the next frame. Values out of range are clamped.
    void SetVolumeSettings(const HairVolumeSettings& settings);
    HairVolumeSettings VolumeSettings() const;
    // The shadow casting controls take effect in the next frame. Values out of range are clamped.
    void SetShadowSettings(const HairShadowSettings& settings);
    HairShadowSettings ShadowSettings() const;
    // The shadow map's side, for HairExtension as its caster provider: the queue invalidated bounds go to (null: this
    // graph has no shadow map to draw into), and the distance within which the shadow map should redraw deformable
    // casters every frame (0: no request).
    void SetShadowInvalidationQueue(std::shared_ptr<VirtualShadowInvalidationQueue> queue);
    float RequestedDynamicShadowRadius() const;
    // Called every frame by a shadow pass of a graph that has a shadow map: hair casts shadows only while one does.
    void NoteShadowPasses(std::uint64_t frameNumber);
    void SetDebugView(HairDebugView view);
    // Step S4f: the guide view's metric and scale; and a per-guide metric for an asset (by rank; HAIR_GUIDE_METRIC_FILE),
    // false when the asset does not exist or the values are not one a guide.
    void SetGuideDebug(const HairGuideDebugSettings& settings);
    HairGuideDebugSettings GuideDebug() const;
    bool SetGuideMetric(std::uint32_t asset, std::vector<float> values, std::string& error);
    // The simulation controls take effect in the next frame; values out of range are clamped. Turning it on, and
    // ResetSimulation, put every guide back on its rest pose at rest.
    void SetSimSettings(const HairSimSettings& settings);
    HairSimSettings SimSettings() const;
    void ResetSimulation();
    // The simulation trace (Hair.SimTrace; HAIR_SIM_TRACE_* in HairRuntimeGPUTypes.h): HAIR_SIM_TRACE_MODE_GUIDE follows
    // guide `rank` of the instance in row `instance` of the instance buffer (its place in HairStats' instance list) from
    // the next frame; HAIR_SIM_TRACE_MODE_AUTO arms it for the first guide whose fastest point ends a frame faster than
    // `speed` m/s; HAIR_SIM_TRACE_MODE_OFF stops it. Each call starts the trace again from an empty buffer. Read it with
    // DumpBuffer("sim_trace").
    void SetSimTrace(std::uint32_t mode, std::uint32_t instance, std::uint32_t rank, float speed);
    // Simulation LOD, for testing: one instance takes this sFrac at once, whatever its coverage and
    // HairSimSettings::lodForceLevel. A negative level gives it back to them. False with `error` set for no such instance.
    bool SetInstanceSimLevel(std::uint32_t instance, float level, std::string& error);
    // Replaces an instance's colliders (with its mesh colliders, at most HAIR_MAX_COLLIDERS_PER_INSTANCE). `bodyEntity` names the
    // scene entity its `body` colliders follow (found by name like the instance's own; empty: none, and they follow the
    // instance's transform); a collider's own `entity` names another. False with `error` set otherwise.
    bool SetColliders(std::uint32_t instance, const std::vector<HairCollider>& colliders, const std::string& bodyEntity, std::string& error);
    // Step S8a: gives an instance a mesh collider (HairMeshColliderRequest; an empty entity removes them all; step S11d: `add` keeps
    // the others). Each takes a slot of its collider list. The entity is found and its proxy read on the scene thread;
    // MeshColliderStatus says when it is ready (the instance's first, or the one on `entity`).
    bool SetMeshCollider(std::uint32_t instance, const HairMeshColliderRequest& request, std::string& error);
    std::optional<HairMeshColliderStatus> MeshColliderStatus(std::uint32_t instance, const std::string& entity = {});
    // Step S11e: covers an instance (HairCoverRequest; starts the equip, from the instance's next simulated frame), or with `release`
    // starts the release of its cover. False with `error` set (no such instance, no cover to release, no rows for its pin masks).
    bool SetCover(std::uint32_t instance, const HairCoverRequest& request, bool release, std::string& error);
    std::optional<HairCoverStatus> CoverStatus(std::uint32_t instance);
    // Step S11d: replaces the scene's colliders (those that belong to no instance; HairSceneColliderRequest). Their entities are
    // found by name on the scene thread. False with `error` set when there are more than HairCapacities::sceneColliders.
    bool SetSceneColliders(const std::vector<HairSceneColliderRequest>& colliders, std::string& error);
    // Step S11d: the scene's colliders this frame: rows written, those an instance's list left out (full), and each instance's
    // list length (in instance order).
    struct ColliderStatus {
        std::uint32_t sceneColliders = 0u;   // hair.scene_colliders' entries
        std::uint32_t rows = 0u;             // Hair.SceneColliders rows written in the last frame (every instance's own and the scene's)
        std::uint32_t entities = 0u;         // entities they follow
        std::uint32_t fields = 0u;           // mesh fields (shared)
        std::uint64_t dropped = 0u;          // list entries left out because a list was full, summed over frames
        std::vector<std::uint32_t> listLengths;
        std::vector<std::uint32_t> listFields;
    };
    ColliderStatus CollidersStatus();
    // Step S7: releases (or ties again) one of an instance's ties (its index in the groom's rig): a released tie's members
    // lose its pins and its projection. Returns the instance's released mask, or nullopt with `error` set.
    std::optional<std::uint32_t> SetTieReleased(std::uint32_t instance, std::uint32_t tie, bool released, std::string& error);
    // The simulation's counters and the newest metrics read back. A call asks for one more readback, like Stats.
    HairSimStatus SimStatus();
    // Writes a presented frame (the presentation colour: the frame with the debug view and the menu over it) to a
    // 32-bit .bmp file: a screenshot that needs no visible window. It is read back a frame or two after the request,
    // so hold the view still; HairStats::debugCapture says when the file is written. False with `error` set when a
    // capture is already pending.
    bool CaptureDebugView(const std::string& path, std::string& error);
    // Writes what the next frame's targets hold at hair pixels (depths, motion vector, surface normal and roughness, for
    // one pixel in HAIR_PROBE_STRIDE each way) to a binary file: the probe buffer's header and rows as
    // HairRuntimeGPUTypes.h lays them out. HairStats::probe says when it is written. False with `error` set when one is
    // already pending.
    bool CaptureProbe(const std::string& path, std::string& error);
    // Writes one of the plugin's buffers as the next frame leaves it to a binary file: the frame number (8 bytes), then
    // the first `rows` rows (0: all of them). `buffer` is "pool_vertices" (HairPoolVertex), "visible_clusters"
    // (HairVisibleCluster), "guide_points" (HairGuidePoint), "instances" (HairInstanceGPU), "clusters"
    // (HairClusterHeader), "strands" (HairStrandRecord), "guide_bindings" (HairGuideBinding) or "sim_trace" (16-byte rows, SetSimTrace). Several requests made before a frame are read back after
    // that same frame, with a CaptureProbe made then too. For checking the passes from outside; HairStats::dumps counts
    // the files written and failed. False with `error` set for an unknown buffer.
    bool DumpBuffer(const std::string& buffer, const std::string& path, std::uint32_t rows, std::string& error);
    // Read the GPU counters back after every frame, not only after a Stats call, and keep a short history of them.
    void SetContinuousCounters(bool enabled);

    // For HairExtension's passes.
    // Null until the first groom is loaded and a frame has run. Replaced when the hair visibility target is made again.
    std::shared_ptr<const HairGpuBuffers> GpuBuffers() const;
    // The frame's CPU work: makes the buffers at the first groom and the visibility target at the frame's resolution,
    // uploads new grooms, changed instance rows and the frame state, resets the frame's GPU counters, finds each
    // instance's rows for this frame, lends and takes back guide rows, and decides the frame's plan.
    void UpdateFrame(const HairFrameInputs& inputs, const HairUpload& upload);
    // What the last UpdateFrame decided.
    HairFramePlan FramePlan() const;
    // For the debug overlay's pass, which can name the frame's presentation colour. True once per CaptureDebugView,
    // with its path; the pass answers with ReadDebugCapture and the texture, or null when it has none.
    bool TakeDebugCaptureRequest(std::string& path);
    void ReadDebugCapture(const std::string& path, org::Resource* presentationColor);

private:
    struct State;
    std::shared_ptr<State> m_state;
};

} // namespace br::hair
