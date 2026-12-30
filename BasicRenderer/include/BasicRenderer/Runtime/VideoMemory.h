#pragma once

#include <memory>

#include <ORGModuleServices/Memory/BudgetTarget.h>
#include <ORGModuleServices/Memory/MemoryShares.h>

namespace br {

// How much video memory the process may use, and who gives back first (ORGModuleServices, docs/memory-budget.md). One of each for the
// process, as its budget is: CLod's caches and texture streaming report to the shares, the renderer updates them each frame. Never destroyed.
org::services::memory::BudgetTarget& VideoMemoryTarget();
const std::shared_ptr<org::services::memory::MemoryShares>& VideoMemoryShares();

}  // namespace br
