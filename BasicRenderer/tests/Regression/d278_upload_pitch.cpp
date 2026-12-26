// PlanTextureUploadSubresources: a row pitch and an offset are whole texels as well as D3D12's alignments, for 12-byte formats too
// (Vulkan counts a row's length in texels), and what is written there is the source.
// Returns 0 pass, 1 bug, 2 broken control.
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

#include <rhi_helpers.h>

namespace {
	using namespace rhi::helpers;

	// Two mips in two layers of a 100x4 texture. False when a footprint is not placed on whole texels or its rows are not the source's.
	bool Planned(rhi::Format format, uint32_t texelBytes) {
		std::vector<std::vector<uint8_t>> bytes;
		std::vector<SubresourceData> sources;
		for (uint32_t i = 0; i < 4u; ++i) {
			const uint32_t width = 100u >> (i % 2u), height = 4u >> (i % 2u);
			auto& data = bytes.emplace_back(width * height * texelBytes);
			for (size_t b = 0; b < data.size(); ++b) data[b] = static_cast<uint8_t>(b * 7u + i);
			sources.push_back({ data.data(), width * texelBytes, width * height * texelBytes });
		}
		const rhi::Span<const SubresourceData> span{ sources.data(), static_cast<uint32_t>(sources.size()) };
		const auto plan = PlanTextureUploadSubresources(format, 100u, 4u, 1u, 2u, 2u, span);
		if (plan.footprints.size() != 4u) return false;
		std::vector<uint8_t> upload(plan.totalSize);
		WriteTextureUploadSubresources(plan, span, upload.data());
		uint64_t end = 0;
		for (const auto& footprint : plan.footprints) {
			if (footprint.rowPitch % 256u != 0u || footprint.rowPitch % texelBytes != 0u || footprint.rowPitch < footprint.rowSize) return false;
			if (footprint.offset % 512u != 0u || footprint.offset % texelBytes != 0u || footprint.offset < end) return false;
			end = footprint.offset + uint64_t{ footprint.rowPitch } * footprint.rows;
			if (end > plan.totalSize) return false;
			// Row by row, stepping the pitch as a count of texels.
			const uint32_t rowTexels = footprint.rowPitch / texelBytes;
			const auto& source = bytes[footprint.srcIndex];
			for (uint32_t row = 0; row < footprint.rows; ++row) {
				if (std::memcmp(upload.data() + footprint.offset + size_t{ row } * rowTexels * texelBytes,
						source.data() + size_t{ row } * footprint.rowSize, footprint.rowSize) != 0) return false;
			}
		}
		return true;
	}
}

int main() {
	if (!Planned(rhi::Format::R8G8B8A8_UNorm, 4u) || !Planned(rhi::Format::R32G32B32A32_Float, 16u)) {
		std::printf("BROKEN control: 4 and 16 byte texels\n");
		return 2;
	}
	if (!Planned(rhi::Format::R32G32B32_Float, 12u)) {
		std::printf("BUG a 12-byte format's footprints are not whole texels\n");
		return 1;
	}
	return 0;
}
