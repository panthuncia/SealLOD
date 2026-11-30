// Tests of step S6's variation (GroomVariation.h; docs/hair.md, "Variation (S6)"): off changes nothing, a seed gives one
// groom and another seed another, the factors have the spread and the spatial correlation asked for, a curl's amplitude
// and phase change about its centre line while its root and a straight strand stay, and a varied guide's rest state is its
// own equilibrium (the variation comes before the inverse) where the same factors put on after it are not. Run from
// HairCoreTests.cpp's main() (HAIR_VARIATION_ONLY=1 alone).

#include "Hair/GroomBuilder.h"
#include "Hair/GroomVariation.h"
#include "Hair/HairRodCpu.h"
#include "Hair/ProceduralGroom.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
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

    ProceduralGroomSettings CurlyGroom(std::uint32_t strands)
    {
        // hair_stress.cs's curly groom, in metres, on a 9 cm head.
        ProceduralGroomSettings s;
        s.strandCount = strands;
        s.pointsPerStrand = 65u;
        s.style = ProceduralHairStyle::Curly;
        s.seed = 13u;
        s.strandLength = 0.25f;
        s.waveAmplitude = 0.005f;
        s.waveCount = 8.0f;
        s.droop = 6.0f;
        s.capRadius = 0.09f;
        return s;
    }

    bool Build(const GroomSource& source, const GroomVariationSettings& variation, BuiltGroom& groom, std::uint32_t guides = 256u)
    {
        GroomBuildSettings build;
        build.maxVertexLevel = 6u;
        build.maxGuideCount = guides;
        build.variation = variation;
        std::string error;
        const bool ok = BuildGroom(source, nullptr, build, groom, &error);
        if (!ok) std::cerr << "build failed: " << error << "\n";
        return ok;
    }

    void TestOffAndSeeds()
    {
        const GroomSource source = GenerateGroomOnSphereCap(CurlyGroom(2000u));
        BuiltGroom plain, zero, a, a2, b;
        CHECK(Build(source, GroomVariationSettings{}, plain));
        GroomVariationSettings none;
        none.seed = 7u; // a seed alone varies nothing
        CHECK(Build(source, none, zero));
        CHECK(BuiltGroomChecksum(plain) == BuiltGroomChecksum(zero));
        GroomVariationSettings v = PresetGroomVariation();
        CHECK(Build(source, v, a));
        CHECK(Build(source, v, a2));
        v.seed = 2u;
        CHECK(Build(source, v, b));
        CHECK(BuiltGroomChecksum(a) == BuiltGroomChecksum(a2));
        CHECK(BuiltGroomChecksum(a) != BuiltGroomChecksum(plain));
        CHECK(BuiltGroomChecksum(a) != BuiltGroomChecksum(b));
        std::cout << "variation: checksums plain " << std::hex << BuiltGroomChecksum(plain) << ", seed 1 " << BuiltGroomChecksum(a) << " (twice "
                  << BuiltGroomChecksum(a2) << "), seed 2 " << BuiltGroomChecksum(b) << std::dec << "\n";
    }

    void TestSpreadAndCorrelation()
    {
        // The latent's spread and its correlation against root distance, over a few thousand roots on the head.
        const GroomSource source = GenerateGroomOnSphereCap(CurlyGroom(4000u));
        GroomVariationSettings v = PresetGroomVariation();
        GroomVariationField field(v);
        std::vector<Float3> roots;
        std::vector<float> z;
        double sum = 0.0, sum2 = 0.0;
        for (std::uint32_t s = 0; s < source.StrandCount(); ++s) roots.push_back(source.positions[source.StrandPointOffset(s)]);
        field.Normalize(roots);
        for (std::uint32_t s = 0; s < source.StrandCount(); ++s) {
            z.push_back(field.Latent(VariedQuantity::Radius, s, roots[s]));
            sum += z.back();
            sum2 += static_cast<double>(z.back()) * z.back();
        }
        const double n = static_cast<double>(z.size()), mean = sum / n, sd = std::sqrt(sum2 / n - mean * mean);
        // Correlation of pairs closer than half the length and further than three lengths (the strand's own share, 0.3 of the
        // variance, is uncorrelated: near pairs approach the clump share, 0.7).
        double nearProduct = 0.0, farProduct = 0.0;
        int nearCount = 0, farCount = 0;
        for (std::size_t i = 0; i < roots.size(); i += 3u) {
            for (std::size_t j = i + 1u; j < roots.size(); j += 7u) {
                const float d = Length(roots[i] - roots[j]);
                const double product = (z[i] - mean) * (z[j] - mean) / (sd * sd);
                if (d < 0.5f * v.correlationLength) { nearProduct += product; ++nearCount; }
                else if (d > 3.0f * v.correlationLength) { farProduct += product; ++farCount; }
            }
        }
        const double nearCorrelation = nearProduct / std::max(nearCount, 1), farCorrelation = farProduct / std::max(farCount, 1);
        std::cout << "variation: latent mean " << mean << ", sd " << sd << "; correlation near " << nearCorrelation << " (" << nearCount << " pairs), far "
                  << farCorrelation << " (" << farCount << " pairs)\n";
        CHECK(std::abs(mean) < 0.1); // the field normalized over these roots: the strands' own draws are left
        CHECK(sd > 0.75 && sd < 1.2);
        CHECK(nearCorrelation > 0.45 && nearCorrelation < 0.85);
        CHECK(std::abs(farCorrelation) < 0.2);

        // The guides' factors: stiffness ln-spread sqrt(4 sigma_r^2 + sigma_m^2), friction sigma_f, median ~1.
        BuiltGroom groom;
        CHECK(Build(source, v, groom, 1024u));
        std::vector<double> lnStiffness, lnFriction;
        const std::vector<std::size_t> rows = GuideRestRows(groom);
        for (std::uint32_t rank = 0; rank < groom.GuideCount(); ++rank) {
            const HairGuideRodRest& r = groom.guideRodRest[rows[rank]];
            lnStiffness.push_back(std::log(r.stiffness > 0.0f ? r.stiffness : 1.0f));
            lnFriction.push_back(std::log(r.friction > 0.0f ? r.friction : 1.0f));
            CHECK(r.mass >= 0.0f && r.friction >= 0.0f);
        }
        const auto spread = [](const std::vector<double>& x) {
            double m = 0.0, m2 = 0.0;
            for (double v2 : x) { m += v2; m2 += v2 * v2; }
            m /= static_cast<double>(x.size());
            return std::sqrt(m2 / static_cast<double>(x.size()) - m * m);
        };
        const double expected = std::sqrt(4.0 * v.radius * v.radius + v.modulus * v.modulus);
        std::cout << "variation: ln stiffness sd " << spread(lnStiffness) << " (asked " << expected << "), ln friction sd " << spread(lnFriction) << " (asked "
                  << v.friction << ")\n";
        CHECK(std::abs(spread(lnStiffness) / expected - 1.0) < 0.25);
        CHECK(std::abs(spread(lnFriction) / v.friction - 1.0) < 0.25);
        const GroomVariationStats stats = DescribeGuideVariation(groom);
        CHECK(stats.guides == groom.GuideCount());
        CHECK(std::abs(stats.stiffness[2] - 1.0f) < 0.1f && std::abs(stats.friction[2] - 1.0f) < 0.1f);
        CHECK(stats.stiffness[0] >= std::exp(-v.bound * static_cast<float>(expected) * 1.01f - 0.1f));
    }

    void TestCurl()
    {
        // A helix of radius 5 mm and pitch 3 cm along -y, 8 turns, 129 points.
        const auto helix = [](float radius, float phase) {
            std::vector<Float3> p;
            for (int i = 0; i <= 128; ++i) {
                const float t = static_cast<float>(i) / 128.0f, angle = 2.0f * kPi * 8.0f * t + phase;
                p.push_back({ radius * std::cos(angle), -0.24f * t, radius * std::sin(angle) });
            }
            return p;
        };
        // Offsets from the axis in the middle of the strand (a turn from either end).
        const auto radiusAt = [](const std::vector<Float3>& p, int i) { return std::sqrt(p[i].x * p[i].x + p[i].z * p[i].z); };
        std::vector<Float3> same = helix(0.005f, 0.0f);
        const std::vector<Float3> original = same;
        CHECK(VaryStrandCurl(same, 1.0f, 0.0f));
        float worst = 0.0f;
        for (std::size_t i = 0; i < same.size(); ++i) worst = std::max(worst, Length(same[i] - original[i]));
        CHECK(worst < 1.0e-6f); // amplitude 1 and phase 0: the strand as it was

        std::vector<Float3> wider = helix(0.005f, 0.0f);
        CHECK(VaryStrandCurl(wider, 1.2f, 0.0f));
        for (int i = 40; i <= 88; i += 8) CHECK(std::abs(radiusAt(wider, i) / 0.005f - 1.2f) < 0.03f);
        CHECK(Length(wider[0] - original[0]) == 0.0f && Length(wider[1] - original[1]) < 1.0e-4f); // the root and its exit stay

        // A turn of the curl about its centre line is a phase shift of the helix (the axis is the centre line).
        std::vector<Float3> turned = helix(0.005f, 0.0f);
        const std::vector<Float3> shifted = helix(0.005f, 0.6f);
        CHECK(VaryStrandCurl(turned, 1.0f, 0.6f));
        float phaseError = 0.0f;
        for (int i = 40; i <= 88; ++i) phaseError = std::max(phaseError, Length(turned[i] - shifted[i]));
        std::cout << "variation: helix radius x1.2 at mid " << radiusAt(wider, 64) / 0.005f << ", phase 0.6 rad off a shifted helix by " << phaseError * 1000.0f << " mm\n";
        CHECK(phaseError < 2.5e-4f);

        // A straight drooping strand (a quarter turn) is not a curl.
        std::vector<Float3> droop;
        for (int i = 0; i <= 32; ++i) {
            const float a = 0.5f * kPi * static_cast<float>(i) / 32.0f;
            droop.push_back({ 0.25f * (1.0f - std::cos(a)) / (0.5f * kPi), -0.25f * std::sin(a) / (0.5f * kPi), 0.0f });
        }
        const std::vector<Float3> droop0 = droop;
        CHECK(!VaryStrandCurl(droop, 1.3f, 1.0f));
        CHECK(droop == droop0);
    }

    // The fastest a guide moves from its groomed shape in its first frames, released at rest, pull off, no colliders.
    float ReleaseDrift(const BuiltGroom& groom, std::uint32_t frames)
    {
        RodSettings s;
        s.shapeCompliance = 0.0f;
        s.head = false;
        s.neck = false;
        float worst = 0.0f;
        const std::vector<std::size_t> rows = GuideRestRows(groom);
        for (std::uint32_t rank = 0; rank < groom.GuideCount(); ++rank) {
            const std::vector<Float3> rest = GuideRestPoints(groom, rank);
            Strand strand;
            strand.rest = rest;
            strand.rod = UnpackRodRest(std::span<const HairGuideRodRest>(groom.guideRodRest).subspan(rows[rank], rest.size()));
            for (std::size_t i = 0; i < rest.size(); ++i) {
                const float f = groom.guideRodRest[rows[rank] + i].stiffness;
                strand.stiffness.push_back(f > 0.0f ? f : 1.0f);
            }
            strand.normal = groom.rootBindings[groom.guideStrandIndices[rank]].restNormal;
            strand.x = strand.previous = strand.rigid = strand.rest;
            strand.frames.assign(rest.size() - 1u, HairQuatIdentity());
            ResetFrames(strand);
            strand.reaction.assign(rest.size(), 0.0f);
            for (std::uint32_t f = 0; f < frames; ++f) Frame(strand, s, 1.0f / 60.0f, HairQuatIdentity(), Float3{}, HairQuatIdentity(), Float3{}, 0, 4);
            for (std::size_t i = 0; i < rest.size(); ++i) worst = std::max(worst, Length(strand.x[i] - strand.rest[i]));
        }
        return worst;
    }

    void TestEquilibrium()
    {
        // A varied groom's rest state solved after the variation (as the runtime does) holds the groomed shape as the
        // unvaried one does; the same stiffness factors put on after the rest state was solved do not.
        const GroomSource source = GenerateGroomOnSphereCap(CurlyGroom(600u));
        GroomVariationSettings v = PresetGroomVariation();
        v.curlAmplitude = v.curlPhase = 0.0f; // the material alone: the same geometry in all three
        v.radius = 0.2f;                      // large enough that a mismatched rest state shows
        RodInverseSettings inverse;
        inverse.stiffenToBounds = true;
        BuiltGroom plain, varied, late;
        CHECK(Build(source, GroomVariationSettings{}, plain, 64u));
        CHECK(Build(source, v, varied, 64u));
        late = plain;
        inverse.compliances = RodCompliancesOf(plain.material);
        ApplyRodInverse(plain, {}, inverse, nullptr);
        ApplyRodInverse(varied, {}, inverse, nullptr);
        ApplyRodInverse(late, {}, inverse, nullptr);
        // The varied factors onto the late groom's rows after its rest state (stiffening to the bounds kept).
        BuiltGroom variedOnly;
        CHECK(Build(source, v, variedOnly, 64u));
        for (std::size_t row = 0; row < late.guideRodRest.size(); ++row) {
            const float f = variedOnly.guideRodRest[row].stiffness > 0.0f ? variedOnly.guideRodRest[row].stiffness : 1.0f;
            const float s = late.guideRodRest[row].stiffness > 0.0f ? late.guideRodRest[row].stiffness : 1.0f;
            late.guideRodRest[row].stiffness = s * f;
        }
        const float drift0 = ReleaseDrift(plain, 3u), drift1 = ReleaseDrift(varied, 3u), drift2 = ReleaseDrift(late, 3u);
        std::cout << "variation: largest drift 3 frames after release, pull off: unvaried " << drift0 * 1000.0f << " mm, varied before the rest state "
                  << drift1 * 1000.0f << " mm, varied after it " << drift2 * 1000.0f << " mm\n";
        CHECK(drift1 < 2.0f * drift0 + 1.0e-4f);
        CHECK(drift2 > 3.0f * drift1);
    }

} // namespace

int RunHairVariationTests()
{
    g_failures = 0;
    TestOffAndSeeds();
    TestSpreadAndCorrelation();
    TestCurl();
    TestEquilibrium();
    return g_failures;
}
