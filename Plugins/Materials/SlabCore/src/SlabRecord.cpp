#include "SlabCore/SlabRecord.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <string>

#include "SlabCore/SlabKinds.h"
#include "SlabCore/SlabStorage.h"

namespace slab {

	namespace {

		// --- Header bits (Materials_Storage_Layout.md §3) ---------------------------------------------------------------
		constexpr uint32_t kVersionShift = 0, kVersionBits = 4;
		constexpr uint32_t kClosuresShift = 4, kClosuresBits = 3;
		constexpr uint32_t kCoversShift = 7, kCoversBits = 3;
		constexpr uint32_t kBasesShift = 10, kBasesBits = 2;
		constexpr uint32_t kSimpleBit = 12;
		constexpr uint32_t kDomainBit = 13;
		constexpr uint32_t kOverlayBit = 14;
		constexpr uint32_t kStateSumBit = 15;
		constexpr uint32_t kSlabClosureBit = 16;
		constexpr uint32_t kFuzzClosureBit = 17;
		constexpr uint32_t kRegisteredClosureBit = 18;
		constexpr uint32_t kExtensionsBit = 19;
		constexpr uint32_t kDielectricCoverBit = 20;
		constexpr uint32_t kFuzzCoverBit = 21;
		constexpr uint32_t kOpaqueCoverBit = 22;
		constexpr uint32_t kExtensionTableBit = 23;
		constexpr uint32_t kInteriorBit = 24; // layout 9 (OP10.4)
		constexpr uint32_t kSubsurfaceBit = 25; // layout 10 (OP10.6)
		constexpr uint32_t kWrittenBit = 31;

		// --- Record fields (§4, §5) ---------------------------------------------------------------------------------------
		constexpr uint32_t kShapeKindShift = 10; // closure i's kind at bits 10 + 5 i
		constexpr uint32_t kKindBits = 5;
		constexpr uint32_t kMediumBit = 30;     // Slab payload word 0
		constexpr uint32_t kExtendedBit = 31;   // payload word 0 of every closure kind: the closure has extensions
		constexpr uint32_t kSlabBasisShift = 30; // Slab payload word 1
		constexpr uint32_t kFuzzBasisShift = 16; // Fuzz payload word 1
		constexpr uint32_t kStrengthShift = 26; // glint payload word 1, a registered extension's word 0: 6 bits
		constexpr uint32_t kStrengthMask = 63u << kStrengthShift;
		// The extension table word: entry count in bits 0-2, entry e at bits 3 + 7 e: closure index (2 bits), kind id (5 bits).
		constexpr uint32_t kTableCountBits = 3;
		constexpr uint32_t kTableEntryShift = 3;
		constexpr uint32_t kTableEntryBits = 7;

		uint32_t Field(uint32_t bits, uint32_t shift, uint32_t width) { return (bits >> shift) & ((1u << width) - 1u); }
		uint32_t Put(uint32_t value, uint32_t shift, uint32_t width) { return (value & ((1u << width) - 1u)) << shift; }
		uint32_t Bit(bool value, uint32_t shift) { return value ? 1u << shift : 0u; }

		double Clamp01(double v) { return std::clamp(v, 0.0, 1.0); }
		uint32_t Unorm(double v, uint32_t bits) { return uint32_t(std::lround(Clamp01(v) * double((1u << bits) - 1u))); }
		double FromUnorm(uint32_t q, uint32_t bits) { return double(q & ((1u << bits) - 1u)) / double((1u << bits) - 1u); }

		// Three 10-bit unorms in bits 0-29, linear or in sqrt space.
		uint32_t PackRgb10(Vec3 c, bool sqrtSpace) {
			const auto e = [&](double v) { return Unorm(sqrtSpace ? std::sqrt(Clamp01(v)) : v, 10); };
			return e(c.x) | (e(c.y) << 10) | (e(c.z) << 20);
		}
		Vec3 UnpackRgb10(uint32_t bits, bool sqrtSpace) {
			const auto d = [&](uint32_t q) {
				const double v = FromUnorm(q, 10);
				return sqrtSpace ? v * v : v;
			};
			return { d(bits), d(bits >> 10), d(bits >> 20) };
		}

		uint32_t Snorm16(double v) { return uint32_t(int32_t(std::lround(std::clamp(v, -1.0, 1.0) * 32767.0))) & 0xffffu; }
		double FromSnorm16(uint32_t q) { return (std::max)(double(int16_t(uint16_t(q & 0xffffu))) / 32767.0, -1.0); }

		uint8_t Unorm8(double v) { return uint8_t(Unorm(v, 8)); }
		double FromUnorm8(uint8_t q) { return double(q) / 255.0; }
		uint16_t Half(double v) { return FloatToHalf(float(v)); }
		double FromHalf(uint16_t h) { return double(HalfToFloat(h)); }

		// As SlabNormalForm.cpp: a medium's normal-incidence transmittance through `thickness` meters; opaque transmits nothing.
		Vec3 MediumTransmittance(const SlabParameters& p, double thickness) {
			if (!p.hasMedium) {
				return Splat(0.0);
			}
			if (thickness <= 0.0) {
				return Splat(1.0);
			}
			const double e = thickness / (std::max)(p.mediumDistance, 1.0e-12);
			const auto pw = [&](double b) { return std::pow(Clamp01(b), e); };
			return { pw(p.mediumTransmittance.x), pw(p.mediumTransmittance.y), pw(p.mediumTransmittance.z) };
		}

