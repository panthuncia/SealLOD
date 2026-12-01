// HairGroomCheck: CPU validation of a groom's guides before the GPU sees them (step S4f; docs/hair.md,
// "`HairGroomCheck`").
//
// It builds the groom exactly as the runtime's hair.load does (the production .hair / Alembic / .groom readers or
// hair_stress.cs's procedural and fitted grooms, BuildGroom, then the default rest state: the inverse stiffened to its
// bounds), puts every guide on hair_stress.cs's head (sphere, neck and optionally the body capsules) at its home pose, and
// runs every guide on the CPU rod substep (HairRodCpu.h, the shader's text) on all cores: released at rest, then shaken
// as hair_stress.cs's shake_hard shakes, then at rest again. A sample of render strands is simulated beside them as if
// each were a guide (its own rest state), and compared with what the evaluate pass gives it from its guides
// (HairSkinToGuideFrames on the CPU): the interpolation error. Writes, into --out:
//   <tag>.json         the groom's summary, per region, the bursting guides and why, the cost estimate
//   <tag>_guides.csv   one row a guide (rank first): every metric, for hair.debug's guide view (metric_file)
//   <tag>_guides.ply   the guides at rest as coloured polylines (--ply-metric, default rest_speed_max)
//
// usage: HairGroomCheck --groom wcurly|wstraight|straight|wavy|curly|combed|shoulder|<path .hair/.abc/.groom> [options]
// options: --hair-dir <dir> (Yuksel models), --body 0|1, --out <dir>, --tag <name>, --threads <n>, --pull <s^2>,
//   --stick 0|1, --friction-solve 0|1, --substeps <n>, --rest <s>, --shake <deg,hz,cycles>, --after <s>, --samples <n>,
//   --limit <guides>, --ablate 0|1, --burst <m/s>, --ply-metric <name>, --stability-cap 0|1,
//   step S8b (the sampled strands also rebuilt by guided interpolation, HairInterpShared.h, and both against the reference: the
//   json's "pgi" block): --pgi-drift, --pgi-penalty, --pgi-margin <m>, --pgi-solves, --pgi-transfer joints|frames|force,
//   builder: --max-vertex-level, --min-vertex-level, --max-guides, --guide-min-segment <m>, --guide-curl-points <n>,
//   --guide-density <0..1>, --guide-error <m>, --clump-radius <m>, --auto (auto-tuning: --budget-ms, --max-error-mm).
//   step S10b, guide contacts (HairContactCpu.h) on the whole groom, every guide in lockstep frame by frame (no samples):
//   --contacts 0|1|2 (off, on, both in turn), --contact-rest <s> (the release at rest), --contact-shake <s> (hair_stress.cs's
//   shake_hard for this long, then the release again), --contact-cell <m>, --contact-reach <factor>, --contact-radius <factor>.

#include "Hair/GroomBuilder.h"
#include "Hair/GroomFile.h"
#include "Hair/HairFileReader.h"
#include "Hair/HairContactCpu.h"
#include "Hair/HairInterpShared.h"
#include "Hair/HairRodCpu.h"
#include "Hair/ProceduralGroom.h"
#include "Hair/AlembicGroomReader.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <map>
#include <string>
#include <thread>
#include <vector>

using namespace br::hair;
using namespace br::hair::rodcpu;

namespace {

constexpr float kPiF = 3.14159265358979f;
// The cost model's constants (ns), fitted to Hair::Simulate on the GPU (docs/hair.md S4f); HAIR_CHECK_NS_A / _B override.
constexpr double kCostA = 8.8;
constexpr double kCostB = 7.3;

template <class F> void ParallelFor(std::size_t count, unsigned threads, F&& body)
{
    std::atomic<std::size_t> next{ 0u };
    const auto work = [&]() {
        for (std::size_t i = next++; i < count; i = next++) body(i);
    };
    std::vector<std::thread> pool;
    for (unsigned t = 1; t < threads; ++t) pool.emplace_back(work);
    work();
    for (std::thread& thread : pool) thread.join();
}

struct Options {
    std::string groom = "wcurly";
    std::string hairDir = ".";
    std::string out = ".";
    std::string tag;
    std::string plyMetric = "rest_speed_max";
    int body = -1; // -1: the groom's default (shoulder only)
    unsigned threads = 0u;
    float pull = 0.005f;
    bool stick = false;
    bool frictionSolve = false;
    int substeps = 4;
    float restSeconds = 2.0f;
    float shakeDegrees = 40.0f, shakeHz = 3.0f, shakeCycles = 2.25f;
    float afterSeconds = 2.0f;
    int samples = 512;
    int limit = 0;
    bool ablate = true;
    float burst = 0.1f;    // m/s: a guide whose fastest point passes this at rest bursts
    float linger = 0.05f;  // m/s: the fastest point at the end above this lingers (hair_stress.cs's criterion)
    int trace = -1; // a guide's frame-by-frame line
    int traceFrom = -1, traceTo = -1; // and its substeps' phases in these frames
    std::vector<int> scan; // --scan: substep counts to find each guide's fewest stable one at
    bool autoTune = false;  // --auto 1: pick the builder settings for the targets (AutoTune)
    float budgetMs = 0.0f;  // --budget-ms: Hair::Simulate at rest, predicted (0: none)
    float maxErrorMm = 10.0f; // --max-error-mm: interpolation error in motion, 95th percentile
    bool inverseColliders = false; // --inverse-colliders 1: the rest-state inverse with the head's colliders
    float twistBonding = -1.0f;    // step S10d: --twist-bonding b_t (GroomPhysicalMaterial::twistBondingExponent; < 0: the groom's)
    float maxTwist = 0.0f;         // step S10d: --max-twist radians, the rest-state inverse's twist bound (0: RodInverseSettings')
    int contacts = -1;          // step S10b: --contacts 0|1|2 runs the lockstep contact protocol instead of the check
    float contactRest = 3.0f, contactShake = 0.0f, contactCell = 0.02f, contactReach = 1.0f, contactRadius = 1.0f;
    // Builder settings (GroomBuildSettings; 0 / negative: the groom's default).
    int maxVertexLevel = 0, minVertexLevel = -1, maxGuides = 0;
    GroomBuildSettings build;
    bool buildOverrides = false;
};

// The groom's place on hair_stress.cs's head: the head's scale (metres a groom-space unit), its home, yaw, and the
// colliders the rod sees in the head's space.
struct Placement {
    float scale = 0.18f;
    Float3 home{ 0.0f, 1.6f, 0.0f };
    float yawDegrees = 0.0f;
    Float3 face{ 0.0f, 0.0f, -1.0f }; // groom space: where the face looks
    float headRadius = 0.09f;
    float neckRadius = 0.0504f;
    float bodyDrop = 0.0f;
    bool body = false;
};

// The groom's source and the builder's by-products (for resampling the sampled strands as guides are), when it has one.
GroomSource g_source;
GroomBuildInfo g_info;

bool BuildNamedGroom(const Options& o, BuiltGroom& groom, Placement& place, std::string& error)
{
    const float headScale = 0.18f;
    const std::string& name = o.groom;
    place = Placement{};
    GroomBuildSettings build = o.build;
    const auto finish = [&](const GroomSource& source, std::uint32_t defaultLevel) {
        build.maxVertexLevel = o.maxVertexLevel > 0 ? static_cast<std::uint32_t>(o.maxVertexLevel) : defaultLevel;
        if (o.minVertexLevel >= 0) build.minVertexLevel = static_cast<std::uint32_t>(o.minVertexLevel);
        if (o.maxGuides > 0) build.maxGuideCount = static_cast<std::uint32_t>(o.maxGuides);
        g_source = source;
        // Step S6: the variation's lengths are in metres (the groom-space unit is the head's scale); the sampled strands are
        // resampled from the varied source as the builder's guides are.
        build.variation.metresPerUnit = place.scale;
        if (build.variation.Curl()) VaryGroomCurl(g_source, build.variation);
        return BuildGroom(source, nullptr, build, groom, &error, &g_info);
    };
    if (name == "wcurly" || name == "wstraight") {
        // hair_stress.cs's ModelFit (since step S4d's refit): Z-up onto +Y, unit scale, offset, vertex levels 6 / 5.
        const bool straight = name == "wstraight";
        const float unitScale = straight ? 0.016218f : 0.016735f;
        const Float3 offset = straight ? Float3{ 0.184055f, -0.471993f, -0.006498f } : Float3{ 0.186672f, -0.508775f, 0.000462f };
        place.headRadius = (straight ? 0.4253f : 0.4210f) * headScale;
        place.neckRadius = 0.25f * headScale;
        place.bodyDrop = 0.05f;
        place.yawDegrees = 90.0f;
        place.face = Float3{ 1.0f, 0.0f, 0.0f };
        place.body = o.body == 1;
        GroomSource source;
        if (!LoadHairFile(o.hairDir + "/" + (straight ? "wStraight.hair" : "wCurly.hair"), source, &error)) return false;
        for (Float3& p : source.positions) p = Float3{ p.x, p.z, -p.y } * unitScale + offset;
        for (float& w : source.widths) w *= unitScale;
        return finish(source, straight ? 5u : 6u);
    }
    const std::filesystem::path path(name);
    if (path.has_extension()) {
        // A file in metres on a head at the origin (scale 1), the head collider off unless the body is asked for.
        place.scale = 1.0f;
        place.home = Float3{ 0.0f, 0.0f, 0.0f };
        place.headRadius = 0.0f;
        place.body = false;
        const std::string ext = path.extension().string();
        if (ext == ".groom") return LoadGroomFile(path, groom, &error);
        GroomSource source;
        if (ext == ".hair") {
            if (!LoadHairFile(path, source, &error)) return false;
        } else if (ext == ".abc") {
            AlembicGroomImportSettings settings;
            if (!LoadAlembicGroom(path, settings, source, &error)) return false;
        } else {
            error = "unknown groom file " + name;
            return false;
        }
        return finish(source, 5u);
    }
    // hair_stress.cs's procedural grooms in the head's mesh space (the 0.5 sphere), the entity scaled by 0.18.
    ProceduralGroomSettings g;
    g.strandCount = 20000u;
    g.capRadius = 0.5f;
    g.droop = 6.0f;
    g.rootWidth = 80e-6f / headScale;
    g.tipWidth = 40e-6f / headScale;
    g.strandLength = 0.25f / headScale;
    g.pointsPerStrand = 33u;
    std::uint32_t level = 5u;
    if (name == "straight") g.seed = 11u;
    else if (name == "wavy") { g.seed = 12u; g.style = ProceduralHairStyle::Wavy; g.waveAmplitude = 0.006f / headScale; g.waveCount = 5.0f; }
    else if (name == "curly") { g.seed = 13u; g.style = ProceduralHairStyle::Curly; g.waveAmplitude = 0.005f / headScale; g.waveCount = 8.0f; g.pointsPerStrand = 65u; level = 6u; }
    else if (name == "combed" || name == "shoulder") {
        g.seed = name == "combed" ? 14u : 15u;
        g.strandLength = (name == "combed" ? 0.25f : 0.40f) / headScale;
        g.exitAngleRadians = (name == "combed" ? 15.0f : 20.0f) * kPiF / 180.0f;
        g.combDirection = Float3{ 0.0f, -0.4f, 1.0f };
    } else {
        error = "unknown groom " + name;
        return false;
    }
    if (g.style == ProceduralHairStyle::Straight) g.waveAmplitude = 0.0f;
    place.body = o.body == 1 || (o.body < 0 && name == "shoulder");
    if (place.body) {
        const float m = 1.0f / headScale;
        g.obstacles.push_back({ Float3{ 0.0f, -0.45f, 0.0f }, Float3{ 0.0f, -1.6f, 0.0f }, 0.28f });
        g.obstacles.push_back({ Float3{ -0.17f * m, -0.26f * m, 0.0f }, Float3{ 0.17f * m, -0.26f * m, 0.0f }, 0.05f * m });
        g.obstacles.push_back({ Float3{ 0.0f, -0.36f * m, 0.0f }, Float3{ 0.0f, -0.66f * m, 0.0f }, 0.13f * m });
    }
    return finish(GenerateGroomOnSphereCap(g), level);
}

RodSettings SettingsFor(const Options& o, const BuiltGroom& groom, const Placement& place)
{
    RodSettings s;
    const RodCompliances c = RodCompliancesOf(groom.material);
    s.bendCompliance = c.bendCompliance;
    s.twistRatio = c.twistRatio;
    s.damping = groom.material.drag;
    s.staticFriction = groom.material.staticFriction;
    s.kineticFriction = groom.material.kineticFriction;
    s.shapeCompliance = o.pull;
    s.stickInSolve = o.stick;
    s.frictionSolve = o.stick && o.frictionSolve;
    s.substepSeconds = 1.0f / (60.0f * static_cast<float>(std::max(o.substeps, 1)));
    s.head = place.headRadius > 0.0f;
    s.headRadius = place.headRadius;
    s.neckRadius = place.neckRadius;
    s.body = place.body;
    s.bodyDrop = place.bodyDrop;
    return s;
}

HairQuat Yaw(float degrees) { return HairQuatAxisAngle(Float3{ 0.0f, 1.0f, 0.0f }, degrees * kPiF / 180.0f); }

// A strand of the groom (groom-space points, its rest rows) on the head at its home pose, at rest on its groomed shape.
Strand MakeStrand(const std::vector<Float3>& points, std::span<const HairGuideRodRest> rows, Float3 normal, const Placement& place)
{
    Strand strand;
    const std::size_t n = points.size();
    for (const Float3& p : points) strand.rest.push_back(p * place.scale);
    strand.rod = UnpackRodRest(rows);
    for (float& twist : strand.rod.twists) twist *= place.scale; // hairRod.hlsli: rest.twist * p.scale
    strand.stiffness.resize(n);
    for (std::size_t i = 0; i < n; ++i) strand.stiffness[i] = rows[i].stiffness > 0.0f ? rows[i].stiffness : 1.0f;
    strand.frictionFactor = n > 0u && rows[0].friction > 0.0f ? rows[0].friction : 1.0f; // step S6
    strand.normal = normal;
    strand.root = strand.previousRoot = Yaw(place.yawDegrees);
    strand.offset = strand.previousOffset = place.home;
    strand.hasBody = place.body;
    strand.body = strand.previousBody = HairQuatIdentity();
    strand.bodyOffset = strand.previousBodyOffset = place.home;
    strand.x.resize(n);
    strand.previous.resize(n);
    strand.rigid.resize(n);
    strand.frames.resize(n - 1u);
    for (std::size_t i = 0; i < n; ++i) strand.rigid[i] = HairQuatRotate(strand.root, strand.rest[i]) + strand.offset;
    strand.x = strand.previous = strand.rigid;
    ResetFrames(strand);
    strand.reaction.assign(n, 0.0f);
    return strand;
}

bool Finite(const Strand& s)
{
    for (const Float3& p : s.x) {
        if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)) return false;
    }
    return true;
}

