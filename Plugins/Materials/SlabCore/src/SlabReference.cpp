#include "SlabCore/SlabReference.h"

#include <algorithm>
#include <bit>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <execution>
#include <filesystem>
#include <fstream>
#include <map>
#include <numeric>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <atomic>
#include <vector>

namespace slab {

	namespace {

		constexpr double kFonConstantA = 0.5 - 2.0 / (3.0 * kPi);
		constexpr double kFonConstantB = 2.0 / 3.0 - 28.0 / (15.0 * kPi);
		constexpr double kMinMu = 1.0e-4;

		// A function of mu on [0, 1], tabulated at nodes mu_i = (i / (n - 1))^2 so they crowd toward grazing, where the
		// albedo terms change fastest, and linearly interpolated.
		class MuTable {
		public:
			static constexpr uint32_t kNodes = 1025;

			template <typename Fn> explicit MuTable(Fn&& fn) : m_values(kNodes) {
				for (uint32_t i = 0; i < kNodes; ++i) {
					m_values[i] = fn(NodeMu(i));
				}
			}

			explicit MuTable(std::vector<double> values) : m_values(std::move(values)) {}

			static double NodeMu(uint32_t i) {
				const double s = double(i) / double(kNodes - 1);
				return (std::max)(s * s, kMinMu);
			}

			double Sample(double mu) const {
				const double t = std::sqrt(std::clamp(mu, 0.0, 1.0)) * double(kNodes - 1);
				const uint32_t i = (std::min)(static_cast<uint32_t>(t), kNodes - 2);
				// Interpolate in mu, not in t: the nodes are not uniform in mu.
				const double mu0 = NodeMu(i);
				const double mu1 = NodeMu(i + 1);
				const double w = std::clamp((mu - mu0) / (mu1 - mu0), 0.0, 1.0);
				return m_values[i] + (m_values[i + 1] - m_values[i]) * w;
			}

		private:
			std::vector<double> m_values;
		};

		// Fills values[i] = fn(i) on all cores: the tables' quadratures dominate every test that builds a reference.
		template <typename Fn> void ParallelFill(size_t count, Fn&& fn) {
			std::vector<uint32_t> indices(count);
			std::iota(indices.begin(), indices.end(), 0u);
			std::for_each(std::execution::par, indices.begin(), indices.end(), fn);
		}

		struct GgxTables {
			std::once_flag built;
			std::unique_ptr<MuTable> a;
			std::unique_ptr<MuTable> b;
		};

		struct FonTable {
			std::once_flag built;
			std::unique_ptr<MuTable> table;
		};

		// The map lock only finds the entry (std::map nodes do not move); each table is built once outside it, so threads
		// wanting different tables build them concurrently.
		std::mutex g_tableMutex;
		std::map<double, GgxTables> g_ggxTables;
		std::map<double, FonTable> g_fonTables;

		template <typename Entry> Entry& FindEntry(std::map<double, Entry>& map, double key) {
			std::lock_guard lock(g_tableMutex);
			return map[key];
		}

		// The tables' disk cache: a table is a pure function of its parameter, and a test builds hundreds of them (tens of
		// CPU-seconds each run). Directory: SetReferenceTableCacheProvider's order. A file is <kind>_<parameter bits>.bin,
		// kNodes x columns doubles. It is used only when a few nodes recomputed now equal the stored ones bit for bit, so a
		// change to the quadrature (or its build) rejects and rewrites the file.
		std::mutex g_cacheProviderMutex;
		std::function<std::filesystem::path()> g_cacheProvider;

		std::filesystem::path ReferenceCacheDirectory() {
			std::filesystem::path d;
			if (const char* env = std::getenv("SLAB_REFERENCE_CACHE")) {
				if (std::strcmp(env, "off") == 0) {
					return {};
				}
				d = env;
			} else {
				std::function<std::filesystem::path()> provider;
				{
					std::lock_guard lock(g_cacheProviderMutex);
					provider = g_cacheProvider;
				}
				if (provider) {
					d = provider();
					if (d.empty()) {
						return {};
					}
				} else {
					std::error_code ec;
					d = std::filesystem::temp_directory_path(ec) / "slab_reference_tables";
					if (ec) {
						return {};
					}
				}
			}
			std::error_code ec;
			std::filesystem::create_directories(d, ec);
			return ec ? std::filesystem::path() : d;
		}

