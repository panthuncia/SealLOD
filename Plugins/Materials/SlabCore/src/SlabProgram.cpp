#include "SlabCore/SlabProgram.h"

#include <cstring>
#include <set>
#include <tuple>

namespace slab {

	namespace {

		class Fnv1a {
		public:
			void Bytes(const void* data, size_t size) {
				const auto* bytes = static_cast<const uint8_t*>(data);
				for (size_t i = 0; i < size; ++i) {
					m_hash ^= bytes[i];
					m_hash *= 0x100000001b3ull;
				}
			}
			template <typename T> void Pod(const T& value) { Bytes(&value, sizeof(T)); }
			void U32(uint32_t v) { Pod(v); }
			void F64(double v) {
				// +0 and -0 hash alike.
				if (v == 0.0) {
					v = 0.0;
				}
				Pod(v);
			}
			void String(const std::string& s) {
				U32(static_cast<uint32_t>(s.size()));
				Bytes(s.data(), s.size());
			}
			uint64_t Value() const { return m_hash; }

		private:
			uint64_t m_hash = 0xcbf29ce484222325ull;
		};

		void HashTopologyValue(Fnv1a& h, const SlabGraph& graph, const ValueNode& v) {
			h.U32(static_cast<uint32_t>(v.op));
			h.U32(v.components);
			for (ValueId arg : v.args) {
				h.U32(arg);
			}
			if (v.op == ValueOp::Texture) {
				h.U32(v.texture);
				for (uint32_t c = 0; c < v.components; ++c) {
					h.U32(v.channels[c]);
				}
				h.U32(v.uvSet);
				h.U32(v.uvTransform.IsIdentity() ? 0u : 1u);
				if (v.texture < graph.textures.size()) {
					h.U32(static_cast<uint32_t>(graph.textures[v.texture].usage));
					h.U32(static_cast<uint32_t>(graph.textures[v.texture].colorSpace));
				}
			}
		}

		void HashNormal(Fnv1a& h, const SlabGraph& graph, const NormalInput& n, bool instance) {
			h.U32(n.texture);
			if (!n.HasMap()) {
				return;
			}
			for (uint8_t c : n.channels) {
				h.U32(c);
			}
			h.U32((n.reconstructZ ? 1u : 0u) | (n.invertGreen ? 2u : 0u) | (n.negate ? 4u : 0u));
			h.U32(static_cast<uint32_t>(n.space));
			h.U32(n.uvSet);
			h.U32(n.uvTransform.IsIdentity() ? 0u : 1u);
			if (n.texture < graph.textures.size()) {
				h.U32(static_cast<uint32_t>(graph.textures[n.texture].colorSpace));
			}
			if (instance) {
				h.F64(n.scale);
				h.F64(n.uvTransform.offset[0]);
				h.F64(n.uvTransform.offset[1]);
				h.F64(n.uvTransform.scale[0]);
				h.F64(n.uvTransform.scale[1]);
				h.F64(n.uvTransform.rotation);
			}
		}

		void HashSlab(Fnv1a& h, const SlabGraph& graph, const SlabDesc& s, bool instance) {
			h.U32(static_cast<uint32_t>(s.kind));
			if (instance) {
				// A registered kind's record is a per-material constant: an instance's, not the program's.
				for (uint32_t word : s.kindRecord) h.U32(word);
			}
			for (ValueId id : s.Inputs()) {
				h.U32(id);
			}
			HashNormal(h, graph, s.normal, instance);
		}

		bool IsZeroConstant(const SlabGraph& graph, ValueId id) {
			if (id >= graph.values.size() || graph.values[id].op != ValueOp::Constant) {
				return false;
			}
			const ValueNode& v = graph.values[id];
			for (uint32_t c = 0; c < v.components; ++c) {
				if (v.constant[c] != 0.0) {
					return false;
				}
			}
			return true;
		}

		// Marks every value reachable from `id`.
		void MarkValue(const SlabGraph& graph, ValueId id, std::vector<bool>& live) {
			if (id >= graph.values.size() || live[id]) {
				return;
			}
			live[id] = true;
			for (ValueId arg : graph.values[id].args) {
				MarkValue(graph, arg, live);
			}
		}

	} // namespace

