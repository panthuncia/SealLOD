#include "Integrations/Terrain/BrTerrainLayerList.h"

#include <algorithm>
#include <atomic>
#include <bit>
#include <mutex>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <ORGMaterials/Graph/MaterialProviders.h>
#include <ORGTerrainRVT/Terrain.h>

#include "Integrations/Materials/Programs/BrProviderResources.h"
#include "Interfaces/IResourceProvider.h"
#include "Render/MemoryIntrospectionAPI.h"
#include "Render/PassBuilders.h"
#include "Render/RenderGraph/ModuleBindings.h"
#include "Render/RenderGraph/RenderGraph.h"
#include "Render/Runtime/UploadTypes.h"
#include "RenderPasses/Base/TypedRenderGraphPass.h"
#include "Resources/Buffers/Buffer.h"

#include <spdlog/spdlog.h>

namespace br::render {

	namespace {

		// The record's fields as terrain_providers.mtlx declares them (orgmrecord), laid out by the materials module's rule.
		constexpr const char* kRecordSchema = "slot:integer, layer:integer, flags:integer, uv_scale:float";
		constexpr uint32_t kStateRows = 4;

		struct Layout {
			uint32_t stride = 0, slot = 0, layer = 0, flags = 0, uvScale = 0;
		};
		const Layout& RecordLayout() {
			static const Layout layout = [] {
				auto fields = org::materials::graph::ParseRecordSchema(kRecordSchema);
				if (!fields) throw std::logic_error("terrain.layers: the record schema does not parse");
				Layout l;
				l.stride = org::materials::graph::LayoutRecord(*fields);
				for (const auto& f : *fields) {
					if (f.name == "slot") l.slot = f.word;
					else if (f.name == "layer") l.layer = f.word;
					else if (f.name == "flags") l.flags = f.word;
					else if (f.name == "uv_scale") l.uvScale = f.word;
				}
				return l;
			}();
			return layout;
		}

		// The published words: written on the owner thread, uploaded by the pass.
		struct Published {
			std::mutex mutex;
			std::vector<uint32_t> records; // header rows then records, 4 words a row
			std::vector<uint32_t> state = std::vector<uint32_t>(kStateRows * 4u, 0u); // unavailable until a set publishes
			uint64_t revision = 1;
			BrTerrainLayerListStatus status;
		};
		Published& Words() {
			static Published published;
			return published;
		}
		std::atomic<uint64_t> g_uploads{ 0 };

		struct Resources {
			std::shared_ptr<org::Buffer> records, state;
			uint64_t uploadedRevision = ~0ull; // under Words().mutex
		};
		std::mutex g_sharedMutex;
		std::weak_ptr<Resources> g_shared;

		std::shared_ptr<Resources> SharedResources() {
			std::scoped_lock lock(g_sharedMutex);
			if (auto held = g_shared.lock()) return held;
			auto r = std::make_shared<Resources>();
			const auto buffer = [](uint32_t rows, const char* name) {
				auto b = org::Buffer::CreateUnmaterializedStructuredBuffer(rhi::ContentLifetime::Persistent, rows, 16, true, false, false, rhi::HeapType::DeviceLocal);
				b->Materialize();
				b->SetName(name);
				org::memory::SetResourceUsageHint(*b, "Terrain layer list");
				return b;
			};
			r->records = buffer(kTerrainLayerListCapacityRows, "Terrain layer list records");
			r->state = buffer(kStateRows, "Terrain layer list state");
			g_shared = r;
			return r;
		}

		class UploadPass final : public org::TypedRenderGraphPass<UploadPass> {
		  public:
			explicit UploadPass(std::shared_ptr<Resources> resources) : m_resources(std::move(resources)) {}

			void Declare(org::PassBuilder& builder) {
				builder.ShaderResource(m_resources->records);
				builder.ShaderResource(m_resources->state);
			}

			// Uploads the published words when they changed since the last upload. The state goes last, so a list never reads
			// as available over records it does not have yet.
			void Update(const org::UpdateExecutionContext&) override {
				Published& p = Words();
				std::scoped_lock lock(p.mutex);
				if (p.revision == m_resources->uploadedRevision) return;
				if (!p.records.empty()) {
					UploadBufferData(p.records.data(), p.records.size() * sizeof(uint32_t), org::runtime::UploadTarget::FromShared(m_resources->records), 0);
				}
				UploadBufferData(p.state.data(), p.state.size() * sizeof(uint32_t), org::runtime::UploadTarget::FromShared(m_resources->state), 0);
				m_resources->uploadedRevision = p.revision;
				g_uploads.fetch_add(1);
			}

			static void Record(org::PassRecordContext&) {}
			void Revision(std::vector<uint64_t>&) const {}

		  private:
			std::shared_ptr<Resources> m_resources;
		};

		class Extension final : public org::IRenderGraphExtension, public org::IResourceProvider {
		  public:
			Extension(bool pass, bool exports, org::ExternalInsertPoint insertPoint)
				: m_pass(pass), m_exports(exports), m_insertPoint(std::move(insertPoint)), m_resources(SharedResources()) {}

			const org::ModuleManifest* GetManifest() const override {
				if (!m_exports) return nullptr;
				static const org::ModuleManifest manifest = [] {
					org::ModuleManifest made;
					made.module = "TerrainLayers";
					for (const auto name : { org::terrain::kLayerListRecordsExport, org::terrain::kLayerListStateExport })
						made.exports.push_back({ std::string(name), org::ResourceKind::Buffer, org::ResourceLifetime::Persistent });
					return made;
				}();
				return &manifest;
			}

