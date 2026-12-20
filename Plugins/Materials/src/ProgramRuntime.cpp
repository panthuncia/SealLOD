#include "Materials/ProgramRuntime.h"

#include <algorithm>
#include <bit>
#include <format>
#include <cstring>
#include <stdexcept>

#include "Materials/MaterialDynamicRecord.h"
#include "Materials/OverlaySources.h"
#include "Materials/ProgramSetArchive.h"
#include "Materials/ProgramSourceStore.h"
#include "SlabCore/MaterialGraphSerial.h"

namespace materials {

	uint32_t ProgramRuntime::Find(std::string_view key) const {
		const auto found = m_byKey.find(std::string(key));
		return found == m_byKey.end() ? kNoProgram : found->second;
	}

	uint32_t ProgramRuntime::Add(ProgramSource source) {
		if (!source.program || !source.source.ok) throw std::invalid_argument("a runtime program needs a compiled program and its source");
		if (!source.program->fitted || source.program->fits.empty()) throw std::invalid_argument("a runtime program needs its fit plans");
		const uint32_t index = static_cast<uint32_t>(m_programs.size());
		RuntimeProgram entry;
		entry.key = source.source.fileName;
		entry.name = source.material + " (" + entry.key + ")";
		const auto &program = *source.program;
		// The record a pixel of the bin may write: the program's fit, or a composed pixel's (OP7.1: the overlay plans of the same
		// preset, when the host has overlay sources). A composed pixel without record space would be projected to the simple
		// pixel. As in RecordAfter, a fitted single slab has a free F90, so it takes a record.
		uint32_t recordBytes = program.surface.maySimple ? 0u : program.fits.front().recordBytes;
		entry.closures = program.fits.front().plan.after.closures;
		for (const slab::mg::ProgramOverlayFit &overlay : program.overlayFits) {
			if (overlay.preset != program.fits.front().preset) continue;
			const auto &after = overlay.plan.after;
			recordBytes = std::max(recordBytes, after.recordBytes == 0 && after.closures == 1 ? 20u : after.recordBytes);
			entry.closures = std::max(entry.closures, after.closures);
		}
		entry.recordWords = (recordBytes + 3u) / 4u;
		entry.composePlans = MakeComposePlans(program);
		entry.dynamicLayout = program.Constants(slab::mg::ConstantClass::PerFrameDynamic);
		entry.instanceLayout = program.Constants(slab::mg::ConstantClass::PerInstance);
		entry.feedback = source.source.feedback;
		entry.includePath = source.source.includePath;
		entry.displacementCase = DisplacementCase(source.source);
		entry.coverageCase = source.program ? CoverageCase(*source.program, source.source) : 0u;
		entry.source = std::move(source);
		m_byKey.emplace(entry.key, index);
		m_programs.push_back(std::move(entry));
		return index;
	}

	std::vector<ComposePlan> ProgramRuntime::MakeComposePlans(const slab::mg::Program &program) const {
		std::vector<ComposePlan> plans;
		for (const ComposeSource &source : m_composeSources) {
			auto more = ProgramComposePlans(program, source.id, source.shape);
			plans.insert(plans.end(), std::make_move_iterator(more.begin()), std::make_move_iterator(more.end()));
		}
		return plans;
	}

	void ProgramRuntime::SetComposeSources(std::vector<ComposeSource> sources) {
		m_composeSources = std::move(sources);
		for (RuntimeProgram &p : m_programs) {
			if (!p.retired && p.source.program) p.composePlans = MakeComposePlans(*p.source.program);
		}
	}

