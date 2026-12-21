#include "Integrations/Materials/Programs/BrProviderResources.h"

#include <algorithm>
#include <atomic>
#include <format>
#include <map>
#include <mutex>
#include <unordered_set>

#include <spdlog/spdlog.h>

#include <ORGMaterials/Graph/MaterialProviders.h>
#if BASICRENDERER_HAS_MTLX
#include <ORGMaterials/MaterialsMtlx.h>
#endif

#include <ORGModuleServices/Modules/ShaderInterfaceDeclare.h>

#include "Integrations/Materials/Programs/BrMaterialPrograms.h"

namespace br::render {

	void EnsureBrProviderLibraryReader() {
#if BASICRENDERER_HAS_MTLX
		static std::once_flag once;
		std::call_once(once, [] { ::org::materials::mtlx::InstallLibraryDocumentReader(); });
#endif
	}

	namespace {

		struct Registry {
			std::mutex mutex;
			std::map<std::string, std::vector<org::modules::ShaderInterfaceResource>, std::less<>> interfaces;
			std::shared_ptr<const BrProviderResourceSet> requested;
			std::map<std::string, std::shared_ptr<const ::org::materials::ProgramDispatch>, std::less<>> slotFiles; // by text
			std::unordered_set<std::string> reportedUnmapped;
		};
		Registry& Providers() {
			static Registry registry;
			return registry;
		}
		std::atomic<uint64_t> g_attached{ 0 };

		// The resources of `names`, each once (first listing wins), and the names with no registered interface.
		void Collect(Registry& registry, std::span<const std::string> names, std::vector<org::modules::ShaderInterfaceResource>& out,
			std::vector<std::string>* unmapped) {
			for (const std::string& name : names) {
				const auto found = registry.interfaces.find(name);
				if (found == registry.interfaces.end()) {
					if (unmapped) unmapped->push_back(name);
					continue;
				}
				for (const auto& resource : found->second) {
					const bool listed = std::ranges::any_of(out, [&](const auto& have) { return have.name == resource.name; });
					if (!listed) out.push_back(resource);
				}
			}
		}

		std::string SlotText(const std::vector<org::modules::ShaderInterfaceResource>& resources, std::span<const std::string> names) {
			std::string list;
			for (const std::string& name : names) list += (list.empty() ? "" : ", ") + name;
			std::string text = "// The provider resource sets " + list + " (BasicRenderer BrProviderResources.h): their resources' slots, for a\n"
				"// library whose programs' closest hits take its slot list (pathTrace.lib.hlsl PathTraceProgramSlots).\n"
				"uint MaterialsProviderResourceSlotScan()\n{\n    uint value = 0u;\n";
			for (const auto& resource : resources) {
				// Optional, all of them: the list names every registered interface's resources (SlotSetsLocked), and passes declare
				// only the requested union's; a program's closest hit runs only once its sets are declared (BrProviderResourcesLive).
				text += std::format("    value += OptionalResourceDescriptorIndex({});\n", resource.name);
			}
			text += "    return value;\n}\n";
			return text;
		}

		std::vector<org::modules::PipelineShaderDefine> SlotDefinesLocked(Registry& registry, std::span<const std::string> names) {
			std::vector<org::modules::ShaderInterfaceResource> resources;
			Collect(registry, names, resources, nullptr);
			if (resources.empty()) return {};
			const std::string text = SlotText(resources, names);
			auto& made = registry.slotFiles[text];
			if (!made) {
				std::string error;
				made = BrMaterialProgramSources().WriteResourceSlots(text, names.size(), error);
				if (!made) {
					spdlog::error("Material programs: cannot write the provider resource slot file ({}); the path tracer's programs that read "
						"provider resources will not compile", error);
					registry.slotFiles.erase(text);
					return {};
				}
			}
			return { { L"MATERIALS_PROVIDER_RESOURCE_SLOTS", made->defineValue } };
		}

		// The sets the path tracer's library names: every registered interface the provider registry names, sorted, whether or
		// not a bound program reads it. A closest hit is compiled against the library's slot list, so the list must not follow the
		// requested union: a union that grows mid-run would change every closest hit's key and compile them all again.
		std::vector<std::string> SlotSetsLocked(const Registry& registry, const org::materials::graph::ProviderRegistry* providers) {
			std::vector<std::string> sets;
			for (const auto& [name, resources] : registry.interfaces) {
				if (!providers || ProviderRegistryNamesResourceSet(*providers, name)) sets.push_back(name);
			}
			return sets;
		}

		std::shared_ptr<const BrProviderResourceSet> MakeSetLocked(Registry& registry, const org::materials::graph::ProviderRegistry* providers) {
			const auto store = BrMaterialProgramSources().Resources();
			auto set = std::make_shared<BrProviderResourceSet>();
			set->revision = store->revision;
			set->names = store->names;
			set->resources.id = "br.provider-resources";
			Collect(registry, set->names, set->resources.resources, &set->unmapped);
			for (const std::string& name : set->unmapped) {
				if (registry.reportedUnmapped.insert(name).second)
					spdlog::error("Material programs: provider resource set '{}' has no registered resources; programs reading it are held", name);
			}
			set->slotDefines = SlotDefinesLocked(registry, SlotSetsLocked(registry, providers));
			if (!set->names.empty()) {
				std::string list;
				for (const std::string& name : set->names) list += (list.empty() ? "" : ", ") + name;
				// The path tracer's slot file: the same file across a union growth means no closest hit's key moved.
				std::string slots = "none";
				for (const auto& define : set->slotDefines) {
					slots.clear();
					for (const wchar_t c : define.value) slots.push_back(static_cast<char>(c));
				}
				spdlog::info("Material programs: passes declare provider resource sets {} (revision {}, {} resources); the path tracer's library "
					"names the registered sets' slots, file {}", list, set->revision, set->resources.resources.size(), slots);
			}
			return set;
		}

	} // namespace

