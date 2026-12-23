#include "Integrations/DemoSplats/BrDemoSplats.h"

#include <array>
#include <atomic>
#include <bit>
#include <limits>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <utility>

#include <BasicRenderer/Assets/Texture.h>
#include <BasicRenderer/Assets/TexturePipeline.h>
#include <BasicRenderer/Extensions/FrameEpochs.h>
#include <BasicRenderer/Pipeline/PipelineRecipe.h>
#include <ORGClusterLOD/Runtime/CLodAnchors.h>
#include <ORGMaterials/ProviderLibrary.h>
#include <ORGMaterials/Graph/MaterialProviders.h>

#include "Integrations/Materials/Programs/BrProviderResources.h"
#include "Interfaces/IResourceProvider.h"
#include "Render/MemoryIntrospectionAPI.h"
#include "Render/PassBuilders.h"
#include "Render/RenderGraph/ModuleBindings.h"
#include "Render/RenderGraph/RenderGraph.h"
#include "Render/Runtime/UploadTypes.h"
#include "RenderPasses/Base/TypedRenderGraphPass.h"
#include "Resources/Buffers/Buffer.h"
#include "Resources/PixelBuffer.h"
#include "Resources/Sampler.h"

#include <spdlog/spdlog.h>

namespace br::demo_splats {

	namespace {

		// The provider library: one record list. Its view resources are the extensions' exports; no HLSL of its own (the
		// materials module generates the accessor), so no shader root. Its document's elements, built here (the module reads no XML;
		// ORGMaterials/ProviderLibrary.h, "Reading"): an <orgm_external> as a provider library document would declare it.
		::org::materials::LibraryElement Library() {
			::org::materials::LibraryElement external;
			external.name = "orgm_external";
			external.attributes = { { "name", "demo_splats" }, { "orgmshape", "view" }, { "orgmexport", "DemoSplats::Records" },
				{ "orgmstate", "DemoSplats::State" }, { "orgmaddressing", "world-planar" }, { "orgmresources", "demo.splats" },
				{ "orgmrecord", "tex:filename, tint:color3, scale:float" }, { "orgmversion", "1" } };
			external.children.push_back({ .name = "input", .attributes = { { "name", "name" }, { "type", "string" }, { "value", "demo.splats" } } });
			::org::materials::LibraryElement root;
			root.name = "materialx";
			root.attributes = { { "version", "1.39" } };
			root.children.push_back(std::move(external));
			return root;
		}

		// Records per tile, cell index order (cell.y * kGridX + cell.x): four empty tiles, the others 1 to 3. The four tiles
		// meeting at the origin (5, 6, 9, 10) hold records west of x = 0 and none east of it, in both rows: a masked card standing
		// in the z = 0 plane at the origin (MaterialBaselines.cs' coverage scene) covered by the list's count keeps its west half,
		// whichever row a sample on the row boundary falls in (record_list.mtlx M_record_list_coverage).
		constexpr std::array<uint32_t, kGridX * kGridY> kTileCounts = { 0, 1, 2, 3, 1, 2, 0, 3, 2, 3, 0, 1, 3, 0, 1, 2 };
		constexpr uint32_t kRecordCount = [] {
			uint32_t n = 0;
			for (uint32_t c : kTileCounts) n += c;
			return n;
		}();
		constexpr uint32_t kNoTexture = 3; // a record's texture slot past the loaded ones: no texture
		constexpr std::array<std::array<float, 3>, 6> kTints = { { { 1.0f, 0.25f, 0.2f }, { 0.3f, 1.0f, 0.3f }, { 0.3f, 0.45f, 1.0f },
			{ 1.0f, 0.9f, 0.25f }, { 1.0f, 0.3f, 0.9f }, { 0.25f, 1.0f, 1.0f } } };
		constexpr std::array<float, 3> kScales = { 0.5f, 1.0f, 2.0f };
		constexpr uint32_t kInvalid = std::numeric_limits<uint32_t>::max();
		constexpr uint32_t kSrgbView = 0x04000000u; // MaterialBindingSpanEntry's packed role bit: the SRV decodes sRGB
		constexpr uint32_t kStateRows = 4;

