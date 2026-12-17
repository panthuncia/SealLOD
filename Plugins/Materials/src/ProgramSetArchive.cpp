#include "Materials/ProgramSetArchive.h"

#include <chrono>
#include <cstring>
#include <format>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <system_error>

#include "SlabCore/MaterialGraph.h"
#include "SlabCore/MaterialHlsl.h"
#include "SlabCore/MaterialProgram.h"
#include "SlabCore/MaterialProviders.h"

namespace materials {

	namespace {
		constexpr uint32_t kArchiveMagic = 0x53505242u; // "BRPS"
		constexpr uint32_t kUsageMagic = 0x55505242u;   // "BRPU"

		class Writer {
		  public:
			std::string bytes;
			void U8(uint8_t v) { bytes.push_back(static_cast<char>(v)); }
			void U32(uint32_t v) { Raw(&v, sizeof(v)); }
			void U64(uint64_t v) { Raw(&v, sizeof(v)); }
			void Str(std::string_view s) {
				U64(s.size());
				bytes.append(s.data(), s.size());
			}

		  private:
			void Raw(const void *data, size_t size) { bytes.append(static_cast<const char *>(data), size); }
		};

		class Reader {
		  public:
			explicit Reader(std::string_view bytes) : m_bytes(bytes) {}
			uint8_t U8() {
				Need(1);
				return static_cast<uint8_t>(m_bytes[m_at++]);
			}
			uint32_t U32() { return Raw<uint32_t>(); }
			uint64_t U64() { return Raw<uint64_t>(); }
			std::string Str() {
				const uint64_t size = U64();
				Need(size);
				std::string s(m_bytes.substr(m_at, static_cast<size_t>(size)));
				m_at += static_cast<size_t>(size);
				return s;
			}
			uint32_t Count() {
				const uint32_t n = U32();
				if (n > m_bytes.size() - m_at) throw std::runtime_error("a list longer than the bytes left");
				return n;
			}
			bool AtEnd() const { return m_at == m_bytes.size(); }

		  private:
			template <class T> T Raw() {
				Need(sizeof(T));
				T v;
				std::memcpy(&v, m_bytes.data() + m_at, sizeof(T));
				m_at += sizeof(T);
				return v;
			}
			void Need(uint64_t n) const {
				if (m_bytes.size() - m_at < n) throw std::runtime_error("the bytes end early");
			}
			std::string_view m_bytes;
			size_t m_at = 0;
		};

		void WriteIdentity(Writer &w, const ProgramSetIdentity &id) {
			w.U32(id.generator);
			w.U32(id.compiler);
			w.U64(id.kinds);
		}
		ProgramSetIdentity ReadIdentity(Reader &r) {
			ProgramSetIdentity id;
			id.generator = r.U32();
			id.compiler = r.U32();
			id.kinds = r.U64();
			return id;
		}

		void WriteEntry(Writer &w, const ProgramSetEntry &e) {
			w.U64(e.identity);
			w.Str(e.fileName);
			w.Str(e.ns);
			w.Str(e.name);
			w.Str(e.options);
			w.U8(e.hostDebug ? 1u : 0u);
			w.Str(e.source);
			w.U32(e.variants);
			w.U32(e.lastSeen);
			w.U32(e.lastSeenDay);
			w.U32(e.lastContent);
			w.U32(static_cast<uint32_t>(e.bound.size()));
			for (const auto &[name, version] : e.bound) {
				w.Str(name);
				w.U32(version);
			}
			w.U32(static_cast<uint32_t>(e.unbound.size()));
			for (const std::string &name : e.unbound) w.Str(name);
		}
		ProgramSetEntry ReadEntry(Reader &r, uint32_t version) {
			ProgramSetEntry e;
			e.identity = r.U64();
			e.fileName = r.Str();
			e.ns = r.Str();
			e.name = r.Str();
			e.options = r.Str();
			e.hostDebug = r.U8() != 0u;
			e.source = r.Str();
			e.variants = r.U32();
			e.lastSeen = r.U32();
			if (version >= 3u) {
				e.lastSeenDay = r.U32();
				e.lastContent = r.U32();
			}
			const uint32_t bound = r.Count();
			for (uint32_t i = 0; i < bound; ++i) {
				std::string name = r.Str();
				const uint32_t version = r.U32();
				e.bound.emplace_back(std::move(name), version);
			}
			const uint32_t unbound = r.Count();
			for (uint32_t i = 0; i < unbound; ++i) e.unbound.push_back(r.Str());
			return e;
		}

		uint64_t Fnv(uint64_t h, std::string_view text) {
			for (const unsigned char c : text) {
				h ^= c;
				h *= 0x100000001b3ull;
			}
			return h;
		}
	} // namespace

	void SetProgramSetLink(ProgramSetEntry &entry, const slab::mg::Program &program) {
		entry.bound = program.providerVersions;
		entry.unbound = program.unboundProviders;
	}

	bool ProgramSetLinkMatches(const ProgramSetEntry &entry, const slab::mg::ProviderRegistry &registry) {
		for (const auto &[name, version] : entry.bound) {
			const auto found = registry.Find(name);
			if (!found || found->version != version) return false;
		}
		for (const std::string &name : entry.unbound) {
			if (registry.Find(name)) return false;
		}
		return true;
	}

	uint32_t ProgramSetToday() {
		return static_cast<uint32_t>(std::chrono::floor<std::chrono::days>(std::chrono::system_clock::now()).time_since_epoch().count());
	}

	bool ProgramSetEntryExpired(const ProgramSetEntry &entry, uint32_t generation, uint32_t today) {
		if (generation < entry.lastSeen + kProgramSetKeepGenerations) return false;
		if (entry.lastContent != 0u) return true;
		return entry.lastSeenDay != 0u && today >= entry.lastSeenDay + kProgramSetKeepUsageDays;
	}

