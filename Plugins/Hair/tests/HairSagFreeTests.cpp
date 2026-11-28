// Tests of the sag-free solver: its rest state (HairSagFree.h) and a CPU version of its substep, the same steps in the
// same order as hairSagFree.hlsli with the constraint rows and block arithmetic of HairSagFreeShared.h, the text the
// shader compiles (here the root is held still, the head is a sphere collider and the air is still). Run from HairCoreTests.cpp's main(). The numbers it prints are the
// ones docs/hair.md quotes.

#include "Hair/GroomBuilder.h"
#include "Hair/HairSagFree.h"
#include "Hair/HairSagFreeShared.h"
#include "Hair/ProceduralGroom.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <random>
#include <string>
#include <vector>

using namespace br::hair;

namespace {

    int g_failures = 0;

#define CHECK(condition) \
    do { \
        if (!(condition)) { \
            std::cerr << __FILE__ << "(" << __LINE__ << "): check failed: " #condition "\n"; \
            ++g_failures; \
        } \
    } while (false)

    // The solver's defaults (HairSimSettings) that these tests run at.
    struct StepSettings {
        float substepSeconds = 1.0f / 240.0f;
        float bendCompliance = 1.0e-7f; // s^2
        Float3 gravity{ 0.0f, -9.81f, 0.0f };
        float damping = 3.0f;
        bool restForces = true; // false: the plain rest state (no shift): what the groomed shape sags to
    };

    struct Strand {
        std::vector<Float3> rest; // groom space = world here (the root is still and the scale 1)
        SagFreeRest sagFree;
        Float3 normal;            // the root's
        std::vector<Float3> x, previous;
    };

    constexpr float kHeadRadius = 0.09f;
    constexpr float kMargin = 0.002f;

    float ForceScale(const StepSettings& settings) { return settings.restForces ? Length(settings.gravity) / kSagFreeBuildGravity : 0.0f; }

    HairSolveRows Rows(const Strand& strand, const std::vector<Float3>& x, int i, const StepSettings& settings)
    {
        const float scale = ForceScale(settings);
        return HairMakeSolveRows(x[i], x[i - 1], x[i - 2], strand.rest[i], strand.rest[i - 1], strand.rest[i - 2],
            strand.sagFree.bend[i] * (settings.bendCompliance * scale), HAIR_SAGFREE_STRETCH_COMPLIANCE * strand.sagFree.tensions[i] * scale,
            strand.normal);
    }

    Float3 Compliances(const StepSettings& settings)
    {
        const float h2 = settings.substepSeconds * settings.substepSeconds;
        return Float3{ settings.bendCompliance, settings.bendCompliance, HAIR_SAGFREE_STRETCH_COMPLIANCE } * (1.0f / h2);
    }

