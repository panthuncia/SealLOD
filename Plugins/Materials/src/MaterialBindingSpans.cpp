#include <Materials/MaterialBindingSpans.h>

#include <algorithm>
#include <stdexcept>
#include <string>

namespace materials {

	MaterialBindingSpan BuildMaterialBindingSpan(std::vector<MaterialBindingSpanEntry> entries) {
		std::sort(entries.begin(), entries.end(), [](const auto& a, const auto& b) {
			return MaterialBindingEntryRole(a) < MaterialBindingEntryRole(b);
		});
		MaterialBindingSpan span;
		for (const auto& entry : entries) {
			const uint32_t role = MaterialBindingEntryRole(entry);
			if (role >= kMaterialBindingRoleCount) {
				throw std::invalid_argument("material binding span: role " + std::to_string(role) + " is out of range");
			}
			if (MaterialBindingSpanHasRole(span.roleMask, role)) {
				throw std::invalid_argument("material binding span: role " + std::to_string(role) + " is bound twice");
			}
			span.roleMask |= 1u << role;
		}
		span.entries = std::move(entries);
		return span;
	}

} // namespace materials