	ProgramSetIdentity CurrentProgramSetIdentity() {
		ProgramSetIdentity id;
		id.generator = slab::mg::kHlslGeneratorVersion;
		id.compiler = slab::mg::kMaterialCompilerVersion;
		uint64_t h = 0xcbf29ce484222325ull;
		for (uint32_t k = 0; k < slab::mg::KindSchemaCount(); ++k) {
			const slab::mg::KindSchema &schema = slab::mg::GetKindSchema(k);
			h = Fnv(h, std::format("k {} {} {};", schema.node, static_cast<uint32_t>(schema.kind), schema.version));
		}
		for (uint32_t k = 0; k < slab::mg::ExtensionSchemaCount(); ++k) {
			const slab::mg::ExtensionSchema &schema = slab::mg::GetExtensionSchema(k);
			h = Fnv(h, std::format("e {} {} {};", schema.node, static_cast<uint32_t>(schema.kind), schema.version));
		}
		id.kinds = h;
		return id;
	}

	std::string DescribeProgramSetMismatch(const ProgramSetIdentity &archived, const ProgramSetIdentity &current) {
		std::string text;
		const auto add = [&](std::string part) { text += (text.empty() ? "" : ", ") + part; };
		if (archived.generator != current.generator) add(std::format("generator {} (this build {})", archived.generator, current.generator));
		if (archived.compiler != current.compiler) add(std::format("compiler {} (this build {})", archived.compiler, current.compiler));
		if (archived.kinds != current.kinds) add(std::format("kinds {:016x} (this process {:016x})", archived.kinds, current.kinds));
		return text;
	}

	ProgramSetRead ReadProgramSetArchive(const std::filesystem::path &file, const ProgramSetIdentity &expected) {
		ProgramSetRead result;
		std::ifstream in(file, std::ios::binary);
		if (!in) return result;
		const std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
		try {
			Reader r(bytes);
			if (r.U32() != kArchiveMagic) throw std::runtime_error("not a program-set archive");
			const uint32_t version = r.U32();
			if (version < kProgramSetArchiveOldestRead || version > kProgramSetArchiveVersion)
				throw std::runtime_error(std::format("archive format version {} (this build reads {})", version, kProgramSetArchiveVersion));
			ProgramSetArchive archive;
			archive.identity = ReadIdentity(r);
			archive.generation = r.U32();
			archive.providers.resize(r.Count());
			for (std::string &p : archive.providers) p = r.Str();
			archive.programs.resize(r.Count());
			for (ProgramSetEntry &e : archive.programs) e = ReadEntry(r, version);
			archive.resources.resize(r.Count());
			for (std::string &name : archive.resources) name = r.Str();
			archive.displacementSet = r.Str();
			archive.coverageSet = r.Str();
			if (!r.AtEnd()) throw std::runtime_error("bytes past the archive");
			result.rejected = DescribeProgramSetMismatch(archive.identity, expected);
			result.archive = std::move(archive);
		} catch (const std::exception &e) {
			result.archive.reset();
			result.rejected = e.what();
		}
		return result;
	}

	bool WriteProgramSetArchive(const std::filesystem::path &file, const ProgramSetArchive &archive, std::string &error) {
		Writer w;
		w.U32(kArchiveMagic);
		w.U32(kProgramSetArchiveVersion);
		WriteIdentity(w, archive.identity);
		w.U32(archive.generation);
		w.U32(static_cast<uint32_t>(archive.providers.size()));
		for (const std::string &p : archive.providers) w.Str(p);
		w.U32(static_cast<uint32_t>(archive.programs.size()));
		for (const ProgramSetEntry &e : archive.programs) WriteEntry(w, e);
		w.U32(static_cast<uint32_t>(archive.resources.size()));
		for (const std::string &name : archive.resources) w.Str(name);
		w.Str(archive.displacementSet);
		w.Str(archive.coverageSet);
		std::error_code ec;
		std::filesystem::create_directories(file.parent_path(), ec);
		const std::filesystem::path temp = file.wstring() + L".tmp";
		{
			std::ofstream out(temp, std::ios::binary | std::ios::trunc);
			out.write(w.bytes.data(), static_cast<std::streamsize>(w.bytes.size()));
			if (!out) {
				error = "cannot write " + temp.string();
				return false;
			}
		}
		std::filesystem::rename(temp, file, ec);
		if (ec) {
			std::filesystem::remove(temp, ec);
			error = "cannot rename onto " + file.string();
			return false;
		}
		return true;
	}

	std::string SerializeProgramUsage(const ProgramSetEntry &entry, const ProgramSetIdentity &identity) {
		Writer w;
		w.U32(kUsageMagic);
		w.U32(kProgramSetArchiveVersion);
		WriteIdentity(w, identity);
		WriteEntry(w, entry);
		return std::move(w.bytes);
	}

	std::optional<ProgramSetEntry> DeserializeProgramUsage(std::string_view bytes, ProgramSetIdentity &identity, std::string &error) {
		try {
			Reader r(bytes);
			if (r.U32() != kUsageMagic) throw std::runtime_error("not a program usage file");
			const uint32_t version = r.U32();
			if (version < kProgramSetArchiveOldestRead || version > kProgramSetArchiveVersion)
				throw std::runtime_error(std::format("usage format version {} (this build reads {})", version, kProgramSetArchiveVersion));
			identity = ReadIdentity(r);
			ProgramSetEntry entry = ReadEntry(r, version);
			if (!r.AtEnd()) throw std::runtime_error("bytes past the entry");
			return entry;
		} catch (const std::exception &e) {
			error = e.what();
			return std::nullopt;
		}
	}

} // namespace materials
