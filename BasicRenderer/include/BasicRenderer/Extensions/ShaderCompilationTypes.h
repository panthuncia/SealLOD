#pragma once

#include <directx/d3d12.h>
#include <wrl.h>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>
#include <BasicRenderer/Pipeline/PipelineDesc.h>

#pragma warning(push, 0)
#include "ThirdParty/DirectX/dxcapi.h"
#pragma warning(pop)

struct ShaderInfo {
    std::wstring filename;
    std::wstring entryPoint;
    std::wstring target;
    ShaderInfo(const std::wstring& file, const std::wstring& entry, const std::wstring& tgt)
        : filename(file), entryPoint(entry), target(tgt) {}
};

// A library's descriptor slot names, in slot order: mandatory, then optional.
struct ShaderLibrarySlots {
    std::vector<std::string> mandatory;
    std::vector<std::string> optional;
    // The library these are the slots of, as the compile manifest writes it (its file, target and defines; PSOManager.cpp), so
    // a replay of a library on these slots takes them from that library as it is then. Not part of any store key.
    std::string source;
};

struct ShaderLibraryInfo {
    std::wstring filename;
	std::wstring target;
    // A library that shares another's descriptor slots (the libraries of one ray tracing state object all read the same root
    // constants): every slot name it uses must be in fixedSlots, whose order is the slots'. roots are its entry functions, the
    // pruner's roots. Without fixedSlots the library numbers the names it uses, its decorated entry points being the roots.
    std::shared_ptr<const ShaderLibrarySlots> fixedSlots;
    std::vector<std::string> roots;
    ShaderLibraryInfo(const std::wstring& file, const std::wstring& tgt) : filename(file), target(tgt) {}
};

struct ShaderInfoBundle {
    ShaderInfoBundle(const std::vector<DxcDefine>& defs, bool debug = false, bool warnings = true) : 
        defines(defs), enableDebugInfo(debug), warningsAsErrors(warnings) {}
	ShaderInfoBundle() = default;
    std::optional<ShaderInfo> vertexShader;
    std::optional<ShaderInfo> pixelShader;
    std::optional<ShaderInfo> amplificationShader;
    std::optional<ShaderInfo> meshShader;
    std::optional<ShaderInfo> computeShader;

    std::vector<DxcDefine> defines;
    bool enableDebugInfo = false;
    bool warningsAsErrors = true;
};

struct ShaderVariantRequest;

struct ShaderBundle {
    Microsoft::WRL::ComPtr<ID3DBlob> vertexShader;
    Microsoft::WRL::ComPtr<ID3DBlob> pixelShader;
    Microsoft::WRL::ComPtr<ID3DBlob> amplificationShader;
    Microsoft::WRL::ComPtr<ID3DBlob> meshShader;
    Microsoft::WRL::ComPtr<ID3DBlob> computeShader;
	org::PipelineResources resourceDescriptorSlots;
	uint64_t resourceIDsHash = 0;
	// The shader store artifact this bytecode was read from; zero when it was compiled for this request. A device that
	// rejects the bytecode hands it to PSOManager::DiscardStoredShaders.
	uint64_t storeKeyHigh = 0;
	uint64_t storeKeyLow = 0;
};

struct ShaderLibraryBundle {
    Microsoft::WRL::ComPtr<ID3DBlob> libraryBlob;
    org::PipelineResources resourceDescriptorSlots;
    std::shared_ptr<const ShaderLibrarySlots> slotNames; // the same slots, by name (a fixed-slot library's fixedSlots)
    uint64_t resourceIDsHash = 0;
    // As ShaderBundle's.
    uint64_t storeKeyHigh = 0;
    uint64_t storeKeyLow = 0;
};

namespace br {

// Virtual shader include prefixes, for plugins and modules that ship their own shaders and for HLSL a host supplies to a
// module. A shader a pipeline names, or an #include below the renderer's shader folders, whose path starts with prefix
// ("Hair/", "CLodHost/") is read from directory instead. Process-wide, and shared with ORGModuleServices programs
// (org::services::RegisterShaderIncludePrefix). Register before the pipelines that use it are requested. The shader store
// records the files actually read, so an edit under directory rebuilds what used it.
void RegisterShaderIncludePrefix(std::string_view prefix, const std::filesystem::path& directory);
void UnregisterShaderIncludePrefix(std::string_view prefix);
// A check for files under a registered prefix that this build can no longer make: generated files whose name hashes their
// generator's version (the materials module's programs, and the dispatches that include them). The compile manifest's replay
// (PSOManager::PrecompileRecordedShaderBundles) skips a recorded pipeline whose defines name such a file, since no launch of
// this build requests it again; the line stays in the manifest. One check per prefix; registering again replaces it.
void RegisterRetiredSourceCheck(std::string_view prefix, std::function<bool(const std::filesystem::path&)> retired);
// The same for files no launch is known to ask for, though this build could still make them (a program nothing names any more, or
// another text of one). The answer may change to "wanted" while the process identifies its content; the replay's skipped lines are
// then compiled (PSOManager::CompileSkippedRecordedShaderBundles).
void RegisterUnwantedSourceCheck(std::string_view prefix, std::function<bool(const std::filesystem::path&)> unwanted);

// The renderer's own prefixes (src/Integrations/BrModuleShaderRoots.cpp): the shader roots of the modules it links (CLod, the
// VSM, transparency, terrain, stochastic lighting, CORTAO, the depth pyramid), each module's prefix for the renderer's
// implementations of its HLSL interfaces (shaders/host/<module>/), and "ORGModuleServices/", the module ABI headers the
// renderer stages (beside VsmShaders/), which are the complete set. The modules register their own roots again when they are
// set up; registering every prefix before anything compiles keeps the prefix table, which shader store keys cover, the same
// for the whole run. Modules that stage their own copy of the ABI headers register "ORGModuleServices/" only when nobody has,
// so the renderer registers first: BrModuleHost's constructor calls this, before a host registers its modules' shader
// interfaces, and so does the shader compiler's start. A prefix already registered is left as it is.
void RegisterRendererShaderIncludePrefixes();

} // namespace br
