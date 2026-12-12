#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

#include <ORGModuleServices/Modules/HostFrame.h>
#include <ORGModuleServices/Modules/ModuleHost.h>

struct UpdateContext;
namespace org { class Resource; }
namespace org::modules { class IFileReadService; class IModulePipelineService; class ITextureService; }
namespace br::diagnostics { class ControlCommandRegistry; }

// BasicRenderer as a host of render graph modules (hair, CLod): every ORGModuleServices module service
// (ORGModuleServices/Modules/), implemented over the renderer's own facilities:
// - settings: the module's own settings in memory, and every renderer setting by name (SettingsManager);
// - commands: the application's ControlCommandRegistry, so the control pipe and C# scenarios reach module commands;
// - readback: the renderer's ReadbackCaptureService, after the graph;
// - debug panels: kept here, drawn by the application's menu through DrawDebugPanels;
// - device info: the render device, once it exists;
// - pipelines: the PipelineLibrary (br::render::DeclarePipeline) on the standard layouts, which are the module ABI v1, and
//   module shader roots as virtual include prefixes (br::RegisterShaderIncludePrefix);
// - upscaler hints: br::render::SetUpscalerReactiveMask;
// - shader interfaces: an in-memory registry the application fills at setup;
// - telemetry: BasicTelemetry's gauges and counters (basic_telemetry::SetGauge / AddCounter);
// - file reads: DirectStorage's GPU and system-memory queues (GetDirectStorageFileReadService);
// - textures: always-resident textures with their contents, through the renderer's TextureFactory (GetModuleTextureService).
namespace br {

// The renderer's file-read service: reads into GPU buffers and into memory through the DirectStorageManager. Process-wide, any thread. Every
// BrModuleHost offers this one, and the renderer's own CLod geometry storage (MeshManager) uses it with or without a host.
org::modules::IFileReadService& GetDirectStorageFileReadService();

// The renderer's pipeline service: pipelines and command signatures through br::render::DeclarePipeline with the standard
// layouts. Process-wide, any thread. Every BrModuleHost offers this one.
org::modules::IModulePipelineService& GetPipelineService();

// The renderer's texture service (org::modules::ITextureService): always-resident textures through its TextureFactory, once
// the renderer has one (SetModuleTextureFactory); null before. Process-wide. Every BrModuleHost offers this one.
org::modules::ITextureService* GetModuleTextureService();

struct BrModuleHostDesc {
	// Where module commands go. None: modules get no command service.
	br::diagnostics::ControlCommandRegistry* commands = nullptr;
	// Resolves a graph resource name for IReadbackService's by-name request, on the calling thread. None: by-name requests
	// are refused (requests by resource still work).
	std::function<std::shared_ptr<org::Resource>(std::string_view name)> resolveGraphResource;
};

class BrModuleHost final : public org::modules::IModuleHost {
public:
	explicit BrModuleHost(BrModuleHostDesc desc = {});
	~BrModuleHost() override;
	BrModuleHost(const BrModuleHost&) = delete;
	BrModuleHost& operator=(const BrModuleHost&) = delete;

	void* QueryService(std::string_view id) override;

	// The modules' debug panels, in registration order: the menu opens a container titled name and calls draw inside it.
	// UI thread, between ImGui's NewFrame and Render.
	void DrawDebugPanels(const std::function<void(const std::string& name, const std::function<void()>& draw)>& drawPanel) const;
	size_t DebugPanelCount() const;

private:
	struct Impl;
	std::unique_ptr<Impl> m_impl;
};

// Every live BrModuleHost's panels (DrawDebugPanels), the hosts in the order they were made: BasicRenderer's menu lists them, so
// an application's modules and plugins show theirs without the menu knowing them. UI thread.
void DrawAllModuleHostDebugPanels(const std::function<void(const std::string& name, const std::function<void()>& draw)>& drawPanel);

// Puts a module's frame into a frame's module frames (org::modules::HostFrames), from the frame's UpdateContext.
using ModuleFrameMaker = std::function<void(const UpdateContext& update, org::modules::HostFrames& frames)>;

// Adds a module's frame to every frame's host data, for a module the renderer makes no frame for itself (an application's
// plugin, hair): `make` runs on the render thread whenever the renderer makes a frame's host data, and for a frame-graph
// build's expected first frame, after the renderer's own modules' frames. The module's passes read the frame with
// org::modules::ReadHostFrame. Registered until the returned Registration is destroyed. Any thread.
[[nodiscard]] org::modules::Registration RegisterModuleFrameMaker(ModuleFrameMaker make);

} // namespace br
