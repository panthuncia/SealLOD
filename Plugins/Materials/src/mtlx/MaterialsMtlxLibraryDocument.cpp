// Provider library documents through MaterialX (include/Materials/MaterialsMtlx.h ReadLibraryDocument; ProviderLibrary.h,
// "Reading"; W88, OP9.7b): MaterialX reads the .mtlx, and its elements become the module's LibraryElement tree, which the
// materials module interprets (BuildProviderLibrary) and serializes (SerializeLibraryDocument) without linking MaterialX.

#include "Materials/MaterialsMtlx.h"

#include <MaterialXCore/Document.h>
#include <MaterialXFormat/File.h>
#include <MaterialXFormat/XmlIo.h>

#include <exception>
#include <fstream>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace mx = MaterialX;

namespace materials::mtlx {

	namespace {
		// An element as written: its category, its name first among its attributes (MaterialX keeps the name apart), then the
		// others in document order. Elements without a category (XML text) are not elements of the document.
		LibraryElement Convert(const mx::ConstElementPtr& element) {
			LibraryElement out;
			out.name = element->getCategory();
			if (!element->getName().empty() && !element->isA<mx::Document>()) out.attributes.emplace_back("name", element->getName());
			for (const std::string& attribute : element->getAttributeNames()) out.attributes.emplace_back(attribute, element->getAttribute(attribute));
			for (const mx::ConstElementPtr& child : element->getChildren()) {
				if (child->getCategory().empty()) continue;
				out.children.push_back(Convert(child));
			}
			return out;
		}

		// As written: no upgrade to the current MaterialX version (the library's attributes are the module's, not MaterialX's).
		mx::XmlReadOptions ReadOptions() {
			mx::XmlReadOptions options;
			options.upgradeVersion = false;
			return options;
		}

		// MaterialX keeps the first of two sibling elements with one name and drops the other without a diagnostic (W153). The
		// document's text is scanned for that first: a repeated name among one element's children is an error naming both.
		std::string RepeatedSiblingName(std::string_view xml) {
			std::vector<std::set<std::string>> names(1);
			std::vector<std::string> parents{ "the document" };
			size_t at = 0;
			while ((at = xml.find('<', at)) != std::string_view::npos) {
				if (xml.compare(at, 4, "<!--") == 0) {
					const size_t end = xml.find("-->", at + 4);
					if (end == std::string_view::npos) return {};
					at = end + 3;
					continue;
				}
				if (xml.compare(at, 2, "<?") == 0 || xml.compare(at, 2, "<!") == 0) {
					at = xml.find('>', at);
					if (at == std::string_view::npos) return {};
					continue;
				}
				// The tag's end: the first '>' outside a quoted attribute value.
				size_t end = at + 1;
				char quote = 0;
				for (; end < xml.size(); ++end) {
					if (quote) {
						if (xml[end] == quote) quote = 0;
					} else if (xml[end] == '"' || xml[end] == '\'') {
						quote = xml[end];
					} else if (xml[end] == '>') {
						break;
					}
				}
				if (end >= xml.size()) return {};
				const std::string_view tag = xml.substr(at + 1, end - at - 1);
				at = end + 1;
				if (!tag.empty() && tag.front() == '/') {
					if (names.size() > 1) {
						names.pop_back();
						parents.pop_back();
					}
					continue;
				}
				const bool closed = !tag.empty() && tag.back() == '/';
				const size_t categoryEnd = tag.find_first_of(" \t\r\n/");
				const std::string category(tag.substr(0, categoryEnd));
				std::string name;
				for (size_t n = tag.find("name"); n != std::string_view::npos; n = tag.find("name", n + 4)) {
					const bool boundary = n > 0 && (tag[n - 1] == ' ' || tag[n - 1] == '\t' || tag[n - 1] == '\r' || tag[n - 1] == '\n');
					size_t eq = n + 4;
					while (eq < tag.size() && (tag[eq] == ' ' || tag[eq] == '\t')) ++eq;
					if (!boundary || eq >= tag.size() || tag[eq] != '=') continue;
					size_t open = eq + 1;
					while (open < tag.size() && (tag[open] == ' ' || tag[open] == '\t')) ++open;
					if (open >= tag.size() || (tag[open] != '"' && tag[open] != '\'')) break;
					const size_t close = tag.find(tag[open], open + 1);
					if (close == std::string_view::npos) break;
					name = std::string(tag.substr(open + 1, close - open - 1));
					break;
				}
				if (!name.empty() && !names.back().insert(name).second) {
					return "<" + category + " name=\"" + name + "\"> appears twice among the children of " + parents.back() +
						" (MaterialX would keep the first without a word, Materials_Cutover.md W153)";
				}
				if (!closed) {
					names.emplace_back();
					parents.push_back(name.empty() ? "<" + category + ">" : "<" + category + " name=\"" + name + "\">");
				}
			}
			return {};
		}
	} // namespace

	std::optional<LibraryElement> ReadLibraryDocument(const std::filesystem::path& path, std::string& error) {
		try {
			std::ifstream in(path, std::ios::binary);
			std::ostringstream text;
			text << in.rdbuf();
			if (const std::string repeated = RepeatedSiblingName(text.str()); !repeated.empty()) {
				error = repeated;
				return std::nullopt;
			}
			mx::DocumentPtr doc = mx::createDocument();
			const mx::XmlReadOptions options = ReadOptions();
			mx::readFromXmlFile(doc, mx::FilePath(path.generic_string()), mx::FileSearchPath(path.parent_path().generic_string()), &options);
			return Convert(doc);
		} catch (const std::exception& e) {
			error = e.what();
			return std::nullopt;
		}
	}

	std::optional<LibraryElement> ReadLibraryDocumentString(std::string_view xml, std::string& error) {
		try {
			if (const std::string repeated = RepeatedSiblingName(xml); !repeated.empty()) {
				error = repeated;
				return std::nullopt;
			}
			mx::DocumentPtr doc = mx::createDocument();
			const mx::XmlReadOptions options = ReadOptions();
			mx::readFromXmlString(doc, std::string(xml), mx::FileSearchPath(), &options);
			return Convert(doc);
		} catch (const std::exception& e) {
			error = e.what();
			return std::nullopt;
		}
	}

	ProviderLibrary ParseProviderLibrary(std::string_view xml, std::string_view shaderRoot, std::string_view origin) {
		std::string error;
		const std::optional<LibraryElement> root = ReadLibraryDocumentString(xml, error);
		if (!root) {
			ProviderLibrary out;
			out.origin = std::string(origin);
			slab::mg::Diagnostic d;
			d.severity = slab::mg::Severity::Error;
			d.code = slab::mg::DiagnosticCode::LoadFailed;
			d.message = (out.origin.empty() ? std::string() : out.origin + ": ") + "the provider library does not read (" + error + ")";
			out.diagnostics.push_back(std::move(d));
			return out;
		}
		return BuildProviderLibrary(*root, shaderRoot, origin);
	}

	void InstallLibraryDocumentReader() {
		SetLibraryDocumentReader([](const std::filesystem::path& path, std::string& error) { return ReadLibraryDocument(path, error); });
	}

} // namespace materials::mtlx