		std::atomic<bool> g_registered{ false };
		std::atomic<bool> g_available{ true };

		// The schema laid out by the materials module's own rule, so the words match the generated reads.
		struct Layout {
			uint32_t stride = 0, tex = 0, tint = 0, scale = 0;
		};
		const Layout& RecordLayout() {
			static const Layout layout = [] {
				auto fields = org::materials::graph::ParseRecordSchema(kRecordSchema);
				if (!fields) throw std::logic_error("demo.splats: the record schema does not parse");
				Layout l;
				l.stride = org::materials::graph::LayoutRecord(*fields);
				for (const auto& f : *fields) {
					if (f.name == "tex") l.tex = f.word;
					else if (f.name == "tint") l.tint = f.word;
					else if (f.name == "scale") l.scale = f.word;
				}
				return l;
			}();
			return layout;
		}

		struct LoadedTexture {
			std::shared_ptr<::TextureAsset> texture;
		};

		// A texture's published image once it is its own (not the placeholder the pipeline publishes first), else null.
		std::shared_ptr<org::PixelBuffer> ReadyImage(const LoadedTexture& t) {
			if (!t.texture || t.texture->HasTerminalLoadFailure() || t.texture->IsUsingFallbackImage()) return nullptr;
			return t.texture->ImagePtr();
		}

		// Shared by every graph's pass and provider while an extension holds them (as the example providers' resources).
		struct Resources {
			std::shared_ptr<org::Buffer> records, state;
			mutable std::mutex mutex;
			std::vector<LoadedTexture> textures;      // under mutex
			std::vector<uint32_t> uploadedRecords;    // under mutex: the words last uploaded
			std::vector<uint32_t> uploadedState;
			std::atomic<uint64_t> uploads{ 0 };
			std::atomic<bool> uploadedAvailable{ false };
			std::atomic<uint32_t> uploadedTexturesReady{ 0 };
		};
		std::mutex g_sharedMutex;
		std::weak_ptr<Resources> g_shared;
		// The textures demo.splats named before the first graph made the resources, which take them. Under g_sharedMutex.
		std::vector<LoadedTexture> g_texturesBeforeGraph;

		std::shared_ptr<Resources> SharedResources() {
			std::scoped_lock lock(g_sharedMutex);
			if (auto held = g_shared.lock()) return held;
			auto r = std::make_shared<Resources>();
			const auto buffer = [](uint32_t rows, const char* name) {
				auto b = org::Buffer::CreateUnmaterializedStructuredBuffer(rhi::ContentLifetime::Persistent, rows, 16, true, false, false, rhi::HeapType::DeviceLocal);
				b->Materialize();
				b->SetName(name);
				org::memory::SetResourceUsageHint(*b, "Demo splats");
				return b;
			};
			r->records = buffer(kGridX * kGridY + kRecordCount * RecordLayout().stride, "Demo splats records");
			r->state = buffer(kStateRows, "Demo splats state");
			r->textures = std::exchange(g_texturesBeforeGraph, {});
			g_shared = r;
			return r;
		}

		uint32_t TexturesReady(const std::vector<LoadedTexture>& textures) {
			uint32_t n = 0;
			for (const auto& t : textures)
				if (ReadyImage(t)) ++n;
			return n;
		}

		class UploadPass final : public org::TypedRenderGraphPass<UploadPass> {
		  public:
			explicit UploadPass(std::shared_ptr<Resources> resources) : m_resources(std::move(resources)) {}

			void Declare(org::PassBuilder& builder) {
				builder.ShaderResource(m_resources->records);
				builder.ShaderResource(m_resources->state);
			}

