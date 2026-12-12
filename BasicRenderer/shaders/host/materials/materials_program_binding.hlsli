#ifndef HOST_MATERIALS_PROGRAM_BINDING_HLSLI
#define HOST_MATERIALS_PROGRAM_BINDING_HLSLI

// A material table row's program binding (BrMaterialPrograms.h): the one lookup the classification, the program bins, the
// blended forward bucket and the path tracer's program hits share. The row's record (include/materials/materialRowRecord.hlsli)
// holds its binding and its proxy instance.

#include "include/cbuffers.hlsli"
#include "include/materials/materialRowRecord.hlsli"

uint4 MaterialsHostLoadProgramBinding(uint materialDataIndex)
{
    return BrLoadMaterialRowRecord(materialDataIndex).binding;
}

// The instance row + 1 a row evaluates under (0: none): its binding's.
uint MaterialsHostProgramInstance(uint materialDataIndex)
{
    return MaterialsHostLoadProgramBinding(materialDataIndex).x;
}

// For a proxy's variant: the row's proxy instance when it has one, else its binding's.
uint MaterialsHostProgramProxyInstance(uint materialDataIndex)
{
    const BrMaterialRowRecord record = BrLoadMaterialRowRecord(materialDataIndex);
    return record.proxyRow != 0u ? record.proxyRow : record.binding.x;
}

#endif // HOST_MATERIALS_PROGRAM_BINDING_HLSLI
