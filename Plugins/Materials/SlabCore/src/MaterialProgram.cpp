#include "SlabCore/MaterialProgram.h"

#include <algorithm>
#include <bit>
#include <cstring>
#include <sstream>
#include <stdexcept>

namespace slab::mg {

	std::string ProgramHash::Hex() const {
		static const char *kDigits = "0123456789abcdef";
		std::string s(16, '0');
		for (int i = 0; i < 16; ++i) {
			s[15 - i] = kDigits[(value >> (4 * i)) & 0xf];
		}
		return s;
	}

	const char *ConstantClassName(ConstantClass cls) {
		switch (cls) {
		case ConstantClass::MaterialConstant:
			return "material";
		case ConstantClass::PerFrameDynamic:
			return "per-frame";
		case ConstantClass::PerInstance:
			return "per-instance";
		}
		return "?";
	}

	const char *SliceOutputName(SliceOutput output) {
		switch (output) {
		case SliceOutput::Surface:
			return "surface";
		case SliceOutput::Coverage:
			return "coverage";
		case SliceOutput::Displacement:
			return "displacement";
		case SliceOutput::Occlusion:
			return "occlusion";
		case SliceOutput::Blend:
			return "blend";
		case SliceOutput::SurfaceLite:
			return "surfacelite";
		}
		return "?";
	}

	const char *CoverageClassName(CoverageClass cls) {
		switch (cls) {
		case CoverageClass::Opaque:
			return "0 opaque";
		case CoverageClass::Canonical:
			return "1 canonical";
		case CoverageClass::Bakeable:
			return "2 bakeable";
		case CoverageClass::Programmable:
			return "3 programmable";
		}
		return "?";
	}

	// --- Constant layout --------------------------------------------------------------------------------------------------

	namespace {
		uint32_t MatrixRows(BaseType type) { return type == BaseType::Matrix33 ? 3u : (type == BaseType::Matrix44 ? 4u : 0u); }

		// 32-bit words of a non-matrix slot.
		uint32_t SlotWords(BaseType type) {
			if (type == BaseType::Integer || type == BaseType::Boolean) {
				return 1;
			}
			const uint32_t n = FloatComponents(type);
			if (n == 0 || n > 4) {
				throw std::invalid_argument(std::string("a constant slot cannot hold ") + TypeName(type));
			}
			return n;
		}
	} // namespace

	uint32_t ConstantSlotSize(BaseType type) {
		const uint32_t rows = MatrixRows(type);
		return rows ? rows * 16u : SlotWords(type) * 4u;
	}

	std::vector<uint32_t> PackConstantLayout(std::span<const BaseType> types, uint32_t &size) {
		std::vector<uint8_t> rows; // bit w: word w of the row is taken
		std::vector<uint32_t> offsets;
		offsets.reserve(types.size());
		for (BaseType type : types) {
			const uint32_t matrixRows = MatrixRows(type);
			if (matrixRows) {
				// Whole rows, appended: a matrix row is one float4.
				offsets.push_back(static_cast<uint32_t>(rows.size()) * 16u);
				rows.insert(rows.end(), matrixRows, uint8_t(0xf));
				continue;
			}
			const uint32_t words = SlotWords(type);
			const uint8_t mask = static_cast<uint8_t>((1u << words) - 1u);
			bool placed = false;
			for (uint32_t r = 0; r < rows.size() && !placed; ++r) {
				for (uint32_t w = 0; w + words <= 4; ++w) {
					const uint8_t m = static_cast<uint8_t>(mask << w);
					if ((rows[r] & m) == 0) {
						rows[r] |= m;
						offsets.push_back(r * 16u + w * 4u);
						placed = true;
						break;
					}
				}
			}
			if (!placed) {
				offsets.push_back(static_cast<uint32_t>(rows.size()) * 16u);
				rows.push_back(mask);
			}
		}
		size = static_cast<uint32_t>(rows.size()) * 16u;
		return offsets;
	}

