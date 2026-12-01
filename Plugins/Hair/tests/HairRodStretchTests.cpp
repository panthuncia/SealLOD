// Step S4d's tests of the rod solver (docs/hair.md, "The rod solver"), on the CPU version of its
// substep (HairRodCpu.h) and the shared text the shader compiles (HairRodShared.h). Run from HairCoreTests.cpp's main()
// (HAIR_ROD_S4D_ONLY=1 runs these alone).
//
// - The rigid pose within a frame (hair.sim rod_pose_path; HairRodPoseLerp, HairRodPosePoint): through 45 and 90 degree
//   sweeps in one frame, a pin's distance to a sphere that turns with the head and the length between the two pins stay
//   what they were at the frame's ends; on the chord (the shader before) they do not. Without a turn the pose path is the
//   chord.
// - The bounded stretch correction (rod_stretch_bound; StretchSolve's `bound`): where a full pass raises
//   the largest strain the bounded pass does not (a curl folded into hairpins, the long segments pulled long: their
//   corrections run across the short segments between them); on a calm strand it is the full pass to the bit.
// - Step S10a, the guarded substep (RodSettings::guarded, hair.sim rod_guarded): the user's mechanical tests from
//   tools/HairLoadProbe.cpp on four procedural curly guides with fixed roots and no colliders, a 12-frame pulse after three
//   quiet frames: a uniform 19 m/s gale (physical air, the pull and the rest state on) and a prescribed 1,000 g (no drag, pull
//   or rest state). Guarded, every substep ends within 1% strain and the curls straighten under the load; four plain
//   substeps stretch them far past it.

#include "Hair/GroomBuilder.h"
#include "Hair/HairRod.h"
#include "Hair/HairRodCpu.h"
#include "Hair/HairRodShared.h"
#include "Hair/ProceduralGroom.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <vector>

using namespace br::hair;
using namespace br::hair::rodcpu;

namespace {

    int g_failures = 0;

#define CHECK(condition) \
    do { \
        if (!(condition)) { \
            std::cerr << __FILE__ << "(" << __LINE__ << "): check failed: " #condition "\n"; \
            ++g_failures; \
        } \
    } while (false)

    constexpr float kPi = 3.14159265f;

    HairRodPose Pose(float yawDegrees, Float3 translation, float scale = 1.0f)
    {
        HairRodPose pose;
        pose.rotation = HairQuatAxisAngle(Float3{ 0.0f, 1.0f, 0.0f }, yawDegrees * kPi / 180.0f);
        pose.translation = translation;
        pose.scale = scale;
        return pose;
    }

    // Pins on a head: a sphere of 78 mm about a centre 1 cm off the head's origin (the turn's axis), point 0 on a root 2 mm
    // inside its surface plus the margin and point 1 3 mm further out along the strand, as wcurly's guide 1674 sat; the head
    // turns `degrees` in one frame of `substeps` substeps while it moves 2 cm. Returns the largest change of a pin's gap to
    // the sphere and of the pins' distance over the substeps, on the pose path and on the chord.
    void PinSweep(float degrees, int substeps, float& poseGap, float& poseLength, float& chordGap, float& chordLength)
    {
        const Float3 centre{ 0.01f, 0.0f, 0.0f };
        const float radius = 0.078f + 0.002f;
        const Float3 out = Normalize(Float3{ 0.3f, 0.5f, 0.8f });
        const Float3 local0 = centre + out * (radius - 0.002f);
        const Float3 local1 = local0 + Normalize(out + Float3{ 0.0f, -0.4f, 0.0f }) * 0.003f;
        const HairRodPose start = Pose(10.0f, Float3{ 0.0f, 1.6f, 0.0f });
        const HairRodPose end = Pose(10.0f + degrees, Float3{ 0.02f, 1.6f, 0.005f });
        const float gap0 = Length(local0 - centre) - radius, gap1 = Length(local1 - centre) - radius, length = Length(local1 - local0);
        poseGap = poseLength = chordGap = chordLength = 0.0f;
        for (int k = 1; k <= substeps; ++k) {
            const float t = static_cast<float>(k) / static_cast<float>(substeps);
            const HairRodPose at = HairRodPoseLerp(start, end, t);
            const Float3 sphere = HairRodPoseApply(at, centre);
            const Float3 p0 = HairRodPosePoint(start, end, at, HairRodPoseApply(start, local0), HairRodPoseApply(end, local0), t);
            const Float3 p1 = HairRodPosePoint(start, end, at, HairRodPoseApply(start, local1), HairRodPoseApply(end, local1), t);
            poseGap = std::max({ poseGap, std::abs(Length(p0 - sphere) - radius - gap0), std::abs(Length(p1 - sphere) - radius - gap1) });
            poseLength = std::max(poseLength, std::abs(Length(p1 - p0) - length));
            // The chord: each pin between its frame-start and frame-end positions; the sphere, about a centre off the axis,
            // on the pose (as the CPU's colliders are).
            const Float3 c0 = HairRodPoseApply(start, local0) + (HairRodPoseApply(end, local0) - HairRodPoseApply(start, local0)) * t;
            const Float3 c1 = HairRodPoseApply(start, local1) + (HairRodPoseApply(end, local1) - HairRodPoseApply(start, local1)) * t;
            chordGap = std::max({ chordGap, std::abs(Length(c0 - sphere) - radius - gap0), std::abs(Length(c1 - sphere) - radius - gap1) });
            chordLength = std::max(chordLength, std::abs(Length(c1 - c0) - length));
        }
    }

