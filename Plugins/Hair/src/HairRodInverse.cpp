// Step S4b: the rod's regularized rest-state inverse and its stability check (HairRod.h; docs/hair.md, "Rest-state
// inverse and pull-off gate (S4b)").

#include "Hair/HairRod.h"
#include "Hair/HairMeshField.h"
#include "Hair/HairMeshFieldShared.h"

#include "Hair/HairRodCpu.h"
#include "Hair/HairRodShared.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>

namespace br::hair {

namespace {

    Float3 RestDirection(std::span<const Float3> x, std::size_t k, Float3 fallback) { return HairSfNormalize(x[k + 1] - x[k], fallback); }

    // Point j's rows at the groomed shape (the walk's, HairRod.cpp): every frame the identity, no shifts.
    HairRodRows GroomedRows(std::span<const Float3> x, std::size_t j, Float3 fallback)
    {
        const HairQuat identity = HairQuatIdentity();
        return HairMakeRodRows(x[j], x[j - 1], x[j - 2], identity, RestDirection(x, j - 2, fallback), identity, RestDirection(x, j - 1, fallback),
            x[j] - x[j - 1], Float3{}, 0.0f, 0.0f, fallback);
    }

    struct D3 {
        double x = 0.0, y = 0.0, z = 0.0;
    };
    D3 ToD(Float3 v) { return { v.x, v.y, v.z }; }
    D3 operator+(D3 a, D3 b) { return { a.x + b.x, a.y + b.y, a.z + b.z }; }
    D3 operator-(D3 a, D3 b) { return { a.x - b.x, a.y - b.y, a.z - b.z }; }
    D3 operator*(D3 a, double s) { return { a.x * s, a.y * s, a.z * s }; }
    double DotD(D3 a, D3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
    double LenD(D3 a) { return std::sqrt(DotD(a, a)); }

    struct D4 {
        double v[4] = { 0.0, 0.0, 0.0, 0.0 };
    };

    // A point's rows at the groomed shape, in double: at itself, its parent and grandparent (four rows each), the bend
    // torque coefficients of its two bend rows on its grandparent's frame (HairRodTwistTorque), and its segment's length.
    struct Rows {
        D3 own[4], parent[4], grand[4];
        double torque[2] = { 0.0, 0.0 };
        double length = 1.0;
    };

    D3 Apply(const D3 (&g)[4], const D4& l) { return g[0] * l.v[0] + g[1] * l.v[1] + g[2] * l.v[2] + g[3] * l.v[3]; }

    // The walk of SolveRodRest (HairRod.cpp) with any load per point (per unit mass, over g), in double: from the tip, joint
    // j-1's twist multiplier from joint j's and point j+1's bend torque on frame j-1, then point j's bend and stretch
    // multipliers from its load and every other row's force on it (the rows at a point are orthonormal across and along its
    // segment, so that is three dot products). Linear in the loads: what makes the contacts' share a linear map.
    void Walk(const std::vector<Rows>& rows, const std::vector<D3>& load, std::vector<D4>& lambda)
    {
        const int n = static_cast<int>(rows.size());
        lambda.assign(static_cast<std::size_t>(n), D4{});
        for (int j = n - 1; j >= 2; --j) {
            double twist = 0.0;
            if (j + 1 < n) twist = lambda[j + 1].v[3] * rows[j + 1].length - (rows[j + 1].torque[0] * lambda[j + 1].v[0] + rows[j + 1].torque[1] * lambda[j + 1].v[1]);
            const double scaled = twist / rows[j].length;
            D3 rhs = D3{} - load[j] - rows[j].own[3] * scaled;
            if (j + 1 < n) rhs = rhs - Apply(rows[j + 1].parent, lambda[j + 1]);
            if (j + 2 < n) rhs = rhs - Apply(rows[j + 2].grand, lambda[j + 2]);
            lambda[j].v[0] = DotD(rows[j].own[0], rhs);
            lambda[j].v[1] = DotD(rows[j].own[1], rhs);
            lambda[j].v[2] = DotD(rows[j].own[2], rhs);
            lambda[j].v[3] = scaled;
        }
    }

    // What the rows, the loads and the frames leave unbalanced (RodRestResidualAt's, in double, with any multipliers): the
    // largest force per unit mass at a free point and the largest generalized force on a frame's turn over its segment.
    void Residual(const std::vector<Rows>& rows, const std::vector<D3>& load, const std::vector<D4>& lambda, double& force, double& torque)
    {
        const int n = static_cast<int>(rows.size());
        std::vector<D3> f(load);
        std::vector<double> t(static_cast<std::size_t>(n), 0.0);
        for (int j = 2; j < n; ++j) {
            f[j] = f[j] + Apply(rows[j].own, lambda[j]);
            if (j - 1 >= 2) f[j - 1] = f[j - 1] + Apply(rows[j].parent, lambda[j]);
            if (j - 2 >= 2) f[j - 2] = f[j - 2] + Apply(rows[j].grand, lambda[j]);
            const double twist = lambda[j].v[3] * rows[j].length;
            t[j - 2] += rows[j].torque[0] * lambda[j].v[0] + rows[j].torque[1] * lambda[j].v[1] - twist;
            t[j - 1] += twist;
        }
        force = torque = 0.0;
        for (int j = 2; j < n; ++j) force = std::max(force, LenD(f[j]));
        for (int k = 1; k + 1 < n; ++k) torque = std::max(torque, std::abs(t[k]) / rows[k + 1].length);
    }

    struct Contact {
        int point = 0;
        D3 n, e1, e2;
    };

    // Where a point lies within `distance` of a collider's surface plus the margin (groom space): its contact basis.
    bool ContactAt(Float3 x, std::span<const RodCollider> colliders, double distance, double margin, Contact& c)
    {
        bool found = false;
        double best = distance;
        for (const RodCollider& collider : colliders) {
            if (collider.field) {
                // Step S8a: a mesh's field, its gradient the normal.
                Float3 gradient{};
                const float d = SampleMeshField(collider.field->cells, collider.field->box, x, &gradient);
                const double gap = static_cast<double>(d) - margin;
                if (d >= HAIR_MESH_FAR || gap > best) continue;
                best = gap;
                found = true;
                const Float3 n = HairSfNormalize(gradient, Float3{ 0.0f, 1.0f, 0.0f });
                Float3 e1, e2;
                HairSfAcross(n, e1, e2);
                c.n = ToD(n);
                c.e1 = ToD(e1);
                c.e2 = ToD(e2);
                continue;
            }
            const Float3 axis = collider.b - collider.a;
            const float axisSquared = Dot(axis, axis);
            const float t = axisSquared > 1.0e-12f ? std::clamp(Dot(x - collider.a, axis) / axisSquared, 0.0f, 1.0f) : 0.0f;
            const Float3 nearest = collider.a + axis * t;
            const double gap = Length(x - nearest) - (collider.radius + margin);
            if (gap > best) continue;
            best = gap;
            found = true;
            const Float3 n = HairSfNormalize(x - nearest, Float3{ 0.0f, 1.0f, 0.0f });
            Float3 e1, e2;
            HairSfAcross(n, e1, e2);
            c.n = ToD(n);
            c.e1 = ToD(e1);
            c.e2 = ToD(e2);
        }
        return found;
    }

    // In place Cholesky solve of a dense symmetric positive definite system (row major, size m).
    bool CholeskySolve(std::vector<double>& a, std::vector<double>& b, int m)
    {
        for (int i = 0; i < m; ++i) {
            for (int j = 0; j <= i; ++j) {
                double sum = a[i * m + j];
                for (int k = 0; k < j; ++k) sum -= a[i * m + k] * a[j * m + k];
                if (i == j) {
                    if (!(sum > 0.0)) return false;
                    a[i * m + i] = std::sqrt(sum);
                } else {
                    a[i * m + j] = sum / a[j * m + j];
                }
            }
        }
        for (int i = 0; i < m; ++i) {
            double sum = b[i];
            for (int k = 0; k < i; ++k) sum -= a[i * m + k] * b[k];
            b[i] = sum / a[i * m + i];
        }
        for (int i = m - 1; i >= 0; --i) {
            double sum = b[i];
            for (int k = i + 1; k < m; ++k) sum -= a[k * m + i] * b[k];
            b[i] = sum / a[i * m + i];
        }
        return true;
    }

} // namespace

bool SolveRodRestInverse(std::span<const Float3> points, Float3 gravity, Float3 fallback, std::span<const RodCollider> colliders,
    const RodInverseSettings& settings, std::span<const float> stiffness, RodRest& rest, RodInverseStats& stats)
{
    stats = {};
    const int n = static_cast<int>(points.size());
    if (n < 3) return SolveRodRest(points, gravity, fallback, rest);
    const double g = std::max(static_cast<double>(Length(gravity)), 1.0e-6);
    const D3 down = ToD(gravity) * (1.0 / g);
    const double mpu = settings.metresPerUnit;
    const double ratio = std::max(static_cast<double>(settings.compliances.twistRatio), 1.0e-6);
    // The material length each segment stands for (step S4f, HairRodBendComplianceOf): the mean rest chord, in metres.
    double material = 0.0;
    for (int k = 0; k + 1 < n; ++k) material += static_cast<double>(Length(points[k + 1] - points[k]));
    material = (settings.materialLength > 0.0f ? static_cast<double>(settings.materialLength) : material / std::max(n - 1, 1)) * mpu;

    // The rows at the groomed shape, and each multiplier's rest change per unit of it (over g): the rest offset's move over
    // its segment (bend), the rest length's change over it (stretch), the rest twist in radians (alpha_t times the
    // multiplier per unit length times the length, alpha_t = alpha_b / (r l^2)). These weigh the regularizer and bound it.
    std::vector<Rows> rows(static_cast<std::size_t>(n));
    std::vector<D4> change(static_cast<std::size_t>(n)), limit(static_cast<std::size_t>(n));
    for (int j = 2; j < n; ++j) {
        const HairRodRows r = GroomedRows(points, static_cast<std::size_t>(j), fallback);
        Rows& d = rows[j];
        const HairGrad4* sets[3] = { &r.own, &r.parent, &r.grand };
        D3* outs[3] = { d.own, d.parent, d.grand };
        for (int s = 0; s < 3; ++s) {
            outs[s][0] = ToD(sets[s]->r0);
            outs[s][1] = ToD(sets[s]->r1);
            outs[s][2] = ToD(sets[s]->r2);
            outs[s][3] = ToD(sets[s]->r3);
        }
        d.torque[0] = HairRodTwistTorque(r.direction, r.goal, r.own.r0);
        d.torque[1] = HairRodTwistTorque(r.direction, r.goal, r.own.r1);
        d.length = std::max(static_cast<double>(Length(points[j] - points[j - 1])), 1.0e-12);
        const double metres = d.length * mpu;
        const double factor = static_cast<std::size_t>(j) < stiffness.size() && stiffness[j] > 0.0f ? static_cast<double>(stiffness[j]) : 1.0; // below 1 too (step S6)
        const double bend = HairRodBendComplianceOf(settings.compliances.bendCompliance, static_cast<float>(metres), static_cast<float>(material)) / factor;
        change[j].v[0] = change[j].v[1] = bend * g / metres;
        change[j].v[2] = static_cast<double>(HAIR_ROD_STRETCH_COMPLIANCE) * g / metres;
        change[j].v[3] = bend * g / (ratio * metres);
        limit[j].v[0] = limit[j].v[1] = settings.maxShift;
        limit[j].v[2] = settings.maxLengthChange;
        limit[j].v[3] = settings.maxTwist;
    }
    rows[0].length = std::max(static_cast<double>(Length(points[1] - points[0])), 1.0e-12);
    rows[1].length = rows[0].length;

    // The points that may lean on a collider. Their reactions c (over g, in their contact basis: normal, two tangents)
    // are the unknowns; for any reactions the walk gives the multipliers that balance the strand exactly, linearly:
    // lambda(c) = lambda0 + sum_k M_k c_k. So the force residual is zero whatever c is, and what is minimized over c is the
    // regularizer, the rest change of the multipliers, with the bounds and the friction cone as penalties.
    std::vector<Contact> contacts;
    for (int j = 2; j < n; ++j) {
        Contact c;
        c.point = j;
        if (ContactAt(points[j], colliders, settings.contactDistance / mpu, settings.margin / mpu, c)) contacts.push_back(c);
    }
    stats.contactPoints = static_cast<int>(contacts.size());
    std::vector<D3> load(static_cast<std::size_t>(n), down);
    std::vector<D4> lambda0;
    Walk(rows, load, lambda0);
    const int m = 3 * static_cast<int>(contacts.size());
    std::vector<std::vector<D4>> columns(static_cast<std::size_t>(m));
    for (int k = 0; k < m; ++k) {
        const Contact& c = contacts[k / 3];
        std::vector<D3> unit(static_cast<std::size_t>(n), D3{});
        unit[c.point] = k % 3 == 0 ? c.n : (k % 3 == 1 ? c.e1 : c.e2);
        Walk(rows, unit, columns[k]);
    }

    // The residuals of the reduced problem as functions of c: every multiplier's rest change (weighted by sqrt(beta)),
    // the bounds' violations and the cone's (weighted by sqrt(penalty)).
    const auto multipliers = [&](const std::vector<double>& c, std::vector<D4>& lambda) {
        lambda = lambda0;
        for (int k = 0; k < m; ++k) {
            if (c[k] == 0.0) continue;
            for (int j = 2; j < n; ++j) {
                for (int r = 0; r < 4; ++r) lambda[j].v[r] += columns[k][j].v[r] * c[k];
            }
        }
    };
    const double beta = std::max(static_cast<double>(settings.regularization), 1.0e-30);
    // The regularizer is a quadratic in c: its Hessian and its gradient at c = 0, once.
    std::vector<double> regHessian(static_cast<std::size_t>(m) * m, 0.0), regGradient(static_cast<std::size_t>(m), 0.0);
    {
        std::vector<double> col(static_cast<std::size_t>(m));
        for (int j = 2; j < n; ++j) {
            for (int r = 0; r < 4; ++r) {
                const double w = beta * change[j].v[r] * change[j].v[r];
                for (int k = 0; k < m; ++k) col[k] = columns[k][j].v[r];
                for (int a = 0; a < m; ++a) {
                    if (col[a] == 0.0) continue;
                    regGradient[a] += w * col[a] * lambda0[j].v[r];
                    for (int b = 0; b <= a; ++b) regHessian[static_cast<std::size_t>(a) * m + b] += w * col[a] * col[b];
                }
            }
        }
    }
    std::vector<D4> lambda;
    const auto objective = [&](const std::vector<double>& c, double penalty) {
        multipliers(c, lambda);
        double f = 0.0;
        for (int j = 2; j < n; ++j) {
            const double bendSize = std::sqrt(lambda[j].v[0] * lambda[j].v[0] + lambda[j].v[1] * lambda[j].v[1]) * change[j].v[0];
            f += 0.5 * beta * (bendSize * bendSize + std::pow(lambda[j].v[2] * change[j].v[2], 2) + std::pow(lambda[j].v[3] * change[j].v[3], 2));
            const double over = std::max(bendSize - limit[j].v[0], 0.0) / limit[j].v[0];
            const double twistOver = std::max(std::abs(lambda[j].v[3]) * change[j].v[3] - limit[j].v[3], 0.0) / limit[j].v[3];
            f += 0.5 * penalty * (over * over + twistOver * twistOver);
        }
        for (std::size_t p = 0; p < contacts.size(); ++p) {
            const double a = c[3 * p], t = std::sqrt(c[3 * p + 1] * c[3 * p + 1] + c[3 * p + 2] * c[3 * p + 2]);
            const double below = std::min(a, 0.0), outside = std::max(t - settings.staticFriction * std::max(a, 0.0), 0.0);
            f += 0.5 * penalty * (below * below + outside * outside) + 0.5 * 1.0e-12 * (a * a + t * t);
        }
        return f;
    };

    // Gauss-Newton over c with the exact Jacobians of every residual above (the multipliers are linear in c; the bounds'
    // and the cone's violations are linearized where they are violated), a back-tracking line search, and the penalty
    // raised in three stages so that the steps do not leap far outside the cone first.
    std::vector<double> c(static_cast<std::size_t>(m), 0.0), trial, gradient(static_cast<std::size_t>(m)), hessian;
    std::vector<double> jac(static_cast<std::size_t>(m));
    int iterations = 0;
    for (const double penalty : { 1.0e2, 1.0e4, static_cast<double>(settings.penalty) }) {
        double f = objective(c, penalty);
        for (int iteration = 0; iteration < settings.iterations && m > 0; ++iteration) {
            ++iterations;
            multipliers(c, lambda);
            hessian = regHessian;
            for (int a = 0; a < m; ++a) {
                double sum = regGradient[a];
                for (int b = 0; b < m; ++b) sum += regHessian[static_cast<std::size_t>(std::max(a, b)) * m + std::min(a, b)] * c[b];
                gradient[a] = sum;
            }
            const auto addResidual = [&](double value, double weight) {
                for (int a = 0; a < m; ++a) {
                    if (jac[a] == 0.0) continue;
                    gradient[a] += weight * jac[a] * value;
                    for (int b = 0; b <= a; ++b) hessian[static_cast<std::size_t>(a) * m + b] += weight * jac[a] * jac[b];
                }
            };
            for (int j = 2; j < n; ++j) {
                const double bendSize = std::sqrt(lambda[j].v[0] * lambda[j].v[0] + lambda[j].v[1] * lambda[j].v[1]);
                if (bendSize * change[j].v[0] > limit[j].v[0] && bendSize > 0.0) {
                    for (int k = 0; k < m; ++k)
                        jac[k] = (lambda[j].v[0] * columns[k][j].v[0] + lambda[j].v[1] * columns[k][j].v[1]) / bendSize * change[j].v[0] / limit[j].v[0];
                    addResidual((bendSize * change[j].v[0] - limit[j].v[0]) / limit[j].v[0], penalty);
                }
                const double twist = std::abs(lambda[j].v[3]) * change[j].v[3];
                if (twist > limit[j].v[3]) {
                    const double sign = lambda[j].v[3] > 0.0 ? 1.0 : -1.0;
                    for (int k = 0; k < m; ++k) jac[k] = sign * columns[k][j].v[3] * change[j].v[3] / limit[j].v[3];
                    addResidual((twist - limit[j].v[3]) / limit[j].v[3], penalty);
                }
            }
            for (std::size_t p = 0; p < contacts.size(); ++p) {
                const int base = static_cast<int>(3 * p);
                const double a = c[base], t1 = c[base + 1], t2 = c[base + 2], t = std::sqrt(t1 * t1 + t2 * t2);
                std::fill(jac.begin(), jac.end(), 0.0);
                if (a < 0.0) {
                    jac[base] = 1.0;
                    addResidual(a, penalty);
                    jac[base] = 0.0;
                }
                const double outside = t - settings.staticFriction * std::max(a, 0.0);
                if (outside > 0.0) {
                    jac[base] = a > 0.0 ? -settings.staticFriction : 0.0;
                    jac[base + 1] = t > 0.0 ? t1 / t : 0.0;
                    jac[base + 2] = t > 0.0 ? t2 / t : 0.0;
                    addResidual(outside, penalty);
                    jac[base] = jac[base + 1] = jac[base + 2] = 0.0;
                }
                for (int k = 0; k < 3; ++k) {
                    gradient[base + k] += 1.0e-12 * c[base + k];
                    hessian[static_cast<std::size_t>(base + k) * m + base + k] += 1.0e-12;
                }
            }
            for (int a = 0; a < m; ++a)
                for (int b = a + 1; b < m; ++b) hessian[static_cast<std::size_t>(a) * m + b] = hessian[static_cast<std::size_t>(b) * m + a];
            std::vector<double> step(gradient);
            for (double& v : step) v = -v;
            if (!CholeskySolve(hessian, step, m)) break;
            double t = 1.0, next = f;
            bool accepted = false;
            for (int tries = 0; tries < 20; ++tries) {
                trial = c;
                for (int k = 0; k < m; ++k) trial[k] += t * step[k];
                next = objective(trial, penalty);
                if (next < f || (next <= f && tries == 0)) {
                    accepted = true;
                    break;
                }
                t *= 0.5;
            }
            if (!accepted) break;
            double largest = 0.0;
            for (int k = 0; k < m; ++k) largest = std::max(largest, std::abs(trial[k] - c[k]));
            const double drop = f - next;
            c.swap(trial);
            f = next;
            if (largest < 1.0e-9 || drop <= 1.0e-12 * f) break;
        }
    }
    stats.iterations = iterations;

    // The reactions put inside the cone (the penalty leaves them a little outside), the multipliers that balance them
    // exactly, then each held to its bound as the runtime holds it: what that leaves unbalanced is the residual.
    for (std::size_t p = 0; p < contacts.size(); ++p) {
        double& a = c[3 * p];
        a = std::max(a, 0.0);
        const double t = std::sqrt(c[3 * p + 1] * c[3 * p + 1] + c[3 * p + 2] * c[3 * p + 2]);
        if (t > settings.staticFriction * a && t > 0.0) {
            c[3 * p + 1] *= settings.staticFriction * a / t;
            c[3 * p + 2] *= settings.staticFriction * a / t;
        }
    }
    multipliers(c, lambda);
    std::vector<D4> held = lambda;
    std::vector<D3> loaded = load;
    double bendSum = 0.0, walkSum = 0.0, carried = 0.0;
    stats.boundFactor.assign(static_cast<std::size_t>(n), 1.0f);
    for (int j = 2; j < n; ++j) {
        const double bendSize = std::sqrt(lambda[j].v[0] * lambda[j].v[0] + lambda[j].v[1] * lambda[j].v[1]);
        const double need = std::max(bendSize * change[j].v[0] / limit[j].v[0], std::abs(lambda[j].v[3]) * change[j].v[3] / limit[j].v[3]);
        stats.boundFactor[j] = need > 1.0 ? static_cast<float>(need * 1.02) : 1.0f;
        bendSum += bendSize;
        walkSum += std::sqrt(lambda0[j].v[0] * lambda0[j].v[0] + lambda0[j].v[1] * lambda0[j].v[1]);
        const double shift = bendSize * change[j].v[0];
        stats.largestShift = std::max(stats.largestShift, static_cast<float>(shift));
        stats.largestTwist = std::max(stats.largestTwist, static_cast<float>(std::abs(lambda[j].v[3]) * change[j].v[3]));
        if (shift > limit[j].v[0] * (1.0 + 1.0e-3)) {
            ++stats.boundsActive;
            held[j].v[0] *= limit[j].v[0] / shift;
            held[j].v[1] *= limit[j].v[0] / shift;
        }
        if (std::abs(lambda[j].v[3]) * change[j].v[3] > limit[j].v[3] * (1.0 + 1.0e-3)) {
            ++stats.boundsActive;
            held[j].v[3] = (lambda[j].v[3] > 0.0 ? 1.0 : -1.0) * limit[j].v[3] / change[j].v[3];
        }
    }
    for (std::size_t p = 0; p < contacts.size(); ++p) {
        const Contact& ct = contacts[p];
        const D3 reaction = ct.n * c[3 * p] + ct.e1 * c[3 * p + 1] + ct.e2 * c[3 * p + 2];
        loaded[ct.point] = loaded[ct.point] + reaction;
        carried -= DotD(reaction, down);
    }
    double force = 0.0, torque = 0.0;
    Residual(rows, loaded, held, force, torque);
    stats.forceResidual = static_cast<float>(force * g);
    stats.torqueResidual = static_cast<float>(torque);
    stats.prestressShare = walkSum > 0.0 ? static_cast<float>(bendSum / walkSum) : 0.0f;
    stats.contactShare = static_cast<float>(carried / std::max(n - 2, 1));

    // The rest state: the multipliers as the walk's RodRest has them (per unit gravity: bend as a groom-space vector, the
    // segment's tension, the joint's twist), unclamped (the runtime holds them to the same bounds).
    rest.bend.assign(static_cast<std::size_t>(n), Float3{});
    rest.tensions.assign(static_cast<std::size_t>(n), 0.0f);
    rest.twists.assign(static_cast<std::size_t>(n), 0.0f);
    for (int j = 2; j < n; ++j) {
        const D3 bend = rows[j].own[0] * lambda[j].v[0] + rows[j].own[1] * lambda[j].v[1];
        rest.bend[j] = Float3{ static_cast<float>(bend.x * g), static_cast<float>(bend.y * g), static_cast<float>(bend.z * g) };
        rest.tensions[j] = static_cast<float>(-lambda[j].v[2] * g);
        rest.twists[j] = static_cast<float>(lambda[j].v[3] * rows[j].length * g);
    }
    return true;
}

// -----------------------------------------------------------------------------------------------------------------
// The stability check.

namespace {

