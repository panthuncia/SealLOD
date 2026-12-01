#pragma once

// Step S10b (docs/hair.md, "Guide contacts"): the CPU reference of the guide contacts, with HairContactShared.h's
// arithmetic, for the tests (HairContactTests.cpp) and HairGroomCheck's whole-groom runs. ContactWorld::Step is the
// contact pass of one frame: it keeps last frame's contacts that are still close, finds new ones through a hash of cells
// (each segment listed in every cell its box, grown by its lock radius and the find margin, touches; a pair is tested in
// the first cell both boxes share), keeps each owner segment's nearest HAIR_CONTACT_SLOTS, and sets each contact's force
// for the frame; Strand::load then carries the forces into every substep of the frame (Frame in HairRodCpu.h).

#include "Hair/HairContactShared.h"
#include "Hair/HairRodCpu.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <map>
#include <unordered_map>
#include <vector>

namespace br::hair::rodcpu {

struct ContactSettings {
    float staticFriction = GroomPhysicalMaterial{}.staticFriction;
    float kineticFriction = GroomPhysicalMaterial{}.kineticFriction;
    bool friction = true;
    float cell = 0.02f;           // the hash's cell size, metres
    int cellLimit = 1 << 30;      // the most segments a cell lists (the GPU's bound; beyond it a segment is dropped and counted)
    int slots = static_cast<int>(HAIR_CONTACT_SLOTS);
    // The share of a penetration pushed back a frame: by the normal force (bias: Baumgarte's, which does work) or by moves
    // that add no velocity (shift: split impulses, the default). An anchor's slip is always pushed back by the tangential
    // force (frictionBias), which the cone bounds; moves would hold it however hard it was pulled.
    float bias = 0.0f;
    float shift = HAIR_CONTACT_BIAS;
    float frictionBias = HAIR_CONTACT_BIAS;
    float reachScale = 1.0f; // experiments: a factor on HairContactReach
    float speedLimit = HAIR_CONTACT_SPEED_LIMIT; // m/s; experiments: 1e30 for none
};

// One contact: segment ia of guide a (points ia, ia + 1) against segment ib of guide b; guide a's row is the lower (it
// owns the pair).
struct GuideContact {
    int a = 0, ia = 0, b = 0, ib = 0;
    float s = 0.0f, t = 0.0f;   // the closest points' parameters this frame
    float ua = 0.0f, ub = 0.0f; // the static anchor's parameters (material points of both segments)
    float distance = 0.0f;      // the contact distance (HairContactDistance)
    float gap = 0.0f;
    float normal = 0.0f;        // the normal force for the frame (mass units times m/s^2)
    Float3 tangential{};        // the tangential force
    Float3 direction{};         // the normal, from b to a
    bool sliding = false;
};

struct ContactStats {
    int contacts = 0;       // after the frame's pass
    int loaded = 0;         // with a normal force
    int created = 0;
    int released = 0;
    int sliding = 0;
    int overflow = 0;       // segment listings a full cell dropped
    int slotsFull = 0;      // candidates no owner slot was left for
    long long candidates = 0; // pairs tested
    int busiestCell = 0;
    double normalSum = 0.0; // sum of normal forces (mass units times m/s^2)
    double lift = 0.0;      // sum of the forces' vertical parts (the weight passed down: up on one guide, down on the other)
    double weight = 0.0;    // the active guides' free points' weight (mass times |g|)
    Float3 momentum{};      // the impulses' sum over the points (0 up to rounding: equal and opposite)
};

// A guide as the contacts see it: its points' masses (by point; the groom's mean point mass is 1) and its lock radius.
struct ContactGuide {
    std::vector<float> mass;
    float radius = 0.0f;
    float stiffnessPerMass = 0.0f; // EI / rho A, m^4/s^2 (HairContactReach); 0: a point moves alone
    bool active = true; // simulated (an evaluated guide has no contacts)
};

class ContactWorld {
public:
    std::vector<GuideContact> contacts;