    void TestPosePath()
    {
        std::printf("pose path (rod_pose_path): a pin's gap to a sphere turning with the head and the length between the pins, largest change "
                    "over a frame's substeps\n");
        for (const float degrees : { 45.0f, 90.0f }) {
            for (const int substeps : { 8, 32 }) {
                float poseGap, poseLength, chordGap, chordLength;
                PinSweep(degrees, substeps, poseGap, poseLength, chordGap, chordLength);
                std::printf("  %2.0f degrees, %2d substeps: pose path %.2e / %.2e m, chord %.2f / %.3f mm\n", degrees, substeps, poseGap, poseLength,
                    1e3 * chordGap, 1e3 * chordLength);
                CHECK(poseGap < 2.0e-6f);
                CHECK(poseLength < 1.0e-6f);
                CHECK(chordGap > 1.0e-3f); // the chord goes inside: millimetres at these turns
            }
        }
        // Without a turn the pose path is the chord (to rounding), and a scaled pose keeps the scale's share.
        const HairRodPose a = Pose(30.0f, Float3{ 0.0f, 1.6f, 0.0f }), b = Pose(30.0f, Float3{ 0.05f, 1.62f, -0.03f });
        float worst = 0.0f;
        const Float3 local{ 0.03f, 0.07f, 0.02f };
        for (int k = 1; k <= 8; ++k) {
            const float t = static_cast<float>(k) / 8.0f;
            const Float3 p = HairRodPosePoint(a, b, HairRodPoseLerp(a, b, t), HairRodPoseApply(a, local), HairRodPoseApply(b, local), t);
            const Float3 chord = HairRodPoseApply(a, local) + (HairRodPoseApply(b, local) - HairRodPoseApply(a, local)) * t;
            worst = std::max(worst, Length(p - chord));
        }
        std::printf("  translation only: pose path off the chord by %.2e m\n", worst);
        CHECK(worst < 1.0e-6f);
        const HairRodPose s0 = Pose(0.0f, Float3{}, 1.0f), s1 = Pose(0.0f, Float3{}, 2.0f);
        CHECK(std::abs(Length(HairRodPoseApply(HairRodPoseLerp(s0, s1, 0.5f), Float3{ 1.0f, 0.0f, 0.0f })) - 1.5f) < 1.0e-6f);
        CHECK(Length(HairRodPoseCarry(s1, s0, Float3{ 2.0f, 0.0f, 0.0f }) - Float3{ 1.0f, 0.0f, 0.0f }) < 1.0e-6f);
    }

