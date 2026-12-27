// A moved object is drawn with this frame's transform and last frame's previous transform, although the object buffers' published
// versions trail the scene: each frame copies the rows written since the version it binds over that version (MovedRowTracker,
// PlanMovedRowUpload). CPU only.
#include "seq_renderer_settings.h" // tests/Regression: Control, Finish

#include "Scene/Objects/MovedObjectRows.h"
#include "Scene/Objects/RenderPasses/MovedObjectUploadPass.h"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <span>
#include <vector>

namespace d158 {

using namespace br::render;

struct Row {
	std::uint32_t current = 0;
	std::uint32_t previous = 0;
	bool operator==(const Row&) const = default;
};
constexpr std::uint32_t kStride = sizeof(Row);

int result = seq::kPass;
void Expect(bool holds, const char* what) {
	if (holds) return;
	std::printf("BUG d158: expected: %s\n", what);
	result = seq::kBug;
}

std::span<const std::byte> Bytes(const Row& row) { return std::as_bytes(std::span(&row, 1)); }

bool Holds(const MovedRows& rows, std::uint64_t row, Row expected) {
	const auto bytes = rows.Find(row);
	return bytes.size() == kStride && std::memcmp(bytes.data(), &expected, kStride) == 0;
}

void Rows() {
	{
		MovedRowTracker tracker(kStride);
		tracker.Written(3, Bytes({ 2, 1 }), 11);
		const auto moved = tracker.Capture(10, 8);
		Expect(moved.rows.size() == 1 && Holds(moved, 3, { 2, 1 }), "a row written after the version is copied over it");
		Expect(moved.contentSequence == 11, "the frame's contents are as new as the copied row");
		Expect(moved.Find(2).empty(), "a row nobody wrote is not copied");
		Expect(Holds(tracker.Capture(10, 8), 3, { 2, 1 }), "the row is copied again while the frames bind the same version");
		tracker.Written(3, Bytes({ 2, 2 }), 12); // it stopped
		Expect(Holds(tracker.Capture(11, 8), 3, { 2, 2 }), "a version with the move does not end the copies of the stop after it");
		const auto settled = tracker.Capture(12, 8);
		Expect(settled.rows.empty() && settled.contentSequence == 12 && tracker.Size() == 0, "a version with the last write ends the copies");
	}
	{
		MovedRowTracker tracker(kStride);
		tracker.Allocated(5, 20);
		tracker.Written(5, Bytes({ 7, 6 }), 21);
		Expect(tracker.Capture(19, 8).rows.empty(), "a new object's row is not copied over a version from before it");
		Expect(Holds(tracker.Capture(20, 8), 5, { 7, 6 }), "a new object's row is copied over the first version that has the object");
	}
	{
		MovedRowTracker tracker(kStride);
		tracker.Written(5, Bytes({ 1, 0 }), 30); // the former owner's, which was then removed
		Expect(Holds(tracker.Capture(29, 8), 5, { 1, 0 }), "a removed object's row is copied while a version may still draw it");
		tracker.Allocated(5, 31);
		Expect(tracker.Capture(30, 8).rows.empty(), "the next owner's row is not copied over the former owner's");
		tracker.Written(5, Bytes({ 9, 9 }), 32);
		Expect(Holds(tracker.Capture(31, 8), 5, { 9, 9 }), "the next owner's row is copied once a version has it");
	}
	{
		MovedRowTracker tracker(kStride);
		tracker.Written(8, Bytes({ 1, 1 }), 41);
		Expect(tracker.Capture(40, 8).rows.empty(), "a row past the version's end is not copied");
		Expect(Holds(tracker.Capture(40, 9), 8, { 1, 1 }), "and is kept for a version that has the row");
	}
}

void Uploads() {
	MovedObjectRows moved;
	MovedRowTracker tracker(kStride);
	for (const std::uint32_t row : { 9u, 4u, 6u, 5u }) tracker.Written(row, Bytes({ row, row }), 2);
	moved.buffers[0] = tracker.Capture(1, 16);
	moved.buffers[2] = tracker.Capture(1, 5); // row 4 only
	const auto upload = PlanMovedRowUpload(moved);
	const auto is = [&](std::size_t i, std::uint32_t buffer, std::uint64_t source, std::uint64_t destination, std::uint64_t rows) {
		const auto& copy = upload.copies[i];
		return copy.buffer == buffer && copy.sourceOffset == source * kStride && copy.destinationOffset == destination * kStride &&
			copy.size == rows * kStride;
	};
	Expect(upload.stagingBytes == 5 * kStride, "the staging bytes are the moved rows");
	Expect(upload.copies.size() == 3 && is(0, 0, 0, 4, 3) && is(1, 0, 3, 9, 1) && is(2, 2, 4, 4, 1), "adjacent rows are one copy");
}

// Objects that move for a while and stop, one of which never moves, against versions published every few frames. Every frame's
// picture must have the scene's rows.
void Frames() {
	constexpr std::uint32_t objects = 6, frames = 40, publishEvery = 5, versionsBehind = 3;
	struct Version { std::uint64_t sequence = 0; std::vector<Row> rows; };
	std::vector<Row> scene(objects);
	std::uint64_t sequence = 1;
	std::deque<Version> built{ { sequence, scene } };
	Version bound = built.front();
	MovedRowTracker tracker(kStride);
	bool current = true, onlyMoved = true;
	for (std::uint32_t frame = 1; frame <= frames; ++frame) {
		for (std::uint32_t object = 1; object < objects; ++object) {
			const Row next{ frame <= object * 5 ? frame : scene[object].current, scene[object].current };
			if (next == scene[object]) continue;
			scene[object] = next;
			tracker.Written(object, Bytes(next), ++sequence);
		}
		if (frame % publishEvery == 0) built.push_back({ sequence, scene });
		if (frame % publishEvery == versionsBehind && built.size() > 1) {
			built.pop_front();
			bound = built.front();
		}
		const auto moved = tracker.Capture(bound.sequence, objects);
		// The backing keeps what was copied over it; `bound` is that backing.
		for (const auto row : moved.rows) std::memcpy(&bound.rows[row], moved.Find(row).data(), kStride);
		current &= bound.rows == scene;
		onlyMoved &= moved.Find(0).empty();
	}
	Expect(current, "every frame draws the scene's current and previous transforms");
	Expect(onlyMoved, "an object that never moves is never copied");
	Expect(tracker.Size() == 0, "nothing is tracked once every object has stopped and a version holds it");
}

int Test() {
	MovedRowTracker still(kStride);
	const auto none = still.Capture(7, 8);
	MovedObjectRows nothing;
	if (!seq::Control(none.rows.empty() && none.contentSequence == 7 && PlanMovedRowUpload(nothing).copies.empty(),
			"with no moved object nothing is copied")) return seq::kBroken;
	Rows();
	Uploads();
	Frames();
	return result;
}

} // namespace d158

int main() { return seq::Finish(&d158::Test); }