	ProgramRuntime::Registration ProgramRuntime::Register(ProgramSource source, ProgramSourceStore &store) {
		Registration r;
		if (!source.program || !source.source.ok) {
			r.error = "the program did not compile or generate";
			return r;
		}
		if (!source.program->fitted || source.program->fits.empty()) {
			r.error = "the program has no fit plans (the kernel needs them)";
			return r;
		}
		if (const uint32_t found = Find(source.source.fileName); found != kNoProgram) {
			r.program = found;
			return r;
		}
		const ProgramSourceStore::Written written = store.Ensure(source.source);
		if (!written.ok) {
			r.error = "cannot write the program's file: " + written.error;
			return r;
		}
		r.archiveError = written.archiveError;
		// Known usage (OP9.7): the program's source, so the next offline compile builds it again, whatever host made it.
		if (source.graph)
			store.RecordUsage(ProgramSourceStore::MakeUsage(*source.program, source.source, *source.graph, source.material, source.options, source.hostDebug));
		const std::string ns = source.source.ns;
		r.program = Add(std::move(source));
		r.added = true;
		RuntimeProgram &entry = m_programs[r.program];
		entry.includePath = written.includePath;
		if (entry.displacementCase != 0u) {
			std::string holder;
			if (!store.AddDisplacementCase(entry.displacementCase, entry.source.source.displacementKey, written.includePath, ns, &holder)) {
				r.notes.emplace_back(LogLevel::Warn, std::format("Material programs: displacement case {:08x} of {} is also {}'s; {} displaces by its material row",
																 entry.displacementCase, entry.key, holder, entry.name));
				entry.displacementCase = 0u;
			}
		}
		if (entry.displacementCase != 0u) {
			const slab::mg::MaterialGraph &graph = entry.source.program->canonical;
			if (slab::mg::FloatComponents(graph.OutputType(graph.outputs.displacement).base) == 3u) {
				r.notes.emplace_back(LogLevel::Warn, std::format("Material programs: {}'s displacement is a vector; its rows displace along the normal by the "
																 "vector's normal component alone",
																 entry.name));
			}
		}
		// A displacing program whose slice has no bound (an unclamped texel, a provider's value) displaces no row.
		if (entry.displacementCase != 0u) {
			std::optional<double> bound;
			try {
				bound = slab::mg::DisplacementBound(*entry.source.program, entry.source.instance, m_hostValueRanges);
			} catch (const std::exception &) {
			}
			if (!bound) {
				r.notes.emplace_back(LogLevel::Warn, std::format("Material programs: {}'s displacement slice has no bound (an unclamped or unknown value); its rows "
																 "are no Reyes candidates",
																 entry.name));
			}
		}
		if (entry.coverageCase != 0u) {
			std::string holder;
			if (!store.AddCoverageCase(entry.coverageCase, written.includePath, ns, &holder)) {
				r.notes.emplace_back(LogLevel::Warn, std::format("Material programs: coverage case {:08x} of {} is also {}'s; {} tests coverage by its material row "
																 "in ray queries",
																 entry.coverageCase, entry.key, holder, entry.name));
				entry.coverageCase = 0u;
			}
		}
		// Roles that report through no base of their own take their instance's finest (FootprintFeedback): say which, once.
		uint32_t without = 0;
		std::string reason;
		for (const auto &role : entry.feedback.roles) {
			if (role.base != slab::mg::kInvalid && role.offsetKnown) continue;
			if (role.reason == "not sampled") continue;
			if (reason.empty()) reason = role.reason;
			++without;
		}
		if (without != 0u) {
			r.notes.emplace_back(LogLevel::Info, std::format("Material programs: {}: {} of {} texture roles report without a base or offset of their own ({}); they "
															 "take the instance's finest footprint",
															 entry.name, without, entry.feedback.roles.size(), reason));
		}
		return r;
	}

	ProgramRuntimeStats ProgramRuntime::Stats() const {
		ProgramRuntimeStats stats;
		for (const RuntimeProgram &program : m_programs) {
			stats.programs += program.retired ? 0u : 1u;
			stats.retiredPrograms += program.retired ? 1u : 0u;
			stats.coalescedPrograms += !program.retired && program.coalescedInto != kNoProgram ? 1u : 0u;
		}
		stats.instanceRows = static_cast<uint32_t>(m_instances.Rows().size());
		stats.freeInstanceRows = static_cast<uint32_t>(m_instances.FreeRows());
		return stats;
	}

	bool ProgramRuntime::HasFourClosures(const std::function<bool(uint32_t)> &live) const {
		for (uint32_t index = 0; index < m_programs.size(); ++index) {
			if (!m_programs[index].retired && m_programs[index].closures > 3u && live(index)) return true;
		}
		return false;
	}