    // A curl folded nearly back on itself, as wcurly's guide 3279 starts (segments of 3.5 mm with one of 0.34 mm, joints of
    // `joint` degrees), its free points then moved by up to `kick` (a hard substep's integration).
    Strand Curl(int n, float joint, float kick, int seed)
    {
        Strand strand;
        strand.rest.resize(static_cast<std::size_t>(n));
        Float3 p{ 0.0f, 1.6f, 0.0f };
        Float3 d{ 0.0f, -1.0f, 0.0f };
        const float turn = joint * kPi / 180.0f;
        for (int i = 0; i < n; ++i) {
            strand.rest[i] = p;
            const float length = i % 3 == 2 ? 0.00034f : 0.0035f;
            const float a = turn * ((i % 2 == 0) ? 1.0f : -1.0f) * 0.5f + 0.3f * std::sin(1.3f * static_cast<float>(i));
            d = Normalize(Float3{ d.x * std::cos(a) - d.y * std::sin(a), d.x * std::sin(a) + d.y * std::cos(a), 0.2f * std::sin(0.7f * static_cast<float>(i)) });
            p = p + d * length;
        }
        strand.x = strand.rest;
        for (int i = 2; i < n; ++i) {
            const float f = static_cast<float>(i * 7 + seed * 13);
            strand.x[i] = strand.x[i] + Float3{ std::sin(1.7f * f), std::cos(2.3f * f), std::sin(0.9f * f + 1.0f) } * kick;
        }
        strand.previous = strand.x;
        strand.rigid = strand.rest;
        return strand;
    }

    // A curl folded into hairpins: long segments (3.5 mm) going down and back up, joined by short ones (0.34 mm) across, at
    // rest; then every long segment `stretch` longer (a hard substep's integration), the short ones as they were: the
    // passes' corrections of the long segments are across the short ones.
    Strand Hairpins(int n, float stretch, float tilt)
    {
        Strand strand;
        strand.rest.resize(static_cast<std::size_t>(n));
        strand.x.resize(static_cast<std::size_t>(n));
        Float3 p{ 0.0f, 1.6f, 0.0f }, q = p;
        float down = -1.0f;
        for (int i = 0; i < n; ++i) {
            strand.rest[i] = p;
            strand.x[i] = q;
            const bool longSegment = i < 2 || i % 2 == 0;
            const Float3 d = longSegment ? Normalize(Float3{ tilt, down, 0.0f }) : Float3{ 1.0f, 0.0f, 0.0f };
            if (longSegment && i >= 2) down = -down;
            p = p + d * (longSegment ? 0.0035f : 0.00034f);
            q = q + d * (longSegment && i >= 1 ? 0.0035f * (1.0f + stretch) : longSegment ? 0.0035f : 0.00034f);
        }
        strand.previous = strand.x;
        strand.rigid = strand.rest;
        return strand;
    }

    void TestBoundedStretch()
    {
        std::printf("bounded stretch (rod_stretch_bound): largest |strain| after each of three passes, full and bounded\n");
        for (const float stretch : { 0.1f, 0.2f, 0.4f }) {
            for (const float tilt : { 0.0f, 0.2f }) {
                Strand full = Hairpins(17, stretch, tilt), bounded = full;
                SubstepStats stats;
                std::printf("  hairpins, long segments %.0f%% long, tilt %.1f: start %.1f%%", 100.0 * stretch, tilt, 100.0 * MaxStrain(full));
                const float start = MaxStrain(full);
                for (int pass = 0; pass < 3; ++pass) {
                    StretchSolve(full);
                    if (pass == 0) CHECK(MaxStrain(full) > start); // the full first pass raises it: the case the bound is for
                    const float boundBefore = MaxStrain(bounded);
                    StretchSolve(bounded, false, true, &stats);
                    CHECK(MaxStrain(bounded) <= boundBefore);
                    std::printf("; pass %d full %.1f%% bounded %.1f%%", pass + 1, 100.0 * MaxStrain(full), 100.0 * MaxStrain(bounded));
                }
                std::printf(" (%d shortened, %d left out)\n", stats.shortenedPasses, stats.discardedPasses);
            }
        }
        // A calm strand: the bounded pass is the full pass, bit for bit.
        Strand calm = Curl(17, 30.0f, 2.0e-6f, 0), copy = calm;
        StretchSolve(calm);
        StretchSolve(copy, false, true);
        bool same = true;
        for (std::size_t i = 0; i < calm.x.size(); ++i) same = same && calm.x[i].x == copy.x[i].x && calm.x[i].y == copy.x[i].y && calm.x[i].z == copy.x[i].z;
        CHECK(same);
    }


