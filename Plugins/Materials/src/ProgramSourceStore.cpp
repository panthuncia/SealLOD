#include "Materials/ProgramSourceStore.h"

#include <cstdlib>
#include <format>
#include <fstream>
#include <iterator>
#include <sstream>
#include <system_error>

namespace materials {

	namespace {
		// The set the last offline compile wrote, beside the archived program files.
		constexpr const char *kDisplacementSetFile = "displacement_set.txt";

		bool ReadFileBytes(const std::filesystem::path &file, std::string &bytes) {
			std::ifstream in(file, std::ios::binary);
			if (!in) return false;
			bytes.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
			return true;
		}

		// Writes a file through a temporary and a rename, so a compile never reads a partial file. A file already holding the
		// bytes is left alone (generated files are named by their content).
		bool WriteFileAtomically(const std::filesystem::path &target, const std::string &bytes, std::string &error) {
			if (std::string existing; ReadFileBytes(target, existing) && existing == bytes) return true;
			std::error_code ec;
			std::filesystem::create_directories(target.parent_path(), ec);
			const std::filesystem::path temp = target.wstring() + L".tmp";
			{
				std::ofstream out(temp, std::ios::binary | std::ios::trunc);
				out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
				if (!out) {
					error = "cannot write " + temp.string();
					return false;
				}
			}
			std::filesystem::rename(temp, target, ec);
			if (ec) {
				std::filesystem::remove(temp, ec);
				error = "cannot rename onto " + target.string();
				return false;
			}
			return true;
		}
	} // namespace

	uint32_t DisplacementCase(const slab::mg::GeneratedProgram &source) {
		if (!source.ok || source.displacementUvSet == slab::mg::kInvalid || source.displacementRoles.empty()) return 0u;
		const uint32_t caseId = static_cast<uint32_t>(source.key);
		return caseId != 0u ? caseId : 1u;
	}

	ProgramSourceStore::ProgramSourceStore(std::filesystem::path generatedRoot, std::filesystem::path archiveRoot, LogSink log)
		: m_generated(std::move(generatedRoot)), m_archive(std::move(archiveRoot)), m_log(std::move(log)) {}

	ProgramSourceStore::Written ProgramSourceStore::Ensure(const slab::mg::GeneratedProgram &source) {
		Written result;
		const MaterialProgramSources::Result written = m_generated.Ensure(source);
		if (!written.ok) {
			result.error = written.error;
			return result;
		}
		result.ok = true;
		result.includePath = written.includePath;
		// The archive only lets a later offline compile warm the program; the binding does not depend on it.
		if (const auto archived = m_archive.Ensure(source); !archived.ok) result.archiveError = archived.error;
		return result;
	}

	size_t ProgramSourceStore::RestoreArchived() {
		const std::filesystem::path from = m_archive.Directory();
		const std::filesystem::path to = m_generated.Directory();
		std::error_code ec;
		if (!std::filesystem::is_directory(from, ec) || std::filesystem::equivalent(from, to, ec)) return 0;
		std::filesystem::create_directories(to, ec);
		size_t copied = 0, differing = 0;
		for (std::filesystem::directory_iterator it(from, ec), end; !ec && it != end; it.increment(ec)) {
			const std::filesystem::path &file = it->path();
			const std::wstring name = file.filename().wstring();
			// Program files and displacement dispatches.
			if (!it->is_regular_file() || !(name.starts_with(L"p_") || name.starts_with(L"d_")) || file.extension() != L".hlsli") continue;
			std::string bytes;
			if (!ReadFileBytes(file, bytes)) continue;
			// A file is named by its content key, so one already present must hold the same bytes (MaterialProgramSources).
			const std::filesystem::path target = to / file.filename();
			if (std::string existing; ReadFileBytes(target, existing)) {
				differing += existing != bytes ? 1u : 0u;
				continue;
			}
			// Written to a temporary and renamed, as MaterialProgramSources does: a compile never reads a partial file.
			const std::filesystem::path temp = target.wstring() + L".restore.tmp";
			{
				std::ofstream out(temp, std::ios::binary | std::ios::trunc);
				out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
				if (!out) continue;
			}
			std::error_code renameError;
			std::filesystem::rename(temp, target, renameError);
			if (renameError) {
				std::filesystem::remove(temp, renameError);
				continue;
			}
			++copied;
		}
		if (copied != 0u || differing != 0u) {
			Log(LogLevel::Info, std::format("Material programs: restored {} generated program files from {} to {}{}", copied, from.string(), to.string(),
											differing != 0u ? std::format(" ({} present with other bytes, left alone)", differing) : std::string{}));
		}
		return copied;
	}

