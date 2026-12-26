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

		namespace library = org::materials::graph::library;

		// One texture slot: the scene texture key ("#<index>"), colour space, channels, UV set and KHR_texture_transform (offset,
		// scale, rotation); absent when the slot is.
		json TextureSlot(const library::TextureSlot& slot)
		{
			json out = { { "file", slot.file }, { "colorSpace", static_cast<std::uint32_t>(slot.colorSpace) }, { "channels", slot.channels },
				{ "uvSet", slot.uvSet } };
			if (!slot.transform.IsIdentity()) {
				out["transform"] = { slot.transform.offset[0], slot.transform.offset[1], slot.transform.scale[0], slot.transform.scale[1],
					slot.transform.rotation };
			}
			if (slot.procedural >= 0) {
				out["procedural"] = slot.procedural;
				out["proceduralOutput"] = slot.proceduralOutput;
			}
			return out;
		}

		library::TextureSlot ReadTextureSlot(const json& in)
		{
			library::TextureSlot slot;
			slot.file = in.at("file").get<std::string>();
			slot.colorSpace = static_cast<org::materials::graph::ColorSpace>(in.at("colorSpace").get<std::uint32_t>());
			slot.channels = in.at("channels").get<std::array<std::uint8_t, 4>>();
			slot.uvSet = in.at("uvSet").get<std::uint32_t>();
			slot.procedural = in.value("procedural", -1);
			slot.proceduralOutput = in.value("proceduralOutput", std::string());
			if (in.contains("transform")) {
				const json& transform = in.at("transform");
				if (!transform.is_array() || transform.size() != 5) throw std::runtime_error("scene cache: a slot's 'transform' has the wrong size");
				slot.transform.offset = { transform[0].get<double>(), transform[1].get<double>() };
				slot.transform.scale = { transform[2].get<double>(), transform[3].get<double>() };
				slot.transform.rotation = transform[4].get<double>();
			}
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
			v("transmission", g.transmission); v("transmissionFactor", g.transmissionFactor); v("attenuationColor", g.attenuationColor);
			v("attenuationDistance", g.attenuationDistance); v("thinWalled", g.thinWalled); v("thicknessFactor", g.thicknessFactor);
			v("dispersion", g.dispersion);
			v("glint", g.glint); v("glintDensity", g.glintDensity); v("glintMicroRoughness", g.glintMicroRoughness);
			v("glintFilterWidth", g.glintFilterWidth); v("kindName", g.kindName); v("kindParameters", g.kindParameters);
			v("iridescence", g.iridescence); v("iridescenceFactor", g.iridescenceFactor); v("iridescenceIor", g.iridescenceIor);
			v("iridescenceThicknessMinimum", g.iridescenceThicknessMinimum); v("iridescenceThicknessMaximum", g.iridescenceThicknessMaximum);
			v("anisotropy", g.anisotropy); v("anisotropyStrength", g.anisotropyStrength); v("anisotropyRotation", g.anisotropyRotation);
			v("diffuseTransmission", g.diffuseTransmission); v("diffuseTransmissionFactor", g.diffuseTransmissionFactor);
			v("diffuseTransmissionColorFactor", g.diffuseTransmissionColorFactor);
			v("subsurface", g.subsurface); v("subsurfaceWeight", g.subsurfaceWeight); v("subsurfaceColor", g.subsurfaceColor);
			v("subsurfaceRadius", g.subsurfaceRadius); v("subsurfaceAnisotropy", g.subsurfaceAnisotropy);
		}

		template <typename Arguments, typename Visit>
		void VisitGltfTextures(Arguments& g, Visit&& v)
		{
			v("baseColorTexture", g.baseColorTexture); v("metallicTexture", g.metallicTexture); v("roughnessTexture", g.roughnessTexture);
			v("normalTexture", g.normal.texture); v("occlusionTexture", g.occlusionTexture); v("emissiveTexture", g.emissiveTexture);
			v("clearcoatTexture", g.clearcoatTexture); v("clearcoatRoughnessTexture", g.clearcoatRoughnessTexture);
			v("sheenColorTexture", g.sheenColorTexture); v("sheenRoughnessTexture", g.sheenRoughnessTexture);
			v("iridescenceTexture", g.iridescenceTexture); v("iridescenceThicknessTexture", g.iridescenceThicknessTexture);
			v("anisotropyTexture", g.anisotropyTexture); v("diffuseTransmissionTexture", g.diffuseTransmissionTexture);
			v("diffuseTransmissionColorTexture", g.diffuseTransmissionColorTexture); v("transmissionTexture", g.transmissionTexture);
			v("thicknessTexture", g.thicknessTexture);
		}

		json Material(const SceneCacheMaterial& material)
		{
			const library::GltfMaterialArguments& g = material.source;
			json out = json::object();
			out["source"] = material.sourceMaterial;
			out["name"] = g.name;
			VisitGltf(g, [&](const char* name, const auto& value) { out[name] = value; });
			out["alphaMode"] = static_cast<std::uint32_t>(g.alphaMode);
			out["normal"] = { { "objectSpace", g.normal.objectSpace }, { "reconstructZ", g.normal.reconstructZ },
				{ "invertGreen", g.normal.invertGreen }, { "negate", g.normal.negate }, { "scale", g.normal.scale } };
			json textures = json::object();
			VisitGltfTextures(g, [&](const char* name, const library::TextureSlot& slot) {
				if (slot.Present()) textures[name] = TextureSlot(slot);
			});
			out["textures"] = std::move(textures);
			json procedurals = json::array();
			for (const auto& graph : g.procedurals) procedurals.push_back(WriteGltfProcedural(graph));
			out["procedurals"] = std::move(procedurals);
			return out;
		}

		SceneCacheMaterial ReadMaterial(const json& in)
		{
			SceneCacheMaterial material;
			library::GltfMaterialArguments& g = material.source;
			material.sourceMaterial = in.at("source").get<std::uint32_t>();
			g.name = in.value("name", std::string());
			VisitGltf(g, [&](const char* name, auto& value) { in.at(name).get_to(value); });
			g.alphaMode = static_cast<org::materials::graph::AlphaMode>(in.at("alphaMode").get<std::uint32_t>());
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
			for (const json& graph : in.at("procedurals")) g.procedurals.push_back(ReadGltfProcedural(graph));
			return material;
		}

		constexpr const char* kImageKinds[] = { "file", "fileRange", "embedded" };

		// KHR_texture_procedurals' ports: an object keyed by name (the extension's form), or an array of objects with a "name".
		template <typename Visit>
		void ForEachPort(const json& ports, const char* what, Visit&& visit)
		{
			if (ports.is_object()) {
				for (const auto& [name, port] : ports.items()) visit(name, port);
			}
			else if (ports.is_array()) {
				for (const json& port : ports) visit(port.at("name").get<std::string>(), port);
			}
			else {
				throw std::runtime_error(std::string("KHR_texture_procedurals: '") + what + "' is not an object");
			}
		}

		org::materials::graph::ProceduralInput ReadProceduralInput(const std::string& name, const json& in)
		{
			org::materials::graph::ProceduralInput r;
			r.name = name;
			r.type = in.value("type", std::string());
			if (in.contains("value")) {
				const json& value = in["value"];
				r.hasValue = true;
				const auto number = [&](const json& v) {
					if (v.is_boolean()) return v.get<bool>() ? 1.0 : 0.0;
					if (!v.is_number()) throw std::runtime_error("KHR_texture_procedurals: input '" + name + "' has a value that is not a number");
					return v.get<double>();
				};
				if (value.is_string()) r.text = value.get<std::string>();
				else if (value.is_array()) {
					if (value.size() == 1 && value[0].is_string()) r.text = value[0].get<std::string>();
					else for (const json& v : value) r.value.push_back(number(v));
				}
				else r.value.push_back(number(value));
			}
			// A filename input names a glTF texture by its index, as `texture` or as the value; the importer makes it the scene
			// texture's key. Its colour space is `colorspace`, as a MaterialX document's (none: the working space).
			if (in.contains("texture")) {
				r.hasValue = true;
				r.value = { static_cast<double>(in["texture"].get<std::uint32_t>()) };
			}
			if (in.contains("colorspace") && in["colorspace"].is_string()) r.colorspace = in["colorspace"].get<std::string>();
			if (in.contains("node")) r.node = in["node"].get<std::int32_t>();
			if (in.contains("output") && in["output"].is_string()) r.output = in["output"].get<std::string>();
			if (in.contains("input") && in["input"].is_string()) r.interfaceName = in["input"].get<std::string>();
			return r;
		}

		json WriteProceduralInput(const org::materials::graph::ProceduralInput& in)
		{
			json out = { { "nodetype", "input" }, { "type", in.type } };
			if (in.hasValue) {
				if (in.type == "string" || (in.type == "filename" && in.value.empty())) out["value"] = in.text;
				else out["value"] = in.value;
			}
			if (!in.colorspace.empty()) out["colorspace"] = in.colorspace;
			if (in.node >= 0) out["node"] = in.node;
			if (!in.output.empty()) out["output"] = in.output;
			if (!in.interfaceName.empty()) out["input"] = in.interfaceName;
			return out;
		}
	}

	org::materials::graph::ProceduralGraph ReadGltfProcedural(const json& graph)
	{
		if (!graph.is_object()) throw std::runtime_error("KHR_texture_procedurals: a procedural is not an object");
		org::materials::graph::ProceduralGraph g;
		g.name = graph.value("name", std::string());
		const std::string nodetype = graph.value("nodetype", std::string("nodegraph"));
		if (nodetype != "nodegraph") throw std::runtime_error("KHR_texture_procedurals: procedural '" + g.name + "' is a " + nodetype + ", not a nodegraph");
		g.type = graph.value("type", std::string());
		if (graph.contains("inputs")) {
			ForEachPort(graph["inputs"], "inputs", [&](const std::string& name, const json& in) { g.inputs.push_back(ReadProceduralInput(name, in)); });
		}
		if (graph.contains("outputs")) {
			ForEachPort(graph["outputs"], "outputs", [&](const std::string& name, const json& out) {
				org::materials::graph::ProceduralOutput o;
				o.name = name;
				o.type = out.value("type", std::string());
				if (out.contains("node")) o.node = out["node"].get<std::int32_t>();
				if (out.contains("output") && out["output"].is_string()) o.output = out["output"].get<std::string>();
				if (out.contains("input") && out["input"].is_string()) o.interfaceName = out["input"].get<std::string>();
				g.outputs.push_back(std::move(o));
			});
		}
		if (graph.contains("nodes")) {
			if (!graph["nodes"].is_array()) throw std::runtime_error("KHR_texture_procedurals: 'nodes' is not an array");
			for (const json& node : graph["nodes"]) {
				org::materials::graph::ProceduralNode n;
				n.name = node.value("name", std::string());
				n.nodetype = node.at("nodetype").get<std::string>();
				n.type = node.value("type", std::string());
				n.nodedef = node.value("nodedef", std::string());
				if (node.contains("inputs")) {
					ForEachPort(node["inputs"], "inputs", [&](const std::string& name, const json& in) { n.inputs.push_back(ReadProceduralInput(name, in)); });
				}
				if (node.contains("outputs")) {
					ForEachPort(node["outputs"], "outputs", [&](const std::string& name, const json& out) {
						n.outputs.emplace_back(name, out.value("type", std::string()));
					});
				}
				g.nodes.push_back(std::move(n));
			}
		}
		return g;
	}

	json WriteGltfProcedural(const org::materials::graph::ProceduralGraph& g)
	{
		// Arrays of named ports rather than objects: nlohmann's objects sort their keys, and a port's position is kept.
		json out = { { "name", g.name }, { "nodetype", "nodegraph" }, { "type", g.type } };
		json inputs = json::array();
		for (const auto& in : g.inputs) {
			json port = WriteProceduralInput(in);
			port["name"] = in.name;
			inputs.push_back(std::move(port));
		}
		out["inputs"] = std::move(inputs);
		json outputs = json::array();
		for (const auto& o : g.outputs) {
			json port = { { "name", o.name }, { "nodetype", "output" }, { "type", o.type } };
			if (o.node >= 0) port["node"] = o.node;
			if (!o.output.empty()) port["output"] = o.output;
			if (!o.interfaceName.empty()) port["input"] = o.interfaceName;
			outputs.push_back(std::move(port));
		}
		out["outputs"] = std::move(outputs);
		json nodes = json::array();
		for (const auto& n : g.nodes) {
			json node = { { "name", n.name }, { "nodetype", n.nodetype }, { "type", n.type } };
			if (!n.nodedef.empty()) node["nodedef"] = n.nodedef;
			json nodeInputs = json::array();
			for (const auto& in : n.inputs) {
				json port = WriteProceduralInput(in);
				port["name"] = in.name;
				nodeInputs.push_back(std::move(port));
			}
			node["inputs"] = std::move(nodeInputs);
			json nodeOutputs = json::array();
			for (const auto& [name, type] : n.outputs) nodeOutputs.push_back({ { "name", name }, { "nodetype", "output" }, { "type", type } });
			node["outputs"] = std::move(nodeOutputs);
			nodes.push_back(std::move(node));
		}
		out["nodes"] = std::move(nodes);
		return out;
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
				{ "alphaCoverage", static_cast<std::uint32_t>(texture.alphaCoverageReference) },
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
				texture.alphaCoverageReference = static_cast<std::uint8_t>(row.value("alphaCoverage", 0u));
				scene.textures.push_back(texture);
			}
			for (const auto& row : in.at("materials")) {
				auto material = ReadMaterial(row);
				VisitGltfTextures(material.source, [&](const char*, const library::TextureSlot& slot) {
					if (slot.procedural >= static_cast<std::int64_t>(material.source.procedurals.size())) {
						throw std::runtime_error("material procedural " + std::to_string(slot.procedural) + " is not one of the material's");
					}
				});
				for (const std::string& file : library::GltfTextureFiles(material.source)) {
					const std::int64_t texture = SceneCacheTextureIndex(file);
					if (texture < 0 || texture >= static_cast<std::int64_t>(scene.textures.size())) {
						throw std::runtime_error("material texture '" + file + "' is not a scene texture");
					}
				}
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
