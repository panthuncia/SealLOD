#include "Materials/MaterialProgramSources.h"

#include <atomic>
#include <functional>
#include <fstream>
#include <iterator>
#include <system_error>
#include <thread>

namespace materials {

	namespace {

		bool ReadAll(const std::filesystem::path &file, std::string &bytes) {
			std::ifstream in(file, std::ios::binary);
			if (!in) {
				return false;
			}
			bytes.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
			return true;
		}

	} // namespace

	MaterialProgramSources::Result MaterialProgramSources::Ensure(const slab::mg::GeneratedProgram &program) {
		Result r;
		r.includePath = program.includePath;
		r.file = Directory() / program.fileName;
		if (!program.ok || program.fileName.empty()) {
			r.error = "the program's source was not generated";
			return r;
		}
		const std::lock_guard<std::mutex> lock(m_mutex);
		if (m_known.contains(program.key)) {
			r.ok = true;
			return r;
		}
		std::error_code ec;
		std::filesystem::create_directories(Directory(), ec);
		if (ec) {
			r.error = "cannot create " + Directory().string() + ": " + ec.message();
			return r;
		}
		std::string existing;
		if (ReadAll(r.file, existing)) {
			if (existing != program.source) {
				r.error = r.file.string() + " exists with other bytes (a generated file is never rewritten)";
				return r;
			}
			m_known.insert(program.key);
			r.ok = true;
			return r;
		}
		// A unique temporary per write, renamed into place: readers never see a partial file.
		static std::atomic<uint64_t> counter{0};
		const std::filesystem::path temp = r.file.string() + ".tmp" + std::to_string(counter.fetch_add(1)) + "_" + std::to_string(std::hash<std::thread::id>{}(std::this_thread::get_id()));
		{
			std::ofstream out(temp, std::ios::binary | std::ios::trunc);
			out.write(program.source.data(), static_cast<std::streamsize>(program.source.size()));
			if (!out) {
				r.error = "cannot write " + temp.string();
				return r;
			}
		}
		std::filesystem::rename(temp, r.file, ec);
		if (ec) {
			// Another writer got there first: its bytes must be ours.
			std::filesystem::remove(temp, ec);
			if (!ReadAll(r.file, existing) || existing != program.source) {
				r.error = "cannot place " + r.file.string();
				return r;
			}
		} else {
			r.written = true;
		}
		m_known.insert(program.key);
		r.ok = true;
		return r;
	}

} // namespace materials
