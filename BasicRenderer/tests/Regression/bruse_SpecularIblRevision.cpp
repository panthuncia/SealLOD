// bruse-F2 (CPU, no device). A pass's Revision must name everything Prepare feeds into Record that can change without a rebuild
// (PassRevision.h: "a revision holds every value Record bakes into the list that can change without a rebuild"), since the
// Shading epoch resubmits a kept command list while it is unchanged. SpecularIBLPass::Prepare returns
// `BrMaxStoredClosures() > 3`, and Record adds a third draw and a root constant from it.
#include "pch.h"

#include "BasicRenderer/Scene/Components.h"
#include "Render/RenderGraph/RenderGraph.h"
#include "BuiltinResources.h"
#include "Lighting/Environment/RenderPasses/SpecularIBLPass.h"
#include "Integrations/Materials/Programs/BrMaterialPrograms.h"
#include "Runtime/Settings/SettingsManager.h"

#include "bruse_test_support.h"

namespace {

int Test() {
	// The pass's constructor reads it; false: no ambient occlusion, so no other setting is read.
	SettingsManager::GetInstance().registerSetting<bool>("enableGTAO", false);
	SpecularIBLPass pass;

	if (!bruse::Control(!(br::render::BrMaxStoredClosures() > 3u), "no 4-closure pixels at first")) return bruse::kBroken;
	std::vector<uint64_t> before, again;
	pass.Revision(before);
	pass.Revision(again);
	if (!bruse::Control(before == again && !before.empty(), "the revision is stable while nothing changes")) return bruse::kBroken;

	// What a contributor of stored records does; a program that stores 4 closures changes the same value when it goes live.
	br::render::NoteBrSurfaceRecordContributor();
	if (!bruse::Control(br::render::BrMaxStoredClosures() > 3u, "4-closure pixels can now exist")) return bruse::kBroken;
	if (!bruse::Control(!(SpecularIBLFrame{8, 8, false} == SpecularIBLFrame{8, 8, true}), "Prepare's frame data now differs"))
		return bruse::kBroken;

	std::vector<uint64_t> after;
	pass.Revision(after);
	if (after == before) {
		std::printf("BUG F2: expected a changed revision once 4-closure pixels can exist (Record draws them apart), got the same one\n");
		return bruse::kBug;
	}
	return bruse::kPass;
}

} // namespace

int main() { return bruse::Run(&Test); }