		bool IsFuzz(const SlabParameters& p) { return p.kind == ClosureKind::Fuzz; }
		bool IsRegistered(const SlabParameters& p) { return IsRegisteredKindId(static_cast<uint32_t>(p.kind)); }

		uint32_t PayloadWords(uint32_t kind) {
			if (kind == static_cast<uint32_t>(ClosureKind::Fuzz)) {
				return kRecordFuzzWords;
			}
			if (kind == static_cast<uint32_t>(ClosureKind::Slab)) {
				return kRecordSlabWords;
			}
			if (IsRegisteredKindId(kind)) {
				const ClosureKindModel* model = nullptr;
				try {
					model = &KindOf(static_cast<ClosureKind>(kind));
				} catch (const std::out_of_range&) {
					model = nullptr;
				}
				if (model != nullptr) {
					return kRecordSlabWords + model->RecordWords();
				}
			}
			throw std::invalid_argument("storage layout 9 has no payload for closure kind " + std::to_string(kind));
		}

		uint32_t ExtensionWords(uint32_t kind) {
			const ExtensionKindModel* model = nullptr;
			try {
				model = &KindOf(static_cast<ExtensionKind>(kind));
			} catch (const std::out_of_range&) {
				model = nullptr;
			}
			if (model == nullptr) {
				throw std::invalid_argument("storage layout 9 has no payload for extension kind " + std::to_string(kind));
			}
			return 4u * model->Units();
		}

		// The form read back as a binary tree: nodes 0..C-1 are the closures, C + s is split s.
		struct Tree {
			size_t closures = 0;
			std::vector<int> parent;
			std::vector<uint8_t> side;
			std::vector<std::array<int, 2>> child;
			std::vector<double> weight;
			std::vector<int> kind; // -1 for a closure, else SplitKind
			int root = -1;

			explicit Tree(const NormalForm& form) {
				closures = form.closures.size();
				const size_t n = closures + form.splits.size();
				parent.assign(n, -1);
				side.assign(n, 0);
				child.assign(n, { -1, -1 });
				weight.assign(n, 0.0);
				kind.assign(n, -1);
				for (size_t s = 0; s < form.splits.size(); ++s) {
					weight[closures + s] = form.splits[s].weight;
					kind[closures + s] = static_cast<int>(form.splits[s].kind);
				}
				for (size_t i = 0; i < closures; ++i) {
					const NormalFormClosure& c = form.closures[i];
					weight[i] = c.weight;
					for (size_t k = 0; k < c.path.size(); ++k) {
						const int node = static_cast<int>(closures + c.path[k].split);
						const int next = k + 1 < c.path.size() ? static_cast<int>(closures + c.path[k + 1].split) : static_cast<int>(i);
						child[node][c.path[k].side] = next;
						parent[next] = node;
						side[next] = c.path[k].side;
					}
				}
				if (closures > 0) {
					const NormalFormClosure& first = form.closures[0];
					root = first.path.empty() ? 0 : static_cast<int>(closures + first.path[0].split);
				}
			}
			bool IsLeaf(int n) const { return n < static_cast<int>(closures); }
			double Fraction(int n) const {
				const int p = parent[n];
				if (p < 0) {
					return 1.0; // the root: storage normalizes it away
				}
				return weight[p] > 0.0 ? Clamp01(weight[n] / weight[p]) : 0.0;
			}
		};

		void Preorder(const Tree& tree, int n, std::vector<int>& closures, std::vector<int>& splits) {
			if (tree.IsLeaf(n)) {
				closures.push_back(n);
				return;
			}
			splits.push_back(n - static_cast<int>(tree.closures));
			Preorder(tree, tree.child[n][0], closures, splits);
			Preorder(tree, tree.child[n][1], closures, splits);
		}

		bool InTop(const NormalForm& form, size_t i) {
			for (const NormalFormStep& step : form.closures[i].path) {
				if (form.splits[step.split].kind == SplitKind::Layer && step.side == 0) {
					return true;
				}
			}
			return false;
		}

		// The guide projection's closure sets (§2.2): base closures lie in no top; top-interface closures are the non-Fuzz
		// closures beneath no Layer whose top holds a non-Fuzz closure (a fuzz lies on the interface beneath it).
		struct GuideSets {
			std::vector<size_t> base;
			std::vector<size_t> top;
		};
		GuideSets GuideSetsOf(const NormalForm& form) {
			std::vector<bool> topHasInterface(form.splits.size(), false);
			for (const NormalFormClosure& c : form.closures) {
				if (IsFuzz(c.parameters)) {
					continue;
				}
				for (const NormalFormStep& step : c.path) {
					if (step.side == 0) {
						topHasInterface[step.split] = true;
					}
				}
			}
			GuideSets sets;
			for (size_t i = 0; i < form.closures.size(); ++i) {
				const NormalFormClosure& c = form.closures[i];
				if (IsFuzz(c.parameters)) {
					continue;
				}
				if (!InTop(form, i)) {
					sets.base.push_back(i);
				}
				bool beneath = false;
				for (const NormalFormStep& step : c.path) {
					beneath = beneath || (form.splits[step.split].kind == SplitKind::Layer && step.side == 1 && topHasInterface[step.split]);
				}
				if (!beneath) {
					sets.top.push_back(i);
				}
			}
			return sets;
		}

