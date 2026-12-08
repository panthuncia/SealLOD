#pragma once

// Material binding spans (docs/material/Slab_Implementation_Plan.md P3.3): the textures a material binds beyond the fixed
// slots of PerMaterialCB/PerMaterialEvalCB. A span is a run of MaterialBindingSpanEntry rows in one shared table
// (res::Rows::BindingSpans), named by the slab row's bindingSpanOffset, bindingSpanCount and
// bindingSpanRoleMask. Entries are sorted by role and a role appears at most once, so the entry of a role is found without
// a search: its index in the span is the number of lower roles the mask holds (MaterialBindingSpanIndex; HLSL:
// materialBindingSpan.hlsli).
//
// Roles 0-5 are the OpenPBR coat and fuzz textures the OpenPBR row also names; material evaluation samples them through
// the span (MATERIAL_EVAL_BINDING_SPANS). Roles from kMaterialBindingRoleFirstAdditional up are a program's own textures
// (MaterialDescription::additionalTextures): published and streamed, sampled once slab programs read them.
//
// CPU-only and free of renderer types, so MaterialBindingSpanTests drives it without a device.

#include <bit>
#include <cstdint>
#include <map>
#include <mutex>
#include <span>
#include <vector>

namespace materials {

	enum class MaterialBindingRole : uint32_t {
		CoatColor = 0,
		CoatWeight = 1,
		CoatRoughness = 2,
		FuzzColor = 3,
		FuzzWeight = 4,
		FuzzRoughness = 5,
	};
	inline constexpr uint32_t kMaterialBindingRoleOpenPbrCount = 6;
	inline constexpr uint32_t kMaterialBindingRoleFirstAdditional = 8;
	inline constexpr uint32_t kMaterialBindingRoleCount = 32; // the role mask is one uint
	inline constexpr uint32_t kMaterialBindingInvalidIndex = 0xFFFFFFFFu;

	// One bound texture. HLSL: MaterialBindingSpanEntry (materialBindingSpan.hlsli).
	struct MaterialBindingSpanEntry {
		uint32_t descriptorIndex = kMaterialBindingInvalidIndex; // the material's own SRV (the white fallback until published)
		uint32_t samplerIndex = kMaterialBindingInvalidIndex;
		uint32_t streamingTextureID = 0;                          // 0: not streamed
		uint32_t packedRole = 0;                                  // PackMaterialBindingRole
		bool operator==(const MaterialBindingSpanEntry&) const = default;
	};
	static_assert(sizeof(MaterialBindingSpanEntry) == 16, "MaterialBindingSpanEntry must match materialBindingSpan.hlsli");

	// role: bits 0-7; UV set: bits 8-15; channel swizzle (2 bits a component, x first): bits 16-23.
	inline constexpr uint32_t kMaterialBindingIdentityChannels = 0u | (1u << 2u) | (2u << 4u) | (3u << 6u);
	inline constexpr uint32_t PackMaterialBindingRole(uint32_t role, uint32_t uvSet, uint32_t channels = kMaterialBindingIdentityChannels) {
		return (role & 0xFFu) | ((uvSet & 0xFFu) << 8u) | ((channels & 0xFFu) << 16u);
	}
	inline constexpr uint32_t MaterialBindingEntryRole(const MaterialBindingSpanEntry& e) { return e.packedRole & 0xFFu; }
	inline constexpr uint32_t MaterialBindingEntryUvSet(const MaterialBindingSpanEntry& e) { return (e.packedRole >> 8u) & 0xFFu; }
	inline constexpr uint32_t MaterialBindingEntryChannel(const MaterialBindingSpanEntry& e, uint32_t component) {
		return (e.packedRole >> (16u + 2u * component)) & 3u;
	}
	// Packs up to four channel indices (each 0-3); missing components keep the identity.
	inline uint32_t PackMaterialBindingChannels(std::span<const uint32_t> channels) {
		uint32_t packed = kMaterialBindingIdentityChannels;
		for (uint32_t i = 0; i < 4u && i < channels.size(); ++i) {
			packed = (packed & ~(3u << (2u * i))) | ((channels[i] & 3u) << (2u * i));
		}
		return packed;
	}

	inline constexpr uint32_t MaterialBindingSpanIndex(uint32_t roleMask, uint32_t role) {
		return static_cast<uint32_t>(std::popcount(roleMask & ((1u << role) - 1u)));
	}
	inline constexpr bool MaterialBindingSpanHasRole(uint32_t roleMask, uint32_t role) { return (roleMask >> role) & 1u; }

	struct MaterialBindingSpan {
		std::vector<MaterialBindingSpanEntry> entries; // sorted by role
		uint32_t roleMask = 0;
		bool operator==(const MaterialBindingSpan&) const = default;
	};

	// Sorts the entries by role and builds the mask. Throws std::invalid_argument on a role >= kMaterialBindingRoleCount or
	// a role bound twice.
	MaterialBindingSpan BuildMaterialBindingSpan(std::vector<MaterialBindingSpanEntry> entries);

	struct MaterialBindingSpanAllocatorStats {
		uint32_t highWater = 0;     // table rows in use or freed, the reserved row 0 included
		uint32_t liveEntries = 0;
		uint32_t freeEntries = 0;   // reusable now
		uint32_t retiringEntries = 0; // released, waiting for acknowledgement
		uint32_t freeRanges = 0;
	};

	// Ranges of the span table. Row 0 is reserved, so offset 0 means "no span". First fit over the free ranges, coalesced
	// on free; a released range is reused only once the material publication at or after its release revision is
	// acknowledged, as SlabProgramRegistry retires ids, so a frame reading an older table never sees its rows rewritten.
	class MaterialBindingSpanAllocator {
	public:
		uint32_t Allocate(uint32_t count);                                 // 0 for count 0
		void Release(uint32_t offset, uint32_t count, uint64_t rowsRevision);
		void Acknowledge(uint64_t acknowledgedRowsRevision);
		uint32_t HighWater() const;
		MaterialBindingSpanAllocatorStats Stats() const;

	private:
		void FreeLocked(uint32_t offset, uint32_t count);

		struct Retiring { uint32_t offset; uint32_t count; uint64_t revision; };
		mutable std::mutex m_mutex;
		std::map<uint32_t, uint32_t> m_free; // offset -> count, disjoint and never adjacent
		std::vector<Retiring> m_retiring;
		uint32_t m_highWater = 1;
		uint32_t m_live = 0;
	};

} // namespace materials
