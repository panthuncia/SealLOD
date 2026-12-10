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

// Per-instance records by (object id, program): the table BuildInstanceRecordTable writes (Materials/MaterialDynamicRecord.h).
// Entry 0 is (capacity, 0, 0, 0); entries 1..capacity (id low, id high, program, first record row), first row ~0 when empty.
#define MATERIALS_INSTANCE_RECORD_EMPTY 0xFFFFFFFFu

uint MaterialsInstanceRecordHash(uint idLo, uint idHi, uint program)
{
    uint x = idLo * 0x9E3779B1u;
    x ^= idHi * 0x85EBCA77u + 0x165667B1u;
    x ^= program * 0xC2B2AE3Du;
    x ^= x >> 16u;
    x *= 0x7FEB352Du;
    x ^= x >> 15u;
    x *= 0x846CA68Bu;
    x ^= x >> 16u;
    return x;
}

// The first row of (id, program)'s record, or MATERIALS_INSTANCE_RECORD_EMPTY. The table starts at `tableBase` in `table`.
uint MaterialsFindInstanceRecord(StructuredBuffer<uint4> table, uint tableBase, uint2 id, uint program)
{
    const uint capacity = table[tableBase].x;
    if (capacity == 0u)
    {
        return MATERIALS_INSTANCE_RECORD_EMPTY;
    }
    uint slot = MaterialsInstanceRecordHash(id.x, id.y, program) & (capacity - 1u);
    for (uint i = 0u; i < capacity; ++i)
    {
        const uint4 entry = table[tableBase + 1u + slot];
        if (entry.w == MATERIALS_INSTANCE_RECORD_EMPTY)
        {
            break;
        }
        if (entry.x == id.x && entry.y == id.y && entry.z == program)
        {
            return entry.w;
        }
        slot = (slot + 1u) & (capacity - 1u);
    }
    return MATERIALS_INSTANCE_RECORD_EMPTY;
}

#endif // MATERIALS_MATERIAL_DYNAMIC_RECORD_HLSLI
