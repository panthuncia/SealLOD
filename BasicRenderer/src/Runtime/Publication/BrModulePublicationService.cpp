#include "Runtime/Publication/BrModulePublicationService.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <unordered_set>

#include <BasicRenderer/Diagnostics/ModulePublicationStats.h>
#include <BasicRenderer/Extensions/Resources/PublishedStateResourceResolver.h>
#include <BasicRenderer/Streaming/RendererStateRequestService.h>
#include "Runtime/Renderer/FrameClock.h"
#include "Runtime/StateGraph/AsyncStateGraph.h"
#include "Resources/Buffers/Buffer.h"
#include "Resources/Resource.h"
#include "Utilities/Utilities.h"
#include <spdlog/spdlog.h>

namespace br::render {
namespace {

constexpr std::size_t kGroupHistory = 64;
// Changed ranges a family's journal keeps for backings that lag behind: one older than that is written whole.
constexpr std::size_t kJournalWrites = 1024;

bool EnvironmentFlag(const char* name) {
	char* value = nullptr;
	std::size_t length = 0;
	const bool set = _dupenv_s(&value, &length, name) == 0 && value && value[0] == '1';
	std::free(value);
	return set;
}

PublishedResourceKey CatalogKey(std::uint32_t family) {
	return { PublishedFragmentKind::Modules, PublishedResourceUsage::ShaderResource, 0, 0, family };
}

std::shared_ptr<org::Resource> DefaultFallback(const org::modules::BufferFamilyDesc& desc) {
	org::Resource::ScopedECSRegistrationSuppression suppressECS;
	auto buffer = CreateIndexedStructuredBuffer(static_cast<std::size_t>((std::max<std::uint64_t>)(desc.growth.minimum, 1u)),
		desc.elementStride, desc.gpuWritten || desc.gpuModified);
	buffer->SetName("ModulePublicationFallback::" + desc.name);
	return buffer;
}

ArtifactBuildResult BuildModulePublication(const ArtifactBuildContext& context) {
	const auto input = context.input.Get<ModulePublicationInput>();
	if (!input) return ArtifactBuildResult::Failure("module publication input missing");
	auto state = std::make_shared<PublishedModuleState>();
	state->revision = context.revision;
	auto root = std::make_shared<RendererStateFragmentArtifact>();
	for (const auto& entry : input->entries) {
		std::shared_ptr<const PublishedGpuBufferVersion> version;
		const RendererStateFragmentArtifact* versionRoot = nullptr;
		for (const auto& dependency : context.dependencies) {
			if (dependency.key != entry.version.address || dependency.revision != entry.version.revision) continue;
			versionRoot = dependency.payload.Get<RendererStateFragmentArtifact>().get();
			version = versionRoot ? versionRoot->fragment.payload.Get<PublishedGpuBufferVersion>() : nullptr;
			break;
		}
		// The requirements are exact, so this is a version that has not reached them yet: wait for it, or for the root that
		// supersedes this one.
		if (!version) return ArtifactBuildResult::Retry(std::chrono::milliseconds(1));
		state->families.push_back({ entry.family, entry.group, entry.post, version });
		root->fragment.resourceHolds.push_back(version);
		root->catalogEntries.insert(root->catalogEntries.end(), versionRoot->catalogEntries.begin(), versionRoot->catalogEntries.end());
	}
	root->kind = PublishedFragmentKind::Modules;
	root->fragment.revision = context.revision;
	root->fragment.payload = ArtifactPayload::Make<PublishedModuleState>(std::move(state));
	return ArtifactBuildResult::Ready(ArtifactPayload::Make<RendererStateFragmentArtifact>(std::move(root)));
}

struct ProcessService {
	std::mutex mutex;
	std::shared_ptr<BrModulePublicationService> service;
};
ProcessService& Process() {
	static ProcessService process;
	return process;
}

} // namespace

BrModulePublicationService::BrModulePublicationService(RendererStateRequestService& requests,
	std::shared_ptr<org::runtime::IUploadService> uploads, Config config)
	: m_requests(requests), m_uploads(std::move(uploads)), m_config(std::move(config)) {
	if (!m_config.makeFallback) m_config.makeFallback = DefaultFallback;
	if (!m_config.source) m_config.source = PublishedStateSource::ProcessSource();
	if (!m_config.validate) m_config.validate = EnvironmentFlag("BR_MODULE_PUBLICATION_VALIDATE");
	if (m_config.validate) spdlog::info("Module publications: every frame's groups are validated (BR_MODULE_PUBLICATION_VALIDATE)");
}

BrModulePublicationService::~BrModulePublicationService() = default;

BrModulePublicationService::FamilyState& BrModulePublicationService::FamilyOf(FamilyId id) {
	if (id == 0 || id > m_families.size()) throw std::invalid_argument("Module publications: unknown family " + std::to_string(id));
	return m_families[id - 1];
}

BrModulePublicationService::GroupId BrModulePublicationService::CreateGroup(std::string name) {
	std::scoped_lock lock(m_mutex);
	m_groups.push_back({ std::move(name), {}, {}, 0 });
	m_stats.groups = static_cast<std::uint32_t>(m_groups.size());
	return static_cast<GroupId>(m_groups.size());
}

BrModulePublicationService::FamilyId BrModulePublicationService::RegisterFamily(org::modules::BufferFamilyDesc desc, GroupId group) {
	if (desc.elementStride == 0) throw std::invalid_argument("Module publications: family '" + desc.name + "' has no element stride");
	if (desc.gpuWritten && desc.gpuModified)
		throw std::invalid_argument("Module publications: family '" + desc.name + "': gpuWritten or gpuModified, not both");
	std::scoped_lock lock(m_mutex);
	if (group != kNoGroup && group > m_groups.size())
		throw std::invalid_argument("Module publications: family '" + desc.name + "': unknown group " + std::to_string(group));
	const auto id = static_cast<FamilyId>(m_families.size() + 1);
	FamilyState f;
	f.group = group;
	f.family = std::make_unique<VersionedBufferFamily>(m_requests.VersionedBuffers(), VersionedBufferFamily::Config{
		.address = { ArtifactKind::BufferVersion, kModulePublicationPrimaryId, id },
		.debugName = "Module::" + desc.name,
		.elementStride = desc.elementStride,
		.unorderedAccess = desc.gpuWritten || desc.gpuModified,
		.catalogOwner = PublishedFragmentKind::Modules,
		.catalogUsage = PublishedResourceUsage::ShaderResource,
		.catalogVariant = id,
		.gpuWritten = desc.gpuWritten });
	if (!desc.gpuWritten && !desc.gpuModified) {
		f.journal = std::make_unique<VersionedGpuBufferJournal>(desc.elementStride);
		f.journal->SetHistoryLimit(kJournalWrites);
		f.journal->SetBackingPool(f.family->Configuration().pool);
	}
	auto resolver = std::make_shared<PublishedStateResourceResolver>(m_config.source, CatalogKey(id), m_config.makeFallback(desc), true);
	// A family's passes name its views by resource name, and a family's backing already changes under them as it grows. So
	// the fallback stands in before the first publication too: a scalar use (indirect arguments) has its one member.
	resolver->UseFallbackBeforeFirstPublication();
	f.resolver = std::move(resolver);
	f.desc = std::move(desc);
	m_families.push_back(std::move(f));
	m_rootVersions.emplace_back();
	if (group != kNoGroup) m_groups[group - 1].members.push_back(id);
	m_stats.families = static_cast<std::uint32_t>(m_families.size());
	return id;
}

void BrModulePublicationService::Check(const FamilyState& f, const org::modules::BufferIntent& intent) const {
	const auto fail = [&](const std::string& why) {
		throw std::invalid_argument("Module publications: family '" + f.desc.name + "': " + why);
	};
	if (f.desc.gpuWritten && (!intent.image.empty() || !intent.writes.empty())) fail("a gpuWritten family takes no contents");
	if (!intent.image.empty() && !intent.writes.empty()) fail("an intent has an image or writes, not both");
	if (!intent.image.empty() && intent.image.size() != intent.elementCount * f.desc.elementStride)
		fail("the image has " + std::to_string(intent.image.size()) + " bytes, not elementCount * elementStride");
	for (const auto& write : intent.writes) {
		const std::uint64_t bytes = intent.elementCount * f.desc.elementStride;
		if (write.byteOffset > bytes || write.bytes.size() > bytes - write.byteOffset) fail("a write ends past the version's elements");
	}
}

void BrModulePublicationService::Submit(FamilyState& f, org::modules::BufferIntent intent, std::uint64_t post) {
	const std::uint64_t stride = f.desc.elementStride;
	const auto fail = [&](const std::string& why) {
		throw std::runtime_error("Module publications: family '" + f.desc.name + "': " + why);
	};
	const std::uint64_t capacity = (std::max)(intent.capacity, f.desc.growth.Next(f.capacity, intent.elementCount));
	ArtifactVersionID version{};
	if (f.desc.gpuWritten) {
		const auto result = f.family->RequestGpuWritten(m_requests, m_uploads, f.gpuRevision + 1, intent.elementCount, capacity);
		if (!result) fail("the version was refused (status " + std::to_string(static_cast<int>(result.status)) + ")");
		++f.gpuRevision;
		version = result.version;
	} else if (f.journal) {
		std::vector<VersionedGpuBufferJournal::ByteWrite> writes;
		if (!intent.image.empty()) writes.push_back({ 0, intent.image });
		else for (const auto& write : intent.writes) writes.push_back({ write.byteOffset, write.bytes });
		// An intent that changes nothing keeps the revision, so it posts no version.
		const std::uint64_t revision = f.journal->Commit(writes, intent.elementCount, capacity, true);
		version = revision == f.version.revision ? f.version
			: f.family->PostCapture(m_requests, m_uploads, revision, f.journal->CaptureDesired());
		if (version.revision == 0) fail("the version was not posted");
	} else {
		if (!intent.image.empty()) f.image = std::move(intent.image);
		else {
			f.image.resize(intent.elementCount * stride);
			for (const auto& write : intent.writes) {
				if (!write.bytes.empty()) std::memcpy(f.image.data() + write.byteOffset, write.bytes.data(), write.bytes.size());
			}
		}
		// A GPU-modified family's every intent is a new version, even with the last one's contents: the GPU changed the buffer.
		version = f.family->PostSnapshot(m_requests, m_uploads, ++f.gpuRevision, std::span<const std::byte>(f.image), intent.elementCount, capacity);
		if (version.revision == 0) fail("the version was not posted");
	}
	f.elementCount = intent.elementCount;
	f.capacity = capacity;
	if (version.revision != f.version.revision || version.address != f.version.address) ++m_stats.versions;
	f.version = version;
	f.post = post;
}

void BrModulePublicationService::Reissue(FamilyState& f) {
	if (!StateBuildRetry::Ended(m_requests, f.version)) return;
	ArtifactVersionID version{};
	if (f.desc.gpuWritten) {
		if (const auto result = f.family->RequestGpuWritten(m_requests, m_uploads, f.gpuRevision + 1, f.elementCount, f.capacity)) {
			++f.gpuRevision;
			version = result.version;
		}
	} else if (f.journal) {
		// A commit that writes nothing: the same contents under the next revision.
		const std::uint64_t revision = f.journal->Commit({}, f.elementCount, f.capacity);
		version = f.family->PostCapture(m_requests, m_uploads, revision, f.journal->CaptureDesired());
	} else {
		version = f.family->PostSnapshot(m_requests, m_uploads, ++f.gpuRevision, std::span<const std::byte>(f.image), f.elementCount, f.capacity);
	}
	if (version.revision == 0) return;  // refused: the root fails again, and so waits again
	++m_stats.versions;
	f.version = version;
	if (f.group == kNoGroup) return;
	// No root that named the failed version was published, so the post's record can name the new one.
	auto& g = m_groups[f.group - 1];
	const auto member = static_cast<std::size_t>(std::ranges::find(g.members, static_cast<FamilyId>(&f - m_families.data() + 1)) - g.members.begin());
	for (auto& [post, revisions] : g.history)
		if (post == f.post && member < revisions.size()) revisions[member] = version.revision;
}

void BrModulePublicationService::RetryFailed() {
	std::scoped_lock lock(m_mutex);
	if (m_closed) return;
	if (m_retry.Due(m_requests, { { ArtifactKind::ModulePublication, 0, 0 }, m_rootRevision, 0 }, m_stats.acknowledged, "Module publication"))
		PostRoot(true);
}

void BrModulePublicationService::PostRoot(bool again) {
	// A root names every family's version, so one that failed would fail this root too, whichever family was posted.
	if (m_retry.Failures() != 0 && m_retry.WaitOver(StateBuildRetry::Clock::now()))
		for (auto& f : m_families) Reissue(f);
	// A post whose intents changed no version (the same contents again) needs no root: the published one names those versions.
	bool changed = false;
	for (std::size_t index = 0; index < m_families.size(); ++index) changed |= m_families[index].version != m_rootVersions[index];
	if (!changed && !again) return;
	auto input = std::make_shared<ModulePublicationInput>();
	std::vector<ArtifactRequirement> requirements;
	for (std::size_t index = 0; index < m_families.size(); ++index) {
		const auto& f = m_families[index];
		m_rootVersions[index] = f.version;
		if (f.version.revision == 0) continue;
		input->entries.push_back({ static_cast<std::uint32_t>(index + 1), f.group, f.post, f.version });
		requirements.push_back(Exact(f.version, ArtifactReadiness::UploadSubmitted));
	}
	const std::uint64_t revision = ++m_rootRevision;
	++m_stats.roots;
	m_requests.PostLatest({ { ArtifactKind::ModulePublication, 0, 0 }, revision, std::move(requirements),
		ArtifactPayload::Make<ModulePublicationInput>(std::move(input)), revision });
}

void BrModulePublicationService::Post(FamilyId family, org::modules::BufferIntent intent) {
	std::scoped_lock lock(m_mutex);
	auto& f = FamilyOf(family);
	if (f.group != kNoGroup) throw std::invalid_argument("Module publications: family '" + f.desc.name + "' is in a group: post with PostGroup");
	Check(f, intent);
	if (m_closed) return;
	if (!m_uploads) {
		if (!std::exchange(m_loggedNoUploads, true)) spdlog::error("Module publications: no upload service; posts are dropped");
		return;
	}
	++m_stats.posts;
	Submit(f, std::move(intent), ++m_post);
	PostRoot();
}

void BrModulePublicationService::PostGroup(GroupId group, std::vector<std::pair<FamilyId, org::modules::BufferIntent>> intents) {
	std::scoped_lock lock(m_mutex);
	if (group == kNoGroup || group > m_groups.size()) throw std::invalid_argument("Module publications: unknown group " + std::to_string(group));
	auto& g = m_groups[group - 1];
	std::unordered_set<FamilyId> named;
	for (const auto& [family, intent] : intents) {
		if (std::ranges::find(g.members, family) == g.members.end() || !named.insert(family).second)
			throw std::invalid_argument("Module publications: group '" + g.name + "': family " + std::to_string(family) + " is not a member, or is named twice");
	}
	if (named.size() != g.members.size()) throw std::invalid_argument("Module publications: group '" + g.name + "': every family needs an intent");
	// Every intent is checked before any is submitted: a group never posts part of a set.
	for (const auto& [family, intent] : intents) Check(FamilyOf(family), intent);
	if (m_closed) return;
	if (!m_uploads) {
		if (!std::exchange(m_loggedNoUploads, true)) spdlog::error("Module publications: no upload service; posts are dropped");
		return;
	}
	++m_stats.posts;
	const std::uint64_t post = ++m_post;
	for (auto& [family, intent] : intents) Submit(FamilyOf(family), std::move(intent), post);
	std::vector<std::uint64_t> revisions;
	for (const FamilyId member : g.members) revisions.push_back(FamilyOf(member).version.revision);
	g.history.emplace_back(post, std::move(revisions));
	if (g.history.size() > kGroupHistory) g.history.erase(g.history.begin());
	PostRoot();
}

std::shared_ptr<org::IResourceResolver> BrModulePublicationService::Resolver(FamilyId family) {
	std::scoped_lock lock(m_mutex);
	return FamilyOf(family).resolver;
}

void BrModulePublicationService::Acknowledge(const PublishedRendererState& state) {
	const auto published = state.modules.payload.Get<PublishedModuleState>();
	if (!published) return;
	std::scoped_lock lock(m_mutex);
	if (published->revision <= m_stats.acknowledged || m_closed) return;
	for (const auto& entry : published->families) {
		if (entry.family == 0 || entry.family > m_families.size()) continue;
		auto& f = m_families[entry.family - 1];
		if (f.family) f.family->Acknowledge(entry.version);
		if (f.journal) f.journal->Acknowledge(entry.version);
	}
	m_stats.acknowledged = published->revision;
	AdvanceCompletedRoot();
	// Every frame counted so far may bind an older root, and the one after them may be under way. Not VersionedBufferRuntime's clock: it also
	// advances whenever the state graph lets go of versions.
	m_superseding.emplace_back(published->revision, RendererFrameClock().Submitted() + 1u);
}

void BrModulePublicationService::AdvanceCompletedRoot() const {
	const std::uint64_t completed = RendererFrameClock().Finished();
	for (; !m_superseding.empty() && m_superseding.front().second <= completed; m_superseding.pop_front())
		m_completedRoot = m_superseding.front().first;
}

std::uint64_t BrModulePublicationService::CompletedRootRevision() const {
	std::scoped_lock lock(m_mutex);
	if (!m_closed) AdvanceCompletedRoot();
	return m_completedRoot;
}

bool BrModulePublicationService::Ready(const PublishedRendererState* state) const {
	const auto published = state ? state->modules.payload.Get<PublishedModuleState>() : nullptr;
	std::scoped_lock lock(m_mutex);
	if (m_rootRevision == 0 || m_closed) return true;
	if (!published) return false;
	for (std::size_t index = 0; index < m_families.size(); ++index) {
		if (m_families[index].version.revision != 0 && !published->Find(static_cast<FamilyId>(index + 1))) return false;
	}
	return true;
}

std::uint64_t BrModulePublicationService::ElementCount(const PublishedRendererState* state, FamilyId family) {
	const auto published = state ? state->modules.payload.Get<PublishedModuleState>() : nullptr;
	const auto* entry = published ? published->Find(family) : nullptr;
	return entry && entry->version ? entry->version->elementCount : 0u;
}

void BrModulePublicationService::ValidateFrame(const PublishedManifestLease& lease) {
	if (!m_config.validate || !lease.state) return;
	const auto published = lease.state->modules.payload.Get<PublishedModuleState>();
	std::scoped_lock lock(m_mutex);
	if (m_closed) return;
	++m_stats.framesValidated;
	if (!published) return;
	for (auto& f : m_families) {
		const auto id = static_cast<FamilyId>(&f - m_families.data() + 1);
		const auto* entry = published->Find(id);
		if (!entry || !entry->version) continue;
		// The resolver binds the newest lease: this frame's.
		const auto resolved = f.resolver->Resolve();
		if (resolved.size() != 1 || resolved.front() != entry->version->resource) ++m_stats.resolverMismatches;
		if (f.boundCapacity != 0 && f.boundCapacity != entry->version->capacity) ++m_stats.growths;
		f.boundCapacity = entry->version->capacity;
	}
	for (std::size_t index = 0; index < m_groups.size(); ++index) {
		auto& g = m_groups[index];
		std::vector<const PublishedModuleFamily*> entries;
		for (const FamilyId member : g.members) entries.push_back(published->Find(member));
		if (std::ranges::any_of(entries, [](const auto* entry) { return !entry || !entry->version; })) continue;
		++m_stats.groupsValidated;
		const std::uint64_t post = entries.front()->post;
		bool mixed = std::ranges::any_of(entries, [&](const auto* entry) { return entry->post != post; });
		const auto recorded = std::ranges::find_if(g.history, [&](const auto& item) { return item.first == post; });
		if (recorded == g.history.end()) {
			++m_stats.unchecked;
		} else {
			for (std::size_t member = 0; member < entries.size(); ++member)
				mixed |= entries[member]->version->revision != recorded->second[member];
		}
		if (mixed) {
			if (m_stats.mixed++ < 8u) spdlog::error("Module publications: group '{}' bound a mixed set (post {})", g.name, post);
		}
		if (post != g.boundPost) {
			++m_stats.postsBound;
			g.boundPost = post;
		}
	}
}

void BrModulePublicationService::Shutdown() {
	std::scoped_lock lock(m_mutex);
	m_closed = true;
	// Families retain their latest backing and resolvers their fallback: both are device-bound.
	for (auto& f : m_families) {
		f.family.reset();
		f.journal.reset();
		f.resolver.reset();
	}
}

std::uint64_t BrModulePublicationService::PostedRootRevision() const {
	std::scoped_lock lock(m_mutex);
	return m_rootRevision;
}

BrModulePublicationService::Stats BrModulePublicationService::GetStats() const {
	std::scoped_lock lock(m_mutex);
	return m_stats;
}

void RegisterModulePublicationProducer(AsyncStateGraph& graph) {
	graph.RegisterProducer(ArtifactKind::ModulePublication, {
		TaskLane::FrameCritical, TaskDomain::GraphPublication, "ModulePublication::Build", BuildModulePublication });
}

void SetModulePublicationService(std::shared_ptr<BrModulePublicationService> service) {
	auto& process = Process();
	std::scoped_lock lock(process.mutex);
	process.service = std::move(service);
}

std::shared_ptr<BrModulePublicationService> GetModulePublicationService() {
	auto& process = Process();
	std::scoped_lock lock(process.mutex);
	return process.service;
}

} // namespace br::render

namespace br::diagnostics {

	std::optional<ModulePublicationStats> CurrentModulePublicationStats() {
		const auto service = br::render::GetModulePublicationService();
		if (!service) return std::nullopt;
		const auto s = service->GetStats();
		return ModulePublicationStats{ .families = s.families, .groups = s.groups, .posts = s.posts, .roots = s.roots,
			.versions = s.versions, .acknowledged = s.acknowledged, .validating = service->Validating(),
			.framesValidated = s.framesValidated, .groupsValidated = s.groupsValidated, .postsBound = s.postsBound,
			.growths = s.growths, .mixed = s.mixed, .resolverMismatches = s.resolverMismatches, .unchecked = s.unchecked };
	}

} // namespace br::diagnostics
