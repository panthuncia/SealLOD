#pragma once

// The USD importer for a device-free preprocess, without OpenUSD's headers (callers that include <Windows.h> without
// NOMINMAX cannot include them).

#include <memory>
#include <string>
#include <vector>

class Material;

namespace USDLoader {

	// Imports `file` as a launch imports it: under the runtime's asset key (ImportedAssetLibrary::MakeAssetKey), writing its
	// caches and its material manifest (as demo-preprocess does). `materials` receives the materials of its meshes, each once.
	// Returns false, with `error`, when the import fails.
	bool PreprocessImportUsdFile(const std::string& file, std::string& error, std::vector<std::shared_ptr<Material>>* materials = nullptr);

} // namespace USDLoader