		Vec3 ExtrasNormal(const RecordSurface& s, size_t i) { return s.extras.empty() ? Vec3{ 0.0, 0.0, 1.0 } : Normalize(s.extras[i].normal); }
		bool ExtrasExtended(const RecordSurface& s, size_t i) { return !s.extras.empty() && !s.extras[i].extensions.empty(); }
		// A closure's extensions are exactly one SUBSURFACE (layout 11's simple subsurface pixel).
		bool SimpleSubsurface(const RecordSurface& s) {
			return !s.extras.empty() && s.extras[0].extensions.size() == 1
				&& s.extras[0].extensions[0].kind == static_cast<ExtensionKind>(kSubsurfaceExtensionId);
		}

		size_t GuideNormalClosure(const RecordSurface& s, const GuideSets& sets) {
			size_t best = 0;
			double bestWeight = -1.0;
			for (size_t i : sets.top) {
				if (s.form.closures[i].weight > bestWeight) {
					bestWeight = s.form.closures[i].weight;
					best = i;
				}
			}
			return best;
		}

		GuideTexels EncodeGuide(const RecordSurface& s, Vec3 basis0) {
			const NormalForm& form = s.form;
			const GuideSets sets = GuideSetsOf(form);
			Vec3 diffuse, f0;
			double diffuseRoughness = 0.0, baseWeight = 0.0;
			for (size_t i : sets.base) {
				const NormalFormClosure& c = form.closures[i];
				diffuse += c.parameters.diffuseAlbedo * c.weight;
				f0 += c.parameters.f0 * c.weight;
				diffuseRoughness += c.parameters.diffuseRoughness * c.weight;
				baseWeight += c.weight;
			}
			if (baseWeight > 0.0) {
				diffuse = diffuse * (1.0 / baseWeight);
				f0 = f0 * (1.0 / baseWeight);
				diffuseRoughness /= baseWeight;
			}
			double r4 = 0.0, topWeight = 0.0;
			for (size_t i : sets.top) {
				const double r = Clamp01(form.closures[i].parameters.roughness);
				r4 += r * r * r * r * form.closures[i].weight;
				topWeight += form.closures[i].weight;
			}
			const double roughness = topWeight > 0.0 ? std::sqrt(std::sqrt(r4 / topWeight)) : 1.0;

			GuideTexels g;
			g.baseColorOpacity = { Unorm8(diffuse.x), Unorm8(diffuse.y), Unorm8(diffuse.z), Unorm8(s.coverage) };
			g.normalRoughness = { Half(basis0.x), Half(basis0.y), Half(basis0.z), Half(Clamp01(roughness)) };
			g.specularAo = { Unorm8(std::sqrt(Clamp01(f0.x))), Unorm8(std::sqrt(Clamp01(f0.y))), Unorm8(std::sqrt(Clamp01(f0.z))),
				Unorm8(form.occlusion) };
			g.emissive = { Half(s.emission.x), Half(s.emission.y), Half(s.emission.z), Half(Clamp01(diffuseRoughness)) };
			return g;
		}

		Vec3 GuideNormal(const GuideTexels& g) {
			const Vec3 n{ FromHalf(g.normalRoughness[0]), FromHalf(g.normalRoughness[1]), FromHalf(g.normalRoughness[2]) };
			const double l = Length(n);
			return l > 0.0 ? n * (1.0 / l) : Vec3{ 0.0, 0.0, 1.0 };
		}

		// The tree code (§4.1): preorder, LSB first; a split is 1 then its kind bit (0 Mix, 1 Layer), a closure is 0.
		struct ShapeReader {
			uint32_t word;
			uint32_t bit = 0;
			uint32_t nextClosure = 0;
			uint32_t closureCount;
			NormalForm* form;
			std::vector<std::array<int, 2>>* splitChildren; // per split: child node ids (closure i: i, split s: -(s + 1))

			int Read(std::vector<NormalFormStep>& path) {
				if (bit >= kShapeKindShift) {
					throw std::invalid_argument("record shape: tree code overruns its field");
				}
				const bool split = Field(word, bit++, 1) != 0;
				if (!split) {
					if (nextClosure >= closureCount) {
						throw std::invalid_argument("record shape: more closures than the header counts");
					}
					const uint32_t i = nextClosure++;
					form->closures[i].path = path;
					return static_cast<int>(i);
				}
				const SplitKind kind = Field(word, bit++, 1) != 0 ? SplitKind::Layer : SplitKind::Mix;
				const uint32_t s = static_cast<uint32_t>(form->splits.size());
				form->splits.push_back({ kind, 1.0 });
				splitChildren->push_back({ 0, 0 });
				for (uint8_t side = 0; side < 2; ++side) {
					path.push_back({ s, side });
					const int c = Read(path);
					path.pop_back();
					(*splitChildren)[s][side] = c;
				}
				return -static_cast<int>(s) - 1;
			}
		};

	} // namespace

	uint32_t RecordClosureWords(ClosureKind kind) { return PayloadWords(static_cast<uint32_t>(kind)); }

	uint32_t RecordExtensionWords(ExtensionKind kind) { return ExtensionWords(static_cast<uint32_t>(kind)); }

	RecordExtension MakeGlintRecordExtension(const GlintContext& context, double strength) {
		const std::array<uint32_t, 4> g = EncodeGlint(context);
		RecordExtension e;
		e.kind = ExtensionKind::Glint;
		e.words = { g[0], g[1] & ~kStrengthMask, g[2], g[3], 0u, 0u, 0u, 0u };
		e.strength = strength;
		return e;
	}