	void ProgramRuntime::BinRecordWords(std::span<const BinProgram> bins, std::vector<uint32_t> &words) const {
		std::fill(words.begin(), words.end(), 0u);
		for (const BinProgram &entry : bins) {
			if (entry.bin < words.size() && entry.program < m_programs.size()) words[entry.bin] = m_programs[entry.program].recordWords;
		}
	}

	std::vector<uint32_t> ProgramRuntime::Tick(std::span<const uint32_t> keep) {
		for (auto it = m_freeing.begin(); it != m_freeing.end();) {
			if (++it->commits <= m_config.instanceGraceCommits) {
				++it;
				continue;
			}
			Free(it->row);
			it = m_freeing.erase(it);
		}
		std::vector<uint32_t> retired;
		for (uint32_t index = 0; index < m_programs.size(); ++index) {
			RuntimeProgram &program = m_programs[index];
			if (program.retired) continue;
			if (program.instances != 0u || program.proxy || std::ranges::find(keep, index) != keep.end()) {
				program.idleCommits = 0;
				continue;
			}
			if (++program.idleCommits < m_config.retireIdleCommits) continue;
			program.retired = true;
			m_byKey.erase(program.key);
			retired.push_back(index);
		}
		return retired;
	}

	InstanceHandle ProgramRuntime::Took(uint32_t row) {
		if (row >= m_uses.size()) {
			m_uses.resize(row + 1u, 0u);
			m_generations.resize(row + 1u, 0u);
			m_liveRows.resize(row + 1u, false);
		}
		m_liveRows[row] = true;
		return InstanceHandle(row, m_generations[row]);
	}

	InstanceHandle ProgramRuntime::AddInstance(uint32_t program, const slab::mg::Instance &instance, const ResolveProgramTexture &resolve) {
		RuntimeProgram &entry = m_programs.at(program);
		const uint32_t row = m_instances.Add(program, *entry.source.program, instance, entry.source.source, resolve, false);
		const InstanceHandle handle = Took(row);
		++entry.instances;
		entry.idleCommits = 0;
		NoteInstance(row, program, instance, resolve, false);
		return handle;
	}

	bool ProgramRuntime::ReplaceInstance(InstanceHandle handle, uint32_t program, const slab::mg::Instance &instance,
										 const ResolveProgramTexture &resolve) {
		if (!IsLive(handle)) return false;
		const RuntimeProgram &entry = m_programs.at(program);
		m_instances.Replace(handle.Row(), *entry.source.program, instance, entry.source.source, resolve, false);
		NoteInstance(handle.Row(), program, instance, resolve, true);
		return true;
	}

	void ProgramRuntime::NoteInstance(uint32_t row, uint32_t program, const slab::mg::Instance &instance, const ResolveProgramTexture &resolve, bool replace) {
		const RuntimeProgram &entry = m_programs[program];
		if (row >= m_feedbackOffsets.size()) m_feedbackOffsets.resize(row + 1u);
		m_feedbackOffsets[row] = slab::mg::FeedbackOffsets(*entry.source.program, instance, entry.feedback);
		// The displacement bound: the program's displacement slice over the instance's values.
		if (row >= m_displacementBounds.size()) m_displacementBounds.resize(row + 1u);
		m_displacementBounds[row] = BoundOf(program, instance);
		if (row >= m_closedGates.size()) m_closedGates.resize(row + 1u, 0u);
		m_closedGates[row] = slab::mg::ClosedGateMask(entry.source.source, instance.block);
		if (entry.displacementCase != 0u) m_displacingInstances.insert_or_assign(row, instance);
		else m_displacingInstances.erase(row);
		// Family data: kept from the instance's family block when it is added; a replacement with a family block refreshes it.
		if (instance.familyBlock.empty()) {
			if (!replace) m_family.erase(row);
			return;
		}
		if (!entry.InFamily() || (replace && !m_family.contains(row))) return;
		FamilyData family{instance.familyBlock, instance.familyBindings, {}};
		family.textures.reserve(family.bindings.size());
		for (uint32_t r = 0; r < family.bindings.size(); ++r) family.textures.push_back(resolve(r, family.bindings[r]));
		m_family[row] = std::move(family);
	}