    struct Trial {
        float releaseDrift = 0.0f, perturbedDrift = 0.0f, releaseSpeed = 0.0f, endSpeed = 0.0f;
        std::vector<float> bendChange; // by point: how far its joint's bend moved from the groomed shape (radians-ish)
        bool Stable(const RodStabilitySettings& s) const
        {
            return std::isfinite(perturbedDrift) && releaseDrift <= s.driftTolerance && perturbedDrift <= s.driftTolerance &&
                releaseSpeed <= s.speedTolerance && endSpeed <= s.speedTolerance;
        }
        float Score() const { return std::isfinite(perturbedDrift) ? std::max(releaseDrift, perturbedDrift) + 0.05f * std::max(releaseSpeed, endSpeed) : 1e30f; }
    };

    float Drift(const rodcpu::Strand& strand)
    {
        float worst = 0.0f;
        for (std::size_t j = 2; j < strand.x.size(); ++j) worst = std::max(worst, Length(strand.x[j] - strand.rest[j]));
        return std::isfinite(worst) ? worst : std::numeric_limits<float>::infinity();
    }

    float Fastest(const rodcpu::Strand& strand, float h)
    {
        float fastest = 0.0f;
        for (std::size_t j = 2; j < strand.x.size(); ++j) fastest = std::max(fastest, Length(strand.x[j] - strand.previous[j]) / h);
        return fastest;
    }