float FastestSpeed(const Strand& s, int* at = nullptr)
{
    const float h = s.lastSubstepSeconds > 0.0f ? s.lastSubstepSeconds : 1.0f / 240.0f;
    float fastest = 0.0f;
    for (std::size_t j = 2; j < s.x.size(); ++j) {
        const float v = Length(s.x[j] - s.previous[j]) / h;
        if (!(v <= fastest)) {
            fastest = std::isfinite(v) ? v : 1.0e9f;
            if (at) *at = static_cast<int>(j);
        }
    }
    return fastest;
}

float Drift(const Strand& s)
{
    float worst = 0.0f;
    for (std::size_t j = 2; j < s.x.size(); ++j) worst = std::max(worst, Length(s.x[j] - s.rigid[j]));
    return worst;
}

// What one run of a strand through the protocol gives.
struct RunStats {
    float restSpeedMax = 0.0f;    // m/s: the fastest point at any frame's end in the release at rest
    int restSpeedFrame = 0;       // and the frame
    int restSpeedPoint = 0;
    float restSpeedEnd = 0.0f;    // at the release's end
    float restStrainMax = 0.0f;   // substep peaks
    float firstFrameStrain = 0.0f;
    float restDrift = 0.0f;       // m: the largest point's distance from the groomed shape at the release's end
    float shakeSpeedMax = 0.0f;
    float shakeStrainMax = 0.0f;
    float endSpeed = 0.0f;        // after the shake and the second rest
    float endDrift = 0.0f;
    double pointSubstepsRest = 0.0, pointSubstepsShake = 0.0; // per frame, mean
    int substepsMax = 0;
    float substepsRestMean = 0.0f, substepsShakeMean = 0.0f;
    int resets = 0; // frames that ended non-finite and put the strand back on its rest pose (Frame's guard)
    double iterations = 0.0, resolves = 0.0, substeps = 0.0; // the frames' Newton steps and the solves taken again, over the substeps
    bool finite = true;
};

struct Drive {
    float restSeconds, shakeDegrees, shakeHz, shakeCycles, afterSeconds;
};

// Steps one strand through the protocol a frame at a time; `perFrame` (when given) is called after each frame with the
// frame's index and phase (0 rest, 1 shake, 2 after) and the head's rotation.
template <class F> RunStats RunStrand(Strand& s, const RodSettings& settings, const Drive& d, int substeps, F&& perFrame)
{
    RunStats r;
    const HairQuat root0 = s.root;
    const Float3 offset0 = s.offset;
    const int restFrames = static_cast<int>(std::lround(d.restSeconds * 60.0f));
    const int shakeFrames = d.shakeCycles > 0.0f ? static_cast<int>(std::ceil(d.shakeCycles / d.shakeHz * 60.0f)) : 0;
    const int afterFrames = static_cast<int>(std::lround(d.afterSeconds * 60.0f));
    double restUnits = 0.0, shakeUnits = 0.0, restSubsteps = 0.0, shakeSubsteps = 0.0;
    const double points = static_cast<double>(s.x.size());
    int frame = 0;
    for (int f = 0; f < restFrames + shakeFrames + afterFrames; ++f, ++frame) {
        const int phase = f < restFrames ? 0 : f < restFrames + shakeFrames ? 1 : 2;
        HairQuat q = HairQuatIdentity();
        if (phase == 1) {
            const float t = static_cast<float>(f - restFrames + 1) / 60.0f;
            q = Yaw(d.shakeDegrees * std::sin(2.0f * kPiF * d.shakeHz * t));
        }
        const FrameResult fr = Frame(s, settings, 1.0f / 60.0f, HairQuatMul(q, root0), offset0, s.body, s.bodyOffset, 0, substeps);
        const bool finite = Finite(s);
        if (!finite) {
            r.finite = false;
            r.restSpeedMax = phase == 0 ? 1.0e9f : r.restSpeedMax;
            r.shakeSpeedMax = 1.0e9f;
            r.endSpeed = 1.0e9f;
            break;
        }
        int at = 0;
        const float speed = FastestSpeed(s, &at);
        r.substepsMax = std::max(r.substepsMax, fr.substeps);
        if (phase == 0) {
            if (speed > r.restSpeedMax) { r.restSpeedMax = speed; r.restSpeedFrame = f; r.restSpeedPoint = at; }
            r.restStrainMax = std::max(r.restStrainMax, fr.peakStrain);
            if (f == 0) r.firstFrameStrain = fr.peakStrain;
            restUnits += fr.substeps * points;
            restSubsteps += fr.substeps;
            if (f == restFrames - 1) { r.restSpeedEnd = speed; r.restDrift = Drift(s); }
        } else {
            if (phase == 1) {
                r.shakeSpeedMax = std::max(r.shakeSpeedMax, speed);
                r.shakeStrainMax = std::max(r.shakeStrainMax, fr.peakStrain);
            }
            shakeUnits += fr.substeps * points;
            shakeSubsteps += fr.substeps;
        }
        perFrame(f, phase, q);
    }
    if (r.finite) {
        r.endSpeed = FastestSpeed(s);
        r.endDrift = Drift(s);
    }
    r.pointSubstepsRest = restFrames > 0 ? restUnits / restFrames : 0.0;
    r.pointSubstepsShake = shakeFrames + afterFrames > 0 ? shakeUnits / (shakeFrames + afterFrames) : 0.0;
    r.substepsRestMean = restFrames > 0 ? static_cast<float>(restSubsteps / restFrames) : 0.0f;
    r.substepsShakeMean = shakeFrames + afterFrames > 0 ? static_cast<float>(shakeSubsteps / (shakeFrames + afterFrames)) : 0.0f;
    return r;
}

// Geometry of a guide in metres.
struct Geometry {
    float segMin = 0.0f, segMedian = 0.0f, segMax = 0.0f, length = 0.0f;
    int shortSegments = 0;  // under 0.5 mm
    int hairpins = 0;       // joints turning more than 120 degrees
    float turnMax = 0.0f;   // degrees
    float turnTotal = 0.0f; // radians
    int insidePoints = 0;   // free points (j >= 2) starting inside a collider's surface plus the margin
    float insideDepth = 0.0f;
    float pinGap = 0.0f;    // point 1's gap (negative: inside)
};

Geometry MeasureGeometry(const Strand& s, const RodSettings& settings)
{
    Geometry g;
    std::vector<float> seg;
    for (std::size_t k = 0; k + 1 < s.rest.size(); ++k) seg.push_back(Length(s.rest[k + 1] - s.rest[k]));
    std::vector<float> sorted = seg;
    std::sort(sorted.begin(), sorted.end());
    g.segMin = sorted.front();
    g.segMax = sorted.back();
    g.segMedian = sorted[sorted.size() / 2];
    for (float l : seg) {
        g.length += l;
        g.shortSegments += l < 0.0005f ? 1 : 0;
    }
    for (std::size_t k = 1; k < seg.size(); ++k) {
        const Float3 a = HairSfNormalize(s.rest[k] - s.rest[k - 1], s.normal), b = HairSfNormalize(s.rest[k + 1] - s.rest[k], s.normal);
        const float turn = std::acos(std::clamp(Dot(a, b), -1.0f, 1.0f));
        g.turnTotal += turn;
        g.turnMax = std::max(g.turnMax, turn * 180.0f / kPiF);
        g.hairpins += turn > 120.0f * kPiF / 180.0f ? 1 : 0;
    }
    for (std::size_t j = 2; j < s.x.size(); ++j) {
        const float gap = NearestGap(s, s.rigid[j], settings);
        if (gap < -1.0e-6f) {
            ++g.insidePoints;
            g.insideDepth = std::max(g.insideDepth, -gap);
        }
    }
    g.pinGap = s.x.size() > 1 ? NearestGap(s, s.rigid[1], settings) : 0.0f;
    return g;
}

// The evaluate pass's interpolation (HairSkinToGuideFrames, weighted over the strand's guides) on the CPU: a render
// strand's point from its rigid pose and its guides as they are.
HairQuat FrameAt(const Strand& g, float parameter)
{
    const int segments = static_cast<int>(g.x.size()) - 1;
    const float along = parameter * static_cast<float>(segments);
    const int segment = std::min(static_cast<int>(along), segments - 1);
    const float share = along - static_cast<float>(segment);
    const HairQuat before = g.frames[std::max(segment, 1) - 1];
    const HairQuat at = g.frames[segment];
    const HairQuat after = g.frames[std::min(segment + 1, segments - 1)];
    return HairQuatNlerp(HairQuatNlerp(before, at, 0.5f), HairQuatNlerp(at, after, 0.5f), share);
}

Float3 SkinToGuide(const Strand& g, float parameter, Float3 rigid, HairQuat head)
{
    const int segments = static_cast<int>(g.x.size()) - 1;
    const float along = parameter * static_cast<float>(segments);
    const int segment = std::min(static_cast<int>(along), segments - 1);
    const float share = along - static_cast<float>(segment);
    const Float3 position = g.x[segment] + (g.x[segment + 1] - g.x[segment]) * share;
    const Float3 guideRigid = g.rigid[segment] + (g.rigid[segment + 1] - g.rigid[segment]) * share;
    return position + HairQuatRotate(FrameAt(g, parameter), HairQuatRotate(HairQuatConjugate(head), rigid - guideRigid));
}

// What a strand's shape is, measured against the reference and its rest shape.
struct ShapeStats {
    double error = 0.0;     // mean distance from the reference, m
    double length = 0.0;    // |length / rest length - 1|
    double amplitude = 0.0; // curl amplitude over the reference's
    double turning = 0.0;   // mean |joint turn - the reference's|, rad
    double inside = 0.0;    // 1 if a point (from the third) is inside a collider
    double depth = 0.0;     // deepest, m
    double depthSum = 0.0;  // sum of depths of points inside, m
    double pointsInside = 0.0;
};

struct Sample {
    std::uint32_t strand = 0;
    Strand truth;                 // the strand simulated as if it were a guide: its own guide geometry and rest state
    std::vector<Float3> renderRest; // its render points, head space (metres)
    std::uint32_t guides[3] = { 0, 0, 0 };
    float weights[3] = { 0, 0, 0 };
    float errorRest = 0.0f, errorMotion = 0.0f, errorMotionMax = 0.0f; // m: mean over points; motion: mean and max over frames
    int motionFrames = 0;
    double motionSum = 0.0;
    // Step S8b: skinned (0), guided (1) and the reference (2), summed over the motion's frames, and at the release's end.
    ShapeStats motion[3], rest[3];
    double restLength = 0.0;
    int window = 9;
    // Frame-to-frame motion of the points at rest (mean, m): at the release's end and at the end, skinned and guided.
    std::vector<Float3> lastSkinned, lastGuided;
    double still[2][2] = { { 0.0, 0.0 }, { 0.0, 0.0 } };
    int penalties = 0;
};

// The mean over a render strand's points of the distance between where its guides put it (the evaluate pass's
// interpolation) and where it would be were it a guide of its own (skinned to its own simulation, weight 1).
float InterpolationError(const Sample& s, const std::vector<Strand>& guides, HairQuat head, Float3 offset)
{
    const int n = static_cast<int>(s.renderRest.size());
    double sum = 0.0;
    for (int p = 0; p < n; ++p) {
        const float parameter = static_cast<float>(p) / static_cast<float>(n - 1);
        const Float3 rigid = HairQuatRotate(head, s.renderRest[p]) + offset;
        Float3 at{};
        float total = 0.0f;
        for (int k = 0; k < 3; ++k) {
            if (s.weights[k] <= 0.0f) continue;
            at = at + SkinToGuide(guides[s.guides[k]], parameter, rigid, head) * s.weights[k];
            total += s.weights[k];
        }
        if (total <= 0.0f) at = rigid;
        else at = at * (1.0f / total);
        sum += Length(at - SkinToGuide(s.truth, parameter, rigid, head));
    }
    return static_cast<float>(sum / n);
}

