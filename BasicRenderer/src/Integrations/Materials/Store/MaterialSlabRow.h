#pragma once
// The slab backend's per-description answers (docs/material/Slab_Implementation_Plan.md P1.4, P3.1, P3.2), private to the
// material store (docs/material/Materials_Module_Plan.md stage 9). Defined in Material.cpp, which owns the lowering.
#include <cstdint>

#include <BasicRenderer/Extensions/ShaderBuffers.h>

struct MaterialDescription;

// The slab::ProgramTemplate material evaluation writes for the description (Single, SingleCoverage, Layer, Layer2); a program
// no template writes is Single (P5b.3), so the result is never 0. PickTechnique's compile flags carry it.
uint32_t SlabProgramTemplateFor(const MaterialDescription& d);

// The slab instance row (P3.1) for a description: template, tier and closure count of what material evaluation writes, and
// the program's topology hash. programId is left 0; MaterialManager binds it when it journals the row.
PerMaterialSlabCB BuildSlabMaterialRow(const MaterialDescription& d);
