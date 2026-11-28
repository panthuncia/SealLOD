#include "Hair/HairSagFree.h"

#include "Hair/HairSagFreeShared.h"

#include <algorithm>
#include <cmath>

namespace br::hair {

namespace {

    // Point j's bend constraint at the groomed shape (rigid pose = the groomed points, no shift).
    HairBendRow GroomedRow(std::span<const Float3> x, std::size_t j, Float3 fallback)
    {
        return HairMakeBendRow(x[j], x[j - 1], x[j - 2], x[j], x[j - 1], x[j - 2], Float3{}, fallback);
    }

} // namespace

bool SolveSagFreeRest(std::span<const Float3> points, Float3 gravity, Float3 fallback, SagFreeRest& rest)
{
    const std::size_t n = points.size();
    rest = {};
    if (n < 3u) return false;
    rest.bend.assign(n, {});
    rest.tensions.assign(n, 0.0f);
    std::vector<HairBendRow> rows(n);
    std::vector<float> lambda0(n, 0.0f), lambda1(n, 0.0f);
    for (std::size_t j = 2; j < n; ++j) rows[j] = GroomedRow(points, j, fallback);
    for (std::size_t j = n; j-- > 2;) {
        Float3 rhs = Float3{} - gravity;
        if (j + 1 < n) {
            rhs = rhs - rows[j + 1].parent0 * lambda0[j + 1] - rows[j + 1].parent1 * lambda1[j + 1];
            rhs = rhs - Normalize(points[j + 1] - points[j]) * rest.tensions[j + 1];
        }
        if (j + 2 < n) rhs = rhs - rows[j + 2].grand0 * lambda0[j + 2] - rows[j + 2].grand1 * lambda1[j + 2];
        const Float3 e = Normalize(points[j] - points[j - 1]);
        lambda0[j] = Dot(rows[j].point0, rhs);
        lambda1[j] = Dot(rows[j].point1, rhs);
        rest.tensions[j] = -Dot(e, rhs);
        rest.bend[j] = rows[j].point0 * lambda0[j] + rows[j].point1 * lambda1[j];
    }
    return true;
}

float SagFreeResidual(std::span<const Float3> points, Float3 gravity, Float3 fallback, const SagFreeRest& rest)
{
    const std::size_t n = points.size();
    std::vector<Float3> force(n, gravity);
    for (std::size_t j = 2; j < n; ++j) {
        const HairBendRow row = GroomedRow(points, j, fallback);
        // The multipliers in this row's basis, from the stored vector.
        const float l0 = Dot(row.point0, rest.bend[j]), l1 = Dot(row.point1, rest.bend[j]);
        force[j] = force[j] + row.point0 * l0 + row.point1 * l1;
        if (j - 1 >= 2) force[j - 1] = force[j - 1] + row.parent0 * l0 + row.parent1 * l1;
        if (j - 2 >= 2) force[j - 2] = force[j - 2] + row.grand0 * l0 + row.grand1 * l1;
        const Float3 e = Normalize(points[j] - points[j - 1]);
        force[j] = force[j] - e * rest.tensions[j];
        if (j - 1 >= 2) force[j - 1] = force[j - 1] + e * rest.tensions[j];
    }
    float largest = 0.0f;
    for (std::size_t j = 2; j < n; ++j) largest = std::max(largest, Length(force[j]));
    return largest;
}

void PackSagFreeRest(const SagFreeRest& rest, std::vector<HairGuideRest>& rows)
{
    for (std::size_t j = 0; j < rest.bend.size(); ++j) rows.push_back({ rest.bend[j], rest.tensions[j] });
}

SagFreeRest UnpackSagFreeRest(std::span<const HairGuideRest> rows)
{
    SagFreeRest rest;
    for (const HairGuideRest& row : rows) {
        rest.bend.push_back(row.bend);
        rest.tensions.push_back(row.tension);
    }
    return rest;
}

} // namespace br::hair
