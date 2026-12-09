// MaterialsCompileReport: loads MaterialX documents (ORGMaterialsMtlx), compiles every material with the host providers and the
// baked slab tables, and prints each program's report (docs/material/Materials_Compiler.md §10).
//
//   MaterialsCompileReport --mtlx-libraries <MaterialX>/libraries --brlib <Plugins/Materials/libraries/brlib> [--json]
//                          [--material <name>] [--host <name>=<value>]... <document.mtlx>...
//
// Text by default; --json prints one JSON array of reports. Diagnostics go to stderr. Exit code 0 when every material
// compiles, 1 otherwise, 2 on bad arguments.

#include <cstdio>
#include <exception>
#include <string>
#include <vector>

#include "Materials/MaterialsMtlx.h"
#include "SlabCore/MaterialCompiler.h"
#include "SlabCore/MaterialProviders.h"
#include "SlabCore/MaterialReport.h"
#include "SlabCore/SlabTables.h"

namespace mtlx = materials::mtlx;
using namespace slab::mg;

int main(int argc, char **argv) {
	std::string libraries, brlib, only;
	bool json = false;
	std::vector<std::string> documents;
	mtlx::LoadOptions options;
	for (int i = 1; i < argc; ++i) {
		const std::string a = argv[i];
		if (a == "--mtlx-libraries" && i + 1 < argc) {
			libraries = argv[++i];
		} else if (a == "--brlib" && i + 1 < argc) {
			brlib = argv[++i];
		} else if (a == "--json") {
			json = true;
		} else if (a == "--material" && i + 1 < argc) {
			only = argv[++i];
		} else if (a == "--host" && i + 1 < argc) {
			const std::string kv = argv[++i];
			const size_t eq = kv.find('=');
			if (eq == std::string::npos) {
				std::fprintf(stderr, "--host takes name=value\n");
				return 2;
			}
			options.hostAttributes[kv.substr(0, eq)] = kv.substr(eq + 1);
		} else {
			documents.push_back(a);
		}
	}
	if (libraries.empty() || brlib.empty() || documents.empty()) {
		std::fprintf(stderr, "usage: MaterialsCompileReport --mtlx-libraries <dir> --brlib <dir> [--json] [--material <name>] [--host name=value]... "
							 "<document.mtlx>...\n");
		return 2;
	}
	try {
		const auto libs = mtlx::Libraries::Load(libraries, brlib);
		ProviderRegistry registry;
		RegisterHostProviders(registry);
		CompileOptions compile;
		compile.tables = &slab::BakedSlabTables();
		bool ok = true, first = true;
		if (json) {
			std::printf("[");
		}
		for (const std::string &path : documents) {
			const mtlx::LoadResult loaded = mtlx::LoadFile(*libs, path, options);
			if (!loaded.diagnostics.empty()) {
				std::fprintf(stderr, "%s:\n%s", path.c_str(), FormatDiagnostics(loaded.diagnostics).c_str());
			}
			ok = ok && !HasErrors(loaded.diagnostics);
			for (const mtlx::LoadedMaterial &m : loaded.materials) {
				if (!only.empty() && m.name != only) {
					continue;
				}
				const CompileResult r = CompileMaterial(m.graph, registry, compile);
				if (!r.diagnostics.empty()) {
					std::fprintf(stderr, "%s %s:\n%s", path.c_str(), m.name.c_str(), FormatDiagnostics(r.diagnostics).c_str());
				}
				if (!r.Ok()) {
					ok = false;
					continue;
				}
				if (json) {
					std::printf("%s\n%s", first ? "" : ",", ProgramReportJson(*r.program, &r).c_str());
				} else {
					std::printf("%s== %s (%s)\n%s", first ? "" : "\n", m.name.c_str(), path.c_str(), ProgramReportText(*r.program, &r).c_str());
				}
				first = false;
			}
		}
		if (json) {
			std::printf("]\n");
		}
		return ok ? 0 : 1;
	} catch (const std::exception &e) {
		std::fprintf(stderr, "MaterialsCompileReport: %s\n", e.what());
		return 1;
	}
}
