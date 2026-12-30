#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <vector>

// Named geometry streams per mesh (Materials_Overhaul_Plan.md §11.4 Q2 (c), OP8.3). A mesh's named attribute sets (CLod's
// UV sets beyond TEXCOORD_n, e.g. a glTF "_example.mask" attribute) are what a program's geometry streams read. The host keeps,
// per mesh template row (the draw record's meshTemplateIndex), the names of the sets its mesh holds and their set indices; the
// program table publishes them as Builtin::MaterialPrograms::MeshStreams, and materials_program_host.hlsli answers a stream
// read from it (MaterialsProgramMeshStream): the set's value, or false (the declaration's default) where the mesh has none.
// Materials never learns which mesh or geometry a stream came from.
//
// The table, as uint words: word 0 the row count R; word 1 + t (t < R) 0 for a row with no listed sets, else the offset of its
// list; a list is [count, (name id, set index) * count], the id SlabCore's HlslInputId of the set's name. The table holds only
// names some bound program reads as a stream (SetBrMaterialRowStreams), so content whose programs read none (every TEXCOORD_n,
// "st" or UVn set included) keeps an empty table and never re-posts it as meshes stream in.
//
// The missing-stream report: a material row bound to a program reading a stream, drawn by a mesh without that set, is reported
// once per (material row, mesh) pair (a warning naming the streams, whose defaults apply) and counted (BrMeshStreamsMissingPairs).
namespace br::render {

	// Records a mesh template row (MeshManager, when a row is registered; a reused row replaces the old one): its mesh's set
	// names in set order, the material rows it draws and the mesh's id (Mesh::GetGlobalID) for the report.
	void SetBrMeshStreams(uint32_t meshTemplateIndex, std::span<const std::string> setNames, std::span<const uint32_t> materialRows, uint64_t meshId);
	void RemoveBrMeshStreams(uint32_t meshTemplateIndex);
	// Records the streams a material row's bound program reads (GeneratedProgram::streams; empty when it reads none).
	void SetBrMaterialRowStreams(uint32_t materialRow, std::span<const std::string> streams);
	// The table's revision: it advances when the words would change.
	uint64_t BrMeshStreamsRevision();
	// The table's words (above), at least one word.
	std::vector<uint32_t> BrMeshStreamWords();
	// The (material row, mesh) pairs reported for a missing stream so far.
	uint64_t BrMeshStreamsMissingPairs();
	// Whether a set name is a named attribute set (not TEXCOORD_n, UVn or uvn): only those are streams of the mesh's.
	bool BrIsNamedAttributeSet(const std::string& name);

} // namespace br::render
