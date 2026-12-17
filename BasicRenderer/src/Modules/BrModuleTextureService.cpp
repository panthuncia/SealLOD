#include "Modules/BrModuleTextureService.h"
#include <BasicRenderer/Modules/BrModuleHost.h>

#include <atomic>
#include <cstring>
#include <memory>
#include <stdexcept>
#include <vector>

#include <ORGModuleServices/Modules/TextureService.h>

#include "Assets/Textures/TextureFactory.h"
#include "Render/MemoryIntrospectionAPI.h"
#include "Resources/PixelBuffer.h"

namespace br {

namespace {

std::atomic<const TextureFactory*> g_factory{nullptr};

// Always-resident textures with their contents (CreateAlwaysResidentPixelBuffer): uploaded by the factory's upload service.
class BrModuleTextureService final : public org::modules::ITextureService {
public:
	std::shared_ptr<org::Resource> CreateResidentTexture(const org::modules::ResidentTextureDesc& desc) override {
		const auto* factory = g_factory.load(std::memory_order_acquire);
		if (!factory) throw std::runtime_error("Module texture service: the renderer has no texture factory");
		const uint64_t rowPitch = static_cast<uint64_t>(desc.width) * desc.bytesPerTexel;
		if (desc.width == 0 || desc.height == 0 || desc.texels.size() != rowPitch * desc.height)
			throw std::invalid_argument("Module texture service: '" + desc.name + "' has no extent or the wrong number of texel bytes");
		org::TextureDescription texture{};
		texture.contentLifetime = rhi::ContentLifetime::Persistent;
		texture.channels = static_cast<uint16_t>(desc.channels);
		texture.format = desc.format;
		texture.hasSRV = true;
		texture.srvFormat = desc.format;
		org::ImageDimensions dims{};
		dims.width = desc.width;
		dims.height = desc.height;
		dims.rowPitch = rowPitch;
		dims.slicePitch = rowPitch * desc.height;
		texture.imageDimensions.push_back(dims);
		auto bytes = std::make_shared<std::vector<uint8_t>>(desc.texels.size());
		std::memcpy(bytes->data(), desc.texels.data(), bytes->size());
		TextureFactory::TextureInitialData initialData;
		initialData.subresources.push_back(std::move(bytes));
		auto made = factory->CreateAlwaysResidentPixelBuffer(texture, std::move(initialData), desc.name);
		if (!desc.usageHint.empty()) org::memory::SetResourceUsageHint(*made, desc.usageHint);
		return made;
	}
};

BrModuleTextureService& Service() {
	static BrModuleTextureService service;
	return service;
}

} // namespace

void SetModuleTextureFactory(const TextureFactory* factory) {
	g_factory.store(factory, std::memory_order_release);
}

org::modules::ITextureService* GetModuleTextureService() {
	return g_factory.load(std::memory_order_acquire) ? &Service() : nullptr;
}

} // namespace br