	std::optional<float> ProgramRuntime::BoundOf(uint32_t program, const slab::mg::Instance &instance) const {
		const RuntimeProgram &entry = m_programs[program];
		if (entry.displacementCase == 0u) return std::nullopt;
		try {
			if (const auto bound = slab::mg::DisplacementBound(*entry.source.program, instance, m_hostValueRanges)) return static_cast<float>(*bound);
		} catch (const std::exception &) {
			// An instance of another layout (a family member's data): no bound; the host's row does not displace.
		}
		return std::nullopt;
	}

	bool ProgramRuntime::SetHostValueRanges(slab::mg::HostValueRanges ranges) {
		if (ranges == m_hostValueRanges) return false;
		m_hostValueRanges = std::move(ranges);
		bool changed = false;
		for (const auto &[row, instance] : m_displacingInstances) {
			const std::optional<float> bound = BoundOf(m_instances.Rows()[row].program, instance);
			changed = changed || bound != m_displacementBounds[row];
			m_displacementBounds[row] = bound;
		}
		return changed;
	}

	bool ProgramRuntime::ReadsStreamedTextures(uint32_t row) const {
		if (row >= m_instances.Rows().size()) return false;
		const MaterialInstanceRow &instance = m_instances.Rows()[row];
		if (instance.program >= m_programs.size()) return false;
		const auto &spans = m_instances.Spans();
		for (size_t role = 0; role < m_programs[instance.program].feedback.roles.size(); ++role) {
			const size_t span = size_t{instance.spanOffset} + role;
			if (span < spans.size() && spans[span].streamingTextureID != 0u) return true;
		}
		return false;
	}

	std::vector<TextureFootprint> ProgramRuntime::DisplacementTextures(InstanceHandle handle) const {
		std::vector<TextureFootprint> reports;
		if (!IsLive(handle)) return reports;
		const uint32_t row = handle.Row();
		const uint32_t programIndex = m_instances.Rows()[row].program;
		if (programIndex >= m_programs.size()) return reports;
		const RuntimeProgram &program = m_programs[programIndex];
		if (program.displacementCase == 0u || !program.source.program) return reports;
		const auto &spans = m_instances.Spans();
		const uint32_t spanOffset = m_instances.Rows()[row].spanOffset;
		for (const slab::mg::ProgramSlice &slice : program.source.program->slices) {
			if (slice.output != slab::mg::SliceOutput::Displacement || !slice.present) continue;
			for (const uint32_t role : slice.roles) {
				const size_t span = size_t{spanOffset} + role;
				if (span < spans.size() && spans[span].streamingTextureID != 0u) reports.emplace_back(spans[span].streamingTextureID, kFinestFootprint);
			}
		}
		return reports;
	}

	InstanceHandle ProgramRuntime::CopyInstance(InstanceHandle handle, uint32_t program) {
		if (!IsLive(handle)) return {};
		RuntimeProgram &entry = m_programs.at(program);
		const uint32_t row = handle.Row();
		const uint32_t copy = m_instances.Copy(row, program);
		const InstanceHandle made = Took(copy);
		++entry.instances;
		entry.idleCommits = 0;
		if (copy >= m_feedbackOffsets.size()) m_feedbackOffsets.resize(copy + 1u);
		m_feedbackOffsets[copy] = row < m_feedbackOffsets.size() ? m_feedbackOffsets[row] : std::vector<float>{};
		if (copy >= m_displacementBounds.size()) m_displacementBounds.resize(copy + 1u);
		m_displacementBounds[copy] = row < m_displacementBounds.size() && m_programs[program].displacementCase != 0u ? m_displacementBounds[row] : std::nullopt;
		if (const auto source = m_displacingInstances.find(row); source != m_displacingInstances.end() && m_programs[program].displacementCase != 0u) {
			slab::mg::Instance instance = source->second;
			m_displacingInstances.insert_or_assign(copy, std::move(instance));
		} else {
			m_displacingInstances.erase(copy);
		}
		m_family.erase(copy);
		return made;
	}

	bool ProgramRuntime::Retain(InstanceHandle handle) {
		if (!IsLive(handle)) return false;
		++m_uses[handle.Row()];
		return true;
	}

