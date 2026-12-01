// Tests of step S10b's guide contacts (docs/hair.md, "Guide contacts"; HairContactShared.h, HairContactCpu.h) on the CPU
// rod: the user's two-guide crossing (tools/hair_support_probe.py) with the production solver, friction's history after
// opposite lateral pushes, no force between separated guides or in a common free fall, momentum, the work the contacts do
// when one guide is dropped on another, the represented mass's scale, and the contact pass once a frame against once a
// substep (the integration's choice). Run from HairCoreTests.cpp's main() (HAIR_CONTACT_ONLY=1 alone); every measurement
// is printed.

#include "Hair/HairContactCpu.h"
#include "Hair/HairRodCpu.h"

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

    // hair_support_probe.py's fixture: two 16 cm cantilevers of equal weight 1e-4 N, EI 4e-6 (upper) and 24e-6 N m^2
    // (lower), crossing at right angles 11.5 cm from both roots with 4 mm of contact distance and 0.5 mm of clearance.
    constexpr float kLength = 0.16f;
    constexpr int kSegments = 16;
    constexpr float kWeight = 1.0e-4f; // N per guide
    constexpr float kUpperEI = 4.0e-6f;
    constexpr float kStiffer = 6.0f;
    constexpr float kDiameter = 0.004f;
    constexpr float kClearance = 0.0005f;
    constexpr float kCross = 0.115f;
    constexpr float kG = 9.81f;
    constexpr float kFrame = 1.0f / 60.0f;

    float LinearDensity() { return kWeight / (kG * kLength); }
    float PointMass() { return LinearDensity() * kLength / kSegments; }

    Strand Beam(Float3 root, Float3 along, float stiffness)
    {
        Strand strand;
        for (int i = 0; i <= kSegments; ++i) strand.rest.push_back(root + along * (kLength * i / kSegments));
        const std::size_t n = strand.rest.size();
        strand.rod.bend.assign(n, Float3{});
        strand.rod.tensions.assign(n, 0.0f);
        strand.rod.twists.assign(n, 0.0f);
        strand.normal = along;
        strand.x = strand.previous = strand.rigid = strand.rest;
        strand.reaction.assign(n, 0.0f);
        strand.frames.assign(n - 1, HairQuatIdentity());
        strand.stiffness.assign(n, stiffness);
        ResetFrames(strand);
        return strand;
    }

    RodSettings Bare()
    {
        RodSettings s;
        s.head = false;
        s.neck = false;
        s.shapeCompliance = 0.0f;
        s.restForces = false;
        // EI = rho A l^4 / alpha at the reference length.
        s.bendCompliance = LinearDensity() * std::pow(HAIR_ROD_REFERENCE_LENGTH, 4.0f) / kUpperEI;
        return s;
    }

    struct Pair {
        std::vector<Strand> strands;
        std::vector<ContactGuide> guides;
        ContactWorld world;
        ContactSettings cs;
        RodSettings s = Bare();
        bool contacts = true;
        int passesPerFrame = 1; // 1: the contact pass once a frame (the GPU's); 4: once a substep
        Float3 offset{};        // both roots' offset this frame (a common motion)
        float load = 0.0f;      // a lateral force on the upper guide's crossing segment, N
        Float3 loadDirection{};
        ContactStats last;
        double contactWork = 0.0; // the contacts' work on both guides, J
    };

    float g_reachScale = 1.0f; // HAIR_CONTACT_REACH (experiments)

    Pair MakePair(float clearance)
    {
        Pair p;
        p.cs.reachScale = g_reachScale;
        const float height = kDiameter + clearance;
        p.strands.push_back(Beam(Float3{ -kCross, height, 0.0f }, Float3{ 1.0f, 0.0f, 0.0f }, 1.0f));
        p.strands.push_back(Beam(Float3{ 0.0f, 0.0f, -kCross }, Float3{ 0.0f, 0.0f, 1.0f }, kStiffer));
        for (int g = 0; g < 2; ++g) {
            ContactGuide guide;
            guide.mass.assign(kSegments + 1, PointMass());
            guide.radius = 0.5f * kDiameter;
            guide.stiffnessPerMass = (g == 0 ? 1.0f : kStiffer) * kUpperEI / LinearDensity();
            p.guides.push_back(guide);
        }
        return p;
    }

    void Step(Pair& p)
    {
        const int passes = p.passesPerFrame;
        const float seconds = kFrame / passes;
        for (int pass = 0; pass < passes; ++pass) {
            std::vector<std::vector<Float3>> before;
            for (const Strand& s : p.strands) before.push_back(s.x);
            if (p.contacts) {
                p.last = p.world.Step(p.strands, p.guides, seconds, p.cs, p.s.gravity, p.s.substepSeconds);
            } else {
                for (Strand& s : p.strands) s.load.clear();
            }
            // The contacts' loads as forces for the work measure, before a test load is added.
            std::vector<std::vector<Float3>> forces;
            for (std::size_t g = 0; g < p.strands.size(); ++g) {
                std::vector<Float3> f(p.strands[g].x.size(), Float3{});
                for (std::size_t j = 0; j < p.strands[g].load.size(); ++j) f[j] = p.strands[g].load[j] * p.guides[g].mass[j];
                forces.push_back(f);
            }
            if (p.load != 0.0f) {
                Strand& upper = p.strands[0];
                upper.load.resize(upper.x.size(), Float3{});
                // Half on each end of the crossing segment (11 and 12 at 1 cm segments).
                for (int j : { 11, 12 }) upper.load[j] = upper.load[j] + p.loadDirection * (0.5f * p.load / p.guides[0].mass[j]);
            }
            for (Strand& s : p.strands) {
                const Float3 target = p.offset;
                Frame(s, p.s, seconds, HairQuatIdentity(), target, HairQuatIdentity(), target, passes == 1 ? 4 : 1);
            }
            for (std::size_t g = 0; g < p.strands.size(); ++g)
                for (std::size_t j = 0; j < forces[g].size(); ++j) p.contactWork += Dot(forces[g][j], p.strands[g].x[j] - before[g][j]);
        }
    }

    float Sag(const Pair& p) { return p.strands[0].rest[0].y - 0.5f * (p.strands[0].x[11].y + p.strands[0].x[12].y); }
    float Gap(const Pair& p)
    {
        float s, t;
        const Strand& a = p.strands[0];
        const Strand& b = p.strands[1];
        HairContactClosest(a.x[11], a.x[12], b.x[11], b.x[12], s, t);
        return Length((a.x[11] + (a.x[12] - a.x[11]) * s) - (b.x[11] + (b.x[12] - b.x[11]) * t)) - kDiameter;
    }
    float Fastest(const Pair& p)
    {
        float v = 0.0f;
        for (const Strand& s : p.strands)
            for (std::size_t j = 2; j < s.x.size(); ++j) v = std::max(v, Length(s.x[j] - s.previous[j]) / p.s.substepSeconds);
        return v;
    }

    struct Settled {
        float sag = 0.0f, gap = 0.0f, transfer = 0.0f, speed = 0.0f;
        int framesTo98 = -1;
        float overshoot = 0.0f;
        Float3 momentum{};
    };

    Settled Settle(Pair& p, int frames)
    {
        Settled r;
        std::vector<float> history;
        for (int f = 0; f < frames; ++f) {
            Step(p);
            if (std::getenv("HAIR_CONTACT_TRACE") && f < std::atoi(std::getenv("HAIR_CONTACT_TRACE")) && !p.world.contacts.empty()) {
                const GuideContact& c = p.world.contacts[0];
                std::printf("  frame %d: gap %.3f mm normal %.3e dir %.2f %.2f %.2f s %.2f t %.2f sag %.3f\n", f, 1000.0f * c.gap, c.normal / kWeight, c.direction.x,
                    c.direction.y, c.direction.z, c.s, c.t, 1000.0f * Sag(p));
            }
            history.push_back(static_cast<float>(p.last.normalSum) / kWeight);
            r.momentum = p.last.momentum;
        }
        r.sag = Sag(p);
        r.gap = Gap(p);
        r.transfer = history.empty() ? 0.0f : history.back();
        r.speed = Fastest(p);
        for (int f = 0; f < static_cast<int>(history.size()); ++f) {
            r.overshoot = std::max(r.overshoot, history[f] - r.transfer);
            if (r.framesTo98 < 0 && std::abs(history[f] - r.transfer) < 0.02f * std::max(r.transfer, 1.0e-6f)) {
                bool stays = true;
                for (int k = f; k < static_cast<int>(history.size()); ++k) stays = stays && std::abs(history[k] - r.transfer) < 0.02f * r.transfer;
                if (stays) r.framesTo98 = f;
            }
        }
        return r;
    }

    // The crossing at rest: the production rod's sag with and without the contact, the share of the upper guide's weight
    // the contact passes down, the gap closed, momentum (the probe: 8.02 to 2.72 mm, 41.83%).
    void TestCrossing()
    {
        Pair free = MakePair(kClearance);
        free.contacts = false;
        const Settled alone = Settle(free, 600);
        Pair touching = MakePair(kClearance);
        const Settled held = Settle(touching, 600);
        std::printf("contact crossing: upper sag at the crossing %.3f mm alone, %.3f mm on the lower guide (probe 8.02 / 2.72); contact carries %.2f%% of "
                    "the upper guide's weight (probe 41.83%%); gap %.3f mm; fastest %.2e m/s; impulses' sum %.2e; within 2%% after %d frames, overshoot %.2f%%\n",
            1000.0f * alone.sag, 1000.0f * held.sag, 100.0f * held.transfer, 1000.0f * held.gap, held.speed, Length(held.momentum),
            held.framesTo98, 100.0f * held.overshoot);
        CHECK(held.sag < 0.6f * alone.sag);
        CHECK(held.transfer > 0.25f && held.transfer < 0.6f);
        CHECK(std::abs(held.gap) < 2.0e-4f);
        CHECK(held.speed < 1.0e-3f);
        CHECK(Length(held.momentum) < 1.0e-6f * kWeight * kFrame);
        CHECK(touching.world.contacts.size() == 1u);

        // Separated: the lower guide 2 cm lower carries nothing.
        Pair apart = MakePair(0.02f);
        const Settled separated = Settle(apart, 300);
        std::printf("contact crossing separated by 2 cm: %d contacts, force %.3e of a weight\n", static_cast<int>(apart.world.contacts.size()), separated.transfer);
        CHECK(separated.transfer == 0.0f);

        // A common free fall: both roots fall with gravity; the guides do not sag, so the contact carries nothing.
        Pair falling = MakePair(kClearance);
        float most = 0.0f;
        for (int f = 0; f < 60; ++f) {
            const float t = (f + 1) * kFrame;
            falling.offset = Float3{ 0.0f, -0.5f * kG * t * t, 0.0f };
            Step(falling);
            most = std::max(most, static_cast<float>(falling.last.normalSum) / kWeight);
        }
        std::printf("contact crossing in a common free fall: largest force %.3e of a weight over 1 s\n", most);
        CHECK(most < 0.05f);

        // The represented mass: both guides four times heavier carry four times the force (the same share).
        Pair heavy = MakePair(kClearance);
        for (ContactGuide& g : heavy.guides)
            for (float& m : g.mass) m *= 4.0f;
        const Settled heavier = Settle(heavy, 600);
        std::printf("contact crossing, both masses x4: share %.4f (x1: %.4f)\n", heavier.transfer / 4.0f, held.transfer);
        CHECK(std::abs(heavier.transfer / 4.0f - held.transfer) < 0.01f * held.transfer);
    }

    // The integration: the contact pass once a frame (what the GPU can do between dispatches) against once a substep.
    void TestOncePerFrame()
    {
        Pair frame = MakePair(kClearance);
        const Settled perFrame = Settle(frame, 600);
        Pair substep = MakePair(kClearance);
        substep.passesPerFrame = 4;
        const Settled perSubstep = Settle(substep, 600);
        std::printf("contact pass once a frame / once a substep: carried %.2f%% / %.2f%%, sag %.3f / %.3f mm, within 2%% after %d / %d frames, overshoot %.2f%% / "
                    "%.2f%%\n",
            100.0f * perFrame.transfer, 100.0f * perSubstep.transfer, 1000.0f * perFrame.sag, 1000.0f * perSubstep.sag, perFrame.framesTo98,
            perSubstep.framesTo98, 100.0f * perFrame.overshoot, 100.0f * perSubstep.overshoot);
        // Once a frame (the GPU's) settles on the probe's share with no overshoot; once a substep is printed for comparison (with
        // the same reach rule it overshoots and settles slower).
        CHECK(perFrame.transfer > 0.35f && perFrame.transfer < 0.5f && perFrame.overshoot < 0.05f && perFrame.framesTo98 >= 0);
    }

    // Friction's history (the probe's opposite lateral pulses): a lateral force on the upper guide at the crossing rises
    // to 0.3 of a guide's weight and falls back; the anchor slides past mu_s and the guides keep an offset of the pulse's
    // sign (the probe: -0.97 and +0.97 mm).
    void TestFrictionHistory()
    {
        float offsets[2] = {};
        for (int k = 0; k < 2; ++k) {
            const float sign = k == 0 ? -1.0f : 1.0f;
            Pair p = MakePair(kClearance);
            p.loadDirection = Normalize(Float3{ 1.0f, 0.0f, 1.0f }) * sign;
            Settle(p, 600);
            const Strand& a0 = p.strands[0];
            const Strand& b0 = p.strands[1];
            const Float3 startRelative = (a0.x[11] + a0.x[12]) * 0.5f - (b0.x[11] + b0.x[12]) * 0.5f;
            int slides = 0;
            for (int f = 0; f < 240; ++f) {
                const float u = f < 120 ? f / 120.0f : (240 - f) / 120.0f;
                p.load = 0.3f * kWeight * u;
                Step(p);
                slides += p.last.sliding;
            }
            p.load = 0.0f;
            Settle(p, 300);
            const Float3 endRelative = (p.strands[0].x[11] + p.strands[0].x[12]) * 0.5f - (p.strands[1].x[11] + p.strands[1].x[12]) * 0.5f;
            offsets[k] = Dot(endRelative - startRelative, p.loadDirection * sign);
            std::printf("contact friction, pulse %+.0f: retained relative offset %+.3f mm along the push (probe %+.2f), %d sliding contact frames, contact kept: %d\n",
                sign, 1000.0f * offsets[k], 0.97f * sign, slides, static_cast<int>(p.world.contacts.size()));
            CHECK(p.world.contacts.size() == 1u);
            CHECK(slides > 0);
        }
        // Each pulse leaves an offset of its own sign (the crossing is not symmetric under the push: its axial part runs toward
        // the upper guide's root one way and its tip the other).
        CHECK(offsets[0] < -1.0e-4f && offsets[1] > 1.0e-4f);
    }

    // The pair's energy (J): kinetic over the last substep, gravitational and elastic (HairRodRestTests.cpp's Energy, each
    // point a mass of PointMass()).
    double Energy(const Pair& p)
    {
        double e = 0.0;
        for (const Strand& strand : p.strands) {
            const int n = static_cast<int>(strand.x.size());
            for (int j = 2; j < n; ++j) {
                const Float3 v = (strand.x[j] - strand.previous[j]) * (1.0f / p.s.substepSeconds);
                e += 0.5 * Dot(v, v) - Dot(p.s.gravity, strand.x[j]);
                const HairRodRows rows = Rows(strand, j, p.s);
                const double bend = BendCompliance(strand, j, p.s);
                e += 0.5 * (static_cast<double>(rows.value.x) * rows.value.x + static_cast<double>(rows.value.y) * rows.value.y) / bend;
                e += 0.5 * static_cast<double>(rows.value.w) * rows.value.w * p.s.twistRatio / bend;
            }
        }
        return e * PointMass();
    }

    // Dropped: the upper guide starts 5 mm above the lower one and falls on it (its sag alone is 7.4 mm). Without drag, the
    // pair's energy (the rod's own damping takes some out) must never rise above its start, and with drag both guides come
    // to rest on each other. The force's bias (Baumgarte) is run for comparison against the default (moves that add no
    // velocity).
    void TestDropWork()
    {
        for (int variant = 0; variant < 4; ++variant) {
            const int passes = variant % 2 == 0 ? 1 : 4;
            Pair p = MakePair(0.005f);
            p.passesPerFrame = passes;
            p.cs.bias = variant < 2 ? 0.0f : HAIR_CONTACT_BIAS;
            p.cs.shift = variant < 2 ? HAIR_CONTACT_BIAS : 0.0f;
            p.s.damping = 0.0f;
            const double start = Energy(p);
            double lowest = start, rise = 0.0, highest = start;
            for (int f = 0; f < 600; ++f) {
                Step(p);
                const double e = Energy(p);
                rise = std::max(rise, e - lowest);
                lowest = std::min(lowest, e);
                highest = std::max(highest, e);
            }
            p.s.damping = Bare().damping;
            const Settled r = Settle(p, 600);
            const double drop = static_cast<double>(PointMass()) * kSegments * kG * 0.005;
            std::printf("contact drop, shift %.2f bias %.2f, %d pass(es) a frame: no drag: energy above its start %+.2f%% of the drop's %.3e J, "
                        "largest rise from a low %.2f%%, %d contacts; then with drag: carried %.2f%%, fastest after 10 s %.2e m/s\n",
                p.cs.shift, p.cs.bias, passes, 100.0 * (highest - start) / drop, drop, 100.0 * rise / drop, static_cast<int>(p.world.contacts.size()),
                100.0f * r.transfer, r.speed);
            if (variant < 2) CHECK(highest <= start + 0.01 * drop);
            if (passes == 1) CHECK(r.speed < 1.0e-3f);
            CHECK(r.transfer > 0.05f);
        }
    }

} // namespace

int RunHairContactTests()
{
    g_failures = 0;
    if (const char* scale = std::getenv("HAIR_CONTACT_REACH")) g_reachScale = static_cast<float>(std::atof(scale));
    TestCrossing();
    TestOncePerFrame();
    TestFrictionHistory();
    TestDropWork();
    std::cout << (g_failures == 0 ? "contact tests passed" : "contact tests failed") << std::endl;
    return g_failures;
}