			void GatherStructuralPasses(org::RenderGraph&, std::vector<org::ExternalPassDesc>& out) override {
				if (!m_pass) return;
				out.push_back(org::ExternalPassDesc::Render("TerrainLayers::Upload", std::make_shared<UploadPass>(m_resources)).At(m_insertPoint));
			}

			std::shared_ptr<org::Resource> ProvideResource(org::ResourceIdentifier const& key) override {
				if (!m_exports) return nullptr;
				if (key == org::terrain::kLayerListRecordsExport) return m_resources->records;
				if (key == org::terrain::kLayerListStateExport) return m_resources->state;
				return nullptr;
			}

			std::vector<org::ResourceIdentifier> GetSupportedKeys() override {
				if (!m_exports) return {};
				return { std::string(org::terrain::kLayerListRecordsExport), std::string(org::terrain::kLayerListStateExport) };
			}

		  private:
			bool m_pass = false, m_exports = false;
			org::ExternalInsertPoint m_insertPoint;
			std::shared_ptr<Resources> m_resources;
		};

	} // namespace

	void PublishBrTerrainLayerList(const org::terrain::gpu::TerrainSetInfo& set, std::span<const org::terrain::gpu::TerrainRegionInfo> regions,
		std::span<const org::terrain::gpu::TerrainLayerRefInfo> layerRefs, std::span<const org::terrain::gpu::TerrainLayerInfo> layers) {
		const Layout& layout = RecordLayout();
		const uint32_t cells = set.regionCountX * set.regionCountY;
		std::vector<uint32_t> state(kStateRows * 4u, 0u);
		std::vector<uint32_t> records;
		BrTerrainLayerListStatus status;
		status.cells = cells;
		bool available = cells != 0 && set.regionSizeWorld > 0.0f && cells <= regions.size() && !layers.empty();
		if (available) {
			uint32_t recordCount = 0;
			for (uint32_t c = 0; c < cells; ++c) recordCount += regions[set.regionBase + c].layerRefCount;
			const uint64_t rows = uint64_t(cells) + uint64_t(recordCount) * layout.stride;
			if (rows > kTerrainLayerListCapacityRows) {
				spdlog::error("Terrain layer list: {} regions and {} layers need {} rows, over its capacity of {}; the list is unavailable", cells,
					recordCount, rows, kTerrainLayerListCapacityRows);
				available = false;
			} else {
				records.assign(size_t(rows) * 4u, 0u);
				uint32_t k = 0;
				for (uint32_t c = 0; c < cells; ++c) {
					const org::terrain::gpu::TerrainRegionInfo& region = regions[set.regionBase + c];
					records[c * 4u + 0u] = cells + k * layout.stride;
					records[c * 4u + 1u] = region.layerRefCount;
					status.maxRecordsPerCell = (std::max)(status.maxRecordsPerCell, region.layerRefCount);
					for (uint32_t slot = 0; slot < region.layerRefCount; ++slot, ++k) {
						uint32_t* rec = records.data() + size_t(cells + k * layout.stride) * 4u;
						const uint32_t refIndex = set.layerRefBase + region.layerRefStart + slot;
						const uint32_t layerIndex = refIndex < layerRefs.size()
							? (std::min)(set.layerBase + layerRefs[refIndex].layerIndex, uint32_t(layers.size() - 1))
							: 0u;
						rec[layout.slot] = slot;
						rec[layout.layer] = layerIndex;
						rec[layout.flags] = layers[layerIndex].flags;
						rec[layout.uvScale] = std::bit_cast<uint32_t>(layers[layerIndex].uvScale);
					}
				}
				status.records = recordCount;
			}
		}
		if (available) {
			// World-planar over terrain XY = (x, -z): u = (x / size - minX) / countX, v = (-z / size - minY) / countY.
			const float size = set.regionSizeWorld;
			const float cx = float(set.regionCountX), cy = float(set.regionCountY);
			const float u[4] = { 1.0f / (size * cx), 0.0f, 0.0f, -float(set.minRegionX) / cx };
			const float v[4] = { 0.0f, 0.0f, -1.0f / (size * cy), -float(set.minRegionY) / cy };
			state[0] = 1u;
			for (uint32_t i = 0; i < 4; ++i) {
				state[4 + i] = std::bit_cast<uint32_t>(u[i]);
				state[8 + i] = std::bit_cast<uint32_t>(v[i]);
			}
			state[12] = set.regionCountX;
			state[13] = set.regionCountY;
		}
		status.available = available;
		Published& p = Words();
		std::scoped_lock lock(p.mutex);
		p.records = std::move(records);
		p.state = std::move(state);
		++p.revision;
		status.publications = p.revision;
		p.status = status;
		spdlog::info("Terrain layer list: {} ({} regions, {} layers, at most {} a region)", available ? "available" : "unavailable", status.cells,
			status.records, status.maxRecordsPerCell);
	}

	void RegisterBrTerrainLayerListResources() {
		std::vector<org::modules::ShaderInterfaceResource> resources;
		for (const auto name : { org::terrain::kLayerListRecordsExport, org::terrain::kLayerListStateExport })
			resources.push_back({ .name = std::string(name), .access = org::modules::ShaderInterfaceAccess::ShaderResource, .optional = true });
		RegisterBrProviderResourceInterface(std::string(org::terrain::kLayerListResources), std::move(resources));
	}

	std::unique_ptr<org::IRenderGraphExtension> MakeBrTerrainLayerListExtension(bool pass, bool exports, org::ExternalInsertPoint insertPoint) {
		return std::make_unique<Extension>(pass, exports, std::move(insertPoint));
	}

	BrTerrainLayerListStatus BrTerrainLayerListState() {
		Published& p = Words();
		std::scoped_lock lock(p.mutex);
		BrTerrainLayerListStatus s = p.status;
		s.uploads = g_uploads.load();
		return s;
	}

} // namespace br::render