    // Step S10a: chord from point 1 to the tip over the arc (straightening by bending, not stretch).
    float Straightness(const Strand& strand)
    {
        float arc = 0.0f;
        for (std::size_t i = 2; i < strand.x.size(); ++i) arc += Length(strand.x[i] - strand.x[i - 1]);
        return Length(strand.x.back() - strand.x[1]) / arc;
    }

    void TestGuardedLoads()
    {
        ProceduralGroomSettings p;
        p.style = ProceduralHairStyle::Curly;
        p.strandCount = 64;
        p.pointsPerStrand = 65;
        p.seed = 13;
        p.capRadius = 0.09f;
        p.droop = 6;
        p.waveCount = 8;
        p.waveAmplitude = 0.005f;
        const GroomSource groom = GenerateGroomOnSphereCap(p);
        for (int load = 0; load < 2; ++load) {
            const bool prescribed = load == 1;
            float guardedPeak = 0.0f, plainPeak = 0.0f;
            int straightened = 0, guides = 0, retries = 0, splits = 0;
            for (unsigned sample = 0; sample < 4; ++sample) {
                Strand guide;
                ResampleGuide(groom, sample * 16u, GroomBuildSettings{}, guide.rest);
                guide.normal = Normalize(guide.rest[1] - guide.rest[0]);
                if (!SolveRodRest(guide.rest, { 0.0f, -kRodBuildGravity, 0.0f }, guide.normal, guide.rod)) {
                    CHECK(false);
                    continue;
                }
                guide.x = guide.rigid = guide.previous = guide.rest;
                guide.frames.resize(guide.x.size() - 1);
                ResetFrames(guide);
                guide.lastSubstepSeconds = 1.0f / 240.0f;
                for (int guarded = 0; guarded < 2; ++guarded) {
                    Strand strand = guide;
                    RodSettings s;
                    s.head = s.neck = false;
                    s.physicalDrag = s.dragInSolve = !prescribed;
                    s.drag = DragCoefficientsOf(GroomPhysicalMaterial{}, kHairMediumAir);
                    if (prescribed) {
                        s.restForces = false;
                        s.damping = s.shapeCompliance = 0.0f;
                    }
                    s.guarded = guarded != 0;
                    const float initial = Straightness(strand);
                    float loaded = initial, peak = 0.0f;
                    for (int frame = 0; frame < 30; ++frame) {
                        const bool on = frame >= 3 && frame < 15;
                        if (prescribed) s.gravity = { on ? 9810.0f : 0.0f, 0.0f, 0.0f };
                        const FrameResult r = Frame(strand, s, 1.0f / 60.0f, strand.root, strand.offset, strand.body, strand.bodyOffset, 4, 4, false,
                            Float3{ !prescribed && on ? 19.0f : 0.0f, 0.0f, 0.0f });
                        CHECK(!r.nonfiniteReset);
                        peak = std::max(peak, r.peakStrain);
                        if (frame == 14) loaded = Straightness(strand);
                        retries += s.guarded ? r.guardRetries : 0;
                        splits += s.guarded ? r.guardSplits : 0;
                    }
                    if (s.guarded) {
                        guardedPeak = std::max(guardedPeak, peak);
                        straightened += loaded > initial ? 1 : 0;
                        ++guides;
                    } else {
                        plainPeak = std::max(plainPeak, peak);
                    }
                }
            }
            std::printf("  guarded substep, %s: substep-end strain %.3f%% guarded (%d splits, %d retries) vs %.2f%% plain; %d of %d guides straightened\n",
                prescribed ? "1,000 g" : "19 m/s gale", 100.0f * guardedPeak, splits, retries, 100.0f * plainPeak, straightened, guides);
            CHECK(guardedPeak <= 0.01f);
            CHECK(straightened == guides);
            CHECK(plainPeak > 0.05f);
        }
    }