	std::vector<uint8_t> EncodeConstantBlock(const ConstantLayout &layout, std::span<const Value> values) {
		if (values.size() != layout.slots.size()) {
			throw std::invalid_argument("EncodeConstantBlock: one value per slot");
		}
		std::vector<uint8_t> block(layout.size, 0);
		const auto put = [&](uint32_t offset, uint32_t bits) {
			if (offset + 4 > block.size()) {
				throw std::invalid_argument("EncodeConstantBlock: a slot outside the block");
			}
			std::memcpy(block.data() + offset, &bits, 4);
		};
		for (size_t s = 0; s < layout.slots.size(); ++s) {
			const ConstantSlot &slot = layout.slots[s];
			const Value &v = values[s];
			if (v.type != slot.type) {
				throw std::invalid_argument("EncodeConstantBlock: slot " + slot.name + " is " + TypeName(slot.type) + ", the value " + TypeName(v.type));
			}
			if (slot.type == BaseType::Integer) {
				put(slot.offset, std::bit_cast<uint32_t>(v.i));
			} else if (slot.type == BaseType::Boolean) {
				put(slot.offset, v.b ? 1u : 0u);
			} else if (const uint32_t rows = MatrixRows(slot.type)) {
				for (uint32_t r = 0; r < rows; ++r) {
					for (uint32_t c = 0; c < rows; ++c) {
						put(slot.offset + r * 16u + c * 4u, std::bit_cast<uint32_t>(static_cast<float>(v.f[r * rows + c])));
					}
				}
			} else {
				for (uint32_t c = 0; c < v.Components(); ++c) {
					put(slot.offset + c * 4u, std::bit_cast<uint32_t>(static_cast<float>(v.f[c])));
				}
			}
		}
		return block;
	}

	std::vector<Value> DecodeConstantBlock(const ConstantLayout &layout, std::span<const uint8_t> block) {
		std::vector<Value> values;
		values.reserve(layout.slots.size());
		const auto get = [&](uint32_t offset) {
			if (offset + 4 > block.size()) {
				throw std::invalid_argument("DecodeConstantBlock: the block is shorter than the layout");
			}
			uint32_t bits = 0;
			std::memcpy(&bits, block.data() + offset, 4);
			return bits;
		};
		for (const ConstantSlot &slot : layout.slots) {
			Value v = Value::Of(slot.type);
			if (slot.type == BaseType::Integer) {
				v.i = std::bit_cast<int32_t>(get(slot.offset));
			} else if (slot.type == BaseType::Boolean) {
				v.b = get(slot.offset) != 0;
			} else if (const uint32_t rows = MatrixRows(slot.type)) {
				for (uint32_t r = 0; r < rows; ++r) {
					for (uint32_t c = 0; c < rows; ++c) {
						v.f[r * rows + c] = std::bit_cast<float>(get(slot.offset + r * 16u + c * 4u));
					}
				}
			} else {
				for (uint32_t c = 0; c < v.Components(); ++c) {
					v.f[c] = std::bit_cast<float>(get(slot.offset + c * 4u));
				}
			}
			values.push_back(std::move(v));
		}
		return values;
	}

	// --- Program ----------------------------------------------------------------------------------------------------------

	const ProgramSlice *Program::FindSlice(std::string_view name) const {
		for (const ProgramSlice &s : slices) {
			if (s.name == name) {
				return &s;
			}
		}
		return nullptr;
	}

	const ProgramFit *Program::FindFit(std::string_view preset) const {
		for (const ProgramFit &f : fits) {
			if (f.preset == preset) {
				return &f;
			}
		}
		return nullptr;
	}

	MaterialGraph InstantiateProgram(const Program &program, const Instance &instance, InstanceValues which) {
		if (instance.program != program.hash) {
			throw std::invalid_argument("InstantiateProgram: the instance is of program " + instance.program.Hex() + ", not " + program.hash.Hex());
		}
		const ConstantLayout &layout = program.Constants();
		if (instance.values.size() != layout.slots.size() || instance.bindings.size() != program.roles.size()) {
			throw std::invalid_argument("InstantiateProgram: the instance does not match the program's layout");
		}
		MaterialGraph g = program.canonical;
		const std::vector<Value> values = which == InstanceValues::Exact ? instance.values : DecodeConstantBlock(layout, instance.block);
		for (size_t s = 0; s < layout.slots.size(); ++s) {
			for (uint32_t literal : layout.slots[s].literals) {
				g.literals.at(literal) = values[s];
			}
		}
		for (size_t r = 0; r < program.roles.size(); ++r) {
			const RoleBinding &b = instance.bindings[r];
			for (const RoleUse &use : program.roles[r].uses) {
				Value &v = g.literals.at(use.literal);
				switch (use.field) {
				case RoleUse::Field::File:
					v.s = b.file;
					break;
				case RoleUse::Field::UAddressMode:
					v.s = b.uaddressmode;
					break;
				case RoleUse::Field::VAddressMode:
					v.s = b.vaddressmode;
					break;
				case RoleUse::Field::FilterType:
					v.s = b.filtertype;
					break;
				}
			}
		}
		return g;
	}

