// The displacement bound of the mesh templates (BrTemplateDisplacement), which culling adds to their bounds. It has to follow everything it
// comes from: the material's values, the material row a record names, the record a template names, and a template index used again. A template
// row is written again only when its bound changed.
// Controls: a template whose material does not displace has no bound and is never written.
// CPU only. Returns 0 pass, 1 bug, 2 broken control.
#include <cstdint>
#include <cstdio>
#include <span>
#include <utility>
#include <vector>

#if __has_include("Integrations/CLod/BrTemplateDisplacement.h")
#include "Integrations/CLod/BrTemplateDisplacement.h"

namespace {

using br::render::BrTemplateDisplacement;
using Row = BrTemplateDisplacement::Row;
using Bounds = std::vector<std::pair<uint32_t, float>>;

int g_failures = 0;

void Expect(bool ok, const char* what) {
	if (ok) return;
	std::printf("BUG: %s\n", what);
	++g_failures;
}

Row MakeRow(uint32_t record, uint32_t paletteCount = 0u) {
	Row row{};
	row.materialSlotBase = record;
	row.materialSlotCount = paletteCount;
	row.clodMeshMetadataIndex = record + 100u;
	return row;
}

} // namespace

int main() {
	BrTemplateDisplacement templates;
	BrTemplateDisplacement::ChangedRows changed;
	// Records 0 and 1 name material rows 10 and 11; a palette's three rows are 2 to 4, and record 5 behind them names row 12.
	templates.SetRecord(0u, 10u, changed);
	templates.SetRecord(1u, 11u, changed);
	for (uint32_t record = 2u; record < 5u; ++record) templates.SetRecord(record, 11u, changed);
	templates.SetRecord(5u, 12u, changed);

	Row displaced = MakeRow(0u), plain = MakeRow(1u), root = MakeRow(2u, 3u);
	templates.SetTemplate(0u, displaced);
	templates.SetTemplate(1u, plain);
	templates.SetTemplate(2u, root);
	if (!changed.empty() || displaced.displacementBound != 0.0f || plain.displacementBound != 0.0f) {
		std::printf("CONTROL broken: templates have a bound before any material displaces\n");
		return 2;
	}

	// The materials start to displace.
	const Bounds first{ { 10u, 0.5f }, { 12u, 2.0f } };
	templates.SetMaterialBounds(first, changed);
	Expect(changed.size() == 2u, "the displaced template and the palette's root are written, and nothing else");
	for (const auto& [index, row] : changed) {
		Expect(index == 0u || index == 2u, "a template without displacement was written");
		Expect(row.clodMeshMetadataIndex == (index == 0u ? 100u : 102u), "the rest of a written row is kept");
	}
	Expect(templates.TemplateBound(0u) == 0.5f && templates.TemplateBound(2u) == 2.0f, "each bound is its material's; a root's is its palette's");

	// The same bounds again.
	changed.clear();
	templates.SetMaterialBounds(first, changed);
	Expect(changed.empty(), "nothing is written while no bound changes");

	// A material's value changes, and the other stops displacing.
	templates.SetMaterialBounds(Bounds{ { 10u, 0.75f } }, changed);
	Expect(changed.size() == 2u && templates.TemplateBound(0u) == 0.75f && templates.TemplateBound(2u) == 0.0f, "the bounds follow the materials");

	// A record gets another material row: the mesh got another material.
	changed.clear();
	templates.SetRecord(0u, 11u, changed);
	Expect(changed.size() == 1u && templates.TemplateBound(0u) == 0.0f, "the bound follows the record's material row");
	templates.SetRecord(0u, 10u, changed);
	Expect(templates.TemplateBound(0u) == 0.75f, "and back");

	// A template names another record: an instance got a material of its own.
	Row rebound = MakeRow(1u);
	templates.SetTemplate(0u, rebound);
	Expect(rebound.displacementBound == 0.0f && templates.TemplateBound(0u) == 0.0f, "a template takes the bound of its new record");
	changed.clear();
	templates.SetMaterialBounds(Bounds{ { 10u, 1.0f } }, changed);
	Expect(changed.empty(), "a template no longer follows the record it left");

	// An index is freed and used again, with the others of its record still followed.
	Row second = MakeRow(0u), third = MakeRow(0u);
	templates.SetTemplate(3u, second);
	templates.SetTemplate(4u, third);
	Expect(second.displacementBound == 1.0f && third.displacementBound == 1.0f, "a template registered later has the bound at once");
	templates.RemoveTemplate(3u);
	templates.RemoveTemplate(3u);
	Expect(templates.TemplateBound(3u) == 0.0f, "a removed template has no bound");
	templates.SetMaterialBounds(Bounds{ { 10u, 3.0f } }, changed);
	Expect(changed.size() == 1u && changed[0].first == 4u && templates.TemplateBound(4u) == 3.0f, "only the template that is left is written");
	Row again = MakeRow(1u);
	templates.SetTemplate(3u, again);
	Expect(again.displacementBound == 0.0f, "a reused index starts from its own record");

	// The bounds by skinning slot, which the wind's culling takes: the largest of the templates that share one.
	Expect(!templates.SkinBounds(), "no skinned template displaces yet");
	Row trunk = MakeRow(0u), leaves = MakeRow(6u), still = MakeRow(1u);
	trunk.skinningInstanceSlot = leaves.skinningInstanceSlot = 2u;
	still.skinningInstanceSlot = 5u;
	templates.SetRecord(6u, 13u, changed);
	templates.SetTemplate(5u, trunk);
	templates.SetTemplate(6u, leaves);
	templates.SetTemplate(7u, still);
	templates.SetMaterialBounds(Bounds{ { 10u, 3.0f }, { 13u, 4.0f } }, changed);
	const auto skins = templates.SkinBounds();
	Expect(skins && *skins == std::vector<float>{ 0.0f, 0.0f, 4.0f }, "a slot has the largest bound of its templates, and only displaced slots count");
	templates.SetMaterialBounds(Bounds{ { 10u, 3.0f }, { 13u, 1.0f } }, changed);
	const auto lower = templates.SkinBounds();
	Expect(lower && lower != skins && lower->at(2) == 3.0f, "another list when the largest changes");
	templates.SetMaterialBounds(Bounds{ { 10u, 3.0f }, { 13u, 2.0f } }, changed);
	Expect(templates.SkinBounds() == lower, "the same list while the largest stays");
	templates.RemoveTemplate(5u);
	Expect(templates.SkinBounds() && templates.SkinBounds()->at(2) == 2.0f, "a removed template no longer counts");
	templates.RemoveTemplate(6u);
	Expect(!templates.SkinBounds(), "none once no skinned template displaces");
	// An object that several skeletons pose: each of their slots counts, until the template has others.
	templates.SetTemplate(6u, leaves, { 2u, 4u });
	const auto both = templates.SkinBounds();
	Expect(both && *both == std::vector<float>{ 0.0f, 0.0f, 2.0f, 0.0f, 2.0f }, "every skeleton of a template has its bound");
	templates.SetTemplate(6u, leaves, { 4u });
	Expect(templates.SkinBounds() && templates.SkinBounds()->at(2) == 0.0f && templates.SkinBounds()->at(4) == 2.0f, "a slot the template left no longer counts");
	templates.RemoveTemplate(6u);
	Expect(!templates.SkinBounds(), "none once the last skeletons are gone");

	if (templates.TemplateBound(1u) != 0.0f) {
		std::printf("CONTROL broken: a template whose material does not displace has a bound\n");
		return 2;
	}
	if (g_failures != 0) return 1;
	std::printf("ok\n");
	return 0;
}
#else
int main() {
	std::printf("BUG: the mesh templates carry no displacement bound\n");
	return 1;
}
#endif
