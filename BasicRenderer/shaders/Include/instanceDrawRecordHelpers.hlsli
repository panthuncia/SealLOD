#ifndef INSTANCE_DRAW_RECORD_HELPERS_HLSLI
#define INSTANCE_DRAW_RECORD_HELPERS_HLSLI

// BasicRenderer's draw record loaders (clodHostScene.hlsli) and CLod's scene layer on top of them (clodScene.hlsli: mesh
// templates, material palettes, assembly transforms), for BasicRenderer's own shaders.

#include "include/clodHostScene.hlsli"
#include "CLodShaders/include/clodScene.hlsli"

PerMeshInstanceBuffer LoadMeshTemplateForDrawRecord(InstanceDrawRecordBuffer record)
{
    return ClodLoadMeshTemplateRow(record.meshTemplateIndex);
}

PerMeshInstanceBuffer LoadMeshTemplateForDraw(uint drawRecordIndex)
{
    return LoadMeshTemplateForDrawRecord(LoadInstanceDrawRecord(drawRecordIndex));
}

#endif // INSTANCE_DRAW_RECORD_HELPERS_HLSLI