	GlintContext GlintContextOf(const RecordExtension& e) { return DecodeGlint({ e.words[0], e.words[1] & ~kStrengthMask, e.words[2], e.words[3] }); }

	uint32_t EncodeRecordHeader(const RecordHeader& h) {
		return Put(h.layoutVersion, kVersionShift, kVersionBits) | Put(h.closureCount, kClosuresShift, kClosuresBits)
			| Put(h.coverCount, kCoversShift, kCoversBits) | Put(h.extraBases, kBasesShift, kBasesBits) | Bit(h.simple, kSimpleBit)
			| Bit(h.domain, kDomainBit) | Bit(h.overlay, kOverlayBit) | Bit(h.stateSum, kStateSumBit) | Bit(h.slabClosure, kSlabClosureBit)
			| Bit(h.fuzzClosure, kFuzzClosureBit) | Bit(h.registeredClosure, kRegisteredClosureBit) | Bit(h.extensions, kExtensionsBit)
			| Bit(h.dielectricCover, kDielectricCoverBit) | Bit(h.fuzzCover, kFuzzCoverBit) | Bit(h.opaqueCover, kOpaqueCoverBit)
			| Bit(h.extensionTable, kExtensionTableBit) | Bit(h.interior, kInteriorBit) | Bit(h.subsurface, kSubsurfaceBit) | Bit(h.written, kWrittenBit);
	}

	RecordHeader DecodeRecordHeader(uint32_t bits) {
		RecordHeader h;
		h.layoutVersion = Field(bits, kVersionShift, kVersionBits);
		h.closureCount = Field(bits, kClosuresShift, kClosuresBits);
		h.coverCount = Field(bits, kCoversShift, kCoversBits);
		h.extraBases = Field(bits, kBasesShift, kBasesBits);
		h.simple = Field(bits, kSimpleBit, 1) != 0;
		h.domain = Field(bits, kDomainBit, 1) != 0;
		h.overlay = Field(bits, kOverlayBit, 1) != 0;
		h.stateSum = Field(bits, kStateSumBit, 1) != 0;
		h.slabClosure = Field(bits, kSlabClosureBit, 1) != 0;
		h.fuzzClosure = Field(bits, kFuzzClosureBit, 1) != 0;
		h.registeredClosure = Field(bits, kRegisteredClosureBit, 1) != 0;
		h.extensions = Field(bits, kExtensionsBit, 1) != 0;
		h.extensionTable = Field(bits, kExtensionTableBit, 1) != 0;
		h.dielectricCover = Field(bits, kDielectricCoverBit, 1) != 0;
		h.fuzzCover = Field(bits, kFuzzCoverBit, 1) != 0;
		h.opaqueCover = Field(bits, kOpaqueCoverBit, 1) != 0;
		h.interior = Field(bits, kInteriorBit, 1) != 0;
		h.subsurface = Field(bits, kSubsurfaceBit, 1) != 0;
		h.written = Field(bits, kWrittenBit, 1) != 0;
		return h;
	}

	LightingClass ClassifyHeader(uint32_t bits) {
		if (bits == 0u) {
			return LightingClass::Background;
		}
		const RecordHeader h = DecodeRecordHeader(bits);
		if (h.domain) {
			return LightingClass::Domain;
		}
		if (h.simple) {
			return LightingClass::Simple;
		}
		if (h.closureCount <= 2u && h.coverCount <= 1u && !h.registeredClosure && h.extraBases <= 1u && !h.extensionTable) {
			return LightingClass::Small;
		}
		return LightingClass::General;
	}

	Vec3 F90FromF0(Vec3 f0) { return Clamp01(f0 * 50.0); }

	bool IsSimpleSurface(const RecordSurface& s) {
		if (s.form.closures.size() != 1) {
			return false;
		}
		const SlabParameters& p = s.form.closures[0].parameters;
		// Layout 11 (OP10.8, D149): a lone SUBSURFACE extension (an Interior, which lighting skips) keeps the closure simple; its
		// record is the extension's one unit.
		if (p.kind != ClosureKind::Slab || (ExtrasExtended(s, 0) && !SimpleSubsurface(s))) {
			return false;
		}
		const Vec3 d = p.f90 - F90FromF0(p.f0);
		return (std::max)({ std::abs(d.x), std::abs(d.y), std::abs(d.z) }) <= 1.0e-6;
	}

	RecordSurface CanonicalSurface(const RecordSurface& s) {
		RecordSurface out = s;
		const NormalForm& form = s.form;
		if (form.closures.empty()) {
			return out;
		}
		const Tree tree(form);
		std::vector<int> closureOrder, splitOrder;
		Preorder(tree, tree.root, closureOrder, splitOrder);
		if (closureOrder.size() != form.closures.size() || splitOrder.size() != form.splits.size()) {
			throw std::invalid_argument("normal form: the splits and paths do not make one binary tree");
		}
		const double rootWeight = tree.weight[tree.root];
		const double scale = rootWeight > 0.0 ? 1.0 / rootWeight : 0.0;
		std::vector<uint32_t> splitIndex(form.splits.size());
		for (size_t k = 0; k < splitOrder.size(); ++k) {
			splitIndex[splitOrder[k]] = static_cast<uint32_t>(k);
		}
		out.form.closures.clear();
		out.form.splits.clear();
		out.extras.clear();
		for (int s : splitOrder) {
			out.form.splits.push_back({ form.splits[s].kind, form.splits[s].weight * scale });
		}
		for (int i : closureOrder) {
			NormalFormClosure c = form.closures[i];
			c.weight *= scale;
			for (NormalFormStep& step : c.path) {
				step.split = splitIndex[step.split];
			}
			out.form.closures.push_back(std::move(c));
			if (!s.extras.empty()) {
				out.extras.push_back(s.extras[i]);
			}
		}
		return out;
	}

