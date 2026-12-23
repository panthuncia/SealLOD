#include <ExampleContributor/ExampleContributor.h>

#include <algorithm>
#include <bit>
#include <format>
#include <stdexcept>
#include <utility>

#include <ORGModuleServices/Modules/ModuleHost.h>
#include <ORGModuleServices/Modules/ModulePipelineService.h>
#include <ORGModuleServices/Modules/ModuleRootAbi.h>
#include <ORGModuleServices/Modules/RecordHelpers.h>
#include <ORGModuleServices/Modules/ShaderInterfaceDeclare.h>
#include <ORGModuleServices/Modules/ShaderInterfaceService.h>

#include "Render/PassBuilders.h"
#include "Render/RenderGraph/RenderGraph.h"
#include "RenderPasses/Base/TypedRenderGraphPass.h"

namespace example_contributor {

	void Runtime::SetSpheres(std::vector<Sphere> spheres) {
		if (spheres.size() > kMaxSpheres) spheres.resize(kMaxSpheres);
		{
			std::scoped_lock lock(m_mutex);
			m_spheres = std::move(spheres);
		}
		revision.fetch_add(1);
	}

	std::vector<Sphere> Runtime::Spheres() const {
		std::scoped_lock lock(m_mutex);
		return m_spheres;
	}

	Runtime& GetRuntime() {
		static Runtime runtime;
		return runtime;
	}

	namespace {

		// The root constants exampleContributor.hlsl reads (see its header comment).
		constexpr uint32_t kRootSphereCount = 0, kRootSpheres = 4, kSphereWords = 8;

		std::wstring Wide(std::string_view text) { return std::wstring(text.begin(), text.end()); }

		// A variant's pipeline defines: the program's, the module's program host and the instance block inline
		// (materialProgram.hlsli MATERIALS_PROGRAM_STORAGE_INLINE), and the interfaces' own.
		std::vector<org::modules::PipelineShaderDefine> VariantDefines(const Variant& variant,
			const std::vector<const org::modules::ShaderInterface*>& interfaces) {
			std::vector<org::modules::PipelineShaderDefine> defines = variant.defines;
			defines.push_back({ L"MATERIALS_PROGRAM_HOST_FILE", L"\"" + Wide(kShaderPrefix) + L"exampleContributorProgramHost.hlsli\"" });
			std::wstring block;
			for (size_t i = 0; i + 3 < variant.block.size(); i += 4) {
				if (!block.empty()) block += L",";
				block += std::format(L"uint4({}u,{}u,{}u,{}u)", variant.block[i], variant.block[i + 1], variant.block[i + 2], variant.block[i + 3]);
			}
			const size_t rows = variant.block.size() / 4;
			defines.push_back({ L"MATERIALS_PROGRAM_INLINE_ROWS", std::to_wstring(rows == 0 ? 1 : rows) });
			defines.push_back({ L"MATERIALS_PROGRAM_INLINE_BLOCK", rows == 0 ? std::wstring(L"uint4(0u,0u,0u,0u)") : block });
			for (const auto* shaderInterface : interfaces) {
				if (!shaderInterface) continue;
				for (const auto& [name, value] : shaderInterface->defines) defines.push_back({ Wide(name), Wide(value) });
			}
			return defines;
		}

		struct ContributorBindings {
			// Per variant; an empty pipeline for a variant the host cannot run (records without the record interface).
			std::vector<org::modules::ModulePipeline> pipelines;
			std::vector<bool> runnable;
		};

		struct ContributorFrame {
			int variant = -1;
			std::vector<Sphere> spheres;
			uint32_t width = 0, height = 0; // the build's render extent
		};

		class ContributorPass final : public org::TypedRenderGraphPass<ContributorPass, ContributorFrame, ContributorBindings> {
		  public:
			ContributorPass(org::modules::IModulePipelineService* pipelines, const org::modules::IShaderInterfaceService* interfaces,
				std::vector<Variant> variants, org::RenderGraph::RenderExtent extent)
				: m_pipelines(pipelines), m_interfaces(interfaces), m_variants(std::move(variants)), m_extent(extent) {}

			ContributorBindings Declare(org::PassBuilder& builder) {
				ContributorBindings bindings;
				const auto* surfaceWrite = m_interfaces->FindInterface(kSurfaceWriteInterface);
				const auto* recordWrite = m_interfaces->FindInterface(kSurfaceRecordWriteInterface);
				const auto* view = m_interfaces->FindInterface(kViewInterface);
				if (!surfaceWrite || !view) {
					throw std::runtime_error("example contributor: the host implements no " +
						std::string(!surfaceWrite ? kSurfaceWriteInterface : kViewInterface) + " shader interface");
				}
				org::modules::ShaderInterfaceDeclarer declarer(builder);
				declarer.Declare(surfaceWrite);
				declarer.Declare(view);
				bool anyRecords = false;
				for (const Variant& variant : m_variants) anyRecords = anyRecords || variant.records;
				if (anyRecords && recordWrite) declarer.Declare(recordWrite);
				for (const Variant& variant : m_variants) {
					const bool runnable = !variant.records || recordWrite;
					bindings.runnable.push_back(runnable);
					if (!runnable) {
						bindings.pipelines.emplace_back();
						continue;
					}
					bindings.pipelines.push_back(m_pipelines->DeclarePipeline(VariantPipelineDesc(variant, *m_interfaces)));
				}
				return bindings;
			}

