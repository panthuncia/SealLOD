#pragma once

// BRSL's named-slot scanner lives in ORGModuleServices (ORGModuleServices/ShaderSlots/ShaderSlots.h, target
// ORGModuleServices::ShaderSlots). This header keeps the global names ShaderPreprocessTests uses, with BasicRenderer's scan
// options and DxcBuffer arguments. Renderer code calls org::services::slots directly.

#include <cstddef>
#include <cstdint>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include <ORGModuleServices/ShaderSlots/ShaderSlots.h>

#include <ObjIdl.h>
#include <Unknwn.h>
#include <wtypes.h>
#include "ThirdParty/DirectX/dxcapi.h"

using ShaderPreprocessDiagnostics = org::services::slots::ShaderPreprocessDiagnostics;
using PreparedShaderSource = org::services::slots::PreparedShaderSource;
using ResourceDescriptorCallSite = org::services::slots::ResourceDescriptorCallSite;

using org::services::slots::AnalyzeShaderSourceCatalog;
using org::services::slots::CanonicalizePreprocessedShaderSourceForHash;
using org::services::slots::CollectResourceDescriptorCallsFromText;
using org::services::slots::FormatShaderPreprocessDiagnostics;
using org::services::slots::GetNormalizedShaderSourceSize;
using org::services::slots::IsValidUtf8;
using org::services::slots::ValidateUtf8OrThrow;

inline constexpr uint32_t kBRSLPreprocessVersion = org::services::slots::kSlotScanVersion;

// BasicRenderer's scan: a Builtin:: name left after the rewrite is an error. PSOManager passes the same options.
inline const org::services::slots::ScanOptions& BRSLScanOptions()
{
    static const org::services::slots::ScanOptions options{ { "Builtin::", "CLod::", "Vsm::", "CLodRt::", "CLodIn::", "VsmIn::", "Oit::", "OitIn::", "Cortao::" } };
    return options;
}

inline PreparedShaderSource PrepareShaderSourceForEntryPoint(const DxcBuffer& preprocessedBuffer, const std::string& entryPointName)
{
    return org::services::slots::PrepareShaderSourceForEntryPoint(
        std::string_view(static_cast<const char*>(preprocessedBuffer.Ptr), preprocessedBuffer.Size), entryPointName);
}

inline std::string FinalizePreparedShaderSource(
    PreparedShaderSource& prepared,
    const std::unordered_map<std::string, std::string>& replacementMap)
{
    return org::services::slots::FinalizePreparedShaderSource(prepared, replacementMap, BRSLScanOptions());
}

inline std::string JoinStrings(const std::vector<std::string>& values, std::string_view separator)
{
    std::ostringstream stream;
    for (size_t i = 0; i < values.size(); ++i) {
        if (i > 0) {
            stream << separator;
        }
        stream << values[i];
    }
    return stream.str();
}
