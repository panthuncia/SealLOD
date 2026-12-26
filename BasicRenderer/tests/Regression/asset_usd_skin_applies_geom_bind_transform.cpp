// A skinned USD mesh starts from its geomBindTransform (UsdSkel): it takes the points to where the mesh was bound to the skeleton, before
// the joints move them. Exporters that store points in the mesh's own space put the whole placement there.

#include "asset_usd_support.h"

#include <BasicRenderer/Assets/Geometry/Mesh.h>
#include <BasicRenderer/Scene/Animation/Skeleton.h>

#include <DirectXMath.h>

namespace {
using namespace DirectX;
namespace fs = std::filesystem;

std::string Translate(int x)
{
	return "    double3 xformOp:translate = (" + std::to_string(x) + ", 0, 0)\n    uniform token[] xformOpOrder = [\"xformOp:translate\"]\n";
}

// inherited: the binding is on the root, as a mesh may inherit it.
std::string Skinned(int bindOffset, int skeletonOffset, int meshOffset, bool inherited)
{
	const std::string api = " (\n    prepend apiSchemas = [\"SkelBindingAPI\"]\n)", binding = "    rel skel:skeleton = </Root/Skel>\n";
	const std::string identity = "( (1, 0, 0, 0), (0, 1, 0, 0), (0, 0, 1, 0), (0, 0, 0, 1) )";
	std::string indices, weights;
	for (int i = 0; i < 25; ++i) {
		indices += i ? ", 0" : "0";
		weights += i ? ", 1" : "1";
	}
	return std::string(asset::kUsdHeader) + "def SkelRoot \"Root\"" + (inherited ? api : "") + "\n{\n" + (inherited ? binding : "") +
		"def Skeleton \"Skel\"\n{\n" + Translate(skeletonOffset) + "    uniform token[] joints = [\"Joint\"]\n    uniform matrix4d[] bindTransforms = [" + identity + "]\n"
		"    uniform matrix4d[] restTransforms = [" + identity + "]\n}\n"
		"def Mesh \"Skin\"" + api + "\n{\n" + (inherited ? "" : binding) + Translate(meshOffset) +
		"    matrix4d primvars:skel:geomBindTransform = ( (1, 0, 0, 0), (0, 1, 0, 0), (0, 0, 1, 0), (" + std::to_string(bindOffset) + ", 0, 0, 1) )\n"
		"    int[] primvars:skel:jointIndices = [" + indices + "] (\n        elementSize = 1\n        interpolation = \"vertex\"\n    )\n"
		"    float[] primvars:skel:jointWeights = [" + weights + "] (\n        elementSize = 1\n        interpolation = \"vertex\"\n    )\n"
		+ asset::GridAttributes() + "}\n}\n";
}

// The x of the mesh's centre as drawn in the rest pose: inverse bind matrix, bone, then the part's placement.
std::optional<float> DrawnCentre(const char* name, int bindOffset, int skeletonOffset = 0, int meshOffset = 0, bool inherited = false)
{
	const auto payload = asset::Import(name, Skinned(bindOffset, skeletonOffset, meshOffset, inherited));
	if (!payload || payload->parts.size() != 1u || payload->parts[0].meshes.size() != 1u) return std::nullopt;
	const auto& part = payload->parts[0];
	const auto& mesh = part.meshes[0];
	const auto base = mesh->GetBaseSkin();
	if (!base || base->GetBoneCount() != 1u) return std::nullopt;
	const auto pose = base->CopySkeleton();
	pose->UpdateTransforms(0.0f, true);
	const auto& own = mesh->GetSkinInverseBindMatrices();
	const XMMATRIX inverseBind = own.empty() ? pose->GetInverseBindMatrices()[0] : own[0];
	const XMFLOAT4 sphere = mesh->GetGeometryInfo().boundingSphere.sphere;
	return XMVectorGetX(XMVector3Transform(XMVectorSet(sphere.x, sphere.y, sphere.z, 1.0f), inverseBind * pose->GetBoneMatrices()[0] * part.localMatrix));
}

int Run(const fs::path&)
{
	const auto plain = DrawnCentre("asset_bind_identity.usda", 0);
	if (!rev::Control(plain && std::fabs(*plain - 0.5f) < 0.1f, "a skinned mesh with an identity geomBindTransform is drawn at its points"))
		return rev::kBroken;
	const auto moved = DrawnCentre("asset_bind_moved.usda", 5);
	if (!rev::Control(moved.has_value(), "the same mesh with a moved geomBindTransform imports with its skin")) return rev::kBroken;
	if (std::fabs(*moved - 5.5f) > 0.1f) {
		std::printf("BUG asset-6: expected the mesh's centre at x = 5.5, got %g\n", *moved);
		return rev::kBug;
	}
	// The skeleton places the mesh; the mesh's own transform is ignored.
	for (const bool inherited : { false, true }) {
		const auto placed = DrawnCentre(inherited ? "asset_bind_inherited.usda" : "asset_bind_placed.usda", 5, 20, 100, inherited);
		if (!placed || std::fabs(*placed - 25.5f) > 0.1f) {
			std::printf("BUG asset-6: expected the centre at x = 25.5 below a skeleton at 20 (%s binding), got %g\n",
				inherited ? "inherited" : "own", placed ? *placed : NAN);
			return rev::kBug;
		}
	}
	return rev::kPass;
}
}

int main()
{
	return rev::Main("asset_usd_geom_bind", Run);
}
