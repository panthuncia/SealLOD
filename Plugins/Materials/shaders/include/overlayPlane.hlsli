#ifndef MATERIALS_OVERLAY_PLANE_HLSLI
#define MATERIALS_OVERLAY_PLANE_HLSLI

// The module's plane overlay source (Materials/OverlaySources.h PlaneOverlaySource), a Field source: a horizontal plane (world
// +Y up) at height a.x holding one opaque dielectric slab, base colour b.rgb, roughness a.y, its normal the sample's
// (a.z > 0.5) or +Y. The distance is the sample's depth below the plane, the normal the plane's (+Y).
bool MaterialsOverlayPlaneDistance(MaterialsOverlayQuery q, MaterialsOverlayRecord r, out float distance, out float3 normal)
{
    distance = r.a.x - q.positionWS.y;
    normal = float3(0.0f, 1.0f, 0.0f);
    return true;
}

bool MaterialsOverlayPlaneSurface(MaterialsOverlayQuery q, MaterialsOverlayRecord r, out MaterialsTree t)
{
    MaterialsClosure c = MaterialsDefaultClosure();
    c.kind = 0u;
    c.diffuseAlbedo = saturate(r.b.rgb);
    c.f0 = 0.04f.xxx;
    c.f90 = 1.0f.xxx;
    c.roughness = saturate(r.a.y);
    c.normal = r.a.z > 0.5f ? q.normalWS : float3(0.0f, 1.0f, 0.0f);
    t = MaterialsTreeFromClosure(c);
    return true;
}

#endif // MATERIALS_OVERLAY_PLANE_HLSLI
