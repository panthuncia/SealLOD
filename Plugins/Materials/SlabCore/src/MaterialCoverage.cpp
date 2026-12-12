#include "SlabCore/MaterialCoverage.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <map>
#include <optional>
#include <set>
#include <thread>

#include "SlabCore/MaterialNodeDefs.h"
#include "SlabCore/MaterialReference.h"

namespace slab::mg {

	namespace {

		// The UV set a declaration is, as the compiler's coverage classifier finds it (MaterialCompiler.cpp TexcoordSet), or -1.
		int32_t UvSetOf(const ExternalDecl& decl, const Binding* binding) {
			const auto parse = [](const std::string& name) -> int32_t {
				if (name.size() >= 3 && name.rfind("uv", 0) == 0 && std::all_of(name.begin() + 2, name.end(), [](char c) { return c >= '0' && c <= '9'; })) {
					return std::atoi(name.c_str() + 2);
				}
				return -1;
			};
			if (const int32_t set = parse(decl.name); set >= 0) {
				return set;
			}
			if (binding && binding->provider && binding->provider->shape == ProviderShape::Host && binding->provider->type.base == BaseType::Vector2 &&
				(binding->provider->requirements.bits & kRequireTexcoord) && binding->provider->slotClass == SlotClass::None) {
				const std::vector<std::string>& streams = binding->provider->requirements.streams;
				if (streams.empty()) {
					return 0;
				}
				return streams.size() == 1 ? parse(streams[0]) : -1;
			}
			return -1;
		}

		struct Sample {
			double value = 1.0;
			std::vector<TextureQuery> queries;
		};

		// Evaluates the coverage port. Every UV set reads `uv` (D3D) except `only`, when set, which reads `uv` while the others
		// read `still`. Texels are 1 except the probes, by file.
		class Prober {
		public:
			Prober(const MaterialGraph& graph, const LinkResult& link, Port coverage, std::optional<double> constant)
				: m_graph(graph), m_link(link), m_coverage(coverage), m_constant(constant) {
				for (uint32_t d = 0; d < graph.externals.size(); ++d) {
					const int32_t set = UvSetOf(graph.externals[d], d < link.bindings.size() ? &link.bindings[d] : nullptr);
					if (set >= 0 && graph.externals[d].type.base == BaseType::Vector2) {
						m_uvDecls.emplace_back(graph.externals[d].name, set);
					}
				}
			}

			const std::vector<std::pair<std::string, int32_t>>& UvDecls() const { return m_uvDecls; }

			// The coverage at `uv` (D3D) on UV set `set` (every other set at `still`), with the caller's texels. With no coverage
			// port and no constant, the material's root coverage (EvaluateMaterial).
			double At(std::array<double, 2> uv, const TexelFixture& texels, int32_t set, std::array<double, 2> still = { 0.5, 0.5 }) const {
				if (m_constant) {
					return *m_constant;
				}
				ReferenceInputs inputs;
				for (const auto& [name, s] : m_uvDecls) {
					const std::array<double, 2> d3d = s == set ? uv : still;
					inputs.sample.values[name] = Value::Vector2(d3d[0], 1.0 - d3d[1]);
				}
				inputs.texels = texels;
				MaterialReference reference(m_graph, m_link, std::move(inputs));
				if (!m_coverage.Valid()) {
					return reference.EvaluateMaterial().coverage;
				}
				return reference.Evaluate(m_coverage, Slice::Coverage).f[0];
			}