    // The combined solve as the shader does it: one sweep from the root that builds each point's rows, the blocks of the
    // banded system (J J^T + alpha~) dlambda = -C they make (points share constraints when at most two apart) and its
    // block LDL^T factors, then one from the tip that solves for the multipliers and moves the points.
    void BandedSolve(Strand& strand, const StepSettings& settings)
    {
        const int n = static_cast<int>(strand.x.size());
        const HairBlock3 compliance = HairBlockDiagonal(Compliances(settings));
        std::vector<HairBlock3> lowerNear(static_cast<std::size_t>(n)), lowerDiag(static_cast<std::size_t>(n));
        std::vector<Float3> y(static_cast<std::size_t>(n));
        HairSolveRows previous{}, previous2{};
        HairBlock3 lDiag1 = HairBlockDiagonal({ 1, 1, 1 }), lDiag2 = lDiag1, lBefore1{};
        Float3 y1{}, y2{};
        for (int i = 2; i < n; ++i) {
            const HairSolveRows rows = Rows(strand, strand.x, i, settings);
            HairBlock3 diagonal = HairBlockAdd(HairBlockOuter(rows.own, rows.own), compliance);
            HairBlock3 nearBlock{}, farBlock{};
            if (i - 1 >= 2) {
                diagonal = HairBlockAdd(diagonal, HairBlockOuter(rows.parent, rows.parent));
                nearBlock = HairBlockOuter(rows.parent, previous.own);
            }
            if (i - 2 >= 2) {
                diagonal = HairBlockAdd(diagonal, HairBlockOuter(rows.grand, rows.grand));
                nearBlock = HairBlockAdd(nearBlock, HairBlockOuter(rows.grand, previous.parent));
                farBlock = HairBlockOuter(rows.grand, previous2.own);
            }
            HairBlock3 lNear, lDiag;
            Float3 yi;
            HairFactorRow(diagonal, nearBlock, farBlock, Float3{} - rows.value, lDiag1, lBefore1, y1, lDiag2, y2, lNear, lDiag, yi);
            lowerNear[i] = lNear;
            lowerDiag[i] = lDiag;
            y[i] = yi;
            previous2 = previous;
            previous = rows;
            lDiag2 = lDiag1;
            lDiag1 = lDiag;
            lBefore1 = lNear;
            y2 = y1;
            y1 = yi;
        }
        // From the tip. A point moves by its constraints' rows times their multipliers and is written once the last of
        // them (its own) is done.
        std::vector<Float3> moved(static_cast<std::size_t>(n));
        Float3 lambda1{}, lambda2{};
        HairSolveRows next{}, next2{};
        for (int i = n - 1; i >= 2; --i) {
            const HairSolveRows rows = Rows(strand, strand.x, i, settings);
            const HairBlock3 nearAfter = i + 1 < n ? lowerNear[i + 1] : HairBlock3{};
            const HairBlock3 farAfterT = i + 2 < n ? HairBlockTranspose(HairBlockOuter(next2.grand, rows.own)) : HairBlock3{};
            const Float3 lambda = HairBackRow(lowerDiag[i], y[i], nearAfter, lambda1, farAfterT, lambda2);
            moved[i] = moved[i] + HairBlockApply(HairBlockTranspose(rows.own), lambda);
            if (i - 1 >= 2) moved[i - 1] = moved[i - 1] + HairBlockApply(HairBlockTranspose(rows.parent), lambda);
            if (i - 2 >= 2) moved[i - 2] = moved[i - 2] + HairBlockApply(HairBlockTranspose(rows.grand), lambda);
            next2 = next;
            next = rows;
            lambda2 = lambda1;
            lambda1 = lambda;
        }
        for (int i = 2; i < n; ++i) strand.x[i] = strand.x[i] + moved[i];
    }

    // The reference: the same system assembled densely and solved by Gaussian elimination in double precision.

    std::vector<Float3> ReferenceSolve(const Strand& strand, const StepSettings& settings)
    {
        const int n = static_cast<int>(strand.x.size());
        const int count = 3 * (n - 2);
        std::vector<HairSolveRows> rows(static_cast<std::size_t>(n));
        for (int i = 2; i < n; ++i) rows[i] = Rows(strand, strand.x, i, settings);
        const auto block = [](const HairSolveRows& r, int which) { return which == 0 ? r.own : (which == 1 ? r.parent : r.grand); };
        const auto row = [](const HairBlock3& b, int k) { return k == 0 ? b.r0 : (k == 1 ? b.r1 : b.r2); };
        const auto component = [](Float3 v, int k) { return k == 0 ? v.x : (k == 1 ? v.y : v.z); };
        const Float3 compliance = Compliances(settings);
        std::vector<double> a(static_cast<std::size_t>(count) * count, 0.0), b(static_cast<std::size_t>(count), 0.0);
        for (int i = 2; i < n; ++i) {
            for (int k = 2; k < n; ++k) {
                for (int ri = 0; ri < 3; ++ri) {
                    for (int rk = 0; rk < 3; ++rk) {
                        double sum = 0.0;
                        for (int pi = 0; pi < 3; ++pi) {
                            const int point = i - pi, pk = k - point;
                            if (point < 2 || pk < 0 || pk > 2) continue;
                            sum += Dot(row(block(rows[i], pi), ri), row(block(rows[k], pk), rk));
                        }
                        a[static_cast<std::size_t>((3 * (i - 2) + ri) * count + 3 * (k - 2) + rk)] = sum;
                    }
                }
            }
            for (int ri = 0; ri < 3; ++ri) {
                a[static_cast<std::size_t>((3 * (i - 2) + ri) * count + 3 * (i - 2) + ri)] += component(compliance, ri);
                b[static_cast<std::size_t>(3 * (i - 2) + ri)] = -component(rows[i].value, ri);
            }
        }
        for (int col = 0; col < count; ++col) {
            for (int r = col + 1; r < count; ++r) {
                const double f = a[r * count + col] / a[col * count + col];
                if (f == 0.0) continue;
                for (int k = col; k < count; ++k) a[r * count + k] -= f * a[col * count + k];
                b[r] -= f * b[col];
            }
        }
        for (int r = count - 1; r >= 0; --r) {
            for (int k = r + 1; k < count; ++k) b[r] -= a[r * count + k] * b[k];
            b[r] /= a[r * count + r];
        }
        std::vector<Float3> x(strand.x);
        for (int i = 2; i < n; ++i) {
            for (int ri = 0; ri < 3; ++ri) {
                const float l = static_cast<float>(b[3 * (i - 2) + ri]);
                for (int pi = 0; pi < 3; ++pi) {
                    if (i - pi >= 2) x[i - pi] = x[i - pi] + row(block(rows[i], pi), ri) * l;
                }
            }
        }
        return x;
    }

