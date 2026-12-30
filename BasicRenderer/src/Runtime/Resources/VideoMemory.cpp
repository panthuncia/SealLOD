#include "BasicRenderer/Runtime/VideoMemory.h"

namespace br {

org::services::memory::BudgetTarget& VideoMemoryTarget() {
	// The highest share there is: what texture streaming always fitted its windows to.
	static auto& target = [] () -> org::services::memory::BudgetTarget& {
		auto* made = new org::services::memory::BudgetTarget();
		made->SetPercent(org::services::memory::BudgetTarget::kHighestPercent);
		return *made;
	}();
	return target;
}

const std::shared_ptr<org::services::memory::MemoryShares>& VideoMemoryShares() {
	static const auto& shares = *new std::shared_ptr<org::services::memory::MemoryShares>(
		std::make_shared<org::services::memory::MemoryShares>(VideoMemoryTarget()));
	return shares;
}

}  // namespace br