			Sample Run(std::array<double, 2> uv, const std::map<std::string, std::array<double, 4>>& probes, int32_t only = -1,
				std::array<double, 2> still = { 0.5, 0.5 }) const {
				Sample s;
				if (m_constant) {
					s.value = *m_constant;
					return s;
				}
				ReferenceInputs inputs;
				for (const auto& [name, set] : m_uvDecls) {
					const std::array<double, 2> d3d = (only < 0 || set == only) ? uv : still;
					// The texcoord provider returns (u, 1 - v) (language reference §1.2).
					inputs.sample.values[name] = Value::Vector2(d3d[0], 1.0 - d3d[1]);
				}
				std::vector<TextureQuery>* log = &s.queries;
				inputs.texels = [&probes, log](const TextureQuery& query) -> std::optional<std::array<double, 4>> {
					log->push_back(query);
					const auto found = probes.find(query.file);
					if (found != probes.end()) {
						return found->second;
					}
					return std::array<double, 4>{ 1.0, 1.0, 1.0, 1.0 };
				};
				MaterialReference reference(m_graph, m_link, std::move(inputs));
				const Value v = reference.Evaluate(m_coverage, Slice::Coverage);
				s.value = v.f[0];
				return s;
			}

		private:
			const MaterialGraph& m_graph;
			const LinkResult& m_link;
			Port m_coverage;
			std::optional<double> m_constant;
			std::vector<std::pair<std::string, int32_t>> m_uvDecls;
		};

		bool Near(double a, double b, double tolerance = 1e-6) { return std::abs(a - b) <= tolerance * std::max({ 1.0, std::abs(a), std::abs(b) }); }

		// The coverage expression: the coverage output, else a root Weight's weight, else the surface's root coverage (a constant
		// at the default inputs when `rootConstant`, else no port: Prober evaluates the material). And the cutoff.
		struct CoverageExpression {
			Port coverage;
			std::optional<double> constant;
			double cutoff = 0.5;
		};

		CoverageExpression FindCoverageExpression(const MaterialGraph& g, const LinkResult& link, bool rootConstant) {
			CoverageExpression e;
			const MaterialOutputs& o = g.outputs;
			if (o.coverage.Valid()) {
				e.coverage = o.coverage;
			} else if (o.surface.Valid() && g.body.nodes[o.surface.node].cls == NodeClass::Weight) {
				const NodeDef& def = GetNodeDef(g.body.nodes[o.surface.node].def);
				const Input& weight = g.InputsOf(g.body, o.surface.node)[def.InputIndex("weight")];
				if (weight.source == InputSource::Connection) {
					e.coverage = weight.port;
				} else {
					e.constant = g.literals[weight.literal].f[0];
				}
			} else if (rootConstant) {
				ReferenceInputs inputs;
				MaterialReference reference(g, link, std::move(inputs));
				e.constant = reference.EvaluateMaterial().coverage;
			}
			if (o.alphaCutoff.Valid()) {
				ReferenceInputs inputs;
				MaterialReference reference(g, link, std::move(inputs));
				e.cutoff = reference.Evaluate(o.alphaCutoff, Slice::Coverage).f[0];
			}
			return e;
		}

	} // namespace