    // The head, a sphere about the origin, with the solver's default margin.
    void Collide(Strand& strand)
    {
        const float radius = kHeadRadius + kMargin;
        if (std::getenv("HAIR_SAGFREE_NO_HEAD") != nullptr) return;
        for (std::size_t j = 2; j < strand.x.size(); ++j) {
            const float d = Length(strand.x[j]);
            if (d < radius) strand.x[j] = strand.x[j] * (radius / std::max(d, 1.0e-9f));
        }
    }

    // The exact stretch solve (hairSimulate.hlsl's, compliance 0): one pass up and one down the strand.
    void StretchSolve(Strand& strand)
    {
        const int n = static_cast<int>(strand.x.size());
        std::vector<float> pivot(static_cast<std::size_t>(n)), solved(static_cast<std::size_t>(n));
        Float3 normalBefore{};
        float pivotBefore = 1.0f, solvedBefore = 0.0f;
        for (int c = 1; c + 1 < n; ++c) {
            const Float3 delta = strand.x[c + 1] - strand.x[c];
            const Float3 restDelta = strand.rest[c + 1] - strand.rest[c];
            const Float3 normal = Normalize(delta);
            const float lowerWeight = c == 1 ? 0.0f : 1.0f;
            const float offDiagonal = -lowerWeight * Dot(normalBefore, normal);
            const float pv = lowerWeight + 1.0f - offDiagonal * offDiagonal / pivotBefore;
            const float s = (Length(restDelta) - Length(delta) - offDiagonal * solvedBefore) / pv;
            pivot[c + 1] = pv;
            solved[c + 1] = s;
            normalBefore = normal;
            pivotBefore = pv;
            solvedBefore = s;
        }
        Float3 normalAfter{};
        float multiplierAfter = 0.0f;
        for (int c = n - 2; c >= 1; --c) {
            const Float3 normal = Normalize(strand.x[c + 1] - strand.x[c]);
            const float multiplier = solved[c + 1] + Dot(normal, normalAfter) * multiplierAfter / pivot[c + 1];
            strand.x[c + 1] = strand.x[c + 1] + normal * multiplier - normalAfter * multiplierAfter;
            normalAfter = normal;
            multiplierAfter = multiplier;
        }
    }

    // One substep: integrate (drag across the strand at `damping` and along it at half that, toward still air; gravity),
    // the combined solve, collide, the exact stretch solve, collide.
    void Substep(Strand& strand, const StepSettings& settings)
    {
        const int n = static_cast<int>(strand.x.size());
        const float h = settings.substepSeconds;
        const float across = 1.0f - std::exp(-settings.damping * h), along = 1.0f - std::exp(-0.5f * settings.damping * h);
        for (int j = 2; j < n; ++j) {
            Float3 step = strand.x[j] - strand.previous[j];
            const Float3 tangent = Normalize(strand.x[j] - strand.x[j - 1]);
            const Float3 tangential = tangent * Dot(step, tangent);
            step = step - (step - tangential) * across - tangential * along;
            strand.previous[j] = strand.x[j];
            strand.x[j] = strand.x[j] + step + settings.gravity * (h * h);
        }
        if (std::getenv("HAIR_SAGFREE_REFERENCE") != nullptr) strand.x = ReferenceSolve(strand, settings);
        else BandedSolve(strand, settings);
        Collide(strand);
        StretchSolve(strand);
        Collide(strand);
    }