// Step S8b: physically guided interpolation (HairInterpShared.h) on the CPU, beside frame skinning, and what both do to
// the strand's shape and how far into the colliders they put it.
struct PgiOptions {
    float drift = 0.05f;   // --pgi-drift: the drift correction's share (Hsu et al.: 0.05 to 0.1)
    float penalty = 1.0f;  // --pgi-penalty: the penalty's gain (0: none)
    float margin = 0.0005f; // --pgi-margin: metres off the colliders' surfaces the penalty acts within
    int solves = 2;        // --pgi-solves: how many times a segment is solved again for the penalty
    unsigned transfer = HAIR_PGI_TRANSFER_ROTATION; // --pgi-transfer joints|frames|force
};
PgiOptions g_pgi;

// A guide's joint turn at a curve parameter, per unit of parameter: joint k (point k) is frame k against frame k-1,
// none at the root or the tip, linear between joints.
Float3 GuideTurnAt(const Strand& g, float parameter)
{
    const int segments = static_cast<int>(g.x.size()) - 1;
    const float along = std::clamp(parameter, 0.0f, 1.0f) * static_cast<float>(segments);
    const int k = std::min(static_cast<int>(along), segments);
    const float share = along - static_cast<float>(k);
    const auto joint = [&](int j) { return j <= 0 || j >= segments ? Float3{} : HairPgiJointTurn(g.frames[j - 1], g.frames[j]); };
    return (joint(k) * (1.0f - share) + joint(k + 1) * share) * static_cast<float>(segments);
}

// The frame-skinned strand (the evaluate pass's interpolation) at every point.
std::vector<Float3> SkinnedStrand(const Sample& s, const std::vector<Strand>& guides, HairQuat head, Float3 offset)
{
    const int n = static_cast<int>(s.renderRest.size());
    std::vector<Float3> out(n);
    for (int p = 0; p < n; ++p) {
        const float parameter = static_cast<float>(p) / static_cast<float>(n - 1);
        const Float3 rigid = HairQuatRotate(head, s.renderRest[p]) + offset;
        Float3 at{};
        float total = 0.0f;
        for (int k = 0; k < 3; ++k) {
            if (s.weights[k] <= 0.0f) continue;
            at = at + SkinToGuide(guides[s.guides[k]], parameter, rigid, head) * s.weights[k];
            total += s.weights[k];
        }
        out[p] = total <= 0.0f ? rigid : at * (1.0f / total);
    }
    return out;
}

// The strand where it would be were it a guide of its own: the reference.
std::vector<Float3> TruthStrand(const Sample& s, HairQuat head, Float3 offset)
{
    const int n = static_cast<int>(s.renderRest.size());
    std::vector<Float3> out(n);
    for (int p = 0; p < n; ++p) {
        out[p] = SkinToGuide(s.truth, static_cast<float>(p) / static_cast<float>(n - 1), HairQuatRotate(head, s.renderRest[p]) + offset, head);
    }
    return out;
}

// The surface distance the strand's colliders give a point (the guides' margin taken off), and the normal.
float SurfaceGap(const Strand& colliders, Float3 x, const RodSettings& settings, Float3* normal)
{
    return NearestGap(colliders, x, settings, normal) + settings.margin;
}

// The guided strand: rebuilt from its root, one segment at a time (the evaluate pass's HairPgiSweep).
std::vector<Float3> GuidedStrand(const Sample& s, const std::vector<Strand>& guides, HairQuat head, Float3 offset, const std::vector<Float3>& skinned,
    const RodSettings& settings, int* penalties)
{
    const int n = static_cast<int>(s.renderRest.size());
    std::vector<Float3> x(n);
    x[0] = HairQuatRotate(head, s.renderRest[0]) + offset;
    HairQuat frame = head;
    float total = 0.0f;
    for (int k = 0; k < 3; ++k) total += s.weights[k] > 0.0f ? s.weights[k] : 0.0f;
    for (int i = 0; i + 1 < n; ++i) {
        const Float3 restSegment = s.renderRest[i + 1] - s.renderRest[i];
        const float length = Length(restSegment);
        const Float3 rest = HairSfNormalize(restSegment, Float3{ 0.0f, 1.0f, 0.0f });
        const float parameter = static_cast<float>(i) / static_cast<float>(n - 1);
        const float span = 1.0f / static_cast<float>(n - 1);
        HairQuat preferred = frame;
        Float3 force{};
        if (total > 0.0f) {
            if (g_pgi.transfer == HAIR_PGI_TRANSFER_FRAMES) {
                // The turn between the guides' interpolated frames at this segment's middle and the one before's (the root
                // for the first).
                Float3 turn{};
                const float before = std::max(parameter - 0.5f * span, 0.0f), after = std::min(parameter + 0.5f * span, 1.0f);
                for (int k = 0; k < 3; ++k) {
                    if (s.weights[k] > 0.0f) {
                        const Strand& g = guides[s.guides[k]];
                        turn = turn + HairPgiJointTurn(FrameAt(g, before), FrameAt(g, after)) * (s.weights[k] / total);
                    }
                }
                preferred = HairQuatNormalize(HairQuatMul(HairQuatFromRotationVector(turn), frame));
            } else if (g_pgi.transfer == HAIR_PGI_TRANSFER_ROTATION) {
                Float3 turn{};
                for (int k = 0; k < 3; ++k) {
                    if (s.weights[k] > 0.0f) turn = turn + GuideTurnAt(guides[s.guides[k]], parameter) * (s.weights[k] / total);
                }
                preferred = HairQuatNormalize(HairQuatMul(HairQuatFromRotationVector(turn * span), frame));
            } else {
                float twist = 0.0f;
                for (int k = 0; k < 3; ++k) {
                    if (s.weights[k] <= 0.0f) continue;
                    const Strand& g = guides[s.guides[k]];
                    // The guide's direction there: its tangent at the parameter.
                    const int segments = static_cast<int>(g.x.size()) - 1;
                    const int segment = std::min(static_cast<int>(parameter * segments), segments - 1);
                    const Float3 direction = HairSfNormalize(g.x[segment + 1] - g.x[segment], rest);
                    float t = 0.0f;
                    force = force + HairPgiForceFromTurn(GuideTurnAt(g, parameter) * span, direction, t) * (s.weights[k] / total);
                    twist += t * (s.weights[k] / total);
                }
                const Float3 axis = HairQuatRotate(frame, rest);
                preferred = HairQuatNormalize(HairQuatMul(HairQuatAxisAngle(axis, twist), frame));
            }
        }
        const Float3 preferredDirection = HairQuatRotate(preferred, rest);
        force = force * (1.0f - g_pgi.drift) + HairPgiDriftForce(x[i], skinned[i + 1], preferredDirection, length) * g_pgi.drift;
        HairQuat q = HairPgiSolveSegment(preferred, rest, force);
        Float3 next = x[i] + HairQuatRotate(q, rest) * length;
        for (int solve = 0; g_pgi.penalty > 0.0f && i + 1 >= 2 && solve < g_pgi.solves; ++solve) {
            Float3 normal{};
            const float gap = SurfaceGap(s.truth, next, settings, &normal);
            if (gap >= g_pgi.margin) break;
            force = force + HairPgiPenaltyForce(gap, normal, g_pgi.margin, g_pgi.penalty, length);
            q = HairPgiSolveSegment(preferred, rest, force);
            next = x[i] + HairQuatRotate(q, rest) * length;
            if (penalties) ++*penalties;
        }
        frame = q;
        x[i + 1] = next;
    }
    return x;
}

double PolylineLength(const std::vector<Float3>& x)
{
    double sum = 0.0;
    for (std::size_t i = 0; i + 1 < x.size(); ++i) sum += Length(x[i + 1] - x[i]);
    return sum;
}

// The curl amplitude: the points' RMS distance from their moving average over `window` points (one curl turn of the
// rest shape).
double CurlAmplitude(const std::vector<Float3>& x, int window)
{
    const int n = static_cast<int>(x.size());
    const int half = std::max(window / 2, 1);
    double sum = 0.0;
    int count = 0;
    for (int i = half; i + half < n; ++i) {
        Float3 mean{};
        for (int j = i - half; j <= i + half; ++j) mean = mean + x[j];
        mean = mean * (1.0f / static_cast<float>(2 * half + 1));
        const Float3 d = x[i] - mean;
        sum += Dot(d, d);
        ++count;
    }
    return count ? std::sqrt(sum / count) : 0.0;
}

std::vector<float> JointTurns(const std::vector<Float3>& x)
{
    std::vector<float> turns;
    for (std::size_t k = 1; k + 1 < x.size(); ++k) {
        const Float3 a = HairSfNormalize(x[k] - x[k - 1], Float3{ 0.0f, 1.0f, 0.0f }), b = HairSfNormalize(x[k + 1] - x[k], a);
        turns.push_back(std::acos(std::clamp(Dot(a, b), -1.0f, 1.0f)));
    }
    return turns;
}

int CurlWindow(const std::vector<Float3>& rest)
{
    const std::vector<float> turns = JointTurns(rest);
    double mean = 0.0;
    for (float t : turns) mean += t;
    mean = turns.empty() ? 0.0 : mean / turns.size();
    const int window = mean > 1.0e-3 ? static_cast<int>(std::lround(2.0 * kPiF / mean)) : 9;
    return std::clamp(window, 3, std::max(3, static_cast<int>(rest.size()) / 2));
}

ShapeStats MeasureShape(const std::vector<Float3>& x, const std::vector<Float3>& truth, double restLength, int window, const Strand& colliders,
    const RodSettings& settings)
{
    ShapeStats st;
    double sum = 0.0;
    for (std::size_t p = 0; p < x.size(); ++p) sum += Length(x[p] - truth[p]);
    st.error = sum / x.size();
    st.length = std::abs(PolylineLength(x) / restLength - 1.0);
    const double truthAmplitude = CurlAmplitude(truth, window);
    st.amplitude = truthAmplitude > 1.0e-6 ? CurlAmplitude(x, window) / truthAmplitude : 1.0;
    const std::vector<float> a = JointTurns(x), b = JointTurns(truth);
    double turning = 0.0;
    for (std::size_t k = 0; k < a.size(); ++k) turning += std::abs(a[k] - b[k]);
    st.turning = a.empty() ? 0.0 : turning / a.size();
    for (std::size_t p = 2; p < x.size(); ++p) {
        const float gap = SurfaceGap(colliders, x[p], settings, nullptr);
        if (gap < 0.0f) {
            st.inside = 1.0;
            st.depth = std::max(st.depth, static_cast<double>(-gap));
            st.depthSum += -gap;
            st.pointsInside += 1.0;
        }
    }
    return st;
}

void Accumulate(ShapeStats& into, const ShapeStats& a)
{
    into.error += a.error;
    into.length += a.length;
    into.amplitude += a.amplitude;
    into.turning += a.turning;
    into.inside += a.inside;
    into.depth = std::max(into.depth, a.depth);
    into.depthSum += a.depthSum;
    into.pointsInside += a.pointsInside;
}

std::string Region(Float3 root, Float3 face)
{
    const Float3 d = Normalize(root);
    const float elevation = std::asin(std::clamp(d.y, -1.0f, 1.0f)) * 180.0f / kPiF;
    if (elevation > 55.0f) return "crown";
    const Float3 side = Cross(Float3{ 0.0f, 1.0f, 0.0f }, face); // the head's left
    const float f = Dot(d, face), l = Dot(d, side);
    const char* quadrant = std::abs(f) >= std::abs(l) ? (f > 0.0f ? "front" : "back") : (l > 0.0f ? "left" : "right");
    return std::string(quadrant) + (elevation > 20.0f ? "_upper" : "_lower");
}

void Colour(float t, int& r, int& g, int& b)
{
    // Blue (0) through green and yellow to red (1).
    t = std::clamp(t, 0.0f, 1.0f);
    const float rr = std::clamp(1.5f - std::abs(4.0f * t - 3.0f), 0.0f, 1.0f);
    const float gg = std::clamp(1.5f - std::abs(4.0f * t - 2.0f), 0.0f, 1.0f);
    const float bb = std::clamp(1.5f - std::abs(4.0f * t - 1.0f), 0.0f, 1.0f);
    r = static_cast<int>(255.0f * rr);
    g = static_cast<int>(255.0f * gg);
    b = static_cast<int>(255.0f * bb);
}

float Percentile(std::vector<float> v, double share)
{
    if (v.empty()) return 0.0f;
    std::sort(v.begin(), v.end());
    return v[std::min(v.size() - 1u, static_cast<std::size_t>(std::floor(share * static_cast<double>(v.size() - 1u) + 0.5)))];
}

// --trace-frames a,b: for the traced guide, after each phase of every substep in frames [a, b], the largest strain and
// where, and the most folded joint (degrees) and where.
const Strand* g_traced = nullptr;
void TraceHook(int phase, const Strand& strand, float)
{
    if (&strand != g_traced) return;
    float strain = 0.0f, fold = 0.0f;
    int at = 0, foldAt = 0;
    for (std::size_t c = 1; c + 1 < strand.x.size(); ++c) {
        const float e = HairRodSegmentStrain(strand.x[c], strand.x[c + 1], Length(strand.rest[c + 1] - strand.rest[c]));
        if (e > strain) { strain = e; at = static_cast<int>(c); }
    }
    for (std::size_t k = 1; k + 1 < strand.x.size(); ++k) {
        const float turn = std::acos(std::clamp(Dot(HairSfNormalize(strand.x[k] - strand.x[k - 1], strand.normal), HairSfNormalize(strand.x[k + 1] - strand.x[k], strand.normal)), -1.0f, 1.0f));
        if (turn > fold) { fold = turn; foldAt = static_cast<int>(k); }
    }
    std::printf(" %d:%.2f%%@%d/%.0fd@%d", phase, 100.0f * strain, at, fold * 180.0f / kPiF, foldAt);
    if (phase == 11) std::printf("\n");
}

