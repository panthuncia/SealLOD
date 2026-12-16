#include <BasicRenderer/Assets/Import/SceneCache.h>

#include <array>
#include <cstdio>
#include <stdexcept>

#include <nlohmann/json.hpp>

namespace br::import
{
	namespace
	{
		using json = nlohmann::json;

		json Floats(const float* values, size_t count)
		{
			json array = json::array();
			for (size_t i = 0; i < count; ++i) array.push_back(values[i]);
			return array;
		}

		void ReadFloats(const json& array, float* values, size_t count, const char* what)
		{
			if (!array.is_array() || array.size() != count) throw std::runtime_error(std::string("scene cache: '") + what + "' has the wrong size");
			for (size_t i = 0; i < count; ++i) values[i] = array[i].get<float>();
		}

		json Matrix(const DirectX::XMFLOAT4X4& matrix) { return Floats(&matrix.m[0][0], 16); }
		DirectX::XMFLOAT4X4 ReadMatrix(const json& array)
		{
			DirectX::XMFLOAT4X4 matrix{};
			ReadFloats(array, &matrix.m[0][0], 16, "matrix");
			return matrix;
		}

		namespace library = slab::mg::library;

		// One texture slot: the scene texture key ("#<index>"), colour space, channels and UV set; absent when the slot is.
		json TextureSlot(const library::TextureSlot& slot)
		{
			return { { "file", slot.file }, { "colorSpace", static_cast<std::uint32_t>(slot.colorSpace) }, { "channels", slot.channels },
				{ "uvSet", slot.uvSet } };
		}

		library::TextureSlot ReadTextureSlot(const json& in)
		{
			library::TextureSlot slot;
			slot.file = in.at("file").get<std::string>();
			slot.colorSpace = static_cast<slab::mg::ColorSpace>(in.at("colorSpace").get<std::uint32_t>());
			slot.channels = in.at("channels").get<std::array<std::uint8_t, 4>>();
			slot.uvSet = in.at("uvSet").get<std::uint32_t>();
			return slot;
		}

		// Every field of the glTF arguments but the texture slots and the normal, by name, for the writer and the reader alike.
		template <typename Arguments, typename Visit>
		void VisitGltf(Arguments& g, Visit&& v)
		{
			v("baseColorFactor", g.baseColorFactor); v("vertexColor", g.vertexColor); v("metallicFactor", g.metallicFactor);
			v("roughnessFactor", g.roughnessFactor); v("occlusionStrength", g.occlusionStrength); v("emissiveFactor", g.emissiveFactor);
			v("alphaCutoff", g.alphaCutoff); v("twoSided", g.twoSided); v("emissiveStrength", g.emissiveStrength); v("unlit", g.unlit);
			v("ior", g.ior); v("specularFactor", g.specularFactor); v("specularColorFactor", g.specularColorFactor);
			v("clearcoat", g.clearcoat); v("clearcoatFactor", g.clearcoatFactor); v("clearcoatRoughnessFactor", g.clearcoatRoughnessFactor);
			v("sheen", g.sheen); v("sheenColorFactor", g.sheenColorFactor); v("sheenRoughnessFactor", g.sheenRoughnessFactor);
			v("transmissionFactor", g.transmissionFactor); v("attenuationColor", g.attenuationColor);
			v("attenuationDistance", g.attenuationDistance); v("thinWalled", g.thinWalled);
			v("glint", g.glint); v("glintDensity", g.glintDensity); v("glintMicroRoughness", g.glintMicroRoughness);
			v("glintFilterWidth", g.glintFilterWidth); v("kindName", g.kindName); v("kindParameters", g.kindParameters);
			v("iridescence", g.iridescence); v("iridescenceFactor", g.iridescenceFactor); v("iridescenceIor", g.iridescenceIor);
			v("iridescenceThicknessMinimum", g.iridescenceThicknessMinimum); v("iridescenceThicknessMaximum", g.iridescenceThicknessMaximum);
			v("anisotropy", g.anisotropy); v("anisotropyStrength", g.anisotropyStrength); v("anisotropyRotation", g.anisotropyRotation);
		}

