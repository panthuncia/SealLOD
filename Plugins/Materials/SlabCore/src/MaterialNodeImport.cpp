#include "SlabCore/MaterialNodeImport.h"

#include <algorithm>
#include <array>
#include <string>
#include <unordered_map>

// The C++ twins: the generated HLSL library and its dispatch, compiled as C++ over HLSL's types (MaterialHlslTypes.h). The
// include directory is the module's shaders/include (SlabCore's CMakeLists).
#include "MaterialHlslTypes.h"
#include "mxStdlib.hlsli"
#include "mxStdlibDispatch.hlsli"

#include "MaterialNodeImport.inc"

namespace slab::mg {

	namespace {
		constexpr uint32_t kFunctionCount = static_cast<uint32_t>(std::size(generated::kImportedFunctions));
		static_assert(kFunctionCount == MX_STDLIB_FUNCTION_COUNT, "MaterialNodeImport.inc and mxStdlibDispatch.hlsli disagree: rerun MaterialsNodeImport.py");
	} // namespace

	uint32_t ImportedTypeWords(ImportedType type) {
		switch (type) {
		case ImportedType::Vector2: return 2;
		case ImportedType::Vector3: return 3;
		case ImportedType::Vector4: return 4;
		case ImportedType::Matrix33: return 9;
		case ImportedType::Matrix44: return 16;
		default: return 1;
		}
	}

	std::span<const ImportedFunction> ImportedFunctions() { return generated::kImportedFunctions; }

	std::span<const ImportedParam> ImportedParams(const ImportedFunction& function) {
		return std::span<const ImportedParam>(generated::kImportedParams).subspan(function.firstParam, function.paramCount);
	}

	const ImportedFunction* FindImportedFunction(std::string_view nodedef) {
		static const std::unordered_map<std::string_view, uint32_t> index = [] {
			std::unordered_map<std::string_view, uint32_t> m;
			for (uint32_t i = 0; i < kFunctionCount; ++i) {
				m.emplace(generated::kImportedFunctions[i].nodedef, i);
			}
			return m;
		}();
		const auto it = index.find(nodedef);
		return it == index.end() ? nullptr : &generated::kImportedFunctions[it->second];
	}

	uint32_t ImportedFunctionIndex(const ImportedFunction& function) { return static_cast<uint32_t>(&function - generated::kImportedFunctions); }

	uint32_t ImportedMaxInWords() { return MX_STDLIB_MAX_IN_WORDS; }
	uint32_t ImportedMaxOutWords() { return MX_STDLIB_MAX_OUT_WORDS; }

	bool EvaluateImported(uint32_t index, std::span<const uint32_t> in, std::span<uint32_t> out) {
		if (index >= kFunctionCount) {
			return false;
		}
		const ImportedFunction& f = generated::kImportedFunctions[index];
		if (in.size() < f.inWords || out.size() < f.outWords) {
			return false;
		}
		std::array<uint32_t, MX_STDLIB_MAX_IN_WORDS> w{};
		std::array<uint32_t, MX_STDLIB_MAX_OUT_WORDS> o{};
		std::copy_n(in.begin(), f.inWords, w.begin());
		if (!mx::mx_stdlib_dispatch(index, w.data(), o.data())) {
			return false;
		}
		std::copy_n(o.begin(), f.outWords, out.begin());
		return true;
	}

} // namespace slab::mg