	uint64_t TopologyHash(const SlabGraph& graph) {
		Fnv1a h;
		h.U32(kSlabProgramCompilerVersion);
		h.U32(static_cast<uint32_t>(graph.values.size()));
		for (const ValueNode& v : graph.values) {
			HashTopologyValue(h, graph, v);
		}
		h.U32(static_cast<uint32_t>(graph.slabs.size()));
		for (const SlabDesc& s : graph.slabs) {
			HashSlab(h, graph, s, false);
		}
		h.U32(static_cast<uint32_t>(graph.nodes.size()));
		for (const SurfaceNode& n : graph.nodes) {
			h.U32(static_cast<uint32_t>(n.kind));
			h.U32(n.slab);
			h.U32(n.a);
			h.U32(n.b);
			h.U32(n.weight);
			h.U32(n.thickness);
		}
		h.U32(graph.root);
		h.U32(graph.ambientOcclusion);
		h.U32(static_cast<uint32_t>(graph.visibility.alphaMode));
		h.U32(graph.visibility.twoSided ? 1u : 0u);
		return h.Value();
	}

	uint64_t InstanceHash(const SlabGraph& graph) {
		Fnv1a h;
		h.Pod(TopologyHash(graph));
		for (const ValueNode& v : graph.values) {
			if (v.op == ValueOp::Constant) {
				for (uint32_t c = 0; c < v.components; ++c) {
					h.F64(v.constant[c]);
				}
			} else if (v.op == ValueOp::Texture) {
				h.F64(v.uvTransform.offset[0]);
				h.F64(v.uvTransform.offset[1]);
				h.F64(v.uvTransform.scale[0]);
				h.F64(v.uvTransform.scale[1]);
				h.F64(v.uvTransform.rotation);
			}
		}
		for (const TextureBinding& t : graph.textures) {
			h.String(t.sourcePath);
			h.Pod(t.hostHandle);
		}
		for (const SlabDesc& s : graph.slabs) {
			HashNormal(h, graph, s.normal, true);
		}
		h.F64(graph.visibility.alphaCutoff);
		return h.Value();
	}

	ProgramInfo AnalyzeProgram(const SlabGraph& graph) {
		ProgramInfo info;
		info.topologyHash = TopologyHash(graph);
		info.slabCount = static_cast<uint32_t>(graph.slabs.size());
		info.surfaceNodeCount = static_cast<uint32_t>(graph.nodes.size());

		// Live values: those reachable from the slabs the root uses, the coverage weight and occlusion.
		std::vector<bool> live(graph.values.size(), false);
		std::vector<bool> liveSlab(graph.slabs.size(), false);
		if (graph.root < graph.nodes.size()) {
			std::vector<bool> reached(graph.nodes.size(), false);
			reached[graph.root] = true;
			for (uint32_t i = static_cast<uint32_t>(graph.nodes.size()); i-- > 0;) {
				if (!reached[i]) {
					continue;
				}
				const SurfaceNode& n = graph.nodes[i];
				for (NodeId child : { n.a, n.b }) {
					if (child < i) {
						reached[child] = true;
					}
				}
				MarkValue(graph, n.weight, live);
				MarkValue(graph, n.thickness, live);
				if (n.kind == NodeKind::Slab && n.slab < graph.slabs.size()) {
					liveSlab[n.slab] = true;
				}
			}
		}
		for (uint32_t s = 0; s < graph.slabs.size(); ++s) {
			if (!liveSlab[s]) {
				continue;
			}
			const SlabDesc& d = graph.slabs[s];
			for (ValueId id : d.Inputs()) {
				MarkValue(graph, id, live);
			}
			if (!IsZeroConstant(graph, d.emission)) {
				info.hasEmission = true;
			}
			if (d.normal.HasMap()) {
				info.hasNormalMap = true;
				info.objectSpaceNormalMap = info.objectSpaceNormalMap || d.normal.space == NormalSpace::Object;
				info.uvSetMask |= 1u << (d.normal.uvSet & 31u);
				++info.textureSampleCount;
			}
		}
		if (graph.ambientOcclusion != kInvalidId) {
			info.hasAmbientOcclusion = true;
			MarkValue(graph, graph.ambientOcclusion, live);
		}

		// Distinct texture samples: one per (texture, uv set, transform); channel selection reuses the sample.
		std::set<std::tuple<uint32_t, uint32_t, double, double, double, double, double>> samples;
		for (uint32_t i = 0; i < graph.values.size(); ++i) {
			const ValueNode& v = graph.values[i];
			if (!live[i] || v.op != ValueOp::Texture) {
				continue;
			}
			info.uvSetMask |= 1u << (v.uvSet & 31u);
			const UvTransform& t = v.uvTransform;
			samples.insert({ v.texture, v.uvSet, t.offset[0], t.offset[1], t.scale[0], t.scale[1], t.rotation });
		}
		info.textureSampleCount += static_cast<uint32_t>(samples.size());
		return info;
	}

} // namespace slab