		template <typename Arguments, typename Visit>
		void VisitGltfTextures(Arguments& g, Visit&& v)
		{
			v("baseColorTexture", g.baseColorTexture); v("metallicTexture", g.metallicTexture); v("roughnessTexture", g.roughnessTexture);
			v("normalTexture", g.normal.texture); v("occlusionTexture", g.occlusionTexture); v("emissiveTexture", g.emissiveTexture);
			v("clearcoatTexture", g.clearcoatTexture); v("clearcoatRoughnessTexture", g.clearcoatRoughnessTexture);
			v("sheenColorTexture", g.sheenColorTexture); v("sheenRoughnessTexture", g.sheenRoughnessTexture);
			v("iridescenceTexture", g.iridescenceTexture); v("iridescenceThicknessTexture", g.iridescenceThicknessTexture);
			v("anisotropyTexture", g.anisotropyTexture);
		}

		json Material(const SceneCacheMaterial& material)
		{
			const library::GltfMaterialArguments& g = material.source;
			json out = json::object();
			out["source"] = material.sourceMaterial;
			out["name"] = g.name;
			VisitGltf(g, [&](const char* name, const auto& value) { out[name] = value; });
			out["alphaMode"] = static_cast<std::uint32_t>(g.alphaMode);
			out["textureTransform"] = { g.textureTransform.offset[0], g.textureTransform.offset[1], g.textureTransform.scale[0],
				g.textureTransform.scale[1], g.textureTransform.rotation };
			out["normal"] = { { "objectSpace", g.normal.objectSpace }, { "reconstructZ", g.normal.reconstructZ },
				{ "invertGreen", g.normal.invertGreen }, { "negate", g.normal.negate }, { "scale", g.normal.scale } };
			json textures = json::object();
			VisitGltfTextures(g, [&](const char* name, const library::TextureSlot& slot) {
				if (slot.Present()) textures[name] = TextureSlot(slot);
			});
			out["textures"] = std::move(textures);
			return out;
		}

		SceneCacheMaterial ReadMaterial(const json& in)
		{
			SceneCacheMaterial material;
			library::GltfMaterialArguments& g = material.source;
			material.sourceMaterial = in.at("source").get<std::uint32_t>();
			g.name = in.value("name", std::string());
			VisitGltf(g, [&](const char* name, auto& value) { in.at(name).get_to(value); });
			g.alphaMode = static_cast<slab::mg::AlphaMode>(in.at("alphaMode").get<std::uint32_t>());
			const json& transform = in.at("textureTransform");
			if (!transform.is_array() || transform.size() != 5) throw std::runtime_error("scene cache: 'textureTransform' has the wrong size");
			g.textureTransform.offset = { transform[0].get<double>(), transform[1].get<double>() };
			g.textureTransform.scale = { transform[2].get<double>(), transform[3].get<double>() };
			g.textureTransform.rotation = transform[4].get<double>();
			const json& normal = in.at("normal");
			g.normal.objectSpace = normal.at("objectSpace").get<bool>();
			g.normal.reconstructZ = normal.at("reconstructZ").get<bool>();
			g.normal.invertGreen = normal.at("invertGreen").get<bool>();
			g.normal.negate = normal.at("negate").get<bool>();
			g.normal.scale = normal.at("scale").get<double>();
			const json& textures = in.at("textures");
			VisitGltfTextures(g, [&](const char* name, library::TextureSlot& slot) {
				if (textures.contains(name)) slot = ReadTextureSlot(textures[name]);
			});
			return material;
		}

		constexpr const char* kImageKinds[] = { "file", "fileRange", "embedded" };
	}

