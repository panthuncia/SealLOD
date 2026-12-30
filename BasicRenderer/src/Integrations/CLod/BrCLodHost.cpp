// BasicRenderer's services for CLod (CLodHost.h): its module host, frame source, task scheduler, device, lighting defines and
// moved shadow caster query, installed with org::clod::InstallCLodHostServices.
#include "BasicRenderer/Extensions/VirtualGeometry/CLodHost.h"
#include "Runtime/Renderer/FrameClock.h"

#include <algorithm>
#include <array>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

#include <ORGModuleServices/Modules/DefaultModuleHost.h>
#include <ORGModuleServices/Modules/ModuleHost.h>
#include <ORGModuleServices/Modules/ModulePipelineService.h>
#include <ORGModuleServices/Modules/ShaderInterfaceDeclare.h>
#include <ORGModuleServices/Modules/ShaderInterfaceService.h>
#include <ORGClusterLOD/Runtime/CLodDisplacementVariants.h>
#include <Render/Runtime/IDescriptorService.h>

#include "BasicRenderer/Modules/BrModuleHost.h"
#include "BasicRenderer/Runtime/VideoMemory.h"
#include "Integrations/BrModuleShaderRoots.h"
#include "Integrations/CLod/BrCLodBindings.h"
#include "Integrations/Materials/Programs/BrProviderResources.h"
#include "Integrations/CLod/BrCLodDebugPanel.h"
#include "Integrations/CLod/BrCLodFrameSource.h"
#include "Integrations/CLod/BrCLodInstanceChanges.h"
#include "Integrations/CLod/BrCLodPublishedState.h"
#include "Integrations/CLod/BrCLodRasterBuckets.h"
#include "Integrations/CLod/BrCLodRuntime.h"
#include "Integrations/Materials/Programs/BrMaterialPrograms.h"
#include "Integrations/Materials/Programs/BrProgramHostInterface.h"
#include "Runtime/Device/DeviceManager.h"
#include "Pipeline/PipelineState/PSOManager.h"
#include "BasicRenderer/Diagnostics/TerrainRvtTelemetry.h"
#include <BasicRenderer/Diagnostics/NvPerfIntegration.h>
#include "BasicRenderer/Extensions/ShaderBuffers.h"
#include "BasicRenderer/Extensions/VirtualGeometry/CLodFrame.h"

namespace br::render {

	namespace {

		namespace modules = org::modules;

		// BasicRenderer's lighting defines, as its own deferred and forward pipelines take them (no material features).
		std::vector<modules::PipelineShaderDefine> BrShadingDefines(uint32_t hostPipelineFlags) {
			std::vector<modules::PipelineShaderDefine> out;
			for (const auto& define : PSOManager::GetInstance().GetShaderDefines(hostPipelineFlags))
				out.push_back({ define.Name ? define.Name : L"", define.Value ? define.Value : L"" });
			return out;
		}

		// The terrain virtual texture's telemetry (terrainRvtCommon.hlsli, in the terrain displacement interface) in each Reyes
		// raster.
		std::vector<modules::PipelineShaderDefine> BrPipelineDebugDefines(std::string_view pipelineName) {
			std::vector<modules::PipelineShaderDefine> out;
			const bool reyesRaster = pipelineName == "CLod.ReyesPatchRaster.PSO" || pipelineName == "CLod.ReyesPatchDeepVisibilityRaster.PSO"
				|| pipelineName == "CLod.ReyesPatchVirtualShadowRaster.PSO";
			if (reyesRaster && IsTerrainRvtTelemetryDebugEnabled()) out.push_back({ L"TERRAIN_RVT_TELEMETRY", L"1" });
			return out;
		}

		// CLod's host displacement variant (CLodDisplacementVariants.h): the program table's displacement dispatch (stage 4c2), one
		// variant per dispatch, kept so the variant a pass holds stays the same object.
		std::shared_ptr<const org::clod::CLodDisplacementVariant> BrDisplacementVariant() {
			static std::mutex mutex;
			static std::shared_ptr<const org::clod::CLodDisplacementVariant> last;
			const auto dispatch = BrMaterialDisplacementDispatchTarget();
			if (!dispatch) return nullptr;
			std::scoped_lock lock(mutex);
			// A dispatch whose cases read provider resource sets the attached graph's displacing passes do not declare yet waits for
			// that graph (BrProviderResources.h, OP8.2); the passes keep the last one.
			if (last && last->id != dispatch->id && dispatch->resourceRevision > BrProviderResourcesAttached()) return last;
			if (!last || last->id != dispatch->id) {
				auto variant = std::make_shared<org::clod::CLodDisplacementVariant>();
				variant->id = dispatch->id;
				variant->defines.push_back({ kMaterialDisplacementDispatchDefine, dispatch->defineValue });
				last = std::move(variant);
			}
			return last;
		}

		std::mutex g_installMutex;

	} // namespace

	org::modules::IModuleHost& BrDefaultModuleHost() {
		static br::BrModuleHost& host = [] () -> br::BrModuleHost& {
			static br::BrModuleHost own;
			if (auto* interfaces = own.GetService<modules::IShaderInterfaceService>()) {
				RegisterBrCLodShaderInterfaces(*interfaces);
			}
			return own;
		}();
		return host;
	}

