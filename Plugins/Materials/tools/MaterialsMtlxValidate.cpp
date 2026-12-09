// MaterialsMtlxValidate: loads MaterialX's data libraries (stdlib, pbrlib, bxdf and the target definitions), brlib, and one or
// more documents, and runs MaterialX's own Document::validate() on each (docs/material/Materials_Overhaul_Plan.md, OP0 gate).
//
//   MaterialsMtlxValidate --mtlx-libraries <MaterialX>/libraries --brlib <Plugins/Materials/libraries/brlib> <document.mtlx>...
//
// With no document it validates the libraries alone. Beyond validate(), it requires every node a document declares to resolve
// to a node definition: validate() accepts a node whose category has no definition at all, so a misspelt node name would
// otherwise pass. Exit code 0 when every document is valid, 1 otherwise, 2 on bad arguments.

#include <MaterialXCore/Document.h>
#include <MaterialXFormat/File.h>
#include <MaterialXFormat/Util.h>
#include <MaterialXFormat/XmlIo.h>

#include <cstdio>
#include <exception>
#include <string>
#include <vector>

namespace mx = MaterialX;

namespace {

	struct Arguments {
		std::string mtlxLibraries;
		std::string brlib;
		std::vector<std::string> documents;
	};

	bool ParseArguments(int argc, char** argv, Arguments& out) {
		for (int i = 1; i < argc; ++i) {
			const std::string arg = argv[i];
			if (arg == "--mtlx-libraries" && i + 1 < argc) {
				out.mtlxLibraries = argv[++i];
			} else if (arg == "--brlib" && i + 1 < argc) {
				out.brlib = argv[++i];
			} else if (!arg.empty() && arg[0] == '-') {
				return false;
			} else {
				out.documents.push_back(arg);
			}
		}
		return !out.mtlxLibraries.empty() && !out.brlib.empty();
	}

	// MaterialX's data libraries the fixtures may use (stdlib values, pbrlib and bxdf for the standard surface shaders, the
	// target definitions the implementations name), then brlib.
	mx::DocumentPtr LoadLibraries(const Arguments& args) {
		mx::DocumentPtr libraries = mx::createDocument();
		const mx::FileSearchPath mtlxSearch(args.mtlxLibraries);
		const mx::FilePathVec folders = { mx::FilePath("targets"), mx::FilePath("stdlib"), mx::FilePath("pbrlib"), mx::FilePath("bxdf") };
		mx::loadLibraries(folders, mtlxSearch, libraries);
		mx::loadLibraries({ mx::FilePath(args.brlib) }, mx::FileSearchPath(), libraries);
		return libraries;
	}

	bool ValidateLibraries(const mx::DocumentPtr& libraries) {
		std::string message;
		if (!libraries->validate(&message)) {
			std::printf("libraries: INVALID\n%s\n", message.c_str());
			return false;
		}
		std::printf("libraries: valid (%zu node definitions)\n", libraries->getNodeDefs().size());
		return true;
	}

	bool ValidateDocument(const std::string& path, const mx::DocumentPtr& libraries) {
		mx::DocumentPtr doc = mx::createDocument();
		try {
			mx::readFromXmlFile(doc, mx::FilePath(path));
		} catch (const std::exception& e) {
			std::printf("%s: READ FAILED: %s\n", path.c_str(), e.what());
			return false;
		}

		// The document's own nodes, before the libraries are imported (the libraries' node graphs are checked by validate()).
		std::vector<std::string> nodePaths;
		for (mx::ElementPtr element : doc->traverseTree()) {
			if (element->isA<mx::Node>()) {
				nodePaths.push_back(element->getNamePath());
			}
		}
		doc->importLibrary(libraries);

		bool valid = true;
		std::string message;
		if (!doc->validate(&message)) {
			valid = false;
		}
		for (const std::string& nodePath : nodePaths) {
			mx::NodePtr node = doc->getDescendant(nodePath)->asA<mx::Node>();
			if (!node->getNodeDef(mx::EMPTY_STRING, true)) {
				valid = false;
				message += "Node has no matching node definition (category '" + node->getCategory() + "', type '" + node->getType() +
					"'): " + node->asString() + "\n";
			}
		}
		std::printf("%s: %s (%zu nodes)\n", path.c_str(), valid ? "valid" : "INVALID", nodePaths.size());
		if (!valid) {
			std::printf("%s\n", message.c_str());
		}
		return valid;
	}

} // namespace

int main(int argc, char** argv) {
	Arguments args;
	if (!ParseArguments(argc, argv, args)) {
		std::fprintf(stderr, "usage: MaterialsMtlxValidate --mtlx-libraries <dir> --brlib <dir> [document.mtlx...]\n");
		return 2;
	}
	try {
		const mx::DocumentPtr libraries = LoadLibraries(args);
		bool ok = ValidateLibraries(libraries);
		for (const std::string& path : args.documents) {
			ok = ValidateDocument(path, libraries) && ok;
		}
		return ok ? 0 : 1;
	} catch (const std::exception& e) {
		std::printf("error: %s\n", e.what());
		return 1;
	}
}
