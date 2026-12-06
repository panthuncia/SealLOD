#pragma once

#include <memory>
#include <mutex>
#include <vector>

#include "BasicRenderer/Extensions/VirtualGeometry/CLodFrame.h"

struct UpdateContext;
struct RenderContext;

// BasicRenderer's side of CLod's frame contract (CLodFrame.h): a frame's UpdateContext (and RenderContext, which the renderer makes
// from the same RendererFrameInputs, equal by construction) as a clod::CLodFrame.
namespace br::render {

	class BrCLodFrameSource final : public clod::ICLodFrameSource {
	public:
		std::shared_ptr<const clod::CLodFrame> ReadFrame(const org::IHostExecutionData* hostData) const override;
		// FrameBuildInputs::lastUpdate of the current frame build (BuildUpdateContext's context).
		std::shared_ptr<const clod::CLodFrame> ReadBuildSeed() const override;
		clod::CLodRenderSize BuildRenderSize() const override;

		// The frame of an owned UpdateContext (render, when given, only checks agreement in debug builds). Cached by the update's
		// identity while it lives. Null for a null update.
		std::shared_ptr<const clod::CLodFrame> FrameOf(
			const std::shared_ptr<const UpdateContext>& update, const RenderContext* render = nullptr) const;
		// The cached frame of an UpdateContext, if a read made one and it is still cached; null otherwise. Makes none.
		std::shared_ptr<const clod::CLodFrame> CachedFrameOf(const UpdateContext& update) const;
		// Drops the cached frames (and with them what they keep alive). A later read makes them again.
		void Release() const;
		// Release, and the cached view conversions too.
		void ReleaseCachedFrames() const override;

	private:
		// A frame is kept while something besides the frame holds its UpdateContext; entries whose update only the frame
		// holds are dropped on the next lookup. The frame owns its update, so a cached key's address is never reused.
		struct Entry {
			const UpdateContext* update = nullptr;
			std::shared_ptr<const clod::CLodFrame> frame;  // its hostOwner is the update
		};
		// Moves the entries whose frame is over into `dropped`, for the caller to destroy after unlocking. Under m_mutex.
		void PruneLocked(std::vector<Entry>& dropped) const;
		// More than the frames in flight, the staged stand-ins and the build seed together; the oldest goes first past it.
		static constexpr size_t kMaxEntries = 16u;
		mutable std::mutex m_mutex;
		mutable std::vector<Entry> m_entries;
	};

	// BasicRenderer's frame source, the one CLodFrameSource() returns while no host set another. Process-wide, never destroyed
	// before exit.
	BrCLodFrameSource& DefaultBrCLodFrameSource();

	// Converts one UpdateContext to a frame, uncached. The frame keeps `owner` (whatever keeps `update` alive) as its hostOwner.
	std::shared_ptr<const clod::CLodFrame> MakeBrCLodFrame(const UpdateContext& update, std::shared_ptr<const void> owner);

} // namespace br::render
