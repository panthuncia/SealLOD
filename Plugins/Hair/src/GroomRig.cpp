#include "Hair/GroomRig.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <sstream>
#include <stdexcept>

namespace br::hair {

namespace {

    using Json = nlohmann::json;

    Float3 ReadPoint(const Json& value, const char* what)
    {
        if (!value.is_array() || value.size() != 3u) throw std::runtime_error(std::string(what) + " must be [x, y, z]");
        return { value[0].get<float>(), value[1].get<float>(), value[2].get<float>() };
    }

    Float3 ReadPoint(const Json& object, const char* name, Float3 fallback)
    {
        const auto found = object.find(name);
        return found == object.end() ? fallback : ReadPoint(*found, name);
    }

    // Where a strand passes a ring: the arc length of its first crossing of the ring's plane within `radius` of the centre
    // (any crossing when `radius` is below 0), or -1.
    float CrossingArc(const GroomSource& source, std::uint32_t strand, Float3 center, Float3 axis, float radius)
    {
        const std::uint32_t begin = source.StrandPointOffset(strand), count = source.StrandPointCount(strand);
        float arc = 0.0f;
        for (std::uint32_t i = 1; i < count; ++i) {
            const Float3 a = source.positions[begin + i - 1u], b = source.positions[begin + i];
            const float l = Length(b - a);
            const float da = Dot(a - center, axis), db = Dot(b - center, axis);
            if ((da <= 0.0f) != (db <= 0.0f)) {
                const float t = da / (da - db);
                const Float3 p = Lerp(a, b, t);
                const Float3 inPlane = (p - center) - axis * Dot(p - center, axis);
                if (radius < 0.0f || Length(inPlane) <= radius) return arc + l * t;
            }
            arc += l;
        }
        return -1.0f;
    }

    // The arc length of a strand's point nearest `target`.
    float NearestArc(const GroomSource& source, std::uint32_t strand, Float3 target)
    {
        const std::uint32_t begin = source.StrandPointOffset(strand), count = source.StrandPointCount(strand);
        float arc = 0.0f, best = Length(source.positions[begin] - target), bestArc = 0.0f;
        for (std::uint32_t i = 1; i < count; ++i) {
            arc += Length(source.positions[begin + i] - source.positions[begin + i - 1u]);
            const float d = Length(source.positions[begin + i] - target);
            if (d < best) {
                best = d;
                bestArc = arc;
            }
        }
        return bestArc;
    }

    std::vector<std::uint32_t> ReadIndices(const Json& value, std::uint32_t strandCount, const char* what)
    {
        if (!value.is_array()) throw std::runtime_error(std::string(what) + " must be an array of strand indices");
        std::vector<std::uint32_t> indices;
        for (const Json& index : value) {
            const auto i = index.get<std::int64_t>();
            if (i < 0 || i >= strandCount) throw std::runtime_error(std::string(what) + " names a strand that does not exist");
            indices.push_back(static_cast<std::uint32_t>(i));
        }
        return indices;
    }