	bool ProgramRuntime::Release(InstanceHandle handle) {
		if (!IsLive(handle)) return false;
		const uint32_t row = handle.Row();
		if (m_uses[row] == 0u) throw std::logic_error("an instance released more often than retained");
		if (--m_uses[row] != 0u) return true;
		if (m_config.instanceGraceCommits == 0u) {
			Free(row);
		} else {
			m_freeing.push_back({ row, 0u });
		}
		return true;
	}

	void ProgramRuntime::Free(uint32_t row) {
		// Retained again during its grace: kept.
		if (m_uses[row] != 0u || !m_liveRows[row]) return;
		const uint32_t program = m_instances.Rows()[row].program;
		m_instances.Remove(row);
		// Every handle of the row is stale from here: the next instance to take it gets the next generation.
		m_liveRows[row] = false;
		++m_generations[row];
		if (program < m_programs.size() && m_programs[program].instances != 0u) --m_programs[program].instances;
		std::erase_if(m_dynamicValues, [row](const auto &entry) { return entry.first == row; });
		m_family.erase(row);
		m_displacingInstances.erase(row);
	}

	uint32_t ProgramRuntime::FindFamilyParent(uint32_t programIndex, const std::function<bool(uint32_t)> &live,
											  const std::function<bool(uint32_t, uint32_t)> &covers) const {
		if (programIndex >= m_programs.size()) return kNoProgram;
		const RuntimeProgram &child = m_programs[programIndex];
		if (!child.InFamily() || child.displacementCase != 0u) return kNoProgram;
		const slab::mg::ProgramFamily &family = child.source.program->family;
		uint32_t best = kNoProgram;
		int bestExtra = 0;
		uint64_t bestHash = 0;
		for (uint32_t q = 0; q < m_programs.size(); ++q) {
			const RuntimeProgram &parent = m_programs[q];
			if (q == programIndex || parent.proxy || parent.retired || parent.coalescedInto != kNoProgram || !live(q)) continue;
			if (!parent.InFamily() || parent.displacementCase != 0u) continue;
			const slab::mg::ProgramFamily &parentFamily = parent.source.program->family;
			if (parentFamily.id != family.id || (family.presentMask & ~parentFamily.presentMask) != 0u) continue;
			if (covers && !covers(q, programIndex)) continue;
			const int extra = std::popcount(parentFamily.presentMask & ~family.presentMask);
			const uint64_t hash = parent.source.program->hash.value;
			if (best == kNoProgram || extra < bestExtra || (extra == bestExtra && hash < bestHash)) {
				best = q;
				bestExtra = extra;
				bestHash = hash;
			}
		}
		return best;
	}

	std::vector<ProgramRuntime::Coalescence> ProgramRuntime::Coalesce(std::span<const uint32_t> pixels, CoalesceConfig config,
																	   const std::function<bool(uint32_t)> &live,
																	   const std::function<bool(uint32_t, uint32_t)> &covers) {
		for (uint32_t p = 0; p < m_programs.size(); ++p) {
			RuntimeProgram &program = m_programs[p];
			if (program.retired) continue;
			program.pixels = p < pixels.size() ? pixels[p] : 0u;
			// A parent retired (its last instance gone): the child's rows stay on their own program.
			if (program.coalescedInto != kNoProgram && m_programs[program.coalescedInto].retired) program.coalescedInto = kNoProgram;
		}
		std::vector<Coalescence> made;
		if (config.pixels == 0u && !config.all) return made;
		// Larger members first, so a smaller one finds a parent that is not itself coalesced.
		std::vector<uint32_t> order;
		std::vector<bool> isParent(m_programs.size(), false);
		for (uint32_t p = 0; p < m_programs.size(); ++p) {
			const RuntimeProgram &program = m_programs[p];
			if (program.coalescedInto != kNoProgram) isParent[program.coalescedInto] = true;
			if (program.proxy || program.retired || !live(p) || !program.InFamily() || program.displacementCase != 0u) continue;
			if (program.coalescedInto == kNoProgram) order.push_back(p);
		}
		std::ranges::stable_sort(order, [&](uint32_t a, uint32_t b) {
			return std::popcount(m_programs[a].source.program->family.presentMask) > std::popcount(m_programs[b].source.program->family.presentMask);
		});
		for (const uint32_t p : order) {
			RuntimeProgram &program = m_programs[p];
			const bool under = config.all || (program.pixels != 0u && program.pixels < config.pixels);
			program.smallReadbacks = under ? program.smallReadbacks + 1u : 0u;
			if (program.smallReadbacks < (config.all ? 1u : 2u) || isParent[p]) continue;
			const uint32_t parent = FindFamilyParent(p, live, covers);
			if (parent == kNoProgram) continue;
			program.coalescedInto = parent;
			isParent[parent] = true;
			made.push_back({p, parent, program.pixels, m_programs[parent].pixels});
		}
		return made;
	}