	std::shared_ptr<const DisplacementDispatch> ProgramSourceStore::MakeDispatchLocked(const std::map<uint32_t, Case> &cases, std::string &error) {
		std::string includes, switchCases;
		for (const auto &[caseId, entry] : cases) {
			includes += std::format("#include \"{}\"\n", entry.includePath);
			switchCases += std::format("    case 0x{:08x}u:\n        displacement = {}::EvaluateDisplacement(s, row);\n        return true;\n", caseId, entry.ns);
		}
		const std::string body = includes + "\n// The program value of the case's program at s (MaterialsHostSample, a point); false: no such case.\n"
											"bool MaterialsDisplacementDispatch(uint caseId, MaterialsHostSample s, MaterialsInstanceRow row, out float4 displacement)\n"
											"{\n    displacement = 0.0f.xxxx;\n    switch (caseId)\n    {\n" +
								 switchCases + "    default:\n        return false;\n    }\n}\n";
		uint64_t id = 0xcbf29ce484222325ull;
		for (const unsigned char c : body) {
			id ^= c;
			id *= 0x100000001b3ull;
		}
		if (id == 0u) id = 1u;
		auto dispatch = std::make_shared<DisplacementDispatch>();
		dispatch->id = id;
		const std::string fileName = std::format("d_{:016x}.hlsli", id);
		dispatch->includePath = std::string(kProgramsShaderPrefix) + fileName;
		for (const auto &[caseId, entry] : cases) dispatch->cases.push_back(caseId);
		dispatch->defineValue = L"\"" + std::wstring(dispatch->includePath.begin(), dispatch->includePath.end()) + L"\"";
		const std::string text = std::format("// Generated by the materials module's program sources (Materials/ProgramSourceStore.h): the displacement "
											 "dispatch over {} programs.\n// Named by its content; never rewritten.\n#ifndef MATERIALS_DISPLACEMENT_DISPATCH_{:016x}\n"
											 "#define MATERIALS_DISPLACEMENT_DISPATCH_{:016x}\n\n{}\n#endif\n",
											 cases.size(), id, id, body);
		if (!WriteFileAtomically(m_generated.Directory() / fileName, text, error) || !WriteFileAtomically(m_archive.Directory() / fileName, text, error)) {
			return nullptr;
		}
		return dispatch;
	}

	void ProgramSourceStore::RetargetLocked() {
		std::string error;
		auto dispatch = MakeDispatchLocked(m_cases, error);
		if (!dispatch) {
			Log(LogLevel::Error, std::format("Material programs: cannot write the displacement dispatch over {} programs ({}); the passes keep {:016x}",
											 m_cases.size(), error, m_target ? m_target->id : 0u));
			return;
		}
		m_made[dispatch->id] = dispatch;
		if (!m_target || m_target->id != dispatch->id) {
			Log(LogLevel::Info, std::format("Material programs: displacement dispatch {:016x} over {} programs", dispatch->id, dispatch->cases.size()));
		}
		m_target = std::move(dispatch);
	}

	void ProgramSourceStore::SeedLocked() {
		if (m_seeded) return;
		m_seeded = true;
		std::ifstream in(m_archive.Directory() / kDisplacementSetFile, std::ios::binary);
		size_t missing = 0;
		for (std::string line; std::getline(in, line);) {
			std::istringstream fields(line);
			std::string caseText, includePath, ns;
			if (!(fields >> caseText >> includePath >> ns)) continue;
			const uint32_t caseId = static_cast<uint32_t>(std::strtoul(caseText.c_str(), nullptr, 16));
			const std::string fileName = includePath.substr(includePath.find_last_of('/') + 1u);
			const std::filesystem::path local = m_generated.Directory() / fileName;
			std::error_code ec;
			if (!std::filesystem::exists(local, ec)) {
				std::string bytes, error;
				if (!ReadFileBytes(m_archive.Directory() / fileName, bytes) || !WriteFileAtomically(local, bytes, error)) {
					++missing;
					continue;
				}
			}
			if (caseId != 0u) m_cases.emplace(caseId, Case{includePath, ns});
		}
		if (missing != 0u) Log(LogLevel::Warn, std::format("Material programs: {} programs of the preprocess's displacement set have no file; left out", missing));
		RetargetLocked();
	}

	bool ProgramSourceStore::AddDisplacementCase(uint32_t caseId, const std::string &includePath, const std::string &ns, std::string *holder) {
		std::scoped_lock lock(m_mutex);
		SeedLocked();
		const auto [it, inserted] = m_cases.emplace(caseId, Case{includePath, ns});
		if (inserted) {
			RetargetLocked();
			return true;
		}
		if (it->second.includePath == includePath) return true;
		if (holder) *holder = it->second.includePath;
		return false;
	}

	std::shared_ptr<const DisplacementDispatch> ProgramSourceStore::DisplacementTarget() {
		std::scoped_lock lock(m_mutex);
		SeedLocked();
		return m_target;
	}

	std::shared_ptr<const DisplacementDispatch> ProgramSourceStore::DisplacementDispatchById(uint64_t id) const {
		std::scoped_lock lock(m_mutex);
		const auto found = m_made.find(id);
		return found == m_made.end() ? nullptr : found->second;
	}

	std::shared_ptr<const DisplacementDispatch> ProgramSourceStore::WriteDisplacementSet(std::span<const slab::mg::GeneratedProgram> sources, std::string &error) {
		std::map<uint32_t, Case> cases;
		std::string set;
		for (const auto &source : sources) {
			const uint32_t caseId = DisplacementCase(source);
			if (caseId == 0u) continue;
			if (const auto [it, inserted] = cases.emplace(caseId, Case{source.includePath, source.ns}); !inserted) {
				if (it->second.includePath != source.includePath) {
					Log(LogLevel::Warn, std::format("Material programs: displacement case {:08x} of {} is also {}'s; left out", caseId, source.fileName,
													it->second.includePath));
				}
				continue;
			}
			set += std::format("{:08x} {} {}\n", caseId, source.includePath, source.ns);
		}
		std::scoped_lock lock(m_mutex);
		auto dispatch = MakeDispatchLocked(cases, error);
		if (!dispatch) return nullptr;
		if (!WriteFileAtomically(m_archive.Directory() / kDisplacementSetFile, set, error)) return nullptr;
		return dispatch;
	}

} // namespace materials
