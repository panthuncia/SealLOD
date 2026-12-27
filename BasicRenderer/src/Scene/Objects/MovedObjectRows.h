#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <unordered_map>
#include <vector>

#include <BasicRenderer/Streaming/RendererStateArtifacts.h>

namespace org { class IResourceResolver; }

// The object buffers' published versions trail the scene: ObjectManager builds a new one only once the frames that drew with older
// ones have retired. So that a moved object is still drawn where it is, each frame copies the rows written since the version it
// binds over that version (MovedObjectUploadPass). A version's backing therefore holds, for a row an object moved, what was written
// last, while the version's CPU image keeps what was written when it was built.
namespace br::render {

// One buffer's rows to copy into the version a frame binds.
struct MovedRows {
	std::uint32_t stride = 0;
	std::vector<std::uint64_t> rows; // ascending
	std::vector<std::byte> bytes;    // stride bytes for each of `rows`
	// The buffer's write sequence up to which the drawn objects' rows are on the GPU in this frame: the version's own, or that of the
	// newest row copied over it.
	std::uint64_t contentSequence = 0;

	// The row's bytes, or an empty span when it is not among them.
	[[nodiscard]] std::span<const std::byte> Find(std::uint64_t row) const;
};

// Which buffers have moved rows, in the order of MovedObjectRows::buffers.
inline constexpr std::array<std::uint64_t, 3> kMovedRowVariants{
	kObjectPerObjectVariant, kObjectInstanceTransformVariant, kObjectNormalMatrixVariant };

// The resolvers of those buffers' published versions, in the same order.
using MovedRowBuffers = std::array<std::shared_ptr<org::IResourceResolver>, kMovedRowVariants.size()>;

// A frame's moved rows. Immutable.
struct MovedObjectRows {
	std::array<MovedRows, kMovedRowVariants.size()> buffers;

	// Null for a buffer without moved rows (not one of kMovedRowVariants).
	[[nodiscard]] const MovedRows* Find(std::uint64_t variant) const;
};

// One buffer's rows that were written and that the published version may not hold yet. Render thread only. Its size follows the rows
// written since the last published version, not the buffer.
class MovedRowTracker {
public:
	explicit MovedRowTracker(std::uint32_t stride) : m_stride(stride) {}

	// A new object got the row: the buffer held its first contents at `sequence`. A version from before still has the row's former
	// owner, which it may still draw, so the row is not copied over it.
	void Allocated(std::uint64_t row, std::uint64_t sequence);
	// The row's owner wrote it. `bytes` is one row; `sequence` is the buffer's at or after the write.
	void Written(std::uint64_t row, std::span<const std::byte> bytes, std::uint64_t sequence);
	// What to copy over the version with this write sequence and row count, and forgets the rows it holds: a later capture's version
	// is this one or a newer one. A removed object's rows need no call: they are copied until a version holds their last write, as
	// the frames may still draw the object until then, or until their next owner takes them.
	[[nodiscard]] MovedRows Capture(std::uint64_t publishedSequence, std::uint64_t publishedRowCount);

	[[nodiscard]] std::uint32_t Stride() const noexcept { return m_stride; }
	[[nodiscard]] std::size_t Size() const noexcept { return m_entries.size(); }

private:
	struct Entry {
		std::uint64_t allocated = 0; // 0: before anything tracked
		std::uint64_t written = 0;   // 0: not since it was allocated
		std::vector<std::byte> bytes;
	};
	std::uint32_t m_stride = 0;
	std::unordered_map<std::uint64_t, Entry> m_entries; // by row
};

} // namespace br::render