    std::vector<Strand> GuidesOf(const ProceduralGroomSettings& groomSettings, std::uint32_t maxVertexLevel, std::uint32_t guides)
    {
        GroomBuildSettings build;
        build.maxVertexLevel = maxVertexLevel;
        build.minVertexLevel = maxVertexLevel; // every guide at the stress grooms' point count
        build.maxGuideCount = guides;
        BuiltGroom groom;
        std::string error;
        const bool built = BuildGroom(GenerateGroomOnSphereCap(groomSettings), nullptr, build, groom, &error);
        CHECK(built);
        std::vector<Strand> strands;
        std::size_t row = 0u;
        for (std::uint32_t rank = 0; rank < groom.GuideCount(); ++rank) {
            const std::uint32_t strandIndex = groom.guideStrandIndices[rank];
            const HairStrandRecord& record = groom.strands[strandIndex];
            const HairClusterHeader& cluster = groom.clusters[record.clusterIndex];
            const std::uint32_t count = HairStrandPointCount(cluster.vertexLevel);
            Strand strand;
            for (std::uint32_t i = 0; i < count; ++i) strand.rest.push_back(DecodeHairPointPosition(cluster, groom.points[record.pointOffset + i]));
            strand.sagFree = UnpackSagFreeRest(std::span<const HairGuideRest>(groom.guideRest).subspan(row, count));
            strand.normal = groom.rootBindings[strandIndex].restNormal;
            row += count;
            strand.x = strand.previous = strand.rest;
            strands.push_back(std::move(strand));
        }
        CHECK(row == groom.guideRest.size());
        return strands;
    }

    ProceduralGroomSettings StressGroom(ProceduralHairStyle style, std::uint32_t points, float amplitude, float count, std::uint32_t seed)
    {
        // hair_stress.cs's grooms, in metres (the scenario builds them in the head's mesh space and scales them).
        ProceduralGroomSettings s;
        s.strandCount = 600u;
        s.pointsPerStrand = points;
        s.style = style;
        s.seed = seed;
        s.strandLength = 0.25f;
        s.waveAmplitude = amplitude;
        s.waveCount = count;
        s.droop = 6.0f;
        s.capRadius = kHeadRadius;
        return s;
    }

    // The bend row's gradient against finite differences of the constraint, on a strand turned 60 degrees partway.
    void TestBendGradient(Strand strand)
    {
        StepSettings settings;
        settings.restForces = false;
        std::mt19937 random(5u);
        std::uniform_real_distribution<float> uniform(-0.0005f, 0.0005f);
        const float ca = std::cos(1.047f), sa = std::sin(1.047f);
        for (std::size_t j = 4; j < strand.x.size(); ++j) {
            const Float3 r = strand.x[j] - strand.x[3];
            strand.x[j] = strand.x[3] + Float3{ r.x, ca * r.y - sa * r.z, sa * r.y + ca * r.z } + Float3{ uniform(random), uniform(random), uniform(random) };
        }
        const int i = 10;
        const auto constraint = [&](const std::vector<Float3>& x) {
            const Float3 restDirection = HairSfNormalize(strand.rest[i - 1] - strand.rest[i - 2], strand.normal);
            const Float3 d = HairSfNormalize(x[i - 1] - x[i - 2], restDirection);
            return x[i] - x[i - 1] - HairSfRotateBetween(restDirection, d, strand.rest[i] - strand.rest[i - 1]);
        };
        const HairSolveRows rows = Rows(strand, strand.x, i, settings);
        float worst = 0.0f;
        for (int which = 0; which < 3; ++which) {
            const HairBlock3 analytic = HairBlockTranspose(which == 0 ? rows.own : (which == 1 ? rows.parent : rows.grand));
            for (int c = 0; c < 3; ++c) {
                std::vector<Float3> plus = strand.x, minus = strand.x;
                const float e = 1.0e-5f;
                Float3 d{};
                (c == 0 ? d.x : (c == 1 ? d.y : d.z)) = e;
                plus[i - which] = plus[i - which] + d;
                minus[i - which] = minus[i - which] - d;
                const Float3 numeric = (constraint(plus) - constraint(minus)) * (1.0f / (2.0f * e));
                const Float3 column = c == 0 ? analytic.r0 : (c == 1 ? analytic.r1 : analytic.r2); // d(rows)/dx_c
                worst = std::max({ worst, std::abs(Dot(rows.own.r0, numeric) - column.x), std::abs(Dot(rows.own.r1, numeric) - column.y) });
            }
        }
        std::cout << "sag-free: bend rows against finite differences (strand turned 60 degrees), largest error " << worst << "\n";
        CHECK(worst < 2.0e-3f);
    }

