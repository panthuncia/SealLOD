// Reproduce the distributed-load experiment in docs/hair.md. Optional argument: Yuksel wCurly.hair.
#include "Hair/GroomBuilder.h"
#include "Hair/HairFileReader.h"
#include "Hair/HairRodCpu.h"
#include "Hair/ProceduralGroom.h"

#include <array>
#include <chrono>
#include <stdexcept>

using namespace br::hair;
using namespace br::hair::rodcpu;

namespace {
constexpr int frames = 30;
// GuardedFrame (step S10a): the shared CPU reference of the shader's guarded substep, rodcpu::Frame with RodSettings::guarded.
enum class Method { Four, Residual, Sweep, Forecast, Both, Guarded, GuardedFrame, Sixteen, Fine, SixtyFour, Reference };
constexpr std::array methods{Method::Four, Method::Residual, Method::Sweep, Method::Forecast, Method::Both, Method::Guarded,
    Method::GuardedFrame, Method::Sixteen, Method::Fine, Method::SixtyFour, Method::Reference};
constexpr std::array names{"four", "residual", "sweep", "forecast", "both", "guarded", "guarded_frame", "sixteen", "fine32", "fine64",
    "reference128"};

Strand MakeGuide(const GroomSource& source, unsigned id)
{
    Strand strand;
    ResampleGuide(source, id, GroomBuildSettings{}, strand.rest);
    strand.normal = Normalize(strand.rest[1] - strand.rest[0]);
    if (!SolveRodRest(strand.rest, {0, -kRodBuildGravity, 0}, strand.normal, strand.rod))
        throw std::runtime_error("degenerate rest geometry");
    strand.x = strand.rigid = strand.previous = strand.rest;
    strand.frames.resize(strand.x.size() - 1);
    ResetFrames(strand);
    return strand;
}

// Uniform exposed flow, stationary clamp. Forecast the difference between neighbours' free displacements,
// including the first free point against the clamp. A rigid translation contributes zero.
bool NeedsSplit(const Strand& strand, const RodSettings& s, Float3 flow, float h)
{
    Float3 previousMove{};
    for (size_t i = 2; i < strand.x.size(); ++i) {
        const Float3 tangent = Normalize(strand.x[i] - strand.x[i - 1]);
        const Float3 velocity = (strand.x[i] - strand.previous[i]) * (1.0f / strand.lastSubstepSeconds);
        const Float3 move = s.physicalDrag
            ? HairDragRelaxedStep(velocity * h, flow, tangent, s.gravity * (1 - s.drag.buoyancy), s.drag, h)
            : (velocity + s.gravity * h) * h;
        if (Length(move - previousMove) > 0.5f * Length(strand.rest[i] - strand.rest[i - 1])) return true;
        previousMove = move;
    }
    return false;
}

struct Result {
    std::array<Float3, frames> tips{};
    float peak = 0, framePeak = 0;
    float initialStraightness = 0, loadedStraightness = 0;
    int steps = 0, extra = 0, discarded = 0, retries = 0;
};

enum class Load { Air, Envelope, Water, Prescribed };
constexpr std::array loads{Load::Air, Load::Envelope, Load::Water, Load::Prescribed};
constexpr std::array loadNames{"air", "compact-limit", "water", "1000g"};

// Straightening by bending: independent of uniform axial extension.
float Straightness(const Strand& strand)
{
    float arc = 0;
    for (size_t i = 2; i < strand.x.size(); ++i) arc += Length(strand.x[i] - strand.x[i - 1]);
    return Length(strand.x.back() - strand.x[1]) / arc;
}

Result Run(Strand strand, Method method, Load load)
{
    RodSettings s;
    s.head = s.neck = false;
    s.physicalDrag = s.dragInSolve = true;
    s.drag = DragCoefficientsOf(GroomPhysicalMaterial{}, load == Load::Water ? kHairMediumWater : kHairMediumAir);
    if (load == Load::Envelope) {
        // Impermeable circular envelope, N=100 and solid fraction 0.5. Preserve dry mass per length.
        // Only change resistance in this comparator. This is a limit case for both principal rates.
        const float diameterRatio = std::sqrt(100.0f / 0.5f);
        s.drag.reynoldsPerSpeed *= diameterRatio;
        s.drag.viscousRate /= 100.0f;
    }
    if (load == Load::Prescribed) {
        s.physicalDrag = s.dragInSolve = s.restForces = false;
        s.damping = s.shapeCompliance = 0;
    }
    strand.lastSubstepSeconds = 1.0f / 240.0f;
    Result out;
    out.initialStraightness = Straightness(strand);
    const bool forecast = method == Method::Forecast || method == Method::Both;
    const bool guarded = method == Method::Guarded;
    const bool residual = method == Method::Residual || method == Method::Both || guarded;
    for (int frame = 0; frame < frames; ++frame) {
        // A square pulse tests both onset and removal. Water sees a moderate current.
        const bool loaded = frame >= 3 && frame < 15;
        const Float3 flow{loaded ? (load == Load::Water ? 1.5f : 19.0f) : 0.0f, 0, 0};
        if (load == Load::Prescribed) s.gravity = {loaded ? 9810.0f : 0.0f, 0, 0};
        if (method == Method::GuardedFrame) {
            // Step S10a: the shader's guarded substep as rodcpu::Frame takes it (forecast after the integration).
            RodSettings g = s;
            g.guarded = true;
            const FrameResult r = Frame(strand, g, 1.0f / 60.0f, strand.root, strand.offset, strand.body, strand.bodyOffset, 4, 4, false, flow);
            if (r.nonfiniteReset) throw std::runtime_error("nonfinite guide");
            out.peak = std::max(out.peak, r.peakStrain);
            out.framePeak = std::max(out.framePeak, r.endStrain);
            out.steps += r.substeps;
            out.extra += r.guardExtraPasses;
            out.discarded += r.discardedPasses;
            out.retries += r.guardRetries;
            out.tips[frame] = strand.x.back();
            if (frame == 14) out.loadedStraightness = Straightness(strand);
            continue;
        }
        int count = 4;
        if (method == Method::Sixteen) count = 16;
        if (method == Method::Fine) count = 32;
        if (method == Method::SixtyFour) count = 64;
        if (method == Method::Reference) count = 128;
        while (forecast && count < 16 && NeedsSplit(strand, s, flow, 1.0f / (60 * count))) count *= 2;
        // Integer ticks keep each frame's duration exact. Never publish a rejected trial's history.
        constexpr int ticksPerFrame = 128;
        const int baseTicks = ticksPerFrame / count;
        int ticks = baseTicks;
        Strand saved;
        for (int tick = 0; tick < ticksPerFrame;) {
            if (guarded) {
                // Forecast only down to 1/32 frame. Smaller emergency steps require an actual failed solve.
                while (ticks > ticksPerFrame / 32 && NeedsSplit(strand, s, flow, float(ticks) / (60 * ticksPerFrame))) ticks /= 2;
                saved = strand;
            }
            s.substepSeconds = float(ticks) / (60 * ticksPerFrame);
            SubstepStats stats;
            SubstepSolve(strand, s, flow, stats);
            for (int pass = 0; pass < 3; ++pass) SubstepStretchPass(strand, s, pass, stats);
            if (method == Method::Sweep && MaxStrain(strand) > 0.0025f) {
                // Only valid for this probe's open, contact-free tail. Project each child toward its
                // current target from its corrected parent. This pass favours points near the root.
                for (size_t i = 2; i < strand.x.size(); ++i) {
                    const Float3 rest = strand.rest[i] - strand.rest[i - 1];
                    const auto direction = HairSfNormalize(strand.x[i] - strand.x[i - 1], Normalize(rest));
                    strand.x[i] = strand.x[i - 1] + direction * Length(rest);
                }
                ++out.extra;
            }
            if (residual) {
                float worst = MaxStrain(strand);
                for (int pass = 3; pass < 9 && worst > 0.0025f; ++pass) {
                    SubstepStretchPass(strand, s, pass, stats);
                    ++out.extra;
                    const float next = MaxStrain(strand);
                    if (next >= worst * 0.99f) break;
                    worst = next;
                }
            }
            SubstepFinish(strand, s, stats);
            if (!std::isfinite(stats.peakStrain)) throw std::runtime_error("nonfinite strain");
            for (const Float3 p : strand.x)
                if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)) throw std::runtime_error("nonfinite guide");
            out.discarded += stats.discardedPasses;
            if (guarded && stats.peakStrain > 0.0025f && ticks > 1) {
                strand = saved;
                ++out.retries;
                ticks /= 2;
                continue;
            }
            out.peak = std::max(out.peak, stats.peakStrain);
            ++out.steps;
            tick += ticks;
            if (tick == ticksPerFrame) out.framePeak = std::max(out.framePeak, stats.peakStrain);
            else ticks = std::min(baseTicks, tick & -tick); // largest aligned dyadic interval
        }
        out.tips[frame] = strand.x.back();
        if (frame == 14) out.loadedStraightness = Straightness(strand);
    }
    return out;
}

