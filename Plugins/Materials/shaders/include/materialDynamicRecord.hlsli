#ifndef MATERIALS_MATERIAL_DYNAMIC_RECORD_HLSLI
#define MATERIALS_MATERIAL_DYNAMIC_RECORD_HLSLI

// A dynamic record as hosts store it (Materials/MaterialDynamicRecord.h, PackDynamicRecord): row 0 the presence mask of the
// data words, then the data rows in the program's layout of the slot class. A host's MaterialsHostLoadDynamicRow finds the
// sample's record, then asks these which row to read and whether the slot at byteOffset (the generated code passes the slot's
// own byte offset) is set.

#define MATERIALS_DYNAMIC_RECORD_MAX_WORDS 128u

// Whether the data word holding byteOffset is set (a slot's words are set together).
bool MaterialsDynamicSlotPresent(uint4 presence, uint byteOffset)
{
    const uint w = byteOffset / 4u;
    return w < MATERIALS_DYNAMIC_RECORD_MAX_WORDS && ((presence[w >> 5u] >> (w & 31u)) & 1u) != 0u;
}

// The record row (from the record's first row, the mask) holding byteOffset's data.
uint MaterialsDynamicDataRow(uint byteOffset)
{
    return 1u + byteOffset / 16u;
}

#endif // MATERIALS_MATERIAL_DYNAMIC_RECORD_HLSLI
