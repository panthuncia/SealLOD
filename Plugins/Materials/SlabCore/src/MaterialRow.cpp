#include "SlabCore/MaterialRow.h"

#include <algorithm>

#include "SlabCore/MaterialNodeDefs.h"
#include "SlabCore/MaterialReference.h"
#include "SlabCore/SlabKinds.h"
#include "SlabCore/SlabReference.h"
#include "SlabCore/SlabKindIds.h"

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

	bool GraphHasSpecularTransmission(const MaterialGraph& graph) {
		const ExtensionSchemaId schema = FindExtensionSchema(static_cast<ExtensionKind>(kSpecularTransmissionExtensionId));
		if (schema == kInvalid) return false;
		// A node whose weight (input 1, after `in`) is a literal at most 0 transmits nothing: it stays in its bucket (glTF's
		// KHR_materials_transmission at factor 0 is the base material).
		const auto has = [&](const GraphBody& body) {
			return std::any_of(body.nodes.begin(), body.nodes.end(), [&](const Node& node) {
				if (node.cls != NodeClass::Extension || node.def != schema) return false;
				if (node.inputCount < 2) return true;
				const Input& weight = body.inputs[node.firstInput + 1];
				return weight.source != InputSource::Literal || weight.literal >= graph.literals.size() || graph.literals[weight.literal].f[0] > 0.0;
			});
		};
		if (has(graph.body)) return true;
		return std::any_of(graph.functions.begin(), graph.functions.end(), [&](const auto& function) { return has(function.body); });
	}

	AlphaMode RenderedAlphaMode(const MaterialGraph& graph) {
		if (graph.outputs.alphaMode == AlphaMode::Opaque && GraphHasSpecularTransmission(graph)) return AlphaMode::Blend;
		return graph.outputs.alphaMode;
	}

	MaterialRayThrough DeriveRayThrough(const MaterialGraph& graph, const ProviderRegistry& registry) {
		MaterialRayThrough through;
		if (!GraphHasSpecularTransmission(graph)) return through;
		through.transmits = true;
		through.transmission = Splat(0.92); // clear thin glass: two interfaces at F0 0.04
		const LinkResult link = Link(graph, registry);
		ReferenceInputs inputs;
		inputs.texels = [](const TextureQuery&) -> std::optional<std::array<double, 4>> { return std::array<double, 4>{ 1.0, 1.0, 1.0, 1.0 }; };
		MaterialReference reference(graph, link, std::move(inputs));
		const ReferenceMaterial material = reference.EvaluateMaterial();
		if (material.proxy) return through;
		const ExtensionKind transmissionKind = static_cast<ExtensionKind>(kSpecularTransmissionExtensionId);
		const ExtensionKind interiorKind = static_cast<ExtensionKind>(kInteriorExtensionId);
		for (const ReferenceClosure& closure : material.closures) {
			const SurfaceExtension* transmission = nullptr;
			const SurfaceExtension* interior = nullptr;
			for (const SurfaceExtension& e : closure.extensions) {
				if (e.kind == transmissionKind) transmission = &e;
				if (e.kind == interiorKind) interior = &e;
			}
			if (!transmission) continue;
			const SurfaceInterior t = KindOf(*transmission).Interior(*transmission);
			const Vec3 f0 = closure.parameters.f0;
			const double f = std::clamp((f0.x + f0.y + f0.z) / 3.0, 0.0, 1.0);
			through.thick = false;
			through.sigmaA = Splat(0.0);
			if (interior) {
				const SurfaceInterior volume = KindOf(*interior).Interior(*interior);
				through.thick = volume.hasVolume;
				if (through.thick) through.sigmaA = volume.sigmaA;
			}
			through.transmission = t.specularTransmission * ((1.0 - f) * (through.thick ? 1.0 : 1.0 - f));
			through.evaluated = true;
			break;
		}
		return through;
	}

	MaterialRowTraits DeriveMaterialRowTraits(const MaterialGraph& graph) {
		MaterialRowTraits traits;
		traits.alphaMode = RenderedAlphaMode(graph);
		traits.twoSided = graph.outputs.twoSided;
		traits.displacement = graph.outputs.displacement.Valid();
		traits.transmits = GraphHasSpecularTransmission(graph);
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
