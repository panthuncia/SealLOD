#pragma once

#include <cstdint>

#include "BasicRenderer/Extensions/VirtualGeometry/ReyesTessellationTable.h"

ReyesTessellationTableData BuildGeneratedReyesTessellationTableData(uint32_t maxEdgeSegments, uint32_t lookupSize);