	nlohmann::json SceneCacheToJson(const SceneCacheDescription& scene)
	{
		json out = json::object();
		out["sourceIdentifier"] = scene.sourceIdentifier;
		out["materialVersion"] = kSceneCacheMaterialVersion;
		if (!scene.notCacheableReason.empty()) out["notCacheableReason"] = scene.notCacheableReason;
		json images = json::array();
		for (const auto& image : scene.images) {
			json row = { { "kind", kImageKinds[static_cast<size_t>(image.kind)] }, { "sourceImage", image.sourceImage } };
			if (image.kind != SceneCacheImage::Kind::Embedded) row["file"] = image.file;
			if (image.kind == SceneCacheImage::Kind::FileRange) {
				row["offset"] = image.offset;
				row["length"] = image.length;
				row["bufferView"] = image.bufferView;
				row["mimeType"] = image.mimeType;
			}
			if (image.ktx2) row["ktx2"] = true;
			images.push_back(std::move(row));
		}
		out["images"] = std::move(images);
		json textures = json::array();
		for (const auto& texture : scene.textures) {
			textures.push_back({
				{ "image", texture.image },
				{ "sampler", { texture.wrapS, texture.wrapT, texture.minFilter, texture.magFilter } },
				{ "srgb", texture.preferSRGB },
				{ "semantic", static_cast<std::uint32_t>(texture.semantic) },
				{ "packed", texture.preservePackedChannels },
				{ "normalConvention", static_cast<std::uint32_t>(texture.normalConvention) },
			});
		}
		out["textures"] = std::move(textures);
		json materials = json::array();
		for (const auto& material : scene.materials) materials.push_back(Material(material));
		out["materials"] = std::move(materials);
		json primitives = json::array();
		for (const auto& primitive : scene.primitives) {
			primitives.push_back({
				{ "mesh", primitive.mesh },
				{ "primitive", primitive.primitive },
				{ "primPath", primitive.primPath },
				{ "doubleSidedVoxelSourceNormals", primitive.doubleSidedVoxelSourceNormals },
				{ "vertexFlags", primitive.vertexFlags },
				{ "vertexSize", primitive.vertexSize },
				{ "skinningVertexSize", primitive.skinningVertexSize },
				{ "uvSets", primitive.uvSetCount },
				{ "material", primitive.material },
			});
			if (primitive.clodAppearanceHash != 0u) {
				char hex[17];
				std::snprintf(hex, sizeof(hex), "%016llx", static_cast<unsigned long long>(primitive.clodAppearanceHash));
				primitives.back()["clodAppearance"] = hex;
			}
			// Named attribute sets (OP8.3): written only when a set is not TEXCOORD_n.
			for (std::size_t set = 0; set < primitive.uvSetNames.size(); ++set) {
				if (primitive.uvSetNames[set] != "TEXCOORD_" + std::to_string(set)) {
					primitives.back()["uvSetNames"] = primitive.uvSetNames;
					break;
				}
			}
		}
		out["primitives"] = std::move(primitives);
		json parts = json::array();
		for (const auto& part : scene.parts) {
			json row = { { "name", part.name }, { "matrix", Matrix(part.localMatrix) }, { "primitives", part.primitives } };
			if (!part.instanceMatrices.empty()) {
				json instances = json::array();
				for (const auto& matrix : part.instanceMatrices) instances.push_back(Matrix(matrix));
				row["instances"] = std::move(instances);
			}
			parts.push_back(std::move(row));
		}
		out["parts"] = std::move(parts);
		return out;
	}