bool ParseArgs(int argc, char** argv, Options& o)
{
    for (int i = 1; i + 1 < argc; i += 2) {
        const std::string k = argv[i], v = argv[i + 1];
        const float f = static_cast<float>(std::atof(v.c_str()));
        const int n = std::atoi(v.c_str());
        if (k == "--groom") o.groom = v;
        else if (k == "--hair-dir") o.hairDir = v;
        else if (k == "--out") o.out = v;
        else if (k == "--tag") o.tag = v;
        else if (k == "--body") o.body = n;
        else if (k == "--threads") o.threads = static_cast<unsigned>(n);
        else if (k == "--pull") o.pull = f;
        else if (k == "--stick") o.stick = n != 0;
        else if (k == "--twist-bonding") o.twistBonding = f;
        else if (k == "--max-twist") o.maxTwist = f;
        else if (k == "--friction-solve") o.frictionSolve = n != 0;
        else if (k == "--substeps") o.substeps = n;
        else if (k == "--rest") o.restSeconds = f;
        else if (k == "--shake") std::sscanf(v.c_str(), "%f,%f,%f", &o.shakeDegrees, &o.shakeHz, &o.shakeCycles);
        else if (k == "--after") o.afterSeconds = f;
        else if (k == "--samples") o.samples = n;
        else if (k == "--limit") o.limit = n;
        else if (k == "--ablate") o.ablate = n != 0;
        else if (k == "--burst") o.burst = f;
        else if (k == "--ply-metric") o.plyMetric = v;
        else if (k == "--trace") o.trace = n;
        else if (k == "--auto") o.autoTune = n != 0;
        else if (k == "--inverse-colliders") o.inverseColliders = n != 0;
        else if (k == "--budget-ms") o.budgetMs = f;
        else if (k == "--max-error-mm") o.maxErrorMm = f;
        else if (k == "--contacts") o.contacts = n;
        else if (k == "--contact-rest") o.contactRest = f;
        else if (k == "--contact-shake") o.contactShake = f;
        else if (k == "--contact-cell") o.contactCell = f;
        else if (k == "--contact-reach") o.contactReach = f;
        else if (k == "--contact-radius") o.contactRadius = f;
        else if (k == "--pgi-drift") g_pgi.drift = f;
        else if (k == "--pgi-penalty") g_pgi.penalty = f;
        else if (k == "--pgi-margin") g_pgi.margin = f;
        else if (k == "--pgi-solves") g_pgi.solves = n;
        else if (k == "--pgi-transfer") g_pgi.transfer = v == "force" ? HAIR_PGI_TRANSFER_FORCE : v == "frames" ? HAIR_PGI_TRANSFER_FRAMES : HAIR_PGI_TRANSFER_ROTATION;
        else if (k == "--trace-frames") std::sscanf(v.c_str(), "%d,%d", &o.traceFrom, &o.traceTo);
        else if (k == "--scan") {
            for (const char* c = v.c_str(); *c;) {
                o.scan.push_back(std::atoi(c));
                while (*c && *c != ',') ++c;
                if (*c == ',') ++c;
            }
        }
        else if (k == "--max-vertex-level") o.maxVertexLevel = n;
        else if (k == "--min-vertex-level") o.minVertexLevel = n;
        else if (k == "--max-guides") o.maxGuides = n;
        else if (k == "--guide-segments-per-turn") o.build.guideSegmentsPerTurn = f;
        else if (k == "--guide-min-segments") o.build.guideMinSegments = static_cast<std::uint32_t>(n);
        else if (k == "--guide-smoothing") o.build.guideSmoothing = static_cast<std::uint32_t>(n);
        else if (k == "--guide-select-shape") o.build.guideSelectShapeWeight = f;
        else if (k == "--guide-bind-shape") o.build.guideBindShapeWeight = f;
        // Step S6: --variation 1 (the preset), --var-seed, --var-radius, --var-modulus, --var-friction, --var-curl-amplitude,
        // --var-curl-phase, --var-length (m), --var-clump (hair.load variation's fields).
        else if (k == "--variation") { if (n != 0) o.build.variation = PresetGroomVariation(); }
        else if (k == "--var-seed") o.build.variation.seed = static_cast<std::uint32_t>(n);
        else if (k == "--var-radius") o.build.variation.radius = f;
        else if (k == "--var-modulus") o.build.variation.modulus = f;
        else if (k == "--var-friction") o.build.variation.friction = f;
        else if (k == "--var-curl-amplitude") o.build.variation.curlAmplitude = f;
        else if (k == "--var-curl-phase") o.build.variation.curlPhase = f;
        else if (k == "--var-length") o.build.variation.correlationLength = f;
        else if (k == "--var-clump") o.build.variation.clumpShare = f;
        else {
            std::fprintf(stderr, "unknown option %s\n", k.c_str());
            return false;
        }
    }
    if (o.tag.empty()) o.tag = std::filesystem::path(o.groom).stem().string();
    if (o.threads == 0u) o.threads = std::max(1u, std::thread::hardware_concurrency());
    return true;
}

} // namespace

// One check's results, for --auto.
struct Summary {
    int bursting = 0, burstingNumerical = 0, lingering = 0, resets = 0;
    float interpMotionMedian = 0.0f, interpMotionP95 = 0.0f, interpRestP95 = 0.0f; // m
    float costRest = 0.0f, costShake = 0.0f; // ms predicted
    std::size_t guidePoints = 0u;
    bool built = false;
};

// Step S10b: the guide contacts on the whole groom. Every guide is stepped frame by frame in lockstep with one contact
// pass (ContactWorld::Step) before each frame: released at rest, optionally shaken and released again. Prints, for contacts
// off and on: release drift (guide points' distance from the groomed shape: median / p95 / max), the fastest point at the
// end, the share of the groom's weight the contacts pass down (vertical force over weight), points resting on colliders,
// contact counts and the cells' load, and the CPU time of the contact pass and of the guides' frames.
int ContactRun(const Options& o, const BuiltGroom& groom, const Placement& place, const RodSettings& settings, const std::vector<Strand>& start)
{
    const std::uint32_t count = static_cast<std::uint32_t>(start.size());
    const std::vector<std::size_t> rows = GuideRestRows(groom);
    const std::vector<float> fibre = GuideFibreLengths(groom);
    double fibreSum = 0.0;
    for (std::size_t i = 0; i < rows[count]; ++i) fibreSum += fibre[i];
    const float meanFibre = static_cast<float>(fibreSum / std::max<double>(1.0, static_cast<double>(rows[count])));
    const std::vector<float> radii = GuideContactRadii(groom);
    std::vector<ContactGuide> contactGuides(count);
    std::vector<float> radiusList;
    for (std::uint32_t g = 0; g < count; ++g) {
        ContactGuide& c = contactGuides[g];
        const std::size_t n = start[g].x.size();
        c.mass.resize(n);
        for (std::size_t j = 0; j < n; ++j) c.mass[j] = std::max(fibre[rows[g] + j] / meanFibre, 1.0e-3f);
        c.radius = radii[g] * place.scale * o.contactRadius;
        double factor = 0.0;
        for (const float k : start[g].stiffness) factor += k;
        factor = start[g].stiffness.empty() ? 1.0 : factor / static_cast<double>(start[g].stiffness.size());
        c.stiffnessPerMass = static_cast<float>(std::pow(HAIR_ROD_REFERENCE_LENGTH, 4.0) * factor / settings.bendCompliance);
        radiusList.push_back(c.radius);
    }
    std::printf("%s: lock radius p10 %.2f p50 %.2f p90 %.2f max %.2f mm; bending reach in 1/60 s (median guide) %.1f cm\n", o.tag.c_str(),
        1000.0f * Percentile(radiusList, 0.1), 1000.0f * Percentile(radiusList, 0.5), 1000.0f * Percentile(radiusList, 0.9), 1000.0f * Percentile(radiusList, 1.0),
        100.0f * std::sqrt(std::sqrt(contactGuides[count / 2].stiffnessPerMass) / 60.0f));
    const int restFrames = static_cast<int>(std::lround(o.contactRest * 60.0f));
    const int shakeFrames = static_cast<int>(std::lround(o.contactShake * 60.0f));
    for (int on = o.contacts == 1 ? 1 : 0; on <= (o.contacts == 0 ? 0 : 1); ++on) {
        std::vector<Strand> guides = start;
        ContactWorld world;
        ContactSettings cs;
        cs.cell = o.contactCell;
        cs.reachScale = o.contactReach;
        cs.staticFriction = groom.material.staticFriction;
        cs.kineticFriction = groom.material.kineticFriction;
        double contactMs = 0.0, frameMs = 0.0;
        ContactStats last;
        double lift = 0.0, weight = 0.0;
        int sampled = 0;
        const HairQuat root0 = guides.empty() ? HairQuatIdentity() : guides[0].root;
        const auto measure = [&](const char* phase) {
            std::vector<float> drift;
            float fastest = 0.0f;
            int resting = 0, freePoints = 0;
            for (const Strand& s : guides) {
                fastest = std::max(fastest, FastestSpeed(s));
                for (std::size_t j = 2; j < s.x.size(); ++j) {
                    drift.push_back(Length(s.x[j] - s.rigid[j]));
                    ++freePoints;
                    if (NearestGap(s, s.x[j], settings) < 0.001f) ++resting;
                }
            }
            std::map<long long, int> perSegment;
            for (const GuideContact& c : world.contacts) {
                ++perSegment[(static_cast<long long>(c.a) << 8) | c.ia];
                ++perSegment[(static_cast<long long>(c.b) << 8) | c.ib];
            }
            int most = 0;
            for (const auto& [k, v] : perSegment) most = std::max(most, v);
            std::printf("%s contacts %s %s: drift median %.2f p95 %.2f max %.1f mm; fastest %.1f mm/s; contacts carry %.1f%% of the weight (last second); "
                        "%.1f%% of free points on a collider; %d contacts (%d loaded, %d sliding), most on a segment %d, %d segments touched; "
                        "busiest cell %d, candidates %lld, slots full %d; contact pass %.1f ms, frames %.1f ms a frame (CPU)\n",
                o.tag.c_str(), on ? "on" : "off", phase, 1000.0f * Percentile(drift, 0.5), 1000.0f * Percentile(drift, 0.95), 1000.0f * Percentile(drift, 1.0),
                1000.0f * fastest, weight > 0.0 ? 100.0 * lift / weight : 0.0, 100.0f * resting / std::max(freePoints, 1), last.contacts, last.loaded,
                last.sliding, most, static_cast<int>(perSegment.size()), last.busiestCell, last.candidates, last.slotsFull,
                contactMs / std::max(sampled, 1), frameMs / std::max(sampled, 1));
            std::fflush(stdout);
        };
        const auto run = [&](int frames, bool shake) {
            lift = weight = 0.0;
            contactMs = frameMs = 0.0;
            sampled = 0;
            for (int f = 0; f < frames; ++f) {
                const auto t0 = std::chrono::steady_clock::now();
                if (on) {
                    last = world.Step(guides, contactGuides, 1.0f / 60.0f, cs, settings.gravity, settings.substepSeconds);
                    if (f >= frames - 60) {
                        lift += last.lift;
                        weight += last.weight;
                    }
                }
                const auto t1 = std::chrono::steady_clock::now();
                HairQuat q = HairQuatIdentity();
                if (shake) q = Yaw(o.shakeDegrees * std::sin(2.0f * kPiF * o.shakeHz * static_cast<float>(f + 1) / 60.0f));
                ParallelFor(guides.size(), o.threads, [&](std::size_t g) {
                    Strand& s = guides[g];
                    Frame(s, settings, 1.0f / 60.0f, HairQuatMul(q, root0), s.offset, s.body, s.bodyOffset, 0, o.substeps);
                });
                const auto t2 = std::chrono::steady_clock::now();
                contactMs += std::chrono::duration<double, std::milli>(t1 - t0).count();
                frameMs += std::chrono::duration<double, std::milli>(t2 - t1).count();
                ++sampled;
            }
        };
        run(restFrames, false);
        measure("release");
        if (shakeFrames > 0) {
            run(shakeFrames, true);
            run(restFrames, false);
            measure("after shake");
        }
    }
    return 0;
}