    // Step S10f: the guard's limits on the CPU (step S10e's, hairSimulate.hlsl): a guide whose point 1 (kinematic) starts a
    // part more than HAIR_ROD_GUARD_INSIDE inside a collider cannot meet the tolerance at any step (point 2 is put out, point 1
    // pulls the segment long), so once a part that ends above the tolerance is seen to have started so, the frame halves no
    // more: its parts are accepted at their length (capped when above the tolerance), and the next frame leaves the fastest
    // point out of its substep count (Strand::frustrated, the shader's HAIR_GUIDE_STATE_FRUSTRATED). The same ball with point
    // 1 only 1 mm inside (within HAIR_ROD_GUARD_INSIDE) is halved as before; a frame with the ball gone clears the bit.
    struct GuardRun {
        int frames = 0, futileFrames = 0, parts = 0, capped = 0, halvings = 0, afterFutileSubsteps = 0;
        FrameResult first; // the first frame's
        bool bitFollows = true; // Strand::frustrated equals the frame's futility after every frame
    };

    GuardRun RunBall(const Strand& guide, float depth, int frames)
    {
        RodSettings s;
        s.head = s.neck = false;
        s.guarded = true;
        // A ball (a prop dropped on the scalp) with point 1 `depth` inside it, its centre along the strand, point 2 4 mm inside.
        const Float3 along = Normalize(guide.rest[2] - guide.rest[1]);
        const float toTwo = Length(guide.rest[2] - guide.rest[1]);
        const float radius = toTwo + 0.004f + depth;
        const Float3 centre = guide.rest[1] + along * (radius - depth);
        s.extra.push_back({ centre, centre, radius });
        Strand strand = guide;
        GuardRun run;
        bool wasFutile = false;
        for (int frame = 0; frame < frames; ++frame) {
            const FrameResult r = Frame(strand, s, 1.0f / 60.0f, strand.root, strand.offset, strand.body, strand.bodyOffset, 0, 4);
            CHECK(!r.nonfiniteReset);
            if (frame == 0) run.first = r;
            ++run.frames;
            run.futileFrames += r.guardFutile ? 1 : 0;
            run.parts += r.substeps;
            run.capped += r.guardCapped;
            run.halvings += r.guardSplits + r.guardRetries;
            if (wasFutile) run.afterFutileSubsteps = std::max(run.afterFutileSubsteps, r.substeps - (r.guardSplits + r.guardRetries));
            run.bitFollows = run.bitFollows && strand.frustrated == r.guardFutile;
            wasFutile = r.guardFutile;
        }
        return run;
    }

    // Step S11a: a free point squeezed between two colliders whose normals there oppose (a prop resting on the scalp, a helmet's
    // shell) cannot meet the tolerance at any step either: two balls on opposite sides of a mid point of the guide, each `depth`
    // into it (plus the margin). Point 1 is outside both. With room (`depth` below 0: a gap) nothing is futile.
    struct SqueezeRun {
        int frames = 0, futileFrames = 0, squeezedFrames = 0, halvingsAfter = 0, extraAfter = 0;
        FrameResult first;
    };

    SqueezeRun RunSqueeze(const Strand& guide, float depth, int frames)
    {
        RodSettings s;
        s.head = s.neck = false;
        s.guarded = true;
        const std::size_t k = guide.rest.size() / 2;
        const Float3 along = Normalize(guide.rest[k + 1] - guide.rest[k - 1]);
        const Float3 side = Normalize(Cross(along, std::abs(along.y) < 0.9f ? Float3{ 0.0f, 1.0f, 0.0f } : Float3{ 1.0f, 0.0f, 0.0f }));
        const float radius = 0.02f;
        const float reach = radius + s.margin - depth;
        s.extra.push_back({ guide.rest[k] + side * reach, guide.rest[k] + side * reach, radius });
        s.extra.push_back({ guide.rest[k] - side * reach, guide.rest[k] - side * reach, radius });
        Strand strand = guide;
        SqueezeRun run;
        bool wasFutile = false;
        for (int frame = 0; frame < frames; ++frame) {
            const FrameResult r = Frame(strand, s, 1.0f / 60.0f, strand.root, strand.offset, strand.body, strand.bodyOffset, 0, 4);
            CHECK(!r.nonfiniteReset);
            if (frame == 0) run.first = r;
            ++run.frames;
            run.futileFrames += r.guardFutile ? 1 : 0;
            run.squeezedFrames += r.guardSqueezed ? 1 : 0;
            CHECK(!r.guardSqueezed || r.guardFutile);
            if (wasFutile) {
                run.halvingsAfter += r.guardSplits + r.guardRetries;
                run.extraAfter += r.guardExtraPasses;
            }
            wasFutile = r.guardFutile;
        }
        return run;
    }