	EncodedSurface EncodeSurface(const RecordSurface& input) {
		if (input.form.closures.empty()) {
			throw std::invalid_argument("EncodeSurface: no closures (a domain pixel writes its header alone)");
		}
		if (input.form.closures.size() > kRecordMaxClosures) {
			throw std::invalid_argument("EncodeSurface: storage holds at most 4 closures; fit the surface first");
		}
		if (!input.extras.empty() && input.extras.size() != input.form.closures.size()) {
			throw std::invalid_argument("EncodeSurface: extras must be empty or one per closure");
		}
		const RecordSurface s = CanonicalSurface(input);
		const NormalForm& form = s.form;
		const size_t n = form.closures.size();

		// The basis table: basis 0 is the guide normal, the normal of the heaviest top-interface closure.
		const GuideSets sets = GuideSetsOf(form);
		std::vector<Vec3> bases{ ExtrasNormal(s, sets.top.empty() ? 0 : GuideNormalClosure(s, sets)) };
		std::vector<uint32_t> basisOf(n, 0);
		for (size_t i = 0; i < n; ++i) {
			const Vec3 normal = ExtrasNormal(s, i);
			size_t b = 0;
			// A normal within 1e-6 (in the cosine) of a basis uses it, as the GPU encoder (surfaceRecord.hlsli), which cannot
			// tell closer normals apart in float.
			while (b < bases.size() && Dot(bases[b], normal) < 1.0 - 1.0e-6) {
				++b;
			}
			if (b == bases.size()) {
				bases.push_back(normal);
			}
			basisOf[i] = static_cast<uint32_t>(b);
		}
		if (bases.size() - 1 > kRecordMaxExtraBases) {
			throw std::invalid_argument("EncodeSurface: more than 3 extra normals; merge normals first");
		}

		EncodedSurface out;
		out.guide = EncodeGuide(s, bases[0]);

		RecordHeader h;
		h.closureCount = static_cast<uint32_t>(n);
		h.overlay = s.overlay;
		if (IsSimpleSurface(s)) {
			h.simple = true;
			h.slabClosure = true;
			if (SimpleSubsurface(s)) {
				// Layout 11: the SUBSURFACE words with the slot's strength, as a complex record stores them.
				const RecordExtension& e = s.extras[0].extensions[0];
				std::array<uint32_t, 8> w = e.words;
				w[0] = (w[0] & ~kStrengthMask) | (Unorm(e.strength, 6) << kStrengthShift);
				out.record.insert(out.record.end(), w.begin(), w.begin() + ExtensionWords(kSubsurfaceExtensionId));
				h.interior = true;
				h.subsurface = true;
			}
			out.header = EncodeRecordHeader(h);
			return out;
		}
		h.extraBases = static_cast<uint32_t>(bases.size() - 1);

		const Tree tree(form);
		// Shape word: the tree code, then the kinds.
		uint32_t shape = 0, bit = 0;
		const auto code = [&](auto&& self, int node) -> void {
			if (tree.IsLeaf(node)) {
				++bit; // 0
				return;
			}
			shape |= 1u << bit++;
			shape |= Bit(tree.kind[node] == static_cast<int>(SplitKind::Layer), bit++);
			self(self, tree.child[node][0]);
			self(self, tree.child[node][1]);
		};
		code(code, tree.root);
		for (size_t i = 0; i < n; ++i) {
			const uint32_t kind = static_cast<uint32_t>(form.closures[i].parameters.kind);
			PayloadWords(kind); // rejects kinds storage has no payload for
			shape |= Put(kind, kShapeKindShift + kKindBits * static_cast<uint32_t>(i), kKindBits);
		}
		out.record.push_back(shape);

		// Presence fractions, one word per split in preorder: child 0 low, child 1 high.
		std::vector<uint32_t> quantized(tree.parent.size(), 65535u);
		for (size_t sIndex = 0; sIndex < form.splits.size(); ++sIndex) {
			const int node = static_cast<int>(n + sIndex);
			const int a = tree.child[node][0], b = tree.child[node][1];
			const uint32_t qa = Unorm(tree.Fraction(a), 16);
			uint32_t qb = Unorm(tree.Fraction(b), 16);
			if (form.splits[sIndex].kind == SplitKind::Mix) {
				qb = (std::min)(qb, 65535u - qa); // a Mix's sides never sum past 1
			}
			quantized[a] = qa;
			quantized[b] = qb;
			out.record.push_back(qa | (qb << 16));
		}

		// Header: covers, kinds, the state-sum flag (a node inside a top, the top's root included, partially present).
		for (size_t i = 0; i < n; ++i) {
			const SlabParameters& p = form.closures[i].parameters;
			h.slabClosure = h.slabClosure || p.kind == ClosureKind::Slab;
			h.fuzzClosure = h.fuzzClosure || p.kind == ClosureKind::Fuzz;
			h.registeredClosure = h.registeredClosure || IsRegistered(p);
			h.extensions = h.extensions || ExtrasExtended(s, i);
			if (InTop(form, i)) {
				++h.coverCount;
				h.fuzzCover = h.fuzzCover || IsFuzz(p);
				h.dielectricCover = h.dielectricCover || (!IsFuzz(p) && p.hasMedium);
				h.opaqueCover = h.opaqueCover || (!IsFuzz(p) && !p.hasMedium);
			}
		}
		for (size_t sIndex = 0; sIndex < form.splits.size(); ++sIndex) {
			if (form.splits[sIndex].kind != SplitKind::Layer) {
				continue;
			}
			const auto partial = [&](auto&& self, int node) -> bool {
				if (quantized[node] < 65535u) {
					return true;
				}
				return !tree.IsLeaf(node) && (self(self, tree.child[node][0]) || self(self, tree.child[node][1]));
			};
			h.stateSum = h.stateSum || partial(partial, tree.child[n + sIndex][0]);
		}

		// Closure payloads.
		for (size_t i = 0; i < n; ++i) {
			const NormalFormClosure& c = form.closures[i];
			const SlabParameters& p = c.parameters;
			if (IsFuzz(p)) {
				out.record.push_back(PackRgb10(p.diffuseAlbedo, true) | Bit(ExtrasExtended(s, i), kExtendedBit));
				out.record.push_back(Unorm(p.roughness, 16) | Put(basisOf[i], kFuzzBasisShift, 2));
				continue;
			}
			const uint32_t w0 = p.hasMedium ? PackRgb10(MediumTransmittance(p, (std::max)(c.crossing, 0.0)), false) | (1u << kMediumBit)
											: PackRgb10(p.diffuseAlbedo, true);
			out.record.push_back(w0 | Bit(ExtrasExtended(s, i), kExtendedBit));
			out.record.push_back(PackRgb10(p.f0, true) | Put(basisOf[i], kSlabBasisShift, 2));
			out.record.push_back(PackRgb10(p.f90, false));
			// A medium closure has no diffuse lobe: the high half holds its cover's darkening instead (1, physical, is the only
			// value the normal form makes; OpenPBR's coat_darkening would go here).
			out.record.push_back(Unorm(p.roughness, 16) | (Unorm(p.hasMedium ? 1.0 : p.diffuseRoughness, 16) << 16));
			if (IsRegistered(p)) {
				const uint32_t recordWords = PayloadWords(static_cast<uint32_t>(p.kind)) - kRecordSlabWords;
				out.record.insert(out.record.end(), p.kindRecord.begin(), p.kindRecord.begin() + recordWords);
			}
		}
		// Extra bases, then the extensions in closure order: one glint per flagged closure without the table (layout 7's
		// bytes), else the table word and each payload at its kind's size.
		for (size_t b = 1; b < bases.size(); ++b) {
			const auto oct = OctEncode(bases[b]);
			out.record.push_back(Snorm16(oct[0]) | (Snorm16(oct[1]) << 16));
		}
		struct Entry {
			uint32_t closure;
			const RecordExtension* extension;
		};
		std::vector<Entry> entries;
		bool table = false;
		for (size_t i = 0; i < n; ++i) {
			if (s.extras.empty()) {
				break;
			}
			const std::vector<RecordExtension>& list = s.extras[i].extensions;
			if (list.size() > kMaxExtensionsPerClosure) {
				throw std::invalid_argument("EncodeSurface: a closure carries more than 2 extensions; fit the surface first");
			}
			table = table || list.size() > 1;
			for (size_t k = 0; k < list.size(); ++k) {
				const RecordExtension& e = list[k];
				for (size_t j = 0; j < k; ++j) {
					if (list[j].kind == e.kind) {
						throw std::invalid_argument("EncodeSurface: two extensions of one kind on a closure");
					}
				}
				ExtensionWords(static_cast<uint32_t>(e.kind)); // rejects kinds storage has no payload for
				if (IsFuzz(form.closures[i].parameters)) {
					// Every interface modulates the specular lobe (OP9.5b), which a Fuzz closure has not.
					throw std::invalid_argument("EncodeSurface: a Fuzz closure has no specular lobe for an extension");
				}
				table = table || e.kind != ExtensionKind::Glint;
				h.interior = h.interior || KindOf(e.kind).Interface() == ExtensionInterface::Interior;
				h.subsurface = h.subsurface || e.kind == static_cast<ExtensionKind>(kSubsurfaceExtensionId);
				entries.push_back({ static_cast<uint32_t>(i), &e });
			}
		}
		if (table) {
			if (entries.size() > kRecordMaxExtensions) {
				throw std::invalid_argument("EncodeSurface: more than 4 extensions in one record; fit the surface first");
			}
			uint32_t word = Put(static_cast<uint32_t>(entries.size()), 0, kTableCountBits);
			for (size_t e = 0; e < entries.size(); ++e) {
				const uint32_t entry = Put(entries[e].closure, 0, 2) | Put(static_cast<uint32_t>(entries[e].extension->kind), 2, kKindBits);
				word |= Put(entry, kTableEntryShift + kTableEntryBits * static_cast<uint32_t>(e), kTableEntryBits);
			}
			out.record.push_back(word);
			h.extensionTable = true;
		}
		for (const Entry& entry : entries) {
			const RecordExtension& e = *entry.extension;
			const uint32_t words = ExtensionWords(static_cast<uint32_t>(e.kind));
			std::array<uint32_t, 8> w = e.words;
			const uint32_t strengthWord = e.kind == ExtensionKind::Glint ? 1u : 0u;
			w[strengthWord] = (w[strengthWord] & ~kStrengthMask) | (Unorm(e.strength, 6) << kStrengthShift);
			out.record.insert(out.record.end(), w.begin(), w.begin() + words);
		}
		out.header = EncodeRecordHeader(h);
		return out;
	}

