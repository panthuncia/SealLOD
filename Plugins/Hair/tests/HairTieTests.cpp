// Tests of step S7's ties, pins and bundles (docs/hair.md, "Ties, bundles and braids (S7)"): the rig through the builder
// and the .groom file, the JSON sidecar, and the roadmap's tie tests on the CPU rod (HairRodCpu.h) with the ties acting
// between the strands' substeps as the simulate pass does: containment under a hard shake and a turn, load transfer, the tie
// removed mid-run, sliding against friction, and the free-tie formulations compared. Run from HairCoreTests.cpp's main()
// (HAIR_TIE_ONLY=1 alone; HAIR_TIE_VERBOSE=1 prints every measurement).

#include "Hair/GroomBuilder.h"
#include "Hair/GroomFile.h"
#include "Hair/GroomRig.h"
#include "Hair/HairRodCpu.h"
#include "Hair/ProceduralGroom.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <string>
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

    constexpr float kPi = 3.14159265358979f;
    constexpr float kHead = 0.09f; // hair_stress.cs's head, metres

    bool Verbose() { return std::getenv("HAIR_TIE_VERBOSE") != nullptr; }
    int Env(const char* name, int fallback) { const char* v = std::getenv(name); return v ? std::atoi(v) : fallback; }

    // hair_stress.cs's ponytail and braid (the scenario builds them in the head's mesh units; here in metres).
    ProceduralGroomSettings Head(std::uint32_t strands)
    {
        ProceduralGroomSettings s;
        s.strandCount = strands;
        s.capRadius = kHead;
        s.capAngleRadians = 75.0f * kPi / 180.0f;
        s.rootWidth = 80e-6f;
        s.tipWidth = 40e-6f;
        s.obstacles.push_back({ Float3{ 0.0f, -0.081f, 0.0f }, Float3{ 0.0f, -0.288f, 0.0f }, 0.0504f });
        return s;
    }

    ProceduralGroomSettings Ponytail(std::uint32_t strands)
    {
        ProceduralGroomSettings s = Head(strands);
        s.tieDirection = { 0.0f, 0.35f, 1.0f };
        s.tieDistance = kHead + 0.02f;
        s.tieRadius = 0.012f;
        s.tailDirection = { 0.0f, -0.3f, 1.0f };
        s.strandLength = 0.28f;
        s.lengthVariation = 0.15f;
        s.droop = 2.5f;
        s.pointsPerStrand = 25u;
        s.guideCount = 32u;
        s.tieGrip = 0.02f;
        return s;
    }

    ProceduralGroomSettings Braid(std::uint32_t strands)
    {
        ProceduralGroomSettings s = Head(strands);
        s.tieDirection = { 0.0f, -0.1f, 1.0f };
        s.tieDistance = kHead + 0.015f;
        s.tieRadius = 0.015f;
        s.tailDirection = { 0.0f, -1.0f, 0.15f };
        return s;
    }

    GroomBuildSettings Build()
    {
        GroomBuildSettings b;
        b.maxVertexLevel = 6u;
        return b;
    }

    // The runtime's default rest state (the inverse without colliders, stiffened to its bounds), in metres.
    void DefaultRest(BuiltGroom& groom)
    {
        RodInverseSettings settings;
        settings.metresPerUnit = 1.0f;
        settings.stiffenToBounds = true;
        settings.compliances = RodCompliancesOf(groom.material);
        settings.staticFriction = groom.material.staticFriction;
        const RodInverseApplyStats st = ApplyRodInverse(groom, {}, settings, nullptr);
        if (Verbose()) std::printf("  rest state: %u guides, %u bounded, %u rows stiffened to bounds (largest x%.1f), force residual %.2e\n", st.guides, st.boundedGuides, st.boundStiffenedRows, st.boundLargestFactor, st.forceResidualMax);
    }

    std::uint32_t TieCount(const HairGuideConstraint& c) { return static_cast<std::uint32_t>(std::popcount(c.tiePoints[0]) + std::popcount(c.tiePoints[1])); }

    // The point of a guide held by its k-th tie.
    int TiePoint(const HairGuideConstraint& c, std::uint32_t count, std::uint32_t k)
    {
        for (std::uint32_t p = 2; p < count; ++p) {
            if (GuideMaskBit(c.tiePoints, p) && k-- == 0u) return static_cast<int>(p);
        }
        return -1;
    }

    // --------------------------------------------------------------------------------------------------------------------
    // The rig through the builder, the file and the sidecar.

    void TestPonytailBuild()
    {
        const ProceduralGroomSettings settings = Ponytail(600u);
        const GroomSource source = GeneratePonytail(settings);
        CHECK(ValidateGroomSource(source).empty());
        BuiltGroom groom;
        std::string error;
        CHECK(BuildGroom(source, nullptr, Build(), groom, &error));
        if (!error.empty()) std::cerr << "  ponytail: " << error << "\n";
        CHECK(ValidateBuiltGroom(groom).empty());
        CHECK(groom.ties.size() == 1u && groom.guideConstraints.size() == groom.GuideCount());
        // Guides are the flagged strands first; every guide passes through the tie, its point there pinned with the hair
        // before it (pinned scalp), the tie point a knot of its geometry at the strand's crossing.
        const std::vector<std::size_t> rows = GuideRestRows(groom);
        int pinnedRight = 0, tiedRight = 0;
        float worstCrossing = 0.0f;
        for (std::uint32_t rank = 0; rank < groom.GuideCount(); ++rank) {
            const HairGuideConstraint& c = groom.guideConstraints[rank];
            const std::uint32_t count = groom.guidePointCounts[rank];
            const int tp = TiePoint(c, count, 0u);
            tiedRight += c.tie == 0u && TieCount(c) == 1u && tp >= 2 ? 1 : 0;
            bool pins = tp >= 2;
            for (std::uint32_t p = 2; p < count && pins; ++p) pins = GuideMaskBit(c.pins, p) == (p <= static_cast<std::uint32_t>(tp));
            pinnedRight += pins ? 1 : 0;
            if (tp >= 2) {
                // The tie point lies in the ring.
                const Float3 at = groom.guideRestPoints[rows[rank] + tp];
                const Float3 d = at - groom.ties[0].center;
                const Float3 inPlane = d - groom.ties[0].axis * Dot(d, groom.ties[0].axis);
                worstCrossing = std::max(worstCrossing, Length(inPlane) - groom.ties[0].radius);
                CHECK(std::abs(c.tieParameter - static_cast<float>(tp) / static_cast<float>(count - 1u)) < 1.0e-6f);
            }
            CHECK(GuideRestStart(groom, rank) == static_cast<std::uint32_t>(tp - 1));
            // No rest state in the pinned part.
            for (int p = 0; p < tp - 1; ++p) CHECK(groom.guideRodRest[rows[rank] + p].tension == 0.0f);
        }
        CHECK(tiedRight == static_cast<int>(groom.GuideCount()));
        CHECK(pinnedRight == static_cast<int>(groom.GuideCount()));
        CHECK(worstCrossing <= 1.0e-4f);
        // Every strand is tied (tie parameter inside its length) and bound to guides only.
        int tied = 0;
        for (const HairStrandRecord& s : groom.strands) {
            tied += s.tieParameter > 0.05f && s.tieParameter < 0.95f ? 1 : 0;
            float total = 0.0f;
            for (int k = 0; k < 3; ++k) total += s.guideIndices[k] != HAIR_INVALID_INDEX ? s.guideWeights[k] : 0.0f;
            CHECK(std::abs(total - 1.0f) < 1.0e-4f);
        }
        CHECK(tied == static_cast<int>(groom.strands.size()));
        // The file keeps the rig, byte for byte.
        const std::filesystem::path path = std::filesystem::temp_directory_path() / "hair_tie_test.groom";
        CHECK(SaveGroomFile(path, groom, &error));
        BuiltGroom loaded;
        CHECK(LoadGroomFile(path, loaded, &error));
        CHECK(loaded.ties.size() == 1u && loaded.guideConstraints.size() == groom.guideConstraints.size());
        CHECK(BuiltGroomChecksum(loaded) == BuiltGroomChecksum(groom));
        std::filesystem::remove(path);
        if (Verbose()) {
            std::printf("  ponytail: %zu strands, %u guides, %u guide points, tie radius %.1f mm, worst crossing outside the ring %.2f mm\n", groom.strands.size(),
                groom.GuideCount(), groom.guidePointCounts.empty() ? 0u : static_cast<std::uint32_t>(groom.guideRestPoints.size()), groom.ties[0].radius * 1000.0f, worstCrossing * 1000.0f);
        }

        // The sidecar: the same tie read back from JSON ("through") finds every strand at its crossing.
        GroomSource bare = source;
        bare.ties.clear();
        bare.pins.clear();
        bare.strandTies.clear();
        bare.strandTieArcLengths.clear();
        char json[1024];
        const GroomTie& tie = source.ties[0];
        std::snprintf(json, sizeof(json),
            R"({"ties": [{"center": [%.9g, %.9g, %.9g], "axis": [%.9g, %.9g, %.9g], "radius": %.9g, "strands": "through", "grip": 0.02}],
                "pins": [{"tie": 0, "from": 0, "to": -1}]})",
            tie.center.x, tie.center.y, tie.center.z, tie.axis.x, tie.axis.y, tie.axis.z, tie.radius * 1.001f);
        CHECK(ReadGroomRig(json, bare, &error));
        if (!error.empty()) std::cerr << "  rig: " << error << "\n";
        int found = 0;
        float worstArc = 0.0f;
        for (std::size_t i = 0; i < source.strandTies.size() && i < bare.strandTies.size(); ++i) {
            found += bare.strandTies[i] == 0 ? 1 : 0;
            worstArc = std::max(worstArc, std::abs(bare.strandTieArcLengths[i] - source.strandTieArcLengths[i]));
        }
        CHECK(found == static_cast<int>(source.StrandCount()));
        CHECK(worstArc < 1.0e-4f);
        std::string bad;
        GroomSource broken = source;
        CHECK(!ReadGroomRig(R"({"ties": [{"radius": -1}]})", broken, &bad));
        CHECK(!ReadGroomRig(R"({"pins": [{"tie": 3}]})", broken, &bad));
        if (Verbose()) std::printf("  sidecar: %d of %u strands through the tie, arc lengths within %.3f mm\n", found, source.StrandCount(), worstArc * 1000.0f);
    }

    void TestBraidBuild()
    {
        const GroomSource source = GenerateBraid(Braid(900u));
        CHECK(ValidateGroomSource(source).empty());
        BuiltGroom groom;
        std::string error;
        CHECK(BuildGroom(source, nullptr, Build(), groom, &error));
        if (!error.empty()) std::cerr << "  braid: " << error << "\n";
        CHECK(ValidateBuiltGroom(groom).empty());
        CHECK(groom.GuideCount() == 3u && groom.bundles.size() == 3u);
        // Each bundle's guide is its rod (its first point the rod's root), through every tie of the rod in order.
        const std::vector<std::size_t> rows = GuideRestRows(groom);
        for (std::uint32_t b = 0; b < groom.bundles.size(); ++b) {
            const HairBundle& bundle = groom.bundles[b];
            CHECK(bundle.stiffness > 1.0f);
            const HairGuideConstraint& c = groom.guideConstraints[bundle.guideRank];
            CHECK(c.tie == 1u && TieCount(c) + 1u == groom.ties.size());
            CHECK(Length(groom.guideRestPoints[rows[bundle.guideRank]] - source.bundles[b].rod[0]) < 1.0e-6f);
            CHECK(c.radius == source.bundles[b].radius && c.tieParameter == 0.0f);
            for (std::uint32_t k = 0; k < TieCount(c); ++k) {
                const int tp = TiePoint(c, groom.guidePointCounts[bundle.guideRank], k);
                const Float3 d = groom.guideRestPoints[rows[bundle.guideRank] + tp] - groom.ties[1u + k].center;
                CHECK(Length(d) <= groom.ties[1u + k].radius);
                CHECK(groom.ties[1u + k].attach == HAIR_TIE_ATTACH_FREE);
            }
            CHECK(groom.guideRodRest[rows[bundle.guideRank] + 3].stiffness == bundle.stiffness);
        }
        // Members follow their own rod alone.
        int bound = 0;
        for (const HairStrandRecord& s : groom.strands) {
            bound += s.bundle < 3u && s.guideIndices[0] == groom.bundles[s.bundle].guideRank && s.guideWeights[0] == 1.0f &&
                s.guideIndices[1] == HAIR_INVALID_INDEX ? 1 : 0;
        }
        CHECK(bound == static_cast<int>(groom.strands.size()));
        if (Verbose()) {
            std::printf("  braid: %zu strands, %zu ties, rods of %u, %u, %u points, bundle stiffness x%.1f\n", groom.strands.size(), groom.ties.size(),
                groom.guidePointCounts[0], groom.guidePointCounts[1], groom.guidePointCounts[2], groom.bundles[0].stiffness);
        }
    }

    // --------------------------------------------------------------------------------------------------------------------
    // The ties on the CPU rod.

    // Every guide as a CPU strand at the head's home pose (the identity, the head at the origin), with its pins.
    struct TieGroom {
        BuiltGroom groom;
        std::vector<Strand> strands;
        std::vector<int> tiePoint;  // each guide's first tie point (-1: none)
        std::vector<float> slide;   // sliding: how far each guide's tie point has moved along the ring's axis
        RodSettings settings;
    };

    TieGroom MakeTieGroom(const GroomSource& source, bool pins)
    {
        TieGroom t;
        std::string error;
        BuildGroom(source, nullptr, Build(), t.groom, &error);
        if (!error.empty()) std::cerr << "  build: " << error << "\n";
        DefaultRest(t.groom);
        const std::vector<std::size_t> rows = GuideRestRows(t.groom);
        const RodCompliances c = RodCompliancesOf(t.groom.material);
        t.settings.bendCompliance = c.bendCompliance;
        t.settings.twistRatio = c.twistRatio;
        t.settings.damping = t.groom.material.drag;
        t.settings.shapeCompliance = 0.005f;
        t.settings.headRadius = kHead;
        t.settings.neckRadius = 0.0504f;
        t.settings.substepSeconds = 1.0f / 480.0f;
        for (std::uint32_t rank = 0; rank < t.groom.GuideCount(); ++rank) {
            const std::vector<Float3> points = GuideRestPoints(t.groom, rank);
            const std::span<const HairGuideRodRest> rest(t.groom.guideRodRest.data() + rows[rank], points.size());
            Strand s;
            for (const Float3& p : points) s.rest.push_back(p);
            s.rod = UnpackRodRest(rest);
            s.stiffness.resize(points.size());
            for (std::size_t i = 0; i < points.size(); ++i) s.stiffness[i] = rest[i].stiffness > 0.0f ? rest[i].stiffness : 1.0f;
            s.normal = t.groom.rootBindings[t.groom.guideStrandIndices[rank]].restNormal;
            s.x = s.previous = s.rigid = s.rest;
            s.frames.resize(points.size() - 1u);
            ResetFrames(s);
            s.reaction.assign(points.size(), 0.0f);
            const HairGuideConstraint& gc = t.groom.guideConstraints[rank];
            s.pinned.assign(points.size(), 0);
            for (std::uint32_t p = 2; p < points.size() && pins; ++p) s.pinned[p] = GuideMaskBit(gc.pins, p) ? 1 : 0;
            if (std::none_of(s.pinned.begin(), s.pinned.end(), [](char p) { return p != 0; })) s.pinned.clear();
            t.tiePoint.push_back(gc.tie == HAIR_INVALID_INDEX ? -1 : TiePoint(gc, static_cast<std::uint32_t>(points.size()), 0u));
            t.strands.push_back(std::move(s));
        }
        t.slide.assign(t.strands.size(), 0.0f);
        return t;
    }

    enum class Coupling { None, Substep, Frame };

    struct TieRun {
        float containment = 0.0f; // the largest distance of a member's tie point outside the ring (free tie: from the centroid)
        float speedEnd = 0.0f;    // the fastest point at the end
        float strainMax = 0.0f;
        bool finite = true;
        float reactionShare = 0.0f; // at the end: the pins' vertical reaction at the tie over the tail's weight (unit masses)
        float slideMax = 0.0f;      // sliding: the largest slide
        std::vector<Float3> tips;   // each guide's tip at the end
        Float3 tieCentroid{};       // the members' tie points' mean at the end
    };

    // The free tie (HAIR_TIE_ATTACH_FREE): the members' points kept within the radius of their centroid, the corrections'
    // mean taken off (the ring has no mass: no net impulse), four Jacobi rounds. `centre` (lagged: the frame's ring) given:
    // contained against it, nothing taken off.
    void ProjectFreeTie(TieGroom& t, float radius, const Float3* centre)
    {
        for (int round = 0; round < (centre ? 1 : 4); ++round) {
            Float3 c{};
            int n = 0;
            for (std::size_t g = 0; g < t.strands.size(); ++g) {
                if (t.tiePoint[g] < 0) continue;
                c = c + t.strands[g].x[t.tiePoint[g]];
                ++n;
            }
            if (n == 0) return;
            c = centre ? *centre : c * (1.0f / static_cast<float>(n));
            std::vector<Float3> move(t.strands.size());
            Float3 mean{};
            for (std::size_t g = 0; g < t.strands.size(); ++g) {
                if (t.tiePoint[g] < 0) continue;
                const Float3 d = t.strands[g].x[t.tiePoint[g]] - c;
                const float l = Length(d);
                if (l > radius) move[g] = d * (-(l - radius) / l);
                mean = mean + move[g];
            }
            mean = centre ? Float3{} : mean * (1.0f / static_cast<float>(n));
            for (std::size_t g = 0; g < t.strands.size(); ++g) {
                if (t.tiePoint[g] >= 0) t.strands[g].x[t.tiePoint[g]] = t.strands[g].x[t.tiePoint[g]] + move[g] - mean;
            }
        }
    }

    // `frames` frames of 1/60 s with the head at yaw(frame) (degrees) and the tie: transform ties as pins (sliding: moved
    // along the axis by the 1D Coulomb law), free ties projected between the substep's parts (Coupling::Substep), or against
    // the ring of the frame's start moved on at its velocity (Coupling::Frame). `release` frame: the tie is let go.
    template <class Yaw> TieRun RunTie(TieGroom& t, int frames, Yaw yaw, Coupling coupling, int release = -1, Float3 tipLoad = {})
    {
        TieRun r;
        const HairTie& tie = t.groom.ties[0];
        const int substeps = 8;
        RodSettings s = t.settings;
        s.substepSeconds = 1.0f / (60.0f * substeps);
        s.tipLoad = tipLoad;
        const float h = s.substepSeconds;
        Float3 ringPrevious{}, ringNow{};
        bool ringKnown = false;
        HairQuat q0 = HairQuatAxisAngle(Float3{ 0.0f, 1.0f, 0.0f }, yaw(0) * kPi / 180.0f);
        for (int f = 1; f <= frames; ++f) {
            if (f == release) {
                for (std::size_t g = 0; g < t.strands.size(); ++g) {
                    t.strands[g].pinned.clear();
                    t.tiePoint[g] = -1;
                }
            }
            const HairQuat q1 = HairQuatAxisAngle(Float3{ 0.0f, 1.0f, 0.0f }, yaw(f) * kPi / 180.0f);
            // The lagged ring: the members' centroid at the frame's start, moved on at its last frame's velocity.
            Float3 ringStart{};
            int members = 0;
            for (std::size_t g = 0; g < t.strands.size(); ++g) {
                if (t.tiePoint[g] >= 0) {
                    ringStart = ringStart + t.strands[g].x[t.tiePoint[g]];
                    ++members;
                }
            }
            if (members > 0) ringStart = ringStart * (1.0f / static_cast<float>(members));
            if (!ringKnown) ringPrevious = ringStart;
            const Float3 ringVelocity = (ringStart - ringPrevious) * 60.0f;
            ringPrevious = ringStart;
            ringKnown = true;
            for (int k = 1; k <= substeps; ++k) {
                const float share = static_cast<float>(k) / static_cast<float>(substeps);
                const HairQuat q = HairQuatNlerp(q0, q1, share);
                const Float3 axis = HairQuatRotate(q, tie.axis);
                std::vector<SubstepStats> stats(t.strands.size());
                for (std::size_t g = 0; g < t.strands.size(); ++g) {
                    Strand& strand = t.strands[g];
                    Turn(strand, q);
                    if (tie.mode == HAIR_TIE_MODE_SLIDING && t.tiePoint[g] >= 0) strand.rigid[t.tiePoint[g]] = strand.rigid[t.tiePoint[g]] + axis * t.slide[g];
                    SubstepSolve(strand, s, Float3{}, stats[g]);
                }
                ringNow = ringStart + ringVelocity * (share / 60.0f);
                const bool free = tie.attach == HAIR_TIE_ATTACH_FREE && coupling != Coupling::None;
                // A free tie's points are anchors of the stretch passes: the projection before each pass stands.
                for (std::size_t g = 0; g < t.strands.size() && free && Env("HAIR_TIE_ANCHOR", 0) != 0; ++g) {
                    t.strands[g].stretchAnchors.assign(t.strands[g].x.size(), 0);
                    if (t.tiePoint[g] >= 0) t.strands[g].stretchAnchors[t.tiePoint[g]] = 1;
                }
                for (int pass = 0; pass < 3; ++pass) {
                    if (free) ProjectFreeTie(t, tie.radius, coupling == Coupling::Frame ? &ringNow : nullptr);
                    for (std::size_t g = 0; g < t.strands.size(); ++g) SubstepStretchPass(t.strands[g], s, pass, stats[g]);
                }
                if (free && Env("HAIR_TIE_FINAL", 0) != 0) ProjectFreeTie(t, tie.radius, coupling == Coupling::Frame ? &ringNow : nullptr);
                for (std::size_t g = 0; g < t.strands.size(); ++g) {
                    Strand& strand = t.strands[g];
                    SubstepFinish(strand, s, stats[g]);
                    r.strainMax = std::max(r.strainMax, stats[g].peakStrain);
                    // Sliding: the pin's pull along the axis against the ring's grip (1D Coulomb, per unit mass over the substep).
                    if (tie.mode == HAIR_TIE_MODE_SLIDING && t.tiePoint[g] >= 0 && !strand.pinReaction.empty()) {
                        const int tp = t.tiePoint[g];
                        const float l = Length(strand.rest[tp + 1] - strand.rest[tp]);
                        const float grip = tie.grip / l * h * h;
                        // The pull along the axis: the net reaction of the clamp (the tie point and the pinned point before it).
                        const float along = Dot(ClampReaction(strand, tp), axis);
                        if (std::abs(along) > tie.staticFriction * grip) {
                            // What is left moves the hair past the tie (its mass: the points past it, unit masses), as the shader.
                            const float tail = static_cast<float>(std::max<std::size_t>(strand.x.size() - 1u - static_cast<std::size_t>(tp), 1u));
                            const float slid = (std::abs(along) - tie.kineticFriction * grip) / tail * (along > 0.0f ? 1.0f : -1.0f);
                            t.slide[g] = std::clamp(t.slide[g] + slid, -l, l);
                        }
                        r.slideMax = std::max(r.slideMax, std::abs(t.slide[g]));
                    }
                }
            }
            q0 = q1;
            for (const Strand& strand : t.strands) {
                for (const Float3& p : strand.x) r.finite = r.finite && std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z);
            }
            // Containment of every member's tie point: in the ring (on the transform) or near the centroid (free).
            Float3 centroid{};
            int n = 0;
            for (std::size_t g = 0; g < t.strands.size(); ++g) {
                if (t.tiePoint[g] < 0) continue;
                centroid = centroid + t.strands[g].x[t.tiePoint[g]];
                ++n;
            }
            if (n > 0) centroid = centroid * (1.0f / static_cast<float>(n));
            r.tieCentroid = centroid;
            for (std::size_t g = 0; g < t.strands.size(); ++g) {
                if (t.tiePoint[g] < 0) continue;
                const Float3 p = t.strands[g].x[t.tiePoint[g]];
                if (tie.attach == HAIR_TIE_ATTACH_FREE) {
                    r.containment = std::max(r.containment, Length(p - centroid) - tie.radius);
                } else {
                    const Float3 centre = HairQuatRotate(q1, tie.center);
                    const Float3 axis = HairQuatRotate(q1, tie.axis);
                    const Float3 d = p - centre;
                    r.containment = std::max(r.containment, Length(d - axis * Dot(d, axis)) - tie.radius);
                }
            }
        }
        float speed = 0.0f, reaction = 0.0f, weight = 0.0f;
        for (std::size_t g = 0; g < t.strands.size(); ++g) {
            const Strand& strand = t.strands[g];
            for (std::size_t j = 2; j < strand.x.size(); ++j) speed = std::max(speed, Length(strand.x[j] - strand.previous[j]) / h);
            r.tips.push_back(strand.x.back());
            const int tp = t.tiePoint[g];
            if (tp >= 2 && !strand.pinReaction.empty()) {
                reaction += ClampReaction(strand, tp).y; // the clamp's couple cancels over its points
                weight += static_cast<float>(strand.x.size() - 1u - static_cast<std::size_t>(tp)) * 9.81f * h * h;
            }
        }
        r.speedEnd = speed;
        r.reactionShare = weight > 0.0f ? -reaction / weight : 0.0f; // the rows pull the pins down: the tie holds the tail up
        return r;
    }

    float Shake(int frame) { return 40.0f * std::sin(2.0f * kPi * 3.0f * std::min(frame, 45) / 60.0f); } // hair_stress.cs's shake_hard
    float TurnHead(int frame) { return 90.0f * std::clamp(frame / 30.0f, 0.0f, 1.0f); }                     // a 90 degree turn in half a second

    void TestPonytailLocked()
    {
        TieGroom t = MakeTieGroom(GeneratePonytail(Ponytail(200u)), true);
        // At rest: the tail hangs from the tie, the tie carries its weight; it stays where it was groomed.
        const TieRun rest = RunTie(t, 90, [](int) { return 0.0f; }, Coupling::None);
        float drift = 0.0f;
        std::size_t driftGuide = 0, driftPoint = 0;
        for (std::size_t g = 0; g < t.strands.size(); ++g) {
            const Strand& s = t.strands[g];
            for (std::size_t j = 2; j < s.x.size(); ++j) {
                if (Length(s.x[j] - s.rigid[j]) > drift) {
                    drift = Length(s.x[j] - s.rigid[j]);
                    driftGuide = g;
                    driftPoint = j;
                }
            }
        }
        if (Verbose()) {
            const Strand& s = t.strands[driftGuide];
            std::printf("  locked tie, at rest: the most drift at guide %zu point %zu of %zu (tie point %d), gap to the colliders %.2f mm\n", driftGuide, driftPoint,
                s.x.size(), t.tiePoint[driftGuide], NearestGap(s, s.rigid[driftPoint], t.settings) * 1000.0f);
        }
        CHECK(rest.finite);
        CHECK(rest.containment <= 1.0e-5f);
        CHECK(std::abs(rest.reactionShare - 1.0f) < 0.1f);
        CHECK(drift < 0.01f);
        if (Verbose()) {
            // The same groom's guides without pins or tie, at rest: does the shape hold without the tie?
            ProceduralGroomSettings loose = Ponytail(200u);
            loose.pinScalp = false;
            loose.tieAttach = GroomTieAttach::Free;
            TieGroom u = MakeTieGroom(GeneratePonytail(loose), true);
            const TieRun r = RunTie(u, 90, [](int) { return 0.0f; }, Coupling::None);
            float d = 0.0f;
            for (const Strand& s : u.strands) {
                for (std::size_t j = 2; j < s.x.size(); ++j) d = std::max(d, Length(s.x[j] - s.rigid[j]));
            }
            std::printf("  the guides alone (no pins, no tie) at rest: drift %.2f mm, end speed %.3f m/s\n", d * 1000.0f, r.speedEnd);
        }
        t = MakeTieGroom(GeneratePonytail(Ponytail(200u)), true);
        const TieRun shake = RunTie(t, 45 + 120, Shake, Coupling::None);
        t = MakeTieGroom(GeneratePonytail(Ponytail(200u)), true);
        CHECK(shake.finite && shake.containment <= 1.0e-5f && shake.strainMax < 0.05f);
        const TieRun turn = RunTie(t, 30 + 120, TurnHead, Coupling::None);
        CHECK(turn.finite && turn.containment <= 1.0e-5f && turn.strainMax < 0.05f);
        if (Verbose()) {
            std::printf("  locked tie, at rest: tie reaction / tail weight %.3f, drift %.2f mm, end speed %.3f m/s\n", rest.reactionShare, drift * 1000.0f, rest.speedEnd);
            std::printf("  locked tie, shake_hard: containment %.3f mm, strain max %.2f%%, end speed %.3f m/s; turn: %.3f mm, %.2f%%, %.3f m/s\n",
                shake.containment * 1000.0f, shake.strainMax * 100.0f, shake.speedEnd, turn.containment * 1000.0f, turn.strainMax * 100.0f, turn.speedEnd);
        }
    }

    void TestTieRemoved()
    {
        for (const float pull : { 0.0f, 0.005f }) {
        TieGroom t = MakeTieGroom(GeneratePonytail(Ponytail(200u)), true);
        t.settings.shapeCompliance = pull;
        Float3 before{};
        for (std::size_t g = 0; g < t.strands.size(); ++g) before = before + t.strands[g].x[t.tiePoint[g]];
        before = before * (1.0f / static_cast<float>(t.strands.size()));
        std::vector<int> tiePoints = t.tiePoint;
        const TieRun r = RunTie(t, 30 + 120, [](int) { return 0.0f; }, Coupling::None, 30);
        Float3 after{};
        for (std::size_t g = 0; g < t.strands.size(); ++g) after = after + t.strands[g].x[tiePoints[g]];
        after = after * (1.0f / static_cast<float>(t.strands.size()));
        // Released, the hair falls free (with the pull off: the default pull holds it near its groomed shape): the tie's
        // points drop, nothing explodes.
        CHECK(r.finite);
        CHECK(pull > 0.0f || before.y - after.y > 0.01f);
        CHECK(r.strainMax < 0.05f);
        CHECK(r.speedEnd < 2.0f);
        if (Verbose()) {
            std::printf("  tie removed (pull %.3f): the tie's points fell %.1f mm in 2 s, strain max %.2f%%, end speed %.3f m/s\n", pull, (before.y - after.y) * 1000.0f,
                r.strainMax * 100.0f, r.speedEnd);
        }
        }
    }

    void TestSliding()
    {
        ProceduralGroomSettings settings = Ponytail(200u);
        settings.tieMode = GroomTieMode::Sliding;
        settings.tieGrip = 0.02f; // N a member guide; mu_s 0.4: it holds 8 mN
        // A pull on each guide's tip: 3 mN (with the tail's weight, under the friction) and 12 mN (over it).
        const GroomPhysicalMaterial m;
        const float linear = m.fibreCount * m.fibreDensity * kPi * m.fibreRadius * m.fibreRadius;
        float slides[3] = {};
        const float pulls[3] = { 0.0f, 0.003f, 0.012f };
        for (int i = 0; i < 3; ++i) {
            TieGroom t = MakeTieGroom(GeneratePonytail(settings), true);
            const float tipSegment = Length(t.strands[0].rest.back() - t.strands[0].rest[t.strands[0].rest.size() - 2u]);
            const float tipMass = linear * tipSegment;
            const TieRun r = RunTie(t, 60, [](int) { return 0.0f; }, Coupling::None, -1, Float3{ 0.0f, -pulls[i] / tipMass, 0.0f });
            CHECK(r.finite);
            slides[i] = r.slideMax;
        }
        CHECK(slides[0] < 2.0e-4f);
        CHECK(slides[1] < 2.0e-4f);
        CHECK(slides[2] > 2.0e-3f);
        if (Verbose()) std::printf("  sliding tie (holds 8 mN): slide with no pull %.3f mm, 3 mN %.3f mm, 12 mN %.3f mm in 1 s\n", slides[0] * 1000.0f, slides[1] * 1000.0f, slides[2] * 1000.0f);
    }

    // The free tie's formulations on a ponytail of continuous guides (no pins): coupled in every substep (what the simulate
    // pass does for a free tie's members in one wave), lagged a frame (a ring from the frame's start: what a tie with more
    // members than a wave would need), and none (the strands alone); the tie on the transform as the reference shape.
    void TestFreeTieFormulations()
    {
        ProceduralGroomSettings settings = Ponytail(200u);
        settings.tieAttach = GroomTieAttach::Free;
        settings.pinScalp = false;
        settings.tieRadius = 0.012f;
        const GroomSource source = GeneratePonytail(settings);
        const auto run = [&](Coupling coupling, auto yaw, int frames) {
            TieGroom t = MakeTieGroom(source, true);
            return RunTie(t, frames, yaw, coupling);
        };
        const TieRun coupled = run(Coupling::Substep, Shake, 45 + 60);
        const TieRun lagged = run(Coupling::Frame, Shake, 45 + 60);
        const TieRun none = run(Coupling::None, Shake, 45 + 60);
        float laggedTips = 0.0f, noneTips = 0.0f;
        for (std::size_t g = 0; g < coupled.tips.size(); ++g) {
            laggedTips = std::max(laggedTips, Length(lagged.tips[g] - coupled.tips[g]));
            noneTips = std::max(noneTips, Length(none.tips[g] - coupled.tips[g]));
        }
        CHECK(coupled.finite && lagged.finite);
        CHECK(coupled.containment < 0.008f); // (HAIR_TIE_FINAL=1, a projection after the last pass: 0 mm but 16% strain peaks)
        CHECK(coupled.containment < none.containment);
        std::printf("  free tie on shake_hard: containment coupled %.2f mm, lagged %.2f mm, none %.2f mm; strain max %.2f / %.2f / %.2f%%;"
                    " tips from the coupled run: lagged %.1f mm, none %.1f mm; end speed %.3f / %.3f / %.3f m/s\n",
            coupled.containment * 1000.0f, lagged.containment * 1000.0f, none.containment * 1000.0f, coupled.strainMax * 100.0f, lagged.strainMax * 100.0f,
            none.strainMax * 100.0f, laggedTips * 1000.0f, noneTips * 1000.0f, coupled.speedEnd, lagged.speedEnd, none.speedEnd);
    }

    void TestBraidRun()
    {
        TieGroom t = MakeTieGroom(GenerateBraid(Braid(300u)), true);
        // The braid's free ties: each rod's points at every tie kept near the three's centroid. Measured per tie.
        const int substeps = 8;
        RodSettings s = t.settings;
        s.substepSeconds = 1.0f / (60.0f * substeps);
        const std::uint32_t tieCount = static_cast<std::uint32_t>(t.groom.ties.size());
        float worst[2] = { 0.0f, 0.0f }; // coupled, none
        float strainMax = 0.0f;
        bool finite = true;
        for (int coupled = 1; coupled >= 0; --coupled) {
            TieGroom run = MakeTieGroom(GenerateBraid(Braid(300u)), true);
            for (std::size_t g = 0; g < run.strands.size() && coupled && Env("HAIR_TIE_ANCHOR", 0) != 0; ++g) {
                run.strands[g].stretchAnchors.assign(run.strands[g].x.size(), 0);
                for (std::uint32_t p = 2; p < run.strands[g].x.size(); ++p) run.strands[g].stretchAnchors[p] = GuideMaskBit(run.groom.guideConstraints[g].tiePoints, p) ? 1 : 0;
            }
            HairQuat q0 = HairQuatIdentity();
            for (int f = 1; f <= 45 + 60; ++f) {
                const HairQuat q1 = HairQuatAxisAngle(Float3{ 0.0f, 1.0f, 0.0f }, Shake(f) * kPi / 180.0f);
                for (int k = 1; k <= substeps; ++k) {
                    const HairQuat q = HairQuatNlerp(q0, q1, static_cast<float>(k) / static_cast<float>(substeps));
                    std::vector<SubstepStats> stats(run.strands.size());
                    for (std::size_t g = 0; g < run.strands.size(); ++g) {
                        Turn(run.strands[g], q);
                        SubstepSolve(run.strands[g], s, Float3{}, stats[g]);
                    }
                    for (int pass = 0; pass < 3; ++pass) {
                        for (std::uint32_t tie = 1; tie < tieCount && coupled; ++tie) {
                            // The rods' points at this tie: tie - 1 is each rod's (tie - first)-th tie point.
                            for (std::size_t g = 0; g < run.strands.size(); ++g) {
                                run.tiePoint[g] = TiePoint(run.groom.guideConstraints[g], static_cast<std::uint32_t>(run.strands[g].x.size()), tie - 1u);
                            }
                            ProjectFreeTie(run, run.groom.ties[tie].radius, nullptr);
                        }
                        for (std::size_t g = 0; g < run.strands.size(); ++g) SubstepStretchPass(run.strands[g], s, pass, stats[g]);
                    }
                    for (std::uint32_t tie = 1; tie < tieCount && coupled && Env("HAIR_TIE_FINAL", 0) != 0; ++tie) {
                        for (std::size_t g = 0; g < run.strands.size(); ++g) {
                            run.tiePoint[g] = TiePoint(run.groom.guideConstraints[g], static_cast<std::uint32_t>(run.strands[g].x.size()), tie - 1u);
                        }
                        ProjectFreeTie(run, run.groom.ties[tie].radius, nullptr);
                    }
                    for (std::size_t g = 0; g < run.strands.size(); ++g) {
                        SubstepFinish(run.strands[g], s, stats[g]);
                        strainMax = std::max(strainMax, coupled ? stats[g].peakStrain : 0.0f);
                    }
                }
                q0 = q1;
                for (std::uint32_t tie = 1; tie < tieCount; ++tie) {
                    Float3 c{};
                    std::vector<Float3> at;
                    for (std::size_t g = 0; g < run.strands.size(); ++g) {
                        at.push_back(run.strands[g].x[TiePoint(run.groom.guideConstraints[g], static_cast<std::uint32_t>(run.strands[g].x.size()), tie - 1u)]);
                        c = c + at.back() * (1.0f / 3.0f);
                    }
                    for (const Float3& p : at) {
                        worst[coupled ? 0 : 1] = std::max(worst[coupled ? 0 : 1], Length(p - c) - run.groom.ties[tie].radius);
                        finite = finite && std::isfinite(p.x);
                    }
                }
            }
        }
        CHECK(finite);
        CHECK(worst[0] < 0.002f);
        CHECK(strainMax < 0.05f);
        std::printf("  braid on shake_hard: the rods' farthest from a tie's centroid past its radius: coupled %.2f mm, without the ties %.2f mm; strain max %.2f%%\n",
            worst[0] * 1000.0f, worst[1] * 1000.0f, strainMax * 100.0f);
    }

} // namespace

int RunHairTieTests()
{
    g_failures = 0;
    TestPonytailBuild();
    TestBraidBuild();
    TestPonytailLocked();
    TestTieRemoved();
    TestSliding();
    TestFreeTieFormulations();
    TestBraidRun();
    std::cout << "tie tests: " << g_failures << " failed checks\n";
    return g_failures;
}