int Check(const Options& o, Summary& summary)
{
    const auto wall0 = std::chrono::steady_clock::now();
    BuiltGroom groom;
    Placement place;
    std::string error;
    if (!BuildNamedGroom(o, groom, place, error)) {
        std::fprintf(stderr, "cannot build %s: %s\n", o.groom.c_str(), error.c_str());
        return 1;
    }
    const double buildSeconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - wall0).count();
    if (o.twistBonding >= 0.0f) groom.material.twistBondingExponent = o.twistBonding; // step S10d (hair.load physical's place)
    // The runtime's default rest state (HairRuntime::LoadGroom since step S4e): the inverse without colliders, stiffened to its bounds.
    RodInverseSettings inverseSettings;
    inverseSettings.metresPerUnit = place.scale;
    inverseSettings.stiffenToBounds = true;
    inverseSettings.compliances = RodCompliancesOf(groom.material);
    inverseSettings.staticFriction = groom.material.staticFriction;
    if (o.maxTwist > 0.0f) inverseSettings.maxTwist = o.maxTwist;
    std::vector<RodInverseStats> inverse;
    const auto rest0 = std::chrono::steady_clock::now();
    // --inverse-colliders 1: the inverse with the head's colliders (hair.load rod_inverse with hair_stress.cs's), in groom
    // space at the home pose, so hair lying on them leans on them; the runtime's default has none.
    std::vector<RodCollider> inverseColliders;
    if (o.inverseColliders) {
        const RodSettings colliderSettings = SettingsFor(o, groom, place);
        const HairQuat back = HairQuatConjugate(Yaw(place.yawDegrees));
        for (const Capsule& c : Colliders(colliderSettings)) {
            // Head-space capsules (the body ones at the home pose share the head's frame there), into groom space.
            inverseColliders.push_back({ HairQuatRotate(back, c.a) * (1.0f / place.scale), HairQuatRotate(back, c.b) * (1.0f / place.scale), c.radius / place.scale });
        }
        inverseSettings.margin = 0.002f;
    }
    const RodInverseApplyStats inverseStats = ApplyRodInverse(groom, inverseColliders, inverseSettings, nullptr, &inverse);
    const double restSeconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - rest0).count();
    // Step S6: the groom as the runtime loads it (hair.load's reply has the same checksum for the same inputs).
    const std::uint64_t checksum = BuiltGroomChecksum(groom);
    const GroomVariationStats variationStats = DescribeGuideVariation(groom);
    std::printf("%s: checksum %016llx; guide stiffness factor p5 %.3f p50 %.3f p95 %.3f, friction p5 %.3f p95 %.3f\n", o.tag.c_str(),
        static_cast<unsigned long long>(checksum), variationStats.stiffness[1], variationStats.stiffness[2], variationStats.stiffness[3],
        variationStats.friction[1], variationStats.friction[3]);
    const RodSettings settings = SettingsFor(o, groom, place);
    const std::uint32_t guideCount = o.limit > 0 ? std::min<std::uint32_t>(groom.GuideCount(), static_cast<std::uint32_t>(o.limit)) : groom.GuideCount();
    const std::vector<std::size_t> rows = GuideRestRows(groom);
    std::printf("%s: %zu strands, %u guides (%u checked), %zu points, %u guide points; built in %.1f s, rest state in %.1f s (%u rows stiffened, largest x%.1f)\n",
        o.tag.c_str(), groom.strands.size(), groom.GuideCount(), guideCount, groom.points.size(), static_cast<unsigned>(rows.back()), buildSeconds,
        restSeconds, inverseStats.boundStiffenedRows, inverseStats.boundLargestFactor);

    // The guides.
    std::vector<Strand> guides(guideCount);
    std::vector<Geometry> geometry(guideCount);
    std::vector<std::string> regions(guideCount);
    for (std::uint32_t rank = 0; rank < guideCount; ++rank) {
        const std::uint32_t strandIndex = groom.guideStrandIndices[rank];
        const std::vector<Float3> points = GuideRestPoints(groom, rank);
        guides[rank] = MakeStrand(points, std::span<const HairGuideRodRest>(groom.guideRodRest).subspan(rows[rank], points.size()),
            groom.rootBindings[strandIndex].restNormal, place);
        geometry[rank] = MeasureGeometry(guides[rank], settings);
        regions[rank] = Region(points[0], place.face);
    }
    if (o.contacts >= 0) return ContactRun(o, groom, place, settings, guides);
    // The sampled render strands (not guides), each with its own rest state as a guide would have it.
    std::vector<Sample> samples;
    {
        std::vector<std::uint32_t> candidates;
        for (std::uint32_t i = 0; i < groom.strands.size(); ++i) {
            const HairStrandRecord& r = groom.strands[i];
            if (r.rank < groom.GuideCount()) continue;
            bool usable = true;
            for (int k = 0; k < 3; ++k) usable = usable && (r.guideIndices[k] == HAIR_INVALID_INDEX || r.guideIndices[k] < guideCount);
            if (usable) candidates.push_back(i);
        }
        const std::size_t want = std::min<std::size_t>(candidates.size(), static_cast<std::size_t>(std::max(o.samples, 0)));
        samples.resize(want);
        ParallelFor(want, o.threads, [&](std::size_t k) {
            const std::uint32_t index = candidates[(k * candidates.size()) / want + (candidates.size() / want) / 2u];
            const HairStrandRecord& record = groom.strands[index];
            const HairClusterHeader& cluster = groom.clusters[record.clusterIndex];
            std::vector<Float3> render(HairStrandPointCount(cluster.vertexLevel));
            for (std::size_t i = 0; i < render.size(); ++i) render[i] = DecodeHairPointPosition(cluster, groom.points[record.pointOffset + i]);
            // As a guide it would be: its own geometry when the guides have one (the builder's ResampleGuide).
            std::vector<Float3> points = render;
            if (o.build.guideSegmentsPerTurn > 0.0f && !g_info.sourceStrandIndices.empty()) {
                GroomBuildSettings build = o.build;
                ResampleGuide(g_source, g_info.sourceStrandIndices[index], build, points);
            }
            const Float3 normal = groom.rootBindings[index].restNormal;
            std::vector<float> stiffness;
            RodRest rest;
            RodInverseStats stats;
            std::vector<HairGuideRodRest> packed;
            if (SolveGuideRestState(points, normal, inverseColliders, inverseSettings, stiffness, rest, stats)) {
                PackRodRest(rest, packed);
                for (std::size_t i = 0; i < packed.size(); ++i) packed[i].stiffness = stiffness[i] > 1.0f ? stiffness[i] : 0.0f;
            } else {
                packed.assign(points.size(), HairGuideRodRest{});
            }
            Sample& s = samples[k];
            s.strand = index;
            s.truth = MakeStrand(points, packed, normal, place);
            for (const Float3& p : render) s.renderRest.push_back(p * place.scale);
            s.restLength = PolylineLength(s.renderRest);
            s.window = CurlWindow(s.renderRest);
            for (int i = 0; i < 3; ++i) {
                s.guides[i] = record.guideIndices[i] == HAIR_INVALID_INDEX ? 0u : record.guideIndices[i];
                s.weights[i] = record.guideIndices[i] == HAIR_INVALID_INDEX ? 0.0f : record.guideWeights[i];
            }
        });
    }

    if (o.trace >= 0 && o.traceFrom >= 0 && static_cast<std::uint32_t>(o.trace) < guideCount) {
        g_traced = &guides[o.trace];
        g_substepHook = TraceHook;
    }
    // The protocol, frame by frame in lockstep (so the interpolation sees guides and samples at the same time).
    const Drive drive{ o.restSeconds, o.shakeDegrees, o.shakeHz, o.shakeCycles, o.afterSeconds };
    const int restFrames = static_cast<int>(std::lround(drive.restSeconds * 60.0f));
    const int shakeFrames = drive.shakeCycles > 0.0f ? static_cast<int>(std::ceil(drive.shakeCycles / drive.shakeHz * 60.0f)) : 0;
    const int totalFrames = restFrames + shakeFrames + static_cast<int>(std::lround(drive.afterSeconds * 60.0f));
    std::vector<RunStats> runs(guideCount);
    {
        // Each strand's run is independent; the interpolation needs the guides' state at each frame, so the guides and
        // samples go through the protocol in chunks of frames together. A strand keeps its own coroutine-free state: run
        // one frame at a time with RunStrand's arithmetic inline.
        struct Live {
            HairQuat root0;
            Float3 offset0;
            RunStats r;
            double restUnits = 0.0, shakeUnits = 0.0, restSubsteps = 0.0, shakeSubsteps = 0.0;
        };
        std::vector<Live> live(guideCount);
        std::vector<Live> liveSamples(samples.size());
        for (std::uint32_t g = 0; g < guideCount; ++g) live[g] = Live{ guides[g].root, guides[g].offset, {} };
        for (std::size_t k = 0; k < samples.size(); ++k) liveSamples[k] = Live{ samples[k].truth.root, samples[k].truth.offset, {} };
        const auto step = [&](Strand& s, Live& l, int f, HairQuat q) {
            const int phase = f < restFrames ? 0 : f < restFrames + shakeFrames ? 1 : 2;
            const bool traced = o.trace >= 0 && &s == &guides[o.trace] && f >= o.traceFrom && f <= o.traceTo;
            if (traced) std::printf("    frame %d substeps:\n", f);
            const FrameResult fr = Frame(s, settings, 1.0f / 60.0f, HairQuatMul(q, l.root0), l.offset0, s.body, s.bodyOffset, 0, o.substeps);
            RunStats& r = l.r;
            if (fr.nonfiniteReset) { // Frame put it back on its rest pose (the shader's guard): counted, and it goes on
                r.finite = false;
                ++r.resets;
            }
            int at = 0;
            const float speed = FastestSpeed(s, &at);
            const double points = static_cast<double>(s.x.size());
            r.substepsMax = std::max(r.substepsMax, fr.substeps);
            r.iterations += fr.iterations;
            r.resolves += fr.resolves;
            r.substeps += fr.substeps;
            if (&s == &guides[std::max(o.trace, 0)] && o.trace >= 0) {
                std::printf("    trace %d frame %d phase %d: %d substeps, fastest %.4f m/s at point %d, drift %.3f mm, strain peak %.4f%%\n", o.trace, f, phase,
                    fr.substeps, speed, at, 1000.0f * Drift(s), 100.0f * fr.peakStrain);
            }
            if (phase == 0) {
                if (speed > r.restSpeedMax) { r.restSpeedMax = speed; r.restSpeedFrame = f; r.restSpeedPoint = at; }
                r.restStrainMax = std::max(r.restStrainMax, fr.peakStrain);
                if (f == 0) r.firstFrameStrain = fr.peakStrain;
                l.restUnits += fr.substeps * points;
                l.restSubsteps += fr.substeps;
                if (f == restFrames - 1) { r.restSpeedEnd = speed; r.restDrift = Drift(s); }
            } else {
                if (phase == 1) {
                    r.shakeSpeedMax = std::max(r.shakeSpeedMax, speed);
                    r.shakeStrainMax = std::max(r.shakeStrainMax, fr.peakStrain);
                }
                l.shakeUnits += fr.substeps * points;
                l.shakeSubsteps += fr.substeps;
            }
            if (f == totalFrames - 1) {
                r.endSpeed = speed;
                r.endDrift = Drift(s);
            }
        };
        for (int f = 0; f < totalFrames; ++f) {
            HairQuat q = HairQuatIdentity();
            if (f >= restFrames && f < restFrames + shakeFrames) {
                const float t = static_cast<float>(f - restFrames + 1) / 60.0f;
                q = Yaw(drive.shakeDegrees * std::sin(2.0f * kPiF * drive.shakeHz * t));
            }
            ParallelFor(guideCount + samples.size(), o.threads, [&](std::size_t i) {
                if (i < guideCount) step(guides[i], live[i], f, q);
                else step(samples[i - guideCount].truth, liveSamples[i - guideCount], f, q);
            });
            // The interpolation error: at the release's end, and every frame of the motion.
            const bool motion = f >= restFrames && f < restFrames + shakeFrames;
            // Step S8b: frame skinning and guided interpolation against the reference, and their stillness at rest.
            const bool stillFrame = f == restFrames - 2 || f == restFrames - 1 || f == totalFrames - 2 || f == totalFrames - 1;
            if (f == restFrames - 1 || motion || stillFrame) {
                const HairQuat head = HairQuatMul(q, Yaw(place.yawDegrees));
                ParallelFor(samples.size(), o.threads, [&](std::size_t k) {
                    Sample& s = samples[k];
                    if (!liveSamples[k].r.finite) return;
                    for (int i = 0; i < 3; ++i) if (s.weights[i] > 0.0f && !live[s.guides[i]].r.finite) return;
                    const std::vector<Float3> skinned = SkinnedStrand(s, guides, head, place.home);
                    const std::vector<Float3> guided = GuidedStrand(s, guides, head, place.home, skinned, settings, &s.penalties);
                    const std::vector<Float3> truth = TruthStrand(s, head, place.home);
                    if (f == restFrames - 1 || motion) {
                        ShapeStats* into = motion ? s.motion : s.rest;
                        Accumulate(into[0], MeasureShape(skinned, truth, s.restLength, s.window, s.truth, settings));
                        Accumulate(into[1], MeasureShape(guided, truth, s.restLength, s.window, s.truth, settings));
                        Accumulate(into[2], MeasureShape(truth, truth, s.restLength, s.window, s.truth, settings));
                    }
                    if (f == restFrames - 1 || f == totalFrames - 1) {
                        const int at = f == restFrames - 1 ? 0 : 1;
                        double a = 0.0, b = 0.0;
                        for (std::size_t p = 0; p < skinned.size() && !s.lastSkinned.empty(); ++p) {
                            a += Length(skinned[p] - s.lastSkinned[p]);
                            b += Length(guided[p] - s.lastGuided[p]);
                        }
                        s.still[at][0] = a / skinned.size();
                        s.still[at][1] = b / skinned.size();
                    }
                    s.lastSkinned = skinned;
                    s.lastGuided = guided;
                });
            }
            if (f == restFrames - 1 || motion) {
                const HairQuat head = HairQuatMul(q, Yaw(place.yawDegrees));
                ParallelFor(samples.size(), o.threads, [&](std::size_t k) {
                    Sample& s = samples[k];
                    if (!liveSamples[k].r.finite) return;
                    bool guidesFinite = true;
                    for (int i = 0; i < 3; ++i) guidesFinite = guidesFinite && (s.weights[i] <= 0.0f || live[s.guides[i]].r.finite);
                    if (!guidesFinite) return;
                    const float e = InterpolationError(s, guides, head, place.home);
                    if (f == restFrames - 1) s.errorRest = e;
                    else {
                        s.motionSum += e;
                        ++s.motionFrames;
                        s.errorMotionMax = std::max(s.errorMotionMax, e);
                    }
                });
            }
            if ((f + 1) % 60 == 0) std::printf("  %.1f s simulated (%.0f s wall)\n", (f + 1) / 60.0, std::chrono::duration<double>(std::chrono::steady_clock::now() - wall0).count());
        }
        for (std::uint32_t g = 0; g < guideCount; ++g) {
            Live& l = live[g];
            l.r.pointSubstepsRest = restFrames > 0 ? l.restUnits / restFrames : 0.0;
            l.r.pointSubstepsShake = totalFrames > restFrames ? l.shakeUnits / (totalFrames - restFrames) : 0.0;
            l.r.substepsRestMean = restFrames > 0 ? static_cast<float>(l.restSubsteps / restFrames) : 0.0f;
            l.r.substepsShakeMean = totalFrames > restFrames ? static_cast<float>(l.shakeSubsteps / (totalFrames - restFrames)) : 0.0f;
            runs[g] = l.r;
        }
        for (Sample& s : samples) s.errorMotion = s.motionFrames > 0 ? static_cast<float>(s.motionSum / s.motionFrames) : 0.0f;
    }

    // --scan a,b,c: every guide through the protocol again at each fixed substep count, and the fewest that does not blow
    // up (strain above 5% at a substep's end, the fastest point above 5 m/s, or a non-finite point): the substeps its
    // segments and stiffness need. One line a guide into <tag>_scan.csv with its geometry, for the criterion's fit.
    if (!o.scan.empty()) {
        const std::size_t counts = o.scan.size();
        std::vector<char> blew(guideCount * counts, 0);
        ParallelFor(guideCount * counts, o.threads, [&](std::size_t i) {
            const std::uint32_t g = static_cast<std::uint32_t>(i / counts);
            const int substeps = o.scan[i % counts];
            const std::vector<Float3> points = GuideRestPoints(groom, g);
            Strand s = MakeStrand(points, std::span<const HairGuideRodRest>(groom.guideRodRest).subspan(rows[g], points.size()),
                groom.rootBindings[groom.guideStrandIndices[g]].restNormal, place);
            RodSettings v = settings;
            v.substepSeconds = 1.0f / (60.0f * substeps);
            bool blown = false;
            const Drive d{ o.restSeconds, o.shakeDegrees, o.shakeHz, o.shakeCycles, std::min(o.afterSeconds, 1.0f) };
            const RunStats r = RunStrand(s, v, d, substeps, [&](int, int, HairQuat) {});
            blown = !r.finite || r.restStrainMax > 0.05f || r.shakeStrainMax > 0.05f || r.restSpeedMax > 5.0f || r.shakeSpeedMax > 20.0f;
            blew[i] = blown ? 1 : 0;
        });
        FILE* csv = std::fopen((o.out + "/" + o.tag + "_scan.csv").c_str(), "w");
        std::fprintf(csv, "rank,points,seg_min_mm,seg_median_mm,seg_max_mm,ratio_min_neighbour,hairpins,turn_max_deg,stiffen_max,needed");
        for (int c : o.scan) std::fprintf(csv, ",blew_%d", c);
        std::fprintf(csv, "\n");
        std::map<int, int> neededCount;
        for (std::uint32_t g = 0; g < guideCount; ++g) {
            int needed = -1;
            for (std::size_t c = 0; c < counts; ++c) {
                bool stableFromHere = true;
                for (std::size_t d = c; d < counts; ++d) stableFromHere = stableFromHere && !blew[g * counts + d];
                if (stableFromHere) { needed = o.scan[c]; break; }
            }
            ++neededCount[needed];
            // The shortest segment against its longer neighbour.
            const Strand& s = guides[g];
            float ratio = 1.0f;
            for (std::size_t k = 0; k + 1 < s.rest.size(); ++k) {
                const float l = Length(s.rest[k + 1] - s.rest[k]);
                const float before = k > 0 ? Length(s.rest[k] - s.rest[k - 1]) : l;
                const float after = k + 2 < s.rest.size() ? Length(s.rest[k + 2] - s.rest[k + 1]) : l;
                ratio = std::min(ratio, l / std::max(std::max(before, after), 1.0e-9f));
            }
            float stiffenMax = 1.0f;
            for (float f : s.stiffness) stiffenMax = std::max(stiffenMax, f);
            std::fprintf(csv, "%u,%zu,%.4f,%.4f,%.4f,%.4f,%d,%.2f,%.3f,%d", g, s.x.size(), 1000.0f * geometry[g].segMin, 1000.0f * geometry[g].segMedian,
                1000.0f * geometry[g].segMax, ratio, geometry[g].hairpins, geometry[g].turnMax, stiffenMax, needed);
            for (std::size_t c = 0; c < counts; ++c) std::fprintf(csv, ",%d", blew[g * counts + c]);
            std::fprintf(csv, "\n");
        }
        std::fclose(csv);
        for (const auto& [needed, count] : neededCount) std::printf("  scan: %d guides need %d substeps%s\n", count, needed, needed < 0 ? " (none scanned is stable)" : "");
    }

    // Why the bursting guides burst: the release again with the colliders off, at 16 substeps, and both.
    std::vector<std::string> cause(guideCount);
    std::vector<float> ablations(guideCount * 3u, 0.0f);
    std::vector<std::uint32_t> bursting;
    for (std::uint32_t g = 0; g < guideCount; ++g) if (runs[g].restSpeedMax > o.burst) bursting.push_back(g);
    if (o.ablate && !bursting.empty()) {
        ParallelFor(bursting.size() * 3u, o.threads, [&](std::size_t i) {
            const std::uint32_t g = bursting[i / 3u];
            const int variant = static_cast<int>(i % 3u);
            const std::vector<Float3> points = GuideRestPoints(groom, g);
            Strand s = MakeStrand(points, std::span<const HairGuideRodRest>(groom.guideRodRest).subspan(rows[g], points.size()),
                groom.rootBindings[groom.guideStrandIndices[g]].restNormal, place);
            RodSettings v = settings;
            int substeps = o.substeps;
            if (variant == 0 || variant == 2) v.head = false;
            if (variant >= 1) substeps = 16;
            v.substepSeconds = 1.0f / (60.0f * substeps);
            const Drive rest{ o.restSeconds, 0.0f, 1.0f, 0.0f, 0.0f };
            ablations[g * 3u + variant] = RunStrand(s, v, rest, substeps, [](int, int, HairQuat) {}).restSpeedMax;
        });
        for (std::uint32_t g : bursting) {
            const bool noContact = ablations[g * 3u] <= o.burst, moreSteps = ablations[g * 3u + 1] <= o.burst, both = ablations[g * 3u + 2] <= o.burst;
            cause[g] = noContact && moreSteps ? "contact_or_step" : noContact ? "contact" : moreSteps ? "step" : both ? "contact_and_step" : "rest_state";
        }
    }

    // Per-guide interpolation error: the strands it drives, weighted.
    std::vector<double> errorSum(guideCount, 0.0), errorMotionSum(guideCount, 0.0), errorWeight(guideCount, 0.0);
    for (const Sample& s : samples) {
        for (int i = 0; i < 3; ++i) {
            if (s.weights[i] <= 0.0f) continue;
            errorSum[s.guides[i]] += s.weights[i] * s.errorRest;
            errorMotionSum[s.guides[i]] += s.weights[i] * s.errorMotion;
            errorWeight[s.guides[i]] += s.weights[i];
        }
    }

    // Cost model (calibrated against the GPU profiler's Hair::Simulate, docs/hair.md S4f): a guide costs its points times
    // its substeps (a frame's mean), at kCostA ns each, and kCostB ns more each times the share of substeps in which some
    // guide of its wave of 32 (rank order, as the dispatch groups them) solves again: the wave waits for that guide.
    const double costA = std::getenv("HAIR_CHECK_NS_A") ? std::atof(std::getenv("HAIR_CHECK_NS_A")) : kCostA;
    const double costB = std::getenv("HAIR_CHECK_NS_B") ? std::atof(std::getenv("HAIR_CHECK_NS_B")) : kCostB;
    const auto waveCost = [&](bool shake) {
        double sum = 0.0, plain = 0.0;
        for (std::uint32_t w = 0; w < guideCount; w += 32u) {
            double resolves = 0.0, substeps = 0.0, units = 0.0;
            for (std::uint32_t g = w; g < std::min(guideCount, w + 32u); ++g) {
                units += shake ? runs[g].pointSubstepsShake : runs[g].pointSubstepsRest;
                resolves += runs[g].resolves;
                substeps += runs[g].substeps;
            }
            const double share = 1.0 - std::pow(1.0 - std::min(resolves / std::max(substeps, 1.0), 1.0), 32.0);
            sum += units * (costA + costB * share);
            plain += units;
        }
        return std::pair<double, double>(sum, plain);
    };
    const auto [restWave, restPlain] = waveCost(false);
    const auto [shakeWave, shakePlain] = waveCost(true);
    const double nsPerUnit = 1.0; // restWave and shakeWave are ns

    // Write the per-guide file.
    std::filesystem::create_directories(o.out);
    const std::string base = o.out + "/" + o.tag;
    const std::vector<std::string> columns = { "rank", "level", "points", "region", "length_mm", "seg_min_mm", "seg_median_mm", "seg_max_mm",
        "short_segments", "hairpins", "turn_max_deg", "turn_total_rad", "inside_points", "inside_depth_mm", "pin_gap_mm", "residual_force",
        "residual_torque", "largest_shift", "bounds_active", "stiffen_max", "stiffened_rows", "rest_speed_max", "rest_speed_frame",
        "rest_speed_point", "rest_speed_end", "rest_strain_max", "first_frame_strain", "rest_drift_mm", "shake_speed_max", "shake_strain_max",
        "end_speed", "end_drift_mm", "finite", "substeps_rest", "substeps_shake", "substeps_max", "cost_rest", "cost_shake", "burst", "cause",
        "speed_no_contact", "speed_16_substeps", "speed_both", "interp_error_mm", "interp_error_motion_mm",
        "var_stiffness", "var_stiffness_rel", "var_friction", "var_mass" };
    std::vector<std::vector<std::string>> table(guideCount);
    std::vector<std::vector<float>> numeric(guideCount);
    for (std::uint32_t g = 0; g < guideCount; ++g) {
        const Geometry& geo = geometry[g];
        const RunStats& r = runs[g];
        const RodInverseStats& inv = g < inverse.size() ? inverse[g] : RodInverseStats{};
        float stiffenMax = 1.0f;
        int stiffened = 0;
        for (std::size_t i = 2; i < guides[g].stiffness.size(); ++i) {
            stiffenMax = std::max(stiffenMax, guides[g].stiffness[i]);
            stiffened += guides[g].stiffness[i] > 1.0f ? 1 : 0;
        }
        const float e = errorWeight[g] > 0.0 ? static_cast<float>(1000.0 * errorSum[g] / errorWeight[g]) : -1.0f;
        const float em = errorWeight[g] > 0.0 ? static_cast<float>(1000.0 * errorMotionSum[g] / errorWeight[g]) : -1.0f;
        numeric[g] = { static_cast<float>(g), static_cast<float>(groom.guideBindings[g].level), static_cast<float>(guides[g].x.size()), 0.0f,
            1000.0f * geo.length, 1000.0f * geo.segMin, 1000.0f * geo.segMedian, 1000.0f * geo.segMax, static_cast<float>(geo.shortSegments),
            static_cast<float>(geo.hairpins), geo.turnMax, geo.turnTotal, static_cast<float>(geo.insidePoints), 1000.0f * geo.insideDepth,
            1000.0f * geo.pinGap, inv.forceResidual, inv.torqueResidual, inv.largestShift, static_cast<float>(inv.boundsActive), stiffenMax,
            static_cast<float>(stiffened), r.restSpeedMax, static_cast<float>(r.restSpeedFrame), static_cast<float>(r.restSpeedPoint), r.restSpeedEnd,
            r.restStrainMax, r.firstFrameStrain, 1000.0f * r.restDrift, r.shakeSpeedMax, r.shakeStrainMax, r.endSpeed, 1000.0f * r.endDrift,
            r.finite ? 1.0f : 0.0f, r.substepsRestMean, r.substepsShakeMean, static_cast<float>(r.substepsMax), static_cast<float>(r.pointSubstepsRest),
            static_cast<float>(r.pointSubstepsShake), r.restSpeedMax > o.burst ? 1.0f : 0.0f, 0.0f, ablations[g * 3u], ablations[g * 3u + 1],
            ablations[g * 3u + 2], e, em };
        // Step S6: the guide's material factors (its smallest row stiffness, the stiffening to the bounds raising some rows),
        // and the stiffness on a log scale for the guide view (0 at a half, 0.5 at 1, 1 at twice).
        const std::size_t row0 = rows[g];
        float materialStiffness = 1.0e30f;
        for (std::size_t i = row0 + 2u; i < rows[g + 1u]; ++i) {
            const float f = groom.guideRodRest[i].stiffness;
            materialStiffness = std::min(materialStiffness, f > 0.0f ? f : 1.0f);
        }
        if (materialStiffness > 1.0e29f) materialStiffness = 1.0f;
        const HairGuideRodRest& first = groom.guideRodRest[row0];
        numeric[g].push_back(materialStiffness);
        numeric[g].push_back(std::clamp(0.5f + 0.5f * std::log(materialStiffness) / std::log(2.0f), 0.0f, 1.0f));
        numeric[g].push_back(first.friction > 0.0f ? first.friction : 1.0f);
        numeric[g].push_back(first.mass > 0.0f ? first.mass : 1.0f);
    }
    {
        FILE* csv = std::fopen((base + "_guides.csv").c_str(), "w");
        if (!csv) {
            std::fprintf(stderr, "cannot write %s_guides.csv\n", base.c_str());
            return 1;
        }
        for (std::size_t c = 0; c < columns.size(); ++c) std::fprintf(csv, "%s%s", c ? "," : "", columns[c].c_str());
        std::fprintf(csv, "\n");
        for (std::uint32_t g = 0; g < guideCount; ++g) {
            for (std::size_t c = 0; c < columns.size(); ++c) {
                if (c) std::fprintf(csv, ",");
                if (columns[c] == "region") std::fprintf(csv, "%s", regions[g].c_str());
                else if (columns[c] == "cause") std::fprintf(csv, "%s", cause[g].empty() ? "-" : cause[g].c_str());
                else std::fprintf(csv, "%.6g", numeric[g][c]);
            }
            std::fprintf(csv, "\n");
        }
        std::fclose(csv);
    }
    // The guides as coloured polylines at rest (groom space, metres), coloured by --ply-metric over its 95th percentile.
    {
        std::size_t column = 0;
        for (std::size_t c = 0; c < columns.size(); ++c) if (columns[c] == o.plyMetric) column = c;
        std::vector<float> values;
        for (std::uint32_t g = 0; g < guideCount; ++g) values.push_back(numeric[g][column]);
        const float top = std::max(Percentile(values, 0.95), 1.0e-12f);
        std::size_t vertices = 0, edges = 0;
        for (const Strand& s : guides) { vertices += s.rest.size(); edges += s.rest.size() - 1u; }
        FILE* ply = std::fopen((base + "_guides.ply").c_str(), "w");
        if (ply) {
            std::fprintf(ply, "ply\nformat ascii 1.0\ncomment HairGroomCheck %s coloured by %s (red at %.4g, the 95th percentile)\n", o.tag.c_str(), o.plyMetric.c_str(), top);
            std::fprintf(ply, "element vertex %zu\nproperty float x\nproperty float y\nproperty float z\nproperty uchar red\nproperty uchar green\nproperty uchar blue\n", vertices);
            std::fprintf(ply, "element edge %zu\nproperty int vertex1\nproperty int vertex2\nend_header\n", edges);
            for (std::uint32_t g = 0; g < guideCount; ++g) {
                int r, gg, b;
                Colour(numeric[g][column] / top, r, gg, b);
                for (const Float3& p : guides[g].rest) std::fprintf(ply, "%.6f %.6f %.6f %d %d %d\n", p.x, p.y, p.z, r, gg, b);
            }
            std::size_t first = 0;
            for (const Strand& s : guides) {
                for (std::size_t i = 0; i + 1 < s.rest.size(); ++i) std::fprintf(ply, "%zu %zu\n", first + i, first + i + 1);
                first += s.rest.size();
            }
            std::fclose(ply);
        }
    }

    // The report.
    std::vector<float> restSpeed, shakeStrain, endSpeed, interpRest, interpMotion, interpMotionMax, segMin, firstStrain;
    int burstCount = 0, lingerCount = 0, nonFinite = 0, insideGuides = 0, hairpinGuides = 0, shortGuides = 0;
    std::map<std::string, int> causes;
    struct RegionStats { int guides = 0, bursts = 0, lingering = 0; double cost = 0.0, error = 0.0; int errorCount = 0; double points = 0.0; };
    std::map<std::string, RegionStats> perRegion;
    for (std::uint32_t g = 0; g < guideCount; ++g) {
        const RunStats& r = runs[g];
        restSpeed.push_back(r.restSpeedMax);
        shakeStrain.push_back(r.shakeStrainMax);
        endSpeed.push_back(r.endSpeed);
        segMin.push_back(geometry[g].segMin);
        firstStrain.push_back(r.firstFrameStrain);
        const bool b = r.restSpeedMax > o.burst, l = r.endSpeed > o.linger;
        burstCount += b ? 1 : 0;
        lingerCount += l ? 1 : 0;
        nonFinite += r.finite ? 0 : 1;
        insideGuides += geometry[g].insidePoints > 0 ? 1 : 0;
        hairpinGuides += geometry[g].hairpins > 0 ? 1 : 0;
        shortGuides += geometry[g].shortSegments > 0 ? 1 : 0;
        if (b) ++causes[cause[g].empty() ? "unknown" : cause[g]];
        RegionStats& rs = perRegion[regions[g]];
        ++rs.guides;
        rs.bursts += b ? 1 : 0;
        rs.lingering += l ? 1 : 0;
        rs.cost += r.pointSubstepsShake;
        rs.points += static_cast<double>(guides[g].x.size());
        if (errorWeight[g] > 0.0) { rs.error += errorSum[g] / errorWeight[g]; ++rs.errorCount; }
    }
    for (const Sample& s : samples) {
        interpRest.push_back(s.errorRest);
        interpMotion.push_back(s.errorMotion);
        interpMotionMax.push_back(s.errorMotionMax);
    }
    FILE* json = std::fopen((base + ".json").c_str(), "w");
    if (!json) return 1;
    std::fprintf(json, "{\n  \"groom\": \"%s\", \"tag\": \"%s\", \"strands\": %zu, \"guides\": %u, \"checked\": %u, \"guide_points\": %zu, \"points\": %zu,\n",
        o.groom.c_str(), o.tag.c_str(), groom.strands.size(), groom.GuideCount(), guideCount, rows.back(), groom.points.size());
    std::fprintf(json, "  \"settings\": {\"pull\": %g, \"stick\": %d, \"friction_solve\": %d, \"substeps\": %d, \"body\": %d, \"head_radius_m\": %g, \"rest_s\": %g, \"shake\": [%g, %g, %g], \"after_s\": %g, \"samples\": %zu},\n",
        o.pull, o.stick ? 1 : 0, o.frictionSolve ? 1 : 0, o.substeps, place.body ? 1 : 0, place.headRadius, o.restSeconds, o.shakeDegrees, o.shakeHz,
        o.shakeCycles, o.afterSeconds, samples.size());
    {
        const GroomVariationSettings& v = o.build.variation;
        std::fprintf(json, "  \"variation\": {\"seed\": %u, \"radius\": %g, \"modulus\": %g, \"friction\": %g, \"curl_amplitude\": %g, \"curl_phase\": %g, "
            "\"correlation_length\": %g, \"clump_share\": %g, \"checksum\": \"%016llx\", \"stiffness_p5_p50_p95\": [%g, %g, %g], \"friction_p5_p50_p95\": [%g, %g, %g]},\n",
            v.seed, v.radius, v.modulus, v.friction, v.curlAmplitude, v.curlPhase, v.correlationLength, v.clumpShare, static_cast<unsigned long long>(checksum),
            variationStats.stiffness[1], variationStats.stiffness[2], variationStats.stiffness[3], variationStats.friction[1], variationStats.friction[2],
            variationStats.friction[3]);
    }
    std::fprintf(json, "  \"rest_state\": {\"stiffened_rows\": %u, \"largest_factor\": %g, \"bounded_guides\": %u, \"force_residual_max\": %g, \"seconds\": %.2f},\n",
        inverseStats.boundStiffenedRows, inverseStats.boundLargestFactor, inverseStats.boundedGuides, inverseStats.forceResidualMax, restSeconds);
    std::fprintf(json, "  \"geometry\": {\"segment_min_mm\": {\"min\": %g, \"p5\": %g, \"median\": %g}, \"guides_with_short_segments\": %d, \"guides_with_hairpins\": %d, \"guides_starting_inside\": %d},\n",
        1000.0f * Percentile(segMin, 0.0), 1000.0f * Percentile(segMin, 0.05), 1000.0f * Percentile(segMin, 0.5), shortGuides, hairpinGuides, insideGuides);
    std::fprintf(json, "  \"release\": {\"burst_threshold\": %g, \"bursting\": %d, \"speed_max\": {\"median\": %g, \"p95\": %g, \"p99\": %g, \"max\": %g}, \"first_frame_strain_p99\": %g, \"causes\": {",
        o.burst, burstCount, Percentile(restSpeed, 0.5), Percentile(restSpeed, 0.95), Percentile(restSpeed, 0.99), Percentile(restSpeed, 1.0), Percentile(firstStrain, 0.99));
    bool firstCause = true;
    for (const auto& [name, count] : causes) {
        std::fprintf(json, "%s\"%s\": %d", firstCause ? "" : ", ", name.c_str(), count);
        firstCause = false;
    }
    std::fprintf(json, "}},\n");
    std::fprintf(json, "  \"shake\": {\"strain_max\": {\"median\": %g, \"p99\": %g, \"max\": %g}, \"lingering\": %d, \"end_speed\": {\"median\": %g, \"p99\": %g, \"max\": %g}, \"non_finite\": %d},\n",
        Percentile(shakeStrain, 0.5), Percentile(shakeStrain, 0.99), Percentile(shakeStrain, 1.0), lingerCount, Percentile(endSpeed, 0.5),
        Percentile(endSpeed, 0.99), Percentile(endSpeed, 1.0), nonFinite);
    std::fprintf(json, "  \"interpolation_mm\": {\"rest\": {\"median\": %g, \"p95\": %g, \"max\": %g}, \"motion\": {\"median\": %g, \"p95\": %g, \"max\": %g}, \"motion_peak\": {\"p95\": %g, \"max\": %g}},\n",
        1000.0f * Percentile(interpRest, 0.5), 1000.0f * Percentile(interpRest, 0.95), 1000.0f * Percentile(interpRest, 1.0), 1000.0f * Percentile(interpMotion, 0.5),
        1000.0f * Percentile(interpMotion, 0.95), 1000.0f * Percentile(interpMotion, 1.0), 1000.0f * Percentile(interpMotionMax, 0.95), 1000.0f * Percentile(interpMotionMax, 1.0));
    double iterations = 0.0, resolves = 0.0, substeps = 0.0;
    int resetsTotal = 0;
    for (const RunStats& r : runs) { iterations += r.iterations; resolves += r.resolves; substeps += r.substeps; resetsTotal += r.resets; }
    std::fprintf(json, "  \"solver\": {\"twist_iterations_per_substep\": %.3f, \"resolves_per_substep\": %.4f, \"substeps_per_guide_frame\": %.3f, \"nonfinite_resets\": %d},\n",
        iterations / std::max(substeps, 1.0), resolves / std::max(substeps, 1.0), substeps / std::max(1.0, static_cast<double>(guideCount) * totalFrames), resetsTotal);
    std::fprintf(json, "  \"cost\": {\"point_substeps_rest\": %.0f, \"point_substeps_shake\": %.0f, \"model_ns_rest\": %.0f, \"model_ns_shake\": %.0f, \"ns_a\": %g, \"predicted_ms_rest\": %.2f, \"predicted_ms_shake\": %.2f},\n",
        restPlain, shakePlain, restWave, shakeWave, costA, restWave * nsPerUnit * 1e-6, shakeWave * nsPerUnit * 1e-6);
    std::fprintf(json, "  \"regions\": {");
    bool firstRegion = true;
    for (const auto& [name, rs] : perRegion) {
        std::fprintf(json, "%s\n    \"%s\": {\"guides\": %d, \"bursting\": %d, \"lingering\": %d, \"points_mean\": %.1f, \"point_substeps_mean\": %.0f, \"interp_error_mm\": %.3f}",
            firstRegion ? "" : ",", name.c_str(), rs.guides, rs.bursts, rs.lingering, rs.points / std::max(rs.guides, 1), rs.cost / std::max(rs.guides, 1),
            rs.errorCount ? 1000.0 * rs.error / rs.errorCount : -1.0);
        firstRegion = false;
    }
    std::fprintf(json, "\n  },\n  \"bursting\": [");
    std::vector<std::uint32_t> worst = bursting;
    std::sort(worst.begin(), worst.end(), [&](std::uint32_t a, std::uint32_t b) { return runs[a].restSpeedMax > runs[b].restSpeedMax; });
    for (std::size_t i = 0; i < std::min<std::size_t>(worst.size(), 40u); ++i) {
        const std::uint32_t g = worst[i];
        const RunStats& r = runs[g];
        std::fprintf(json, "%s\n    {\"rank\": %u, \"region\": \"%s\", \"speed\": %g, \"frame\": %d, \"point\": %d, \"cause\": \"%s\", \"no_contact\": %g, \"substeps_16\": %g, \"both\": %g, "
                           "\"seg_min_mm\": %g, \"hairpins\": %d, \"inside_points\": %d, \"inside_depth_mm\": %g, \"stiffen_max\": %g, \"first_frame_strain\": %g, \"finite\": %d}",
            i ? "," : "", g, regions[g].c_str(), r.restSpeedMax, r.restSpeedFrame, r.restSpeedPoint, cause[g].c_str(), ablations[g * 3u], ablations[g * 3u + 1],
            ablations[g * 3u + 2], 1000.0f * geometry[g].segMin, geometry[g].hairpins, geometry[g].insidePoints, 1000.0f * geometry[g].insideDepth,
            numeric[g][19], r.firstFrameStrain, r.finite ? 1 : 0);
    }
    const double wallSeconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - wall0).count();
    // Step S8b: skinned against guided, per sample over the motion (means a frame), then over the samples.
    {
        const char* names[3] = { "skinned", "guided", "reference" };
        std::fprintf(json, "\n  ],\n  \"pgi\": {\"drift\": %g, \"penalty\": %g, \"margin\": %g, \"transfer\": \"%s\"",
            g_pgi.drift, g_pgi.penalty, g_pgi.margin, g_pgi.transfer == HAIR_PGI_TRANSFER_FORCE ? "force" : g_pgi.transfer == HAIR_PGI_TRANSFER_FRAMES ? "frames" : "joints");
        int penalties = 0;
        for (const Sample& s : samples) penalties += s.penalties;
        std::fprintf(json, ", \"penalty_solves\": %d", penalties);
        for (int phase = 0; phase < 2; ++phase) {
            for (int m = 0; m < 3; ++m) {
                std::vector<float> error, length, amplitude, turning, depth;
                double inside = 0.0, depthSum = 0.0, points = 0.0, frames = 0.0;
                for (const Sample& s : samples) {
                    const ShapeStats& st = phase == 0 ? s.rest[m] : s.motion[m];
                    const double n = phase == 0 ? 1.0 : std::max(s.motionFrames, 1);
                    error.push_back(static_cast<float>(st.error / n));
                    length.push_back(static_cast<float>(st.length / n));
                    amplitude.push_back(static_cast<float>(st.amplitude / n));
                    turning.push_back(static_cast<float>(st.turning / n));
                    depth.push_back(static_cast<float>(st.depth));
                    inside += st.inside;
                    depthSum += st.depthSum;
                    points += st.pointsInside;
                    frames += n;
                }
                std::fprintf(json, ",\n    \"%s_%s\": {\"error_mm\": [%g, %g], \"length_error\": [%g, %g], \"curl_amplitude\": [%g, %g, %g], \"turn_error_deg\": [%g, %g], "
                                   "\"inside_share\": %g, \"depth_mean_mm\": %g, \"depth_max_mm\": [%g, %g]}",
                    phase == 0 ? "rest" : "motion", names[m], 1000.0f * Percentile(error, 0.5), 1000.0f * Percentile(error, 0.95), Percentile(length, 0.5),
                    Percentile(length, 0.95), Percentile(amplitude, 0.05), Percentile(amplitude, 0.5), Percentile(amplitude, 0.95),
                    Percentile(turning, 0.5) * 180.0f / kPiF, Percentile(turning, 0.95) * 180.0f / kPiF, inside / std::max(frames, 1.0),
                    points > 0.0 ? 1000.0 * depthSum / points : 0.0, 1000.0f * Percentile(depth, 0.95), 1000.0f * Percentile(depth, 1.0));
                std::printf("  %s %-9s error %.2f / %.2f mm, length %.4f / %.4f, curl amplitude %.3f [%.3f, %.3f], turn %.2f deg, inside %.4f, depth mean %.2f max %.2f mm\n",
                    phase == 0 ? "rest  " : "motion", names[m], 1000.0f * Percentile(error, 0.5), 1000.0f * Percentile(error, 0.95), Percentile(length, 0.5),
                    Percentile(length, 0.95), Percentile(amplitude, 0.5), Percentile(amplitude, 0.05), Percentile(amplitude, 0.95),
                    Percentile(turning, 0.5) * 180.0f / kPiF, inside / std::max(frames, 1.0), points > 0.0 ? 1000.0 * depthSum / points : 0.0,
                    1000.0f * Percentile(depth, 1.0));
            }
        }
        std::vector<float> still[2][2];
        for (const Sample& s : samples) for (int a = 0; a < 2; ++a) for (int b = 0; b < 2; ++b) still[a][b].push_back(static_cast<float>(s.still[a][b]));
        std::fprintf(json, ",\n    \"still_um\": {\"release_end\": {\"skinned\": [%g, %g], \"guided\": [%g, %g]}, \"end\": {\"skinned\": [%g, %g], \"guided\": [%g, %g]}}\n  }",
            1e6f * Percentile(still[0][0], 0.5), 1e6f * Percentile(still[0][0], 0.95), 1e6f * Percentile(still[0][1], 0.5), 1e6f * Percentile(still[0][1], 0.95),
            1e6f * Percentile(still[1][0], 0.5), 1e6f * Percentile(still[1][0], 0.95), 1e6f * Percentile(still[1][1], 0.5), 1e6f * Percentile(still[1][1], 0.95));
        std::printf("  still (um, median/p95): release end skinned %.2f/%.2f guided %.2f/%.2f; end skinned %.2f/%.2f guided %.2f/%.2f; penalty solves %d\n",
            1e6f * Percentile(still[0][0], 0.5), 1e6f * Percentile(still[0][0], 0.95), 1e6f * Percentile(still[0][1], 0.5), 1e6f * Percentile(still[0][1], 0.95),
            1e6f * Percentile(still[1][0], 0.5), 1e6f * Percentile(still[1][0], 0.95), 1e6f * Percentile(still[1][1], 0.5), 1e6f * Percentile(still[1][1], 0.95), penalties);
    }
    std::fprintf(json, ",\n  \"wall_seconds\": %.1f\n}\n", wallSeconds);
    std::fclose(json);
    std::printf("%s: bursting %d of %u (rest speed p99 %.3f max %.3f m/s), lingering %d, non-finite %d; interpolation rest %.2f / motion %.2f mm (median), "
                "cost %.2f / %.2f ms predicted; %.0f s\n",
        o.tag.c_str(), burstCount, guideCount, Percentile(restSpeed, 0.99), Percentile(restSpeed, 1.0), lingerCount, nonFinite,
        1000.0f * Percentile(interpRest, 0.5), 1000.0f * Percentile(interpMotion, 0.5), restWave * nsPerUnit * 1e-6, shakeWave * nsPerUnit * 1e-6, wallSeconds);
    for (const auto& [name, count] : causes) std::printf("  cause %s: %d\n", name.c_str(), count);
    summary.built = true;
    summary.bursting = burstCount;
    summary.burstingNumerical = burstCount - (causes.count("contact") ? causes["contact"] : 0);
    summary.lingering = lingerCount;
    summary.resets = nonFinite;
    summary.interpMotionMedian = Percentile(interpMotion, 0.5);
    summary.interpMotionP95 = Percentile(interpMotion, 0.95);
    summary.interpRestP95 = Percentile(interpRest, 0.95);
    summary.costRest = static_cast<float>(restWave * nsPerUnit * 1e-6);
    summary.costShake = static_cast<float>(shakeWave * nsPerUnit * 1e-6);
    summary.guidePoints = rows.back();
    return 0;
}