		// values[i * columns + c] for node i: from the cache when its check nodes match, else node(i, row) on all cores.
		template <typename Node> std::vector<double> BuildTable(const char* kind, double parameter, uint32_t columns, Node&& node) {
			const size_t count = size_t(MuTable::kNodes) * columns;
			std::vector<double> values(count);
			const std::filesystem::path directory = ReferenceCacheDirectory();
			std::filesystem::path file;
			if (!directory.empty()) {
				char name[64];
				std::snprintf(name, sizeof(name), "%s_%016llx.bin", kind, static_cast<unsigned long long>(std::bit_cast<uint64_t>(parameter)));
				file = directory / name;
				std::ifstream in(file, std::ios::binary);
				if (in.read(reinterpret_cast<char*>(values.data()), std::streamsize(count * sizeof(double))) && in.peek() == EOF) {
					bool same = true;
					for (const uint32_t i : { 0u, 7u, MuTable::kNodes / 2u + 3u, MuTable::kNodes - 1u }) {
						std::vector<double> row(columns);
						node(i, row.data());
						same = same && std::memcmp(row.data(), values.data() + size_t(i) * columns, columns * sizeof(double)) == 0;
					}
					if (same) {
						return values;
					}
				}
			}
			ParallelFill(MuTable::kNodes, [&](uint32_t i) { node(i, values.data() + size_t(i) * columns); });
			if (!file.empty()) {
				// Written beside and renamed, so a parallel process never reads half a file.
				static std::atomic<uint32_t> serial{ 0 };
				std::filesystem::path temporary = file;
				temporary += "." + std::to_string(std::hash<std::thread::id>{}(std::this_thread::get_id())) + "." + std::to_string(serial++) + ".tmp";
				bool written = false;
				{
					std::ofstream out(temporary, std::ios::binary);
					written = static_cast<bool>(out.write(reinterpret_cast<const char*>(values.data()), std::streamsize(count * sizeof(double))));
				}
				std::error_code ec;
				if (written) {
					std::filesystem::rename(temporary, file, ec);
				}
				if (!written || ec) {
					std::filesystem::remove(temporary, ec);
				}
			}
			return values;
		}

		const GgxTables& GetGgxTables(double alpha) {
			GgxTables& tables = FindEntry(g_ggxTables, alpha);
			std::call_once(tables.built, [&] {
				// Quadrature once per node, split into the two outputs.
				const std::vector<double> ab = BuildTable("ggx", alpha, 2u, [&](uint32_t i, double* row) {
					const GgxAlbedoTerms terms = GgxDirectionalAlbedoTermsDirect(alpha, MuTable::NodeMu(i));
					row[0] = terms.a;
					row[1] = terms.b;
				});
				std::vector<double> a(MuTable::kNodes);
				std::vector<double> b(MuTable::kNodes);
				for (uint32_t i = 0; i < MuTable::kNodes; ++i) {
					a[i] = ab[2u * i];
					b[i] = ab[2u * i + 1u];
				}
				tables.a = std::make_unique<MuTable>(std::move(a));
				tables.b = std::make_unique<MuTable>(std::move(b));
			});
			return tables;
		}

		const MuTable& GetFonTable(double sigma) {
			FonTable& entry = FindEntry(g_fonTables, sigma);
			std::call_once(entry.built, [&] {
				std::vector<double> values = BuildTable("fon", sigma, 1u, [&](uint32_t i, double* row) { row[0] = FonDirectionalAlbedoDirect(sigma, MuTable::NodeMu(i)); });
				entry.table = std::make_unique<MuTable>(std::move(values));
			});
			return *entry.table;
		}

		double FonA(double sigma) {
			return 1.0 / (1.0 + kFonConstantA * sigma);
		}

