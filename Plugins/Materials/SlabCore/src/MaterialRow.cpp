#include "SlabCore/MaterialRow.h"

#include <algorithm>

namespace slab::mg {

	MaterialRowTraits DeriveMaterialRowTraits(const MaterialGraph& graph) {
		MaterialRowTraits traits;
		traits.alphaMode = graph.outputs.alphaMode;
		traits.twoSided = graph.outputs.twoSided;
		traits.displacement = graph.outputs.displacement.Valid();
		const auto scan = [&](const GraphBody& body) {
			for (const Node& node : body.nodes) {
				for (uint32_t i = 0; i < node.inputCount; ++i) {
					const Input& in = body.inputs[node.firstInput + i];
					if (in.source != InputSource::Literal || in.literal >= graph.literals.size()) continue;
					const Value& value = graph.literals[in.literal];
					if (value.type != BaseType::Filename || value.s.empty()) continue;
					MaterialRowImage image{ value.s, node.colorSpace };
					if (std::find(traits.images.begin(), traits.images.end(), image) == traits.images.end()) traits.images.push_back(std::move(image));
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
