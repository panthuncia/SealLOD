#include "Hair/GroomVariation.h"

#include "Hair/GroomBuilder.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

namespace br::hair {

namespace {

    constexpr double kPi = 3.14159265358979323846;

    std::uint64_t Mix(std::uint64_t z)
    {
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
        return z ^ (z >> 31);
    }

    // A uniform in (0, 1] from (seed, stream, index).
    double Uniform(std::uint32_t seed, std::uint32_t stream, std::uint64_t index)
    {
        const std::uint64_t z = Mix((static_cast<std::uint64_t>(seed) << 32) ^ Mix(index + 0x9E3779B97F4A7C15ull * (std::uint64_t{ stream } + 1u)));
        return (static_cast<double>(z >> 11) + 1.0) * (1.0 / 9007199254740992.0);
    }

    // A standard normal (Box-Muller).
    double Gaussian(std::uint32_t seed, std::uint32_t stream, std::uint64_t index)
    {
        const double u1 = Uniform(seed, stream, 2u * index), u2 = Uniform(seed, stream, 2u * index + 1u);
        return std::sqrt(-2.0 * std::log(u1)) * std::cos(2.0 * kPi * u2);
    }

    Float3 RotateAbout(Float3 v, Float3 axis, float angle)
    {
        const float c = std::cos(angle), s = std::sin(angle);
        return v * c + Cross(axis, v) * s + axis * (Dot(axis, v) * (1.0f - c));
    }

} // namespace

GroomVariationField::GroomVariationField(const GroomVariationSettings& settings)
    : m_settings(settings)
{
    // Random Fourier features of exp(-d^2 / (2 l^2)): wave vectors from N(0, I / l^2), phases uniform.
    const double invLength = 1.0 / std::max(static_cast<double>(settings.correlationLength), 1.0e-6);
    for (std::uint32_t q = 0; q < static_cast<std::uint32_t>(VariedQuantity::Count); ++q) {
        for (std::uint32_t m = 0; m < kFeatures; ++m) {
            const std::uint64_t at = static_cast<std::uint64_t>(m) * 4u;
            Feature& f = m_features[q][m];
            f.k = { static_cast<float>(Gaussian(settings.seed, 16u + q, at) * invLength), static_cast<float>(Gaussian(settings.seed, 16u + q, at + 1u) * invLength),
                static_cast<float>(Gaussian(settings.seed, 16u + q, at + 2u) * invLength) };
            f.phase = static_cast<float>(2.0 * kPi * Uniform(settings.seed, 32u + q, m));
        }
    }
}

double GroomVariationField::FieldAt(std::uint32_t q, Float3 root) const
{
    const Float3 x = root * m_settings.metresPerUnit;
    double field = 0.0;
    for (const Feature& f : m_features[q]) field += std::cos(static_cast<double>(Dot(f.k, x)) + f.phase);
    return field * std::sqrt(2.0 / kFeatures);
}

void GroomVariationField::Normalize(std::span<const Float3> roots)
{
    if (roots.size() < 2u) return;
    for (std::uint32_t q = 0; q < static_cast<std::uint32_t>(VariedQuantity::Count); ++q) {
        double sum = 0.0, sum2 = 0.0;
        for (const Float3& root : roots) {
            const double f = FieldAt(q, root);
            sum += f;
            sum2 += f * f;
        }
        const double n = static_cast<double>(roots.size()), mean = sum / n, variance = std::max(sum2 / n - mean * mean, 0.0);
        m_offset[q] = mean;
        m_scale[q] = variance > 1.0e-12 ? 1.0 / std::sqrt(variance) : 0.0;
    }
}

float GroomVariationField::Latent(VariedQuantity quantity, std::uint32_t strand, Float3 root) const
{
    const auto q = static_cast<std::uint32_t>(quantity);
    const double field = (FieldAt(q, root) - m_offset[q]) * m_scale[q];
    const double share = std::clamp(static_cast<double>(m_settings.clumpShare), 0.0, 1.0);
    const double z = std::sqrt(share) * field + std::sqrt(1.0 - share) * Gaussian(m_settings.seed, q, strand);
    const double bound = std::max(static_cast<double>(m_settings.bound), 0.0);
    return static_cast<float>(std::clamp(z, -bound, bound));
}

float GroomVariationField::Factor(VariedQuantity quantity, float sigma, std::uint32_t strand, Float3 root) const
{
    if (!(sigma > 0.0f)) return 1.0f;
    return std::exp(sigma * Latent(quantity, strand, root) - 0.5f * sigma * sigma);
}

GuideMaterialVariation VariationOfGuide(const GroomVariationField& field, const GroomVariationSettings& settings, std::uint32_t strand, Float3 root)
{
    const float radius = field.Factor(VariedQuantity::Radius, settings.radius, strand, root);
    const float modulus = field.Factor(VariedQuantity::Modulus, settings.modulus, strand, root);
    GuideMaterialVariation v;
    v.mass = radius * radius;
    v.stiffness = v.mass * modulus; // compliance 4 rho / (E r^2): stiffness E r^2 (the mass rho pi r^2 l is the solve's unit)
    v.friction = field.Factor(VariedQuantity::Friction, settings.friction, strand, root);
    return v;
}

bool VaryStrandCurl(std::span<Float3> x, float amplitude, float phase)
{
    const std::size_t n = x.size();
    if (n < 4u) return false;
    std::vector<double> arc(n, 0.0);
    double turning = 0.0;
    Float3 previous{};
    bool hasPrevious = false;
    for (std::size_t i = 1; i < n; ++i) {
        const Float3 segment = x[i] - x[i - 1u];
        const float l = Length(segment);
        arc[i] = arc[i - 1u] + l;
        if (!(l > 0.0f)) continue;
        const Float3 direction = segment * (1.0f / l);
        if (hasPrevious) turning += std::acos(std::clamp(Dot(previous, direction), -1.0f, 1.0f));
        previous = direction;
        hasPrevious = true;
    }
    const double length = arc.back();
    // The tangent's turning undercounts a helix's periods (by the sine of its pitch angle): a first guess only.
    double periods = turning / (2.0 * kPi);
    if (periods < 0.5 || !(length > 0.0)) return false;

    // The centre line: the strand averaged over arc [s - r, s + r], r half a period's arc, shrunk to fit at the ends (so the
    // root and the tip are their own centre). With P(s) the integral of the polyline from the root, c(s) = (P(s + r) -
    // P(s - r)) / 2r.
    std::vector<Float3> prefix(n, Float3{});
    for (std::size_t i = 1; i < n; ++i) prefix[i] = prefix[i - 1u] + (x[i - 1u] + x[i]) * (0.5f * static_cast<float>(arc[i] - arc[i - 1u]));
    const auto integral = [&](double s) {
        s = std::clamp(s, 0.0, length);
        const std::size_t k = std::min<std::size_t>(static_cast<std::size_t>(std::upper_bound(arc.begin(), arc.end(), s) - arc.begin()), n - 1u) - 1u;
        const double l = arc[k + 1u] - arc[k], t = s - arc[k];
        const Float3 slope = l > 0.0 ? (x[k + 1u] - x[k]) * static_cast<float>(t * t / (2.0 * l)) : Float3{};
        return prefix[k] + x[k] * static_cast<float>(t) + slope;
    };
    std::vector<Float3> centre(n), tangent(n);
    const auto centreLine = [&](double period) {
        for (std::size_t i = 0; i < n; ++i) {
            const double r = std::min({ 0.5 * period, arc[i], length - arc[i] });
            centre[i] = r > 1.0e-12 ? (integral(arc[i] + r) - integral(arc[i] - r)) * static_cast<float>(1.0 / (2.0 * r)) : x[i];
        }
        for (std::size_t i = 0; i < n; ++i) {
            const Float3 along = centre[std::min(i + 1u, n - 1u)] - centre[i > 0u ? i - 1u : 0u];
            const Float3 fallback = x[std::min(i + 1u, n - 1u)] - x[i > 0u ? i - 1u : 0u];
            tangent[i] = Normalize(Length(along) > 1.0e-9f ? along : fallback);
        }
    };
    // The periods again, as the angle the offset from the centre line sweeps about it (2 pi a period for a helix, and for a
    // wave, whose offset passes through the line, twice pi), twice, each with the centre line of the last count.
    for (int pass = 0; pass < 2; ++pass) {
        centreLine(length / periods);
        double swept = 0.0;
        Float3 last{};
        bool hasLast = false;
        for (std::size_t i = 0; i < n; ++i) {
            Float3 o = x[i] - centre[i];
            o = o - tangent[i] * Dot(o, tangent[i]);
            if (!(Length(o) > 1.0e-9f)) continue;
            if (hasLast) swept += std::abs(std::atan2(static_cast<double>(Dot(Cross(last, o), tangent[i])), static_cast<double>(Dot(last, o))));
            last = o;
            hasLast = true;
        }
        const double counted = swept / (2.0 * kPi);
        if (!(counted > 0.25)) break;
        periods = counted;
    }
    if (periods < 0.5) return false;
    const double strength = std::clamp((periods - 0.5) * 2.0, 0.0, 1.0); // 0 at half a period, all of it from one
    const double period = length / periods;
    centreLine(period);
    for (std::size_t i = 0; i < n; ++i) {
        // From nothing at the root to all of it one period along (a smooth step), times the curl's strength.
        const double u = std::clamp(arc[i] / period, 0.0, 1.0);
        const float w = static_cast<float>(strength * u * u * (3.0 - 2.0 * u));
        const Float3 offset = x[i] - centre[i];
        const Float3 varied = RotateAbout(offset, tangent[i], phase) * amplitude;
        x[i] = centre[i] + offset + (varied - offset) * w;
    }
    return true;
}

std::uint32_t VaryGroomCurl(GroomSource& source, const GroomVariationSettings& settings)
{
    if (!settings.Curl()) return 0u;
    GroomVariationField field(settings);
    std::vector<Float3> roots(source.StrandCount());
    for (std::uint32_t strand = 0; strand < source.StrandCount(); ++strand) roots[strand] = source.positions[source.StrandPointOffset(strand)];
    field.Normalize(roots);
    std::uint32_t varied = 0u;
    for (std::uint32_t strand = 0; strand < source.StrandCount(); ++strand) {
        const std::uint32_t begin = source.StrandPointOffset(strand), count = source.StrandPointCount(strand);
        const Float3 root = source.positions[begin];
        const float amplitude = field.Factor(VariedQuantity::CurlAmplitude, settings.curlAmplitude, strand, root);
        const float phase = settings.curlPhase > 0.0f ? settings.curlPhase * field.Latent(VariedQuantity::CurlPhase, strand, root) : 0.0f;
        varied += VaryStrandCurl(std::span<Float3>(source.positions).subspan(begin, count), amplitude, phase) ? 1u : 0u;
    }
    return varied;
}

void ApplyGuideMaterialVariation(BuiltGroom& groom, std::span<const std::uint32_t> sourceStrands, const GroomVariationSettings& settings)
{
    if (!settings.Material()) return;
    GroomVariationField field(settings);
    std::vector<Float3> roots(groom.GuideCount());
    for (std::uint32_t rank = 0; rank < groom.GuideCount(); ++rank) roots[rank] = groom.rootBindings[groom.guideStrandIndices[rank]].restPosition;
    field.Normalize(roots);
    const std::vector<std::size_t> rows = GuideRestRows(groom);
    for (std::uint32_t rank = 0; rank < groom.GuideCount(); ++rank) {
        const std::uint32_t built = groom.guideStrandIndices[rank];
        const std::uint32_t strand = built < sourceStrands.size() ? sourceStrands[built] : built;
        const GuideMaterialVariation v = VariationOfGuide(field, settings, strand, groom.rootBindings[built].restPosition);
        for (std::size_t row = rows[rank]; row < rows[rank + 1u]; ++row) {
            HairGuideRodRest& r = groom.guideRodRest[row];
            const float stiffness = (r.stiffness > 0.0f ? r.stiffness : 1.0f) * v.stiffness;
            r.stiffness = stiffness != 1.0f ? stiffness : 0.0f;
            r.friction = v.friction != 1.0f ? v.friction : 0.0f;
            r.mass = v.mass != 1.0f ? v.mass : 0.0f;
        }
    }
}

GroomVariationStats DescribeGuideVariation(const BuiltGroom& groom)
{
    GroomVariationStats stats;
    const std::vector<std::size_t> rows = GuideRestRows(groom);
    std::vector<float> stiffness, friction, mass;
    for (std::uint32_t rank = 0; rank < groom.GuideCount(); ++rank) {
        if (rows[rank + 1u] <= rows[rank]) continue;
        const HairGuideRodRest& r = groom.guideRodRest[rows[rank]];
        // A guide's material factor: the smallest of its rows' (stiffening to the bounds only raises some).
        float smallest = 1.0e30f;
        for (std::size_t row = rows[rank] + 2u; row < rows[rank + 1u]; ++row) {
            const float f = groom.guideRodRest[row].stiffness;
            smallest = std::min(smallest, f > 0.0f ? f : 1.0f);
        }
        stiffness.push_back(smallest < 1.0e30f ? smallest : 1.0f);
        friction.push_back(r.friction > 0.0f ? r.friction : 1.0f);
        mass.push_back(r.mass > 0.0f ? r.mass : 1.0f);
    }
    const auto describe = [](std::vector<float>& values, float* out) {
        if (values.empty()) return;
        std::sort(values.begin(), values.end());
        const auto at = [&](double share) { return values[std::min(values.size() - 1u, static_cast<std::size_t>(share * (values.size() - 1u) + 0.5))]; };
        out[0] = values.front();
        out[1] = at(0.05);
        out[2] = at(0.5);
        out[3] = at(0.95);
        out[4] = values.back();
    };
    describe(stiffness, stats.stiffness);
    describe(friction, stats.friction);
    describe(mass, stats.mass);
    stats.guides = static_cast<std::uint32_t>(stiffness.size());
    return stats;
}

std::uint64_t BuiltGroomChecksum(const BuiltGroom& groom)
{
    std::uint64_t hash = 0xCBF29CE484222325ull;
    const auto add = [&](const void* data, std::size_t bytes) {
        const auto* p = static_cast<const unsigned char*>(data);
        for (std::size_t i = 0; i < bytes; ++i) hash = (hash ^ p[i]) * 0x100000001B3ull;
    };
    add(groom.points.data(), groom.points.size() * sizeof(HairPackedPoint));
    add(groom.strands.data(), groom.strands.size() * sizeof(HairStrandRecord));
    add(groom.guideRestPoints.data(), groom.guideRestPoints.size() * sizeof(Float3));
    add(groom.guideRodRest.data(), groom.guideRodRest.size() * sizeof(HairGuideRodRest));
    return hash;
}

} // namespace br::hair