			// Builds both buffers' words from the switch and the textures' current images, and uploads them when they changed.
			void Update(const org::UpdateExecutionContext&) override {
				Resources& r = *m_resources;
				const Layout& layout = RecordLayout();
				const bool available = g_available.load();
				std::vector<uint32_t> state(kStateRows * 4u, 0u);
				state[0] = available ? 1u : 0u;
				const float u[4] = { 1.0f / kRegionSize, 0.0f, 0.0f, -kRegionMin / kRegionSize };
				const float v[4] = { 0.0f, 0.0f, 1.0f / kRegionSize, -kRegionMin / kRegionSize };
				for (uint32_t i = 0; i < 4; ++i) {
					state[4 + i] = std::bit_cast<uint32_t>(u[i]);
					state[8 + i] = std::bit_cast<uint32_t>(v[i]);
				}
				state[12] = kGridX;
				state[13] = kGridY;

				std::scoped_lock lock(r.mutex);
				// A texture's handle: its image's SRV and its sampler once loaded, else none.
				std::array<std::array<uint32_t, 4>, kMaxTextures> handles;
				for (auto& h : handles) h = { kInvalid, kInvalid, 0u, 0u };
				uint32_t ready = 0;
				for (size_t i = 0; i < r.textures.size() && i < kMaxTextures; ++i) {
					const auto& t = r.textures[i];
					const auto image = ReadyImage(t);
					if (!image) continue;
					handles[i] = { image->GetSRVInfo(0).slot.index, t.texture->SamplerDescriptorIndex(DescriptorService()), 0u,
						t.texture->Meta().preferSRGB ? kSrgbView : 0u };
					++ready;
				}
				const uint32_t cells = kGridX * kGridY;
				std::vector<uint32_t> records((cells + kRecordCount * layout.stride) * 4u, 0u);
				uint32_t k = 0;
				for (uint32_t c = 0; c < cells; ++c) {
					records[c * 4u + 0u] = cells + k * layout.stride;
					records[c * 4u + 1u] = kTileCounts[c];
					for (uint32_t j = 0; j < kTileCounts[c]; ++j, ++k) {
						uint32_t* rec = records.data() + (cells + k * layout.stride) * 4u;
						const uint32_t slot = k % 4u;
						const auto& handle = slot == kNoTexture ? std::array<uint32_t, 4>{ kInvalid, kInvalid, 0u, 0u } : handles[slot];
						for (uint32_t w = 0; w < 4; ++w) rec[layout.tex + w] = handle[w];
						const auto& tint = kTints[k % kTints.size()];
						for (uint32_t w = 0; w < 3; ++w) rec[layout.tint + w] = std::bit_cast<uint32_t>(tint[w]);
						rec[layout.scale] = std::bit_cast<uint32_t>(kScales[k % kScales.size()]);
					}
				}
				if (records != r.uploadedRecords) {
					UploadBufferData(records.data(), records.size() * sizeof(uint32_t), org::runtime::UploadTarget::FromShared(r.records), 0);
					r.uploadedRecords = std::move(records);
					r.uploads.fetch_add(1);
				}
				if (state != r.uploadedState) {
					UploadBufferData(state.data(), state.size() * sizeof(uint32_t), org::runtime::UploadTarget::FromShared(r.state), 0);
					r.uploadedState = std::move(state);
					r.uploads.fetch_add(1);
				}
				r.uploadedAvailable.store(available);
				r.uploadedTexturesReady.store(ready);
			}

			static void Record(org::PassRecordContext&) {}
			void Revision(std::vector<uint64_t>&) const {}

		  private:
			std::shared_ptr<Resources> m_resources;
		};

		class Extension final : public org::IRenderGraphExtension, public org::IResourceProvider {
		  public:
			Extension(bool pass, bool exports) : m_pass(pass), m_exports(exports), m_resources(SharedResources()) {}