    Trial RunTrial(const rodcpu::Strand& start, const rodcpu::RodSettings& s, const RodStabilitySettings& settings)
    {
        Trial trial;
        rodcpu::Strand strand = start;
        const float h = s.substepSeconds;
        const int release = std::max(1, static_cast<int>(std::lround(settings.releaseSeconds / h)));
        const int perturb = std::max(1, static_cast<int>(std::lround(settings.perturbSeconds / h)));
        const int tail = std::max(1, static_cast<int>(std::lround(0.05f / h)));
        for (int k = 0; k < release; ++k) {
            rodcpu::Substep(strand, s, Float3{});
            if (k >= release - tail) trial.releaseSpeed = std::max(trial.releaseSpeed, Fastest(strand, h));
        }
        trial.releaseDrift = Drift(strand);
        // The kick: across the strand's chord, horizontal where it can be, growing from root to tip.
        const std::size_t n = strand.x.size();
        const Float3 chord = strand.x[n - 1] - strand.x[0];
        Float3 side = Cross(chord, Float3{ 0.0f, 1.0f, 0.0f });
        if (Dot(side, side) < 1.0e-12f) side = Cross(chord, Float3{ 1.0f, 0.0f, 0.0f });
        side = HairSfNormalize(side, Float3{ 1.0f, 0.0f, 0.0f });
        for (std::size_t j = 2; j < n; ++j) {
            const float share = static_cast<float>(j) / static_cast<float>(n - 1);
            strand.previous[j] = strand.x[j] - side * (settings.kick * share * h);
        }
        for (int k = 0; k < perturb; ++k) {
            rodcpu::Substep(strand, s, Float3{});
            if (k >= perturb - tail) trial.endSpeed = std::max(trial.endSpeed, Fastest(strand, h));
        }
        trial.perturbedDrift = Drift(strand);
        if (!std::isfinite(trial.endSpeed)) trial.endSpeed = std::numeric_limits<float>::infinity();
        // How far each joint's bend went: the change of the difference of neighbouring segment directions.
        trial.bendChange.assign(n, 0.0f);
        for (std::size_t j = 2; j < n; ++j) {
            const Float3 d0 = HairSfNormalize(strand.x[j - 1] - strand.x[j - 2], Float3{ 0, 1, 0 });
            const Float3 d1 = HairSfNormalize(strand.x[j] - strand.x[j - 1], Float3{ 0, 1, 0 });
            const Float3 r0 = HairSfNormalize(strand.rest[j - 1] - strand.rest[j - 2], Float3{ 0, 1, 0 });
            const Float3 r1 = HairSfNormalize(strand.rest[j] - strand.rest[j - 1], Float3{ 0, 1, 0 });
            const float change = Length((d1 - d0) - (r1 - r0));
            trial.bendChange[j] = std::isfinite(change) ? change : 0.0f;
        }
        return trial;
    }

} // namespace

RodStabilityResult RodStabilityCheck(std::span<const Float3> points, const RodRest& rest, Float3 fallback, std::span<const RodCollider> colliders,
    const RodStabilitySettings& settings, std::vector<float>& stiffness)
{
    RodStabilityResult result;
    const std::size_t n = points.size();
    // Starts from the factors given (the inverse's, stiffenToBounds), 1 where none are.
    if (stiffness.size() != n) stiffness.assign(n, 1.0f);
    if (n < 3u) {
        result.stable = true;
        return result;
    }
    const float mpu = settings.metresPerUnit;
    rodcpu::Strand strand;
    for (const Float3& p : points) strand.rest.push_back(p * mpu);
    strand.rod = rest;
    for (float& twist : strand.rod.twists) twist *= mpu; // hairRod.hlsli: rest.twist * p.scale
    strand.normal = fallback;
    strand.x = strand.previous = strand.rigid = strand.rest;
    strand.frames.assign(n - 1, HairQuatIdentity());
    rodcpu::ResetFrames(strand);
    strand.reaction.assign(n, 0.0f);

    rodcpu::RodSettings s;
    const RodCompliances compliances = RodCompliancesOf(settings.material);
    s.substepSeconds = settings.substepSeconds;
    s.bendCompliance = compliances.bendCompliance;
    s.twistRatio = compliances.twistRatio;
    s.shapeCompliance = 0.0f;
    s.damping = settings.material.drag;
    s.staticFriction = settings.material.staticFriction;
    s.kineticFriction = settings.material.kineticFriction;
    s.head = false;
    s.neck = false;
    s.body = false;
    s.margin = settings.margin;
    s.stickInSolve = settings.stick;
    for (const RodCollider& c : colliders) {
        if (!c.field) s.extra.push_back({ c.a * mpu, c.b * mpu, c.radius * mpu, false }); // (a mesh field is the inverse's only)
    }

    std::vector<float> factors(stiffness), best = factors;
    for (float& f : factors) f = std::max(f, 1.0f);
    best = factors;
    strand.stiffness = factors;
    Trial bestTrial = RunTrial(strand, s, settings);
    Trial trial = bestTrial;
    for (int round = 0; round < settings.rounds && !trial.Stable(settings); ++round) {
        // Hsu et al. 2023's remedy where the rest state does not hold: stiffen where the strand gave, the joints that bent
        // most (at least half the worst one's change), by a factor of two a round, up to maxFactor.
        float worst = 0.0f;
        for (std::size_t j = 2; j < n; ++j) worst = std::max(worst, trial.bendChange[j]);
        if (worst <= 0.0f) break;
        bool changed = false;
        for (std::size_t j = 2; j < n; ++j) {
            if (trial.bendChange[j] >= 0.5f * worst && factors[j] < settings.maxFactor) {
                factors[j] = std::min(factors[j] * 2.0f, settings.maxFactor);
                changed = true;
            }
        }
        if (!changed) break;
        strand.stiffness = factors;
        trial = RunTrial(strand, s, settings);
        result.rounds = round + 1;
        if (trial.Score() < bestTrial.Score()) {
            bestTrial = trial;
            best = factors;
        }
    }
    if (trial.Stable(settings)) {
        bestTrial = trial;
        best = factors;
    }
    stiffness = best;
    result.releaseDrift = bestTrial.releaseDrift;
    result.perturbedDrift = bestTrial.perturbedDrift;
    result.endSpeed = std::max(bestTrial.releaseSpeed, bestTrial.endSpeed);
    result.stable = bestTrial.Stable(settings);
    for (std::size_t j = 2; j < n; ++j) {
        result.largestFactor = std::max(result.largestFactor, best[j]);
        result.stiffenedRows += best[j] > 1.0f ? 1 : 0;
    }
    return result;
}

} // namespace br::hair