    void ApplyRig(const Json& rig, GroomSource& source)
    {
        if (!rig.is_object()) throw std::runtime_error("a rig must be a JSON object");
        const std::uint32_t strandCount = source.StrandCount();
        source.ties.clear();
        source.pins.clear();
        source.bundles.clear();
        source.strandTies.assign(strandCount, -1);
        source.strandTieArcLengths.assign(strandCount, 0.0f);
        source.strandBundles.clear();
        source.strandBundleArcLengths.clear();
        source.strandBundleOffsets.clear();
        if (const auto bundles = rig.find("bundles"); bundles != rig.end()) {
            source.strandBundles.assign(strandCount, -1);
            source.strandBundleArcLengths.assign(strandCount, 0.0f);
            source.strandBundleOffsets.assign(strandCount, Float2{});
            for (const Json& b : *bundles) {
                GroomBundle bundle;
                for (const Json& p : b.at("rod")) bundle.rod.push_back(ReadPoint(p, "a rod point"));
                bundle.radius = b.value("radius", bundle.radius);
                bundle.fibreCount = b.value("fibre_count", bundle.fibreCount);
                bundle.bondingExponent = b.value("bonding_exponent", bundle.bondingExponent);
                bundle.guideStrand = b.value("guide_strand", bundle.guideStrand);
                if (bundle.rod.size() < 3u) throw std::runtime_error("a bundle's rod needs three points");
                const auto id = static_cast<std::int32_t>(source.bundles.size());
                const Float3 root = bundle.rod[0];
                const Float3 along = Normalize(bundle.rod[1] - bundle.rod[0]);
                Float3 u, v;
                BuildTangentFrame(along, u, v);
                for (const std::uint32_t strand : ReadIndices(b.at("strands"), strandCount, "a bundle's strands")) {
                    source.strandBundles[strand] = id;
                    const float arc = NearestArc(source, strand, root);
                    source.strandBundleArcLengths[strand] = arc;
                    // The offset at the join, in the rod's root frame.
                    const std::uint32_t begin = source.StrandPointOffset(strand);
                    Float3 at = source.positions[begin];
                    float walked = 0.0f;
                    for (std::uint32_t i = 1; i < source.StrandPointCount(strand) && walked < arc; ++i) {
                        walked += Length(source.positions[begin + i] - source.positions[begin + i - 1u]);
                        at = source.positions[begin + i];
                    }
                    source.strandBundleOffsets[strand] = { Dot(at - root, u), Dot(at - root, v) };
                }
                source.bundles.push_back(std::move(bundle));
            }
        }
        if (const auto ties = rig.find("ties"); ties != rig.end()) {
            for (const Json& t : *ties) {
                GroomTie tie;
                tie.center = ReadPoint(t, "center", tie.center);
                tie.axis = Normalize(ReadPoint(t, "axis", tie.axis));
                tie.radius = t.value("radius", tie.radius);
                const std::string mode = t.value("mode", std::string("locked"));
                if (mode != "locked" && mode != "sliding") throw std::runtime_error("a tie's mode is locked or sliding");
                tie.mode = mode == "sliding" ? GroomTieMode::Sliding : GroomTieMode::Locked;
                const std::string attach = t.value("attach", std::string("transform"));
                if (attach != "transform" && attach != "free") throw std::runtime_error("a tie's attach is transform or free");
                tie.attach = attach == "free" ? GroomTieAttach::Free : GroomTieAttach::Transform;
                tie.staticFriction = t.value("static_friction", tie.staticFriction);
                tie.kineticFriction = t.value("kinetic_friction", tie.kineticFriction);
                tie.grip = t.value("grip", tie.grip);
                const auto id = static_cast<std::int32_t>(source.ties.size());
                if (const auto strands = t.find("strands"); strands != t.end()) {
                    if (strands->is_string()) {
                        if (strands->get<std::string>() != "through") throw std::runtime_error("a tie's strands are \"through\" or a list");
                        for (std::uint32_t strand = 0; strand < strandCount; ++strand) {
                            if (source.strandTies[strand] >= 0) continue;
                            const float arc = CrossingArc(source, strand, tie.center, tie.axis, tie.radius);
                            if (arc > 0.0f) {
                                source.strandTies[strand] = id;
                                source.strandTieArcLengths[strand] = arc;
                            }
                        }
                    } else {
                        for (const std::uint32_t strand : ReadIndices(*strands, strandCount, "a tie's strands")) {
                            float arc = CrossingArc(source, strand, tie.center, tie.axis, -1.0f);
                            if (!(arc > 0.0f)) arc = NearestArc(source, strand, tie.center);
                            source.strandTies[strand] = id;
                            source.strandTieArcLengths[strand] = std::max(arc, 1.0e-6f);
                        }
                    }
                }
                if (const auto members = t.find("bundles"); members != t.end()) {
                    for (const Json& m : *members) tie.bundles.push_back({ m.at("bundle").get<std::uint32_t>(), m.at("arc_length").get<float>() });
                }
                source.ties.push_back(std::move(tie));
            }
        }
        if (const auto pins = rig.find("pins"); pins != rig.end()) {
            for (const Json& p : *pins) source.pins.push_back(GroomPin{ p.value("tie", -1), p.value("from", 0.0f), p.value("to", -1.0f) });
        }
        if (std::none_of(source.strandTies.begin(), source.strandTies.end(), [](std::int32_t t) { return t >= 0; })) {
            source.strandTies.clear();
            source.strandTieArcLengths.clear();
        }
    }

} // namespace

bool ReadGroomRig(const std::string& json, GroomSource& source, std::string* error)
{
    try {
        ApplyRig(Json::parse(json), source);
    } catch (const std::exception& e) {
        if (error) *error = std::string("rig: ") + e.what();
        return false;
    }
    if (std::string problem = ValidateGroomSource(source); !problem.empty()) {
        if (error) *error = "rig: " + problem;
        return false;
    }
    return true;
}

bool LoadGroomRigFile(const std::filesystem::path& path, GroomSource& source, std::string* error)
{
    std::ifstream file(path);
    if (!file) {
        if (error) *error = path.string() + ": cannot open the rig";
        return false;
    }
    std::stringstream text;
    text << file.rdbuf();
    return ReadGroomRig(text.str(), source, error);
}

} // namespace br::hair
