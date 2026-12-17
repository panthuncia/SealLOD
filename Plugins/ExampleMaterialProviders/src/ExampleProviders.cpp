#include <ExampleMaterialProviders/ExampleProviders.h>

#include <bit>
#include <cstdint>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <utility>
#include <vector>

#include <ORGModuleServices/Modules/ModuleHost.h>
#include <ORGModuleServices/Modules/ModulePipelineService.h>
#include <ORGModuleServices/Modules/ModuleRootAbi.h>
#include <ORGModuleServices/Modules/RecordHelpers.h>

#include "Interfaces/IResourceProvider.h"
#include "Render/MemoryIntrospectionAPI.h"
#include "Render/PassBuilders.h"
#include "Render/RenderGraph/ModuleBindings.h"
#include "Render/RenderGraph/RenderGraph.h"
#include "RenderPasses/Base/TypedRenderGraphPass.h"
#include "Resources/Buffers/Buffer.h"
#include "Resources/PixelBuffer.h"

namespace example_providers {

	Runtime& GetRuntime() {
		static Runtime runtime;
		return runtime;
	}

	std::vector<org::modules::ShaderInterfaceResource> WetnessInterfaceResources() {
		std::vector<org::modules::ShaderInterfaceResource> resources;
		for (const auto name : { res::Wetness, res::WetnessFallback, res::WetnessState })
			resources.push_back({ .name = std::string(name), .access = org::modules::ShaderInterfaceAccess::ShaderResource, .optional = true });
		return resources;
	}

	namespace {

		// The root constants exampleWetness.hlsl reads (see its header comment).
		constexpr uint32_t kRootWetness = 0, kRootFallback = 1, kRootState = 2, kRootEnabled = 3, kRootResolution = 4, kRootPhase = 5,
						   kRootPlanar = 6; // 6..13: U then V

		// The module's resources, shared by every graph's pass and provider while any extension holds them (each is Persistent: the
		// same resource in every build, written only by the module's pass). Not kept past the last extension: the host's device
		// outlives them.
		struct Resources {
			std::shared_ptr<org::PixelBuffer> wetness, fallback;
			std::shared_ptr<org::Buffer> state;
		};
		std::shared_ptr<const Resources> SharedResources() {
			static std::mutex mutex;
			static std::weak_ptr<const Resources> shared;
			std::scoped_lock lock(mutex);
			if (auto held = shared.lock()) return held;
			auto r = std::make_shared<Resources>();
			const auto texture = [](uint32_t size, const char* name) {
				org::TextureDescription desc;
				desc.contentLifetime = rhi::ContentLifetime::Persistent; // painted when the settings change
				desc.imageDimensions.push_back(org::ImageDimensions{ size, size, 0, 0 });
				desc.format = rhi::Format::R32G32B32A32_Float;
				desc.srvFormat = rhi::Format::R32G32B32A32_Float;
				desc.uavFormat = rhi::Format::R32G32B32A32_Float;
				desc.channels = 4;
				desc.hasSRV = true;
				desc.hasUAV = true;
				auto pixels = org::PixelBuffer::CreateShared(desc);
				pixels->SetName(std::string(name));
				org::memory::SetResourceUsageHint(*pixels, "Example material providers");
				return pixels;
			};
			r->wetness = texture(kWetnessResolution, "Example providers wetness");
			r->fallback = texture(1, "Example providers wetness fallback");
			r->state = org::Buffer::CreateUnmaterializedStructuredBuffer(rhi::ContentLifetime::Persistent, 3, 16, true, false, false, rhi::HeapType::DeviceLocal);
			r->state->Materialize();
			r->state->SetName("Example providers wetness state");
			org::memory::SetResourceUsageHint(*r->state, "Example material providers");
			shared = r;
			return r;
		}

		struct WetnessBindings {
			org::modules::ModulePipeline pipeline;
			org::DeclaredViewToken wetness, fallback, state;
		};

		struct WetnessFrame {
			uint32_t enabled = 0;
			float phase = 0.0f;
			bool operator==(const WetnessFrame&) const = default;
		};

		class WetnessPass final : public org::TypedRenderGraphPass<WetnessPass, WetnessFrame, WetnessBindings> {
		  public:
			WetnessPass(org::modules::IModulePipelineService* pipelines, std::shared_ptr<const Resources> resources)
				: m_pipelines(pipelines), m_resources(std::move(resources)) {}

			WetnessBindings Declare(org::PassBuilder& builder) {
				WetnessBindings bindings;
				bindings.pipeline = m_pipelines->DeclarePipeline(
					org::modules::ComputePipeline(L"ExampleProvidersShaders/exampleWetness.hlsl", L"ExampleWetnessCS", "ExampleProviders.Wetness", {}));
				bindings.wetness = builder.UnorderedAccess(m_resources->wetness).View();
				bindings.fallback = builder.UnorderedAccess(m_resources->fallback).View();
				bindings.state = builder.UnorderedAccess(m_resources->state).View();
				return bindings;
			}

