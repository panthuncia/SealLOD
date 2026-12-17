#pragma once

// The USD importer for a device-free preprocess, without OpenUSD's headers (callers that include <Windows.h> without
// NOMINMAX cannot include them).

#include <string>

namespace USDLoader {

	// Imports `file` as a launch imports it: under the runtime's asset key (ImportedAssetLibrary::MakeAssetKey), writing its
	// caches and its material manifest (CS2, D100: demo-preprocess). Returns false, with `error`, when the import fails.
	bool PreprocessImportUsdFile(const std::string& file, std::string& error);

} // namespace USDLoader