	bool ProviderRegistryNamesResourceSet(const org::materials::graph::ProviderRegistry& registry, std::string_view set) {
		for (const std::string& name : registry.Names()) {
			const auto registration = registry.Find(name);
			if (registration && std::ranges::find(registration->resources, set) != registration->resources.end()) return true;
		}
		return false;
	}

	void RegisterBrProviderResourceInterface(std::string name, std::vector<org::modules::ShaderInterfaceResource> resources) {
		Registry& registry = Providers();
		std::scoped_lock lock(registry.mutex);
		registry.interfaces[std::move(name)] = std::move(resources);
		// The path tracer's library names every registered interface's resources, each a root-constant slot: past the budget
		// its library would not compile. Say which interfaces spend it, here rather than at the first path traced frame.
		std::vector<org::modules::ShaderInterfaceResource> all;
		std::vector<std::string> names;
		for (const auto& [registered, list] : registry.interfaces) names.push_back(registered);
		Collect(registry, names, all, nullptr);
		if (all.size() > kBrProviderResourceSlotBudget) {
			std::string list;
			for (const auto& [registered, resources] : registry.interfaces) list += std::format("{}{} ({})", list.empty() ? "" : ", ", registered, resources.size());
			spdlog::error("Material programs: the registered provider resource interfaces name {} distinct resources, over the path tracer's budget "
				"of {} root-constant slots ({}); its library will not compile", all.size(), kBrProviderResourceSlotBudget, list);
		}
	}

	std::vector<std::string> BrProviderResourceSlotSets(const org::materials::graph::ProviderRegistry& providers) {
		Registry& registry = Providers();
		std::scoped_lock lock(registry.mutex);
		return SlotSetsLocked(registry, &providers);
	}

	std::shared_ptr<const BrProviderResourceSet> BrProviderResources() {
		const auto providers = ContentProgramProviders(); // the sets' interfaces are registered with the providers that name them
		Registry& registry = Providers();
		std::scoped_lock lock(registry.mutex);
		if (!registry.requested) registry.requested = MakeSetLocked(registry, providers.get());
		return registry.requested;
	}

	uint64_t BrProviderResourcesPending() {
		const uint64_t current = BrMaterialProgramSources().Resources()->revision;
		return current > BrProviderResources()->revision ? current : 0u;
	}

	std::shared_ptr<const BrProviderResourceSet> RequestBrProviderResources() {
		const auto providers = ContentProgramProviders();
		Registry& registry = Providers();
		std::scoped_lock lock(registry.mutex);
		registry.requested = MakeSetLocked(registry, providers.get());
		return registry.requested;
	}

	void NoteBrProviderResourcesAttached(uint64_t revision) {
		uint64_t attached = g_attached.load(std::memory_order_acquire);
		while (revision > attached && !g_attached.compare_exchange_weak(attached, revision, std::memory_order_acq_rel)) {
		}
	}

	uint64_t BrProviderResourcesAttached() { return g_attached.load(std::memory_order_acquire); }

	bool BrProviderResourcesLive(std::span<const std::string> sets) {
		if (sets.empty()) return true;
		const uint64_t covering = BrMaterialProgramSources().Resources()->Covering(sets);
		if (covering == 0u || covering > BrProviderResourcesAttached()) return false;
		Registry& registry = Providers();
		std::scoped_lock lock(registry.mutex);
		return std::ranges::all_of(sets, [&](const std::string& name) { return registry.interfaces.contains(name); });
	}

	void DeclareBrProviderResources(org::PassBuilder& builder, std::span<const std::string> extraSets) {
		const auto set = BrProviderResources();
		if (extraSets.empty()) {
			if (!set->resources.resources.empty()) org::modules::ShaderInterfaceDeclarer(builder).Declare(&set->resources);
			return;
		}
		org::modules::ShaderInterface combined = set->resources;
		{
			Registry& registry = Providers();
			std::scoped_lock lock(registry.mutex);
			Collect(registry, extraSets, combined.resources, nullptr);
		}
		if (!combined.resources.empty()) org::modules::ShaderInterfaceDeclarer(builder).Declare(&combined);
	}

	std::vector<org::modules::ShaderInterfaceResource> BrProviderResourceList(const BrProviderResourceSet& set) { return set.resources.resources; }

	std::vector<org::modules::PipelineShaderDefine> BrProviderResourceSlotDefines(std::span<const std::string> sets) {
		Registry& registry = Providers();
		std::scoped_lock lock(registry.mutex);
		return SlotDefinesLocked(registry, sets);
	}

} // namespace br::render