	SceneCacheDescription SceneCacheFromJson(const nlohmann::json& in)
	{
		try {
			SceneCacheDescription scene;
			scene.sourceIdentifier = in.at("sourceIdentifier").get<std::string>();
			scene.notCacheableReason = in.value("notCacheableReason", std::string());
			const std::uint32_t materialVersion = in.value("materialVersion", 1u);
			if (materialVersion != kSceneCacheMaterialVersion && scene.notCacheableReason.empty()) {
				scene.notCacheableReason = "its materials were described by material version " + std::to_string(materialVersion) +
					", this build describes version " + std::to_string(kSceneCacheMaterialVersion) + " (rebuild it with CLodCacheTool)";
			}
			for (const auto& row : in.at("images")) {
				SceneCacheImage image;
				const std::string kind = row.at("kind").get<std::string>();
				if (kind == "file") image.kind = SceneCacheImage::Kind::File;
				else if (kind == "fileRange") image.kind = SceneCacheImage::Kind::FileRange;
				else if (kind == "embedded") image.kind = SceneCacheImage::Kind::Embedded;
				else throw std::runtime_error("unknown image kind '" + kind + "'");
				image.sourceImage = row.value("sourceImage", 0u);
				image.file = row.value("file", std::string());
				image.offset = row.value("offset", std::uint64_t{ 0 });
				image.length = row.value("length", std::uint64_t{ 0 });
				image.bufferView = row.value("bufferView", 0u);
				image.mimeType = row.value("mimeType", std::string());
				image.ktx2 = row.value("ktx2", false);
				scene.images.push_back(std::move(image));
			}
			for (const auto& row : in.at("textures")) {
				SceneCacheTexture texture;
				texture.image = row.at("image").get<std::uint32_t>();
				if (texture.image >= scene.images.size()) throw std::runtime_error("texture image index out of range");
				const auto& sampler = row.at("sampler");
				texture.wrapS = sampler.at(0).get<int>();
				texture.wrapT = sampler.at(1).get<int>();
				texture.minFilter = sampler.at(2).get<int>();
				texture.magFilter = sampler.at(3).get<int>();
				texture.preferSRGB = row.at("srgb").get<bool>();
				texture.semantic = static_cast<TextureSemantic>(row.at("semantic").get<std::uint32_t>());
				texture.preservePackedChannels = row.at("packed").get<bool>();
				texture.normalConvention = static_cast<NormalMapConvention>(row.at("normalConvention").get<std::uint32_t>());
				scene.textures.push_back(texture);
			}
			for (const auto& row : in.at("materials")) {
				auto material = ReadMaterial(row);
				VisitGltfTextures(material.source, [&](const char*, const library::TextureSlot& slot) {
					if (!slot.Present()) return;
					const std::int64_t texture = SceneCacheTextureIndex(slot.file);
					if (texture < 0 || texture >= static_cast<std::int64_t>(scene.textures.size())) {
						throw std::runtime_error("material texture '" + slot.file + "' is not a scene texture");
					}
				});
				scene.materials.push_back(std::move(material));
			}
			for (const auto& row : in.at("primitives")) {
				SceneCachePrimitive primitive;
				primitive.mesh = row.at("mesh").get<std::uint32_t>();
				primitive.primitive = row.at("primitive").get<std::uint32_t>();
				primitive.primPath = row.at("primPath").get<std::string>();
				primitive.doubleSidedVoxelSourceNormals = row.at("doubleSidedVoxelSourceNormals").get<bool>();
				primitive.vertexFlags = row.at("vertexFlags").get<std::uint32_t>();
				primitive.vertexSize = row.at("vertexSize").get<std::uint32_t>();
				primitive.skinningVertexSize = row.at("skinningVertexSize").get<std::uint32_t>();
				primitive.uvSetCount = row.at("uvSets").get<std::uint32_t>();
				primitive.material = row.at("material").get<std::int32_t>();
				if (const auto appearance = row.find("clodAppearance"); appearance != row.end()) {
					primitive.clodAppearanceHash = std::stoull(appearance->get<std::string>(), nullptr, 16);
				}
				if (const auto names = row.find("uvSetNames"); names != row.end()) {
					primitive.uvSetNames = names->get<std::vector<std::string>>();
					if (primitive.uvSetNames.size() != primitive.uvSetCount) throw std::runtime_error("primitive uvSetNames do not match uvSets");
				}
				if (primitive.material >= static_cast<std::int32_t>(scene.materials.size())) throw std::runtime_error("primitive material index out of range");
				scene.primitives.push_back(std::move(primitive));
			}
			for (const auto& row : in.at("parts")) {
				SceneCachePart part;
				part.name = row.value("name", std::string());
				part.localMatrix = ReadMatrix(row.at("matrix"));
				part.primitives = row.at("primitives").get<std::vector<std::uint32_t>>();
				for (const auto index : part.primitives) {
					if (index >= scene.primitives.size()) throw std::runtime_error("part primitive index out of range");
				}
				if (row.contains("instances")) {
					for (const auto& matrix : row["instances"]) part.instanceMatrices.push_back(ReadMatrix(matrix));
				}
				scene.parts.push_back(std::move(part));
			}
			return scene;
		}
		catch (const nlohmann::json::exception& error) {
			throw std::runtime_error(std::string("scene cache: malformed scene section: ") + error.what());
		}
		catch (const std::runtime_error& error) {
			throw std::runtime_error(std::string("scene cache: ") + error.what());
		}
	}
}