			const org::ModuleManifest* GetManifest() const override {
				if (!m_exports) return nullptr;
				static const org::ModuleManifest manifest = [] {
					org::ModuleManifest made;
					made.module = "DemoSplats";
					for (const auto name : { kRecordsExport, kStateExport })
						made.exports.push_back({ std::string(name), org::ResourceKind::Buffer, org::ResourceLifetime::Persistent });
					return made;
				}();
				return &manifest;
			}

			void GatherStructuralPasses(org::RenderGraph&, std::vector<org::ExternalPassDesc>& out) override {
				if (!m_pass) return;
				out.push_back(org::ExternalPassDesc::Render("DemoSplats::Upload", std::make_shared<UploadPass>(m_resources))
						.At(org::ExternalInsertPoint::Before(std::string(org::clod::CLodAnchorPassName(org::clod::kAnchorStreamingBegin)))));
			}

			std::shared_ptr<org::Resource> ProvideResource(org::ResourceIdentifier const& key) override {
				if (!m_exports) return nullptr;
				if (key == kRecordsExport) return m_resources->records;
				if (key == kStateExport) return m_resources->state;
				return nullptr;
			}

			std::vector<org::ResourceIdentifier> GetSupportedKeys() override {
				if (!m_exports) return {};
				return { kRecordsExport, kStateExport };
			}

		  private:
			bool m_pass = false, m_exports = false;
			std::shared_ptr<Resources> m_resources;
		};

	} // namespace

	bool RegisterBrDemoSplats(std::string* error) {
		static std::mutex mutex;
		std::scoped_lock lock(mutex);
		if (g_registered.load()) return true;
		std::vector<org::modules::ShaderInterfaceResource> resources;
		for (const auto name : { kRecordsExport, kStateExport })
			resources.push_back({ .name = std::string(name), .access = org::modules::ShaderInterfaceAccess::ShaderResource, .optional = true });
		br::render::RegisterBrProviderResourceInterface(std::string(kResources), std::move(resources));
		const ::org::materials::ProviderLibrary library = ::org::materials::BuildProviderLibrary(Library(), "", "demo.splats (BrDemoSplats.cpp)");
		const auto registered = ::org::materials::Providers().Register(library);
		if (!registered.Ok()) {
			const std::string why = org::materials::graph::FormatDiagnostics(registered.diagnostics);
			spdlog::error("Demo splats: the provider library does not register:\n{}", why);
			if (error) *error = why;
			return false;
		}
		g_registered.store(true);
		spdlog::info("Demo splats: provider {} registered (records {}, stride {} rows)", kProvider, kRecordSchema, RecordLayout().stride);
		return true;
	}

	bool BrDemoSplatsRegistered() { return g_registered.load(); }

	void AddBrDemoSplatsExtensions(br::pipeline::PipelineRecipe& recipe) {
		// The upload pass before CLod streaming's frame head (the first CLod pass of the visibility epoch, raster and path traced),
		// the exports in every frame graph: raster's material evaluation reads them in the visibility epoch, the path tracer in the
		// shading epoch.
		recipe.AddExtension(std::string(kPassExtensionId), [] { return std::make_unique<Extension>(true, false); }, br::render::kVisibilityEpoch);
		recipe.AddExtension(std::string(kExportsExtensionId), [] { return std::make_unique<Extension>(false, true); }, br::render::kNoFrameEpoch);
		recipe.KeepExtensionWhenPathTraced(std::string(kPassExtensionId));
		recipe.KeepExtensionWhenPathTraced(std::string(kExportsExtensionId));
	}

	void SetBrDemoSplatsAvailable(bool available) { g_available.store(available); }

