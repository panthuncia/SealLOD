#pragma once

#include "Hair/GroomSource.h"
#include "Hair/HairMath.h"

#include <array>
#include <cstdint>
#include <span>

namespace br::hair {

// Step S6 (docs/hair.md, "Variation (S6)"): seeded, spatially correlated variation of the guides' material and of the
// strands' curl, made once at build, before the rest-state inverse, so every varied guide starts at its own equilibrium.
//
// Each varied quantity has a latent standard normal z per strand: sqrt(clumpShare) times a field over the roots (random
// Fourier features of a squared-exponential covariance with length correlationLength: neighbours within it vary
// together, as a clump) plus sqrt(1 - clumpShare) times the strand's own draw, bounded to +-bound. A positive quantity
// takes the bounded lognormal factor exp(sigma z - sigma^2 / 2) (mean ~1, so the groom's material is still its mean).
//
// What each changes (the rod solver's units: every guide point is a unit mass standing for rho A l, so a guide's
// compliance goes with rho A / EI = 4 rho / (E r^2) and its mass with r^2):
//   radius  - the guide's bend and twist stiffness by fr^2 and its mass in the collective grid by fr^2;
//   modulus - its bend and twist stiffness by fm (G / E fixed, so the twist ratio is unchanged);
//   friction - its static and kinetic friction by one factor (mu_k <= mu_s holds);
//   curl    - each strand's curl about its centre line (the strand averaged over one curl period of arc): its amplitude by
//             a factor and its phase by a turn about the centre line, from nothing at the root over the first period. Only
//             strands that curl or wave at least half a period are changed; straight and drooping strands are not.
// The material goes into the guide rows (HairGuideRodRest: stiffness, friction, mass); the curl into the source the
// builder resamples, so render strands, guides and the binding by shape all see the varied geometry.
struct GroomVariationSettings {
    std::uint32_t seed = 1u;
    float radius = 0.0f;        // sigma of ln(fibre radius)
    float modulus = 0.0f;       // sigma of ln(Young's modulus)
    float friction = 0.0f;      // sigma of ln(friction coefficients)
    float curlAmplitude = 0.0f; // sigma of ln(curl amplitude)
    float curlPhase = 0.0f;     // radians: sigma of the curl's turn about its centre line
    float correlationLength = 0.03f; // m
    float clumpShare = 0.7f;    // share of each quantity's variance that is spatially correlated
    float bound = 2.5f;         // the latent's bound, in standard deviations
    float metresPerUnit = 1.0f; // metres a groom-space unit (the correlation length is in metres)

    bool Material() const { return radius > 0.0f || modulus > 0.0f || friction > 0.0f; }
    bool Curl() const { return curlAmplitude > 0.0f || curlPhase > 0.0f; }
    bool Any() const { return Material() || Curl(); }
};

// The preset hair.load {variation: true} takes: within the roadmap's suggested sweep (radius and modulus 10%, friction 15%,
// curl amplitude 10% and phase 0.5 rad), clumps of 3 cm.
inline GroomVariationSettings PresetGroomVariation()
{
    GroomVariationSettings v;
    v.radius = 0.10f;
    v.modulus = 0.10f;
    v.friction = 0.15f;
    v.curlAmplitude = 0.10f;
    v.curlPhase = 0.5f;
    return v;
}

enum class VariedQuantity : std::uint32_t { Radius = 0u, Modulus = 1u, Friction = 2u, CurlAmplitude = 3u, CurlPhase = 4u, Count = 5u };

// The latent fields of one seed: deterministic for (settings, strand, root), whatever the order strands are asked in.
class GroomVariationField {
public:
    explicit GroomVariationField(const GroomVariationSettings& settings);
    // Shifts and scales each field to mean 0 and variance 1 over these roots (groom space), so that the groom's mean
    // material is the material asked for whatever the draw (a head is only a few correlation lengths across: one draw's
    // mean over it is far from 0). The builder normalizes over the guides for the material, over the strands for the curl.
    void Normalize(std::span<const Float3> roots);
    // The bounded latent z of a quantity for a strand (its index in the source) with its root (groom space).
    float Latent(VariedQuantity quantity, std::uint32_t strand, Float3 root) const;
    // exp(sigma z - sigma^2 / 2): 1 when sigma is 0.
    float Factor(VariedQuantity quantity, float sigma, std::uint32_t strand, Float3 root) const;

    static constexpr std::uint32_t kFeatures = 64u;

private:
    struct Feature {
        Float3 k;
        float phase;
    };
    double FieldAt(std::uint32_t quantity, Float3 root) const;
    GroomVariationSettings m_settings;
    std::array<double, static_cast<std::size_t>(VariedQuantity::Count)> m_offset{};
    std::array<double, static_cast<std::size_t>(VariedQuantity::Count)> m_scale{ 1.0, 1.0, 1.0, 1.0, 1.0 };
    std::array<std::array<Feature, kFeatures>, static_cast<std::size_t>(VariedQuantity::Count)> m_features{};
};

// A guide's material factors (HairGuideRodRest's fields: 1 for none).
struct GuideMaterialVariation {
    float stiffness = 1.0f; // bend and twist stiffness: fr^2 fm
    float friction = 1.0f;
    float mass = 1.0f;      // fr^2
};
GuideMaterialVariation VariationOfGuide(const GroomVariationField& field, const GroomVariationSettings& settings, std::uint32_t strand, Float3 root);

// Varies every strand's curl in place (settings.Curl()); returns how many strands were changed.
std::uint32_t VaryGroomCurl(GroomSource& source, const GroomVariationSettings& settings);
// One strand's curl: its amplitude about its centre line by `amplitude` and its turn about it by `phase` radians.
// Returns false (and leaves it) when it turns less than half a turn.
bool VaryStrandCurl(std::span<Float3> points, float amplitude, float phase);

} // namespace br::hair
