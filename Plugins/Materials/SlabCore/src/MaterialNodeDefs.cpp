#include "SlabCore/MaterialNodeDefs.h"

#include <stdexcept>
#include <unordered_map>

#include "MaterialNodeDefs.inc"

namespace slab::mg {

	namespace {
		constexpr const char* kOpNames[] = {
			"absval", "acos", "add", "and", "artistic_ior", "asin", "atan2", "blackbody", "burn", "ceil", "cellnoise2d", "cellnoise3d",
			"chiang_hair_absorption_from_color", "chiang_hair_roughness", "clamp", "combine2", "combine3", "combine4", "constant", "convert", "cos",
			"creatematrix", "crossproduct", "deon_hair_absorption_from_melanin", "determinant", "difference", "disjointover", "divide", "dodge",
			"dot", "dotproduct", "exp", "extract", "flake2d", "flake3d", "floor", "fract", "fractal2d", "fractal3d", "hsvtorgb", "ifequal",
			"ifgreater", "ifgreatereq", "in", "inside", "invert", "invertmatrix", "ln", "luminance", "magnitude", "mask", "matte", "max", "min",
			"minus", "mix", "modulo", "multiply", "noise2d", "noise3d", "normalize", "normalmap", "not", "or", "out", "outside", "over", "plus",
			"power", "premult", "ramplr", "ramptb", "remap", "rgbtohsv", "rotate2d", "rotate3d", "roughness_anisotropy", "roughness_dual", "round",
			"screen", "sign", "sin", "smoothstep", "splitlr", "splittb", "sqrt", "subtract", "tan", "transformmatrix", "transformnormal",
			"transformpoint", "transformvector", "transpose", "unpremult", "worleynoise2d", "worleynoise3d",
			"position", "normal", "tangent", "bitangent", "texcoord", "geomcolor", "geompropvalue", "geompropvalueuniform", "time", "frame",
			"image", "hextiledimage", "hextilednormalmap", "heighttonormal",
			"br_slab", "br_fuzz", "br_mix", "br_weight", "br_layer", "br_external", "br_material", "br_list_count", "br_list_get",
			"br_fold_index", "br_fold_sum", "br_fold_argmax", "br_fold_mix",
			"br_image2darray", "br_image3d", "br_imagecube",
		};
		static_assert(std::size(kOpNames) == static_cast<size_t>(Op::Count), "an Op without a name");

		std::vector<std::string> SplitEnum(std::string_view text) {
			std::vector<std::string> out;
			size_t start = 0;
			while (!text.empty() && start <= text.size()) {
				size_t end = text.find(',', start);
				if (end == std::string_view::npos) {
					end = text.size();
				}
				out.emplace_back(text.substr(start, end - start));
				start = end + 1;
			}
			return out;
		}

		struct Table {
			std::vector<NodeDef> defs;
			std::unordered_map<std::string, NodeDefId> byName;
			std::unordered_map<std::string, std::vector<NodeDefId>> byNode;
		};

		const Table& GetTable() {
			static const Table table = [] {
				Table t;
				t.defs.reserve(std::size(generated::kNodeDefs));
				for (const NodeDefRow& row : generated::kNodeDefs) {
					NodeDef def;
					def.name = row.name;
					def.node = row.node;
					def.group = row.group;
					def.library = row.library;
					def.cls = row.cls;
					def.op = OpFromName(row.node);
					def.version = row.version;
					def.isDefaultVersion = row.isDefaultVersion;
					for (uint32_t k = 0; k < row.inputCount; ++k) {
						const NodeDefInputRow& in = generated::kInputs[row.firstInput + k];
						NodeDefInput input;
						input.name = in.name;
						input.type = ParseType(in.type);
						input.uniform = in.uniform;
						input.defaultGeomprop = in.defaultGeomprop;
						input.enumValues = SplitEnum(in.enumValues);
						const std::optional<Value> parsed = ParseValue(input.type, in.value);
						input.defaultValue = parsed ? *parsed : Value::Of(input.type);
						def.inputs.push_back(std::move(input));
					}
					for (uint32_t k = 0; k < row.outputCount; ++k) {
						const NodeDefOutputRow& out = generated::kOutputs[row.firstOutput + k];
						def.outputs.push_back({ std::string(out.name), ParseType(out.type) });
					}
					const NodeDefId id = static_cast<NodeDefId>(t.defs.size());
					t.byName.emplace(def.name, id);
					t.byNode[def.node].push_back(id);
					t.defs.push_back(std::move(def));
				}
				return t;
			}();
			return table;
		}
	} // namespace

