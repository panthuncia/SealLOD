// Tests of the mesh colliders' fields on the CPU (step S8a; HairMeshField.h, built with HairMeshFieldShared.h's text, which
// the shaders compile): the field the splat and jump flood give against the exact signed distance, the sign (the winding
// number along z) on closed and open meshes, on a union of overlapping parts and on a thin flap, accuracy against resolution (HAIR_MESH_FIELD_VERBOSE=1 prints the table docs/hair.md's
// "Mesh collision (S8a)" quotes), and a groom moved onto a scalp mesh. Run from HairCoreTests.cpp's main()
// (HAIR_MESH_FIELD_ONLY=1 alone).

#include "Hair/HairMeshField.h"
#include "Hair/HairMeshFieldShared.h"
#include "Hair/ProceduralGroom.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <iomanip>
#include <cstdio>
#include <iostream>
#include <random>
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

    constexpr float kPi = 3.14159265358979f;

    struct TestMesh {
        std::vector<Float3> positions;
        std::vector<std::uint32_t> indices;
    };

    // An ellipsoid of semi-axes r about `center` (outward winding), poles welded; `openBelow` leaves out the rings under
    // that latitude's ring (an open cut).
    void AddEllipsoid(TestMesh& mesh, Float3 center, Float3 r, int stacks, int slices, int openFromStack = -1)
    {
        const auto base = static_cast<std::uint32_t>(mesh.positions.size());
        for (int i = 0; i <= stacks; ++i) {
            const float t = kPi * static_cast<float>(i) / stacks;
            for (int j = 0; j < slices; ++j) {
                const float phi = 2.0f * kPi * static_cast<float>(j) / slices;
                const float s = (i == 0 || i == stacks) ? 0.0f : std::sin(t); // exact poles, so that they weld
                mesh.positions.push_back(center + Float3{ r.x * s * std::cos(phi), r.y * std::cos(t), r.z * s * std::sin(phi) });
            }
        }
        for (int i = 0; i < stacks; ++i) {
            if (openFromStack >= 0 && i >= openFromStack) break;
            for (int j = 0; j < slices; ++j) {
                const std::uint32_t a = base + i * slices + j, a1 = base + i * slices + (j + 1) % slices;
                const std::uint32_t b = a + slices, b1 = a1 + slices;
                mesh.indices.insert(mesh.indices.end(), { a, a1, b, a1, b1, b });
            }
        }
    }

    // The exact signed distance to an ellipsoid is not closed-form; for a sphere it is.
    float SphereDistance(Float3 p, Float3 c, float r) { return Length(p - c) - r; }

    struct Accuracy {
        double meanError = 0.0;
        double maxError = 0.0;
        int signErrors = 0;
        int samples = 0;
        int cellErrors = 0; // cells whose triangle is not the nearest (the flood's approximation), over 1% of a voxel
        double buildMs = 0.0;
        std::uint32_t cells = 0u;
    };

    // The field of `mesh` at `voxel` against the exact signed distance at random points within `shell` of the surface.
    Accuracy Measure(const MeshFieldMesh& mesh, float voxel, float shell, std::uint32_t samples, std::uint32_t seed)
    {
        Accuracy result;
        const MeshFieldBox box = FitMeshFieldBox(mesh.boundsMin, mesh.boundsMax, voxel, shell + 2.0f * voxel, 256u);
        const auto begin = std::chrono::steady_clock::now();
        const auto cells = BuildMeshField(mesh, mesh.positions, box);
        result.buildMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count();
        result.cells = box.CellCount();
        // The flood against brute force at cell centres, on a sample of cells.
        std::mt19937 random(seed);
        std::uniform_int_distribution<std::uint32_t> pick(0u, box.CellCount() - 1u);
        for (int k = 0; k < 400; ++k) {
            const std::uint32_t cell = pick(random);
            const std::uint32_t x = cell % box.resolution[0], y = cell / box.resolution[0] % box.resolution[1], z = cell / (box.resolution[0] * box.resolution[1]);
            const Float3 centre = box.origin + Float3{ (x + 0.5f) * box.voxel, (y + 0.5f) * box.voxel, (z + 0.5f) * box.voxel };
            const float exact = MeshSignedDistance(mesh, mesh.positions, centre);
            if (std::abs(std::abs(cells[cell].distance) - std::abs(exact)) > 0.01f * box.voxel) ++result.cellErrors;
        }
        // Queries near the surface: from a random surface point, out or in along a random direction.
        std::uniform_real_distribution<float> unit(0.0f, 1.0f);
        for (std::uint32_t s = 0u; s < samples; ++s) {
            const std::uint32_t t = std::min(static_cast<std::uint32_t>(unit(random) * mesh.TriangleCount()), mesh.TriangleCount() - 1u);
            float u = unit(random), v = unit(random);
            if (u + v > 1.0f) { u = 1.0f - u; v = 1.0f - v; }
            const Float3 a = mesh.positions[mesh.indices[3u * t]], b = mesh.positions[mesh.indices[3u * t + 1u]], c = mesh.positions[mesh.indices[3u * t + 2u]];
            const Float3 onSurface = a + (b - a) * u + (c - a) * v;
            const Float3 direction = Normalize(Float3{ unit(random) - 0.5f, unit(random) - 0.5f, unit(random) - 0.5f });
            const Float3 p = onSurface + direction * ((unit(random) * 2.0f - 1.0f) * shell);
            const float exact = MeshSignedDistance(mesh, mesh.positions, p);
            const float field = SampleMeshField(cells, box, p);
            const double error = std::abs(static_cast<double>(field) - exact);
            result.meanError += error;
            result.maxError = std::max(result.maxError, error);
            // A sign error counts only where the exact distance is clear of the interpolation's reach (half a voxel).
            if (std::abs(exact) > 0.5f * box.voxel && (field < 0.0f) != (exact < 0.0f)) ++result.signErrors;
            ++result.samples;
        }
        result.meanError /= std::max(result.samples, 1);
        return result;
    }

    void TestSphereSign()
    {
        TestMesh sphere;
        AddEllipsoid(sphere, { 0.0f, 0.0f, 0.0f }, { 0.1f, 0.1f, 0.1f }, 32, 48);
        const MeshFieldMesh mesh = MakeMeshFieldMesh(sphere.positions, sphere.indices);
        CHECK(mesh.boundaryEdges == 0u);
        // Exact signed distance: inside negative, outside positive, near |p| - r (the mesh's chords are within 0.25 mm).
        int wrong = 0;
        std::mt19937 random(7u);
        std::uniform_real_distribution<float> coordinate(-0.2f, 0.2f);
        for (int k = 0; k < 500; ++k) {
            const Float3 p{ coordinate(random), coordinate(random), coordinate(random) };
            const float d = MeshSignedDistance(mesh, mesh.positions, p);
            if (std::abs(d - SphereDistance(p, {}, 0.1f)) > 6.0e-4f) ++wrong;
        }
        CHECK(wrong == 0);
        // The field: every sample's sign right away from the surface; error within a few percent of a voxel's square scale.
        const Accuracy a = Measure(mesh, 0.004f, 0.02f, 1500u, 11u);
        CHECK(a.signErrors == 0);
        CHECK(a.maxError < 0.004f);
        CHECK(a.cellErrors < 8); // the jump flood's misses (JFA+1 leaves a few, all far from the surface)
    }

    // An open dome (a sphere cut below its equator): points under the cut are outside, points inside the dome near its
    // shell inside.
    void TestOpenMesh()
    {
        TestMesh dome;
        AddEllipsoid(dome, {}, { 0.1f, 0.1f, 0.1f }, 24, 32, 16); // the stacks below 120 degrees from the top are left out
        const MeshFieldMesh mesh = MakeMeshFieldMesh(dome.positions, dome.indices);
        CHECK(mesh.boundaryEdges == 32u);
        CHECK(MeshSignedDistance(mesh, mesh.positions, { 0.0f, -0.2f, 0.0f }) > 0.0f);  // under the opening, near the rim's side
        CHECK(MeshSignedDistance(mesh, mesh.positions, { 0.12f, -0.12f, 0.0f }) > 0.0f); // outside, beside the rim
        CHECK(MeshSignedDistance(mesh, mesh.positions, { 0.0f, 0.09f, 0.0f }) < 0.0f);  // just under the crown
        CHECK(MeshSignedDistance(mesh, mesh.positions, { 0.0f, 0.11f, 0.0f }) > 0.0f);  // just over it
        const MeshFieldBox box = FitMeshFieldBox(mesh.boundsMin, mesh.boundsMax, 0.004f, 0.03f, 256u);
        const auto cells = BuildMeshField(mesh, mesh.positions, box);
        CHECK(SampleMeshField(cells, box, { 0.0f, -0.07f, 0.0f }) > 0.0f); // below the rim's plane, in the opening
        CHECK(SampleMeshField(cells, box, { 0.0f, 0.09f, 0.0f }) < 0.0f);
        Float3 gradient{};
        SampleMeshField(cells, box, { 0.0f, 0.105f, 0.0f }, &gradient);
        CHECK(Normalize(gradient).y > 0.95f); // the contact normal is the gradient: outward at the crown
    }

    // A union of closed parts: a sphere with a smaller one half sunk into it. A point inside the large one but nearer to the
    // small one's surface (outside the small one) is inside the union: the winding number says so, where the nearest feature's
    // pseudonormal (the small sphere's "outside") did not (the bust's chest under its collar, docs/hair.md).
    void TestUnionSign()
    {
        TestMesh parts;
        AddEllipsoid(parts, {}, { 0.1f, 0.1f, 0.1f }, 32, 48);
        AddEllipsoid(parts, { 0.1f, 0.0f, 0.0f }, { 0.02f, 0.02f, 0.02f }, 16, 24);
        const MeshFieldMesh mesh = MakeMeshFieldMesh(parts.positions, parts.indices);
        const Float3 p{ 0.07f, 0.025f, 0.003f };
        CHECK(MeshSignedDistance(mesh, mesh.positions, p) < -0.015f);
        const MeshFieldBox box = FitMeshFieldBox(mesh.boundsMin, mesh.boundsMax, 0.004f, 0.02f, 256u);
        const auto cells = BuildMeshField(mesh, mesh.positions, box);
        CHECK(SampleMeshField(cells, box, p) < -0.015f);
        const Accuracy a = Measure(mesh, 0.004f, 0.02f, 1000u, 5u);
        CHECK(a.signErrors == 0);
    }

    // A thin flap (5 mm thick, like the bust's ears) beside a sphere: its two sides have opposite gradients, and a point
    // inside it is inside at a 2 mm voxel; at 6 mm the trilinear field no longer sees an inside (what the tunnelling guard
    // is for).
    void TestThinFlap(bool verbose)
    {
        TestMesh flap;
        AddEllipsoid(flap, { 0.0f, 0.0f, 0.0f }, { 0.0025f, 0.03f, 0.02f }, 16, 24);
        const MeshFieldMesh mesh = MakeMeshFieldMesh(flap.positions, flap.indices);
        for (const float voxel : { 0.002f, 0.004f, 0.006f }) {
            const MeshFieldBox box = FitMeshFieldBox(mesh.boundsMin, mesh.boundsMax, voxel, 0.02f, 256u);
            const auto cells = BuildMeshField(mesh, mesh.positions, box);
            Float3 left{}, right{};
            const float inside = SampleMeshField(cells, box, { 0.0f, 0.0f, 0.0f });
            SampleMeshField(cells, box, { -0.004f, 0.0f, 0.0f }, &left);
            SampleMeshField(cells, box, { 0.004f, 0.0f, 0.0f }, &right);
            if (verbose) {
                std::cout << "  flap 5 mm, voxel " << voxel * 1000.0f << " mm: centre " << inside * 1000.0f << " mm, gradient x at -4 mm "
                          << left.x << ", at +4 mm " << right.x << "\n";
            }
            CHECK(left.x < 0.0f && right.x > 0.0f);
            if (voxel <= 0.0021f) CHECK(inside < 0.0f);
        }
    }

    void TestAccuracyTable(bool verbose)
    {
        // A head-like shape: an ellipsoid of 8 x 10.4 x 9.9 cm semi-axes with a 5 mm ear flap 3 mm off its side.
        TestMesh head;
        AddEllipsoid(head, {}, { 0.081f, 0.104f, 0.099f }, 40, 64);
        AddEllipsoid(head, { 0.0885f, -0.01f, 0.005f }, { 0.0027f, 0.03f, 0.018f }, 12, 20);
        const MeshFieldMesh mesh = MakeMeshFieldMesh(head.positions, head.indices);
        if (verbose) std::cout << "  head + ear: " << mesh.TriangleCount() << " triangles\n  voxel mm | cells | build ms (CPU) | mean error mm | max error mm | sign errors | flood misses\n";
        double previousMean = 0.0;
        for (const float voxel : { 0.002f, 0.003f, 0.004f, 0.006f, 0.008f }) {
            const Accuracy a = Measure(mesh, voxel, 0.01f, 2000u, 3u);
            if (verbose) {
                std::cout << std::fixed << std::setprecision(3) << "  " << voxel * 1000.0f << " | " << a.cells << " | " << a.buildMs << " | "
                          << a.meanError * 1000.0 << " | " << a.maxError * 1000.0 << " | " << a.signErrors << " / " << a.samples << " | "
                          << a.cellErrors << " / 400\n";
            }
            CHECK(a.meanError >= previousMean * 0.95); // coarser is no better (the table runs fine to coarse)
            previousMean = a.meanError;
            if (voxel <= 0.0041f) CHECK(a.meanError < 0.25 * voxel);
        }
    }

    // Step S10c: the head with its ear 3 mm off it (TestAccuracyTable's), closed by 4 and 8 mm at 4 mm voxels: the groove
    // behind the ear becomes solid (a point in it is inside, and the gradient there and just outside the ear points away
    // from the head, where unclosed it points into the head on the groove's ear side), and away from the ear the field is
    // what it was (within a quarter of a voxel).
    void TestCloseGaps(bool verbose)
    {
        TestMesh head;
        AddEllipsoid(head, {}, { 0.081f, 0.104f, 0.099f }, 40, 64);
        AddEllipsoid(head, { 0.0885f, -0.01f, 0.005f }, { 0.0027f, 0.03f, 0.018f }, 12, 20);
        const MeshFieldMesh mesh = MakeMeshFieldMesh(head.positions, head.indices);
        const MeshFieldBox box = FitMeshFieldBox(mesh.boundsMin, mesh.boundsMax, 0.004f, 0.02f, 160u);
        const std::vector<MeshFieldCell> open = BuildMeshField(mesh, mesh.positions, box);
        const Float3 groove{ 0.0825f, -0.01f, 0.005f }; // between the head (x 0.081) and the ear (x 0.0858 .. 0.0912)
        const Float3 beside{ 0.0835f, 0.015f, 0.005f };  // in the groove's mouth, above the ear's middle
        Float3 g0{}, g1{};
        const float openGroove = SampleMeshField(open, box, groove, &g0);
        SampleMeshField(open, box, beside, &g1);
        if (verbose) std::cout << "  close: open field at the groove " << openGroove * 1000.0f << " mm, gradient x " << g0.x << " (mouth " << g1.x << ")\n";
        for (const float radius : { 0.004f, 0.008f }) {
            std::vector<MeshFieldCell> closed = open;
            const std::uint32_t changed = CloseMeshField(closed, box, radius);
            Float3 c0{}, c1{};
            const float closedGroove = SampleMeshField(closed, box, groove, &c0);
            const float closedMouth = SampleMeshField(closed, box, beside, &c1);
            if (verbose) std::cout << "    mouth: open " << SampleMeshField(open, box, beside) * 1000.0f << " mm, closed " << closedMouth * 1000.0f << " mm\n";
            // Away from the ear (x < 0.05 or |y| > 0.06): unchanged.
            float worst = 0.0f;
            for (std::uint32_t cell = 0u; cell < box.CellCount(); ++cell) {
                const int x = static_cast<int>(cell % box.resolution[0]), y = static_cast<int>((cell / box.resolution[0]) % box.resolution[1]);
                const float px = box.origin.x + (x + 0.5f) * box.voxel, py = box.origin.y + (y + 0.5f) * box.voxel;
                if (px > 0.05f && std::abs(py + 0.01f) < 0.06f) continue;
                const float change = std::abs(closed[cell].distance - open[cell].distance);
                if (verbose && change > 0.5f * box.voxel && std::getenv("HAIR_CLOSE_DEBUG")) {
                    const int z = static_cast<int>(cell / (box.resolution[0] * box.resolution[1]));
                    std::printf("    changed cell (%.3f %.3f %.3f) open %.2f mm closed %.2f mm\n", px, py, box.origin.z + (z + 0.5f) * box.voxel,
                        open[cell].distance * 1000.0f, closed[cell].distance * 1000.0f);
                }
                worst = std::max(worst, change);
            }
            if (verbose) {
                std::cout << "  close " << radius * 1000.0f << " mm: " << changed << " cells changed, groove " << closedGroove * 1000.0f << " mm, gradient x "
                          << c0.x << " (mouth " << c1.x << " " << c1.y << " " << c1.z << "), largest change away from the ear " << worst * 1000.0f << " mm\n";
            }
            CHECK(closedGroove < 0.0f);
            CHECK(c0.x > 0.0f && (c1.x > 0.0f || c1.y > std::abs(c1.x))); // out of the groove: away from the head or up out of its mouth
            // A quarter voxel for the reach's error, and the smooth minimum's blend (step S10d) at most an eighth more.
            CHECK(worst < (0.25f + 0.25f * HAIR_MESH_CLOSE_BLEND) * box.voxel);
        }
    }

    // A procedural groom on a sphere of 0.5 moved onto an ellipsoid head: every root then lies on it.
    void TestFitGroom()
    {
        TestMesh head;
        AddEllipsoid(head, {}, { 0.45f, 0.58f, 0.55f }, 40, 64);
        const MeshFieldMesh mesh = MakeMeshFieldMesh(head.positions, head.indices);
        ProceduralGroomSettings settings;
        settings.strandCount = 200u;
        settings.capRadius = 0.5f;
        settings.strandLength = 0.5f;
        GroomSource source = GenerateGroomOnSphereCap(settings);
        float largest = 0.0f;
        const std::uint32_t moved = FitGroomToScalp(source, mesh, {}, 0.1f, &largest);
        CHECK(moved == source.StrandCount());
        CHECK(largest > 0.04f && largest < 0.15f);
        float worst = 0.0f;
        for (std::uint32_t s = 0u; s < source.StrandCount(); ++s) {
            worst = std::max(worst, std::abs(MeshSignedDistance(mesh, mesh.positions, source.positions[source.strandPointOffsets[s]])));
        }
        CHECK(worst < 0.004f); // the latitude-longitude map's reach (bilinear between rays 1.4 degrees apart)
        bool finite = true;
        for (const Float3& p : source.positions) finite = finite && std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z);
        CHECK(finite);
        // Every point but the roots is out of the mesh after the fit (the push-out's clearance, less the field's error).
        float deepest = 1.0f;
        for (std::uint32_t s = 0u; s < source.StrandCount(); ++s) {
            for (std::uint32_t i = source.strandPointOffsets[s] + 1u; i < source.strandPointOffsets[s + 1u]; ++i) {
                deepest = std::min(deepest, MeshSignedDistance(mesh, mesh.positions, source.positions[i]));
            }
        }
        CHECK(deepest > 0.0f);
        const ScalpMesh scalp = MakeScalpMesh(mesh);
        CHECK(scalp.joints.size() == scalp.positions.size());
    }

} // namespace

int RunHairMeshFieldTests()
{
    g_failures = 0;
    const bool verbose = std::getenv("HAIR_MESH_FIELD_VERBOSE") != nullptr;
    TestSphereSign();
    TestOpenMesh();
    TestUnionSign();
    TestThinFlap(verbose);
    TestAccuracyTable(verbose);
    TestCloseGaps(verbose);
    TestFitGroom();
    std::cout << "HairMeshFieldTests: " << (g_failures == 0 ? "passed" : "FAILED") << "\n";
    return g_failures;
}