		// Fujii Oren-Nayar's angular factor 1 + sigma * s / t (EON paper, eq. 3).
		double FonAngular(double sigma, Vec3 l, Vec3 v) {
			const double s = Dot(l, v) - l.z * v.z;
			const double sOverT = s > 0.0 ? s / (std::max)((std::max)(l.z, v.z), 1.0e-12) : s;
			return 1.0 + sigma * sOverT;
		}

		// Cosine-weighted direction for a stratified cell.
		Vec3 CosineDirection(double u1, double u2) {
			const double r = std::sqrt(u1);
			const double phi = 2.0 * kPi * u2;
			return { r * std::cos(phi), r * std::sin(phi), std::sqrt((std::max)(0.0, 1.0 - u1)) };
		}

	} // namespace

	SlabParameters ResolveSlabParameters(const SlabGraph& graph, uint32_t slabIndex, const TexelSampler& sampler) {
		SlabParameters p;
		if (slabIndex >= graph.slabs.size()) {
			return p;
		}
		const SlabDesc& d = graph.slabs[slabIndex];
		p.kind = d.kind;
		p.kindRecord = d.kindRecord;
		const auto color = [&](ValueId id, Vec3 fallback) {
			if (id == kInvalidId) {
				return fallback;
			}
			const auto v = EvaluateValue(graph, id, sampler);
			return Vec3{ v[0], v[1], v[2] };
		};
		const auto scalar = [&](ValueId id, double fallback) { return id == kInvalidId ? fallback : EvaluateValue(graph, id, sampler)[0]; };
		p.diffuseAlbedo = color(d.diffuseAlbedo, p.diffuseAlbedo);
		p.f0 = color(d.f0, p.f0);
		p.f90 = color(d.f90, p.f90);
		p.roughness = scalar(d.roughness, p.roughness);
		p.diffuseRoughness = scalar(d.diffuseRoughness, p.diffuseRoughness);
		p.emission = color(d.emission, p.emission);
		if (d.HasMedium()) {
			p.hasMedium = true;
			p.mediumTransmittance = color(d.mediumTransmittance, p.mediumTransmittance);
			p.mediumDistance = scalar(d.mediumDistance, p.mediumDistance);
		}
		return p;
	}

	double GgxD(double alpha, double cosThetaH) {
		if (cosThetaH <= 0.0) {
			return 0.0;
		}
		const double a2 = alpha * alpha;
		const double c2 = cosThetaH * cosThetaH;
		const double d = c2 * (a2 - 1.0) + 1.0;
		return a2 / (kPi * d * d);
	}

	double SmithLambda(double alpha, double cosTheta) {
		if (cosTheta >= 1.0) {
			return 0.0;
		}
		const double c2 = (std::max)(cosTheta * cosTheta, 1.0e-24);
		const double tan2 = (1.0 - c2) / c2;
		return 0.5 * (-1.0 + std::sqrt(1.0 + alpha * alpha * tan2));
	}

	double SmithG1(double alpha, double cosTheta) {
		if (cosTheta <= 0.0) {
			return 0.0;
		}
		return 1.0 / (1.0 + SmithLambda(alpha, cosTheta));
	}

	double SmithG2HeightCorrelated(double alpha, double cosL, double cosV) {
		if (cosL <= 0.0 || cosV <= 0.0) {
			return 0.0;
		}
		return 1.0 / (1.0 + SmithLambda(alpha, cosL) + SmithLambda(alpha, cosV));
	}

	Vec3 SchlickFresnel(Vec3 f0, Vec3 f90, double cosTheta) {
		const double m = 1.0 - std::clamp(cosTheta, 0.0, 1.0);
		const double m5 = (m * m) * (m * m) * m;
		return f0 + (f90 - f0) * m5;
	}

