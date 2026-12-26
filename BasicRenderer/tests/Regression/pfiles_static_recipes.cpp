// Static scene recipe packs (StaticImport/StaticSceneRecipe.h): a pack and its index, each damaged in turn.
//
// Properties and their reasons:
//  - what is published loads back equal, for random recipes (Store's purpose);
//  - after any damage Load gives the recipe that was published or no hit ("cache data, which the checksums make detectable", Store::PublishBatches);
//  - the damage is repaired by publishing again ("... and rebuildable on the next load"; SARPStaticSceneRecipeTests: "an indexed cell that no
//    longer validates must be replaceable"): when a new store's PublishBatch says success, a new store's Load is a hit, and it does say success;
//  - no count in a file asks for memory the file cannot fill, and an append does not grow the pack past what it writes;
//  - material overrides (EncodeMaterialOverrides) decode to what was encoded; damaged ones are refused or read as what the bytes say.
// Mutation each would catch: a batch's checksum taken over its header only; a publish that trusts a damaged index and reports success.

#include "pfiles_support.h"

#include <BasicRenderer/StaticImport/StaticSceneRecipe.h>

using namespace pfiles;
namespace recipe = br::staticimport::recipe;

namespace {
constexpr std::uint64_t kScope = 0x3C00000001ull;
constexpr recipe::EnvironmentIdentity kIdentity{ 11, 22, 33 };

recipe::Matrix4x4 AnyMatrix(Random& random)
{
	recipe::Matrix4x4 matrix;
	for (float& value : matrix.values) value = random.Unit() * 100.0f - 50.0f;
	return matrix;
}

recipe::MaterialOverride AnyOverride(Random& random)
{
	recipe::MaterialOverride item;
	item.name3D = random.Name(12);
	item.normalizedName3D = random.Name(12);
	item.textureSetEditorID = random.Name(20);
	item.index3D = static_cast<std::uint32_t>(random.Next());
	item.flags = static_cast<std::uint16_t>(random.Next());
	for (auto& path : item.texturePaths)
		if (random.Chance(40)) path = random.Name(30);
	return item;
}

recipe::BatchRecipe AnyRecipe(Random& random, std::uint64_t id)
{
	recipe::BatchRecipe result;
	result.key = { kScope, id };
	result.sourceFingerprint = random.Next();
	result.skippedPlacements = random.Below(100);
	const std::size_t groups = random.Below(5);
	result.authoritativeEmpty = groups == 0;
	for (std::size_t i = 0; i < groups; ++i) {
		recipe::Group group;
		group.stableGroupID = random.Next();
		group.materialOverrideHash = random.Next();
		group.preparedAuthoritative = random.Chance(50);
		group.modelPath = "meshes\\" + random.Name(30) + ".nif";
		group.name = random.Name(10);
		for (std::uint64_t j = random.Below(3); j > 0; --j) group.materialOverrides.push_back(AnyOverride(random));
		for (std::uint64_t j = random.Between(1, 5); j > 0; --j) {
			group.instanceWorldMatrices.push_back(AnyMatrix(random));
			group.placementFormIDs.push_back(static_cast<std::uint32_t>(random.Next()));
		}
		recipe::PreparedPart part;
		part.sourceGroupID = group.stableGroupID;
		part.stableGroupID = random.Next();
		part.allocationScopeID = random.Next();
		part.perObjectRowStride = 16;
		for (std::size_t row = 0; row < group.instanceWorldMatrices.size(); ++row) {
			for (int byte = 0; byte < 16; ++byte) part.perObjectRows.push_back(static_cast<std::byte>(random.Next()));
			part.normalMatrices.push_back(AnyMatrix(random));
		}
		for (std::uint64_t j = random.Below(3); j > 0; --j) {
			recipe::PreparedTemplate item;
			item.partIndex = static_cast<std::uint32_t>(random.Below(9));
			item.meshIndex = static_cast<std::uint32_t>(random.Below(9));
			for (std::uint64_t k = random.Below(3); k > 0; --k) item.workloadKeys.push_back({ random.Next(), random.Name(14), random.Chance(50) });
			part.templates.push_back(std::move(item));
		}
		result.groups.push_back(std::move(group));
		result.preparedParts.push_back(std::move(part));
	}
	recipe::FinalizeImportCosts(result, 32, br::staticimport::StaticImportSettings{});
	return result;
}

bool Same(const recipe::Matrix4x4& a, const recipe::Matrix4x4& b) { return std::equal(std::begin(a.values), std::end(a.values), std::begin(b.values)); }

bool Same(const std::vector<recipe::Matrix4x4>& a, const std::vector<recipe::Matrix4x4>& b)
{
	return std::equal(a.begin(), a.end(), b.begin(), b.end(), [](const auto& x, const auto& y) { return Same(x, y); });
}

bool Same(const std::vector<recipe::MaterialOverride>& a, const std::vector<recipe::MaterialOverride>& b)
{
	return std::equal(a.begin(), a.end(), b.begin(), b.end(), [](const auto& x, const auto& y) {
		return x.name3D == y.name3D && x.normalizedName3D == y.normalizedName3D && x.textureSetEditorID == y.textureSetEditorID && x.index3D == y.index3D &&
			x.texturePaths == y.texturePaths && x.flags == y.flags;
	});
}

// The first field of b that differs from a's.
std::string Difference(const recipe::BatchRecipe& a, const recipe::BatchRecipe& b)
{
	if (!(a.key == b.key)) return "key";
	if (a.authoritativeEmpty != b.authoritativeEmpty) return "authoritativeEmpty";
	if (a.sourceFingerprint != b.sourceFingerprint || a.skippedPlacements != b.skippedPlacements) return "batch header";
	if (a.importBatches != b.importBatches) return "import batches";
	if (a.groups.size() != b.groups.size() || a.preparedParts.size() != b.preparedParts.size()) return "counts";
	for (std::size_t i = 0; i < a.groups.size(); ++i) {
		const auto& x = a.groups[i];
		const auto& y = b.groups[i];
		if (x.stableGroupID != y.stableGroupID || x.materialOverrideHash != y.materialOverrideHash || x.preparedAuthoritative != y.preparedAuthoritative ||
			x.modelPath != y.modelPath || x.name != y.name || !Same(x.materialOverrides, y.materialOverrides) ||
			!Same(x.instanceWorldMatrices, y.instanceWorldMatrices) || x.placementFormIDs != y.placementFormIDs || !(x.importCost == y.importCost))
			return Format("group %zu", i);
	}
	for (std::size_t i = 0; i < a.preparedParts.size(); ++i) {
		const auto& x = a.preparedParts[i];
		const auto& y = b.preparedParts[i];
		const bool templates = std::equal(x.templates.begin(), x.templates.end(), y.templates.begin(), y.templates.end(), [](const auto& s, const auto& t) {
			return s.partIndex == t.partIndex && s.meshIndex == t.meshIndex &&
				std::equal(s.workloadKeys.begin(), s.workloadKeys.end(), t.workloadKeys.begin(), t.workloadKeys.end(), [](const auto& k, const auto& l) {
					return k.blendBits == l.blendBits && k.renderPhase == l.renderPhase && k.clodOnly == l.clodOnly;
				});
		});
		if (x.sourceGroupID != y.sourceGroupID || x.stableGroupID != y.stableGroupID || x.allocationScopeID != y.allocationScopeID ||
			x.perObjectRowStride != y.perObjectRowStride || x.perObjectRows != y.perObjectRows || !Same(x.normalMatrices, y.normalMatrices) || !templates)
			return Format("prepared part %zu", i);
	}
	return {};
}

const char* Name(recipe::LoadStatus status)
{
	static constexpr const char* names[] = { "Hit", "Missing", "Stale", "Corrupt", "IoError" };
	return names[static_cast<int>(status)];
}

std::vector<recipe::BatchRecipe> AnyRecipes(Random& random, std::size_t count)
{
	std::vector<recipe::BatchRecipe> recipes;
	// Both halves of an id are signed cell coordinates; neighbours around 0 have ids that order differently as unsigned numbers.
	for (std::size_t i = 0; i < count; ++i) {
		const auto x = static_cast<std::uint32_t>(static_cast<std::int32_t>(i) - 2), y = static_cast<std::uint32_t>(random.Below(5)) - 2u;
		recipes.push_back(AnyRecipe(random, static_cast<std::uint64_t>(x) << 32 | y));
	}
	return recipes;
}

std::string RoundTrip(const fs::path& root, std::uint64_t seed)
{
	Random random(seed);
	const auto recipes = AnyRecipes(random, random.Between(1, 6));
	const std::size_t bulk = random.Between(1, recipes.size());
	{
		const recipe::Store store(root, kIdentity);
		const auto published = store.PublishBulk(std::span(recipes).first(bulk));
		if (!published.success) return "a failed bulk publish: " + published.reason;
		for (std::size_t i = bulk; i < recipes.size(); ++i) {
			const auto appended = store.PublishBatch(recipes[i]);
			if (!appended.success) return "a failed append: " + appended.reason;
		}
	}
	const recipe::Store store(root, kIdentity);
	for (const auto& wanted : recipes) {
		const auto loaded = store.Load(wanted.key);
		if (loaded.status != recipe::LoadStatus::Hit || !loaded.recipe) return std::string(Name(loaded.status)) + ": " + loaded.reason;
		if (const auto difference = Difference(wanted, *loaded.recipe); !difference.empty()) return "another " + difference;
	}
	return {};
}

void PreparePacks(Context& context)
{
	const std::string control = RoundTrip(context.root / "control", context.seed);
	if (!context.Control(control.empty(), "published recipes load back " + control)) return;
	for (std::uint32_t i = 0; i < context.count / 6; ++i) {
		const std::uint64_t seed = context.random.Next();
		const fs::path root = context.root / ("trip" + std::to_string(i));
		context.Add(Format("round trip of recipes of seed %llu", static_cast<unsigned long long>(seed)), 1 << 20, [root, seed] {
			auto result = RoundTrip(root, seed);
			std::error_code ec;
			fs::remove_all(root, ec);
			return result;
		});
	}

	const fs::path root = context.root / "damaged";
	auto recipes = std::make_shared<std::vector<recipe::BatchRecipe>>();
	do *recipes = AnyRecipes(context.random, 3); while (std::ranges::any_of(*recipes, [](const auto& item) { return item.groups.empty(); }));
	fs::path packPath, indexPath;
	{
		const recipe::Store store(root, kIdentity);
		if (!context.Control(store.PublishBulk(*recipes).success, "the recipes to damage are published")) return;
		packPath = store.PackPath(recipes->front().key);
		indexPath = store.IndexPath(recipes->front().key);
	}
	const auto pack = std::make_shared<const Bytes>(ReadFile(packPath)), index = std::make_shared<const Bytes>(ReadFile(indexPath));
	// The index: magic, schema, endian, identity (3 u64), scope, then the pack's committed size.
	constexpr std::size_t kCommittedAt = 48;
	if (!context.Control(Peek<std::uint64_t>(*index, kCommittedAt) == pack->size(), "the index states the pack's size where this test expects it")) return;

	const auto check = [=](bool ofPack, const Bytes& damaged, const Damage&) -> std::string {
		if (!WriteFile(packPath, ofPack ? damaged : *pack) || !WriteFile(indexPath, ofPack ? *index : damaged)) return "a test file that cannot be written";
		{
			const recipe::Store store(root, kIdentity);
			for (const auto& wanted : *recipes) {
				const auto loaded = store.Load(wanted.key);
				if (loaded.status != recipe::LoadStatus::Hit) continue;
				if (!loaded.recipe) return "a hit without a recipe";
				if (const auto difference = Difference(wanted, *loaded.recipe); !difference.empty()) return "a hit with another " + difference;
			}
		}
		// Publishing appends at the committed size. A far larger one is not tried here: it would fill the disk (the directed case below adds 64 MiB).
		if (!ofPack && damaged.size() >= kCommittedAt + 8 && Peek<std::uint64_t>(damaged, kCommittedAt) > pack->size() + (1u << 20)) return {};
		const auto& wanted = (*recipes)[1];
		std::string reason;
		{
			const recipe::Store store(root, kIdentity);
			const auto published = store.PublishBatch(wanted);
			if (!published.success) return "a publish that cannot repair the store: " + published.reason;
			reason = published.reason;
		}
		const auto loaded = recipe::Store(root, kIdentity).Load(wanted.key);
		if (loaded.status != recipe::LoadStatus::Hit || !loaded.recipe)
			return std::string("a successful publish (") + reason + ") and then " + Name(loaded.status) + ": " + loaded.reason;
		if (const auto difference = Difference(wanted, *loaded.recipe); !difference.empty()) return "a repaired batch with another " + difference;
		return {};
	};
	for (const bool ofPack : { false, true })
		context.AddDamaged(ofPack ? "recipe pack" : "recipe index", ofPack ? *pack : *index, ofPack ? 72 : 80,
			[check, ofPack](const Bytes& bytes, const Damage& damage) { return check(ofPack, bytes, damage); });

	Bytes grown = *index;
	Patch(grown, kCommittedAt, static_cast<std::uint64_t>(pack->size() + (64u << 20)));
	context.Add("the index's committed pack size 64 MiB past the pack's end, then an append", index->size(), [=]() -> std::string {
		if (!WriteFile(packPath, *pack) || !WriteFile(indexPath, grown)) return "a test file that cannot be written";
		Random random(5);
		const auto extra = AnyRecipe(random, 77);
		(void)recipe::Store(root, kIdentity).PublishBatch(extra);
		std::error_code ec;
		const auto size = fs::file_size(packPath, ec);
		return size > pack->size() + (1u << 20) ? Format("a pack grown from %zu to %llu bytes", pack->size(), static_cast<unsigned long long>(size)) : "";
	});
}

void PrepareOverrides(Context& context)
{
	const auto make = [](std::uint64_t seed) {
		Random random(seed);
		std::vector<recipe::MaterialOverride> overrides(random.Below(4));
		for (auto& item : overrides) item = AnyOverride(random);
		return overrides;
	};
	const auto roundTrip = [make](std::uint64_t seed) -> std::string {
		const auto wanted = make(seed);
		std::vector<recipe::MaterialOverride> got(3);
		if (!recipe::DecodeMaterialOverrides(recipe::EncodeMaterialOverrides(wanted), got)) return "a refusal";
		return Same(wanted, got) ? "" : "other overrides";
	};
	if (!context.Control(roundTrip(context.seed).empty(), "material overrides decode to what was encoded")) return;
	for (std::uint32_t i = 0; i < context.count; ++i) {
		const std::uint64_t seed = context.random.Next();
		context.Add(Format("round trip of overrides of seed %llu", static_cast<unsigned long long>(seed)), 1 << 12, [roundTrip, seed] { return roundTrip(seed); });
	}
	std::uint64_t seed = 1;
	while (make(seed).size() != 2) ++seed;
	const auto encoded = recipe::EncodeMaterialOverrides(make(seed));
	Bytes valid(encoded.size());
	std::memcpy(valid.data(), encoded.data(), encoded.size());
	context.AddDamaged("material overrides", valid, 16, [](const Bytes& bytes, const Damage& damage) -> std::string {
		const GuardedBytes guarded(bytes);
		std::vector<recipe::MaterialOverride> got;
		if (!recipe::DecodeMaterialOverrides(std::as_bytes(std::span(guarded.data(), guarded.size())), got)) return {};
		if (damage.type == Damage::Type::Truncate && damage.at != 0) return "overrides from cut bytes";
		if (got.empty()) return {};
		const auto again = recipe::EncodeMaterialOverrides(got);
		return again.size() == bytes.size() && std::memcmp(again.data(), bytes.data(), bytes.size()) == 0 ? "" : "overrides that are not what the bytes say";
	});
}
}

int main()
{
	return Main("pfiles_static_recipes", {
		{ "recipe-packs", PreparePacks },
		{ "material-overrides", PrepareOverrides },
	});
}
