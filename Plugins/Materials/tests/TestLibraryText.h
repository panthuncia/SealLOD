#pragma once
// A provider library written as document text, for tests (W151): the module takes a library as elements (LibraryElement) and only
// MaterialX reads documents, so a test that states its library as text reads it here, in every build. This is the tests' own
// notation, not a document reader: elements, attributes in double quotes, comments and an XML declaration; no entities, no
// character data. In a build with MaterialX (MATERIALS_TESTS_MTLX) every text is read by both, and they must agree.

#include <cctype>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>

#include "Materials/ProviderLibrary.h"
#if MATERIALS_TESTS_MTLX
#include "Materials/MaterialsMtlx.h"
#endif

namespace library_text {

	class Reader {
	  public:
		explicit Reader(std::string_view text) : m_text(text) {}
		materials::LibraryElement Document() {
			materials::LibraryElement root = Element();
			Skip();
			if (m_pos != m_text.size()) Fail("text after the root element");
			return root;
		}

	  private:
		[[noreturn]] void Fail(const std::string& what) const { throw std::runtime_error("test library text at " + std::to_string(m_pos) + ": " + what); }
		bool At(std::string_view s) const { return m_text.substr(m_pos).starts_with(s); }
		// White space, comments and the XML declaration.
		void Skip() {
			for (;;) {
				while (m_pos < m_text.size() && std::isspace(static_cast<unsigned char>(m_text[m_pos]))) ++m_pos;
				const std::string_view end = At("<!--") ? "-->" : At("<?") ? "?>" : "";
				if (end.empty()) return;
				const size_t close = m_text.find(end, m_pos);
				if (close == std::string_view::npos) Fail("an open comment");
				m_pos = close + end.size();
			}
		}
		void Expect(std::string_view s) {
			if (!At(s)) Fail("expected '" + std::string(s) + "'");
			m_pos += s.size();
		}
		std::string Name() {
			const size_t start = m_pos;
			while (m_pos < m_text.size() && (std::isalnum(static_cast<unsigned char>(m_text[m_pos])) || m_text[m_pos] == '_' || m_text[m_pos] == ':')) ++m_pos;
			if (m_pos == start) Fail("expected a name");
			return std::string(m_text.substr(start, m_pos - start));
		}
		materials::LibraryElement Element() {
			Skip();
			Expect("<");
			materials::LibraryElement e;
			e.name = Name();
			for (Skip(); !At("/>") && !At(">"); Skip()) {
				std::string key = Name();
				Expect("=\"");
				const size_t end = m_text.find('"', m_pos);
				if (end == std::string_view::npos) Fail("an open attribute");
				e.attributes.emplace_back(std::move(key), std::string(m_text.substr(m_pos, end - m_pos)));
				m_pos = end + 1;
			}
			if (At("/>")) {
				m_pos += 2;
				return e;
			}
			Expect(">");
			for (Skip(); !At("</"); Skip()) e.children.push_back(Element());
			Expect("</" + e.name + ">");
			return e;
		}

		std::string_view m_text;
		size_t m_pos = 0;
	};

	inline materials::LibraryElement Read(std::string_view text) {
		materials::LibraryElement root = Reader(text).Document();
#if MATERIALS_TESTS_MTLX
		std::string error;
		const auto document = materials::mtlx::ReadLibraryDocumentString(std::string(text), error);
		if (!document) throw std::runtime_error("MaterialX does not read a test library: " + error);
		if (!(*document == root)) throw std::runtime_error("MaterialX reads a test library's elements differently:\n" + std::string(text));
#endif
		return root;
	}

	inline materials::ProviderLibrary Parse(std::string_view text, std::string_view shaderRoot, std::string_view origin = {}) {
		return materials::BuildProviderLibrary(Read(text), shaderRoot, origin);
	}

} // namespace library_text
