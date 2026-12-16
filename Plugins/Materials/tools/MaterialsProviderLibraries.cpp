// MaterialsProviderLibraries: writes provider libraries' serialized forms (include/Materials/ProviderLibrary.h, "Reading"; W88,
// OP9.7b). Each document is read through MaterialX (materials::mtlx::ReadLibraryDocument) and its elements written beside it as
// <library>.mtlx.bin, which the materials module reads at run time without MaterialX.
//
//   MaterialsProviderLibraries [--check] <library.mtlx> [<library.mtlx> ...]
//
// --check compares instead of writing (the test MaterialsProviderLibrariesCheck): exit 1 while a serialized form differs from
// the tool's output, or while the two forms do not give the same library: materials::LoadProviderLibrary without a reader (the
// serialized form) against it with MaterialX's reader installed (the document), element for element and provider for provider.
// Exit 2 on bad arguments or a document that does not read.

#include <cstdio>
#include <exception>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "Materials/MaterialsMtlx.h"
#include "Materials/ProviderLibrary.h"

namespace {

	std::string ReadFile(const std::filesystem::path& path) {
		std::ifstream in(path, std::ios::binary);
		std::ostringstream s;
		s << in.rdbuf();
		return s.str();
	}

	// A library as text, every field the interpretation sets (the CPU twin aside: code, not data). Two libraries are the same
	// when their texts are.
	std::string Describe(const materials::ProviderLibrary& library) {
		std::ostringstream o;
		const auto list = [&](const std::vector<std::string>& items) {
			for (const std::string& item : items) o << item << ',';
			o << ';';
		};
		for (const slab::mg::ProviderRegistration& p : library.providers) {
			o << "provider " << p.name << " type " << int(p.type.base) << '/' << int(p.type.space) << " any " << p.anyType << " colour "
			  << int(p.colorSpace) << " version " << p.version << " shape " << int(p.shape) << " domain " << int(p.domain) << " stages "
			  << p.stages << " requires " << p.requirements.bits << ':';
			list(p.requirements.streams);
			o << " flags " << p.deterministic << p.timeDependent << p.footprintFiltered << p.providesGradient << p.previousFrame
			  << " slot " << int(p.slotClass) << " fallback " << p.fallbackResource << " export " << p.exportName << " encoding "
			  << p.encoding << " addressing " << p.addressing << " state " << p.stateResource << " resources ";
			list(p.resources);
			o << " record ";
			for (const slab::mg::RecordField& f : p.record) o << f.name << ':' << int(f.type) << '@' << f.word << ',';
			o << " stride " << p.recordStride << " hlsl " << p.hlslFile << ':' << p.hlslFunction << '\n';
		}
		for (const slab::mg::CustomNodeDef& n : library.nodes) {
			o << "node " << n.name << ' ' << n.node << " version " << n.version << " inputs ";
			for (const slab::mg::FunctionParameter& in : n.inputs) {
				o << in.name << ':' << int(in.type.base) << '/' << int(in.type.space) << (in.uniform ? "u" : "") << '@' << in.defaultGeomprop << '='
				  << int(in.defaultValue.type);
				for (double v : in.defaultValue.f) o << ' ' << v;
				o << ' ' << in.defaultValue.i << ' ' << in.defaultValue.b << ' ' << in.defaultValue.s;
				o << ',';
			}
			o << " outputs ";
			for (const slab::mg::FunctionOutput& out : n.outputs) o << out.name << ':' << int(out.type.base) << '/' << int(out.type.space) << ',';
			o << " file " << n.hlslFile << ':' << n.hlslFunction << " pure " << n.pure << " derivative " << int(n.derivative) << ':'
			  << n.derivativeInput << " requires ";
			list(n.requirements);
			o << " stages " << n.stages << " surface " << n.IsSurface() << '\n';
		}
		for (const slab::mg::Diagnostic& d : library.diagnostics) o << "diagnostic " << int(d.severity) << ' ' << int(d.code) << ' ' << d.message << '\n';
		return o.str();
	}

} // namespace

int main(int argc, char** argv) {
	bool check = false;
	std::vector<std::filesystem::path> documents;
	for (int i = 1; i < argc; ++i) {
		const std::string a = argv[i];
		if (a == "--check") check = true;
		else if (!a.empty() && a[0] == '-') {
			std::fprintf(stderr, "unknown argument %s\n", a.c_str());
			return 2;
		} else {
			documents.emplace_back(a);
		}
	}
	if (documents.empty()) {
		std::fprintf(stderr, "usage: MaterialsProviderLibraries [--check] <library.mtlx> [<library.mtlx> ...]\n");
		return 2;
	}
	int result = 0;
	try {
		for (const std::filesystem::path& document : documents) {
			const std::string name = document.filename().generic_string();
			std::string error;
			const std::optional<materials::LibraryElement> root = materials::mtlx::ReadLibraryDocument(document, error);
			if (!root) {
				std::fprintf(stderr, "%s does not read: %s\n", document.generic_string().c_str(), error.c_str());
				return 2;
			}
			const std::string bytes = materials::SerializeLibraryDocument(*root, materials::LibrarySourceHash(ReadFile(document)));
			const std::filesystem::path serialized = materials::SerializedLibraryPath(document);
			const bool same = std::filesystem::exists(serialized) && ReadFile(serialized) == bytes;
			if (!same) {
				if (check) {
					std::fprintf(stderr, "%s differs from %s: rerun MaterialsProviderLibraries without --check\n",
						serialized.filename().generic_string().c_str(), name.c_str());
					result = 1;
					continue;
				}
				std::ofstream out(serialized, std::ios::binary);
				out << bytes;
				std::printf("wrote %s\n", serialized.generic_string().c_str());
			} else {
				std::printf("%s is up to date\n", serialized.generic_string().c_str());
			}
			if (!check) continue;

			// The two forms, through the module's own loader: the serialized one (no reader), then the document (MaterialX's).
			materials::SetLibraryDocumentReader(nullptr);
			const materials::ProviderLibrary fromSerial = materials::LoadProviderLibrary(document, "Root/");
			materials::mtlx::InstallLibraryDocumentReader();
			const materials::ProviderLibrary fromDocument = materials::LoadProviderLibrary(document, "Root/");
			materials::SetLibraryDocumentReader(nullptr);
			std::string serialError;
			const std::optional<materials::SerializedLibraryDocument> read = materials::DeserializeLibraryDocument(ReadFile(serialized), serialError);
			if (!read || !(read->root == *root)) {
				std::fprintf(stderr, "%s: the serialized elements differ from MaterialX's (%s)\n", name.c_str(), serialError.c_str());
				result = 1;
			}
			const std::string a = Describe(fromSerial), b = Describe(fromDocument);
			if (a != b) {
				std::fprintf(stderr, "%s: the serialized form and the document give different libraries\n--- serialized\n%s--- document\n%s", name.c_str(),
					a.c_str(), b.c_str());
				result = 1;
			} else if (fromDocument.HasErrors() || fromDocument.providers.empty()) {
				std::fprintf(stderr, "%s: the library has errors or no providers\n%s", name.c_str(), b.c_str());
				result = 1;
			} else {
				std::printf("%s: both forms give the same library (%zu providers, %zu nodes)\n", name.c_str(), fromDocument.providers.size(),
					fromDocument.nodes.size());
			}
		}
	} catch (const std::exception& e) {
		std::fprintf(stderr, "%s\n", e.what());
		return 2;
	}
	return result;
}
