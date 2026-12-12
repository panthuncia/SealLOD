#pragma once
// The proxy program (Materials_Cutover.md stage 5c; Materials_Overhaul_Plan.md §11.1, OP6b.2c): one library program that writes a
// constant surface from a small instance per material. Every number is instance data, so every material shares the program. A host
// renders a material through it while the material's own program is not ready, or when it has none; which rows go to the proxy is
// the host's policy.
//
// The program is br_openpbr_surface with no texture, opaque, two-sided (a back face then shades as a two-sided resolve does; a
// one-sided material never shows one), the vertex colour stream on. A texture's mean is not known on the CPU: a textured base
// colour takes 0.2 of its factor (a dark default), another textured factor half its value, an emission texture none.
//
// CPU-only and free of renderer types.

#include <optional>
#include <string>
#include <vector>

#include "Materials/ProgramRuntime.h"
#include "SlabCore/MaterialCompiler.h"
#include "SlabCore/MaterialLibrary.h"
#include "SlabCore/MaterialProviders.h"

namespace materials {

	class ProxyProgram {
	  public:
		// Compiles the program with the host's providers and options (the ones its content programs compile with).
		ProxyProgram(const slab::mg::ProviderRegistry &providers, const slab::mg::CompileOptions &options);

		bool Ok() const { return m_ok; }
		const std::string &Error() const { return m_error; }
		// The compiled program, its sentinel instance and its generated source (Ok only). Its material name is "br.proxy".
		const ProgramSource &Source() const { return m_source; }
		// The arguments a material contributes that have no slot in the instance (they keep the program's defaults).
		const std::vector<std::string> &Unslotted() const { return m_unslotted; }

		// The proxy's instance for a material's library arguments; nullopt when the program does not compile.
		std::optional<slab::mg::Instance> MakeInstance(const slab::mg::library::OpenPBRSurfaceArguments &arguments) const;
		// The proxy's arguments for a material's.
		static slab::mg::library::OpenPBRSurfaceArguments Arguments(const slab::mg::library::OpenPBRSurfaceArguments &from);

	  private:
		bool m_ok = false;
		std::string m_error;
		ProgramSource m_source;
		std::vector<int> m_fields; // per material-constant slot: the argument it holds, or -1
		std::vector<std::string> m_unslotted;
	};

} // namespace materials