    // `seconds` the frame's simulated time; `gravity` for the weight measure. Sets every active strand's `load`.
    ContactStats Step(std::vector<Strand>& strands, const std::vector<ContactGuide>& guides, float seconds, const ContactSettings& cs,
        Float3 gravity = Float3{ 0.0f, -9.81f, 0.0f }, float substepSeconds = 1.0f / 240.0f)
    {
        ContactStats stats;
        const int count = static_cast<int>(strands.size());
        rows_.assign(static_cast<std::size_t>(count) + 1u, 0);
        for (int g = 0; g < count; ++g) rows_[g + 1] = rows_[g] + static_cast<int>(strands[g].x.size());
        const auto velocity = [&](int g, int j) {
            const Strand& s = strands[g];
            const float h = s.lastSubstepSeconds > 0.0f ? s.lastSubstepSeconds : substepSeconds;
            return (s.x[j] - s.previous[j]) * (1.0f / h);
        };
        const auto pointAt = [](const std::vector<Float3>& x, int k, float u) { return x[k] + (x[k + 1] - x[k]) * u; };
        // A contact keeps the side it was found on: once its segments have passed through each other (the distance's
        // direction against last frame's normal) the normal is kept and the gap is negative through the other side.
        const auto measure = [&](GuideContact& c, bool kept) {
            const Strand& A = strands[c.a];
            const Strand& B = strands[c.b];
            HairContactClosest(A.x[c.ia], A.x[c.ia + 1], B.x[c.ib], B.x[c.ib + 1], c.s, c.t);
            const Float3 d = pointAt(A.x, c.ia, c.s) - pointAt(B.x, c.ib, c.t);
            const float along = Dot(d, c.direction);
            if (kept && along < 0.0f) {
                // Less than a contact distance through; further, the segments have passed through each other: let go.
                c.gap = along < -c.distance ? 1.0e30f : along - c.distance;
                return;
            }
            const Float3 groomed = pointAt(A.rigid, c.ia, c.s) - pointAt(B.rigid, c.ib, c.t);
            c.direction = HairSfNormalize(d, kept ? c.direction : HairSfNormalize(groomed, Float3{ 0.0f, 1.0f, 0.0f }));
            c.gap = Length(d) - c.distance;
        };

        // 1. Last frame's contacts: still between active guides and not past the release gap with no force.
        std::vector<GuideContact> kept;
        kept.reserve(contacts.size());
        for (GuideContact c : contacts) {
            if (c.a >= count || c.b >= count || !guides[c.a].active || !guides[c.b].active) {
                ++stats.released;
                continue;
            }
            measure(c, true);
            if (c.gap >= 1.0e30f || (c.normal <= 0.0f && c.gap > HAIR_CONTACT_RELEASE_SHARE * c.distance)) {
                ++stats.released;
                continue;
            }
            kept.push_back(c);
        }
        contacts.swap(kept);
        std::map<std::uint64_t, int> existing; // (row of a's segment, row of b's segment) -> contact
        const auto key = [&](int a, int ia, int b, int ib) {
            return (static_cast<std::uint64_t>(rows_[a] + ia) << 32u) | static_cast<std::uint64_t>(rows_[b] + ib);
        };
        std::vector<int> owned(static_cast<std::size_t>(rows_[count]), 0);
        for (int i = 0; i < static_cast<int>(contacts.size()); ++i) {
            existing[key(contacts[i].a, contacts[i].ia, contacts[i].b, contacts[i].ib)] = i;
            ++owned[rows_[contacts[i].a] + contacts[i].ia];
        }

        // 2. New pairs through the cells. A segment from point 1 on (segment 0 joins the two kinematic points).
        struct Listed { int guide, segment; int lo[3], hi[3]; };
        std::vector<Listed> listed;
        std::unordered_map<std::uint64_t, std::vector<int>> cells;
        const float cell = cs.cell;
        const auto cellKey = [](int x, int y, int z) {
            return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(x + 1048576) & 0x1FFFFFu) << 42u) |
                (static_cast<std::uint64_t>(static_cast<std::uint32_t>(y + 1048576) & 0x1FFFFFu) << 21u) |
                static_cast<std::uint64_t>(static_cast<std::uint32_t>(z + 1048576) & 0x1FFFFFu);
        };
        for (int g = 0; g < count; ++g) {
            if (!guides[g].active) continue;
            const Strand& s = strands[g];
            for (int k = 1; k + 1 < static_cast<int>(s.x.size()); ++k) {
                // Grown by the lock and the find margin, and by how far the segment goes in the frame at its speed (a
                // contact is found the frame before the segments would meet).
                const float grow = guides[g].radius * (1.0f + HAIR_CONTACT_FIND_SHARE) +
                    std::max(Length(velocity(g, k)), Length(velocity(g, k + 1))) * seconds;
                Listed l{ g, k, {}, {} };
                const float lo[3] = { std::min(s.x[k].x, s.x[k + 1].x) - grow, std::min(s.x[k].y, s.x[k + 1].y) - grow, std::min(s.x[k].z, s.x[k + 1].z) - grow };
                const float hi[3] = { std::max(s.x[k].x, s.x[k + 1].x) + grow, std::max(s.x[k].y, s.x[k + 1].y) + grow, std::max(s.x[k].z, s.x[k + 1].z) + grow };
                for (int a = 0; a < 3; ++a) {
                    l.lo[a] = static_cast<int>(std::floor(lo[a] / cell));
                    l.hi[a] = static_cast<int>(std::floor(hi[a] / cell));
                }
                const int id = static_cast<int>(listed.size());
                listed.push_back(l);
                for (int x = l.lo[0]; x <= l.hi[0]; ++x)
                    for (int y = l.lo[1]; y <= l.hi[1]; ++y)
                        for (int z = l.lo[2]; z <= l.hi[2]; ++z) {
                            std::vector<int>& list = cells[cellKey(x, y, z)];
                            if (static_cast<int>(list.size()) >= cs.cellLimit) {
                                ++stats.overflow;
                                continue;
                            }
                            list.push_back(id);
                        }
            }
        }
        struct Candidate { GuideContact c; };
        std::vector<GuideContact> found;
        for (auto& [cellId, list] : cells) {
            stats.busiestCell = std::max(stats.busiestCell, static_cast<int>(list.size()));
            for (std::size_t i = 0; i < list.size(); ++i) {
                for (std::size_t j = i + 1; j < list.size(); ++j) {
                    const Listed& p = listed[list[i]];
                    const Listed& q = listed[list[j]];
                    if (p.guide == q.guide) continue;
                    // Tested once: in the first cell both boxes share.
                    const int first[3] = { std::max(p.lo[0], q.lo[0]), std::max(p.lo[1], q.lo[1]), std::max(p.lo[2], q.lo[2]) };
                    if (cellKey(first[0], first[1], first[2]) != cellId) continue;
                    ++stats.candidates;
                    const bool pFirst = rows_[p.guide] + p.segment < rows_[q.guide] + q.segment;
                    const Listed& o = pFirst ? p : q;
                    const Listed& u = pFirst ? q : p;
                    if (existing.count(key(o.guide, o.segment, u.guide, u.segment))) continue;
                    GuideContact c;
                    c.a = o.guide;
                    c.ia = o.segment;
                    c.b = u.guide;
                    c.ib = u.segment;
                    const Strand& A = strands[c.a];
                    const Strand& B = strands[c.b];
                    HairContactClosest(A.x[c.ia], A.x[c.ia + 1], B.x[c.ib], B.x[c.ib + 1], c.s, c.t);
                    const float groomed = Length(pointAt(A.rigid, c.ia, c.s) - pointAt(B.rigid, c.ib, c.t));
                    c.distance = HairContactDistance(guides[c.a].radius + guides[c.b].radius, groomed);
                    if (!(c.distance > 0.0f)) continue;
                    measure(c, false);
                    const Float3 closing = (velocity(c.a, c.ia) * (1.0f - c.s) + velocity(c.a, c.ia + 1) * c.s) -
                        (velocity(c.b, c.ib) * (1.0f - c.t) + velocity(c.b, c.ib + 1) * c.t);
                    if (!(c.gap + std::min(Dot(closing, c.direction), 0.0f) * seconds < HAIR_CONTACT_FIND_SHARE * c.distance)) continue;
                    c.ua = c.s;
                    c.ub = c.t;
                    found.push_back(c);
                }
            }
        }
        // Each owner segment keeps its nearest candidates in its free slots.
        std::sort(found.begin(), found.end(), [&](const GuideContact& x, const GuideContact& y) {
            const int rx = rows_[x.a] + x.ia, ry = rows_[y.a] + y.ia;
            return rx != ry ? rx < ry : (x.gap != y.gap ? x.gap < y.gap : (rows_[x.b] + x.ib) < (rows_[y.b] + y.ib));
        });
        for (const GuideContact& c : found) {
            int& n = owned[rows_[c.a] + c.ia];
            if (n >= cs.slots) {
                ++stats.slotsFull;
                continue;
            }
            ++n;
            contacts.push_back(c);
            ++stats.created;
        }