			ContributorFrame Prepare(const ContributorBindings& bindings, const org::PassPrepareContext&) {
				Runtime& runtime = GetRuntime();
				ContributorFrame frame;
				const int variant = runtime.variant.load();
				frame.variant = variant >= 0 && size_t(variant) < bindings.runnable.size() && bindings.runnable[size_t(variant)] ? variant : -1;
				frame.spheres = runtime.Spheres();
				frame.width = m_extent.width;
				frame.height = m_extent.height;
				runtime.frames.fetch_add(1);
				if (frame.variant >= 0 && !frame.spheres.empty()) runtime.drawnFrames.fetch_add(1);
				return frame;
			}

			// What Record's commands depend on besides the bindings: the variant and the spheres.
			void Revision(std::vector<uint64_t>& out) const {
				const Runtime& runtime = GetRuntime();
				out.push_back(uint64_t(int64_t(runtime.variant.load())));
				out.push_back(runtime.revision.load());
			}

			static void Record(const ContributorBindings& bindings, const ContributorFrame& frame, org::PassRecordContext& context) {
				if (frame.variant < 0 || frame.spheres.empty() || frame.width == 0 || frame.height == 0) return;
				org::modules::record::MiscConstants constants{};
				constants[kRootSphereCount] = uint32_t(frame.spheres.size());
				for (size_t i = 0; i < frame.spheres.size(); ++i) {
					const Sphere& s = frame.spheres[i];
					const uint32_t base = kRootSpheres + uint32_t(i) * kSphereWords;
					const float words[kSphereWords] = { s.center[0], s.center[1], s.center[2], s.radius, s.tint[0], s.tint[1], s.tint[2], 0.0f };
					for (uint32_t w = 0; w < kSphereWords; ++w) constants[base + w] = std::bit_cast<uint32_t>(words[w]);
				}
				org::modules::record::DispatchCompute(context, bindings.pipelines[size_t(frame.variant)], constants, (frame.width + 7u) / 8u,
					(frame.height + 7u) / 8u, 1);
			}

		  private:
			org::modules::IModulePipelineService* m_pipelines = nullptr;
			const org::modules::IShaderInterfaceService* m_interfaces = nullptr;
			std::vector<Variant> m_variants;
			org::RenderGraph::RenderExtent m_extent{};
		};

		class Extension final : public org::IRenderGraphExtension {
		  public:
			explicit Extension(Options options) : m_options(std::move(options)) {
				if (!m_options.host) throw std::invalid_argument("example_contributor::MakeExtension: no module host");
				m_pipelines = m_options.host->GetService<org::modules::IModulePipelineService>();
				m_interfaces = m_options.host->GetService<org::modules::IShaderInterfaceService>();
				if (!m_pipelines || !m_interfaces)
					throw std::invalid_argument("example_contributor::MakeExtension: the host offers no pipeline or shader interface service");
				if (!m_options.shaderDirectory.empty())
					org::modules::RegisterModuleShaderRoot(*m_pipelines, kShaderPrefix, m_options.shaderDirectory, { "ExampleContributor::" });
			}

			void GatherStructuralPasses(org::RenderGraph& graph, std::vector<org::ExternalPassDesc>& out) override {
				if (m_options.variants.empty()) return;
				out.push_back(org::ExternalPassDesc::Render("ExampleContributor::Surface",
					std::make_shared<ContributorPass>(m_pipelines, m_interfaces, m_options.variants, graph.GetRenderExtent()))
						.At(m_options.where));
			}

		  private:
			Options m_options;
			org::modules::IModulePipelineService* m_pipelines = nullptr;
			const org::modules::IShaderInterfaceService* m_interfaces = nullptr;
		};

	} // namespace

	org::modules::ComputePipelineDesc VariantPipelineDesc(const Variant& variant, const org::modules::IShaderInterfaceService& interfaces) {
		std::vector<const org::modules::ShaderInterface*> used{ interfaces.FindInterface(kSurfaceWriteInterface), interfaces.FindInterface(kViewInterface) };
		if (variant.records) used.push_back(interfaces.FindInterface(kSurfaceRecordWriteInterface));
		return org::modules::ComputePipeline(Wide(kShaderPrefix) + L"exampleContributor.hlsl", L"ExampleContributorCS",
			"ExampleContributor.Surface[" + variant.name + "]", VariantDefines(variant, used));
	}

	std::unique_ptr<org::IRenderGraphExtension> MakeExtension(Options options) { return std::make_unique<Extension>(std::move(options)); }

} // namespace example_contributor
