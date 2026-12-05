#include <CLod/CLodPageDecoder.h>
#include <BasicRenderer/Assets/ClusterLODUvRemap.h>
#include <BasicRenderer/Assets/ClusterLODNormalSpread.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <format>

namespace CLodCache {

namespace {
	// Page bytes come from a std::vector<std::byte> or a mapped file, so nothing here assumes alignment.
	template<typename T>
	T Load(std::span<const std::byte> page, size_t offset)
	{
		T value{};
		std::memcpy(&value, page.data() + offset, sizeof(T));
		return value;
	}

	bool Fail(std::string* outError, std::string message)
	{
		if (outError != nullptr) {
			*outError = std::move(message);
		}
		return false;
	}

	bool RangeFits(uint64_t offset, uint64_t size, uint64_t total)
	{
		return offset <= total && size <= total - offset;
	}

	// The inverse of OctEncodeNormal and PackOctNormalSnorm16 in ClusterLODClustering.cpp.
	DirectX::XMFLOAT3 DecodeOctNormalWord(uint32_t word)
	{
		const auto low = static_cast<int16_t>(word & 0xFFFFu);
		const auto high = static_cast<int16_t>(word >> 16u);
		const float octX = std::max(static_cast<float>(low) / 32767.0f, -1.0f);
		const float octY = std::max(static_cast<float>(high) / 32767.0f, -1.0f);

		float x = octX;
		float y = octY;
		const float z = 1.0f - std::abs(octX) - std::abs(octY);
		if (z < 0.0f) {
			x = (1.0f - std::abs(octY)) * (octX >= 0.0f ? 1.0f : -1.0f);
			y = (1.0f - std::abs(octX)) * (octY >= 0.0f ? 1.0f : -1.0f);
		}
		const float length = std::sqrt(x * x + y * y + z * z);
		if (length <= 0.0f) {
			return { 0.0f, 0.0f, 1.0f };
		}
		return { x / length, y / length, z / length };
	}
}

PageKind GetPageKind(std::span<const std::byte> page)
{
	if (page.size() < sizeof(uint32_t)) {
		return PageKind::Invalid;
	}
	switch (Load<uint32_t>(page, 0)) {
	case CLOD_TRIANGLE_PAGE_MAGIC: return PageKind::Triangle;
	case CLOD_VOXEL_PAGE_MAGIC: return PageKind::Voxel;
	default: return PageKind::Invalid;
	}
}

bool TrianglePage::Parse(std::span<const std::byte> page, TrianglePage& out, std::string* outError)
{
	if (page.size() < sizeof(CLodPageHeader)) {
		return Fail(outError, std::format("triangle page of {} bytes is smaller than its header", page.size()));
	}
	if (GetPageKind(page) != PageKind::Triangle) {
		return Fail(outError, "page does not have the triangle page magic");
	}
	out.m_page = page;
	out.m_header = Load<CLodPageHeader>(page, 0);
	if (out.m_header.compressedPositionQuantExp != CLOD_POSITION_FORMAT_FLOAT3) {
		return Fail(outError, std::format("unknown position format {}", out.m_header.compressedPositionQuantExp));
	}
	const uint64_t descriptorBytes = static_cast<uint64_t>(out.m_header.meshletCount) * sizeof(CLodMeshletDescriptor);
	if (!RangeFits(out.m_header.descriptorOffset, descriptorBytes, page.size())) {
		return Fail(outError, std::format("{} meshlet descriptors do not fit in the page", out.m_header.meshletCount));
	}
	if (out.HasHostWords()) {
		// The array sits between the core descriptors and the first stream after them.
		const uint64_t hostWordOffset = static_cast<uint64_t>(out.m_header.descriptorOffset) + descriptorBytes;
		const uint64_t hostWordBytes = static_cast<uint64_t>(out.m_header.meshletCount) * sizeof(uint32_t);
		if (!RangeFits(hostWordOffset, hostWordBytes, page.size())) {
			return Fail(outError, std::format("{} host words do not fit in the page", out.m_header.meshletCount));
		}
		const uint64_t nextOffset = out.m_header.uvDescriptorOffset != 0u ? out.m_header.uvDescriptorOffset : out.m_header.positionBitstreamOffset;
		if (nextOffset < hostWordOffset + hostWordBytes) {
			return Fail(outError, std::format("host words [{}, +{}) overlap the stream at {}", hostWordOffset, hostWordBytes, nextOffset));
		}
	}
	for (uint32_t meshletIndex = 0; meshletIndex < out.m_header.meshletCount; ++meshletIndex) {
		const TriangleMeshlet meshlet = out.Meshlet(meshletIndex);
		const uint64_t positionOffset = static_cast<uint64_t>(out.m_header.positionBitstreamOffset) + meshlet.descriptor.positionBitOffset;
		if (!RangeFits(positionOffset, static_cast<uint64_t>(meshlet.vertexCount) * sizeof(DirectX::XMFLOAT3), page.size())) {
			return Fail(outError, std::format("meshlet {} positions do not fit in the page", meshletIndex));
		}
		const uint64_t triangleOffset = static_cast<uint64_t>(out.m_header.triangleStreamOffset) + meshlet.descriptor.triangleByteOffset;
		if (!RangeFits(triangleOffset, static_cast<uint64_t>(meshlet.triangleCount) * 3u, page.size())) {
			return Fail(outError, std::format("meshlet {} triangles do not fit in the page", meshletIndex));
		}
		if (out.HasNormals()) {
			const uint64_t normalOffset = static_cast<uint64_t>(out.m_header.normalArrayOffset) +
				static_cast<uint64_t>(meshlet.descriptor.vertexAttributeOffset) * sizeof(uint32_t);
			if (!RangeFits(normalOffset, static_cast<uint64_t>(meshlet.vertexCount) * sizeof(uint32_t), page.size())) {
				return Fail(outError, std::format("meshlet {} normals do not fit in the page", meshletIndex));
			}
		}
		if (out.HasUvRemap() && out.m_header.uvSetCount != 0u && out.m_header.uvDescriptorOffset != 0u) {
			const uint64_t descriptorOffset = static_cast<uint64_t>(out.m_header.uvDescriptorOffset) +
				static_cast<uint64_t>(meshletIndex) * out.m_header.uvSetCount * sizeof(CLodMeshletUvDescriptor);
			if (!RangeFits(descriptorOffset, sizeof(CLodMeshletUvDescriptor), page.size())) {
				return Fail(outError, std::format("meshlet {} UV descriptor does not fit in the page", meshletIndex));
			}
			const uint32_t blockOffset = Load<CLodMeshletUvDescriptor>(page, static_cast<size_t>(descriptorOffset)).reserved0;
			std::string blockError;
			if (blockOffset != 0u && (blockOffset >= page.size() || (blockOffset % 4u) != 0u ||
				!clod_uv_remap::ValidateBlock(page.subspan(blockOffset), meshlet.triangleCount, &blockError))) {
				return Fail(outError, std::format("meshlet {} UV remap block at {}: {}", meshletIndex, blockOffset, blockError));
			}
		}
		if (out.HasNormalSpread() && out.m_header.uvSetCount != 0u && out.m_header.uvDescriptorOffset != 0u) {
			const uint64_t descriptorOffset = static_cast<uint64_t>(out.m_header.uvDescriptorOffset) +
				static_cast<uint64_t>(meshletIndex) * out.m_header.uvSetCount * sizeof(CLodMeshletUvDescriptor);
			if (!RangeFits(descriptorOffset, sizeof(CLodMeshletUvDescriptor), page.size())) {
				return Fail(outError, std::format("meshlet {} UV descriptor does not fit in the page", meshletIndex));
			}
			const uint32_t blockOffset = Load<CLodMeshletUvDescriptor>(page, static_cast<size_t>(descriptorOffset)).reserved1;
			if (blockOffset != 0u && (blockOffset >= page.size() || (blockOffset % 4u) != 0u ||
				!clod_normal_spread::ValidateBlock(page.subspan(blockOffset), meshlet.vertexCount))) {
				return Fail(outError, std::format("meshlet {} normal spread block at {} is malformed", meshletIndex, blockOffset));
			}
		}
	}
	return true;
}

std::span<const std::byte> TrianglePage::UvRemapBlock(uint32_t meshletIndex) const
{
	if (!HasUvRemap() || m_header.uvSetCount == 0u || m_header.uvDescriptorOffset == 0u || meshletIndex >= m_header.meshletCount) {
		return {};
	}
	const uint32_t blockOffset = Load<CLodMeshletUvDescriptor>(
		m_page, static_cast<size_t>(m_header.uvDescriptorOffset) +
			static_cast<size_t>(meshletIndex) * m_header.uvSetCount * sizeof(CLodMeshletUvDescriptor)).reserved0;
	if (blockOffset == 0u || blockOffset >= m_page.size()) {
		return {};
	}
	const std::span<const std::byte> rest = m_page.subspan(blockOffset);
	const uint32_t size = clod_uv_remap::BlockSize(rest);
	return size != 0u && size <= rest.size() ? rest.first(size) : std::span<const std::byte>{};
}

std::span<const std::byte> TrianglePage::NormalSpreadBlock(uint32_t meshletIndex) const
{
	if (!HasNormalSpread() || m_header.uvSetCount == 0u || m_header.uvDescriptorOffset == 0u || meshletIndex >= m_header.meshletCount) {
		return {};
	}
	const uint32_t blockOffset = Load<CLodMeshletUvDescriptor>(
		m_page, static_cast<size_t>(m_header.uvDescriptorOffset) +
			static_cast<size_t>(meshletIndex) * m_header.uvSetCount * sizeof(CLodMeshletUvDescriptor)).reserved1;
	if (blockOffset == 0u || blockOffset >= m_page.size()) {
		return {};
	}
	const uint32_t size = clod_normal_spread::BlockSize(Meshlet(meshletIndex).vertexCount);
	const std::span<const std::byte> rest = m_page.subspan(blockOffset);
	return size <= rest.size() ? rest.first(size) : std::span<const std::byte>{};
}

float TrianglePage::NormalSpread(uint32_t meshletIndex, uint32_t vertexIndex) const
{
	const std::span<const std::byte> block = NormalSpreadBlock(meshletIndex);
	return block.empty() ? 0.0f : clod_normal_spread::Decode(clod_normal_spread::VertexByte(block, vertexIndex));
}

uint32_t TrianglePage::HostWord(uint32_t meshletIndex, uint32_t fallback) const
{
	if (!HasHostWords() || meshletIndex >= m_header.meshletCount) {
		return fallback;
	}
	return Load<uint32_t>(m_page, CLodPageHostWordOffset(m_header.descriptorOffset, m_header.meshletCount, meshletIndex));
}

TriangleMeshlet TrianglePage::Meshlet(uint32_t meshletIndex) const
{
	TriangleMeshlet meshlet;
	meshlet.descriptor = Load<CLodMeshletDescriptor>(
		m_page, m_header.descriptorOffset + static_cast<size_t>(meshletIndex) * sizeof(CLodMeshletDescriptor));
	meshlet.vertexCount = meshlet.descriptor.bitsAndVertexCount >> 24u;
	meshlet.triangleCount = meshlet.descriptor.triangleCountAndRefinedGroup & 0xFFFFu;
	meshlet.refinedGroup = static_cast<int32_t>(meshlet.descriptor.triangleCountAndRefinedGroup >> 16u) - 1;
	return meshlet;
}

DirectX::XMFLOAT3 TrianglePage::Position(const TriangleMeshlet& meshlet, uint32_t vertexIndex) const
{
	return Load<DirectX::XMFLOAT3>(
		m_page,
		static_cast<size_t>(m_header.positionBitstreamOffset) + meshlet.descriptor.positionBitOffset +
			static_cast<size_t>(vertexIndex) * sizeof(DirectX::XMFLOAT3));
}

DirectX::XMFLOAT3 TrianglePage::Normal(const TriangleMeshlet& meshlet, uint32_t vertexIndex) const
{
	return DecodeOctNormalWord(Load<uint32_t>(
		m_page,
		static_cast<size_t>(m_header.normalArrayOffset) +
			(static_cast<size_t>(meshlet.descriptor.vertexAttributeOffset) + vertexIndex) * sizeof(uint32_t)));
}

std::array<uint8_t, 3> TrianglePage::Triangle(const TriangleMeshlet& meshlet, uint32_t triangleIndex) const
{
	return Load<std::array<uint8_t, 3>>(
		m_page,
		static_cast<size_t>(m_header.triangleStreamOffset) + meshlet.descriptor.triangleByteOffset +
			static_cast<size_t>(triangleIndex) * 3u);
}

DirectX::XMFLOAT2 TrianglePage::Uv(uint32_t meshletIndex, const TriangleMeshlet& meshlet, uint32_t uvSet, uint32_t vertexIndex) const
{
	if (uvSet >= m_header.uvSetCount || m_header.uvDescriptorOffset == 0u || m_header.uvBitstreamDirectoryOffset == 0u) {
		return DirectX::XMFLOAT2(0.0f, 0.0f);
	}
	const CLodMeshletUvDescriptor desc = Load<CLodMeshletUvDescriptor>(
		m_page, static_cast<size_t>(m_header.uvDescriptorOffset) +
			(static_cast<size_t>(meshletIndex) * m_header.uvSetCount + uvSet) * sizeof(CLodMeshletUvDescriptor));
	const uint32_t bitstreamBase = Load<uint32_t>(m_page, static_cast<size_t>(m_header.uvBitstreamDirectoryOffset) + uvSet * 4u);
	const uint32_t bitsU = desc.uvBits & 0xFFu;
	const uint32_t bitsV = (desc.uvBits >> 8u) & 0xFFu;
	uint64_t cursor = static_cast<uint64_t>(bitstreamBase) * 8u + desc.uvBitOffset +
		static_cast<uint64_t>(vertexIndex) * (bitsU + bitsV);
	auto readBits = [&](uint32_t count) -> uint32_t {
		uint32_t value = 0u;
		for (uint32_t bit = 0; bit < count; ++bit, ++cursor) {
			const size_t byte = static_cast<size_t>(cursor >> 3u);
			if (byte >= m_page.size()) break;
			const uint32_t b = (static_cast<uint32_t>(m_page[byte]) >> (cursor & 7u)) & 1u;
			value |= b << bit;
		}
		return value;
	};
	const uint32_t u = readBits(bitsU);
	const uint32_t v = readBits(bitsV);
	(void)meshlet;
	return DirectX::XMFLOAT2(desc.uvMinU + static_cast<float>(u) * desc.uvScaleU, desc.uvMinV + static_cast<float>(v) * desc.uvScaleV);
}

DirectX::XMFLOAT3 TrianglePage::Color(const TriangleMeshlet& meshlet, uint32_t vertexIndex) const
{
	if (!HasColors()) return DirectX::XMFLOAT3(1.0f, 1.0f, 1.0f);
	const uint32_t word = Load<uint32_t>(m_page, static_cast<size_t>(m_header.colorArrayOffset) +
		(static_cast<size_t>(meshlet.descriptor.vertexAttributeOffset) + vertexIndex) * sizeof(uint32_t));
	return DirectX::XMFLOAT3((word & 0xFFu) / 255.0f, ((word >> 8u) & 0xFFu) / 255.0f, ((word >> 16u) & 0xFFu) / 255.0f);
}

std::vector<PageStream> TrianglePage::Streams() const
{
	// Stage 6 step 2: the remap blocks follow the triangle stream; their region starts at the first block.
	uint32_t uvRemapOffset = 0u;
	if (HasUvRemap()) {
		for (uint32_t meshletIndex = 0; meshletIndex < m_header.meshletCount; ++meshletIndex) {
			const std::span<const std::byte> block = UvRemapBlock(meshletIndex);
			if (!block.empty()) {
				const uint32_t offset = static_cast<uint32_t>(block.data() - m_page.data());
				uvRemapOffset = uvRemapOffset == 0u ? offset : std::min(uvRemapOffset, offset);
			}
		}
	}
	// Stage 6 step 3: the normal spread blocks follow the remap blocks.
	uint32_t normalSpreadOffset = 0u;
	if (HasNormalSpread()) {
		for (uint32_t meshletIndex = 0; meshletIndex < m_header.meshletCount; ++meshletIndex) {
			const std::span<const std::byte> block = NormalSpreadBlock(meshletIndex);
			if (!block.empty()) {
				const uint32_t offset = static_cast<uint32_t>(block.data() - m_page.data());
				normalSpreadOffset = normalSpreadOffset == 0u ? offset : std::min(normalSpreadOffset, offset);
			}
		}
	}
	// The host words follow the core descriptors.
	const uint32_t hostWordOffset = HasHostWords()
		? m_header.descriptorOffset + m_header.meshletCount * static_cast<uint32_t>(sizeof(CLodMeshletDescriptor))
		: 0u;
	// In the order the encoder lays them out. An offset of 0 means the stream is absent.
	const struct { const char* name; uint32_t offset; } layout[] = {
		{ "header", 0u },
		{ "meshlet_descriptors", m_header.descriptorOffset },
		{ "host_words", hostWordOffset },
		{ "uv_descriptors", m_header.uvDescriptorOffset },
		{ "positions", m_header.positionBitstreamOffset },
		{ "normals", m_header.normalArrayOffset },
		{ "tangent_frames", m_header.tangentFrameArrayOffset },
		{ "colors", m_header.colorArrayOffset },
		{ "joints", m_header.jointArrayOffset },
		{ "weights", m_header.weightArrayOffset },
		{ "uvs", m_header.uvBitstreamDirectoryOffset },
		{ "bone_indices", m_header.boneIndexStreamOffset },
		{ "triangles", m_header.triangleStreamOffset },
		{ "uv_remap", uvRemapOffset },
		{ "normal_spread", normalSpreadOffset },
	};
	std::vector<PageStream> streams;
	size_t index = 0;
	for (const auto& entry : layout) {
		const size_t current = index++;
		if (current != 0u && entry.offset == 0u) {
			continue;
		}
		uint64_t end = m_page.size();
		for (size_t next = current + 1u; next < std::size(layout); ++next) {
			if (layout[next].offset != 0u) {
				end = layout[next].offset;
				break;
			}
		}
		streams.push_back({ entry.name, end - entry.offset });
	}
	return streams;
}

bool VoxelPage::Parse(std::span<const std::byte> page, VoxelPage& out, std::string* outError)
{
	if (page.size() < sizeof(CLodVoxelPageHeader)) {
		return Fail(outError, std::format("voxel page of {} bytes is smaller than its header", page.size()));
	}
	if (GetPageKind(page) != PageKind::Voxel) {
		return Fail(outError, "page does not have the voxel page magic");
	}
	out.m_page = page;
	out.m_header = Load<CLodVoxelPageHeader>(page, 0);
	const CLodVoxelPageHeader& header = out.m_header;
	if (header.clusterRecordStride != sizeof(CLodVoxelClusterRecord) || header.cubeRecordStride != sizeof(CLodVoxelCubeRecord) ||
		header.attributeSampleStride != sizeof(CLodVoxelAttributeSample)) {
		return Fail(outError, std::format(
			"voxel page strides {}/{}/{} do not match this build",
			header.clusterRecordStride, header.cubeRecordStride, header.attributeSampleStride));
	}
	if (!RangeFits(header.descriptorOffset, static_cast<uint64_t>(header.clusterCount) * sizeof(CLodVoxelClusterRecord), page.size())) {
		return Fail(outError, std::format("{} voxel clusters do not fit in the page", header.clusterCount));
	}
	if (!RangeFits(header.cubeRecordsOffset, static_cast<uint64_t>(header.cubeCount) * sizeof(CLodVoxelCubeRecord), page.size())) {
		return Fail(outError, std::format("{} voxel cubes do not fit in the page", header.cubeCount));
	}

	uint64_t attributeCount = 0;
	for (uint32_t cubeIndex = 0; cubeIndex < header.cubeCount; ++cubeIndex) {
		const CLodVoxelCubeRecord cube = out.Cube(cubeIndex);
		if (cube.firstAttribute != attributeCount) {
			return Fail(outError, std::format(
				"voxel cube {} starts at attribute {} but {} attributes precede it", cubeIndex, cube.firstAttribute, attributeCount));
		}
		attributeCount += static_cast<uint64_t>(std::popcount(cube.occupancyMask));
	}
	if (!RangeFits(header.attributeSamplesOffset, attributeCount * sizeof(CLodVoxelAttributeSample), page.size())) {
		return Fail(outError, std::format("{} voxel attributes do not fit in the page", attributeCount));
	}
	out.m_attributeCount = static_cast<uint32_t>(attributeCount);
	for (uint32_t clusterIndex = 0; clusterIndex < header.clusterCount; ++clusterIndex) {
		const CLodVoxelClusterRecord cluster = out.Cluster(clusterIndex);
		if (static_cast<uint64_t>(cluster.firstCube) + cluster.cubeCount > header.cubeCount) {
			return Fail(outError, std::format(
				"voxel cluster {} cubes [{}, +{}) exceed the page's {}", clusterIndex, cluster.firstCube, cluster.cubeCount, header.cubeCount));
		}
	}
	return true;
}

CLodVoxelClusterRecord VoxelPage::Cluster(uint32_t clusterIndex) const
{
	return Load<CLodVoxelClusterRecord>(
		m_page, m_header.descriptorOffset + static_cast<size_t>(clusterIndex) * sizeof(CLodVoxelClusterRecord));
}

CLodVoxelCubeRecord VoxelPage::Cube(uint32_t cubeIndex) const
{
	return Load<CLodVoxelCubeRecord>(
		m_page, m_header.cubeRecordsOffset + static_cast<size_t>(cubeIndex) * sizeof(CLodVoxelCubeRecord));
}

CLodVoxelAttributeSample VoxelPage::Attribute(uint32_t attributeIndex) const
{
	return Load<CLodVoxelAttributeSample>(
		m_page, m_header.attributeSamplesOffset + static_cast<size_t>(attributeIndex) * sizeof(CLodVoxelAttributeSample));
}

std::vector<PageStream> VoxelPage::Streams() const
{
	return {
		{ "header", m_header.descriptorOffset },
		{ "voxel_clusters", static_cast<uint64_t>(m_header.cubeRecordsOffset) - m_header.descriptorOffset },
		{ "voxel_cubes", static_cast<uint64_t>(m_header.attributeSamplesOffset) - m_header.cubeRecordsOffset },
		{ "voxel_attributes", static_cast<uint64_t>(m_header.boneIndexStreamOffset) - m_header.attributeSamplesOffset },
		{ "bone_indices", static_cast<uint64_t>(m_page.size()) - m_header.boneIndexStreamOffset },
	};
}

bool ResolveSegmentMeshPage(
	const ClusterLODPrebuiltData& prebuiltData,
	uint32_t groupIndex,
	const ClusterLODGroupSegment& segment,
	uint32_t& outMeshPageIndex)
{
	if (groupIndex >= prebuiltData.groups.size() || groupIndex + 1u >= prebuiltData.groupPageReferenceOffsets.size()) {
		return false;
	}
	const ClusterLODGroup& group = prebuiltData.groups[groupIndex];
	if (segment.pageIndex < group.pageMapBase || segment.pageIndex - group.pageMapBase >= group.pageCount) {
		return false;
	}
	const uint64_t reference = static_cast<uint64_t>(prebuiltData.groupPageReferenceOffsets[groupIndex]) + (segment.pageIndex - group.pageMapBase);
	if (reference >= prebuiltData.groupPageReferenceOffsets[groupIndex + 1u] || reference >= prebuiltData.groupPageReferences.size()) {
		return false;
	}
	outMeshPageIndex = prebuiltData.groupPageReferences[static_cast<size_t>(reference)];
	return true;
}

}
