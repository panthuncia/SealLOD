#pragma once

// The materials module: the slab material language (SlabCore: graph, compiler, kinds, reference, storage encoding, tables),
// its closure and surface HLSL, and, as BasicRenderer's material system moves in (docs/material/Materials_Module_Plan.md in
// BasicRenderer), the program model, surface production and kind registration.
//
// The host owns the material input description, publication of the material rows, texture streaming, geometry and the
// lighting passes; the module owns what a material *is* once lowered and how its closures are stored and lit.

#include <cstdint>
#include <span>
#include <string>
#include <string_view>

namespace materials {

// The prefix the module's shaders are named and included under: its shader root (the staged shaders/ folder).
inline constexpr std::string_view kShaderPrefix = "MaterialsShaders/";
// The prefix of the host's implementations of the module's HLSL interfaces: the module's shaders include them under it, and
// the host registers it for the folder its implementations are in.
inline constexpr std::string_view kHostShaderPrefix = "MaterialsHost/";
// The program host (materialProgram.hlsli): the shader interface a host registers for the HLSL its shaders that run compiled
// programs include (ShaderInterface::include, named to the program by MATERIALS_PROGRAM_HOST_FILE in its defines) and the
// resources that HLSL reads. Every pass that runs programs through the host declares it.
inline constexpr std::string_view kProgramHostInterface = "materials.program.host";
// The scan prefix of the module's resource names (a host registers it with its descriptor-index patching).
inline constexpr std::string_view kResourcePrefix = "Materials::";

// The names the module's shaders read by (ResourceDescriptorIndex(Materials::Slab::GgxAlbedo)).
namespace res {
    namespace Slab {
        // The lookup tables (LookupTables()): directional albedos and moments the closures read. Persistent, read-only.
        inline constexpr std::string_view GgxAlbedo = "Materials::Slab::GgxAlbedo";             // R32G32B32A32_Float: a, b, F82 c, 0
        inline constexpr std::string_view FonAlbedo = "Materials::Slab::FonAlbedo";             // R32_Float
        inline constexpr std::string_view SpecularMoments = "Materials::Slab::SpecularMoments"; // R32G32_Float
        inline constexpr std::string_view FuzzTable = "Materials::Slab::FuzzTable";             // R32G32B32A32_Float
        // OP10.9: the rough dielectric's albedos (E_R, E_T): mu across, [side][ior][roughness] down (SlabCore DielectricTableTexels).
        // D139: then the thin medium's (R, T) blocks, in the same 32-wide rows (SlabCore SlabThinMedium.h ThinMediumTexels).
        inline constexpr std::string_view DielectricAlbedo = "Materials::Slab::DielectricAlbedo"; // R32G32_Float
    } // namespace Slab
} // namespace res

// Material classification and evaluation's buffers (MaterialEvaluation.h, materialClassification.hlsli), which the host creates
// and registers under these names.
namespace evaluation {
    // All uint structured buffers but PixelList and Commands. BlockSums and ScannedBlockSums hold two entries per scan block
    // (the pixel counts' sums, then the record words').
    namespace res {
        inline constexpr std::string_view PixelCounts = "Materials::Evaluation::PixelCounts";          // per bin
        inline constexpr std::string_view WriteCursors = "Materials::Evaluation::WriteCursors";        // per bin
        inline constexpr std::string_view Offsets = "Materials::Evaluation::Offsets";                  // per bin
        inline constexpr std::string_view BlockSums = "Materials::Evaluation::BlockSums";              // two per scan block
        inline constexpr std::string_view ScannedBlockSums = "Materials::Evaluation::ScannedBlockSums"; // two per scan block
        inline constexpr std::string_view TotalPixelCount = "Materials::Evaluation::TotalPixelCount";  // one
        inline constexpr std::string_view PixelList = "Materials::Evaluation::PixelList";              // kPixelRefStride per pixel
        inline constexpr std::string_view Commands = "Materials::Evaluation::Commands";                // kCommandStride per bin
        // Compiled program bins (Materials_Program_Bins.md): a bin's record words (0: the bin allocates per wave, or stores no
        // record), host-written; its record base, the exclusive scan of its records' words (BlockScan, BlockOffsets).
        inline constexpr std::string_view BinRecordWords = "Materials::Evaluation::BinRecordWords";    // per bin
        inline constexpr std::string_view RecordBases = "Materials::Evaluation::RecordBases";          // per bin
        // The compose lists (OP7.6, MaterialEvaluation.h Stage::Compose; include/composeList.hlsli): the pixels to compose, one packed
        // pixel (x | y << 16) each, kComposeLists regions of one per pixel of the extent; the command over the field region
        // (appended by the classification); the command over the form region (appended by the Field compose's tree pass). Frame
        // buffers per classification (MaterialsModule.cpp).
        inline constexpr std::string_view ComposeList = "Materials::Evaluation::ComposeList";
        inline constexpr std::string_view ComposeCommands = "Materials::Evaluation::ComposeCommands";         // kCommandStride
        inline constexpr std::string_view ComposeFormCommands = "Materials::Evaluation::ComposeFormCommands"; // kCommandStride
    } // namespace res
    // The slot a res name is read by in the module's shaders, whichever classification a pass serves: "Materials::Slot::Evaluation::
    // <leaf>". No slot is an export: each evaluation::Pass declares its own classification's export of the buffer
    // (ClassificationExportName, MaterialsModule.h; BinRecordWords is the program storage's, one for every classification) and maps
    // it to the slot (org::PassBuilder::NameUse), as it does a surface plane (surface::SlotName).
    inline constexpr std::string_view kSlotPrefix = "Materials::Slot::";
    inline std::string SlotName(std::string_view resName) {
        return std::string(kSlotPrefix).append(resName.starts_with(kResourcePrefix) ? resName.substr(kResourcePrefix.size()) : resName);
    }
} // namespace evaluation

// One lookup table the closures sample: a 2D texture the host creates always resident from these texels and registers under
// `name` before any pass that reads the tables (the host's uploads stay the host's; the module says what to upload).
enum class TableFormat : uint32_t { R32_Float, R32G32_Float, R32G32B32A32_Float };
struct LookupTable {
    std::string_view name;      // res::Slab::*
    std::string_view debugName;
    uint32_t width = 0;
    uint32_t height = 0;
    TableFormat format = TableFormat::R32_Float;
    uint32_t channels = 1;
    std::span<const float> texels; // width * height * channels floats, row-major; static storage
};

// The five closure tables (GgxAlbedo, FonAlbedo, SpecularMoments, FuzzTable, DielectricAlbedo), from SlabCore's baked tables.
std::span<const LookupTable> LookupTables();

} // namespace materials