	org::clod::CLodHostServices MakeBrCLodHostServices(org::modules::IModuleHost* host) {
		org::clod::CLodHostServices services;
		services.moduleHost = host ? host : &BrDefaultModuleHost();
		services.shaderDirectory = BrModuleShaderDirectory(org::clod::kShaderPrefix);
		// The renderer's frame source is process-wide and never destroyed: the pointer owns nothing.
		services.frameSource = std::shared_ptr<const org::clod::ICLodFrameSource>(std::shared_ptr<const void>{}, &DefaultBrCLodFrameSource());
		services.taskRunner = MakeBrCLodTaskRunner();
		services.device = [] { return DeviceManager::GetInstance().GetDevice(); };
		services.publishedState = MakeBrCLodPublishedState();
		services.frameProgress = [] {
			const auto& clock = RendererFrameClock();
			// finished first: it is never above a count of submitted read later.
			const uint64_t finished = clock.Finished();
			return org::clod::CLodFrameProgress{ clock.Submitted(), finished };
		};
		services.shadingDefines = BrShadingDefines;
		services.rasterBucketTraits = BrCLodRasterBucketTraits;
		services.rasterBucketDefines = BrCLodRasterBucketDefines;
		services.rasterBucketGeometryFlags = BrCLodRasterBucketGeometryFlags;
		// The renderer's graphs bind ORG's global heaps, which the default service allocates from.
		services.descriptors = org::runtime::CreateDefaultDescriptorService();
		services.memoryShares = br::VideoMemoryShares();
		services.pipelineDebugDefines = BrPipelineDebugDefines;
		// An NVPerf capture holds streaming whole; deterministic sampling holds only new feedback.
		services.streamingHold = [] {
			if (telemetry::nvperf::CaptureActive()) return uint32_t{ org::clod::CLodStreamingHoldService | org::clod::CLodStreamingHoldReadbacks };
			return telemetry::nvperf::StreamingSuppressed() ? uint32_t{ org::clod::CLodStreamingHoldReadbacks } : uint32_t{ org::clod::CLodStreamingHoldNone };
		};
		// Built on the ECS world, so it needs the render thread.
		services.movedShadowCasters = [] { return std::make_shared<BrCLodInstanceChanges>(nullptr); };
		// Reyes dicing through material programs: CLod builds the program table's dispatch, and the table reads which one runs.
		services.displacementVariant = BrDisplacementVariant;
		SetBrMaterialDisplacementDispatchActive([] { return org::clod::CLodActiveDisplacementVariantId(); });
		// Ray hits through programmable coverage (OP6.3c; include/materials/clodHostRayMaterial.hlsli): the program table's
		// coverage dispatch, and the program host's reads (not its footprint feedback), which every tracing pass declares, so
		// a pass declared before the dispatch changes still binds what a pipeline compiled with it reads.
		// Then whether any row is ray translucent (D173: BR_RAY_TRANSLUCENT_ROWS), whose change also rebuilds the graph.
		services.rayHitDefines = [] { return BrMaterialRayHitDefines(); };
		// With a coverage dispatch, they also declare the provider resource sets (OP9.2): a case reading a record list or a view
		// reads it in the hit tests as in the rasterizers (clod.material.raster) and the material evaluation. The dispatch's change
		// and the sets' growth both rebuild the graph, so a pass declares the sets of the dispatch its pipelines compile with.
		services.declareRayHits = [](org::RenderPassBuilder& builder) {
			org::modules::ShaderInterfaceDeclarer(builder).Declare(&BrProgramHostInterface(),
				{ .includeUnorderedAccess = false });
			if (BrMaterialCoverageDispatchTarget()) DeclareBrProviderResources(builder);
		};
		return services;
	}

	std::vector<br::PipelineShaderDefine> CLodRtHitDefines() {
		std::vector<br::PipelineShaderDefine> out;
		for (auto& define : org::clod::CLodHostRayHitDefines()) out.push_back({ std::move(define.name), std::move(define.value) });
		return out;
	}

	bool CLodRtHitShader(const std::wstring& file, const std::wstring& target) {
		static const std::array<std::wstring_view, 7> files{ L"Shaders/Lighting/rayTracedShadows.hlsl", L"Shaders/Lighting/rayTracedSubsurface.hlsl",
			L"Shaders/Reflections/rayTracedReflections.hlsl", L"Shaders/PostProcessing/lensFlareSources.hlsl",
			L"StochasticShaders/stochasticTrace.hlsl", L"StochasticShaders/stochasticReference.hlsl", L"CLodShaders/rayTracedVisibility.hlsl" };
		return target == L"cs_6_10" && std::find(files.begin(), files.end(), file) != files.end();
	}

	void SetCLodModuleHost(org::modules::IModuleHost* host) {
		std::lock_guard lock(g_installMutex);
		org::clod::InstallCLodHostServices(MakeBrCLodHostServices(host));
		EnsureCLodDebugPanelsRegistered();
	}

	void EnsureBrCLodHostServices() {
		std::lock_guard lock(g_installMutex);
		if (!org::clod::CLodHostServicesInstalled()) {
			org::clod::InstallCLodHostServices(MakeBrCLodHostServices(nullptr));
			EnsureCLodDebugPanelsRegistered();
		}
	}

	void CLodDrawDebugPanels(const std::function<void(const std::string& name, const std::function<void()>& draw)>& drawPanel) {
		if (!drawPanel) return;
		// BasicRenderer's host keeps module panels for the application's menu, which is this renderer's menu.
		if (const auto* host = dynamic_cast<const br::BrModuleHost*>(CLodModuleHost())) {
			host->DrawDebugPanels(drawPanel);
			return;
		}
		// A host without a panel service: CLod keeps its own.
		if (const auto* own = dynamic_cast<const modules::DefaultDebugPanelService*>(&CLodDebugPanelService())) own->DrawPanels(drawPanel);
	}

} // namespace br::render
