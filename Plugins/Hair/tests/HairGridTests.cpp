// Tests of the collective grid (step S5; HairGridShared.h, the text the shaders compile, here as C++): a CPU grid filled
// and gathered as hairGrid.hlsl and hairSimulate.hlsl do, with the guide's own amounts left out. The controls docs/hair.md's
// "Collective grid (S5)" names: a guide alone changes nothing, a group moving as one gets no damping, the mass a groom puts
// in the grid does not depend on its guide count, and the exchange between two guides conserves their momentum. Run from
// HairCoreTests.cpp's main() (HAIR_GRID_ONLY=1 alone).

#include "Hair/GroomBuilder.h"
#include "Hair/HairGridShared.h"
#include "Hair/ProceduralGroom.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <random>
#include <tuple>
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

    // A guide point as the grid sees it: where it is, the mass units it stands for and its velocity less the instance's
    // reference (already what HairGridPointVelocity gives).
    struct GridPoint {
        Float3 position;
        float mass;
        Float3 velocity;
    };
    using GridGuide = std::vector<GridPoint>;

    struct Place {
        int x, y, z;
        float fx, fy, fz;
    };

    struct CpuGrid {
        Float3 origin{};
        float voxel = 0.02f;
        std::uint32_t resolution = 16u;
        std::vector<std::int32_t> cells; // HAIR_GRID_CHANNELS a cell
        float threshold = 0.0f;          // pressure threshold, mass units

        Place PlaceOf(Float3 p) const
        {
            const float gx = HairGridCellSpace(p.x, origin.x, voxel), gy = HairGridCellSpace(p.y, origin.y, voxel), gz = HairGridCellSpace(p.z, origin.z, voxel);
            const float lx = std::floor(gx), ly = std::floor(gy), lz = std::floor(gz);
            return { static_cast<int>(lx), static_cast<int>(ly), static_cast<int>(lz), gx - lx, gy - ly, gz - lz };
        }
        std::array<std::int32_t, 4> Amounts(const Place& place, std::uint32_t corner, const GridPoint& point) const
        {
            const float w = HairVolumeCornerWeight(place.fx, place.fy, place.fz, corner);
            return { HairGridMassAmount(w, point.mass), HairGridMomentumAmount(w, point.mass, point.velocity.x),
                HairGridMomentumAmount(w, point.mass, point.velocity.y), HairGridMomentumAmount(w, point.mass, point.velocity.z) };
        }
        void Splat(const std::vector<GridGuide>& guides)
        {
            cells.assign(static_cast<std::size_t>(resolution) * resolution * resolution * HAIR_GRID_CHANNELS, 0);
            for (const GridGuide& guide : guides) {
                for (const GridPoint& point : guide) {
                    const Place place = PlaceOf(point.position);
                    for (std::uint32_t corner = 0u; corner < 8u; ++corner) {
                        const std::uint32_t cell = HairGridCornerCell(place.x, place.y, place.z, corner, resolution);
                        if (cell == HAIR_INVALID_INDEX) continue;
                        const auto amounts = Amounts(place, corner, point);
                        cells[cell * HAIR_GRID_CHANNELS + HAIR_GRID_MASS] += amounts[0];
                        for (int axis = 0; axis < 3; ++axis) cells[cell * HAIR_GRID_CHANNELS + HAIR_GRID_MOMENTUM + axis] += amounts[1 + axis];
                        cells[cell * HAIR_GRID_CHANNELS + HAIR_GRID_FIBRE_VOLUME] += amounts[0];
                    }
                }
            }
        }
        // The velocity change of every point of `guide` (the simulate pass's gather), the guide's own amounts left out.
        std::vector<Float3> Gather(const GridGuide& guide, float picShare, float pressureStep) const
        {
            std::vector<Float3> change(guide.size());
            for (std::size_t j = 0; j < guide.size(); ++j) {
                const Place place = PlaceOf(guide[j].position);
                std::array<std::array<std::int32_t, 4>, 8> own{};
                for (const GridPoint& other : guide) {
                    const Place o = PlaceOf(other.position);
                    const int dx = o.x - place.x, dy = o.y - place.y, dz = o.z - place.z;
                    if (std::abs(dx) > 1 || std::abs(dy) > 1 || std::abs(dz) > 1) continue;
                    for (std::uint32_t c = 0u; c < 8u; ++c) {
                        const int ax = dx + static_cast<int>(c & 1u), ay = dy + static_cast<int>((c >> 1u) & 1u), az = dz + static_cast<int>((c >> 2u) & 1u);
                        if (ax < 0 || ay < 0 || az < 0 || ax > 1 || ay > 1 || az > 1) continue;
                        if (HairGridCornerCell(o.x, o.y, o.z, c, resolution) == HAIR_INVALID_INDEX) continue;
                        const auto amounts = Amounts(o, c, other);
                        for (int k = 0; k < 4; ++k) own[ax + 2 * ay + 4 * az][k] += amounts[k];
                    }
                }
                Float3 pic{}, push{};
                for (std::uint32_t corner = 0u; corner < 8u; ++corner) {
                    const std::uint32_t cell = HairGridCornerCell(place.x, place.y, place.z, corner, resolution);
                    if (cell == HAIR_INVALID_INDEX) continue;
                    const std::int32_t* row = &cells[cell * HAIR_GRID_CHANNELS];
                    const std::int32_t total = row[HAIR_GRID_MASS];
                    const std::int32_t othersMass = total - own[corner][0];
                    const float w = HairVolumeCornerWeight(place.fx, place.fy, place.fz, corner);
                    pic.x += HairGridPicTerm(w, row[HAIR_GRID_MOMENTUM] - own[corner][1], othersMass, total, guide[j].velocity.x);
                    pic.y += HairGridPicTerm(w, row[HAIR_GRID_MOMENTUM + 1] - own[corner][2], othersMass, total, guide[j].velocity.y);
                    pic.z += HairGridPicTerm(w, row[HAIR_GRID_MOMENTUM + 2] - own[corner][3], othersMass, total, guide[j].velocity.z);
                    const float overpressure = HairGridOverpressure(total, threshold);
                    push.x += HairGridPressureTerm(HairGridCornerGradient(place.fx, place.fy, place.fz, corner, 0u), overpressure, othersMass, total);
                    push.y += HairGridPressureTerm(HairGridCornerGradient(place.fx, place.fy, place.fz, corner, 1u), overpressure, othersMass, total);
                    push.z += HairGridPressureTerm(HairGridCornerGradient(place.fx, place.fy, place.fz, corner, 2u), overpressure, othersMass, total);
                }
                change[j] = pic * picShare + push * pressureStep;
            }
            return change;
        }
    };

    // A curl of `points` points about the grid's middle, shifted by `offset`, every point at `velocity`.
    GridGuide Curl(Float3 offset, std::uint32_t points, Float3 velocity, std::uint32_t seed)
    {
        std::mt19937 random(seed);
        std::uniform_real_distribution<float> jitter(-0.3f, 0.3f);
        GridGuide guide;
        for (std::uint32_t i = 0u; i < points; ++i) {
            const float t = static_cast<float>(i) / static_cast<float>(points - 1u);
            const float angle = 6.2831853f * 4.0f * t;
            guide.push_back({ Float3{ 0.16f + 0.01f * std::cos(angle), 0.08f + 0.16f * t, 0.16f + 0.01f * std::sin(angle) } + offset,
                HAIR_GRID_POINT_UNITS * (1.0f + jitter(random)), velocity });
        }
        return guide;
    }

    float Largest(const std::vector<Float3>& change)
    {
        float largest = 0.0f;
        for (const Float3& v : change) largest = (std::max)(largest, Length(v));
        return largest;
    }

    void TestIsolatedGuide()
    {
        CpuGrid grid;
        grid.threshold = 0.5f * HAIR_GRID_POINT_UNITS; // its own curl is far over this: it must still not push itself
        std::mt19937 random(7u);
        std::uniform_real_distribution<float> speed(-2.0f, 2.0f);
        GridGuide guide = Curl({}, 40u, {}, 3u);
        for (GridPoint& point : guide) point.velocity = { speed(random), speed(random), speed(random) };
        grid.Splat({ guide });
        const float alone = Largest(grid.Gather(guide, 1.0f, 1.0f));
        // A second guide far away (more than two voxels) changes nothing either.
        GridGuide far = Curl({ 0.1f, 0.0f, 0.0f }, 40u, { 1.0f, 0.0f, 0.0f }, 4u);
        grid.Splat({ guide, far });
        const float withFar = Largest(grid.Gather(guide, 1.0f, 1.0f));
        std::cout << "grid: a guide alone in its cells: largest velocity change " << alone << " m/s (PIC share 1, pressure 1 m/s); with another 10 cm away "
                  << withFar << " m/s\n";
        CHECK(alone == 0.0f);
        CHECK(withFar == 0.0f);
    }

    void TestTranslatingGroup()
    {
        CpuGrid grid;
        std::vector<GridGuide> group;
        const Float3 velocity{ 0.7f, -0.3f, 1.1f };
        for (std::uint32_t g = 0u; g < 16u; ++g) group.push_back(Curl({ 0.004f * static_cast<float>(g % 4u), 0.0f, 0.004f * static_cast<float>(g / 4u) }, 30u, velocity, 10u + g));
        grid.Splat(group);
        float largest = 0.0f;
        for (const GridGuide& guide : group) largest = (std::max)(largest, Largest(grid.Gather(guide, 1.0f, 0.0f)));
        // And one guide of the group moving against the others: it is pulled toward them.
        std::vector<GridGuide> mixed = group;
        for (GridPoint& point : mixed[5]) point.velocity = point.velocity * -1.0f;
        grid.Splat(mixed);
        const std::vector<Float3> pulled = grid.Gather(mixed[5], 0.5f, 0.0f);
        double along = 0.0;
        for (const Float3& v : pulled) along += Dot(v, velocity);
        along /= static_cast<double>(pulled.size());
        std::cout << "grid: 16 guides moving as one at " << Length(velocity) << " m/s: largest PIC change " << largest
                  << " m/s (share 1, fixed point); one of them reversed is pulled " << along / Length(velocity) << " m/s toward the others' velocity (share 0.5)\n";
        CHECK(largest < 2.0e-3f * Length(velocity));
        CHECK(along > 0.3 * Length(velocity));
    }

    void TestMomentum()
    {
        // Two guides in the same cells, opposite velocities and different masses: the exchange moves momentum between them.
        CpuGrid grid;
        GridGuide a = Curl({}, 30u, { 1.0f, 0.0f, 0.0f }, 21u);
        GridGuide b = Curl({ 0.002f, 0.0f, 0.001f }, 30u, { -1.0f, 0.0f, 0.0f }, 22u);
        for (GridPoint& point : b) point.mass *= 3.0f;
        grid.Splat({ a, b });
        const std::vector<Float3> da = grid.Gather(a, 0.5f, 0.0f), db = grid.Gather(b, 0.5f, 0.0f);
        double before = 0.0, change = 0.0, scale = 0.0;
        for (std::size_t i = 0; i < a.size(); ++i) {
            change += a[i].mass * da[i].x + b[i].mass * db[i].x;
            scale += a[i].mass * std::abs(da[i].x) + b[i].mass * std::abs(db[i].x);
            before += a[i].mass * a[i].velocity.x + b[i].mass * b[i].velocity.x;
        }
        std::cout << "grid: two guides exchanging: momentum change " << change << " of " << scale << " moved (units m/s), momentum before " << before << "\n";
        CHECK(std::abs(change) < 0.05 * scale);
    }

    void TestGuideCountInvariance()
    {
        // The grid's mass from the same groom built with 4,096 and 1,024 guides, and its own resolution against resampled guides.
        ProceduralGroomSettings g;
        g.strandCount = 8000u;
        g.pointsPerStrand = 33u;
        g.style = ProceduralHairStyle::Curly;
        g.waveAmplitude = 0.005f;
        g.waveCount = 8.0f;
        g.droop = 2.0f;
        g.capRadius = 0.09f;
        const GroomSource source = GenerateGroomOnSphereCap(g);
        double strandLength = 0.0;
        for (std::uint32_t s = 0u; s < source.StrandCount(); ++s) {
            for (std::uint32_t i = source.StrandPointOffset(s) + 1u; i < source.StrandPointOffset(s) + source.StrandPointCount(s); ++i) {
                strandLength += Length(source.positions[i] - source.positions[i - 1u]);
            }
        }
        struct Built {
            const char* name;
            std::vector<float> cellMass;
            double total = 0.0;
        };
        std::vector<Built> builds;
        for (const auto& [name, guides, resampled] : { std::tuple{ "4096 guides", 4096u, true }, std::tuple{ "1024 guides", 1024u, true },
                 std::tuple{ "4096 guides at the strands' resolution", 4096u, false } }) {
            GroomBuildSettings settings;
            settings.maxGuideCount = guides;
            if (!resampled) settings.guideSegmentsPerTurn = 0.0f;
            BuiltGroom groom;
            CHECK(BuildGroom(source, nullptr, settings, groom));
            const std::vector<float> fibre = GuideFibreLengths(groom);
            Built built{ name };
            CpuGrid grid;
            grid.resolution = 24u;
            grid.origin = { -0.24f, -0.24f, -0.24f };
            std::vector<GridGuide> points(1);
            for (std::size_t row = 0; row < fibre.size(); ++row) {
                built.total += fibre[row];
                points[0].push_back({ groom.guideRestPoints[row], fibre[row] * 1.0e4f, {} });
            }
            grid.Splat(points);
            for (std::size_t cell = 0; cell < grid.cells.size(); cell += HAIR_GRID_CHANNELS) built.cellMass.push_back(static_cast<float>(grid.cells[cell]));
            builds.push_back(std::move(built));
        }
        // Of the built strands (the render strands are resampled from the source: their length differs a little).
        for (const Built& built : builds) {
            std::cout << "grid: " << built.name << ": total fibre " << built.total << " m (source strands " << strandLength << " m)\n";
        }
        const auto difference = [](const Built& a, const Built& b) {
            double diff = 0.0, sum = 0.0;
            for (std::size_t i = 0; i < a.cellMass.size(); ++i) {
                diff += std::abs(a.cellMass[i] - b.cellMass[i]);
                sum += a.cellMass[i];
            }
            return diff / sum;
        };
        const double coarse = difference(builds[0], builds[1]), own = difference(builds[0], builds[2]);
        std::cout << "grid: cell mass (2 cm cells) differs by " << coarse * 100.0 << "% between 4096 and 1024 guides, " << own * 100.0
                  << "% between resampled guides and the strands' resolution (L1 over the total)\n";
        CHECK(std::abs(builds[0].total - builds[1].total) < 1.0e-4 * builds[0].total);
        CHECK(std::abs(builds[0].total - builds[2].total) < 1.0e-4 * builds[0].total);
        // The render strands are the source resampled to 2^k + 1 points: a curl's chords are a little shorter than its
        // source (7% here); the grid's mass is the drawn strands' length.
        CHECK(builds[0].total < strandLength && builds[0].total > 0.9 * strandLength);
        CHECK(coarse < 0.25);
        CHECK(own < 0.25);
    }

    // Stage 4 M3: the orientation tensor's sums (V and V t t^T, HAIR_GRID_ORIENTATION's order xx, yy, zz, xy, xz, yz) a
    // trilinear splat leaves per cell, in doubles.
    struct OrientationGrid {
        Float3 origin{};
        float voxel = 0.02f;
        std::uint32_t resolution = 24u;
        std::vector<std::array<double, 7>> cells; // V, then Q's six
        void Clear() { cells.assign(static_cast<std::size_t>(resolution) * resolution * resolution, {}); }
        // `q`: the point's own tensor per unit volume (six).
        void Add(Float3 p, double volume, const std::array<double, 6>& q)
        {
            const float gx = HairGridCellSpace(p.x, origin.x, voxel), gy = HairGridCellSpace(p.y, origin.y, voxel), gz = HairGridCellSpace(p.z, origin.z, voxel);
            const float lx = std::floor(gx), ly = std::floor(gy), lz = std::floor(gz);
            for (std::uint32_t corner = 0u; corner < 8u; ++corner) {
                const std::uint32_t cell = HairGridCornerCell(static_cast<int>(lx), static_cast<int>(ly), static_cast<int>(lz), corner, resolution);
                if (cell == HAIR_INVALID_INDEX) continue;
                const double w = HairVolumeCornerWeight(gx - lx, gy - ly, gz - lz, corner) * volume;
                cells[cell][0] += w;
                for (int k = 0; k < 6; ++k) cells[cell][1 + k] += w * q[k];
            }
        }
    };

    std::array<double, 6> AlignedTensor(Float3 t, double alignment)
    {
        // alignment a: a t t^T + (1 - a) / 2 (I - t t^T), the tensor of fibres at mean cos^2 a about t, spread evenly round it.
        const double p = 0.5 * (1.0 - alignment), s = alignment - p;
        return { p + s * t.x * t.x, p + s * t.y * t.y, p + s * t.z * t.z, s * t.x * t.y, s * t.x * t.z, s * t.y * t.z };
    }

    // Sum over cells of |difference of Q sums| (Frobenius, off-diagonals twice) over the total volume of `a`.
    double OrientationDistance(const OrientationGrid& a, const OrientationGrid& b)
    {
        double diff = 0.0, sum = 0.0;
        for (std::size_t c = 0; c < a.cells.size(); ++c) {
            double f = 0.0;
            for (int k = 0; k < 6; ++k) f += (k < 3 ? 1.0 : 2.0) * (a.cells[c][1 + k] - b.cells[c][1 + k]) * (a.cells[c][1 + k] - b.cells[c][1 + k]);
            diff += std::sqrt(f);
            sum += a.cells[c][0];
        }
        return diff / sum;
    }

    // The volume-weighted mean of tr(Q^2) over the cells: 1 aligned, 1/3 isotropic.
    double OrientationOrder(const OrientationGrid& a)
    {
        double num = 0.0, den = 0.0;
        for (const auto& c : a.cells) {
            if (!(c[0] > 0.0)) continue;
            double f = 0.0;
            for (int k = 0; k < 6; ++k) f += (k < 3 ? 1.0 : 2.0) * c[1 + k] * c[1 + k];
            num += f / c[0];
            den += c[0];
        }
        return num / den;
    }

    void TestOrientationInvariance()
    {
        // Stage 4 M3: the tensor Q = sum V t t^T / sum V a groom's guides put in the grid (fibre volume as the mass, the tangent
        // toward a row from the row before), against the one its drawn strands (the fibres themselves, each segment at its middle)
        // put there, and between guide counts; with each guide row's fibre alignment (GuideFibreAlignments) and without it.
        for (const auto style : { ProceduralHairStyle::Straight, ProceduralHairStyle::Wavy, ProceduralHairStyle::Curly }) {
            ProceduralGroomSettings g;
            g.strandCount = 8000u;
            g.pointsPerStrand = style == ProceduralHairStyle::Curly ? 65u : 33u;
            g.style = style;
            g.waveAmplitude = style == ProceduralHairStyle::Curly ? 0.005f : 0.006f;
            g.waveCount = style == ProceduralHairStyle::Curly ? 8.0f : 5.0f;
            g.droop = 6.0f;
            g.capRadius = 0.09f;
            const GroomSource source = GenerateGroomOnSphereCap(g);
            const char* styleName = style == ProceduralHairStyle::Curly ? "curly" : (style == ProceduralHairStyle::Wavy ? "wavy" : "straight");
            for (const float voxel : { 0.02f, 0.06f }) {
                std::vector<OrientationGrid> aligned, plain;
                double alignedFromStrands = 0.0, plainFromStrands = 0.0;
                for (const std::uint32_t guides : { 4096u, 1024u }) {
                    GroomBuildSettings settings;
                    settings.maxGuideCount = guides;
                    BuiltGroom groom;
                    CHECK(BuildGroom(source, nullptr, settings, groom));
                    const std::vector<float> fibre = GuideFibreLengths(groom);
                    const std::vector<float> alignment = GuideFibreAlignments(groom);
                    CHECK(alignment.size() == fibre.size());
                    OrientationGrid strands, guideGrid, alignedGrid;
                    for (OrientationGrid* grid : { &strands, &guideGrid, &alignedGrid }) {
                        grid->voxel = voxel;
                        grid->resolution = static_cast<std::uint32_t>(std::ceil(0.48f / voxel));
                        grid->origin = { -0.24f, -0.24f, -0.24f };
                        grid->Clear();
                    }
                    for (const HairStrandRecord& strand : groom.strands) {
                        const HairClusterHeader& cluster = groom.clusters[strand.clusterIndex];
                        Float3 previous = DecodeHairPointPosition(cluster, groom.points[strand.pointOffset]);
                        for (std::uint32_t i = 1u; i < HairStrandPointCount(cluster.vertexLevel); ++i) {
                            const Float3 point = DecodeHairPointPosition(cluster, groom.points[strand.pointOffset + i]);
                            const double length = Length(point - previous);
                            if (length > 0.0) strands.Add((point + previous) * 0.5f, length, AlignedTensor(Normalize(point - previous), 1.0));
                            previous = point;
                        }
                    }
                    std::uint32_t row = 0u;
                    for (std::uint32_t rank = 0u; rank < groom.GuideCount(); ++rank) {
                        for (std::uint32_t i = 0u; i < groom.guidePointCounts[rank]; ++i, ++row) {
                            const Float3 t = Normalize(i == 0u ? groom.guideRestPoints[row + 1u] - groom.guideRestPoints[row] : groom.guideRestPoints[row] - groom.guideRestPoints[row - 1u]);
                            guideGrid.Add(groom.guideRestPoints[row], fibre[row], AlignedTensor(t, 1.0));
                            alignedGrid.Add(groom.guideRestPoints[row], fibre[row], AlignedTensor(t, alignment[row]));
                        }
                    }
                    const double fromPlain = OrientationDistance(strands, guideGrid), fromAligned = OrientationDistance(strands, alignedGrid);
                    std::cout << "grid Q: " << styleName << " " << guides << " guides, " << voxel * 100.0f << " cm cells: tr(Q^2) strands "
                              << OrientationOrder(strands) << ", guides " << OrientationOrder(guideGrid) << ", guides with alignment " << OrientationOrder(alignedGrid)
                              << "; cells against the strands' " << fromPlain * 100.0 << "% / with alignment " << fromAligned * 100.0 << "%\n";
                    if (guides == 4096u) {
                        plainFromStrands = fromPlain;
                        alignedFromStrands = fromAligned;
                    }
                    aligned.push_back(std::move(alignedGrid));
                    plain.push_back(std::move(guideGrid));
                }
                const double countAligned = OrientationDistance(aligned[0], aligned[1]), countPlain = OrientationDistance(plain[0], plain[1]);
                std::cout << "grid Q: " << styleName << ", " << voxel * 100.0f << " cm cells: 4096 against 1024 guides " << countPlain * 100.0
                          << "% / with alignment " << countAligned * 100.0 << "%\n";
                CHECK(alignedFromStrands < plainFromStrands);
                if (voxel > 0.05f) {
                    // At the air field's cells (about 6 cm): within 5% between guide counts, and within 16% of the fibres'.
                    CHECK(countAligned < 0.05);
                    CHECK(alignedFromStrands < 0.16);
                }
            }
        }
    }

} // namespace

int RunHairGridTests()
{
    g_failures = 0;
    TestIsolatedGuide();
    TestTranslatingGroup();
    TestMomentum();
    TestGuideCountInvariance();
    TestOrientationInvariance();
    return g_failures;
}