	void SetBrDemoSplatsTextures(const std::vector<std::filesystem::path>& files) {
		if (files.size() > kMaxTextures) throw std::invalid_argument("demo.splats: at most 3 textures");
		static const std::shared_ptr<org::Sampler> sampler = [] {
			rhi::SamplerDesc wrap{};
			wrap.minFilter = rhi::Filter::Linear;
			wrap.magFilter = rhi::Filter::Linear;
			wrap.mipFilter = rhi::MipFilter::Linear;
			wrap.addressU = wrap.addressV = wrap.addressW = rhi::AddressMode::Wrap;
			wrap.maxLod = (std::numeric_limits<float>::max)();
			wrap.maxAnisotropy = 16;
			return org::Sampler::CreateSampler(wrap);
		}();
		std::vector<LoadedTexture> textures;
		for (const auto& file : files) {
			if (!std::filesystem::exists(file)) throw std::invalid_argument("demo.splats: no texture " + file.string());
			// The first texture is a colour (sRGB) texture, the others data (linear): both handle kinds.
			const bool srgb = textures.empty();
			br::textures::TextureRequest request{};
			request.source = br::textures::MakeFileTextureSource(file);
			request.processing = MakeMaterialTextureProcessingSettings(TextureSemantic::BaseColor, srgb);
			// Not a material texture: its image is published as it is prepared (TextureAsset::SetPreparedImageLocked). A material
			// texture's is published by the streaming manager only for a registered binding owner (MaterialManager, terrain),
			// which this integration cannot register.
			request.processing.isParticipatingMaterialTexture = false;
			request.preferSRGB = srgb;
			request.mipStreaming = false; // every mip resident: the handles carry no streaming id
			request.sampler = sampler;
			request.debugName = "demo.splats " + file.filename().string();
			LoadedTexture loaded;
			loaded.texture = br::textures::RequestTexture(std::move(request));
			// The callback only reports a failure: the upload needs the image itself, and reads it each frame (ReadyImage).
			br::textures::LoadTexture(loaded.texture, [name = file.filename().string()](bool ok) {
				if (!ok) spdlog::error("Demo splats: texture {} did not load", name);
			});
			textures.push_back(std::move(loaded));
		}
		// A script's first command can come before the first graph has made the extensions: the resources take the textures then.
		std::scoped_lock sharedLock(g_sharedMutex);
		if (const auto resources = g_shared.lock()) {
			std::scoped_lock lock(resources->mutex);
			resources->textures = std::move(textures);
		} else {
			g_texturesBeforeGraph = std::move(textures);
		}
	}

	BrDemoSplatsStatus BrDemoSplatsState() {
		BrDemoSplatsStatus s;
		s.registered = g_registered.load();
		s.available = g_available.load();
		s.tiles = kGridX * kGridY;
		for (uint32_t c : kTileCounts) s.emptyTiles += c == 0 ? 1u : 0u;
		s.records = kRecordCount;
		s.strideRows = RecordLayout().stride;
		const auto resources = [&s] {
			std::scoped_lock lock(g_sharedMutex);
			auto held = g_shared.lock();
			if (!held) s.textures = static_cast<uint32_t>(g_texturesBeforeGraph.size()); // none uploaded yet
			return held;
		}();
		if (resources) {
			std::scoped_lock lock(resources->mutex);
			s.textures = static_cast<uint32_t>(resources->textures.size());
			s.texturesReady = TexturesReady(resources->textures);
			for (const auto& t : resources->textures) {
				const auto info = t.texture->GetPendingDebugInfo();
				s.textureStates.push_back(t.texture->DebugName() + ": image " + (t.texture->ImagePtr() ? "published" : "none") +
					(t.texture->IsUsingFallbackImage() ? ", fallback" : "") + (t.texture->HasTerminalLoadFailure() ? ", failed" : "") +
					", processing " + info.processingState + ", reload " + info.reloadState + ", load " + info.loadPath + ", upload " +
					info.uploadPath + ", final " + (info.hasFinalImage ? "yes" : "no") + ", placeholder " + (info.hasPlaceholder ? "yes" : "no") +
					", streaming id " + std::to_string(info.streamingTextureID));
			}
			s.uploads = resources->uploads.load();
			s.uploadedAvailable = resources->uploadedAvailable.load();
			s.uploadedTexturesReady = resources->uploadedTexturesReady.load();
		}
		return s;
	}

} // namespace br::demo_splats