	CoverageRow DeriveCoverageRow(const Program& program, const Instance& instance, const ProviderRegistry& registry) {
		CoverageRow row;
		row.cls = program.coverage.cls;
		if (program.alphaMode == AlphaMode::Opaque || program.coverage.cls == CoverageClass::Opaque) {
			return row;
		}
		row.test = true;
		const MaterialGraph g = InstantiateProgram(program, instance);
		const LinkResult link = Link(g, registry);
		const auto notExact = [&](std::string reason) {
			if (row.exact) {
				row.exact = false;
				row.reason = std::move(reason);
			}
		};
		if (program.coverage.cls != CoverageClass::Canonical) {
			notExact(std::string("coverage class ") + CoverageClassName(program.coverage.cls) + ": " + program.coverage.reason);
		}

		const CoverageExpression e = FindCoverageExpression(g, link, true);
		const Port coverage = e.coverage;
		const std::optional<double> constant = e.constant;
		row.cutoff = e.cutoff;

		const Prober prober(g, link, coverage, constant);
		const std::array<double, 2> base{ 0.3125, 0.4375 };
		const Sample first = prober.Run(base, {});
		row.factor = first.value;

		// The files the coverage reads, in sample order, and their roles.
		std::vector<std::string> files;
		for (const TextureQuery& q : first.queries) {
			if (std::find(files.begin(), files.end(), q.file) == files.end()) {
				files.push_back(q.file);
			}
		}
		if (files.size() > kMaxCoverageReads) {
			notExact(std::to_string(files.size()) + " textures");
			files.resize(kMaxCoverageReads);
		}
		for (const std::string& file : files) {
			CoverageRead read;
			for (uint32_t r = 0; r < instance.bindings.size(); ++r) {
				if (instance.bindings[r].file == file) {
					read.role = r;
					break;
				}
			}
			if (read.role == kInvalid) {
				notExact("a texture with no role (" + file + ")");
				continue;
			}
			// The channel: the one whose probe value moves the coverage. A linear read halves it.
			int32_t found = -1;
			bool linear = false;
			for (uint32_t c = 0; c < 4u; ++c) {
				std::array<double, 4> texel{ 1.0, 1.0, 1.0, 1.0 };
				texel[c] = 0.5;
				const double v = prober.Run(base, { { file, texel } }).value;
				if (Near(v, row.factor)) {
					continue;
				}
				if (found >= 0) {
					notExact("reads several channels of " + file);
					break;
				}
				found = static_cast<int32_t>(c);
				linear = Near(v, 0.5 * row.factor);
			}
			if (found < 0) {
				if (row.factor != 0.0) {
					notExact("no channel of " + file + " moves the coverage");
				}
				found = 3;
			} else if (!linear) {
				notExact("a channel of " + file + " is not read linearly");
			}
			read.channel = static_cast<uint32_t>(found);
			row.reads.push_back(read);
		}

		// The transform: where a read's sample lands as one UV set moves (small steps, so address modes do not wrap).
		if (!files.empty()) {
			const auto landing = [&](const Sample& s) -> std::optional<std::array<double, 2>> {
				for (const TextureQuery& q : s.queries) {
					if (q.file == files[0]) {
						return q.uv;
					}
				}
				return std::nullopt;
			};
			constexpr double h = 1.0 / 1024.0;
			int32_t set = -1;
			for (const auto& [name, uvSet] : prober.UvDecls()) {
				const auto a = landing(prober.Run(base, {}, uvSet));
				const auto b = landing(prober.Run({ base[0] + h, base[1] }, {}, uvSet));
				const auto c = landing(prober.Run({ base[0], base[1] + h }, {}, uvSet));
				if (!a || !b || !c) {
					continue;
				}
				if (Near((*b)[0], (*a)[0]) && Near((*b)[1], (*a)[1]) && Near((*c)[0], (*a)[0]) && Near((*c)[1], (*a)[1])) {
					continue;
				}
				if (set >= 0 && set != uvSet) {
					notExact("reads two UV sets");
					break;
				}
				set = uvSet;
				const double m00 = ((*b)[0] - (*a)[0]) / h, m10 = ((*b)[1] - (*a)[1]) / h;
				const double m01 = ((*c)[0] - (*a)[0]) / h, m11 = ((*c)[1] - (*a)[1]) / h;
				row.transform = { m00, m01, (*a)[0] - m00 * base[0] - m01 * base[1], m10, m11, (*a)[1] - m10 * base[0] - m11 * base[1] };
			}
			if (set < 0) {
				notExact("the samples do not follow a UV set");
			} else {
				row.uvSet = static_cast<uint32_t>(set);
			}
		}

		// The check: other coordinates and texels, every read probed at once, against the row.
		if (row.exact) {
			const std::array<std::array<double, 2>, 3> points{ { { 0.71, 0.13 }, { 0.05, 0.93 }, { 0.47, 0.52 } } };
			const std::array<double, 3> values{ 0.25, 0.8, 0.6 };
			for (size_t p = 0; p < points.size() && row.exact; ++p) {
				std::map<std::string, std::array<double, 4>> probes;
				for (size_t f = 0; f < files.size(); ++f) {
					std::array<double, 4> texel{ 1.0, 1.0, 1.0, 1.0 };
					texel[row.reads[f].channel] = values[(p + f) % values.size()];
					probes[files[f]] = texel;
				}
				const Sample s = prober.Run(points[p], probes);
				const double expected = EvaluateCoverageRow(row, points[p], [&](uint32_t role, std::array<double, 2>) {
					for (size_t f = 0; f < files.size(); ++f) {
						if (row.reads[f].role == role) {
							return probes[files[f]];
						}
					}
					return std::array<double, 4>{ 1.0, 1.0, 1.0, 1.0 };
				});
				if (!Near(s.value, expected, 1e-5)) {
					notExact("the row does not reproduce the coverage");
				}
				// The samples land where the row's transform puts them.
				for (const TextureQuery& q : s.queries) {
					if (q.file != files[0]) {
						continue;
					}
					const double u = row.transform[0] * points[p][0] + row.transform[1] * points[p][1] + row.transform[2];
					const double v = row.transform[3] * points[p][0] + row.transform[4] * points[p][1] + row.transform[5];
					const double du = q.uv[0] - u, dv = q.uv[1] - v;
					// A periodic address mode may wrap the landing by whole texture repeats.
					if (!Near(du, std::round(du), 1e-5) || !Near(dv, std::round(dv), 1e-5)) {
						notExact("the samples do not land where one affine transform puts them");
					}
					break;
				}
			}
		}
		return row;
	}