	std::optional<slab::mg::Instance> ProgramRuntime::MakeFamilyInstance(uint32_t parent, const FamilyData &family) const {
		const slab::mg::Program &program = *m_programs[parent].source.program;
		const slab::mg::ConstantLayout &layout = program.Constants();
		// The layouts nest (Materials_Fit.md §9): the parent's slots sit at the family's offsets, so its block is the family
		// block's first bytes.
		if (family.block.size() < layout.size) return std::nullopt;
		slab::mg::Instance instance;
		instance.program = program.hash;
		instance.block.assign(family.block.begin(), family.block.begin() + layout.size);
		instance.values = slab::mg::DecodeConstantBlock(layout, instance.block);
		instance.bindings.reserve(program.roles.size());
		for (const slab::mg::BindingRole &role : program.roles) {
			if (role.familyRole >= family.bindings.size()) return std::nullopt;
			instance.bindings.push_back(family.bindings[role.familyRole]);
		}
		return instance;
	}

	ResolveProgramTexture ProgramRuntime::FamilyResolve(uint32_t parent, const FamilyData &family) const {
		std::vector<ProgramTextureBinding> textures;
		for (const slab::mg::BindingRole &role : m_programs[parent].source.program->roles) {
			textures.push_back(role.familyRole < family.textures.size() ? family.textures[role.familyRole] : ProgramTextureBinding{});
		}
		return [textures = std::move(textures)](uint32_t role, const slab::mg::RoleBinding &) {
			return role < textures.size() ? textures[role] : ProgramTextureBinding{};
		};
	}

	std::optional<InstanceHandle> ProgramRuntime::AddFamilyInstance(uint32_t parent, InstanceHandle familyHandle) {
		if (!IsLive(familyHandle)) return std::nullopt;
		const auto family = m_family.find(familyHandle.Row());
		if (family == m_family.end() || parent >= m_programs.size()) return std::nullopt;
		const FamilyData data = family->second; // AddInstance may rehash m_family
		const auto instance = MakeFamilyInstance(parent, data);
		if (!instance) return std::nullopt;
		return AddInstance(parent, *instance, FamilyResolve(parent, data));
	}

	bool ProgramRuntime::ReplaceWithFamilyInstance(InstanceHandle handle, uint32_t parent, InstanceHandle familyHandle) {
		if (!IsLive(handle) || !IsLive(familyHandle)) return false;
		const auto family = m_family.find(familyHandle.Row());
		if (family == m_family.end() || parent >= m_programs.size()) return false;
		const FamilyData data = family->second;
		const auto instance = MakeFamilyInstance(parent, data);
		if (!instance) return false;
		return ReplaceInstance(handle, parent, *instance, FamilyResolve(parent, data));
	}

	void ProgramRuntime::SetDynamicValues(std::vector<std::pair<InstanceHandle, Values>> values) {
		m_dynamicValues.clear();
		m_dynamicValues.reserve(values.size());
		for (auto &[handle, set] : values) {
			if (IsLive(handle)) m_dynamicValues.emplace_back(handle.Row(), std::move(set));
		}
	}

	void ProgramRuntime::SetObjectValue(uint64_t objectId, const std::string &slot, std::optional<std::array<float, 4>> value) {
		if (value) {
			m_objectValues[objectId][slot] = *value;
		} else if (auto it = m_objectValues.find(objectId); it != m_objectValues.end()) {
			it->second.erase(slot);
			if (it->second.empty()) m_objectValues.erase(it);
		}
	}

	void ProgramRuntime::SetObjectOverlay(uint64_t objectId, std::vector<std::array<uint32_t, 4>> record) {
		if (record.empty()) m_objectOverlays.erase(objectId);
		else m_objectOverlays[objectId] = std::move(record);
	}

