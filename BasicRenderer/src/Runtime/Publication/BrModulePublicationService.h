#pragma once

#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include <BasicRenderer/Streaming/ArtifactTypes.h>
#include <BasicRenderer/Streaming/PublishedRendererState.h>
#include <BasicRenderer/Streaming/VersionedGpuBuffer.h>
#include "Runtime/Publication/StateBuildRetry.h"
#include <ORGModuleServices/Modules/PublicationService.h>

namespace org { class Resource; class IResourceResolver; }
namespace org::runtime { class IUploadService; }

namespace br::render {

class AsyncStateGraph;
class RendererStateRequestService;

// BasicRenderer's publication service (Module_Resource_Ownership.md C2), over the renderer's state graph.
//
// - A family is a VersionedBufferFamily at { BufferVersion, kModulePublicationPrimaryId, family }. Its versions are built by
//   the renderer's versioned-buffer producer and catalogued under { Modules, ShaderResource, 0, 0, family }.
// - Every post names the newest version of every family in one root, { ModulePublication, 0, 0 }, whose fragment is the
//   manifest's Modules fragment. A frame's manifest holds one root, so a frame binds the versions one root named: a group's
//   families always come from the same post.
// - Resolver(family) is a PublishedStateResourceResolver on that catalog key: a frame resolves the version its manifest lease
//   selected.
// - The renderer acknowledges each committed state (Acknowledge), which lets a superseded version's backing go back to its pool
//   once the frames that may bind it have completed.
//
// - A family's contents are a VersionedGpuBufferJournal: a version is built into a pooled backing and uploads what changed since
//   that backing was filled, whether the intent was writes or a whole image. An intent that changes nothing posts no version. A
//   family the GPU modifies has a CPU image instead, and each of its versions uploads it whole.
inline constexpr std::uint64_t kModulePublicationPrimaryId = 0x4d4f445055420000ull; // "MODPUB"

// One family in a published module state.
struct PublishedModuleFamily {
	std::uint32_t family = 0;
	std::uint32_t group = 0;  // 0: none
	std::uint64_t post = 0;   // the post (Post or PostGroup) whose intents the version holds; a group's families share it
	std::shared_ptr<const PublishedGpuBufferVersion> version;
};

// The Modules fragment's payload: the versions one root named.
struct PublishedModuleState {
	std::uint64_t revision = 0;
	std::vector<PublishedModuleFamily> families;  // in family order; a family without a version yet is absent
	[[nodiscard]] const PublishedModuleFamily* Find(std::uint32_t family) const noexcept {
		for (const auto& entry : families) if (entry.family == family) return &entry;
		return nullptr;
	}
};

// The root's input: what each family's entry must hold.
struct ModulePublicationInput {
	struct Entry {
		std::uint32_t family = 0;
		std::uint32_t group = 0;
		std::uint64_t post = 0;
		ArtifactVersionID version{};
	};
	std::vector<Entry> entries;
};

class BrModulePublicationService final : public org::modules::IModulePublicationService {
public:
	struct Config {
		// Makes the buffer a family's resolver binds before its first version is published. Default: a structured buffer of the
		// growth policy's minimum (CreateIndexedStructuredBuffer). Tests without a device return null.
		std::function<std::shared_ptr<org::Resource>(const org::modules::BufferFamilyDesc&)> makeFallback;
		// The published-state source the resolvers read (PublishedStateSource::ProcessSource by default).
		std::shared_ptr<PublishedStateSource> source;
		// Validate (ValidateFrame) and count every frame: the BR_MODULE_PUBLICATION_VALIDATE environment variable by default.
		bool validate = false;
	};

	BrModulePublicationService(RendererStateRequestService& requests, std::shared_ptr<org::runtime::IUploadService> uploads,
		Config config);
	~BrModulePublicationService() override;
	BrModulePublicationService(const BrModulePublicationService&) = delete;
	BrModulePublicationService& operator=(const BrModulePublicationService&) = delete;

	GroupId CreateGroup(std::string name) override;
	FamilyId RegisterFamily(org::modules::BufferFamilyDesc desc, GroupId group = kNoGroup) override;
	void Post(FamilyId family, org::modules::BufferIntent intent) override;
	void PostGroup(GroupId group, std::vector<std::pair<FamilyId, org::modules::BufferIntent>> intents) override;
	std::shared_ptr<org::IResourceResolver> Resolver(FamilyId family) override;