    // The banded solve against the reference, on strands moved off their rest shape.
    void TestBandedSolve(const std::vector<Strand>& strands)
    {
        StepSettings settings;
        double worst = 0.0, scale = 0.0;
        for (std::size_t s = 0; s < std::min<std::size_t>(strands.size(), 8u); ++s) {
            Strand strand = strands[s];
            std::mt19937 random(static_cast<unsigned>(s) + 3u);
            std::uniform_real_distribution<float> uniform(-0.002f, 0.002f);
            for (std::size_t j = 2; j < strand.x.size(); ++j) strand.x[j] = strand.x[j] + Float3{ uniform(random), uniform(random), uniform(random) };
            const std::vector<Float3> reference = ReferenceSolve(strand, settings);
            Strand solved = strand;
            BandedSolve(solved, settings);
            for (std::size_t j = 2; j < strand.x.size(); ++j) {
                worst = std::max(worst, static_cast<double>(Length(reference[j] - solved.x[j])));
                scale = std::max(scale, static_cast<double>(Length(reference[j] - strand.x[j])));
            }
        }
        std::cout << "sag-free: banded solve against a dense solve of the same system in double precision, largest difference "
                  << worst * 1000.0 << " mm (largest move " << scale * 1000.0 << " mm)\n";
        CHECK(worst < 1.0e-2 * scale);
    }

    struct SettleResult {
        float distanceMean = 0.0f; // mean over guide points of the distance from the groomed shape
        float distanceMax = 0.0f;
        float stretchMax = 0.0f;
        float speedMax = 0.0f;
    };

    SettleResult Settle(std::vector<Strand> strands, const StepSettings& settings, int substeps)
    {
        SettleResult result;
        double sum = 0.0;
        std::size_t points = 0u;
        for (Strand& strand : strands) {
            for (int step = 0; step < substeps; ++step) Substep(strand, settings);
            for (std::size_t j = 2; j < strand.x.size(); ++j) {
                const float d = Length(strand.x[j] - strand.rest[j]);
                sum += d;
                ++points;
                result.distanceMax = std::max(result.distanceMax, d);
                const float restLength = Length(strand.rest[j] - strand.rest[j - 1]);
                result.stretchMax = std::max(result.stretchMax, std::abs(Length(strand.x[j] - strand.x[j - 1]) / restLength - 1.0f));
                result.speedMax = std::max(result.speedMax, Length(strand.x[j] - strand.previous[j]) / settings.substepSeconds);
            }
        }
        result.distanceMean = static_cast<float>(sum / static_cast<double>(points));
        return result;
    }

    void Print(const char* name, const char* what, const SettleResult& r)
    {
        std::cout << "sag-free: " << name << ", " << what << ": from the groomed shape mean " << r.distanceMean * 1000.0f << " mm, max "
                  << r.distanceMax * 1000.0f << " mm; stretch max " << r.stretchMax * 100.0f << "%; fastest point " << r.speedMax * 1000.0f << " mm/s\n";
    }

    // A reproduction, run by hand (not part of the checks): HAIR_SAGFREE_SHAKE=1 puts the guides through hair_stress.cs's
    // shake_hard yaw (40 degrees at 3 Hz for 2.25 cycles, held at the end), =2 through wind_gust's gusts, for three
    // seconds, and prints every guide whose largest stretch passes 10%. HAIR_SAGFREE_NO_HEAD leaves the head collider
    // out; HAIR_SAGFREE_REFERENCE takes the double-precision dense solve in place of the banded one. On this build wavy
    // and curly guides blow up under both (docs/hair.md, "Sag-free solver measurements").
    void ShakeDebug(const std::vector<Strand>& strands, const char* name)
    {
        const int mode = std::atoi(std::getenv("HAIR_SAGFREE_SHAKE"));
        StepSettings settings;
                const float h = settings.substepSeconds;
        const int steps = static_cast<int>(3.0f / h);
        const auto turn = [](Float3 v, float a) { return Float3{ std::cos(a) * v.x + std::sin(a) * v.z, v.y, -std::sin(a) * v.x + std::cos(a) * v.z }; };
        float worstStretch = 0.0f;
        int worstStrand = -1;
        for (std::size_t s = 0; s < strands.size(); ++s) {
            Strand moving = strands[s];
            float strandStretch = 0.0f;
            for (int step = 0; step < steps; ++step) {
                const float t = step * h;
                const float yaw = mode == 1 ? 0.698f * std::sin(6.2832f * 3.0f * std::min(t, 0.75f)) : 0.0f; // ends at a swing's end, held
                for (std::size_t j = 0; j < moving.rest.size(); ++j) {
                    moving.rest[j] = turn(strands[s].rest[j], yaw);
                    moving.sagFree.bend[j] = turn(strands[s].sagFree.bend[j], yaw);
                }
                moving.normal = turn(strands[s].normal, yaw);
                moving.x[0] = moving.rest[0];
                moving.x[1] = moving.rest[1];
                if (mode == 2 && t < 2.0f) {
                    // Drag toward a gusting wind: give the velocity a share of the air's, as the integration's drag does.
                    const float air = 12.0f * (1.0f + 0.6f * std::sin(6.2832f * t));
                    for (std::size_t j = 2; j < moving.x.size(); ++j) moving.previous[j].x -= air * h * (1.0f - std::exp(-settings.damping * h));
                }
                Substep(moving, settings);
                for (std::size_t j = 2; j < moving.x.size(); ++j) {
                    const float stretch = std::abs(Length(moving.x[j] - moving.x[j - 1]) / Length(moving.rest[j] - moving.rest[j - 1]) - 1.0f);
                    strandStretch = std::max(strandStretch, stretch);
                }
            }
            if (strandStretch > worstStretch) {
                worstStretch = strandStretch;
                worstStrand = static_cast<int>(s);
            }
            if (strandStretch > 0.1f) std::cout << "  shake " << name << " strand " << s << " stretch " << strandStretch * 100.0f << "%" << std::endl;
        }
        std::cout << "  shake " << name << " worst stretch " << worstStretch * 100.0f << "% (strand " << worstStrand << ")" << std::endl;
    }

