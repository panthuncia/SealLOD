#include "SlabCore/MaterialRow.h"

#include <algorithm>

#include "SlabCore/MaterialNodeDefs.h"

namespace slab::mg {

	namespace {

		// The colour spaces the images of function `index` read its parameter `parameter` (a file) in, through the functions it
		// passes it on to (a validated graph's calls do not recurse).
		void ParameterImageSpaces(const MaterialGraph& graph, uint32_t index, uint32_t parameter, std::vector<ColorSpace>& spaces) {
			if (index >= graph.functions.size()) return;
			const GraphBody& body = graph.functions[index].body;
			for (const Node& node : body.nodes) {
				for (uint32_t i = 0; i < node.inputCount; ++i) {
					const Input& in = body.inputs[node.firstInput + i];
					if (in.source != InputSource::Connection || in.port.node >= body.nodes.size()) continue;
					const Node& source = body.nodes[in.port.node];
					if (source.cls != NodeClass::Parameter || source.def != parameter) continue;
					if (node.cls == NodeClass::Call) {
						if (node.def < index) ParameterImageSpaces(graph, node.def, i, spaces);
					} else if (std::find(spaces.begin(), spaces.end(), node.colorSpace) == spaces.end()) {
						spaces.push_back(node.colorSpace);
					}
				}
			}
		}

	} // namespace

	MaterialRowTraits DeriveMaterialRowTraits(const MaterialGraph& graph) {
		MaterialRowTraits traits;
		traits.alphaMode = graph.outputs.alphaMode;
		traits.twoSided = graph.outputs.twoSided;
		traits.displacement = graph.outputs.displacement.Valid();
		const auto scan = [&](const GraphBody& body) {
			for (const Node& node : body.nodes) {
				const bool geomprop =
					node.cls == NodeClass::External && node.def != kInvalid && node.def < NodeDefs().size() &&
					(GetNodeDef(node.def).node == "geompropvalue" || GetNodeDef(node.def).node == "geompropvalueuniform");
				for (uint32_t i = 0; i < node.inputCount; ++i) {
					const Input& in = body.inputs[node.firstInput + i];
					if (in.source != InputSource::Literal || in.literal >= graph.literals.size()) continue;
					const Value& value = graph.literals[in.literal];
					if (geomprop && value.type == BaseType::String && !value.s.empty()) {
						if (std::find(traits.streams.begin(), traits.streams.end(), value.s) == traits.streams.end()) traits.streams.push_back(value.s);
						continue;
					}
					if (value.type != BaseType::Filename || value.s.empty()) continue;
					std::vector<ColorSpace> spaces;
					if (node.cls == NodeClass::Call) ParameterImageSpaces(graph, node.def, i, spaces);
					if (spaces.empty()) spaces.push_back(node.colorSpace);
					for (const ColorSpace space : spaces) {
						MaterialRowImage image{ value.s, space };
						if (std::find(traits.images.begin(), traits.images.end(), image) == traits.images.end()) traits.images.push_back(std::move(image));
					}
				}
			}
		};
		scan(graph.body);
		for (const GraphFunction& function : graph.functions) scan(function.body);
		return traits;
	}

	bool CoverageRowMicromapEligible(const Program& program, const CoverageRow& row) {
		// No `row.test` term: a mask whose coverage is constant (class Opaque, untested row) still bakes, to an all-opaque micromap
		// that keeps the ray any-hit off its triangles.
		return program.alphaMode == AlphaMode::Mask && program.coverage.cls != CoverageClass::Programmable &&
			row.reads.size() <= kMaxCoverageReads;
	}

} // namespace slab::mg
