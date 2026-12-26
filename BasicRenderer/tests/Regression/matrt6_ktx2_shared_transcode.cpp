// Review 6, matrt-F8: one Basis Universal KTX2 image used as a colour and as data (glTF: a sheen's colour in rgb and its roughness in alpha;
// GlTFLoader keeps one provider per image). Property: a texture that was read keeps the colour space its request asked for, whatever
// another request of the same image asks for later. The expected formats are the requests' own preferSRGB (ReadProvidedTextureMips:
// "its format as the request samples it"). No device.
#include <BasicRenderer/Assets/TexturePipeline.h>

#include "Assets/Textures/Pipeline/TexturePipelineStages.h"

#include <ktx.h>
#include <rhi.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <memory>
#include <vector>

namespace {

using Bytes = std::shared_ptr<const std::vector<std::uint8_t>>;

// A 16x16 sRGB RGBA8 image, as UASTC when basis is set, else as it is.
Bytes WriteKtx2(bool basis) {
    ktxTextureCreateInfo info{};
    info.vkFormat = 43; // VK_FORMAT_R8G8B8A8_SRGB
    info.baseWidth = info.baseHeight = 16;
    info.baseDepth = 1;
    info.numDimensions = 2;
    info.numLevels = info.numLayers = info.numFaces = 1;
    ktxTexture2* texture = nullptr;
    if (ktxTexture2_Create(&info, KTX_TEXTURE_CREATE_ALLOC_STORAGE, &texture) != KTX_SUCCESS) return nullptr;
    std::vector<std::uint8_t> texels(16u * 16u * 4u, 128u);
    bool ok = ktxTexture_SetImageFromMemory(ktxTexture(texture), 0, 0, 0, texels.data(), texels.size()) == KTX_SUCCESS;
    if (ok && basis) {
        ktxBasisParams params{};
        params.structSize = sizeof(params);
        params.uastc = KTX_TRUE;
        params.threadCount = 1;
        ok = ktxTexture2_CompressBasisEx(texture, &params) == KTX_SUCCESS;
    }
    ktx_uint8_t* written = nullptr;
    ktx_size_t size = 0;
    ok = ok && ktxTexture_WriteToMemory(ktxTexture(texture), &written, &size) == KTX_SUCCESS;
    ktxTexture_Destroy(ktxTexture(texture));
    if (!ok || !written) return nullptr;
    auto file = std::make_shared<const std::vector<std::uint8_t>>(written, written + size);
    std::free(written);
    return file;
}

// The colour read's format, before and after the same image is read as data.
struct Formats {
    rhi::Format first = rhi::Format::Unknown;
    rhi::Format after = rhi::Format::Unknown;
    rhi::Format data = rhi::Format::Unknown;
};

Formats ReadBoth(const Bytes& file) {
    br::textures::TextureRequest color;
    color.source.identity = "matrt_shared";
    color.source.data = br::textures::ProvidedTextureSource{
        br::textures::MakeKtx2TextureMipProvider(br::textures::MakeMemoryTextureByteSource(file), "matrt_shared") };
    color.preferSRGB = true;
    br::textures::TextureRequest data = color; // the importer copies the image's source, and so its provider
    data.preferSRGB = false;
    Formats formats;
    const auto colorMips = br::textures::ReadProvidedTextureMips(color, 0);
    formats.first = colorMips->desc.format;
    const auto dataMips = br::textures::ReadProvidedTextureMips(data, 0);
    formats.after = colorMips->desc.format;
    formats.data = dataMips->desc.format;
    return formats;
}

} // namespace

int main() {
    try {
        const Bytes plain = WriteKtx2(false), basis = WriteKtx2(true);
        if (!plain || !basis) {
            std::printf("CONTROL broken: libktx wrote no fixture\n");
            return 2;
        }
        const Formats stored = ReadBoth(plain);
        const Formats transcoded = ReadBoth(basis);
        if (stored.first != rhi::Format::R8G8B8A8_UNorm_sRGB || stored.after != stored.first || stored.data != rhi::Format::R8G8B8A8_UNorm ||
            transcoded.first != rhi::Format::BC7_UNorm_sRGB || transcoded.data != rhi::Format::BC7_UNorm) {
            std::printf("CONTROL broken: an uncompressed image read twice, and each read's own format\n");
            return 2;
        }
        std::printf("CONTROL ok\n");
        if (transcoded.after != transcoded.first) {
            std::printf("BUG matrt-F8: expected the colour texture to stay sRGB (format %u), got format %u after the data read\n",
                static_cast<unsigned>(transcoded.first), static_cast<unsigned>(transcoded.after));
            return 1;
        }
        return 0;
    } catch (const std::exception& error) {
        std::printf("CONTROL broken: %s\n", error.what());
        return 2;
    }
}