	uint32_t RecordWordCount(uint32_t header, std::span<const uint32_t> record) {
		const RecordHeader h = DecodeRecordHeader(header);
		if (h.simple) {
			return h.subsurface ? ExtensionWords(kSubsurfaceExtensionId) : 0; // layout 11: a simple pixel's SUBSURFACE
		}
		if (h.domain || h.closureCount == 0) {
			return 0;
		}
		const uint32_t n = h.closureCount;
		uint32_t words = n; // shape and fractions
		uint32_t extended = 0;
		for (uint32_t i = 0; i < n; ++i) {
			const uint32_t kind = Field(record[0], kShapeKindShift + kKindBits * i, kKindBits);
			extended += Field(record[words], kExtendedBit, 1);
			words += PayloadWords(kind);
		}
		words += h.extraBases * kRecordBasisWords;
		if (!h.extensionTable) {
			return words + extended * kRecordGlintWords;
		}
		const uint32_t table = record[words++];
		const uint32_t count = Field(table, 0, kTableCountBits);
		for (uint32_t e = 0; e < count; ++e) {
			const uint32_t entry = Field(table, kTableEntryShift + kTableEntryBits * e, kTableEntryBits);
			words += ExtensionWords(Field(entry, 2, kKindBits));
		}
		return words;
	}

