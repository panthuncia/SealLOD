// Provider library documents through MaterialX (include/Materials/MaterialsMtlx.h ReadLibraryDocument; ProviderLibrary.h,
// "Reading"; W88, OP9.7b): MaterialX reads the .mtlx, and its elements become the module's LibraryElement tree, which the
// materials module interprets (BuildProviderLibrary) and serializes (SerializeLibraryDocument) without linking MaterialX.

#include "Materials/MaterialsMtlx.h"

#include <MaterialXCore/Document.h>
#include <MaterialXFormat/File.h>
#include <MaterialXFormat/XmlIo.h>

#include <exception>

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
	} // namespace

	std::optional<LibraryElement> ReadLibraryDocument(const std::filesystem::path& path, std::string& error) {
		try {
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