    void TestGuardedRootInside()
    {
        ProceduralGroomSettings p;
        p.style = ProceduralHairStyle::Straight;
        p.strandCount = 16;
        p.pointsPerStrand = 17;
        p.seed = 5;
        p.capRadius = 0.09f;
        p.droop = 4;
        const GroomSource groom = GenerateGroomOnSphereCap(p);
        Strand guide;
        ResampleGuide(groom, 0u, GroomBuildSettings{}, guide.rest);
        guide.normal = Normalize(guide.rest[1] - guide.rest[0]);
        CHECK(SolveRodRest(guide.rest, { 0.0f, -kRodBuildGravity, 0.0f }, guide.normal, guide.rod));
        guide.x = guide.rigid = guide.previous = guide.rest;
        guide.frames.resize(guide.x.size() - 1);
        ResetFrames(guide);
        guide.lastSubstepSeconds = 1.0f / 240.0f;

        const GuardRun deep = RunBall(guide, 0.012f, 6);
        CHECK(deep.first.guardFutile);  // the first part ends long and started with point 1 inside: futile at once
        CHECK(deep.first.guardSplits + deep.first.guardRetries == 0);
        CHECK(deep.first.guardCapped >= 1);
        CHECK(deep.afterFutileSubsteps == 4); // the fastest point left out: the asked substeps (still root and ball)
        CHECK(deep.bitFollows);
        const GuardRun shallow = RunBall(guide, 0.001f, 6);
        CHECK(shallow.futileFrames == 0);
        CHECK(shallow.halvings > 0);     // halved as before
        CHECK(shallow.bitFollows);
        // The ball gone: a guarded frame is not futile and clears the bit.
        Strand strand = guide;
        strand.frustrated = true;
        RodSettings clear;
        clear.head = clear.neck = false;
        clear.guarded = true;
        const FrameResult released = Frame(strand, clear, 1.0f / 60.0f, strand.root, strand.offset, strand.body, strand.bodyOffset, 0, 4);
        CHECK(!released.guardFutile);
        CHECK(!strand.frustrated);
        // Step S11a: a squeezed point (two balls 3 mm into a mid point, normals opposite) is futile; with 3 mm of room it is not.
        const SqueezeRun squeezed = RunSqueeze(guide, 0.003f, 6);
        CHECK(squeezed.squeezedFrames >= 1);
        CHECK(squeezed.futileFrames == squeezed.squeezedFrames); // point 1 is in neither ball: every futile frame is by the squeeze
        const SqueezeRun roomy = RunSqueeze(guide, -0.003f, 6);
        CHECK(roomy.squeezedFrames == 0);
        CHECK(roomy.futileFrames == 0);
        std::printf("  guard, a point squeezed 3 mm by two balls: %d of %d frames futile (%d squeezed; first frame %d parts, %d capped, %d halvings, %d extra passes), "
                    "%d halvings and %d extra passes in frames after a futile one; with 3 mm of room: %d futile\n",
            squeezed.futileFrames, squeezed.frames, squeezed.squeezedFrames, squeezed.first.substeps, squeezed.first.guardCapped,
            squeezed.first.guardSplits + squeezed.first.guardRetries, squeezed.first.guardExtraPasses, squeezed.halvingsAfter, squeezed.extraAfter,
            roomy.futileFrames);
        std::printf("  guard, point 1 12 mm inside a ball: %d of %d frames futile, %d parts (%d capped), %d halvings (first frame: %d parts, %d capped, %d halvings), %d substeps after a futile frame; "
                    "1 mm inside: %d futile, %d parts (%d capped), %d halvings\n",
            deep.futileFrames, deep.frames, deep.parts, deep.capped, deep.halvings, deep.first.substeps, deep.first.guardCapped,
            deep.first.guardSplits + deep.first.guardRetries, deep.afterFutileSubsteps, shallow.futileFrames, shallow.parts,
            shallow.capped, shallow.halvings);
    }

} // namespace

int RunHairRodStretchTests()
{
    g_failures = 0;
    TestPosePath();
    TestBoundedStretch();
    TestGuardedLoads();
    TestGuardedRootInside();
    return g_failures;
}