	Vec3 SampleGgxVisibleNormal(Vec3 v, double alpha, double u1, double u2) {
		// Heitz 2018, "Sampling the GGX Distribution of Visible Normals", listing 1.
		const Vec3 vh = Normalize({ alpha * v.x, alpha * v.y, v.z });
		const double lensq = vh.x * vh.x + vh.y * vh.y;
		const Vec3 t1 = lensq > 0.0 ? Vec3{ -vh.y, vh.x, 0.0 } * (1.0 / std::sqrt(lensq)) : Vec3{ 1.0, 0.0, 0.0 };
		const Vec3 t2 = Cross(vh, t1);
		const double r = std::sqrt(u1);
		const double phi = 2.0 * kPi * u2;
		const double p1 = r * std::cos(phi);
		double p2 = r * std::sin(phi);
		const double s = 0.5 * (1.0 + vh.z);
		p2 = (1.0 - s) * std::sqrt((std::max)(0.0, 1.0 - p1 * p1)) + s * p2;
		const Vec3 nh = t1 * p1 + t2 * p2 + vh * std::sqrt((std::max)(0.0, 1.0 - p1 * p1 - p2 * p2));
		return Normalize({ alpha * nh.x, alpha * nh.y, (std::max)(0.0, nh.z) });
	}

	void SetReferenceTableCacheProvider(std::function<std::filesystem::path()> provider) {
		std::lock_guard lock(g_cacheProviderMutex);
		g_cacheProvider = std::move(provider);
	}

	GgxAlbedoTerms GgxDirectionalAlbedoTermsDirect(double alpha, double mu, uint32_t gridSize) {
		const Vec3 v = DirectionFromCosine((std::max)(mu, kMinMu));
		const double g1v = SmithG1(alpha, v.z);
		double a = 0.0;
		double b = 0.0;
		double c = 0.0;
		for (uint32_t j = 0; j < gridSize; ++j) {
			for (uint32_t i = 0; i < gridSize; ++i) {
				// The visible-normal disk's radius parameter u1 warped toward its rim, u1 = 1 - (1 - t)^4 (Jacobian 4 (1 - t)^3):
				// the energy a smooth lobe loses (1 - Ess) lives in a thin ring there (u1 above 0.996 at roughness 0.25, mu 1),
				// which a uniform grid resolved to 30-80% (OP9.3b: the compensation lobe reads 1 - Ess).
				const double t = (double(i) + 0.5) / double(gridSize);
				const double rim = 1.0 - t;
				const double u1 = 1.0 - rim * rim * rim * rim;
				const double jacobian = 4.0 * rim * rim * rim;
				const double u2 = (double(j) + 0.5) / double(gridSize);
				const Vec3 h = SampleGgxVisibleNormal(v, alpha, u1, u2);
				const double vDotH = Dot(v, h);
				const Vec3 l = h * (2.0 * vDotH) - v;
				if (l.z <= 0.0) {
					continue;
				}
				// f cos / pdf for visible-normal sampling is F G2 / G1(V).
				const double weight = SmithG2HeightCorrelated(alpha, l.z, v.z) / g1v * jacobian;
				const double m = 1.0 - std::clamp(vDotH, 0.0, 1.0);
				const double m5 = (m * m) * (m * m) * m;
				a += (1.0 - m5) * weight;
				b += m5 * weight;
				c += (1.0 - m) * (m5 * m) * weight;
			}
		}
		const double n = double(gridSize) * double(gridSize);
		return { a / n, b / n, c / n };
	}

	GgxAlbedoTerms GgxDirectionalAlbedoTerms(double alpha, double mu) {
		const GgxTables& tables = GetGgxTables(alpha);
		return { tables.a->Sample(mu), tables.b->Sample(mu) };
	}

	double FonDirectionalAlbedoDirect(double sigma, double mu, uint32_t gridSize) {
		const Vec3 v = DirectionFromCosine((std::max)(mu, kMinMu));
		const double a = FonA(sigma);
		double sum = 0.0;
		for (uint32_t j = 0; j < gridSize; ++j) {
			for (uint32_t i = 0; i < gridSize; ++i) {
				const Vec3 l = CosineDirection((double(i) + 0.5) / double(gridSize), (double(j) + 0.5) / double(gridSize));
				// f cos / pdf = pi * f for cosine sampling; f = A (1 + sigma s/t) / pi for rho = 1.
				sum += a * FonAngular(sigma, l, v);
			}
		}
		return sum / (double(gridSize) * double(gridSize));
	}

	double FonDirectionalAlbedo(double sigma, double mu) {
		if (sigma == 0.0) {
			return 1.0;
		}
		return GetFonTable(sigma).Sample(mu);
	}