	double EvaluateCoverageRow(const CoverageRow& row, std::array<double, 2> uv,
		const std::function<std::array<double, 4>(uint32_t role, std::array<double, 2> uv)>& texel) {
		if (!row.test) {
			return 1.0;
		}
		const std::array<double, 2> t{ row.transform[0] * uv[0] + row.transform[1] * uv[1] + row.transform[2],
			row.transform[3] * uv[0] + row.transform[4] * uv[1] + row.transform[5] };
		double c = row.factor;
		for (const CoverageRead& read : row.reads) {
			c *= texel(read.role, t)[read.channel];
		}
		return c;
	}

	CoverageMask BakeCoverageMask(const Program& program, const Instance& instance, const ProviderRegistry& registry, const TexelFixture& texels,
		const CoverageMaskOptions& options) {
		CoverageMask mask;
		const auto refuse = [&](std::string reason) {
			mask.reason = std::move(reason);
			return mask;
		};
		if (program.alphaMode == AlphaMode::Opaque || program.coverage.cls == CoverageClass::Opaque) {
			return refuse("the material is opaque");
		}
		if (program.coverage.cls == CoverageClass::Programmable) {
			return refuse(std::string("coverage class programmable: ") + program.coverage.reason);
		}
		if (options.width == 0u || options.height == 0u) {
			return refuse("an empty mask");
		}
		const MaterialGraph g = InstantiateProgram(program, instance);
		const LinkResult link = Link(g, registry);
		const CoverageExpression e = FindCoverageExpression(g, link, false);
		if (e.constant) {
			return refuse("a constant coverage (class 1 without a read)");
		}
		const Prober prober(g, link, e.coverage, std::nullopt);

		// The UV set: the one whose motion alone moves the coverage, probed at points off the texel grid.
		const std::array<std::array<double, 2>, 6> points{ { { 0.3125, 0.4375 }, { 0.71, 0.13 }, { 0.05, 0.93 }, { 0.47, 0.52 }, { 0.88, 0.66 }, { 0.19, 0.27 } } };
		int32_t set = -1;
		std::set<int32_t> sets;
		for (const auto& decl : prober.UvDecls()) {
			sets.insert(decl.second);
		}
		for (const int32_t s : sets) {
			bool moves = false;
			const double first = prober.At(points[0], texels, s);
			for (size_t p = 1; p < points.size() && !moves; ++p) {
				moves = !Near(prober.At(points[p], texels, s), first, 1e-9);
			}
			if (!moves) {
				continue;
			}
			if (set >= 0) {
				return refuse("reads two UV sets (" + std::to_string(set) + " and " + std::to_string(s) + ")");
			}
			set = s;
		}
		if (set < 0) {
			return refuse("the coverage follows no UV set");
		}

		// Periodic in the unit square: one period on, the same value.
		mask.wrap = true;
		for (const auto& p : points) {
			const double v = prober.At(p, texels, set);
			if (!Near(prober.At({ p[0] + 1.0, p[1] }, texels, set), v, 1e-9) || !Near(prober.At({ p[0], p[1] + 1.0 }, texels, set), v, 1e-9) ||
				!Near(prober.At({ p[0] - 1.0, p[1] - 1.0 }, texels, set), v, 1e-9)) {
				mask.wrap = false;
				break;
			}
		}

		mask.width = options.width;
		mask.height = options.height;
		mask.texels.assign(static_cast<size_t>(mask.width) * mask.height, 0u);
		const uint32_t hardware = std::max(1u, std::thread::hardware_concurrency());
		const uint32_t threads = std::min(options.threads != 0u ? options.threads : hardware, mask.height);
		std::atomic<uint32_t> nextRow{ 0u };
		const auto work = [&] {
			for (uint32_t y = nextRow.fetch_add(1u); y < mask.height; y = nextRow.fetch_add(1u)) {
				for (uint32_t x = 0; x < mask.width; ++x) {
					const double c = prober.At({ (x + 0.5) / mask.width, (y + 0.5) / mask.height }, texels, set);
					mask.texels[static_cast<size_t>(y) * mask.width + x] = static_cast<uint8_t>(std::lround(std::clamp(c, 0.0, 1.0) * 255.0));
				}
			}
		};
		std::vector<std::thread> pool;
		for (uint32_t t = 1; t < threads; ++t) {
			pool.emplace_back(work);
		}
		work();
		for (std::thread& t : pool) {
			t.join();
		}

		mask.ok = true;
		CoverageRow& row = mask.row;
		row.test = true;
		row.cls = CoverageClass::Canonical;
		row.cutoff = e.cutoff;
		row.factor = 1.0;
		row.uvSet = static_cast<uint32_t>(set);
		row.reads.push_back({ kCoverageMaskRole, 0u });
		if (!mask.wrap) {
			row.exact = false;
			row.reason = "the coverage is not periodic in the unit square: the mask holds it there and clamps outside";
		}
		return mask;
	}

	double SampleCoverageMask(const CoverageMask& mask, std::array<double, 2> uv) {
		if (!mask.ok || mask.texels.empty()) {
			return 1.0;
		}
		const auto texel = [&](int64_t x, int64_t y) {
			const int64_t w = mask.width, h = mask.height;
			if (mask.wrap) {
				x = ((x % w) + w) % w;
				y = ((y % h) + h) % h;
			} else {
				x = std::clamp<int64_t>(x, 0, w - 1);
				y = std::clamp<int64_t>(y, 0, h - 1);
			}
			return mask.texels[static_cast<size_t>(y * w + x)] / 255.0;
		};
		const double fx = uv[0] * mask.width - 0.5, fy = uv[1] * mask.height - 0.5;
		const double x0 = std::floor(fx), y0 = std::floor(fy);
		const double ax = fx - x0, ay = fy - y0;
		const int64_t ix = static_cast<int64_t>(x0), iy = static_cast<int64_t>(y0);
		return (1.0 - ay) * ((1.0 - ax) * texel(ix, iy) + ax * texel(ix + 1, iy)) + ay * ((1.0 - ax) * texel(ix, iy + 1) + ax * texel(ix + 1, iy + 1));
	}

} // namespace slab::mg