	const char* OpName(Op op) {
		const size_t i = static_cast<size_t>(op);
		return i < std::size(kOpNames) ? kOpNames[i] : "unknown";
	}

	Op OpFromName(std::string_view node) {
		static const std::unordered_map<std::string_view, Op> map = [] {
			std::unordered_map<std::string_view, Op> m;
			for (size_t i = 0; i < std::size(kOpNames); ++i) {
				m.emplace(kOpNames[i], static_cast<Op>(i));
			}
			return m;
		}();
		const auto it = map.find(node);
		return it == map.end() ? Op::Unknown : it->second;
	}

	uint32_t NodeDef::InputIndex(std::string_view input) const {
		for (uint32_t k = 0; k < inputs.size(); ++k) {
			if (inputs[k].name == input) {
				return k;
			}
		}
		return kInvalid;
	}

	uint32_t NodeDef::OutputIndex(std::string_view output) const {
		for (uint32_t k = 0; k < outputs.size(); ++k) {
			if (outputs[k].name == output) {
				return k;
			}
		}
		return kInvalid;
	}

	std::span<const NodeDef> NodeDefs() { return GetTable().defs; }

	const NodeDef& GetNodeDef(NodeDefId id) {
		const Table& t = GetTable();
		if (id >= t.defs.size()) {
			throw std::out_of_range("GetNodeDef: invalid node definition id");
		}
		return t.defs[id];
	}

	NodeDefId FindNodeDef(std::string_view nodedefName) {
		const Table& t = GetTable();
		const auto it = t.byName.find(std::string(nodedefName));
		return it == t.byName.end() ? kInvalid : it->second;
	}

	NodeDefId ResolveNodeDef(std::string_view node, std::span<const BaseType> outputTypes, std::span<const InputTypeQuery> inputs) {
		const Table& t = GetTable();
		const auto it = t.byNode.find(std::string(node));
		if (it == t.byNode.end()) {
			return kInvalid;
		}
		for (NodeDefId id : it->second) {
			const NodeDef& def = t.defs[id];
			if (!outputTypes.empty()) {
				if (outputTypes.size() != def.outputs.size()) {
					continue;
				}
				bool match = true;
				for (size_t k = 0; k < outputTypes.size(); ++k) {
					match = match && def.outputs[k].type == outputTypes[k];
				}
				if (!match) {
					continue;
				}
			}
			bool match = true;
			for (const InputTypeQuery& q : inputs) {
				const uint32_t k = def.InputIndex(q.name);
				match = match && k != kInvalid && def.inputs[k].type == q.type;
			}
			if (match) {
				return id;
			}
		}
		return kInvalid;
	}

	GeompropSource ParseDefaultGeomprop(std::string_view geomprop) {
		GeompropSource s;
		if (geomprop.size() >= 3 && geomprop.substr(0, 2) == "UV") {
			s.op = Op::Texcoord;
			s.index = std::stoi(std::string(geomprop.substr(2)));
			return s;
		}
		if (geomprop.size() < 2) {
			return s;
		}
		const std::string_view spaceName = geomprop.substr(1);
		const std::optional<Space> space = ParseSpace(spaceName);
		if (!space) {
			return s;
		}
		s.space = *space;
		switch (geomprop[0]) {
		case 'P': s.op = Op::Position; break;
		case 'N': s.op = Op::Normal; break;
		case 'T': s.op = Op::Tangent; break;
		case 'B': s.op = Op::Bitangent; break;
		default: break;
		}
		return s;
	}

} // namespace slab::mg