	double FonAverageAlbedo(double sigma) {
		return FonA(sigma) * (1.0 + kFonConstantB * sigma);
	}

	double FonDirectionalAlbedoApprox(double sigma, double mu) {
		const double muComplement = 1.0 - std::clamp(mu, 0.0, 1.0);
		const double g1 = 0.0571085289;
		const double g2 = 0.491881867;
		const double g3 = -0.332181442;
		const double g4 = 0.0714429953;
		const double gOverPi = muComplement * (g1 + muComplement * (g2 + muComplement * (g3 + muComplement * g4)));
		return (1.0 + sigma * gOverPi) / (1.0 + kFonConstantA * sigma);
	}

	SlabReferenceModel::SlabReferenceModel(const SlabParameters& parameters) : m_parameters(parameters) {
		m_parameters.diffuseAlbedo = Clamp01(m_parameters.diffuseAlbedo);
		m_parameters.f0 = Clamp01(m_parameters.f0);
		m_parameters.f90 = Clamp01(m_parameters.f90);
		m_parameters.diffuseRoughness = std::clamp(m_parameters.diffuseRoughness, 0.0, 1.0);
		m_alpha = PerceptualRoughnessToAlpha(m_parameters.roughness);
		m_fonAverage = FonAverageAlbedo(m_parameters.diffuseRoughness);

		// Ess_avg and Es_avg = 2 * integral of Ess(mu) mu dmu and of Es(mu) mu dmu, midpoint rule.
		constexpr uint32_t kSteps = 4096;
		double ggxSum = 0.0;
		for (uint32_t i = 0; i < kSteps; ++i) {
			const double mu = (double(i) + 0.5) / double(kSteps);
			ggxSum += GgxDirectionalAlbedoTerms(m_alpha, mu).Ess() * mu;
		}
		m_ggxAverage = std::clamp(ggxSum * (2.0 / double(kSteps)), 0.0, 1.0);
		const Vec3 fAvg = m_parameters.f0 + (m_parameters.f90 - m_parameters.f0) * (1.0 / 21.0);
		m_multipleFresnel = fAvg * fAvg * m_ggxAverage / (Splat(1.0) - fAvg * (1.0 - m_ggxAverage));
		Vec3 sum;
		for (uint32_t i = 0; i < kSteps; ++i) {
			const double mu = (double(i) + 0.5) / double(kSteps);
			sum += SpecularDirectionalAlbedo(mu) * mu;
		}
		m_specularAverage = sum * (2.0 / double(kSteps));
	}

	Vec3 SlabReferenceModel::SpecularDirectionalAlbedo(double mu) const {
		const GgxAlbedoTerms terms = GgxDirectionalAlbedoTerms(m_alpha, mu);
		return m_parameters.f0 * terms.a + m_parameters.f90 * terms.b + m_multipleFresnel * (std::max)(1.0 - terms.Ess(), 0.0);
	}

	Vec3 SlabReferenceModel::EvaluateSpecularSingle(Vec3 l, Vec3 v) const {
		if (l.z <= 0.0 || v.z <= 0.0) {
			return {};
		}
		const Vec3 h = Normalize(l + v);
		const double d = GgxD(m_alpha, h.z);
		const double g2 = SmithG2HeightCorrelated(m_alpha, l.z, v.z);
		const Vec3 f = SchlickFresnel(m_parameters.f0, m_parameters.f90, Dot(l, h));
		return f * (d * g2 / (4.0 * l.z * v.z));
	}

	Vec3 SlabReferenceModel::EvaluateSpecularMultiple(Vec3 l, Vec3 v) const {
		if (l.z <= 0.0 || v.z <= 0.0) {
			return {};
		}
		const double cl = (std::max)(1.0 - GgxDirectionalAlbedoTerms(m_alpha, l.z).Ess(), 0.0);
		const double cv = (std::max)(1.0 - GgxDirectionalAlbedoTerms(m_alpha, v.z).Ess(), 0.0);
		return m_multipleFresnel * (cl * cv * kInvPi / (std::max)(1.0 - m_ggxAverage, 1.0e-12));
	}