        // 3. Each point's count of contacts (mass splitting), then the forces.
        std::vector<int> touches(static_cast<std::size_t>(rows_[count]), 0);
        const auto isFree = [&](int g, int j) { return j >= 2 && !Pinned(strands[g], j); };
        for (const GuideContact& c : contacts) {
            for (int e = 0; e < 2; ++e) {
                if (isFree(c.a, c.ia + e)) ++touches[rows_[c.a] + c.ia + e];
                if (isFree(c.b, c.ib + e)) ++touches[rows_[c.b] + c.ib + e];
            }
        }
        // A point's inverse mass for a contact: the contacts within its reach share the mass the reach moves.
        const auto inverse = [&](int g, int j) {
            if (!isFree(g, j)) return 0.0f;
            const Strand& s = strands[g];
            const int n = static_cast<int>(s.x.size());
            const float segment = Length(s.x[j] - s.x[j - 1]);
            const float reach = std::min(cs.reachScale * HairContactReach(guides[g].stiffnessPerMass, segment, seconds), static_cast<float>(n - 2));
            const int half = static_cast<int>(0.5f * reach);
            int sharing = 0;
            for (int k = std::max(2, j - half); k <= std::min(n - 1, j + half); ++k) sharing += touches[rows_[g] + k];
            return static_cast<float>(std::max(sharing, 1)) / (std::max(guides[g].mass[j], 1.0e-20f) * reach);
        };
        std::vector<Float3> momentum(static_cast<std::size_t>(rows_[count]), Float3{});
        std::vector<Float3> moves(static_cast<std::size_t>(rows_[count]), Float3{});
        const Float3 up = HairSfNormalize(gravity * -1.0f, Float3{ 0.0f, 1.0f, 0.0f });
        for (GuideContact& c : contacts) {
            const Strand& A = strands[c.a];
            const Strand& B = strands[c.b];
            const float wA = HairContactInverseMass(c.s, inverse(c.a, c.ia), inverse(c.a, c.ia + 1));
            const float wB = HairContactInverseMass(c.t, inverse(c.b, c.ib), inverse(c.b, c.ib + 1));
            const float w = wA + wB;
            const Float3 n = c.direction;
            const Float3 vA = velocity(c.a, c.ia) * (1.0f - c.s) + velocity(c.a, c.ia + 1) * c.s;
            const Float3 vB = velocity(c.b, c.ib) * (1.0f - c.t) + velocity(c.b, c.ib + 1) * c.t;
            const Float3 relative = vA - vB;
            const bool slow = !(Length(relative) > cs.speedLimit);
            c.normal = w > 0.0f && slow ? HairContactNormalForce(c.normal, Dot(relative, n), c.gap, w, seconds, cs.bias) : 0.0f;
            c.sliding = false;
            if (cs.friction && c.normal > 0.0f) {
                const Float3 slip = pointAt(A.x, c.ia, c.ua) - pointAt(B.x, c.ib, c.ub);
                const Float3 tangentSlip = slip - n * Dot(slip, n);
                const Float3 tangentVelocity = relative - n * Dot(relative, n);
                const Float3 held = c.tangential - n * Dot(c.tangential, n);
                bool sliding = false;
                c.tangential = HairContactFrictionForce(held, tangentVelocity, tangentSlip, w, seconds, c.normal, cs.staticFriction, cs.kineticFriction, cs.frictionBias, sliding);
                c.sliding = sliding;
            } else {
                c.tangential = Float3{};
            }
            if (c.normal <= 0.0f || c.sliding) {
                c.ua = c.s;
                c.ub = c.t;
            }
            // A penetration's push back, as moves that add no velocity, shared like an impulse by the points' inverse masses
            // (the guides' centres of mass do not move).
            if (cs.shift > 0.0f && w > 0.0f && c.gap < 0.0f && slow) {
                const Float3 push = n * (-cs.shift * c.gap / w);
                moves[rows_[c.a] + c.ia] = moves[rows_[c.a] + c.ia] + push * ((1.0f - c.s) * inverse(c.a, c.ia));
                moves[rows_[c.a] + c.ia + 1] = moves[rows_[c.a] + c.ia + 1] + push * (c.s * inverse(c.a, c.ia + 1));
                moves[rows_[c.b] + c.ib] = moves[rows_[c.b] + c.ib] - push * ((1.0f - c.t) * inverse(c.b, c.ib));
                moves[rows_[c.b] + c.ib + 1] = moves[rows_[c.b] + c.ib + 1] - push * (c.t * inverse(c.b, c.ib + 1));
            }
            const Float3 force = n * c.normal + c.tangential;
            const Float3 impulse = force * seconds;
            momentum[rows_[c.a] + c.ia] = momentum[rows_[c.a] + c.ia] + impulse * (1.0f - c.s);
            momentum[rows_[c.a] + c.ia + 1] = momentum[rows_[c.a] + c.ia + 1] + impulse * c.s;
            momentum[rows_[c.b] + c.ib] = momentum[rows_[c.b] + c.ib] - impulse * (1.0f - c.t);
            momentum[rows_[c.b] + c.ib + 1] = momentum[rows_[c.b] + c.ib + 1] - impulse * c.t;
            stats.normalSum += c.normal;
            stats.lift += std::abs(Dot(force, up));
            stats.loaded += c.normal > 0.0f ? 1 : 0;
            stats.sliding += c.sliding ? 1 : 0;
        }
        for (int g = 0; g < count; ++g) {
            Strand& s = strands[g];
            if (!guides[g].active) {
                s.load.clear();
                s.shift.clear();
                continue;
            }
            s.load.assign(s.x.size(), Float3{});
            s.shift.assign(s.x.size(), Float3{});
            for (int j = 0; j < static_cast<int>(s.x.size()); ++j) {
                const Float3 p = momentum[rows_[g] + j];
                stats.momentum = stats.momentum + p;
                if (isFree(g, j)) {
                    s.load[j] = p * (1.0f / (std::max(guides[g].mass[j], 1.0e-20f) * seconds));
                    const Float3 m = moves[rows_[g] + j];
                    s.shift[j] = m * std::min(1.0f, HAIR_CONTACT_MOVE_LIMIT / std::max(Length(m), 1.0e-12f));
                    stats.weight += guides[g].mass[j] * Length(gravity);
                }
            }
        }
        stats.contacts = static_cast<int>(contacts.size());
        return stats;
    }

private:
    std::vector<int> rows_;
};

} // namespace br::hair::rodcpu