			// This frame's switch: read once here, so Record writes what the counters counted.
			WetnessFrame Prepare(const WetnessBindings&, const org::PassPrepareContext&) {
				Runtime& runtime = GetRuntime();
				WetnessFrame frame;
				frame.enabled = runtime.wetness.load() ? 1u : 0u;
				frame.phase = runtime.phase.load();
				runtime.frames.fetch_add(1);
				if (frame.enabled) runtime.availableFrames.fetch_add(1);
				return frame;
			}

			// What Record's commands depend on besides the bindings: the switch and the phase (so a kept recording is reused only
			// while neither changes).
			void Revision(std::vector<uint64_t>& out) const {
				const Runtime& runtime = GetRuntime();
				out.push_back(runtime.wetness.load() ? 1u : 0u);
				out.push_back(std::bit_cast<uint32_t>(runtime.phase.load()));
			}

			static void Record(const WetnessBindings& bindings, const WetnessFrame& frame, org::PassRecordContext& context) {
				org::modules::record::MiscConstants constants{};
				constants[kRootWetness] = context.Index(bindings.wetness);
				constants[kRootFallback] = context.Index(bindings.fallback);
				constants[kRootState] = context.Index(bindings.state);
				constants[kRootEnabled] = frame.enabled;
				constants[kRootResolution] = kWetnessResolution;
				constants[kRootPhase] = std::bit_cast<uint32_t>(frame.phase);
				const auto rows = WetnessPlanarRows();
				for (uint32_t r = 0; r < 2; ++r)
					for (uint32_t c = 0; c < 4; ++c) constants[kRootPlanar + r * 4u + c] = std::bit_cast<uint32_t>(rows[r][c]);
				// Off, one group: the state and the fallback only.
				const uint32_t groups = frame.enabled ? (kWetnessResolution + 7u) / 8u : 1u;
				org::modules::record::DispatchCompute(context, bindings.pipeline, constants, groups, groups, 1);
			}

		  private:
			org::modules::IModulePipelineService* m_pipelines = nullptr;
			std::shared_ptr<const Resources> m_resources;
		};

		class Extension final : public org::IRenderGraphExtension, public org::IResourceProvider {
		  public:
			explicit Extension(Options options) : m_options(std::move(options)) {
				if (!m_options.host) throw std::invalid_argument("example_providers::MakeExtension: no module host");
				m_pipelines = m_options.host->GetService<org::modules::IModulePipelineService>();
				if (!m_pipelines) throw std::invalid_argument("example_providers::MakeExtension: the host offers no pipeline service");
				org::modules::RegisterModuleShaderRoot(*m_pipelines, kShaderPrefix, m_options.shaderDirectory, { "ExampleProviders::" });
				m_resources = SharedResources();
			}

			const org::ModuleManifest* GetManifest() const override {
				if (!m_options.exports) return nullptr;
				static const org::ModuleManifest manifest = [] {
					org::ModuleManifest made;
					made.module = "ExampleProviders";
					for (const auto name : { res::Wetness, res::WetnessFallback })
						made.exports.push_back({ std::string(name), org::ResourceKind::Texture, org::ResourceLifetime::Persistent });
					made.exports.push_back({ std::string(res::WetnessState), org::ResourceKind::Buffer, org::ResourceLifetime::Persistent });
					return made;
				}();
				return &manifest;
			}

			void GatherStructuralPasses(org::RenderGraph&, std::vector<org::ExternalPassDesc>& out) override {
				if (!m_options.pass) return;
				out.push_back(org::ExternalPassDesc::Render("ExampleProviders::Wetness", std::make_shared<WetnessPass>(m_pipelines, m_resources))
						.At(m_options.where));
			}

			std::shared_ptr<org::Resource> ProvideResource(org::ResourceIdentifier const& key) override {
				if (!m_options.exports) return nullptr;
				if (key == res::Wetness) return m_resources->wetness;
				if (key == res::WetnessFallback) return m_resources->fallback;
				if (key == res::WetnessState) return m_resources->state;
				return nullptr;
			}

			std::vector<org::ResourceIdentifier> GetSupportedKeys() override {
				if (!m_options.exports) return {};
				return { res::Wetness, res::WetnessFallback, res::WetnessState };
			}

		  private:
			Options m_options;
			org::modules::IModulePipelineService* m_pipelines = nullptr;
			std::shared_ptr<const Resources> m_resources;
		};

	} // namespace

	std::unique_ptr<org::IRenderGraphExtension> MakeExtension(Options options) { return std::make_unique<Extension>(std::move(options)); }

} // namespace example_providers