// --auto (step S4f): the builder settings for the targets, on the CPU. Candidates from the render strands' resolution
// (the builder's defaults) to resampled guides at 6, 8 and 12 segments a curl turn with 8 or 16 segments at least, all
// with binding by shape, then the best of those with half and a quarter of the guides. A candidate is stable when no
// guide is reset and no more guides burst at rest or linger after the shake than with the strands' own resolution (or
// 0.1% of the guides); it meets the error target when the interpolation error in motion (95th
// percentile of the sampled strands' mean) is at most --max-error-mm. Of the stable ones within the error and the budget
// (--budget-ms, the predicted Hair::Simulate at rest) the one with the least error is chosen; without any, the stable one
// with the least error, reported as missing its targets. Writes <tag>_autotune.json and the chosen run's files as <tag>_auto.
int AutoTune(Options o)
{
    struct Candidate {
        std::string name;
        float spt;
        std::uint32_t minSegments;
        int guides;
        float bind;
        Summary summary;
    };
    const std::string tag = o.tag;
    const int guides = o.maxGuides > 0 ? o.maxGuides : 4096;
    std::vector<Candidate> candidates = { { "render", 0.0f, 16u, guides, 0.0f, {} }, { "render_bind", 0.0f, 16u, guides, 1.0f, {} } };
    for (const float spt : { 6.0f, 8.0f, 12.0f }) {
        for (const std::uint32_t minimum : { 8u, 16u }) {
            char name[64];
            std::snprintf(name, sizeof(name), "spt%g_min%u", spt, minimum);
            candidates.push_back({ name, spt, minimum, guides, 1.0f, {} });
        }
    }
    Options trial = o;
    trial.samples = std::min(o.samples, 256);
    trial.restSeconds = std::min(o.restSeconds, 1.5f);
    trial.afterSeconds = std::min(o.afterSeconds, 4.0f);
    trial.ablate = false;
    float budget = o.budgetMs; // 0: the groom as it is (the first candidate's cost)
    const float maxError = 0.001f * o.maxErrorMm;
    // Stable: no guide reset, and no more guides bursting at rest or lingering after the shake than the groom has as it is
    // (the first candidate, its strands' own resolution; a release burst is the groom's rest state, not these settings').
    const auto stable = [&](const Summary& s, int guideCount) {
        const Summary& base = candidates.front().summary;
        return s.built && s.resets == 0 && s.lingering <= base.lingering &&
            s.bursting <= std::max(base.bursting, std::max(1, guideCount / 1000));
    };
    const auto evaluate = [&](Candidate& c) {
        Options t = trial;
        t.tag = tag + "_auto_" + c.name;
        t.build.guideSegmentsPerTurn = c.spt;
        t.build.guideMinSegments = c.minSegments;
        t.build.guideBindShapeWeight = c.bind;
        t.maxGuides = c.guides;
        Check(t, c.summary);
    };
    for (Candidate& c : candidates) evaluate(c);
    if (budget <= 0.0f) budget = candidates.front().summary.costRest;
    // The best resampled candidate with fewer guides.
    const auto better = [&](const Candidate& a, const Candidate& b) { return a.summary.interpMotionP95 < b.summary.interpMotionP95; };
    const Candidate* best = nullptr;
    for (const Candidate& c : candidates) {
        if (c.spt > 0.0f && stable(c.summary, c.guides) && (!best || c.summary.costRest < best->summary.costRest) && c.summary.interpMotionP95 <= maxError) best = &c;
    }
    if (best) {
        const Candidate base = *best;
        for (const int fewer : { guides / 2, guides / 4 }) {
            Candidate c = base;
            c.name = base.name + "_g" + std::to_string(fewer);
            c.guides = fewer;
            c.summary = {};
            evaluate(c);
            candidates.push_back(c);
        }
    }
    const Candidate* chosen = nullptr;
    bool met = false;
    for (const Candidate& c : candidates) {
        const bool ok = stable(c.summary, c.guides) && c.summary.interpMotionP95 <= maxError && (budget <= 0.0f || c.summary.costRest <= budget);
        if (ok && (!met || better(c, *chosen))) { chosen = &c; met = true; }
    }
    for (const Candidate& c : candidates) {
        if (!met && stable(c.summary, c.guides) && (!chosen || better(c, *chosen))) chosen = &c;
    }
    FILE* json = std::fopen((o.out + "/" + tag + "_autotune.json").c_str(), "w");
    std::fprintf(json, "{\n  \"groom\": \"%s\", \"budget_ms\": %g, \"max_error_mm\": %g, \"met\": %s, \"chosen\": \"%s\",\n  \"candidates\": [", o.groom.c_str(), budget,
        o.maxErrorMm, met ? "true" : "false", chosen ? chosen->name.c_str() : "");
    for (std::size_t i = 0; i < candidates.size(); ++i) {
        const Candidate& c = candidates[i];
        const Summary& m = c.summary;
        std::fprintf(json, "%s\n    {\"name\": \"%s\", \"guide_segments_per_turn\": %g, \"guide_min_segments\": %u, \"max_guides\": %d, \"guide_bind_shape\": %g, "
                           "\"guide_points\": %zu, \"stable\": %s, \"bursting\": %d, \"bursting_numerical\": %d, \"lingering\": %d, \"resets\": %d, "
                           "\"interp_motion_median_mm\": %.3f, \"interp_motion_p95_mm\": %.3f, \"interp_rest_p95_mm\": %.3f, \"cost_rest_ms\": %.2f, \"cost_shake_ms\": %.2f}",
            i ? "," : "", c.name.c_str(), c.spt, c.minSegments, c.guides, c.bind, m.guidePoints, stable(m, c.guides) ? "true" : "false", m.bursting,
            m.burstingNumerical, m.lingering, m.resets, 1000.0f * m.interpMotionMedian, 1000.0f * m.interpMotionP95, 1000.0f * m.interpRestP95, m.costRest, m.costShake);
        std::printf("auto %s: %-18s points %7zu stable %d (burst %d/%d, linger %d, resets %d) interp motion median %.2f p95 %.2f mm, cost %.2f / %.2f ms\n",
            tag.c_str(), c.name.c_str(), m.guidePoints, stable(m, c.guides) ? 1 : 0, m.burstingNumerical, m.bursting, m.lingering, m.resets,
            1000.0f * m.interpMotionMedian, 1000.0f * m.interpMotionP95, m.costRest, m.costShake);
    }
    std::fprintf(json, "\n  ]\n}\n");
    std::fclose(json);
    if (!chosen) {
        std::printf("auto %s: no stable candidate\n", tag.c_str());
        return 1;
    }
    std::printf("auto %s: chose %s (%s)\n", tag.c_str(), chosen->name.c_str(), met ? "targets met" : "targets NOT met");
    // The chosen settings through the full protocol.
    Options full = o;
    full.tag = tag + "_auto";
    full.build.guideSegmentsPerTurn = chosen->spt;
    full.build.guideMinSegments = chosen->minSegments;
    full.build.guideBindShapeWeight = chosen->bind;
    full.maxGuides = chosen->guides;
    Summary summary;
    return Check(full, summary);
}

int main(int argc, char** argv)
{
    Options o;
    if (!ParseArgs(argc, argv, o)) return 2;
    if (o.autoTune) return AutoTune(o);
    Summary summary;
    return Check(o, summary);
}