	// Owner thread, after a commit: the state's versions became the published ones of their families.
	void Acknowledge(const PublishedRendererState& state);
	// Owner thread, each frame: when the newest root failed to build, posts it again after a wait, with new versions of the
	// families whose own failed and the contents of their last intents. A group's versions stay those of one post.
	void RetryFailed();
	// Whether frames may run: the state holds a version, of any age, of every family that was posted. Frames wait for each
	// family's first one, so no frame binds a fallback in place of posted contents.
	[[nodiscard]] bool Ready(const PublishedRendererState* state) const;
	// Owner thread, each frame after its lease is installed, when Config::validate: every group of the lease's module state holds
	// the versions of one post, and each family's resolver resolves the version the state names. Counted in GetStats.
	void ValidateFrame(const PublishedManifestLease& lease);
	[[nodiscard]] bool Validating() const noexcept { return m_config.validate; }
	// Later posts are dropped and the families release their pools. Before the request service stops.
	void Shutdown();

	// Any thread: the revision of the newest root posted (0 before any). A state whose contents assume the versions posted so
	// far (a material state whose bins a grown classification buffer holds) requires the root at least at this revision.
	[[nodiscard]] std::uint64_t PostedRootRevision() const;
	// Any thread: every frame that may bind a root older than this one completed (0 before any). What only older roots name, such
	// as an index into a family that a newer post no longer uses, may be used again.
	[[nodiscard]] std::uint64_t CompletedRootRevision() const;
	// The elements of the version a state names for a family; 0 when it names none.
	[[nodiscard]] static std::uint64_t ElementCount(const PublishedRendererState* state, FamilyId family);

	struct Stats {
		std::uint32_t families = 0;
		std::uint32_t groups = 0;
		std::uint64_t posts = 0;            // Post and PostGroup calls
		std::uint64_t roots = 0;            // roots posted (a post that changed no version posts none)
		std::uint64_t versions = 0;         // family versions posted with new contents
		std::uint64_t acknowledged = 0;     // newest root revision acknowledged
		std::uint64_t framesValidated = 0;
		std::uint64_t groupsValidated = 0;  // group checks over those frames
		std::uint64_t postsBound = 0;       // distinct group posts frames bound
		std::uint64_t growths = 0;          // capacity changes frames bound
		std::uint64_t mixed = 0;            // group checks that found families of different posts, or a version no post named
		std::uint64_t resolverMismatches = 0;
		std::uint64_t unchecked = 0;        // group checks whose post had left the history
	};
	[[nodiscard]] Stats GetStats() const;

private:
	struct FamilyState {
		org::modules::BufferFamilyDesc desc;
		GroupId group = kNoGroup;
		std::unique_ptr<VersionedBufferFamily> family;
		std::shared_ptr<org::IResourceResolver> resolver;
		std::unique_ptr<VersionedGpuBufferJournal> journal;  // null: the GPU writes or modifies the family
		std::vector<std::byte> image;                        // gpuModified: the last intent's contents
		std::uint64_t elementCount = 0;  // the last intent's
		std::uint64_t capacity = 0;
		std::uint64_t gpuRevision = 0;
		std::uint64_t post = 0;
		ArtifactVersionID version{};
		std::uint64_t boundCapacity = 0;  // ValidateFrame's
	};
	struct GroupState {
		std::string name;
		std::vector<FamilyId> members;
		// The member revisions of recent posts, oldest first (ValidateFrame).
		std::vector<std::pair<std::uint64_t, std::vector<std::uint64_t>>> history;
		std::uint64_t boundPost = 0;
	};

	FamilyState& FamilyOf(FamilyId id);
	// Throws std::invalid_argument when the intent does not fit the family.
	void Check(const FamilyState& f, const org::modules::BufferIntent& intent) const;
	void Submit(FamilyState& f, org::modules::BufferIntent intent, std::uint64_t post);
	// Posts a family's last contents as a new version when the one it has failed to build.
	void Reissue(FamilyState& f);
	// `again`: also when the versions are those the last root named.
	void PostRoot(bool again = false);
	void AdvanceCompletedRoot() const;  // under m_mutex

	RendererStateRequestService& m_requests;
	std::shared_ptr<org::runtime::IUploadService> m_uploads;
	Config m_config;
	mutable std::mutex m_mutex;
	bool m_closed = false;
	std::vector<FamilyState> m_families;  // FamilyId - 1
	std::vector<GroupState> m_groups;     // GroupId - 1
	std::uint64_t m_post = 0;
	std::uint64_t m_rootRevision = 0;
	// Acknowledged roots, oldest first, with the retirement clock's point at which the frames before each one have completed.
	mutable std::deque<std::pair<std::uint64_t, std::uint64_t>> m_superseding;
	mutable std::uint64_t m_completedRoot = 0;
	std::vector<ArtifactVersionID> m_rootVersions;  // what the last root named, by family
	StateBuildRetry m_retry;
	Stats m_stats;
	bool m_loggedNoUploads = false;
};

void RegisterModulePublicationProducer(AsyncStateGraph& graph);

// The renderer's service, for module hosts (BrModuleHost::QueryService) and the materials program table. Null without a renderer.
void SetModulePublicationService(std::shared_ptr<BrModulePublicationService> service);
[[nodiscard]] std::shared_ptr<BrModulePublicationService> GetModulePublicationService();

} // namespace br::render
