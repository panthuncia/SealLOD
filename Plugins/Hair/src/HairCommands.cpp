#include "Hair/HairCommands.h"

#include "Hair/HairBsdfShared.h"
#include "Hair/HairDragShared.h"
#include "Hair/HairRod.h"

#include <BasicRenderer/Extensions/MeshCollisionProxy.h>
#include <BasicRenderer/Extensions/VirtualGeometry/CLodCommon.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <stdexcept>
#include <string>

namespace br::hair {
namespace {

using Json = nlohmann::json;

Float3 ReadFloat3(const Json& object, const char* name, Float3 fallback)
{
    const auto found = object.find(name);
    if (found == object.end()) return fallback;
    if (!found->is_array() || found->size() != 3u) throw std::runtime_error(std::string(name) + " must be [x, y, z]");
    return { (*found)[0].get<float>(), (*found)[1].get<float>(), (*found)[2].get<float>() };
}

ProceduralGroomSettings ReadProcedural(const Json& spec)
{
    if (!spec.is_object()) throw std::runtime_error("procedural must be an object");
    ProceduralGroomSettings settings;
    const std::string style = spec.value("style", "straight");
    if (style == "straight" || style == "ponytail" || style == "braid") settings.style = ProceduralHairStyle::Straight;
    else if (style == "wavy") settings.style = ProceduralHairStyle::Wavy;
    else if (style == "curly") settings.style = ProceduralHairStyle::Curly;
    else throw std::runtime_error("unknown procedural style " + style + ": expected straight, wavy, curly, ponytail or braid");
    // Step S7: the ponytail and the braid (GeneratePonytail, GenerateBraid), in the groom's units.
    settings.tieDirection = ReadFloat3(spec, "tie_direction", settings.tieDirection);
    settings.tieDistance = spec.value("tie_distance", settings.tieDistance);
    settings.tieRadius = spec.value("tie_radius", settings.tieRadius);
    settings.tailDirection = ReadFloat3(spec, "tail_direction", settings.tailDirection);
    settings.tailSpread = spec.value("tail_spread", settings.tailSpread);
    const std::string tieMode = spec.value("tie_mode", std::string("locked"));
    if (tieMode != "locked" && tieMode != "sliding") throw std::runtime_error("tie_mode is locked or sliding");
    settings.tieMode = tieMode == "sliding" ? GroomTieMode::Sliding : GroomTieMode::Locked;
    const std::string tieAttach = spec.value("tie_attach", std::string("transform"));
    if (tieAttach != "transform" && tieAttach != "free") throw std::runtime_error("tie_attach is transform or free");
    settings.tieAttach = tieAttach == "free" ? GroomTieAttach::Free : GroomTieAttach::Transform;
    settings.tieStaticFriction = spec.value("tie_static_friction", settings.tieStaticFriction);
    settings.tieKineticFriction = spec.value("tie_kinetic_friction", settings.tieKineticFriction);
    settings.tieGrip = spec.value("tie_grip", settings.tieGrip);
    settings.pinScalp = spec.value("pin_scalp", settings.pinScalp);
    settings.scalpPoints = spec.value("scalp_points", settings.scalpPoints);
    settings.guideCount = spec.value("guides", settings.guideCount);
    settings.lengthVariation = spec.value("length_variation", settings.lengthVariation);
    settings.bundleRadius = spec.value("bundle_radius", settings.bundleRadius);
    settings.braidPeriod = spec.value("braid_period", settings.braidPeriod);
    settings.braidLength = spec.value("braid_length", settings.braidLength);
    settings.tuftLength = spec.value("tuft_length", settings.tuftLength);
    settings.bundleFibres = spec.value("bundle_fibres", settings.bundleFibres);
    settings.bundleBonding = spec.value("bundle_bonding", settings.bundleBonding);
    settings.crossTies = spec.value("cross_ties", settings.crossTies);
    settings.strandCount = spec.value("strands", settings.strandCount);
    settings.seed = spec.value("seed", settings.seed);
    settings.pointsPerStrand = spec.value("points", settings.pointsPerStrand);
    settings.strandLength = spec.value("length", settings.strandLength);
    settings.capRadius = spec.value("radius", settings.capRadius);
    settings.capCenter = ReadFloat3(spec, "center", settings.capCenter);
    settings.capAxis = ReadFloat3(spec, "axis", settings.capAxis);
    settings.capAngleRadians = spec.value("cap_angle_degrees", 90.0f) * (3.14159265358979f / 180.0f);
    settings.rootWidth = spec.value("root_width", settings.rootWidth);
    settings.tipWidth = spec.value("tip_width", settings.tipWidth);
    settings.waveAmplitude = spec.value("wave_amplitude", settings.waveAmplitude);
    settings.waveCount = spec.value("wave_count", settings.waveCount);
    settings.droop = spec.value("droop", settings.droop);
    settings.droopDirection = ReadFloat3(spec, "down", settings.droopDirection);
    settings.exitAngleRadians = spec.value("exit_degrees", 90.0f) * (3.14159265358979f / 180.0f);
    settings.combDirection = ReadFloat3(spec, "comb", settings.combDirection);
    // Capsules {a, b, radius} (spheres {center, radius}) a drooping strand stays outside of, beside the cap's sphere: a
    // body the groom reaches, so that its groomed shape lies on it and does not pass through it.
    if (const auto obstacles = spec.find("obstacles"); obstacles != spec.end()) {
        if (!obstacles->is_array()) throw std::runtime_error("obstacles must be an array");
        for (const Json& obstacle : *obstacles) {
            ProceduralObstacle o;
            o.a = ReadFloat3(obstacle, "a", ReadFloat3(obstacle, "center", o.a));
            o.b = ReadFloat3(obstacle, "b", o.a);
            o.radius = obstacle.value("radius", 0.0f);
            if (!(o.radius > 0.0f)) throw std::runtime_error("an obstacle needs a radius above 0");
            settings.obstacles.push_back(o);
        }
    }
    if (settings.strandCount == 0u || settings.pointsPerStrand < 2u) {
        throw std::runtime_error("a procedural groom needs at least one strand and two points per strand");
    }
    return settings;
}

// Step S17b: a solver's name (HAIR_SOLVER_*), and an instance's solver field (hair.load, hair.attach, hair.material): rod or fast
// (step S17c: "current", its name before, is taken as fast).
const char* SolverName(std::uint32_t solver)
{
    return solver == HAIR_SOLVER_ROD ? "rod" : solver == HAIR_SOLVER_COSSERAT ? "cosserat" : "fast";
}

std::optional<HairSolver> ReadInstanceSolver(const Json& args, const char* command)
{
    if (!args.contains("solver")) return std::nullopt;
    const std::string solver = args.value("solver", std::string());
    if (solver == "rod") return HairSolver::Rod;
    if (solver == "fast" || solver == "current") return HairSolver::Fast;
    throw std::invalid_argument(std::string(command) + ": unknown solver '" + solver + "': expected rod or fast");
}

const char* StateName(HairInstanceState state)
{
    switch (state) {
    case HairInstanceState::Attached: return "attached";
    case HairInstanceState::Failed: return "failed";
    default: return "pending";
    }
}

const char* ModeName(HairAttachMode mode)
{
    switch (mode) {
    case HairAttachMode::Bone: return "bone";
    case HairAttachMode::PerRoot: return "per_root";
    default: return "rigid";
    }
}

Json Rows(std::uint32_t used, std::uint32_t capacity) { return { { "used", used }, { "capacity", capacity } }; }

struct DebugViewName {
    const char* name;
    HairDebugView view;
};
constexpr DebugViewName kDebugViews[] = {
    { "off", HairDebugView::Off },           { "cluster", HairDebugView::Cluster }, { "detail", HairDebugView::Detail },
    { "strand", HairDebugView::Strand },     { "rank", HairDebugView::Rank },       { "vertex_level", HairDebugView::VertexLevel },
    { "coverage", HairDebugView::Coverage }, { "layers", HairDebugView::Layers },   { "alpha", HairDebugView::Alpha },
    { "reactive", HairDebugView::Reactive }, { "lobe_r", HairDebugView::LobeR },    { "lobe_tt", HairDebugView::LobeTT },
    { "lobe_trt", HairDebugView::LobeTRT },  { "environment", HairDebugView::Environment }, { "direct", HairDebugView::Direct },
    { "density", HairDebugView::Density },   { "transmittance", HairDebugView::Transmittance },
    { "fibre_count", HairDebugView::FibreCount }, { "scatter_global", HairDebugView::ScatterGlobal },
    { "scatter_local", HairDebugView::ScatterLocal }, { "vertex_density", HairDebugView::VertexDensity },
    { "guides", HairDebugView::Guides },
};

const char* DebugViewText(HairDebugView view)
{
    for (const auto& entry : kDebugViews) {
        if (entry.view == view) return entry.name;
    }
    return "off";
}

struct CoverageModeName {
    const char* name;
    HairCoverageMode mode;
};
constexpr CoverageModeName kCoverageModes[] = {
    { "off", HairCoverageMode::Off }, { "white", HairCoverageMode::White }, { "interleaved", HairCoverageMode::Interleaved },
};

const char* CoverageModeText(HairCoverageMode mode)
{
    for (const auto& entry : kCoverageModes) {
        if (entry.mode == mode) return entry.name;
    }
    return "off";
}

Json DescribeLod(const HairLodSettings& lod)
{
    return {
        { "error_pixels", lod.errorPixels },   { "max_width_scale", lod.maxWidthScale }, { "min_detail", lod.minDetail },
        { "force_detail", lod.forceDetail },   { "segment_pixels", lod.segmentPixels }, { "freeze", lod.freeze },
        { "coverage", CoverageModeText(lod.coverage) }, { "coverage_accumulate", lod.accumulateCoverage },
        { "detail_exponent", lod.detailExponent },
    };
}

// The guides' physical material (GroomPhysicalMaterial, SI), as hair.load and hair.material take it under `physical`,
// with what the rod solver derives from it.
Json DescribePhysical(const GroomPhysicalMaterial& material)
{
    const RodCompliances rod = RodCompliancesOf(material);
    return {
        { "fibre_radius", material.fibreRadius },
        { "fibre_density", material.fibreDensity },
        { "youngs_modulus", material.youngsModulus },
        { "shear_ratio", material.shearRatio },
        { "fibre_count", material.fibreCount },
        { "bonding_exponent", material.bondingExponent },
        { "twist_bonding_exponent", material.twistBondingExponent },
        { "static_friction", material.staticFriction },
        { "kinetic_friction", material.kineticFriction },
        { "drag", material.drag },
        { "linear_density", GuideLinearDensity(material) },
        { "bend_stiffness", GuideBendStiffness(material) },
        { "rod_bend_compliance", rod.bendCompliance },
        { "rod_twist_ratio", rod.twistRatio },
    };
}

// Stage 4 M0: the medium, the drag model and the wind's source (hair.medium, hair.sim), with what the drag gives the default
// fibre in it (HairDragShared.h): the rates across and along at 0.1 and 1 m/s and the terminal velocity falling broadside.
Json DescribeMedium(const HairSimSettings& settings)
{
    const HairDragCoefficients c = DragCoefficientsOf(GroomPhysicalMaterial{}, settings.medium);
    const float g = 9.81f * (1.0f - c.buoyancy);
    float low = 0.0f, high = 100.0f; // the speed at which the drag across balances the buoyant weight
    for (int k = 0; k < 60; ++k) {
        const float mid = 0.5f * (low + high);
        (HairDragRateAcross(mid, c.viscousRate, c.reynoldsPerSpeed) * mid < g ? low : high) = mid;
    }
    return {
        { "density", settings.medium.density },
        { "viscosity", settings.medium.viscosity },
        { "buoyancy", settings.medium.buoyancy },
        { "added_mass", settings.medium.addedMass },
        { "drag", settings.dragModel == HairDragModel::Physical ? "physical" : "rate" },
        // Stage 4 M1 (with the physical drag): shielding through the grid and the body, its scale, the drag in the solve's mass.
        { "shielding", settings.shielding },
        { "shield_scale", settings.shieldScale },
        { "drag_in_solve", settings.dragInSolve },
        // Stage 4 M2 (with the physical drag): the local air field of the near tier's instances.
        { "airflow", settings.airflow },
        { "air_resolution", settings.airResolution },
        { "air_hero_resolution", settings.airHeroResolution },
        { "air_hero_coverage", settings.airHeroCoverage },
        { "air_margin", settings.airMargin },
        { "air_interval", settings.airInterval },
        { "air_vorticity", settings.airVorticity },
        { "air_pressure_iterations", settings.airPressureIterations },
        { "air_over_relaxation", settings.airOverRelaxation },
        { "air_sleep_speed", settings.airSleepSpeed },
        { "air_fade_seconds", settings.airFadeSeconds },
        { "air_porous", settings.airPorous }, // stage 4 M3
        { "air_sponge", settings.airSponge },
        { "exposure", settings.exposure < 0.0f ? nlohmann::json("groom") : nlohmann::json(settings.exposure) }, // step S10a
        { "default_fibre", {
            { "reynolds_per_metre_per_second", c.reynoldsPerSpeed },
            { "rate_across_0_1", HairDragRateAcross(0.1f, c.viscousRate, c.reynoldsPerSpeed) },
            { "rate_across_1", HairDragRateAcross(1.0f, c.viscousRate, c.reynoldsPerSpeed) },
            { "rate_along_1", HairDragRateAlong(1.0f, c.viscousRate, c.reynoldsPerSpeed) },
            { "terminal_broadside", 0.5f * (low + high) },
            { "buoyancy_share", c.buoyancy },
        } },
    };
}

// hair.medium's arguments: `preset` ("air" or "water", which also selects the physical drag) first, then any field.
void ReadMedium(const Json& args, HairSimSettings& settings)
{
    if (args.contains("preset")) {
        const std::string preset = args.value("preset", std::string());
        if (preset == "air") settings.medium = kHairMediumAir;
        else if (preset == "water") settings.medium = kHairMediumWater;
        else throw std::invalid_argument("hair.medium: unknown preset '" + preset + "': expected air or water");
        // A preset is a medium for the physical drag (the rate ignores the medium) unless `drag` says otherwise.
        settings.dragModel = HairDragModel::Physical;
    }
    settings.medium.density = args.value("density", settings.medium.density);
    settings.medium.viscosity = args.value("viscosity", settings.medium.viscosity);
    settings.medium.buoyancy = args.value("buoyancy", settings.medium.buoyancy);
    settings.medium.addedMass = args.value("added_mass", settings.medium.addedMass);
    if (settings.medium.density < 0.0f || !(settings.medium.viscosity > 0.0f)) throw std::invalid_argument("hair.medium: density >= 0 and viscosity > 0");
    settings.shielding = args.value("shielding", settings.shielding);
    settings.shieldScale = args.value("shield_scale", settings.shieldScale);
    settings.dragInSolve = args.value("drag_in_solve", settings.dragInSolve);
    settings.airflow = args.value("airflow", settings.airflow); // stage 4 M2
    settings.airResolution = args.value("air_resolution", settings.airResolution);
    settings.airHeroResolution = args.value("air_hero_resolution", settings.airHeroResolution);
    settings.airHeroCoverage = args.value("air_hero_coverage", settings.airHeroCoverage);
    settings.airMargin = args.value("air_margin", settings.airMargin);
    settings.airInterval = args.value("air_interval", settings.airInterval);
    settings.airVorticity = args.value("air_vorticity", settings.airVorticity);
    settings.airPressureIterations = args.value("air_pressure_iterations", settings.airPressureIterations);
    settings.airOverRelaxation = args.value("air_over_relaxation", settings.airOverRelaxation);
    settings.airSleepSpeed = args.value("air_sleep_speed", settings.airSleepSpeed);
    settings.airFadeSeconds = args.value("air_fade_seconds", settings.airFadeSeconds);
    settings.airPorous = args.value("air_porous", settings.airPorous); // stage 4 M3
    settings.airSponge = args.value("air_sponge", settings.airSponge);
    // Step S10a: "groom" (each guide's measured exposure) or a share 0 to 1 everywhere.
    if (args.contains("exposure")) {
        const auto& value = args["exposure"];
        if (value.is_string()) {
            if (value.get<std::string>() != "groom") throw std::invalid_argument("hair.medium: exposure is \"groom\" or a number from 0 to 1");
            settings.exposure = -1.0f;
        } else {
            settings.exposure = std::clamp(value.get<float>(), 0.0f, 1.0f);
        }
    }
    if (!(settings.shieldScale >= 0.0f)) throw std::invalid_argument("hair.medium: shield_scale >= 0");
    if (args.contains("drag")) {
        const std::string model = args.value("drag", std::string());
        if (model == "physical") settings.dragModel = HairDragModel::Physical;
        else if (model == "rate") settings.dragModel = HairDragModel::Rate;
        else throw std::invalid_argument("hair.medium: unknown drag '" + model + "': expected physical or rate");
    }
}

// A physical material from a command's `physical` object; a field not given keeps `material`'s value.
void ReadPhysical(const Json& args, GroomPhysicalMaterial& material)
{
    const auto physical = args.find("physical");
    if (physical == args.end()) return;
    const Json& p = *physical;
    material.fibreRadius = p.value("fibre_radius", material.fibreRadius);
    material.fibreDensity = p.value("fibre_density", material.fibreDensity);
    material.youngsModulus = p.value("youngs_modulus", material.youngsModulus);
    material.shearRatio = p.value("shear_ratio", material.shearRatio);
    material.fibreCount = p.value("fibre_count", material.fibreCount);
    material.bondingExponent = p.value("bonding_exponent", material.bondingExponent);
    material.twistBondingExponent = p.value("twist_bonding_exponent", material.twistBondingExponent);
    material.staticFriction = p.value("static_friction", material.staticFriction);
    material.kineticFriction = p.value("kinetic_friction", material.kineticFriction);
    material.drag = p.value("drag", material.drag);
    material = ClampPhysicalMaterial(material);
}

// The layered path's material, as hair.attach and hair.material take it.
Json DescribeMaterial(const HairMaterial& material)
{
    return {
        { "sigma_a", { material.sigmaA.x, material.sigmaA.y, material.sigmaA.z } },
        { "beta_m", material.betaM },
        { "beta_n", material.betaN },
        { "alpha_degrees", material.alphaDegrees },
        { "eta", material.eta },
        { "melanin_variation", material.melaninVariation },
        { "roughness_variation", material.roughnessVariation },
    };
}

Json DescribeRender(const HairRenderSettings& render)
{
    return {
        { "path", render.path == HairRenderPath::Layered ? "layered" : "surface" },
        { "depth_alpha", render.depthAlpha },
        { "coverage_saturation", render.coverageSaturation },
        { "reactive", render.reactiveMask },
        { "reactive_strength", render.reactiveStrength },
        { "reactive_pixels", render.reactivePixels },
        { "ambient", render.ambient },
        { "lights", render.lights == HairLightLookup::Grid ? "grid" : "list" },
        { "raster", render.raster == HairRasterMode::Culled ? "culled" : render.raster == HairRasterMode::Auto ? "auto" : "direct" },
        { "auto_width_pixels", render.autoWidthPixels },
        { "opaque_coverage", render.opaqueCoverage },
        { "occlude_opaque", render.occludeOpaque },
        { "occlude_saturated", render.occludeSaturated },
        { "saturation", render.saturation },
        { "first_pass", render.firstPass == HairFirstPass::All ? "all" : render.firstPass == HairFirstPass::Previous ? "previous"
            : render.firstPass == HairFirstPass::Prefix ? "prefix" : "both" },
        { "raster_profile", render.rasterProfile },
        { "late_pass", render.latePass },
        { "hint_decay", render.hintDecay },
        { "hidden_detail", render.hiddenDetail },
        { "detail_rate_up", render.detailRateUp },
        { "detail_rate_down", render.detailRateDown },
    };
}

const char* ShadowCoverageName(HairShadowCoverage coverage)
{
    return coverage == HairShadowCoverage::Opaque ? "opaque" : coverage == HairShadowCoverage::Fixed ? "fixed" : "temporal";
}

Json DescribeShadows(const HairShadowSettings& shadows, const HairShadowStats& stats)
{
    return {
        { "enabled", shadows.enabled },
        { "detail_scale", shadows.detailScale },
        { "force_detail", shadows.forceDetail },
        { "coverage", ShadowCoverageName(shadows.coverage) },
        { "receiver_bias", shadows.receiverBias },
        { "dynamic_radius", shadows.dynamicRadius },
        // The last frame, on the CPU. The GPU's counts are in gpu_frame (shadow_*).
        { "active", stats.active },
        { "instances", stats.instances },
        { "moved_instances", stats.movedInstances },
        { "invalidations", stats.invalidations },
        { "total_invalidations", stats.totalInvalidations },
        { "dropped_invalidations", stats.droppedInvalidations },
        // The shadow map's own: the sun's clipmaps in use, and how many of the finest it redraws deformable casters into every frame.
        { "sun_clipmaps", g_clodSkinnedShadowActiveClipmapCount.load(std::memory_order_relaxed) },
        { "dynamic_clipmaps", g_clodSkinnedShadowEffectiveDynamicClipmapCount.load(std::memory_order_relaxed) },
    };
}

Json DescribeVolume(const HairVolumeSettings& volume, const HairVolumeStats& stats)
{
    return {
        { "enabled", volume.enabled },
        { "dual_scattering", volume.dualScattering },
        { "voxel_pixels", volume.voxelPixels },
        { "max_resolution", volume.maxResolution },
        { "voxel_budget", volume.voxelBudget },
        { "steps", volume.steps },
        { "environment_steps", volume.environmentSteps },
        { "bias", volume.bias },
        { "density_factor", volume.densityFactor },
        { "margin", volume.margin },
        { "scalp_depth", volume.scalpDepth },
        { "splat", volume.trilinear ? "trilinear" : "nearest" },
        { "jitter", volume.jitterPerFrame ? "frame" : "vertex" },
        // The last frame's volumes.
        { "volumes", stats.volumes },
        { "dropped_volumes", stats.droppedVolumes },
        { "unknown_instances", stats.unknownInstances },
        { "voxels", stats.voxels },
        { "voxel_bytes", static_cast<std::uint64_t>(stats.voxels) * sizeof(std::uint32_t) },
        { "capacity_voxels", stats.capacityVoxels },
        { "budget_voxels", stats.budgetVoxels },
        { "high_water_voxels", stats.highWaterVoxels },
        { "coarsening", stats.coarsening },
        { "largest_resolution", stats.largestResolution },
        { "smallest_voxel", stats.smallestVoxel },
        { "largest_voxel", stats.largestVoxel },
    };
}

// An instance's material from a command's fields; a field not given keeps `material`'s value. `color` and `roughness`
// are the surface path's placeholder. The layered path's absorption is the last of these that is given: `preset`,
// `melanin` with `redness`, `hair_color` (the colour a head of such hair has, by Chiang's fit) or `sigma_a` itself.
void ReadMaterial(const Json& args, HairMaterial& material)
{
    material.baseColor = ReadFloat3(args, "color", material.baseColor);
    material.roughness = args.value("roughness", material.roughness);
    material.betaM = args.value("beta_m", material.betaM);
    material.betaN = args.value("beta_n", material.betaN);
    material.alphaDegrees = args.value("alpha_degrees", material.alphaDegrees);
    material.eta = args.value("eta", material.eta);
    material.melaninVariation = args.value("melanin_variation", material.melaninVariation);
    material.roughnessVariation = args.value("roughness_variation", material.roughnessVariation);
    if (const auto preset = args.find("preset"); preset != args.end()) {
        const std::string name = preset->get<std::string>();
        if (!ApplyHairMaterialPreset(name, material)) {
            throw std::runtime_error("unknown hair material preset " + name + ": expected " + HairMaterialPresetNames());
        }
    }
    if (args.contains("melanin") || args.contains("redness")) {
        material.sigmaA = HairSigmaAFromMelaninRedness((std::max)(args.value("melanin", 2.0f), 0.0f),
            std::clamp(args.value("redness", 0.0f), 0.0f, 1.0f));
    }
    if (args.contains("hair_color")) {
        material.sigmaA = HairSigmaAFromColor(ReadFloat3(args, "hair_color", Float3{ 0.5f, 0.5f, 0.5f }), std::clamp(material.betaN, 0.0f, 1.0f));
    }
    material.sigmaA = ReadFloat3(args, "sigma_a", material.sigmaA);
}

Json DescribeFrameCounters(const HairGpuCounters& counters, const HairCapacities& capacities)
{
    return {
        { "valid", counters.valid },
        { "frame", counters.frame },
        { "selected", counters.selected },
        { "camera_position", { counters.cameraPosition.x, counters.cameraPosition.y, counters.cameraPosition.z } },
        { "stale_guides_drawn", counters.staleGuidesDrawn },
        { "unseen_strands_drawn", counters.unseenStrandsDrawn },
        { "clusters_tested", counters.clustersTested },
        { "clusters_visible", counters.clustersVisible },
        { "instances_visible", counters.instancesVisible },
        { "strands_selected", counters.strandsSelected },
        { "segments_selected", counters.segmentsSelected },
        { "pool_vertices", Rows(counters.poolVertices, capacities.poolVertices) },
        { "visible_clusters", Rows(counters.clustersVisible, capacities.visibleClusters) },
        { "overflow_clusters", counters.overflowClusters },
        { "pool_demand", counters.poolDemand }, // step S17a
        { "pool_budget", counters.poolBudget },
        { "pixels_covered", counters.pixelsCovered },
        { "coverage_sum", counters.coverageSum },
        { "segments_drawn", counters.segmentsDrawn },
        { "pixels_written", counters.pixelsWritten },
        { "pixels_occluded", counters.pixelsOccluded },
        { "segments_capped", counters.segmentsCapped },
        { "pixels_resolved", counters.pixelsResolved },
        // The layered path.
        { "layer_rejected", counters.layerRejected },
        { "coverage_skipped", counters.coverageSkipped },
        { "layer_pixels", counters.layerPixels },
        { "remainder_pixels", counters.remainderPixels },
        { "remainder_alpha", counters.remainderAlpha },
        { "alpha_sum", counters.alphaSum },
        { "depth_pixels", counters.depthPixels },
        { "shade_list", counters.shadeList },
        { "shaded_vertices", counters.shadedVertices },
        { "shadow_lookups", counters.shadowLookups },
        { "shadow_coarser", counters.shadowCoarser },
        { "shadow_missing", counters.shadowMissing },
        { "shadow_cleared", counters.shadowCleared },
        // The density volumes.
        { "volume_segments", counters.volumeSegments },
        { "volume_deposits", counters.volumeDeposits },
        { "volume_outside", counters.volumeOutside },
        { "raster_items", counters.rasterItems },
        { "raster_items_overflow", counters.rasterItemsOverflow },
        { "chunks", counters.chunks },
        { "chunks_late", counters.chunksLate },
        { "chunks_late_drawn", counters.chunksLateDrawn },
        { "pixels_tested", counters.pixelsTested },
        { "coverage_adds", counters.coverageAdds },
        { "hidden_writes", counters.hiddenWrites },
        { "pixels_saturated", counters.pixelsSaturated },
        { "late_pixels_written", counters.latePixelsWritten },
        { "hair_tiles", counters.hairTiles },
        { "clusters_unseen", counters.clustersUnseen },
        { "clusters_reduced", counters.clustersReduced },
        { "wave_iterations", counters.waveIterations },
        { "volume_vertices", counters.volumeVertices },
        { "volume_marches", counters.volumeMarches },
        { "volume_steps", counters.volumeSteps },
        { "shadow_clusters_tested", counters.shadowClustersTested },
        { "shadow_clusters", counters.shadowClusters },
        { "shadow_strands", counters.shadowStrands },
        { "shadow_segments", counters.shadowSegments },
        { "shadow_pool_vertices", counters.shadowPoolVertices },
        { "shadow_overflow_clusters", counters.shadowOverflow },
        { "shadow_unseen_strands", counters.shadowUnseenStrands },
        { "shadow_stale_guides_drawn", counters.shadowStaleGuides },
        { "shadow_segments_drawn", counters.shadowSegmentsDrawn },
        { "shadow_texels_covered", counters.shadowTexelsCovered },
        { "shadow_texels_written", counters.shadowTexelsWritten },
        { "shadow_segments_capped", counters.shadowSegmentsCapped },
        { "shadow_pages_admitted", counters.shadowPagesAdmitted },
        { "shadow_pages_invalidated", counters.shadowPagesInvalidated },
        { "shadow_clipmap_mask", counters.shadowClipmapMask },
    };
}

Json DescribeCapture(const HairDebugCapture& capture)
{
    const char* state = capture.state == HairDebugCapture::State::Pending ? "pending"
        : capture.state == HairDebugCapture::State::Written ? "written"
        : capture.state == HairDebugCapture::State::Failed ? "failed" : "none";
    return { { "state", state }, { "path", capture.path }, { "width", capture.width }, { "height", capture.height },
        { "error", capture.error } };
}

Json Float3Json(const Float3& value) { return { value.x, value.y, value.z }; }

Json DescribeSim(const HairSimStatus& status)
{
    const HairSimSettings& settings = status.settings;
    Json metrics = Json::array();
    for (const auto& instance : status.metrics) {
        Json row = {
            { "instance", instance.instance },
            { "frame", instance.frame },
            { "steps", instance.steps },
            { "guides", instance.guides },
            { "stretch_max", instance.stretchMax },
            { "stretch_mean", instance.stretchMean },
            { "stretched_guides", instance.stretchedGuides },
            { "speed_max", instance.speedMax },
            { "speed_mean", instance.speedMean },
            { "deviation_mean", instance.deviationMean },
            { "guide_roots", instance.guideRoots },
            { "guide_root_error", instance.guideRootError },
            { "strand_roots", instance.strandRoots },
            { "strand_root_error", instance.strandRootError },
            { "reset_guides", instance.resetGuides },
            { "resumed_guides", instance.resumedGuides },
            { "stale_guides", instance.staleGuides },
            { "holds_rows", instance.holdsRows },
            { "starved", instance.starved },
            { "root_shift", instance.rootShift },
            { "sim_level", instance.simLevel },
            { "target_level", instance.targetLevel },
            { "coverage", instance.coverage },
            { "view_extent", instance.viewExtent },
            { "in_view", instance.inView },
            { "level_guides", std::vector<std::uint32_t>(instance.levelGuides.begin(), instance.levelGuides.begin() + instance.levelCount) },
            { "simulated_points", instance.simulatedPoints },
            { "evaluated_guides", instance.evaluatedGuides },
            { "blending_guides", instance.blendingGuides },
            { "promoted_guides", instance.promotedGuides },
            { "demoted_guides", instance.demotedGuides },
            { "transition_motion", instance.transitionMotion },
            { "steady_motion", instance.steadyMotion },
            { "compression_max", instance.compressionMax },
            { "strain_p50", instance.strainP50 },
            { "strain_p95", instance.strainP95 },
            { "strain_p99", instance.strainP99 },
            { "strain_segments", instance.strainSegments },
            { "contact_releases", instance.contactReleases },
            { "contact_resolves", instance.contactResolves },
            { "twist_iterations", instance.twistIterations },
            { "twist_residual", instance.twistResidual },
            { "substeps_max", instance.substepsMax },
            { "tunnels", instance.tunnels },
            { "contact_admissions", instance.contactAdmissions },
            { "solve_penetration", instance.solvePenetration },
            { "substep_strain_max", instance.substepStrainMax },
            { "stretch_raised", instance.stretchRaised },
            { "stretch_shortened", instance.stretchShortened },
            { "stretch_discarded", instance.stretchDiscarded },
            { "friction_slides", instance.frictionSlides },
            { "stretch_releases", instance.stretchReleases },
            { "friction_overshoots", instance.frictionOvershoots },
            { "nonfinite_resets", instance.nonfiniteResets },
            // Step S5: the collective grid in that frame (resolution 0: none).
            { "grid_resolution", instance.gridResolution },
            { "grid_voxel", instance.gridVoxel },
            { "grid_cells", instance.gridCells },
            { "grid_dense_cells", instance.gridDenseCells },
            { "grid_mass_max", instance.gridMassMax },
            { "grid_mass", instance.gridMass },
            { "grid_rest_mass_max", instance.gridRestMassMax },
            { "grid_points", instance.gridPoints },
            { "grid_pic_mean", instance.gridPicMean },
            { "grid_pressure_mean", instance.gridPressureMean },
            // Stage 4 M1: shielding at the frame's start (air_points 0: no grid shielded the instance; it took air_far_transmittance).
            { "air_points", instance.airPoints },
            { "air_transmittance_mean", instance.airTransmittanceMean },
            { "air_transmittance_rms", instance.airTransmittanceRms },
            { "air_far_transmittance", instance.airFarTransmittance },
            { "air_leeward_points", instance.airLeewardPoints },
            { "air_leeward_mean", instance.airLeewardMean },
            { "air_windward_mean", instance.airWindwardMean },
            { "air_inner_points", instance.airInnerPoints },
            { "air_inner_force_mean", instance.airInnerForceMean },
            { "air_outer_force_mean", instance.airOuterForceMean },
            { "air_lost_newtons", instance.airLost },
            { "air_taken_newtons", instance.airTaken },
            // Stage 4 M2: the local air field in that frame (air_field_steps 0: it did not step; air_field_weight 0: no field read).
            { "air_field_weight", instance.airFieldWeight },
            { "air_field_steps", instance.airFieldSteps },
            { "air_field_cells", instance.airFieldCells },
            { "air_field_solid", instance.airFieldSolid },
            { "air_divergence_rms", instance.airDivergenceRms },
            { "air_divergence_max", instance.airDivergenceMax },
            { "air_divergence_before_rms", instance.airDivergenceBeforeRms },
            { "air_divergence_final_rms", instance.airDivergenceFinalRms },
            { "air_energy", instance.airEnergy },
            { "air_speed_max", instance.airSpeedMax },
            { "air_wake_cells", instance.airWakeCells },
            { "air_wake_speed", instance.airWakeSpeed },
            { "air_field_points", instance.airFieldPoints },
            { "air_relative_max", instance.airRelativeMax },
            { "air_taken_steps_newtons", instance.airTakenSteps }, // stage 4 M3
            // Step S10a: the guarded substep.
            { "guard_substeps", instance.guardSubsteps },
            { "guard_splits", instance.guardSplits },
            { "guard_retries", instance.guardRetries },
            { "guard_extra_passes", instance.guardExtraPasses },
            { "guard_capped", instance.guardCapped },
            { "wave_parts", instance.wavePartsMax }, // step S10g
            { "guard_futile", instance.guardFutile },
            { "guard_squeezed", instance.guardSqueezed }, // step S11a
            { "active_guides", instance.activeGuides }, // step S11c
            { "frame_velocity_guides", instance.frameVelocityGuides }, // step S12a
            { "segment_inside", instance.segmentInside }, { "segment_depth", instance.segmentDepth }, // step S12c
            { "segment_contacts", instance.segmentContacts },
            { "covered_guides", instance.coveredGuides },
            { "cover_guides", instance.coverGuides }, { "cover_points", instance.coverPoints }, { "cover_culled", instance.coverCulled }, // step S11e
            { "cover_clamped", instance.coverClamped }, { "cover_poking", instance.coverPoking },
            // Step S11b: the collider broad phase.
            { "broad_guides", instance.broadGuides },
            { "broad_colliders_mean", instance.broadGuides != 0u ? static_cast<double>(instance.broadColliders) / instance.broadGuides : 0.0 },
            { "substep_histogram", std::vector<std::uint32_t>(instance.substepBins, instance.substepBins + HAIR_SIM_METRIC_SUBSTEP_BIN_COUNT) },
            // Step S12b: the slowest guide's serial work and its sum (parts, solves, passes, bound sweeps, frames steps, energy sweeps,
            // sweeps, point sweeps: HAIR_SIM_METRIC_WORK_*).
            { "work_max", std::vector<std::uint32_t>(instance.workMax, instance.workMax + HAIR_SIM_METRIC_WORK_FIELDS) },
            { "work_sum", std::vector<std::uint32_t>(instance.workSum, instance.workSum + HAIR_SIM_METRIC_WORK_FIELDS) },
            { "broad_misses", instance.broadMisses },
            { "broad_closest", instance.hasBroadClosest ? nlohmann::json(instance.broadClosest) : nlohmann::json(nullptr) },
            // Step S10b: guide contacts.
            { "contacts", instance.contacts },
            { "contacts_loaded", instance.contactsLoaded },
            { "contacts_sliding", instance.contactsSliding },
            { "contacts_created", instance.contactsCreated },
            { "contacts_released", instance.contactsReleased },
            { "contact_listings_dropped", instance.contactListingsDropped },
            { "contact_visits_cut", instance.contactVisitsCut },
            { "contact_slots_full", instance.contactSlotsFull },
            { "contact_candidates", instance.contactCandidates },
            { "contact_lift_share", instance.contactLiftShare },
            // Step S7: the ties.
            { "tie_containment", instance.tieContainment },
            { "tie_load_share", instance.tieLoadShare },
            { "tie_slide", instance.tieSlide },
            // Step S8b.
            { "strand_inside_depth_mean", instance.strandInsideDepthMean },
            { "pgi_strands", instance.pgiStrands },
            { "pgi_penalties", instance.pgiPenalties },
            { "pgi_offset_mean", instance.pgiOffsetMean },
            { "pgi_offset_max", instance.pgiOffsetMax },
            { "vertex_motion_mean", instance.vertexMotionMean },
            { "vertex_motion_max", instance.vertexMotionMax },
            { "length_error_mean", instance.lengthErrorMean },
            { "length_error_max", instance.lengthErrorMax },
            { "tier", instance.tier },
            { "scratch_rows", instance.scratchRows },
            { "solver", SolverName(instance.solver) }, // step S17b: the solver that simulated it
            { "sleeping_guides", instance.sleepingGuides },
            { "woken_guides", instance.wokenGuides },
            { "sleeping_evaluated", instance.sleepingEvaluated },
        };
        // Absent without colliders.
        if (instance.hasColliders) row["collider_distance"] = instance.colliderDistance;
        if (instance.hasStrandClearance) {
            row["strand_collider_distance"] = instance.strandColliderDistance;
            row["strand_inside_vertices"] = instance.strandInsideVertices;
            row["strand_inside_strands"] = instance.strandInsideStrands;
        }
        metrics.push_back(std::move(row));
    }
    return {
        { "enabled", settings.enabled },
        { "solver", settings.solver == HairSolver::Rod ? "rod" : (settings.solver == HairSolver::Cosserat ? "cosserat" : "fast") },
        { "gravity", Float3Json(settings.gravity) },
        { "damping", settings.damping },
        { "stretch_compliance", settings.stretchCompliance },
        { "bend_compliance", settings.bendCompliance },
        { "shape_compliance", settings.shapeCompliance },
        { "step_seconds", settings.stepSeconds },
        { "substeps", settings.substeps },
        { "max_steps", settings.maxStepsPerFrame },
        { "wind", Float3Json(settings.wind) },
        { "wind_source", settings.windSource == HairWindSource::Procedural ? "procedural" : "hair" },
        { "procedural_wind_speed", settings.proceduralWindSpeed },
        { "medium", DescribeMedium(settings) },
        { "gust_amplitude", settings.gustAmplitude },
        { "gust_frequency", settings.gustFrequency },
        { "friction", settings.friction },
        { "collision_margin", settings.collisionMargin },
        { "teleport_distance", settings.teleportDistance },
        { "frame_seconds", settings.frameSeconds },
        { "follow_publication", settings.followPublication },
        { "lod_full_coverage", settings.lodFullCoverage },
        { "lod_level0_coverage", settings.lodLevel0Coverage },
        { "lod_off_coverage", settings.lodOffCoverage },
        { "lod_rate", settings.lodRate },
        { "lod_force_level", settings.lodForceLevel },
        { "lod_point_budget", settings.lodPointBudget },
        { "promote_seconds", settings.promoteSeconds },
        { "demote_seconds", settings.demoteSeconds },
        { "lod_view_grace_seconds", settings.lodViewGraceSeconds },
        { "lod_settle_seconds", settings.lodSettleSeconds },
        { "guide_point_budget", settings.guidePointBudget },
        { "guide_keep_seconds", settings.guideKeepSeconds },
        { "rod_bend_compliance", settings.rodBendCompliance },
        { "rod_shape_compliance", settings.rodShapeCompliance },
        { "cosserat_iterations", settings.cosseratIterations },
        { "cosserat_stretch_ratio", settings.cosseratStretchRatio },
        { "cosserat_stretch_passes", settings.cosseratStretchPasses },
        { "cosserat_sag_free", settings.cosseratSagFree },
        { "cosserat_fused", settings.cosseratFused },
        { "cosserat_shape_compliance", settings.cosseratShapeCompliance },
        { "inertia_scale", settings.inertiaScale },
        { "max_speed", settings.maxSpeed },
        { "count_tunnels", settings.countTunnels },
        { "rod_sag_free", settings.rodSagFree },
        { "fast_sag_free", settings.fastSagFree },
        { "rod_stick", settings.rodStick },
        { "rod_friction_solve", settings.rodFrictionSolve },
        { "rod_guarded", settings.rodGuarded },
        { "rod_field_faces", settings.rodFieldFaces }, // step S10e
        { "rod_goal_outside", settings.rodGoalOutside }, { "rod_frame_velocity", settings.rodFrameVelocity }, // step S12a
        { "rod_frames_settle", settings.rodFramesSettle }, { "rod_stretch_skip", settings.rodStretchSkip }, // steps S16b/S16c
        { "rod_segment_contact", settings.rodSegmentContact }, { "rod_segment_contact_post", settings.rodSegmentContactPost }, // step S12c
        { "broad_check", settings.broadCheck }, // step S11b
        { "dispatch", settings.dispatch == HairSimDispatch::Ranks ? "ranks" : settings.dispatch == HairSimDispatch::Team ? "team" :
            settings.dispatch == HairSimDispatch::Split ? "split" : "inline" }, // S11c, S12d, S15a
        { "split_rounds", settings.splitRounds }, { "split_adaptive", settings.splitAdaptive }, // step S15a
        { "team_cooperative", settings.teamCooperative }, { "team_sort", settings.teamSort }, { "team_costly", settings.teamCostly }, // step S12d
        { "team_parallel", settings.teamParallel }, // step S13b
        { "team_order", settings.teamOrder == HairTeamOrder::Auto ? "auto" : settings.teamOrder == HairTeamOrder::On ? "on" : "off" }, // S16c/S16d
        { "team_resident_groups", settings.teamResidentGroups }, // step S16d
        { "fast_lanes", settings.fastLanes }, // step S17h
        { "async", settings.asyncQueue }, // step S14a
        { "guide_contacts", settings.guideContacts }, // step S10b
        { "contact_radius", settings.contactRadius },
        { "contact_cell", settings.contactCell },
        { "grid", settings.grid },
        { "pgi", settings.pgi },
        { "pgi_drift", settings.pgiDrift },
        { "pgi_penalty", settings.pgiPenalty },
        { "pgi_margin", settings.pgiMargin },
        { "pgi_near_levels", settings.pgiNearLevels },
        { "pgi_alternate", settings.pgiAlternate },
        { "pgi_fast", settings.pgiFast },
        { "pgi_transfer", settings.pgiFrames ? "frames" : "joints" },
        { "grid_pic", settings.gridPic },
        { "grid_pic_skip_held", settings.gridPicSkipHeld },
        { "grid_pressure", settings.gridPressure },
        { "grid_threshold", settings.gridThreshold },
        { "grid_voxel", settings.gridVoxel },
        { "grid_max_resolution", settings.gridMaxResolution },
        { "grid_cells_used", status.gridCells },
        { "grid_starved", status.gridStarved },
        { "contact_instances", status.contactInstances }, // step S10b
        { "contact_rows", status.contactRows },
        { "contact_starved", status.contactStarved },
        { "air_field_instances", status.airFieldInstances },
        { "tiers", settings.tiers },
        { "tier_near_coverage", settings.tierNearCoverage },
        { "tier_far_coverage", settings.tierFarCoverage },
        { "tier_far_distance", settings.tierFarDistance },
        { "tier_hysteresis", settings.tierHysteresis },
        { "tier_min_seconds", settings.tierMinSeconds },
        { "tier_mid_grid_resolution", settings.tierMidGridResolution },
        { "pgi_tier_seconds", settings.pgiTierSeconds },
        { "tier_far_fast", settings.tierFarFast },
        { "sleep_speed", settings.sleepSpeed },
        { "sleep_seconds", settings.sleepSeconds },
        { "tier_instances", status.tierInstances },
        { "tier_changes", status.tierChanges },
        { "scratch_rows", status.scratchRows },
        { "scratch_starved", status.scratchStarved },
        { "fast_scratch_rows", status.fastScratchRows },
        { "fast_scratch_starved", status.fastScratchStarved },
        { "steps", status.steps },
        { "simulated_seconds", status.simulatedSeconds },
        { "dropped_seconds", status.droppedSeconds },
        { "capped_frames", status.cappedFrames },
        { "publication_repeats", status.publicationRepeats },
        { "publication_skips", status.publicationSkips },
        { "field_previous_mismatches", status.fieldPreviousMismatches }, // step S11a
        { "field_previous_shift_max", status.fieldPreviousShiftMax },
        { "broad_misses_total", status.broadMisses }, // step S11b (broad_check)
        { "broad_miss_frames", status.broadMissFrames },
        { "broad_closest_min", status.broadClosest },
        { "last_frame_steps", status.lastFrameSteps },
        { "split_parts_seen", status.splitPartsSeen }, { "split_rounds_recorded", status.splitRounds }, // step S15a
        { "split_finish_groups", status.splitFinishGroups },
        { "team_ordered", status.teamOrdered }, { "simulate_groups", status.simulateGroups }, { "team_resident_groups_used", status.teamResidentGroups }, // S16d
        { "fast_lanes_used", status.fastLanes }, // S17h
        { "guide_points", status.guidePoints },
        { "metrics", std::move(metrics) },
    };
}

// Each pooled buffer's capacity, what is in use and the most that was, and the lending of guide state.
Json DescribeMemory(const HairStats& stats)
{
    Json buffers = Json::array();
    std::uint64_t capacity = 0u;
    std::uint64_t used = 0u;
    std::uint64_t highWater = 0u;
    for (const HairBufferUse& buffer : stats.bufferUse) {
        capacity += buffer.capacityRows * buffer.rowBytes;
        used += buffer.usedRows * buffer.rowBytes;
        highWater += buffer.highWaterRows * buffer.rowBytes;
        buffers.push_back({
            { "name", buffer.name },
            { "row_bytes", buffer.rowBytes },
            { "capacity_rows", buffer.capacityRows },
            { "used_rows", buffer.usedRows },
            { "high_water_rows", buffer.highWaterRows },
            { "capacity_bytes", buffer.capacityRows * buffer.rowBytes },
            { "used_bytes", buffer.usedRows * buffer.rowBytes },
            { "high_water_bytes", buffer.highWaterRows * buffer.rowBytes },
        });
    }
    const HairGuideRowStats& guide = stats.guideRows;
    return {
        { "capacity_bytes", capacity },
        { "used_bytes", used },
        { "high_water_bytes", highWater }, // the sum of each buffer's own: an upper bound on the most in use at once
        { "buffers", std::move(buffers) },
        { "guide_state", {
            { "row_bytes", sizeof(HairGuidePoint) },
            { "capacity_rows", guide.capacityRows },
            { "budget_rows", guide.budgetRows },
            { "rows_in_use", guide.rowsInUse },
            { "rows_active", guide.rowsActive },
            { "rows_kept", guide.rowsInUse - guide.rowsActive },
            { "high_water_rows", guide.highWaterRows },
            { "largest_free_rows", guide.largestFreeRows },
            { "holders", guide.holders },
            { "active_holders", guide.activeHolders },
            { "kept_holders", guide.holders - guide.activeHolders },
            { "starved_instances", guide.starvedInstances },
            { "unsettled_instances", guide.unsettledInstances },
            { "allocations", guide.allocations },
            { "releases", guide.releases },
            { "evictions", guide.evictions },
            { "evictions_for_rows", guide.evictionsForRows },
            { "evictions_by_age", guide.evictionsByAge },
            { "allocation_failures", guide.allocationFailures },
        } },
    };
}

Json DescribeStats(const HairStats& stats)
{
    Json reply = Json::object();
    reply["assets"] = stats.assets;
    reply["instances"] = stats.instances;
    reply["attached_instances"] = stats.attachedInstances;
    reply["active_instances"] = stats.activeInstances;
    reply["failed_instances"] = stats.failedInstances;
    reply["strands"] = stats.strands;
    reply["points"] = stats.points;
    reply["instance_strands"] = stats.instanceStrands;
    reply["rows"] = {
        { "clusters", Rows(stats.clusters, stats.capacities.clusters) },
        { "strands", Rows(stats.strands, stats.capacities.strands) },
        { "guides", Rows(stats.guides, stats.capacities.guides) },
        { "points", Rows(stats.points, stats.capacities.points) },
        { "instances", Rows(stats.instances, stats.capacities.instances) },
        { "guide_points", Rows(stats.guidePoints, stats.capacities.guidePoints) }, // lent out now (memory.guide_state)
    };
    reply["buffers_created"] = stats.buffersCreated;
    reply["buffer_bytes"] = stats.bufferBytes;
    reply["memory"] = DescribeMemory(stats);
    reply["asset_bytes_uploaded"] = stats.assetBytesUploaded;
    reply["instance_bytes_uploaded"] = stats.instanceBytesUploaded;
    reply["bytes_uploaded"] = stats.assetBytesUploaded + stats.instanceBytesUploaded;
    reply["pending_upload_assets"] = stats.pendingUploadAssets;
    reply["frames"] = stats.frames;
    reply["evaluate_dispatches"] = stats.evaluateDispatches;
    const auto& counters = stats.gpuCounters;
    reply["gpu_counter"] = {
        { "valid", counters.valid },
        { "evaluate_dispatches", counters.evaluateDispatches },
        { "cpu_evaluate_dispatches", counters.cpuEvaluateDispatches },
        { "frame", counters.frame },
    };
    // The same readback: what the select and raster passes counted in that frame.
    reply["gpu_frame"] = DescribeFrameCounters(counters, stats.capacities);
    reply["continuous_counters"] = stats.continuousCounters;
    Json history = Json::array();
    for (const auto& frame : stats.gpuCounterHistory) history.push_back(DescribeFrameCounters(frame, stats.capacities));
    reply["gpu_history"] = std::move(history);
    reply["lod"] = DescribeLod(stats.lod);
    reply["render"] = DescribeRender(stats.render);
    reply["volume"] = DescribeVolume(stats.volume, stats.volumeStats);
    reply["shadows"] = DescribeShadows(stats.shadows, stats.shadowStats);
    Json targets = Json::array();
    for (const HairBufferUse& target : stats.targets) targets.push_back({ { "name", target.name }, { "bytes", target.rowBytes } });
    reply["targets"] = std::move(targets);
    reply["debug_view"] = DebugViewText(stats.debugView);
    reply["visibility_target"] = { stats.visibilityWidth, stats.visibilityHeight };
    reply["raster_active"] = stats.rasterCulled ? "culled" : "direct";
    reply["raster_width_pixels"] = stats.rasterWidthPixels;
    reply["capture"] = DescribeCapture(stats.debugCapture);
    reply["probe"] = DescribeCapture(stats.probe); // its width is the rows written
    reply["dumps"] = { { "pending", stats.dumpsPending }, { "written", stats.dumpsWritten }, { "failed", stats.dumpsFailed } };
    const auto& check = stats.selfCheck;
    reply["self_check"] = {
        { "enabled", check.enabled },
        { "roots_per_instance", check.rootsPerInstance },
        { "completed_checks", check.completedChecks },
        { "frame", check.frame },
        { "instances", check.instances },
        { "skinned_instances", check.skinnedInstances },
        { "stale_instances", check.staleInstances },
        { "roots", check.roots },
        { "previous_roots", check.previousRoots },
        { "position_error", check.positionError },
        { "direction_error", check.directionError },
        { "previous_position_error", check.previousPositionError },
        { "previous_direction_error", check.previousDirectionError },
        { "motion", check.motion },
        { "skinned_motion", check.skinnedMotion },
        { "largest_motion", check.largestMotion },
        { "largest_skinned_motion", check.largestSkinnedMotion },
        { "worst_position_error", check.worstPositionError },
        { "worst_direction_error", check.worstDirectionError },
        { "total_stale_instances", check.totalStaleInstances },
    };
    reply["sim"] = DescribeSim(stats.sim);
    Json instances = Json::array();
    for (const auto& instance : stats.instanceInfo) {
        instances.push_back({
            { "instance", instance.id },
            { "asset", instance.asset },
            { "entity", instance.entity },
            { "bone", instance.bone },
            { "state", StateName(instance.state) },
            { "mode", ModeName(instance.mode) },
            { "color", { instance.material.baseColor.x, instance.material.baseColor.y, instance.material.baseColor.z } },
            { "roughness", instance.material.roughness },
            { "material", DescribeMaterial(instance.material) },
            { "physical", DescribePhysical(instance.physical) },
            { "solver", SolverName(static_cast<std::uint32_t>(instance.solver)) }, // step S17b: what it asks for
            { "active", instance.active },
            { "strands", instance.strands },
            { "guide_rows", instance.guideRows },
            // Its first row of guide state while it holds rows; -1 while it has none.
            { "guide_row_base", instance.guideRowBase == HAIR_INVALID_INDEX ? -1 : static_cast<std::int64_t>(instance.guideRowBase) },
            // Its density volume in the last frame: voxels along each side (zeros: none) and a voxel's size, metres.
            { "volume_resolution", instance.volumeResolution },
            { "volume_voxel_size", instance.volumeVoxelSize },
            { "error", instance.error },
        });
    }
    reply["instance_list"] = std::move(instances);
    return reply;
}

} // namespace

void RegisterHairCommands(br::diagnostics::ControlCommandRegistry& commands, std::shared_ptr<HairRuntime> runtime)
{
    commands.Register("hair.load", [runtime](const br::diagnostics::ControlRequest& request) {
        const Json& args = request.args;
        HairGroomRequest groom;
        groom.path = args.value("path", std::string());
        const auto procedural = args.find("procedural");
        if (groom.path.empty() == (procedural == args.end())) {
            throw std::runtime_error("hair.load takes either path or procedural");
        }
        if (procedural != args.end()) {
            groom.procedural = ReadProcedural(*procedural);
            const std::string style = procedural->value("style", std::string("straight"));
            groom.proceduralShape = style == "ponytail" ? ProceduralGroomShape::Ponytail : style == "braid" ? ProceduralGroomShape::Braid
                                                                                                       : ProceduralGroomShape::SphereCap;
        }
        // Step S7: the rig (GroomRig.h), an object or its JSON text; without it a .hair or .abc file's sidecar is read.
        if (const auto rig = args.find("rig"); rig != args.end()) groom.rig = rig->is_string() ? rig->get<std::string>() : rig->dump();
        groom.unitScale = args.value("unit_scale", 0.0f);
        // How the groom is built (GroomBuildSettings); a .groom file is loaded as it was built.
        groom.build.maxGuideCount = args.value("max_guides", groom.build.maxGuideCount);
        groom.build.maxVertexLevel = args.value("max_vertex_level", groom.build.maxVertexLevel);
        // Step S4f: the guides' own geometry (GroomBuildSettings), the guide set's size and binding.
        groom.build.guideSegmentsPerTurn = args.value("guide_segments_per_turn", groom.build.guideSegmentsPerTurn);
        groom.build.guideMinSegments = args.value("guide_min_segments", groom.build.guideMinSegments);
        groom.build.guideSmoothing = args.value("guide_smoothing", groom.build.guideSmoothing);
        groom.build.guideSelectShapeWeight = args.value("guide_select_shape", groom.build.guideSelectShapeWeight);
        groom.build.guideBindShapeWeight = args.value("guide_bind_shape", groom.build.guideBindShapeWeight);
        groom.build.minVertexLevel = (std::min)(args.value("min_vertex_level", groom.build.minVertexLevel), groom.build.maxVertexLevel);
        groom.offset = ReadFloat3(args, "offset", groom.offset);
        groom.yawDegrees = args.value("yaw_degrees", 0.0f);
        // Local stiffening (step S4a): the safety factor (0: none) and the metres a groom-space unit is.
        groom.rodStiffen = (std::max)(args.value("rod_stiffen", 0.0f), 0.0f);
        groom.rodStiffenScale = args.value("rod_stiffen_scale", 1.0f);
        // Step S4e: rod_rest "walk" keeps the plain sag-free walk instead of the default inverse stiffened to its bounds.
        groom.rodRestWalk = args.value("rod_rest", std::string("inverse")) == "walk";
        groom.solver = ReadInstanceSolver(args, "hair.load"); // step S17b: its instances' solver
        // The rest-state inverse (step S4b): {colliders: [{a, b, radius} or {center, radius}] in groom space, scale (metres a
        // groom-space unit), margin, contact_distance (metres), max_shift, max_twist, iterations, stability: true or
        // {substep_seconds, release_seconds, perturb_seconds, kick, drift_tolerance, speed_tolerance, rounds, max_factor,
        // stick}}.
        if (const auto inverse = args.find("rod_inverse"); inverse != args.end() && inverse->is_object()) {
            groom.rodInverse = true;
            RodInverseSettings& s = groom.rodInverseSettings;
            s.metresPerUnit = inverse->value("scale", s.metresPerUnit);
            s.margin = inverse->value("margin", s.margin);
            s.contactDistance = inverse->value("contact_distance", s.contactDistance);
            s.maxShift = inverse->value("max_shift", s.maxShift);
            s.maxTwist = inverse->value("max_twist", s.maxTwist);
            s.iterations = inverse->value("iterations", s.iterations);
            s.stiffenToBounds = inverse->value("stiffen_to_bounds", s.stiffenToBounds);
            if (const auto colliders = inverse->find("colliders"); colliders != inverse->end() && colliders->is_array()) {
                for (const Json& c : *colliders) {
                    RodCollider collider;
                    if (c.contains("center")) collider.a = collider.b = ReadFloat3(c, "center", Float3{});
                    else {
                        collider.a = ReadFloat3(c, "a", Float3{});
                        collider.b = ReadFloat3(c, "b", collider.a);
                    }
                    collider.radius = c.value("radius", 0.0f);
                    groom.rodInverseColliders.push_back(collider);
                }
            }
            if (const auto stability = inverse->find("stability"); stability != inverse->end() && (stability->is_object() || (stability->is_boolean() && stability->get<bool>()))) {
                RodStabilitySettings t;
                t.metresPerUnit = s.metresPerUnit;
                t.margin = s.margin;
                if (stability->is_object()) {
                    t.substepSeconds = stability->value("substep_seconds", t.substepSeconds);
                    t.releaseSeconds = stability->value("release_seconds", t.releaseSeconds);
                    t.perturbSeconds = stability->value("perturb_seconds", t.perturbSeconds);
                    t.kick = stability->value("kick", t.kick);
                    t.driftTolerance = stability->value("drift_tolerance", t.driftTolerance);
                    t.speedTolerance = stability->value("speed_tolerance", t.speedTolerance);
                    t.rounds = stability->value("rounds", t.rounds);
                    t.maxFactor = stability->value("max_factor", t.maxFactor);
                    t.stick = stability->value("stick", t.stick);
                }
                groom.rodStability = t;
            }
        }
        // Step S6: variation (GroomVariation.h) of a built groom, before its rest state: true for the preset, or an object
        // {preset, seed, radius, modulus, friction, curl_amplitude, curl_phase (sigmas; radians for the phase),
        // correlation_length (metres), clump_share, bound}. Lengths in metres through rod_stiffen_scale (metres a unit).
        if (const auto variation = args.find("variation"); variation != args.end()) {
            GroomVariationSettings& v = groom.build.variation;
            if (variation->is_boolean()) {
                if (variation->get<bool>()) v = PresetGroomVariation();
            } else if (variation->is_object()) {
                if (variation->value("preset", false)) v = PresetGroomVariation();
                v.seed = variation->value("seed", v.seed);
                v.radius = (std::max)(variation->value("radius", v.radius), 0.0f);
                v.modulus = (std::max)(variation->value("modulus", v.modulus), 0.0f);
                v.friction = (std::max)(variation->value("friction", v.friction), 0.0f);
                v.curlAmplitude = (std::max)(variation->value("curl_amplitude", v.curlAmplitude), 0.0f);
                v.curlPhase = (std::max)(variation->value("curl_phase", v.curlPhase), 0.0f);
                v.correlationLength = (std::max)(variation->value("correlation_length", v.correlationLength), 1.0e-4f);
                v.clumpShare = std::clamp(variation->value("clump_share", v.clumpShare), 0.0f, 1.0f);
                v.bound = (std::max)(variation->value("bound", v.bound), 0.0f);
            } else {
                throw std::runtime_error("hair.load variation is true, false or an object");
            }
            v.metresPerUnit = groom.rodStiffenScale;
        }
        // The guides' physical material: the defaults with the fields given. Without `physical` a built groom takes the
        // defaults and a .groom file keeps its own; with it, a .groom file's is replaced too.
        if (args.contains("physical")) {
            GroomPhysicalMaterial physical;
            ReadPhysical(args, physical);
            groom.material = physical;
        }
        if (const auto upAxis = args.find("up_axis"); upAxis != args.end()) {
            const std::string axis = upAxis->get<std::string>();
            if (axis != "y" && axis != "z") throw std::runtime_error("up_axis must be y or z");
            groom.zUp = axis == "z";
        }
        // Step S8a: scalp {source, center, shell, fit, bind}: the collision proxy of a model loaded from `source`
        // (hair.mesh_proxy before its load) as the groom's scalp mesh, in the groom's space; rod_inverse {mesh: true} adds it
        // to the rest-state inverse's colliders.
        if (const auto scalp = args.find("scalp"); scalp != args.end() && scalp->is_object()) {
            groom.scalpSource = scalp->value("source", std::string());
            groom.scalpCenter = ReadFloat3(*scalp, "center", Float3{});
            groom.scalpShell = (std::max)(scalp->value("shell", 0.0f), 0.0f);
            groom.scalpFit = scalp->value("fit", true);
            groom.scalpBind = scalp->value("bind", true);
            if (groom.scalpSource.empty()) throw std::runtime_error("hair.load scalp needs source");
        }
        if (const auto inverse = args.find("rod_inverse"); inverse != args.end() && inverse->is_object()) {
            groom.rodInverseMesh = inverse->value("mesh", false);
        }
        std::string error;
        const auto asset = runtime->LoadGroom(groom, error);
        if (!asset) throw std::runtime_error(error);
        const RodStiffeningStats stiffening = runtime->AssetRodStiffening(*asset);
        const std::array<std::uint32_t, 3> rig = runtime->AssetRig(*asset);
        Json reply{ { "asset", *asset }, { "physical", DescribePhysical(runtime->AssetPhysicalMaterial(*asset)) },
            { "stiffening", { { "rows", stiffening.rows }, { "stiffened_rows", stiffening.stiffenedRows }, { "largest", stiffening.largest } } },
            { "ties", rig[0] }, { "bundles", rig[1] }, { "guides", rig[2] } };
        {
            // Step S10a: the drag's exposure measured from the fibre spacing (GroomDragExposure).
            const GroomExposure e = runtime->AssetExposure(*asset);
            reply["exposure"] = { { "mean", e.mean }, { "silhouette_p10", e.silhouetteP10 }, { "silhouette_p50", e.silhouetteP50 },
                { "silhouette_p90", e.silhouetteP90 }, { "fibres_p10", e.countP10 }, { "fibres_p50", e.countP50 }, { "fibres_p90", e.countP90 },
                { "fibres_max", e.countMax }, { "samples", e.samples }, { "seconds", e.seconds } };
        }
        if (!groom.scalpSource.empty()) {
            const std::array<float, 3> scalp = runtime->AssetScalpFit(*asset);
            reply["scalp"] = { { "fitted_strands", static_cast<std::uint32_t>(scalp[0]) }, { "largest_move", scalp[1] }, { "bound", scalp[2] != 0.0f } };
        }
        {
            const HairRuntime::AssetVariationInfo info = runtime->AssetVariation(*asset);
            const GroomVariationSettings& v = groom.build.variation;
            char checksum[24];
            std::snprintf(checksum, sizeof(checksum), "%016llx", static_cast<unsigned long long>(info.checksum));
            const auto five = [](const float* f) { return Json::array({ f[0], f[1], f[2], f[3], f[4] }); };
            reply["variation"] = { { "seed", v.seed }, { "radius", v.radius }, { "modulus", v.modulus }, { "friction", v.friction },
                { "curl_amplitude", v.curlAmplitude }, { "curl_phase", v.curlPhase }, { "correlation_length", v.correlationLength },
                { "clump_share", v.clumpShare }, { "bound", v.bound }, { "guides", info.stats.guides },
                { "stiffness_min_p5_p50_p95_max", five(info.stats.stiffness) }, { "friction_min_p5_p50_p95_max", five(info.stats.friction) },
                { "mass_min_p5_p50_p95_max", five(info.stats.mass) }, { "checksum", checksum } };
        }
        {
            const FastRestApplyStats f = runtime->AssetFastRest(*asset); // step S17e
            reply["fast_rest"] = { { "guides", f.guides }, { "rows", f.rows }, { "stiffened_rows", f.stiffenedRows }, { "largest_factor", f.largestFactor },
                { "largest_shift", f.largestShift }, { "force_residual_max", f.forceResidualMax }, { "seconds", f.seconds } };
        }
        if (const auto inverse = runtime->AssetRodInverse(*asset)) {
            const RodInverseApplyStats& s = *inverse;
            reply["rod_inverse"] = { { "guides", s.guides }, { "contact_points", s.contactPoints }, { "bounded_guides", s.boundedGuides },
                { "iterations_mean", s.iterationsMean }, { "iterations_max", s.iterationsMax }, { "force_residual_max", s.forceResidualMax },
                { "torque_residual_max", s.torqueResidualMax }, { "prestress_share_mean", s.prestressShareMean }, { "contact_share_mean", s.contactShareMean },
                { "largest_shift", s.largestShift }, { "inverse_seconds", s.inverseSeconds }, { "bound_stiffened_rows", s.boundStiffenedRows },
                { "bound_largest_factor", s.boundLargestFactor }, { "checked", s.checked }, { "unstable", s.unstable },
                { "stiffened_guides", s.stiffenedGuides }, { "stiffened_rows", s.stiffenedRows }, { "rows", s.rows }, { "largest_factor", s.largestFactor },
                { "release_drift_median", s.releaseDriftMedian }, { "release_drift_p95", s.releaseDriftP95 }, { "release_drift_max", s.releaseDriftMax },
                { "perturbed_drift_median", s.perturbedDriftMedian }, { "perturbed_drift_p95", s.perturbedDriftP95 },
                { "perturbed_drift_max", s.perturbedDriftMax }, { "stability_seconds", s.stabilitySeconds } };
        }
        return reply;
    });
    // Step S7: hair.tie {instance, tie, release: true|false}: releases one of an instance's ties (or ties it again).
    commands.Register("hair.tie", [runtime](const br::diagnostics::ControlRequest& request) {
        const Json& args = request.args;
        std::string error;
        const auto released = runtime->SetTieReleased(args.value("instance", 0u), args.value("tie", 0u), args.value("release", true), error);
        if (!released) throw std::runtime_error(error);
        return Json{ { "released", *released } };
    });
    // Step S11e: hair.cover {instance, entity, center, radii | radius, axis, rim, top, margin, shell, reach, blend_seconds, release_seconds,
    // cull}: covers an instance with the collider of its list on `entity` (a helmet's or a hat's mesh field; docs/hair.md, "Covering hair
    // (helmets, hats)"); {instance, release: true} starts the release; {instance} alone returns the status.
    commands.Register("hair.cover", [runtime](const br::diagnostics::ControlRequest& request) {
        const Json& args = request.args;
        const auto instance = args.find("instance");
        if (instance == args.end() || !instance->is_number_unsigned()) throw std::runtime_error("hair.cover needs instance");
        const std::uint32_t index = instance->get<std::uint32_t>();
        const bool release = args.value("release", false);
        if (release || args.contains("entity")) {
            HairCoverRequest cover;
            cover.entity = args.value("entity", std::string());
            cover.center = ReadFloat3(args, "center", cover.center);
            const float radius = args.value("radius", 0.0f);
            cover.radii = ReadFloat3(args, "radii", Float3{ radius, radius, radius });
            cover.axis = ReadFloat3(args, "axis", cover.axis);
            cover.rim = args.value("rim", cover.rim);
            cover.top = args.value("top", cover.top);
            cover.margin = args.value("margin", cover.margin);
            cover.shell = args.value("shell", cover.shell);
            cover.reach = args.value("reach", cover.reach);
            cover.blendSeconds = args.value("blend_seconds", cover.blendSeconds);
            cover.releaseSeconds = args.value("release_seconds", cover.releaseSeconds);
            cover.cull = args.value("cull", cover.cull);
            std::string error;
            if (!runtime->SetCover(index, cover, release, error)) throw std::runtime_error(error);
        }
        const auto status = runtime->CoverStatus(index);
        if (!status) throw std::runtime_error("no hair instance " + std::to_string(index));
        return Json{ { "instance", index }, { "phase", status->phase }, { "entity", status->entity }, { "seconds", status->seconds },
            { "share", status->share }, { "slot", status->slot }, { "pin_rows", status->pinRows } };
    });
    commands.Register("hair.attach", [runtime](const br::diagnostics::ControlRequest& request) {
        const Json& args = request.args;
        const auto asset = args.find("asset");
        if (asset == args.end() || !asset->is_number_unsigned()) throw std::runtime_error("hair.attach needs asset");
        HairMaterial material;
        ReadMaterial(args, material);
        std::string error;
        const auto solver = ReadInstanceSolver(args, "hair.attach"); // step S17b
        const auto instance = runtime->AttachGroom(asset->get<std::uint32_t>(), args.value("entity", std::string()),
            args.value("bone", std::string()), material, error);
        if (!instance) throw std::runtime_error(error);
        if (solver && !runtime->SetInstanceSolver(*instance, *solver, error)) throw std::runtime_error(error);
        std::string asked = "rod";
        for (const auto& info : runtime->Stats().instanceInfo) {
            if (info.id == *instance) asked = SolverName(static_cast<std::uint32_t>(info.solver));
        }
        return Json{ { "instance", *instance }, { "solver", asked } };
    });
    // Only the fields given change.
    commands.Register("hair.material", [runtime](const br::diagnostics::ControlRequest& request) {
        const Json& args = request.args;
        const auto instance = args.find("instance");
        if (instance == args.end() || !instance->is_number_unsigned()) throw std::runtime_error("hair.material needs instance");
        const std::uint32_t id = instance->get<std::uint32_t>();
        HairMaterial material;
        GroomPhysicalMaterial physical;
        HairSolver solver = HairSolver::Rod;
        bool found = false;
        for (const auto& info : runtime->Stats().instanceInfo) {
            if (info.id != id) continue;
            material = info.material;
            physical = info.physical;
            solver = info.solver;
            found = true;
        }
        if (!found) throw std::runtime_error("no hair instance " + std::to_string(id));
        ReadMaterial(args, material);
        ReadPhysical(args, physical);
        solver = ReadInstanceSolver(args, "hair.material").value_or(solver); // step S17b
        std::string error;
        if (!runtime->SetInstanceMaterial(id, material, error) || !runtime->SetInstancePhysicalMaterial(id, physical, error) ||
            !runtime->SetInstanceSolver(id, solver, error)) {
            throw std::runtime_error(error);
        }
        return Json{ { "instance", id }, { "material", DescribeMaterial(material) }, { "physical", DescribePhysical(physical) },
            { "solver", SolverName(static_cast<std::uint32_t>(solver)) } };
    });
    commands.Register("hair.clear", [runtime](const br::diagnostics::ControlRequest&) {
        runtime->Clear();
        return Json::object();
    });
    commands.Register("hair.selfcheck", [runtime](const br::diagnostics::ControlRequest& request) {
        const bool enabled = request.args.value("enabled", true);
        runtime->SetSelfCheck(enabled, request.args.value("roots", 8u));
        return Json{ { "enabled", enabled } };
    });
    commands.Register("hair.stats", [runtime](const br::diagnostics::ControlRequest& request) {
        if (const auto continuous = request.args.find("continuous"); continuous != request.args.end()) {
            runtime->SetContinuousCounters(continuous->get<bool>());
        }
        return DescribeStats(runtime->Stats());
    });
    // Only the fields given change.
    commands.Register("hair.lod", [runtime](const br::diagnostics::ControlRequest& request) {
        const Json& args = request.args;
        HairLodSettings lod = runtime->LodSettings();
        lod.errorPixels = args.value("error_pixels", lod.errorPixels);
        lod.maxWidthScale = args.value("max_width_scale", lod.maxWidthScale);
        lod.minDetail = args.value("min_detail", lod.minDetail);
        lod.forceDetail = args.value("force_detail", lod.forceDetail);
        lod.segmentPixels = args.value("segment_pixels", lod.segmentPixels);
        lod.freeze = args.value("freeze", lod.freeze);
        lod.accumulateCoverage = args.value("coverage_accumulate", lod.accumulateCoverage);
        lod.detailExponent = args.value("detail_exponent", lod.detailExponent);
        if (const auto coverage = args.find("coverage"); coverage != args.end()) {
            // A mode's name, or true and false for the default mode and off.
            const std::string name = coverage->is_boolean() ? (coverage->get<bool>() ? "white" : "off") : coverage->get<std::string>();
            const auto found = std::ranges::find_if(kCoverageModes, [&](const CoverageModeName& entry) { return name == entry.name; });
            if (found == std::end(kCoverageModes)) {
                throw std::runtime_error("unknown hair coverage mode " + name + ": expected off, white or interleaved");
            }
            lod.coverage = found->mode;
        }
        runtime->SetLodSettings(lod);
        return DescribeLod(runtime->LodSettings());
    });
    commands.Register("hair.debug", [runtime](const br::diagnostics::ControlRequest& request) {
        const std::string name = request.args.value("view", std::string("cluster"));
        // Step S4f: the guide view's metric (speed, strain, contact, substeps: live; file: metric_file's column), its scale
        // (the value drawn red), and a per-guide file of HairGroomCheck's (a CSV with a rank column) for an asset.
        HairGuideDebugSettings guide = runtime->GuideDebug();
        if (const auto metric = request.args.find("metric"); metric != request.args.end()) {
            const std::string m = metric->get<std::string>();
            const std::pair<const char*, std::uint32_t> metrics[] = { { "speed", HAIR_GUIDE_METRIC_SPEED }, { "strain", HAIR_GUIDE_METRIC_STRAIN },
                { "contact", HAIR_GUIDE_METRIC_CONTACT }, { "substeps", HAIR_GUIDE_METRIC_SUBSTEPS }, { "file", HAIR_GUIDE_METRIC_FILE } };
            const auto found = std::ranges::find_if(metrics, [&](const auto& entry) { return m == entry.first; });
            if (found == std::end(metrics)) throw std::runtime_error("unknown guide metric " + m + ": expected speed, strain, contact, substeps or file");
            guide.metric = found->second;
        }
        guide.scale = request.args.value("scale", guide.scale);
        Json loaded = nullptr;
        if (const auto file = request.args.find("metric_file"); file != request.args.end()) {
            const std::string path = file->get<std::string>();
            const std::string column = request.args.value("column", std::string("rest_speed_max"));
            const std::uint32_t asset = request.args.value("asset", 0u);
            std::ifstream in(path);
            if (!in) throw std::runtime_error("cannot read " + path);
            std::string line;
            std::getline(in, line);
            const auto split = [](const std::string& text) {
                std::vector<std::string> cells;
                std::size_t start = 0;
                for (std::size_t comma; (comma = text.find(',', start)) != std::string::npos; start = comma + 1) cells.push_back(text.substr(start, comma - start));
                cells.push_back(text.substr(start));
                return cells;
            };
            const std::vector<std::string> header = split(line);
            const auto at = std::ranges::find(header, column);
            const auto rankAt = std::ranges::find(header, std::string("rank"));
            if (at == header.end() || rankAt == header.end()) throw std::runtime_error(path + " has no rank or " + column + " column");
            std::vector<float> values;
            while (std::getline(in, line)) {
                const std::vector<std::string> cells = split(line);
                const auto rank = static_cast<std::size_t>(std::atof(cells[static_cast<std::size_t>(rankAt - header.begin())].c_str()));
                if (values.size() <= rank) values.resize(rank + 1u, 0.0f);
                values[rank] = static_cast<float>(std::atof(cells[static_cast<std::size_t>(at - header.begin())].c_str()));
            }
            std::string error;
            if (!runtime->SetGuideMetric(asset, std::move(values), error)) throw std::runtime_error(error);
            loaded = Json{ { "path", path }, { "column", column }, { "asset", asset } };
            if (request.args.find("metric") == request.args.end()) guide.metric = HAIR_GUIDE_METRIC_FILE;
        }
        runtime->SetGuideDebug(guide);
        for (const auto& entry : kDebugViews) {
            if (name == entry.name) {
                runtime->SetDebugView(entry.view);
                const char* metricNames[] = { "speed", "strain", "contact", "substeps", "file" };
                Json reply{ { "view", entry.name } };
                if (entry.view == HairDebugView::Guides) {
                    reply["metric"] = metricNames[runtime->GuideDebug().metric];
                    reply["scale"] = runtime->GuideDebug().scale;
                    if (!loaded.is_null()) reply["metric_file"] = loaded;
                }
                return reply;
            }
        }
        throw std::runtime_error("unknown hair debug view " + name +
            ": expected off, cluster, detail, strand, rank, vertex_level, coverage, layers, alpha, reactive, lobe_r, lobe_tt, "
            "lobe_trt, environment, direct, density, transmittance, fibre_count, scatter_global, scatter_local, vertex_density or guides");
    });
    // The density volumes. Only the fields given change.
    commands.Register("hair.volume", [runtime](const br::diagnostics::ControlRequest& request) {
        const Json& args = request.args;
        HairVolumeSettings volume = runtime->VolumeSettings();
        volume.enabled = args.value("enabled", volume.enabled);
        volume.dualScattering = args.value("dual_scattering", volume.dualScattering);
        volume.voxelPixels = args.value("voxel_pixels", volume.voxelPixels);
        volume.maxResolution = args.value("max_resolution", volume.maxResolution);
        volume.voxelBudget = args.value("voxel_budget", volume.voxelBudget);
        volume.steps = args.value("steps", volume.steps);
        volume.environmentSteps = args.value("environment_steps", volume.environmentSteps);
        volume.bias = args.value("bias", volume.bias);
        volume.densityFactor = args.value("density_factor", volume.densityFactor);
        volume.margin = args.value("margin", volume.margin);
        volume.scalpDepth = args.value("scalp_depth", volume.scalpDepth);
        if (const auto splat = args.find("splat"); splat != args.end()) {
            const std::string name = splat->get<std::string>();
            if (name != "trilinear" && name != "nearest") throw std::runtime_error("unknown hair volume splat " + name + ": expected trilinear or nearest");
            volume.trilinear = name == "trilinear";
        }
        if (const auto jitter = args.find("jitter"); jitter != args.end()) {
            const std::string name = jitter->get<std::string>();
            if (name != "vertex" && name != "frame") throw std::runtime_error("unknown hair volume jitter " + name + ": expected vertex or frame");
            volume.jitterPerFrame = name == "frame";
        }
        runtime->SetVolumeSettings(volume);
        return DescribeVolume(runtime->VolumeSettings(), runtime->Stats().volumeStats);
    });
    // Shadow casting. Only the fields given change.
    commands.Register("hair.shadows", [runtime](const br::diagnostics::ControlRequest& request) {
        const Json& args = request.args;
        HairShadowSettings shadows = runtime->ShadowSettings();
        shadows.enabled = args.value("enabled", shadows.enabled);
        shadows.detailScale = args.value("detail_scale", shadows.detailScale);
        shadows.forceDetail = args.value("force_detail", shadows.forceDetail);
        shadows.receiverBias = args.value("receiver_bias", shadows.receiverBias);
        shadows.dynamicRadius = args.value("dynamic_radius", shadows.dynamicRadius);
        if (const auto coverage = args.find("coverage"); coverage != args.end()) {
            const std::string name = coverage->get<std::string>();
            if (name == "temporal") shadows.coverage = HairShadowCoverage::Temporal;
            else if (name == "fixed") shadows.coverage = HairShadowCoverage::Fixed;
            else if (name == "opaque") shadows.coverage = HairShadowCoverage::Opaque;
            else throw std::runtime_error("unknown hair shadow coverage " + name + ": expected temporal, fixed or opaque");
        }
        runtime->SetShadowSettings(shadows);
        return DescribeShadows(runtime->ShadowSettings(), runtime->Stats().shadowStats);
    });
    // Only the fields given change.
    commands.Register("hair.render", [runtime](const br::diagnostics::ControlRequest& request) {
        const Json& args = request.args;
        HairRenderSettings render = runtime->RenderSettings();
        if (const auto path = args.find("path"); path != args.end()) {
            const std::string name = path->get<std::string>();
            if (name != "surface" && name != "layered") throw std::runtime_error("unknown hair render path " + name + ": expected surface or layered");
            render.path = name == "layered" ? HairRenderPath::Layered : HairRenderPath::Surface;
        }
        if (const auto lights = args.find("lights"); lights != args.end()) {
            const std::string name = lights->get<std::string>();
            if (name != "list" && name != "grid") throw std::runtime_error("unknown hair light lookup " + name + ": expected list or grid");
            render.lights = name == "grid" ? HairLightLookup::Grid : HairLightLookup::List;
        }
        render.depthAlpha = args.value("depth_alpha", render.depthAlpha);
        render.coverageSaturation = args.value("coverage_saturation", render.coverageSaturation);
        render.reactiveMask = args.value("reactive", render.reactiveMask);
        render.reactiveStrength = args.value("reactive_strength", render.reactiveStrength);
        render.reactivePixels = args.value("reactive_pixels", render.reactivePixels);
        render.ambient = args.value("ambient", render.ambient);
        if (const auto raster = args.find("raster"); raster != args.end()) {
            const std::string name = raster->get<std::string>();
            if (name != "direct" && name != "culled" && name != "auto") throw std::runtime_error("unknown hair rasterizer " + name + ": expected auto, direct or culled");
            render.raster = name == "culled" ? HairRasterMode::Culled : name == "auto" ? HairRasterMode::Auto : HairRasterMode::Direct;
        }
        if (const auto firstPass = args.find("first_pass"); firstPass != args.end()) {
            const std::string name = firstPass->get<std::string>();
            if (name == "all") render.firstPass = HairFirstPass::All;
            else if (name == "previous") render.firstPass = HairFirstPass::Previous;
            else if (name == "prefix") render.firstPass = HairFirstPass::Prefix;
            else if (name == "both") render.firstPass = HairFirstPass::Both;
            else throw std::runtime_error("unknown hair first pass " + name + ": expected all, previous, prefix or both");
        }
        render.opaqueCoverage = args.value("opaque_coverage", render.opaqueCoverage);
        render.occludeOpaque = args.value("occlude_opaque", render.occludeOpaque);
        render.occludeSaturated = args.value("occlude_saturated", render.occludeSaturated);
        render.saturation = args.value("saturation", render.saturation);
        render.autoWidthPixels = args.value("auto_width_pixels", render.autoWidthPixels);
        render.rasterProfile = args.value("raster_profile", render.rasterProfile);
        render.latePass = args.value("late_pass", render.latePass);
        render.hintDecay = args.value("hint_decay", render.hintDecay);
        render.hiddenDetail = args.value("hidden_detail", render.hiddenDetail);
        render.detailRateUp = args.value("detail_rate_up", render.detailRateUp);
        render.detailRateDown = args.value("detail_rate_down", render.detailRateDown);
        runtime->SetRenderSettings(render);
        return DescribeRender(runtime->RenderSettings());
    });
    // Only the fields given change. `reset` puts every guide back on its rest pose.
    commands.Register("hair.sim", [runtime](const br::diagnostics::ControlRequest& request) {
        const Json& args = request.args;
        HairSimSettings sim = runtime->SimSettings();
        sim.enabled = args.value("enabled", sim.enabled);
        if (args.contains("solver")) {
            const std::string solver = args.value("solver", std::string());
            if (solver == "fast" || solver == "current") sim.solver = HairSolver::Fast; // (step S17c: "current", its name before)
            else if (solver == "rod") sim.solver = HairSolver::Rod;
            else if (solver == "cosserat") sim.solver = HairSolver::Cosserat;
            else throw std::invalid_argument("hair.sim: unknown solver '" + solver + "': expected fast, rod or cosserat");
        }
        sim.gravity = ReadFloat3(args, "gravity", sim.gravity);
        sim.damping = args.value("damping", sim.damping);
        sim.stretchCompliance = args.value("stretch_compliance", sim.stretchCompliance);
        sim.bendCompliance = args.value("bend_compliance", sim.bendCompliance);
        sim.shapeCompliance = args.value("shape_compliance", sim.shapeCompliance);
        sim.stepSeconds = args.value("step_seconds", sim.stepSeconds);
        sim.substeps = args.value("substeps", sim.substeps);
        sim.maxStepsPerFrame = args.value("max_steps", sim.maxStepsPerFrame);
        sim.wind = ReadFloat3(args, "wind", sim.wind);
        sim.gustAmplitude = args.value("gust_amplitude", sim.gustAmplitude);
        if (args.contains("wind_source")) {
            const std::string source = args.value("wind_source", std::string());
            if (source == "procedural") sim.windSource = HairWindSource::Procedural;
            else if (source == "hair") sim.windSource = HairWindSource::Hair;
            else throw std::invalid_argument("hair.sim: unknown wind_source '" + source + "': expected procedural or hair");
        }
        sim.proceduralWindSpeed = args.value("procedural_wind_speed", sim.proceduralWindSpeed);
        if (args.contains("medium")) ReadMedium(args["medium"], sim);
        sim.gustFrequency = args.value("gust_frequency", sim.gustFrequency);
        sim.friction = args.value("friction", sim.friction);
        sim.collisionMargin = args.value("collision_margin", sim.collisionMargin);
        sim.teleportDistance = args.value("teleport_distance", sim.teleportDistance);
        sim.frameSeconds = args.value("frame_seconds", sim.frameSeconds);
        sim.followPublication = args.value("follow_publication", sim.followPublication);
        sim.lodFullCoverage = args.value("lod_full_coverage", sim.lodFullCoverage);
        sim.lodLevel0Coverage = args.value("lod_level0_coverage", sim.lodLevel0Coverage);
        sim.lodOffCoverage = args.value("lod_off_coverage", sim.lodOffCoverage);
        sim.lodRate = args.value("lod_rate", sim.lodRate);
        sim.lodForceLevel = args.value("lod_force_level", sim.lodForceLevel);
        sim.lodPointBudget = args.value("lod_point_budget", sim.lodPointBudget);
        sim.promoteSeconds = args.value("promote_seconds", sim.promoteSeconds);
        sim.demoteSeconds = args.value("demote_seconds", sim.demoteSeconds);
        sim.lodViewGraceSeconds = args.value("lod_view_grace_seconds", sim.lodViewGraceSeconds);
        sim.lodSettleSeconds = args.value("lod_settle_seconds", sim.lodSettleSeconds);
        sim.guidePointBudget = args.value("guide_point_budget", sim.guidePointBudget);
        sim.guideKeepSeconds = args.value("guide_keep_seconds", sim.guideKeepSeconds);
        for (const char* retired : { "sagfree_bend_compliance", "sagfree_shape_compliance", "rod_twist_ratio" }) {
            // The twist ratio is each groom's now (its physical material's shear_ratio); the sagfree solver is gone.
            if (args.contains(retired)) throw std::invalid_argument(std::string("hair.sim: ") + retired + " is gone: see hair.material {physical}");
        }
        sim.rodBendCompliance = args.value("rod_bend_compliance", sim.rodBendCompliance);
        sim.rodShapeCompliance = args.value("rod_shape_compliance", sim.rodShapeCompliance);
        sim.cosseratIterations = args.value("cosserat_iterations", sim.cosseratIterations);
        sim.cosseratStretchRatio = args.value("cosserat_stretch_ratio", sim.cosseratStretchRatio);
        sim.cosseratStretchPasses = args.value("cosserat_stretch_passes", sim.cosseratStretchPasses);
        sim.cosseratSagFree = args.value("cosserat_sag_free", sim.cosseratSagFree);
        sim.cosseratFused = args.value("cosserat_fused", sim.cosseratFused);
        sim.cosseratShapeCompliance = args.value("cosserat_shape_compliance", sim.cosseratShapeCompliance);
        sim.inertiaScale = args.value("inertia_scale", sim.inertiaScale);
        sim.maxSpeed = args.value("max_speed", sim.maxSpeed);
        sim.countTunnels = args.value("count_tunnels", sim.countTunnels);
        sim.rodSagFree = args.value("rod_sag_free", sim.rodSagFree);
        sim.fastSagFree = args.value("fast_sag_free", sim.fastSagFree);
        sim.rodStick = args.value("rod_stick", sim.rodStick);
        sim.rodFrictionSolve = args.value("rod_friction_solve", sim.rodFrictionSolve);
        sim.rodGuarded = args.value("rod_guarded", sim.rodGuarded); // step S10a
        sim.rodFieldFaces = args.value("rod_field_faces", sim.rodFieldFaces); // step S10e
        sim.rodGoalOutside = args.value("rod_goal_outside", sim.rodGoalOutside); // step S12a
        sim.rodSegmentContact = args.value("rod_segment_contact", sim.rodSegmentContact); // step S12c
        sim.rodSegmentContactPost = args.value("rod_segment_contact_post", sim.rodSegmentContactPost);
        sim.rodFrameVelocity = args.value("rod_frame_velocity", sim.rodFrameVelocity);
        sim.rodFramesSettle = args.value("rod_frames_settle", sim.rodFramesSettle); // steps S16b/S16c
        sim.rodStretchSkip = args.value("rod_stretch_skip", sim.rodStretchSkip);
        sim.broadCheck = args.value("broad_check", sim.broadCheck); // step S11b
        if (args.contains("dispatch")) { // step S11c
            const std::string dispatch = args.value("dispatch", std::string("team"));
            sim.dispatch = dispatch == "ranks" ? HairSimDispatch::Ranks : dispatch == "team" ? HairSimDispatch::Team :
                dispatch == "split" ? HairSimDispatch::Split : HairSimDispatch::Inline;
        }
        sim.splitRounds = (std::min)(args.value("split_rounds", sim.splitRounds), 64u); // step S15a
        sim.splitAdaptive = args.value("split_adaptive", sim.splitAdaptive);
        sim.guideContacts = args.value("guide_contacts", sim.guideContacts); // step S10b
        sim.asyncQueue = args.value("async", sim.asyncQueue); // step S14a
        sim.teamCooperative = (std::min)(args.value("team_cooperative", sim.teamCooperative), 64u); // step S12d
        sim.teamSort = args.value("team_sort", sim.teamSort);
        sim.teamCostly = (std::min)(args.value("team_costly", sim.teamCostly), 100u);
        sim.teamParallel = (std::min)(args.value("team_parallel", sim.teamParallel), 3u); // step S13b
        if (const auto order = args.find("team_order"); order != args.end()) { // steps S16c/S16d: true/"on", false/"off", "auto"
            sim.teamOrder = order->is_string() ? (order->get<std::string>() == "auto" ? HairTeamOrder::Auto : order->get<std::string>() == "on" ? HairTeamOrder::On : HairTeamOrder::Off)
                : (order->is_boolean() ? order->get<bool>() : order->is_number() && order->get<double>() != 0.0) ? HairTeamOrder::On : HairTeamOrder::Off;
        }
        sim.teamResidentGroups = args.value("team_resident_groups", sim.teamResidentGroups); // step S16d
        sim.fastLanes = args.value("fast_lanes", sim.fastLanes); // step S17h
        sim.contactRadius = std::clamp(args.value("contact_radius", sim.contactRadius), 0.0f, 10.0f);
        sim.contactCell = std::clamp(args.value("contact_cell", sim.contactCell), 0.002f, 0.1f);
        sim.grid = args.value("grid", sim.grid);
        sim.pgi = args.value("pgi", sim.pgi);
        sim.pgiDrift = args.value("pgi_drift", sim.pgiDrift);
        sim.pgiPenalty = args.value("pgi_penalty", sim.pgiPenalty);
        sim.pgiMargin = args.value("pgi_margin", sim.pgiMargin);
        sim.pgiNearLevels = args.value("pgi_near_levels", sim.pgiNearLevels);
        sim.pgiAlternate = args.value("pgi_alternate", sim.pgiAlternate);
        sim.pgiFast = args.value("pgi_fast", sim.pgiFast);
        if (args.contains("pgi_transfer")) sim.pgiFrames = args.value("pgi_transfer", std::string("joints")) == "frames";
        sim.gridPic = args.value("grid_pic", sim.gridPic);
        sim.gridPicSkipHeld = args.value("grid_pic_skip_held", sim.gridPicSkipHeld);
        sim.gridPressure = args.value("grid_pressure", sim.gridPressure);
        sim.gridThreshold = args.value("grid_threshold", sim.gridThreshold);
        sim.gridVoxel = args.value("grid_voxel", sim.gridVoxel);
        sim.gridMaxResolution = args.value("grid_max_resolution", sim.gridMaxResolution);
        sim.tiers = args.value("tiers", sim.tiers);
        sim.tierNearCoverage = args.value("tier_near_coverage", sim.tierNearCoverage);
        sim.tierFarCoverage = args.value("tier_far_coverage", sim.tierFarCoverage);
        sim.tierFarDistance = args.value("tier_far_distance", sim.tierFarDistance);
        sim.tierHysteresis = args.value("tier_hysteresis", sim.tierHysteresis);
        sim.tierMinSeconds = args.value("tier_min_seconds", sim.tierMinSeconds);
        sim.tierMidGridResolution = args.value("tier_mid_grid_resolution", sim.tierMidGridResolution);
        sim.pgiTierSeconds = args.value("pgi_tier_seconds", sim.pgiTierSeconds);
        sim.tierFarFast = args.value("tier_far_fast", args.value("tier_far_current", sim.tierFarFast)); // (step S17c: and its name before)
        sim.sleepSpeed = args.value("sleep_speed", sim.sleepSpeed);
        sim.sleepSeconds = args.value("sleep_seconds", sim.sleepSeconds);
        runtime->SetSimSettings(sim);
        if (args.value("reset", false)) runtime->ResetSimulation();
        return DescribeSim(runtime->SimStatus());
    });
    // Stage 4 M0: the fluid hair moves through, for every instance ({preset: "air" | "water", density, viscosity, buoyancy,
    // added_mass, drag: "physical" | "rate"}); the reply describes it.
    commands.Register("hair.medium", [runtime](const br::diagnostics::ControlRequest& request) {
        HairSimSettings sim = runtime->SimSettings();
        ReadMedium(request.args, sim);
        runtime->SetSimSettings(sim);
        return DescribeMedium(runtime->SimSettings());
    });
    // The simulation trace: {mode: "guide", instance, rank} follows one guide (instance is its row: its place in
    // hair.stats' instance_list), {mode: "auto", speed} the first guide that ends a frame faster than `speed` m/s,
    // {mode: "off"} stops. Each call empties the trace; read it with hair.dump {buffer: "sim_trace"}.
    commands.Register("hair.trace", [runtime](const br::diagnostics::ControlRequest& request) {
        const Json& args = request.args;
        const std::string mode = args.value("mode", std::string("off"));
        std::uint32_t code = HAIR_SIM_TRACE_MODE_OFF;
        if (mode == "guide") code = HAIR_SIM_TRACE_MODE_GUIDE;
        else if (mode == "auto") code = HAIR_SIM_TRACE_MODE_AUTO;
        else if (mode == "strain") code = HAIR_SIM_TRACE_MODE_STRAIN; // step S4c: "speed" is then a strain (0.5: 50%)
        else if (mode != "off") throw std::invalid_argument("hair.trace: unknown mode '" + mode + "': expected off, guide, auto or strain");
        const std::uint32_t instance = args.value("instance", 0u), rank = args.value("rank", 0u);
        const float speed = args.value("speed", 0.05f);
        runtime->SetSimTrace(code, instance, rank, speed);
        return Json{ { "mode", mode }, { "instance", instance }, { "rank", rank }, { "speed", speed }, { "rows", HAIR_SIM_TRACE_ROWS },
            { "header_rows", HAIR_SIM_TRACE_HEADER_ROWS }, { "point_rows", HAIR_SIM_TRACE_POINT_ROWS } };
    });
    // Simulation LOD, for testing: forces one instance's simulation level; a negative level gives it back to hair.sim.
    commands.Register("hair.simlevel", [runtime](const br::diagnostics::ControlRequest& request) {
        const Json& args = request.args;
        const auto instance = args.find("instance");
        if (instance == args.end() || !instance->is_number_unsigned()) throw std::runtime_error("hair.simlevel needs instance");
        const float level = args.value("level", -1.0f);
        std::string error;
        if (!runtime->SetInstanceSimLevel(instance->get<std::uint32_t>(), level, error)) throw std::runtime_error(error);
        return Json{ { "instance", instance->get<std::uint32_t>() }, { "level", level } };
    });
    // Replaces an instance's colliders: spheres {center, radius} and capsules {a, b, radius}, in the entity's mesh space, or with
    // {body: true} in the mesh space of body_entity, which they then follow; step S11d: or with {entity, bone} in that entity's (and
    // its joint's) mesh space (docs/hair.md, "Colliders"). The reply has its list this frame (its colliders, mesh fields and the
    // scene's near it).
    commands.Register("hair.colliders", [runtime](const br::diagnostics::ControlRequest& request) {
        const Json& args = request.args;
        const auto instance = args.find("instance");
        if (instance == args.end() || !instance->is_number_unsigned()) throw std::runtime_error("hair.colliders needs instance");
        std::vector<HairCollider> colliders;
        if (const auto list = args.find("colliders"); list != args.end()) {
            if (!list->is_array()) throw std::runtime_error("colliders must be an array");
            for (const Json& spec : *list) {
                HairCollider collider;
                collider.a = ReadFloat3(spec, "a", ReadFloat3(spec, "center", collider.a));
                collider.b = ReadFloat3(spec, "b", collider.a);
                collider.radius = spec.value("radius", 0.0f);
                collider.body = spec.value("body", false);
                collider.entity = spec.value("entity", std::string()); // step S11d
                collider.bone = spec.value("bone", collider.bone);
                if (!(collider.radius > 0.0f)) throw std::runtime_error("a collider needs a radius above 0");
                colliders.push_back(collider);
            }
        }
        // body_entity: the scene entity the colliders marked `body` follow (in its mesh space).
        const std::string bodyEntity = args.value("body_entity", std::string());
        std::string error;
        if (!runtime->SetColliders(instance->get<std::uint32_t>(), colliders, bodyEntity, error)) throw std::runtime_error(error);
        const auto status = runtime->CollidersStatus();
        const std::uint32_t index = instance->get<std::uint32_t>();
        return Json{ { "instance", index }, { "colliders", colliders.size() }, { "body_entity", bodyEntity },
            { "list", index < status.listLengths.size() ? status.listLengths[index] : 0u } };
    });
    // Step S8a: hair.mesh_proxy {source, triangles}: meshes imported from now on from a file whose path contains `source` keep a
    // collision proxy of at most `triangles` triangles (default 4096; 0 stops asking) (Extensions/MeshCollisionProxy.h).
    commands.Register("hair.mesh_proxy", [](const br::diagnostics::ControlRequest& request) {
        const Json& args = request.args;
        const std::string source = args.value("source", std::string());
        if (source.empty()) throw std::runtime_error("hair.mesh_proxy needs source");
        const std::uint32_t triangles = args.value("triangles", 4096u);
        br::extensions::RequestMeshCollisionProxies(source, triangles);
        return Json{ { "source", source }, { "triangles", triangles } };
    });
    // Step S8a: hair.mesh_collider {instance, entity, voxel (m), max_resolution, margin (m)}: the instance's mesh collider (an
    // empty entity removes it); with only `instance`, its status. The reply is the collider's status
    // (HairMeshColliderStatus): pending until the entity is found, its proxy read and its field first built.
    commands.Register("hair.mesh_collider", [runtime](const br::diagnostics::ControlRequest& request) {
        const Json& args = request.args;
        const auto instance = args.find("instance");
        if (instance == args.end() || !instance->is_number_unsigned()) throw std::runtime_error("hair.mesh_collider needs instance");
        const std::uint32_t index = instance->get<std::uint32_t>();
        // Step S11d: {instance, status: entity} asks for the status of the instance's field on that entity, changing nothing.
        if (const auto status = args.find("status"); status != args.end() && status->is_string()) {
            const auto found = runtime->MeshColliderStatus(index, status->get<std::string>());
            if (!found) return Json{ { "instance", index }, { "state", "none" } };
            return Json{ { "instance", index }, { "entity", found->entity }, { "state", found->state }, { "error", found->error },
                { "builds", found->builds }, { "cells", found->cells }, { "users", found->users }, { "row", found->row },
                { "voxel", found->voxelMetres }, { "resolution", found->resolution } };
        }
        if (args.contains("entity")) {
            HairMeshColliderRequest collider;
            collider.entity = args.value("entity", std::string());
            collider.voxelMetres = args.value("voxel", collider.voxelMetres);
            collider.maxResolution = args.value("max_resolution", collider.maxResolution);
            collider.marginMetres = args.value("margin", collider.marginMetres);
            collider.closeMetres = args.value("close", collider.closeMetres);
            collider.solve = args.value("solve", collider.solve);
            collider.alwaysBuild = args.value("always_build", collider.alwaysBuild); // for measuring the build's cost
            collider.add = args.value("add", collider.add); // step S11d: keep its other mesh colliders
            std::string error;
            if (!runtime->SetMeshCollider(index, collider, error)) throw std::runtime_error(error);
        }
        const auto status = runtime->MeshColliderStatus(index, args.value("entity", std::string()));
        // (With `entity` the reply is that field's; an empty entity removed them all.)
        if (!status) return Json{ { "instance", index }, { "state", "none" } };
        return Json{ { "instance", index }, { "entity", status->entity }, { "state", status->state }, { "error", status->error },
            { "proxy_triangles", status->proxyTriangles }, { "proxy_vertices", status->proxyVertices },
            { "source_triangles", status->sourceTriangles }, { "boundary_edges", status->boundaryEdges }, { "skinned", status->skinned },
            { "voxel", status->voxelMetres }, { "resolution", status->resolution }, { "builds", status->builds }, { "cells", status->cells },
            { "users", status->users }, { "row", status->row } };
    });
    // Step S11d: hair.scene_colliders {colliders: [{entity, bone, center | a, b, radius} | {entity, field: {voxel, max_resolution,
    // margin, close, solve}}]}: replaces the scene's colliders (those of no instance; docs/hair.md, "Colliders"). Every instance whose
    // reach one comes within takes it into its list each frame. Without `colliders`, the status: rows, entities, fields, list
    // lengths.
    commands.Register("hair.scene_colliders", [runtime](const br::diagnostics::ControlRequest& request) {
        const Json& args = request.args;
        if (const auto list = args.find("colliders"); list != args.end()) {
            if (!list->is_array()) throw std::runtime_error("colliders must be an array");
            std::vector<HairSceneColliderRequest> colliders;
            for (const Json& spec : *list) {
                HairSceneColliderRequest collider;
                collider.entity = spec.value("entity", std::string());
                if (collider.entity.empty()) throw std::runtime_error("a scene collider needs an entity");
                collider.bone = spec.value("bone", collider.bone);
                if (const auto field = spec.find("field"); field != spec.end() && (field->is_object() || (field->is_boolean() && field->get<bool>()))) {
                    collider.field = true;
                    const Json settings = field->is_object() ? *field : Json::object();
                    collider.fieldRequest.voxelMetres = settings.value("voxel", collider.fieldRequest.voxelMetres);
                    collider.fieldRequest.maxResolution = settings.value("max_resolution", collider.fieldRequest.maxResolution);
                    collider.fieldRequest.marginMetres = settings.value("margin", collider.fieldRequest.marginMetres);
                    collider.fieldRequest.closeMetres = settings.value("close", collider.fieldRequest.closeMetres);
                    collider.fieldRequest.solve = settings.value("solve", collider.fieldRequest.solve);
                } else {
                    collider.a = ReadFloat3(spec, "a", ReadFloat3(spec, "center", collider.a));
                    collider.b = ReadFloat3(spec, "b", collider.a);
                    collider.radius = spec.value("radius", 0.0f);
                    if (!(collider.radius > 0.0f)) throw std::runtime_error("a collider needs a radius above 0");
                }
                colliders.push_back(std::move(collider));
            }
            std::string error;
            if (!runtime->SetSceneColliders(colliders, error)) throw std::runtime_error(error);
        }
        const auto status = runtime->CollidersStatus();
        return Json{ { "scene_colliders", status.sceneColliders }, { "rows", status.rows }, { "entities", status.entities },
            { "fields", status.fields }, { "dropped", status.dropped }, { "lists", status.listLengths }, { "list_fields", status.listFields } };
    });
    commands.Register("hair.capture", [runtime](const br::diagnostics::ControlRequest& request) {
        const std::string path = request.args.value("path", std::string());
        if (path.empty()) throw std::runtime_error("hair.capture needs path (a .bmp file to write)");
        std::string error;
        if (!runtime->CaptureDebugView(path, error)) throw std::runtime_error(error);
        return Json{ { "path", path }, { "state", "pending" } };
    });
    commands.Register("hair.dump", [runtime](const br::diagnostics::ControlRequest& request) {
        const std::string buffer = request.args.value("buffer", std::string());
        const std::string path = request.args.value("path", std::string());
        if (path.empty()) throw std::runtime_error("hair.dump needs buffer and path (a binary file to write)");
        std::string error;
        if (!runtime->DumpBuffer(buffer, path, request.args.value("rows", 0u), error)) throw std::runtime_error(error);
        return Json{ { "buffer", buffer }, { "path", path }, { "state", "pending" } };
    });
    commands.Register("hair.probe", [runtime](const br::diagnostics::ControlRequest& request) {
        const std::string path = request.args.value("path", std::string());
        if (path.empty()) throw std::runtime_error("hair.probe needs path (a binary file to write)");
        std::string error;
        if (!runtime->CaptureProbe(path, error)) throw std::runtime_error(error);
        return Json{ { "path", path }, { "state", "pending" } };
    });
}

} // namespace br::hair
