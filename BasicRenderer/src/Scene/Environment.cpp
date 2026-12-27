#include <BasicRenderer/Scene/Environment.h>

#include <DirectXMath.h>

#include "Lighting/Environment/EnvironmentManager.h"
#include "BasicRenderer/Assets/Texture.h"
#include "Resources/PixelBuffer.h"

Environment::~Environment() {
	if (m_life && *m_life->managerAlive) m_currentManager->RemoveEnvironment(*this);
}

void Environment::SetHDRI(std::shared_ptr<TextureAsset> hdriTexture) {
	m_hdriTexture = hdriTexture;
}

unsigned int Environment::GetEnvironmentIndex() const {
	return static_cast<uint32_t>(m_environmentBufferView->GetOffset()/sizeof(EnvironmentInfo));
}

void Environment::SetEnvironmentCubemap(std::shared_ptr<TextureAsset> texture) {
	if (m_environmentCubemap) m_currentManager->m_replacedCubemaps.push_back(std::move(m_environmentCubemap));
	m_environmentCubemap = texture;
	auto image = texture->ImagePtr();
	m_environmentInfo.cubeMapDescriptorIndex = image->GetSRVInfo(0).slot.index;
	m_currentManager->UpdateEnvironmentView(*this);
}

void Environment::SetEnvironmentPrefilteredCubemap(std::shared_ptr<TextureAsset> texture) {
	if (m_environmentPrefilteredCubemap) m_currentManager->m_replacedCubemaps.push_back(std::move(m_environmentPrefilteredCubemap));
	m_environmentPrefilteredCubemap = texture;
	auto image = texture->ImagePtr();
	m_environmentInfo.prefilteredCubemapDescriptorIndex = image->GetSRVInfo(0).slot.index;
	m_currentManager->UpdateEnvironmentView(*this);
}

void Environment::SetReflectionCubemapResolution(unsigned int resolution) {
	reflectionCubemapResolution = resolution;
}

std::shared_ptr<org::PixelBuffer> Environment::GetEnvironmentPrefilteredCubemap() const {
	return m_environmentPrefilteredCubemap->ImagePtr();
}
