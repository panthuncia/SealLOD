#include <BasicRenderer/Renderer.h>
#include <BasicRenderer/Extensions/ShaderBuffers.h>
#include <BasicRenderer/Streaming/TaskScheduler.h>
#include <BasicTelemetry/Tracy.h>
#include "Scene/ECS/RendererECSManager.h"
#include "Scene/Objects/ObjectManager.h"
#include "Scene/Views/CameraHistory.h"
#include "Scene/Views/ViewManager.h"
#include "Lighting/Lights/LightManager.h"
#include "Runtime/Settings/SettingsManager.h"
#include "BasicRenderer/Streaming/TaskScheduler.h"
#include "PostProcessing/Upscaling/UpscalingManager.h"
#include "Utilities/MathUtils.h"
#include "Utilities/Utilities.h"
#include "BasicRenderer/Scene/RendererComponents.h"

#include <cstring>
#include <utility>

void Renderer::RunRenderResourceSyncStage() {
    BT_ZONE_SCOPE("Renderer::Update::RenderResourceSync");

    auto& world = RendererECSManager::GetInstance().GetWorld();

    if (!m_renderSyncQueriesBuilt) {
        BT_ZONE_SCOPE("Renderer::Update::RenderResourceSync::BuildQueries");
        m_renderSyncObjectQuery = world.query_builder<Components::Matrix, Components::RenderableObject, Components::ObjectDrawInfo, Components::MeshInstances>()
            .with<Components::Active>()
            .with<Components::RenderTransformUpdated>()
            .build();
        m_renderSyncCameraQuery = world.query_builder<Components::Matrix, Components::Camera, Components::RenderViewRef>()
            .with<Components::Active>()
            .build();
        m_renderSyncLightQuery = world.query_builder<Components::Matrix, Components::Light>()
            .with<Components::Active>()
            .build();
        m_renderTransformUpdatedCleanupQuery = world.query_builder<>()
            .with<Components::RenderTransformUpdated>()
            .build();
        m_renderSyncQueriesBuilt = true;
    }

    // Collect object entity data for parallel processing
    struct ObjectSyncItem {
        Components::Matrix* worldMatrix;
        Components::RenderableObject* object;
        Components::ObjectDrawInfo* drawInfo;
        Components::MeshInstances* meshInstances;
        const Components::InstanceTransforms* instanceTransforms;
        bool skipShadowPass;
        bool changed = false; // its rows differ from the ones written last
    };
    std::vector<ObjectSyncItem> objectItems;
    {
        BT_ZONE_SCOPE("Renderer::Update::RenderResourceSync::CollectObjectsAndMaterials");
        m_renderSyncObjectQuery.run([&](flecs::iter& it) {
            while (it.next()) {
                auto matrices = it.field<Components::Matrix>(0);
                auto objects = it.field<Components::RenderableObject>(1);
                auto drawInfos = it.field<Components::ObjectDrawInfo>(2);
                auto meshInstances = it.field<Components::MeshInstances>(3);
                for (auto i : it) {
                    objectItems.push_back({
                        &matrices[i],
                        &objects[i],
                        &drawInfos[i],
                        &meshInstances[i],
                        it.entity(i).try_get<Components::InstanceTransforms>(),
                        it.entity(i).has<Components::SkipShadowPass>()
                    });
                }
            }
        });
    }

    if (auto* terrainService = m_sceneIngestionServices.sceneAssetRequests) {
        BT_ZONE_SCOPE("Renderer::Update::RenderResourceSync::ProcessPendingTerrainUpdates");
        terrainService->ProcessPendingTerrainUpdates();
    }

    auto* objectManager = m_pObjectManager.get();
    std::vector<std::pair<size_t, size_t>> perObjectDirtyRanges;
    std::vector<std::pair<size_t, size_t>> perInstanceTransformDirtyRanges;
    std::vector<std::pair<size_t, size_t>> normalMatrixDirtyRanges;
    perObjectDirtyRanges.reserve(objectItems.size());
    perInstanceTransformDirtyRanges.reserve(objectItems.size());
    normalMatrixDirtyRanges.reserve(objectItems.size());

    const auto collectDirtyRanges = [&](bool changedOnly) {
        BT_ZONE_SCOPE("Renderer::Update::RenderResourceSync::ScanObjectDirtyRanges");
        perObjectDirtyRanges.clear();
        perInstanceTransformDirtyRanges.clear();
        normalMatrixDirtyRanges.clear();
        const auto appendRanges = [](std::vector<std::pair<size_t, size_t>>& ranges, const std::vector<std::shared_ptr<org::BufferView>>& views, size_t stride) {
            for (const auto& view : views) {
                if (!view) {
                    continue;
                }
                const size_t begin = view->GetOffset();
                ranges.emplace_back(begin, begin + stride);
            }
        };
        for (const auto& item : objectItems) {
            if (changedOnly && !item.changed) continue;
            if (!item.drawInfo->perObjectCBViews.empty()) {
                appendRanges(perObjectDirtyRanges, item.drawInfo->perObjectCBViews, sizeof(PerObjectCB));
            } else if (item.drawInfo->perObjectCBView) {
                const size_t perObjectBegin = item.drawInfo->perObjectCBView->GetOffset();
                perObjectDirtyRanges.emplace_back(perObjectBegin, perObjectBegin + sizeof(PerObjectCB));
            }
            appendRanges(perInstanceTransformDirtyRanges, item.drawInfo->perInstanceTransformViews, sizeof(PerInstanceTransformCB));
            if (!item.drawInfo->normalMatrixViews.empty()) {
                appendRanges(normalMatrixDirtyRanges, item.drawInfo->normalMatrixViews, sizeof(DirectX::XMFLOAT4X4));
            } else if (item.drawInfo->normalMatrixView) {
                const size_t normalMatrixBegin = item.drawInfo->normalMatrixView->GetOffset();
                normalMatrixDirtyRanges.emplace_back(normalMatrixBegin, normalMatrixBegin + sizeof(DirectX::XMFLOAT4X4));
            }
        }
    };
    collectDirtyRanges(false);

    // Pre-size scratch buffers single-threaded so the parallel loop can
    // memcpy into non-overlapping regions without any synchronization.
    // Sized to cover every row written below: new objects' rows can lie past the buffers' current backing.
    const auto rangesEnd = [](const std::vector<std::pair<size_t, size_t>>& ranges) {
        size_t end = 0;
        for (const auto& range : ranges) end = (std::max)(end, range.second);
        return end;
    };
    auto perObjectHandle = objectManager->BeginPerObjectBulkWrite(rangesEnd(perObjectDirtyRanges));
    auto perInstanceTransformHandle = objectManager->BeginPerInstanceTransformBulkWrite(rangesEnd(perInstanceTransformDirtyRanges));
    auto normalMatrixHandle = objectManager->BeginNormalMatrixBulkWrite(rangesEnd(normalMatrixDirtyRanges));

    // The last sync's transforms become the previous ones only when its frame was drawn. After a frame that was given up, an object's
    // previous transform is still the one before: the last on the screen.
    const bool lastSyncDrawn = std::exchange(m_syncedTransformsDrawn, false);
    {
        BT_ZONE_SCOPE("Renderer::Update::RenderResourceSync::ObjectSync");
        TaskSchedulerManager::GetInstance().ParallelFor("ObjectSync", objectItems.size(),
            [&objectItems, &perObjectHandle, &perInstanceTransformHandle, &normalMatrixHandle, lastSyncDrawn](size_t idx) {
                auto& item = objectItems[idx];
                auto* worldMatrix = item.worldMatrix;
                auto* object = item.object;
                auto* drawInfo = item.drawInfo;
                const unsigned int shadowFlag = item.skipShadowPass ? OBJECT_FLAG_SKIP_SHADOW_PASS : 0u;
                const auto computeNormalMatrix = [](const XMMATRIX& modelMatrix) {
                    const XMMATRIX upperLeft3x3 = XMMatrixSet(
                        XMVectorGetX(modelMatrix.r[0]), XMVectorGetY(modelMatrix.r[0]), XMVectorGetZ(modelMatrix.r[0]), 0.0f,
                        XMVectorGetX(modelMatrix.r[1]), XMVectorGetY(modelMatrix.r[1]), XMVectorGetZ(modelMatrix.r[1]), 0.0f,
                        XMVectorGetX(modelMatrix.r[2]), XMVectorGetY(modelMatrix.r[2]), XMVectorGetZ(modelMatrix.r[2]), 0.0f,
                        0.0f, 0.0f, 0.0f, 1.0f);
                    DirectX::XMFLOAT4X4 stored{};
                    XMStoreFloat4x4(&stored, XMMatrixTranspose(XMMatrixInverse(nullptr, upperLeft3x3)));
                    return stored;
                };
                // A new object's first sync, and a tagged object that did not move, write what the row holds already.
                const auto store = [&item](uint8_t* row, const void* data, size_t size) {
                    if (std::memcmp(row, data, size) == 0) return;
                    std::memcpy(row, data, size);
                    item.changed = true;
                };
                const auto writeRow = [&](size_t rowIndex, PerObjectCB perObject) {
                    const auto perObjectView = rowIndex < drawInfo->perObjectCBViews.size()
                        ? drawInfo->perObjectCBViews[rowIndex]
                        : drawInfo->perObjectCBView;
                    const auto instanceTransformView = rowIndex < drawInfo->perInstanceTransformViews.size()
                        ? drawInfo->perInstanceTransformViews[rowIndex]
                        : nullptr;
                    const auto normalMatrixView = rowIndex < drawInfo->normalMatrixViews.size()
                        ? drawInfo->normalMatrixViews[rowIndex]
                        : drawInfo->normalMatrixView;

                    if (normalMatrixView) {
                        perObject.normalMatrixBufferIndex = static_cast<uint32_t>(normalMatrixView->GetOffset() / sizeof(DirectX::XMFLOAT4X4));
                    }

                    if (perObjectView) {
                        const size_t offset = perObjectView->GetOffset();
                        store(perObjectHandle.data + offset, &perObject, sizeof(PerObjectCB));
                    }
                    if (instanceTransformView) {
                        const size_t offset = instanceTransformView->GetOffset();
                        store(perInstanceTransformHandle.data + offset, &perObject, sizeof(PerInstanceTransformCB));
                    }
                    if (normalMatrixView) {
                        const size_t offset = normalMatrixView->GetOffset();
                        const auto storedNormal = computeNormalMatrix(perObject.modelMatrix);
                        store(normalMatrixHandle.data + offset, &storedNormal, sizeof(DirectX::XMFLOAT4X4));
                    }
                };

                const bool hasInstanceTransforms = item.instanceTransforms && !item.instanceTransforms->transforms.empty();
                if (hasInstanceTransforms) {
                    const size_t rowCount = std::min({
                        item.instanceTransforms->transforms.size(),
                        drawInfo->perObjectCBViews.size(),
                        drawInfo->perInstanceTransformViews.size(),
                        drawInfo->normalMatrixViews.size()
                    });
                    XMMATRIX previousFirstTransform = item.instanceTransforms->transforms.front().matrix;
                    for (size_t rowIndex = 0; rowIndex < rowCount; ++rowIndex) {
                        const auto& instanceTransform = item.instanceTransforms->transforms[rowIndex];
                        auto perObject = object->perObjectCB;
                        perObject.modelMatrix = instanceTransform.matrix;
                        perObject.prevModelMatrix = instanceTransform.matrix;
                        const auto& instanceTransformView = drawInfo->perInstanceTransformViews[rowIndex];
                        if (instanceTransformView && perInstanceTransformHandle.data) {
                            const size_t offset = instanceTransformView->GetOffset();
                            if (offset <= perInstanceTransformHandle.capacity &&
                                sizeof(PerInstanceTransformCB) <= perInstanceTransformHandle.capacity - offset) {
                                // The CPU shadow still contains the last uploaded row
                                // until writeRow replaces it below.
                                PerInstanceTransformCB previousRow{};
                                std::memcpy(
                                    &previousRow,
                                    perInstanceTransformHandle.data + offset,
                                    sizeof(previousRow));
                                perObject.prevModelMatrix = lastSyncDrawn ? previousRow.modelMatrix : previousRow.prevModelMatrix;
                            }
                        }
                        if (rowIndex == 0) {
                            previousFirstTransform = perObject.prevModelMatrix;
                        }
                        perObject.modelInverseMatrix = XMMatrixInverse(nullptr, instanceTransform.matrix);
                        const XMVECTOR det = XMMatrixDeterminant(instanceTransform.matrix);
                        perObject.objectFlags = shadowFlag | ((XMVectorGetX(det) < 0.0f) ? OBJECT_FLAG_REVERSE_WINDING : 0u);
                        writeRow(rowIndex, perObject);
                    }
                    if (!item.instanceTransforms->transforms.empty()) {
                        object->perObjectCB.modelMatrix = item.instanceTransforms->transforms.front().matrix;
                        object->perObjectCB.prevModelMatrix = previousFirstTransform;
                        object->perObjectCB.modelInverseMatrix = XMMatrixInverse(nullptr, object->perObjectCB.modelMatrix);
                    }
                } else {
                    if (lastSyncDrawn) object->perObjectCB.prevModelMatrix = object->perObjectCB.modelMatrix;
                    object->perObjectCB.modelMatrix = worldMatrix->matrix;
                    object->perObjectCB.modelInverseMatrix = XMMatrixInverse(nullptr, worldMatrix->matrix);
                    const XMVECTOR det = XMMatrixDeterminant(worldMatrix->matrix);
                    object->perObjectCB.objectFlags = shadowFlag | ((XMVectorGetX(det) < 0.0f) ? OBJECT_FLAG_REVERSE_WINDING : 0u);
                    writeRow(0, object->perObjectCB);
                }
            });
    }

    // Register dirty ranges single-threaded.
    // Upload only the range actually written this frame. Uploading the entire
    // grown backing every frame scales badly
    {
        BT_ZONE_SCOPE("Renderer::Update::RenderResourceSync::CommitObjectBulkWrites");
        collectDirtyRanges(true);
        const auto commitRanges = [](auto& ranges, auto&& commit) {
            if (ranges.empty()) {
                return;
            }
            std::sort(ranges.begin(), ranges.end(), [](const auto& lhs, const auto& rhs) {
                return lhs.first < rhs.first;
            });

            size_t begin = ranges.front().first;
            size_t end = ranges.front().second;
            for (size_t i = 1; i < ranges.size(); ++i) {
                const auto [nextBegin, nextEnd] = ranges[i];
                if (nextBegin <= end) {
                    end = std::max(end, nextEnd);
                    continue;
                }
                commit(begin, end - begin);
                begin = nextBegin;
                end = nextEnd;
            }
            commit(begin, end - begin);
        };

        {
            BT_ZONE_SCOPE("Renderer::Update::RenderResourceSync::CommitPerObjectRanges");
            commitRanges(perObjectDirtyRanges, [objectManager](size_t offset, size_t size) {
                objectManager->EndPerObjectBulkWrite(offset, size);
            });
            objectManager->NoteMovedRows(br::render::kObjectPerObjectVariant, perObjectHandle, perObjectDirtyRanges);
        }
        {
            BT_ZONE_SCOPE("Renderer::Update::RenderResourceSync::CommitPerInstanceTransformRanges");
            commitRanges(perInstanceTransformDirtyRanges, [objectManager](size_t offset, size_t size) {
                objectManager->EndPerInstanceTransformBulkWrite(offset, size);
            });
            objectManager->NoteMovedRows(br::render::kObjectInstanceTransformVariant, perInstanceTransformHandle, perInstanceTransformDirtyRanges);
        }
        {
            BT_ZONE_SCOPE("Renderer::Update::RenderResourceSync::CommitNormalMatrixRanges");
            commitRanges(normalMatrixDirtyRanges, [objectManager](size_t offset, size_t size) {
                objectManager->EndNormalMatrixBulkWrite(offset, size);
            });
            objectManager->NoteMovedRows(br::render::kObjectNormalMatrixVariant, normalMatrixHandle, normalMatrixDirtyRanges);
        }
    }

    {
        BT_ZONE_SCOPE("Renderer::Update::RenderResourceSync::CameraSync");
        // An accumulating path tracer places its samples in the pixel itself. The upscaler's jitter follows the global frame
        // number: taken out in the shader it still left its rounding in every camera ray, so two accumulations differed.
        const bool jitterPrimary = m_jitter && !GetPathTracingAccumulation().buffer;
        m_renderSyncCameraQuery.each([&](flecs::entity entity, Components::Matrix& worldMatrix, Components::Camera& camera, Components::RenderViewRef& renderView) {
            const auto* externalCamera = entity.try_get<Components::ExternalCameraMatrices>();
            const XMMATRIX cameraModel = externalCamera ? externalCamera->info.viewInverse : RemoveScalingFromMatrix(worldMatrix.matrix);
            const XMMATRIX view = externalCamera ? externalCamera->info.view : XMMatrixInverse(nullptr, cameraModel);
            const XMMATRIX unjitteredProjection = externalCamera ? externalCamera->info.unjitteredProjection : camera.info.unjitteredProjection;
            DirectX::XMMATRIX projection = unjitteredProjection;
            // What the upscaler is told must be the jitter this frame's projection has: none unless it is applied below.
            camera.jitterPixelSpace = {};
            camera.jitterNDC = {};
            if (externalCamera) {
                camera.info.clippingPlanes[0] = externalCamera->info.clippingPlanes[0];
                camera.info.clippingPlanes[1] = externalCamera->info.clippingPlanes[1];
                camera.info.clippingPlanes[2] = externalCamera->info.clippingPlanes[2];
                camera.info.clippingPlanes[3] = externalCamera->info.clippingPlanes[3];
                camera.info.clippingPlanes[4] = externalCamera->info.clippingPlanes[4];
                camera.info.clippingPlanes[5] = externalCamera->info.clippingPlanes[5];
                camera.info.fov = externalCamera->info.fov;
                camera.info.aspectRatio = externalCamera->info.aspectRatio;
                camera.info.zNear = externalCamera->info.zNear;
                camera.info.zFar = externalCamera->info.zFar;
            } else if (jitterPrimary && entity.has<Components::PrimaryCamera>()) {
                const auto jitterPixelSpace = UpscalingManager::GetInstance().GetJitter(m_totalFramesRendered);
                camera.jitterPixelSpace = jitterPixelSpace;
                // The attached graphs' render size (M5 step 4): the jitter is in their pixels.
                const auto renderRes = AttachedResolution().render;
                const DirectX::XMFLOAT2 jitterNDC = {
                    (2.0f * jitterPixelSpace.x / renderRes.x),
                    (-2.0f * jitterPixelSpace.y / renderRes.y)
                };
                camera.jitterNDC = jitterNDC;
                const auto jitterMatrix = DirectX::XMMatrixTranslation(jitterNDC.x, jitterNDC.y, 0.0f);
                projection = XMMatrixMultiply(projection, jitterMatrix);
            }

            br::render::AdvanceCameraHistory(camera, view, cameraModel, unjitteredProjection, projection);

            if (externalCamera) {
                camera.info.positionWorldSpace = externalCamera->info.positionWorldSpace;
            } else {
                const auto pos = GetGlobalPositionFromMatrix(worldMatrix.matrix);
                camera.info.positionWorldSpace = { pos.x, pos.y, pos.z, 1.0f };
            }

            m_pViewManager->UpdateCamera(renderView.viewID, camera.info);
        });
    }

    {
        BT_ZONE_SCOPE("Renderer::Update::RenderResourceSync::LightSync");
        m_pLightManager->NoteFrameGraph(m_frameBuildSerialAttached);
        m_renderSyncLightQuery.each([&](flecs::entity entity, Components::Matrix& worldMatrix, Components::Light& light) {
            LightManager::PlaceLight(light.lightInfo, worldMatrix.matrix);
            const auto* viewInfo = entity.try_get<Components::LightViewInfo>();
            if (!viewInfo || !viewInfo->lightBufferView) return;
            // Writes nothing for a light that did not change.
            m_pLightManager->UpdateLightBufferView(viewInfo->lightBufferView.get(), light.lightInfo);
            if (light.lightInfo.shadowCaster) m_pLightManager->UpdateLightViewInfo(entity);
        });
    }

}

