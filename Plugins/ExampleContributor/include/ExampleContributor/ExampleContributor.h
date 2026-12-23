#pragma once

// The example surface contributor (OP8.4; BasicRenderer's docs/material/Materials_Overhaul_Plan.md §11.4): a module outside the
// materials module that writes the canonical surface of its own geometry with a material program, as grass and hair do, and
// stores a full surface (several closures under a coat, with a record) where its program gives one. Its geometry is analytic: up
// to kMaxSpheres spheres, ray cast per pixel against the host's depth by one compute pass after the frame's material evaluation.
// It casts no shadows and has no ray hit: the path tracer does not see it.
//
// What the module owns and what it asks of the host:
//   - The pass (exampleContributor.hlsl) and its program host (exampleContributorProgramHost.hlsli: the fetch the program reads
//     through, MATERIALS_PROGRAM_HOST_FILE). The host answers every input the program reads from the module's own data: the
//     sphere's position, normal, tangent frame and UV, the view vector, and the vertex colour stream ("COLOR0") from the
//     sphere's tint. Nothing else is fetched; Materials needs nothing more.
//   - The programs: the host compiles them (it owns the materials registry; org::materials::RegisterContributorProgram with its
//     injected providers) and hands each variant's defines and instance block to Options. The module links no materials library.
//   - Shader interfaces it declares and includes: materials.surface.write (the guide targets and the identity), with
//     materials.surface.write.records for a variant whose program stores records, and kViewInterface, which the host implements
//     (ExampleContributorHost/exampleContributorView.hlsli; see shaders/exampleContributorView.hlsli for the functions): the
//     camera ray of a pixel, the scene's depth there, the depth and motion writes, and the slab tables the kernel reads.
//
// A variant is chosen at run time (Runtime::variant); every variant's pipeline is declared with the pass, so switching compiles
// nothing.

#include <array>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include <ORGModuleServices/Modules/ModulePipelineService.h>

#include "Render/RenderGraph/RenderGraphExtension.h"

namespace org::modules {
	class IModuleHost;
	class IShaderInterfaceService;
}

namespace example_contributor {

	inline constexpr std::string_view kShaderPrefix = "ExampleContributorShaders/";
	// The host's implementation of the module's view interface (shaders/exampleContributorView.hlsli).
	inline constexpr std::string_view kViewInterface = "example.contributor.view";
	inline constexpr std::string_view kViewHostInclude = "ExampleContributorHost/exampleContributorView.hlsli";
	// The materials module's contributor interfaces (ORGMaterials/SurfaceContract.h kWriteInterface, kRecordWriteInterface), by id.
	inline constexpr std::string_view kSurfaceWriteInterface = "materials.surface.write";
	inline constexpr std::string_view kSurfaceRecordWriteInterface = "materials.surface.write.records";
	inline constexpr uint32_t kMaxSpheres = 4;
	// The contributor's provenance on its pixels (the host's identity hook): object (sphere index, 0) and material (variant, 0),
	// semantic family kSemanticFamily (a value no host family uses).
	inline constexpr uint32_t kSemanticFamily = 0xEC;

	struct Sphere {
		std::array<float, 3> center{ 0.0f, 0.0f, 0.0f };
		float radius = 0.5f;
		std::array<float, 3> tint{ 1.0f, 1.0f, 1.0f }; // the vertex colour stream the host answers
	};

	// A program variant the host compiled: the program's defines (org::materials::ContributorProgram::defines: its file, namespace,
	// the host's program defines, and MATERIALS_CONTRIBUTOR_RECORD_WORDS for one that stores records) and its instance block
	// (32-bit words, padded to 16 bytes). The module adds its program host and the inline block.
	struct Variant {
		std::string name;
		std::vector<org::modules::PipelineShaderDefine> defines;
		std::vector<uint32_t> block;
		bool records = false; // the defines carry MATERIALS_CONTRIBUTOR_RECORD_WORDS
	};

	// What the host switches at run time, and what the pass counts. Process-wide.
	struct Runtime {
		std::atomic<int> variant{ -1 }; // an index into Options::variants; -1: off (the pass dispatches nothing)
		std::atomic<uint64_t> frames{ 0 };       // frames the pass prepared
		std::atomic<uint64_t> drawnFrames{ 0 };  // of those, frames it dispatched
		std::atomic<uint64_t> revision{ 0 };     // bumped by SetSpheres
		void SetSpheres(std::vector<Sphere> spheres);
		std::vector<Sphere> Spheres() const;

	  private:
		mutable std::mutex m_mutex;
		std::vector<Sphere> m_spheres;
	};
	Runtime& GetRuntime();

	struct Options {
		// Required: the host's module services (pipelines, shader interfaces).
		org::modules::IModuleHost* host = nullptr;
		// The folder the host staged the shaders in, registered as kShaderPrefix. Empty: the host registered the root itself.
		std::filesystem::path shaderDirectory;
		// Where the pass goes: after the frame's material evaluation (its classification reset the record cursor), before
		// anything reads the surface or the depth.
		org::ExternalInsertPoint where = org::ExternalInsertPoint::End();
		std::vector<Variant> variants;
	};

	// The pass. Throws std::invalid_argument without a host or its pipeline and shader interface services.
	std::unique_ptr<org::IRenderGraphExtension> MakeExtension(Options options);

	// The pipeline the pass declares for a variant, with the defines of the host's interfaces as registered now, so a host's
	// offline compile builds the shader the pass will ask for.
	org::modules::ComputePipelineDesc VariantPipelineDesc(const Variant& variant, const org::modules::IShaderInterfaceService& interfaces);

} // namespace example_contributor
