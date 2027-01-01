#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include <rhi.h>

#include "Render/QueueKind.h"
#include "Resources/ResourceStateTracker.h"

namespace org { class Resource; }

// Copies of a resource's contents to the host, for diagnostics, telemetry and frame captures. ORG's capture service went
// away (its RunReadback replays with kept recordings); BasicRenderer keeps this one for one-off and periodic reads.
//
// Two kinds of capture:
// - After a named pass: the contents as that pass left them. The first request for a (pass, resource) pair adds a copy
//   pass after the anchor, which rebuilds the frame graph once; later requests for the pair reuse it. A buffer that every
//   graph makes anew is another resource after each rebuild: ask for it by identifier, or every request rebuilds the graph.
//   A request whose anchor never runs is never answered, so callers that can lose their anchor need a timeout.
//   An anchor written kReadbackBeforePrefix + <pass> places the copy right before <pass> instead, after every other pass
//   the graph can order ahead of it: the contents as <pass> will read them.
// - After the graph (kReadbackAfterGraph): the end-of-frame contents, copied after the frame's submission without
//   touching the graph. Periodic telemetry should use this. A resource the graph aliases has no end-of-frame contents.
//
// A request that cannot be copied (the resource has no bytes to copy or no backing, or the readback buffer could not be made) is
// answered with ReadbackCaptureResult::failed set and no data. An after-graph request is first retried for some frames.
//
// Callbacks run on the render thread, after the copy's frame completed on the GPU, and may request again.
namespace br {

enum class ReadbackResourceKind : uint8_t {
	Buffer,
	Texture
};

struct ReadbackCaptureDesc {
	ReadbackResourceKind kind = ReadbackResourceKind::Buffer;
	uint64_t resourceId = 0;
	org::RangeSpec range;
};

struct ReadbackCaptureResult {
	ReadbackCaptureDesc desc;
	// A texture's subresources in the data, mip-major within each slice (D3D12 subresource order).
	std::vector<rhi::CopyableFootprint> layouts;
	std::vector<std::byte> data;
	rhi::Format format = rhi::Format::Unknown;
	uint32_t width = 0;
	uint32_t height = 0;
	uint32_t depth = 0;
	// The copy could not be made: data and layouts are empty.
	bool failed = false;
};

using ReadbackCaptureCallback = std::function<void(ReadbackCaptureResult&&)>;

// Set once a frame has taken the request to copy for it. Until the graph has the request's copy pass no frame does, and the first one
// that can takes every request made meanwhile. Null for a request that was refused.
using ReadbackCaptureTaken = std::shared_ptr<const std::atomic<bool>>;

// The anchor name of an after-graph capture.
inline constexpr const char* kReadbackAfterGraph = "__rg_end__";
// The prefix of an anchor that captures before the named pass ("before:UpscalingPass").
inline constexpr std::string_view kReadbackBeforePrefix = "before:";

class ReadbackCaptureService {
public:
	virtual ~ReadbackCaptureService() = default;
	// Any thread. resource must stay alive until the callback (requests hold a reference).
	virtual void RequestReadbackCapture(const std::string& passName, org::Resource* resource, const org::RangeSpec& range,
		ReadbackCaptureCallback callback, org::QueueKind preferredQueueKind = org::QueueKind::Graphics) = 0;
	// A graph resource by its identifier, after a named pass. The copy reads whatever the identifier names in the graph that
	// runs, so the capture survives the rebuild that its new site causes (a rebuild makes new graph-owned resources, and
	// a request holding the old resource would copy memory the new graph aliases elsewhere). Prefer this for graph resources.
	virtual ReadbackCaptureTaken RequestGraphResourceCapture(const std::string& passName, const std::string& resourceIdentifier, const org::RangeSpec& range,
		ReadbackCaptureCallback callback) = 0;
	void RequestReadbackCaptureAfterGraph(org::Resource* resource, const org::RangeSpec& range, ReadbackCaptureCallback callback,
		org::QueueKind preferredQueueKind = org::QueueKind::Graphics) {
		RequestReadbackCapture(kReadbackAfterGraph, resource, range, std::move(callback), preferredQueueKind);
	}
	// Any thread: an after-graph capture of a whole buffer, then every 32-bit word of it set to `word` in the same submission,
	// so the next frame starts from it: a reduction's reset that changes no binding (material footprint feedback, OP6b.2c2).
	virtual void RequestReadbackAndFillAfterGraph(org::Resource* buffer, uint32_t word, ReadbackCaptureCallback callback) = 0;
};

// The renderer's capture service. Null before the renderer initialized and after it shut down.
ReadbackCaptureService* GetReadbackCaptureService();

} // namespace br