	namespace {
		// The record of `layout` holding those of `values` it has a slot for; empty when it has none of them. Integer and boolean
		// slots take the first component.
		std::vector<std::array<uint32_t, 4>> PackValues(const slab::mg::ConstantLayout &layout, const ProgramRuntime::Values &values) {
			std::vector<std::optional<slab::mg::Value>> slots(layout.slots.size());
			bool any = false;
			for (size_t s = 0; s < layout.slots.size(); ++s) {
				const auto value = values.find(layout.slots[s].name);
				if (value == values.end()) continue;
				const std::array<float, 4> &v = value->second;
				slab::mg::Value encoded = slab::mg::Value::Of(layout.slots[s].type);
				for (size_t k = 0; k < 4; ++k) encoded.f[k] = v[k];
				encoded.i = static_cast<int32_t>(v[0]);
				encoded.b = v[0] != 0.0f;
				slots[s] = std::move(encoded);
				any = true;
			}
			if (!any) return {};
			return PackDynamicRecord(layout, slots);
		}
	} // namespace

	void ProgramRuntime::BuildValueRecords(ProgramStorage &out) const {
		// Both kinds of record share one pool and are rebuilt whole: records are small and change only when a controller sets a
		// value. A dynamic record per instance with values, in its program's per-frame layout; a per-instance record per object
		// with values and program with any of those slots, found through the (object, program) table.
		const uint32_t instanceRows = static_cast<uint32_t>(m_instances.Rows().size());
		out.dynamicOffsets.assign(std::max<uint32_t>(instanceRows, 64u), UINT32_MAX);
		out.dynamic.assign(1u, ProgramStorage::Row16{});
		const auto append = [&](const std::vector<std::array<uint32_t, 4>> &record) {
			const uint32_t first = static_cast<uint32_t>(out.dynamic.size());
			out.dynamic.insert(out.dynamic.end(), record.begin(), record.end());
			return first;
		};
		for (const auto &[row, values] : m_dynamicValues) {
			if (row >= instanceRows || out.dynamicOffsets[row] != UINT32_MAX) continue;
			const uint32_t program = m_instances.Rows()[row].program;
			if (program >= m_programs.size()) continue;
			const auto record = PackValues(m_programs[program].dynamicLayout, values);
			if (!record.empty()) out.dynamicOffsets[row] = append(record);
		}
		std::vector<InstanceRecordKey> keys;
		for (const auto &[objectId, values] : m_objectValues) {
			for (uint32_t program = 0; program < m_programs.size(); ++program) {
				const RuntimeProgram &entry = m_programs[program];
				if (entry.retired || entry.instanceLayout.slots.empty()) continue;
				const auto record = PackValues(entry.instanceLayout, values);
				if (!record.empty()) keys.push_back({ objectId, program, append(record) });
			}
		}
		// Overlay opt-ins (Materials/OverlaySources.h) under the key no program slot reaches.
		for (const auto &[objectId, record] : m_objectOverlays) keys.push_back({ objectId, kOverlayRecordProgram, append(record) });
		out.instanceRecords = BuildInstanceRecordTable(keys);
	}

	void ProgramRuntime::BuildStorage(ProgramStorage &out) const {
		out.rows = m_instances.Rows();
		const auto &constants = m_instances.Constants();
		out.constants.resize(constants.size() / 16u);
		if (!out.constants.empty()) std::memcpy(out.constants.data(), constants.data(), out.constants.size() * sizeof(ProgramStorage::Row16));
		out.spans = m_instances.Spans();
		BuildValueRecords(out);
		// The compose plans of the live programs, under the high budget (the first program's high preset; OD5's otherwise).
		std::vector<ComposePlan> plans;
		slab::FitBudget budget = slab::mg::DefaultBudgetPresets().front().budget;
		bool budgetSet = false;
		for (const RuntimeProgram &p : m_programs) {
			if (p.retired) continue;
			if (!budgetSet && p.source.program && !p.source.program->fits.empty()) {
				budget = p.source.program->fits.front().budget;
				budgetSet = true;
			}
			plans.insert(plans.end(), p.composePlans.begin(), p.composePlans.end());
		}
		out.composePlans = ComposePlanTable(plans, budget);
	}

} // namespace materials