bool Compare(const char* label, const GroomSource& groom)
{
    bool passed = true;
    for (Load load : loads) {
        std::array<std::vector<Result>, methods.size()> runs;
        std::array<double, methods.size()> ms{};
        for (unsigned sample = 0; sample < 8; ++sample) {
            const Strand guide = MakeGuide(groom, sample * (groom.StrandCount() / 8));
            for (size_t m = 0; m < methods.size(); ++m) {
                const auto start = std::chrono::steady_clock::now();
                runs[m].push_back(Run(guide, methods[m], load));
                ms[m] += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
            }
        }
        for (size_t m = 0; m < methods.size(); ++m) {
            double squared = 0, loadedSquared = 0;
            double initial = 0, loaded = 0;
            int steps = 0, extra = 0, discarded = 0, retries = 0;
            float peak = 0, framePeak = 0;
            for (size_t j = 0; j < runs[m].size(); ++j) {
                const auto& r = runs[m][j];
                peak = std::max(peak, r.peak);
                framePeak = std::max(framePeak, r.framePeak);
                steps += r.steps;
                extra += r.extra;
                discarded += r.discarded;
                retries += r.retries;
                initial += r.initialStraightness;
                loaded += r.loadedStraightness;
                if ((methods[m] == Method::Guarded || methods[m] == Method::GuardedFrame) && load == Load::Prescribed)
                    passed &= r.peak <= 0.01f && r.loadedStraightness > r.initialStraightness;
                for (int t = 0; t < frames; ++t) {
                    const auto d = r.tips[t] - runs.back()[j].tips[t];
                    squared += Dot(d, d);
                    if (t >= 3 && t < 15) loadedSquared += Dot(d, d);
                }
            }
            const double samples = frames * runs[m].size();
            std::printf("%s,%s,%s,%.4f,%.4f,%.3f,%.2f,%d,%d,%d,%.2f,%.3f,%.3f,%.3f\n", label, loadNames[static_cast<int>(load)], names[m],
                100 * peak, 100 * framePeak, 1000 * std::sqrt(squared / samples), steps / samples, extra, discarded, retries,
                ms[m], initial / runs[m].size(), loaded / runs[m].size(), 1000 * std::sqrt(loadedSquared / (12 * runs[m].size())));
        }
    }
    return passed;
}
} // namespace