	RecordSurface DecodeSurface(uint32_t header, const GuideTexels& g, std::span<const uint32_t> record) {
		const RecordHeader h = DecodeRecordHeader(header);
		if (h.layoutVersion != kRecordLayoutVersion) {
			throw std::invalid_argument("DecodeSurface: not a layout 11 header");
		}
		RecordSurface s;
		s.emission = { FromHalf(g.emissive[0]), FromHalf(g.emissive[1]), FromHalf(g.emissive[2]) };
		s.coverage = FromUnorm8(g.baseColorOpacity[3]);
		s.form.occlusion = FromUnorm8(g.specularAo[3]);
		s.overlay = h.overlay;
		if (h.domain) {
			return s;
		}
		const Vec3 basis0 = GuideNormal(g);
		if (h.simple) {
			NormalFormClosure c;
			c.weight = 1.0;
			SlabParameters& p = c.parameters;
			p.kind = ClosureKind::Slab;
			p.diffuseAlbedo = { FromUnorm8(g.baseColorOpacity[0]), FromUnorm8(g.baseColorOpacity[1]), FromUnorm8(g.baseColorOpacity[2]) };
			const Vec3 root{ FromUnorm8(g.specularAo[0]), FromUnorm8(g.specularAo[1]), FromUnorm8(g.specularAo[2]) };
			p.f0 = root * root;
			p.f90 = F90FromF0(p.f0);
			p.roughness = FromHalf(g.normalRoughness[3]);
			p.diffuseRoughness = FromHalf(g.emissive[3]);
			p.emission = Splat(0.0);
			s.form.closures.push_back(c);
			s.extras.push_back({ basis0 });
			if (h.subsurface) {
				// Layout 11: the record is the SUBSURFACE extension's one unit.
				const uint32_t words = ExtensionWords(kSubsurfaceExtensionId);
				if (record.size() < words) {
					throw std::invalid_argument("DecodeSurface: a simple subsurface pixel with a short record");
				}
				RecordExtension e;
				e.kind = static_cast<ExtensionKind>(kSubsurfaceExtensionId);
				for (uint32_t k = 0; k < words; ++k) {
					e.words[k] = record[k];
				}
				e.strength = FromUnorm(e.words[0] >> kStrengthShift, 6);
				e.words[0] &= ~kStrengthMask;
				s.extras[0].extensions.push_back(e);
			}
			return s;
		}

		const uint32_t n = h.closureCount;
		if (n == 0 || n > kRecordMaxClosures || record.size() < n) {
			throw std::invalid_argument("DecodeSurface: bad closure count or short record");
		}
		s.form.closures.resize(n);
		s.extras.resize(n);
		std::vector<std::array<int, 2>> children;
		ShapeReader reader{ record[0], 0, 0, n, &s.form, &children };
		std::vector<NormalFormStep> path;
		reader.Read(path);
		if (reader.nextClosure != n || s.form.splits.size() != n - 1) {
			throw std::invalid_argument("DecodeSurface: the tree code does not match the closure count");
		}
		// Fractions to weights, splits in preorder (a split's parent precedes it).
		std::vector<double> fraction(2 * n - 1, 1.0); // closures 0..n-1, split s at n + s
		for (uint32_t sIndex = 0; sIndex + 1 < n; ++sIndex) {
			const uint32_t word = record[1 + sIndex];
			for (int side = 0; side < 2; ++side) {
				const int c = children[sIndex][side];
				const int node = c >= 0 ? c : static_cast<int>(n) + (-c - 1);
				fraction[node] = FromUnorm(side == 0 ? word : word >> 16, 16);
			}
		}
		for (uint32_t sIndex = 0; sIndex + 1 < n; ++sIndex) {
			double w = 1.0;
			// The split's own path is the prefix of any closure beneath it; take it from the fractions of the splits above.
			for (uint32_t i = 0; i < n; ++i) {
				const auto& p = s.form.closures[i].path;
				auto it = std::find_if(p.begin(), p.end(), [&](const NormalFormStep& st) { return st.split == sIndex; });
				if (it == p.end()) {
					continue;
				}
				for (auto k = p.begin(); k != it; ++k) {
					const int c = children[k->split][k->side];
					w *= fraction[c >= 0 ? c : static_cast<int>(n) + (-c - 1)];
				}
				break;
			}
			s.form.splits[sIndex].weight = w;
		}
		for (uint32_t i = 0; i < n; ++i) {
			double w = 1.0;
			for (const NormalFormStep& st : s.form.closures[i].path) {
				const int c = children[st.split][st.side];
				w *= fraction[c >= 0 ? c : static_cast<int>(n) + (-c - 1)];
			}
			s.form.closures[i].weight = w;
		}

		// Payloads.
		uint32_t at = n;
		std::vector<uint32_t> basisOf(n, 0);
		std::vector<bool> extended(n, false);
		const auto need = [&](uint32_t words) {
			if (at + words > record.size()) {
				throw std::invalid_argument("DecodeSurface: short record");
			}
		};
		for (uint32_t i = 0; i < n; ++i) {
			NormalFormClosure& c = s.form.closures[i];
			SlabParameters& p = c.parameters;
			const uint32_t kind = Field(record[0], kShapeKindShift + kKindBits * i, kKindBits);
			need(PayloadWords(kind));
			p.kind = static_cast<ClosureKind>(kind);
			p.emission = Splat(0.0);
			const bool inTop = InTop(s.form, i);
			c.crossing = inTop ? 1.0 : -1.0;
			extended[i] = Field(record[at], kExtendedBit, 1) != 0;
			if (kind == static_cast<uint32_t>(ClosureKind::Fuzz)) {
				p.diffuseAlbedo = UnpackRgb10(record[at], true);
				p.roughness = FromUnorm(record[at + 1], 16);
				p.f0 = Splat(0.0);
				p.f90 = Splat(0.0);
				basisOf[i] = Field(record[at + 1], kFuzzBasisShift, 2);
				at += kRecordFuzzWords;
				continue;
			}
			const uint32_t w0 = record[at];
			p.hasMedium = Field(w0, kMediumBit, 1) != 0;
			if (p.hasMedium) {
				p.diffuseAlbedo = Splat(0.0);
				p.mediumTransmittance = UnpackRgb10(w0, false);
				p.mediumDistance = 1.0;
			} else {
				p.diffuseAlbedo = UnpackRgb10(w0, true);
			}
			p.f0 = UnpackRgb10(record[at + 1], true);
			basisOf[i] = Field(record[at + 1], kSlabBasisShift, 2);
			p.f90 = UnpackRgb10(record[at + 2], false);
			p.roughness = FromUnorm(record[at + 3], 16);
			p.diffuseRoughness = p.hasMedium ? 0.0 : FromUnorm(record[at + 3] >> 16, 16);
			at += kRecordSlabWords;
			if (IsRegisteredKindId(kind)) {
				const uint32_t recordWords = PayloadWords(kind) - kRecordSlabWords;
				for (uint32_t k = 0; k < recordWords; ++k) {
					p.kindRecord[k] = record[at + k];
				}
				at += recordWords;
			}
		}
		std::vector<Vec3> bases{ basis0 };
		need(h.extraBases * kRecordBasisWords);
		for (uint32_t b = 0; b < h.extraBases; ++b) {
			const uint32_t w = record[at++];
			bases.push_back(OctDecode({ FromSnorm16(w), FromSnorm16(w >> 16) }));
		}
		for (uint32_t i = 0; i < n; ++i) {
			if (basisOf[i] >= bases.size()) {
				throw std::invalid_argument("DecodeSurface: a basis index past the table");
			}
			s.extras[i].normal = bases[basisOf[i]];
		}
		// The extensions: one glint per flagged closure without the table, else the table's entries in order.
		const auto read = [&](uint32_t closure, uint32_t kind) {
			const uint32_t words = ExtensionWords(kind);
			need(words);
			RecordExtension e;
			e.kind = static_cast<ExtensionKind>(kind);
			for (uint32_t k = 0; k < words; ++k) {
				e.words[k] = record[at + k];
			}
			at += words;
			const uint32_t strengthWord = e.kind == ExtensionKind::Glint ? 1u : 0u;
			e.strength = FromUnorm(e.words[strengthWord] >> kStrengthShift, 6);
			e.words[strengthWord] &= ~kStrengthMask;
			if (closure >= n || !extended[closure]) {
				throw std::invalid_argument("DecodeSurface: an extension on a closure whose payload has no extension bit");
			}
			s.extras[closure].extensions.push_back(e);
		};
		if (!h.extensionTable) {
			for (uint32_t i = 0; i < n; ++i) {
				if (extended[i]) {
					read(i, static_cast<uint32_t>(ExtensionKind::Glint));
				}
			}
		} else {
			need(kRecordExtensionTableWords);
			const uint32_t table = record[at++];
			const uint32_t count = Field(table, 0, kTableCountBits);
			if (count == 0 || count > kRecordMaxExtensions) {
				throw std::invalid_argument("DecodeSurface: bad extension table count");
			}
			for (uint32_t e = 0; e < count; ++e) {
				const uint32_t entry = Field(table, kTableEntryShift + kTableEntryBits * e, kTableEntryBits);
				read(Field(entry, 0, 2), Field(entry, 2, kKindBits));
			}
		}
		return s;
	}

} // namespace slab