    void TestGroom(const char* name, const ProceduralGroomSettings& groomSettings, std::uint32_t maxVertexLevel)
    {
        const std::vector<Strand> strands = GuidesOf(groomSettings, maxVertexLevel, 64u);
        if (std::getenv("HAIR_SAGFREE_SHAKE") != nullptr) {
            ShakeDebug(strands, name);
            return;
        }
        const StepSettings settings;
        float residual = 0.0f, shift = 0.0f, inside = 0.0f;
        for (const Strand& strand : strands) {
            residual = std::max(residual, SagFreeResidual(strand.rest, settings.gravity, strand.normal, strand.sagFree));
            for (std::size_t j = 2; j < strand.rest.size(); ++j) {
                shift = std::max(shift, Length(strand.sagFree.bend[j]) * settings.bendCompliance / Length(strand.rest[j] - strand.rest[j - 1]));
                inside = std::max(inside, kHeadRadius + kMargin - Length(strand.rest[j]));
            }
        }
        std::cout << "sag-free: " << name << ", " << strands.size() << " guides of " << strands.front().rest.size()
                  << " points: force left at the groomed shape " << residual << " m/s^2; largest rest shift " << shift * 100.0f
                  << "% of its segment; groomed points up to " << std::max(inside, 0.0f) * 1000.0f << " mm inside the collider's margin\n";
        CHECK(residual < 1.0e-3f * 9.81f);
        if (std::string(name) == "wavy") {
            TestBendGradient(strands[1]);
            TestBandedSolve(strands);
        }

        // Two seconds from the groomed shape, at rest: with the sag-free rest state, with the plain one, and with the
        // head tilted 30 degrees forward from the orientation the rest state was solved for (gravity turned instead).
        const int substeps = 480;
        const SettleResult sagFree = Settle(strands, settings, substeps);
        Print(name, "sag-free rest, 2 s at rest", sagFree);
        CHECK(sagFree.distanceMean < 0.5e-3f);
        CHECK(sagFree.stretchMax < 1.0e-3f);
        CHECK(sagFree.speedMax < 0.01f);
        StepSettings plain = settings;
        plain.restForces = false;
        Print(name, "plain rest,    2 s at rest", Settle(strands, plain, substeps));
        StepSettings tilted = settings;
        tilted.gravity = Float3{ 0.0f, -std::cos(0.5236f), std::sin(0.5236f) } * 9.81f;
        Print(name, "tilted 30 deg, 2 s at rest", Settle(strands, tilted, substeps));
    }

} // namespace

int RunHairSagFreeTests()
{
    TestGroom("straight", StressGroom(ProceduralHairStyle::Straight, 33u, 0.0f, 0.0f, 11u), 5u);
    TestGroom("wavy", StressGroom(ProceduralHairStyle::Wavy, 33u, 0.006f, 5.0f, 12u), 5u);
    TestGroom("curly", StressGroom(ProceduralHairStyle::Curly, 65u, 0.005f, 8.0f, 13u), 6u);
    return g_failures;
}