int main(int argc, char** argv)
{
    if (argc > 2) return 2;
    std::puts("groom,load,method,peak_pct,frame_peak_pct,tip_rms_mm_vs128,steps_per_frame,extra_passes,discarded,retries,cpu_ms,initial_chord_arc,loaded_chord_arc,loaded_tip_rms_mm_vs128");
    ProceduralGroomSettings p;
    p.style = ProceduralHairStyle::Curly;
    p.strandCount = 64;
    p.pointsPerStrand = 65;
    p.seed = 13;
    p.capRadius = 0.09f;
    p.droop = 6;
    p.waveCount = 8;
    p.waveAmplitude = 0.005f;
    bool passed = Compare("curly", GenerateGroomOnSphereCap(p));
    if (argc == 2) {
        GroomSource model;
        std::string error;
        if (!LoadHairFile(argv[1], model, &error) || model.StrandCount() < 8) {
            std::fprintf(stderr, "Expected wCurly.hair with at least eight strands. %s\n", error.c_str());
            return 1;
        }
        for (auto& x : model.positions) x = Float3{x.x, x.z, -x.y} * (0.016735f * 0.18f);
        passed &= Compare("wcurly", model);
    }
    if (!passed) std::fputs("Guarded integrator failed the 1% strain / curl straightening test.\n", stderr);
    return passed ? 0 : 1;
}