	Vec3 SlabReferenceModel::EvaluateSpecular(Vec3 l, Vec3 v) const {
		return EvaluateSpecularSingle(l, v) + EvaluateSpecularMultiple(l, v);
	}

	Vec3 SlabReferenceModel::EonDiffuse(Vec3 l, Vec3 v) const {
		const Vec3 rho = m_parameters.diffuseAlbedo;
		const double sigma = m_parameters.diffuseRoughness;
		const Vec3 single = rho * (kInvPi * FonA(sigma) * FonAngular(sigma, l, v));
		const double averageComplement = 1.0 - m_fonAverage;
		if (averageComplement <= 1.0e-12) {
			return single; // sigma = 0: Lambert, no multiple-scattering term
		}
		const Vec3 msAlbedo = (rho * rho) * m_fonAverage / (Splat(1.0) - rho * averageComplement);
		const double shape = (1.0 - FonDirectionalAlbedo(sigma, l.z)) * (1.0 - FonDirectionalAlbedo(sigma, v.z)) / averageComplement;
		return single + msAlbedo * (kInvPi * shape);
	}

	Vec3 SlabReferenceModel::EvaluateDiffuse(Vec3 l, Vec3 v) const {
		if (l.z <= 0.0 || v.z <= 0.0) {
			return {};
		}
		const Vec3 complementL = Splat(1.0) - SpecularDirectionalAlbedo(l.z);
		const Vec3 complementV = Splat(1.0) - SpecularDirectionalAlbedo(v.z);
		const Vec3 averageComplement = Splat(1.0) - m_specularAverage;
		const Vec3 safeAverage = { (std::max)(averageComplement.x, 1.0e-12), (std::max)(averageComplement.y, 1.0e-12),
			(std::max)(averageComplement.z, 1.0e-12) };
		return EonDiffuse(l, v) * complementL * complementV / safeAverage;
	}

	Vec3 SlabReferenceModel::Evaluate(Vec3 l, Vec3 v) const {
		return EvaluateSpecular(l, v) + EvaluateDiffuse(l, v);
	}

	Vec3 SlabReferenceModel::DirectionalAlbedo(Vec3 v, uint32_t gridSize) const {
		return DirectionalAlbedo(v, [](Vec3) { return Splat(1.0); }, gridSize);
	}

	Vec3 SlabReferenceModel::DirectionalAlbedo(Vec3 v, const std::function<Vec3(Vec3)>& lightWeight, uint32_t gridSize) const {
		return DirectionalAlbedo(v, lightWeight, lightWeight, gridSize);
	}

	Vec3 SlabReferenceModel::DirectionalAlbedo(Vec3 v, const std::function<Vec3(Vec3)>& specularWeight, const std::function<Vec3(Vec3)>& diffuseWeight,
		uint32_t gridSize) const {
		const double g1v = SmithG1(m_alpha, v.z);
		Vec3 specular;
		Vec3 diffuse;
		for (uint32_t j = 0; j < gridSize; ++j) {
			for (uint32_t i = 0; i < gridSize; ++i) {
				const double u1 = (double(i) + 0.5) / double(gridSize);
				const double u2 = (double(j) + 0.5) / double(gridSize);
				const Vec3 h = SampleGgxVisibleNormal(v, m_alpha, u1, u2);
				const Vec3 l = h * (2.0 * Dot(v, h)) - v;
				if (l.z > 0.0) {
					// Visible-normal density of L: G1(V) D(H) / (4 V.z).
					const double pdf = g1v * GgxD(m_alpha, h.z) / (4.0 * v.z);
					if (pdf > 0.0) {
						specular += EvaluateSpecularSingle(l, v) * specularWeight(l) * (l.z / pdf);
					}
				}
				const Vec3 ld = CosineDirection(u1, u2);
				specular += EvaluateSpecularMultiple(ld, v) * specularWeight(ld) * kPi;
				diffuse += EvaluateDiffuse(ld, v) * diffuseWeight(ld) * kPi;
			}
		}
		const double n = double(gridSize) * double(gridSize);
		return (specular + diffuse) * (1.0 / n);
	}

} // namespace slab