	std::string DescribeProgram(const Program &p) {
		std::ostringstream out;
		out << "program " << p.hash.Hex() << " (" << p.canonical.name << ")\n";
		out << "  nodes " << p.statistics.canonicalNodes << " (source " << p.statistics.sourceNodes << ", calls inlined " << p.statistics.inlinedCalls
			<< ", folded " << p.statistics.folded << ", endpoints " << p.statistics.endpoints << ", merged " << p.statistics.merged << ")\n";
		out << "  alpha " << AlphaModeName(p.alphaMode) << (p.twoSided ? " two-sided" : "") << ", coverage class " << CoverageClassName(p.coverage.cls);
		if (!p.coverage.reason.empty()) {
			out << " (" << p.coverage.reason << ")";
		}
		out << "\n";
		const SurfaceShape &s = p.surface;
		out << "  surface: closures " << s.closures << ", covers " << s.covers << ", layers " << s.layers << ", mixes " << s.mixes << ", extra bases "
			<< s.extraBases << ", glints " << s.glints << (s.customSurfaces ? ", custom surfaces " + std::to_string(s.customSurfaces) : std::string()) << ", kinds 0x" << std::hex << s.kinds << std::dec << ", record " << s.recordBytes << " B"
			<< (s.maySimple ? ", may be simple" : "") << (s.exceedsRecord ? ", exceeds layout 7" : "") << "\n";
		for (uint32_t c = 0; c < kConstantClassCount; ++c) {
			const ConstantLayout &l = p.layouts[c];
			if (l.slots.empty()) {
				continue;
			}
			out << "  " << ConstantClassName(static_cast<ConstantClass>(c)) << " block " << l.size << " B:";
			for (const ConstantSlot &slot : l.slots) {
				out << " " << slot.offset << ":" << TypeName(slot.type);
			}
			out << "\n";
		}
		out << "  roles " << p.roles.size() << "\n";
		for (const ProgramSlice &sl : p.slices) {
			if (!sl.present) {
				continue;
			}
			out << "  slice " << sl.name << ": nodes " << sl.nodes << ", samples " << sl.samples << ", requirements 0x" << std::hex << sl.requirements.bits
				<< std::dec;
			for (const std::string &st : sl.requirements.streams) {
				out << " " << st;
			}
			out << ", slots " << sl.slots.size() << ", roles " << sl.roles.size() << "\n";
		}
		if (p.derivatives.dualNodes > 0 || !p.derivatives.consumers.empty()) {
			out << "  derivatives: consumers " << p.derivatives.consumers.size() << ", dual nodes " << p.derivatives.dualNodes << ", three-point "
				<< p.derivatives.finiteNodes << ", subgraphs " << p.derivatives.threePointSubgraphs << ", seeds";
			for (const std::string &seed : p.derivatives.seeds) {
				out << " " << seed;
			}
			out << "\n";
		}
		for (const ProgramFit &f : p.fits) {
			out << "  fit " << f.preset << " (" << f.budget.closures << "/" << f.budget.covers << "/" << f.budget.recordBytes << " B): " << f.plan.Describe()
				<< ", record " << f.recordBytes << " B" << (f.plan.withinBudget ? "" : ", over budget") << "\n";
		}
		if (p.fitted) {
			out << "  fit surfacelite: " << p.surfaceLite.plan.Describe() << ", record " << p.surfaceLite.recordBytes << " B\n";
		}
		for (const ProgramOverlayFit &o : p.overlayFits) {
			out << "  overlay " << o.source << " " << o.preset << ": " << o.plan.Describe() << (o.plan.endpointExact ? "" : ", endpoints inexact") << "\n";
		}
		if (p.family.valid) {
			out << "  family " << p.family.function << "@" << p.family.version << " id " << std::hex << p.family.id << std::dec << " mask 0x" << std::hex
				<< p.family.presentMask << std::dec << " of " << p.family.optionalInputs.size() << ", maximal " << p.family.maximal.Hex() << "\n";
		}
		return out.str();
	}

} // namespace slab::mg
