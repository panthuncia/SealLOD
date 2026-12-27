#pragma once

#include <memory>
#include <string>

#include <BasicRenderer/Extensions/ShaderBuffers.h>

class TextureAsset;
namespace org { class BufferView; }
class EnvironmentManager;
struct EnvironmentLife;
namespace org { class PixelBuffer; }

// Made by EnvironmentManager::CreateEnvironment and destroyed on the render thread, which takes it out of its manager.
class Environment {
public:
    Environment(EnvironmentManager* manager, std::wstring name = L"") : m_currentManager(manager), m_name(name) {
    }
    ~Environment();
    Environment(const Environment&) = delete;
    Environment& operator=(const Environment&) = delete;

    std::shared_ptr<TextureAsset>& GetEnvironmentCubemap() {
        return m_environmentCubemap;
    }

    std::shared_ptr<org::PixelBuffer> GetEnvironmentPrefilteredCubemap() const;

    org::BufferView* GetEnvironmentBufferView() const {
        return m_environmentBufferView.get();
    }

    std::shared_ptr<TextureAsset>& GetHDRITexture() {
        return m_hdriTexture;
    }

    void SetHDRI(std::shared_ptr<TextureAsset> hdriTexture);

    unsigned int GetEnvironmentIndex() const;

    unsigned int GetReflectionCubemapResolution() const {
        return reflectionCubemapResolution;
    }

    const std::wstring& GetName() {
        return m_name;
    }

private:
    EnvironmentInfo m_environmentInfo = {};
    EnvironmentManager* m_currentManager;
    std::wstring m_name;
    std::shared_ptr<TextureAsset> m_hdriTexture;
    std::shared_ptr<TextureAsset> m_environmentCubemap;
    std::shared_ptr<org::PixelBuffer> m_blankCubemap; // what its entry names until its source has loaded
    std::shared_ptr<TextureAsset> m_environmentPrefilteredCubemap;
    std::shared_ptr<org::BufferView> m_environmentBufferView;
    // What the manager's asynchronous work holds instead of this object.
    std::shared_ptr<EnvironmentLife> m_life;

    unsigned int reflectionCubemapResolution = 512;

    void SetEnvironmentCubemap(std::shared_ptr<TextureAsset> texture);

    void SetEnvironmentPrefilteredCubemap(std::shared_ptr<TextureAsset> texture);

    void SetEnvironmentBufferView(std::shared_ptr<org::BufferView> bufferView) {
        m_environmentBufferView = bufferView;
    }

    void SetReflectionCubemapResolution(unsigned int resolution);

    friend class EnvironmentManager;
};
