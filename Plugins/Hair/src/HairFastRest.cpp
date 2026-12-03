// Step S17e: the fast solver's sag-free rest state (HairRod.h's SolveFastRest, GroomBuilder.h's ApplyFastRest; docs/hair.md, "The fast
// solver").

#include "Hair/GroomBuilder.h"
#include "Hair/HairRod.h"

#include "Hair/HairRodShared.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <vector>

namespace br::hair {

namespace {

    struct V3 {
        double x = 0.0, y = 0.0, z = 0.0;
    };
    V3 ToV(Float3 v) { return { v.x, v.y, v.z }; }
    V3 operator+(V3 a, V3 b) { return { a.x + b.x, a.y + b.y, a.z + b.z }; }
    V3 operator-(V3 a, V3 b) { return { a.x - b.x, a.y - b.y, a.z - b.z }; }
    V3 operator*(V3 a, double s) { return { a.x * s, a.y * s, a.z * s }; }
    double Dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
    double Len(V3 a) { return std::sqrt(Dot(a, a)); }

    // M_i^T v for row i (HairFastTurnTVec): o the row's rest offset, d and l its parent segment's direction and length.
    V3 TurnT(V3 d, V3 o, double l, V3 v) { return v * (Dot(o, d) / l) - o * (Dot(d, v) / l); }

} // namespace

bool SolveFastRest(std::span<const Float3> points, Float3 gravity, Float3 fallback, const FastRestSettings& settings, std::vector<float>& stiffness,
    std::vector<Float3>& bend, FastRestStats& stats)
{
    const std::size_t n = points.size();
    stats = FastRestStats{};
    bend.assign(n, Float3{});
    stiffness.resize(n, 1.0f);
    if (n < 3u) return false;
    const double metres = std::max(static_cast<double>(settings.metresPerUnit), 1.0e-9);
    double chords = 0.0;
    for (std::size_t i = 1; i < n; ++i) chords += Len(ToV(points[i]) - ToV(points[i - 1]));
    const double materialLength = (settings.materialLength > 0.0f ? settings.materialLength : chords / static_cast<double>(n - 1u)) * metres;
    const V3 g = ToV(gravity);
    // By row i: the parent segment's direction and length (groom units), the chord (metres) and the plain rest offset.
    std::vector<V3> d(n), plain(n), mu(n), shift(n); // shift: the rest offset's move, metres
    std::vector<double> l(n, 1.0), chord(n, 0.0);
    for (std::size_t i = 2; i < n; ++i) {
        const V3 parent = ToV(points[i - 1]) - ToV(points[i - 2]);
        l[i] = std::max(Len(parent), 1.0e-12);
        d[i] = Len(parent) > 0.0 ? parent * (1.0 / Len(parent)) : ToV(HairSfNormalize(fallback, Float3{ 0.0f, 1.0f, 0.0f }));
        plain[i] = ToV(points[i]) - ToV(points[i - 1]);
        chord[i] = Len(plain[i]) * metres;
    }
    const auto alpha = [&](std::size_t i) {
        const float s = stiffness[i] > 0.0f ? stiffness[i] : 1.0f;
        return static_cast<double>(HairRodBendComplianceOf(settings.bendCompliance, static_cast<float>(chord[i]), static_cast<float>(materialLength))) / s;
    };
    const auto offset = [&](std::size_t i) { return plain[i] + shift[i] * (1.0 / metres); };
    // The walk from the tip at the current moves; returns the largest change of a move (metres).
    const auto walk = [&]() {
        for (std::size_t j = n; j-- > 2u;) {
            V3 m = g * -1.0;
            if (j + 1u < n) m = m + mu[j + 1u] + TurnT(d[j + 1u], offset(j + 1u), l[j + 1u], mu[j + 1u]);
            if (j + 2u < n) m = m - TurnT(d[j + 2u], offset(j + 2u), l[j + 2u], mu[j + 2u]);
            mu[j] = m;
        }
        double change = 0.0;
        for (std::size_t i = 2; i < n; ++i) {
            const V3 next = mu[i] * alpha(i);
            change = std::max(change, Len(next - shift[i]));
            shift[i] = next;
        }
        ++stats.walks;
        return change;
    };
    const auto settle = [&]() {
        for (int k = 0; k < settings.iterations; ++k) {
            if (walk() <= 1.0e-9) break;
        }
    };
    settle();
    for (std::size_t i = 2; i < n; ++i) stats.largestShift = std::max(stats.largestShift, static_cast<float>(Len(shift[i]) / std::max(chord[i], 1.0e-12)));
    // Rows whose move is past the bound: stiffened until it fits (up to three passes; the walk's turns change with the moves).
    const std::vector<float> start = stiffness;
    for (int pass = 0; pass < 3 && settings.stiffenToBounds; ++pass) {
        bool any = false;
        for (std::size_t i = 2; i < n; ++i) {
            const double ratio = Len(shift[i]) / std::max(settings.maxShift * chord[i], 1.0e-12);
            if (ratio <= 1.0) continue;
            stiffness[i] = static_cast<float>((stiffness[i] > 0.0f ? stiffness[i] : 1.0f) * ratio * 1.02);
            any = true;
        }
        if (!any) break;
        settle();
    }
    for (std::size_t i = 2; i < n; ++i) {
        if (stiffness[i] > start[i]) {
            ++stats.stiffenedRows;
            stats.largestFactor = std::max(stats.largestFactor, stiffness[i] / (start[i] > 0.0f ? start[i] : 1.0f));
        }
        bend[i] = Float3{ static_cast<float>(mu[i].x), static_cast<float>(mu[i].y), static_cast<float>(mu[i].z) };
    }
    // What the cap leaves unbalanced: the moves as the runtime takes them (HairRodRestShift), their multipliers, the balance.
    std::vector<V3> held(n);
    for (std::size_t i = 2; i < n; ++i) {
        const Float3 capped = HairFastRestShift(bend[i], static_cast<float>(alpha(i)), 1.0f, static_cast<float>(chord[i]), settings.maxShift);
        shift[i] = ToV(capped);
        held[i] = alpha(i) > 0.0 ? shift[i] * (1.0 / alpha(i)) : mu[i];
    }
    for (std::size_t j = 2; j < n; ++j) {
        V3 r = held[j] + g;
        if (j + 1u < n) r = r - held[j + 1u] - TurnT(d[j + 1u], offset(j + 1u), l[j + 1u], held[j + 1u]);
        if (j + 2u < n) r = r + TurnT(d[j + 2u], offset(j + 2u), l[j + 2u], held[j + 2u]);
        stats.forceResidual = std::max(stats.forceResidual, static_cast<float>(Len(r)));
    }
    return true;
}

FastRestApplyStats ApplyFastRest(const BuiltGroom& groom, float metresPerUnit, std::vector<Float3>& bend, std::vector<float>& stiffness)
{
    FastRestApplyStats stats;
    const auto start = std::chrono::steady_clock::now();
    const std::uint32_t guideCount = groom.GuideCount();
    stats.guides = guideCount;
    bend.assign(groom.guideRestPoints.size(), Float3{});
    stiffness.assign(groom.guideRestPoints.size(), 1.0f);
    const std::vector<std::size_t> rowOf = GuideRestRows(groom);
    if (rowOf[guideCount] != groom.guideRestPoints.size()) return stats;
    FastRestSettings settings;
    settings.metresPerUnit = metresPerUnit;
    settings.bendCompliance = RodCompliancesOf(groom.material).bendCompliance;
    std::vector<float> guideStiffness;
    std::vector<Float3> guideBend;
    for (std::uint32_t rank = 0; rank < guideCount; ++rank) {
        const std::uint32_t restStart = GuideRestStart(groom, rank);
        const std::vector<Float3> all = GuideRestPoints(groom, rank);
        if (all.size() < restStart + 3u) continue;
        double chords = 0.0;
        for (std::size_t i = 1; i < all.size(); ++i) chords += Length(all[i] - all[i - 1u]);
        settings.materialLength = static_cast<float>(chords / static_cast<double>(all.size() - 1u)); // the whole guide's, as the solver's
        const std::span<const Float3> points(all.data() + restStart, all.size() - restStart);
        const std::size_t first = rowOf[rank] + restStart;
        guideStiffness.resize(points.size());
        for (std::size_t i = 0; i < points.size(); ++i) {
            const float factor = first + i < groom.guideRodRest.size() ? groom.guideRodRest[first + i].stiffness : 0.0f;
            guideStiffness[i] = factor > 0.0f ? factor : 1.0f;
        }
        const std::vector<float> built = guideStiffness;
        FastRestStats guideStats;
        const Float3 normal = groom.rootBindings[groom.guideStrandIndices[rank]].restNormal;
        if (!SolveFastRest(points, Float3{ 0.0f, -kRodBuildGravity, 0.0f }, normal, settings, guideStiffness, guideBend, guideStats)) continue;
        for (std::size_t i = 0; i < points.size(); ++i) {
            bend[first + i] = guideBend[i];
            stiffness[first + i] = guideStiffness[i];
            stats.stiffenedRows += i >= 2u && guideStiffness[i] > built[i] ? 1u : 0u;
        }
        stats.rows += static_cast<std::uint32_t>(points.size() - 2u);
        stats.largestFactor = std::max(stats.largestFactor, guideStats.largestFactor);
        stats.largestShift = std::max(stats.largestShift, guideStats.largestShift);
        stats.forceResidualMax = std::max(stats.forceResidualMax, guideStats.forceResidual);
    }
    stats.seconds = std::chrono::duration<float>(std::chrono::steady_clock::now() - start).count();
    return stats;
}

} // namespace br::hair
