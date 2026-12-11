#ifndef MATERIALS_CLASSIFY_ROOT_CONSTANTS_H
#define MATERIALS_CLASSIFY_ROOT_CONSTANTS_H

// The pass constants the materials module's own classification stages read (materialClassify.hlsl; MaterialEvaluation.cpp
// writes them). Shared by C++ (Materials/RootConstants/) and HLSL (staged as MaterialsShaders/include/). The histogram, pixel
// list and evaluation stages read the host's constants (materials_classify.hlsli, the program host) and the indirect command's
// four (IndirectCommandSignatureRootConstant0-3, a separate range): a host keeps its own clear of
// kMaterialsClassifyRootConstantMask (the host static_asserts its allocation).

#ifdef __cplusplus
#include <cstdint>
#include <ORGModuleServices/Modules/ModuleRootAbi.h>
using enum org::modules::abi::MiscUintRootConstant;
#endif

// Every stage that has a bin count: the bins in use.
#define MATERIALS_CLASSIFY_BINS UintRootConstant0
// ClearMaterialCountersCS: 1 keeps the record cursor (Options::appendRecords). BlockOffsetsCS: the scan's block count.
#define MATERIALS_CLASSIFY_ARGUMENT UintRootConstant1

#ifdef __cplusplus
inline constexpr std::uint32_t kMaterialsClassifyRootConstantMask = (1u << MATERIALS_CLASSIFY_BINS) | (1u << MATERIALS_CLASSIFY_ARGUMENT);
#endif

#endif // MATERIALS_CLASSIFY_ROOT_CONSTANTS_H
