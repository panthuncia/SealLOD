#include "Assets/Import/USD/USDMaterialNetwork.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <optional>
#include <set>
#include <stdexcept>
#include <string_view>

#include <pxr/base/gf/half.h>
#include <pxr/base/gf/vec2d.h>
#include <pxr/base/gf/vec2f.h>
#include <pxr/base/gf/vec3d.h>
#include <pxr/base/gf/vec3f.h>
#include <pxr/base/gf/vec4d.h>
#include <pxr/base/gf/vec4f.h>
#include <pxr/base/tf/token.h>
#include <pxr/base/vt/dictionary.h>
#include <pxr/usd/sdf/assetPath.h>
#include <pxr/usd/usd/prim.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usd/usdGeom/metrics.h>
#include <pxr/usd/usdShade/connectableAPI.h>
#include <pxr/usd/usdShade/input.h>
#include <pxr/usd/usdShade/output.h>
#include <pxr/usd/usdShade/shader.h>
#include <pxr/usd/usdShade/tokens.h>

#include <spdlog/spdlog.h>

#include <ORGMaterials/Graph/MaterialNodeDefs.h>
#include <ORGMaterials/Graph/MaterialSurfaceShaders.h>

#include "BasicRenderer/Assets/Texture.h"

namespace USDLoader {

	namespace {

		using org::materials::graph::BaseType;
		using org::materials::graph::ProceduralGraph;
		using org::materials::graph::ProceduralInput;
		using org::materials::graph::ProceduralNode;

		// A network the reader cannot state: the material keeps the description path, with this message.
		struct Unmapped : std::runtime_error {
			using std::runtime_error::runtime_error;
		};

		const pxr::TfToken kMtlxContext("mtlx");
		constexpr std::string_view kPreviewSurfaceDef = "ND_UsdPreviewSurface_surfaceshader";

		// Whether the prim or an ancestor carries BRNifly's metadata (customData keys "brnifly:..."; the converted NIF's root has
		// brnifly:sourcePath): SARP's content, which keeps its descriptions (W139).
		bool CarriesBrniflyMetadata(pxr::UsdPrim prim) {
			for (; prim && !prim.IsPseudoRoot(); prim = prim.GetParent()) {
				for (const auto& [key, value] : prim.GetCustomData()) {
					if (key.rfind("brnifly:", 0) == 0) return true;
				}
			}
			return false;
		}

		// A value's components (numbers), or nullopt for a value that is not numeric.
		std::optional<std::vector<double>> Numbers(const pxr::VtValue& v) {
			if (v.IsHolding<float>()) return std::vector<double>{ v.UncheckedGet<float>() };
			if (v.IsHolding<double>()) return std::vector<double>{ v.UncheckedGet<double>() };
			if (v.IsHolding<pxr::GfHalf>()) return std::vector<double>{ static_cast<float>(v.UncheckedGet<pxr::GfHalf>()) };
			if (v.IsHolding<int>()) return std::vector<double>{ static_cast<double>(v.UncheckedGet<int>()) };
			if (v.IsHolding<bool>()) return std::vector<double>{ v.UncheckedGet<bool>() ? 1.0 : 0.0 };
			const auto vec = [](const auto& g, int n) {
				std::vector<double> r;
				for (int i = 0; i < n; ++i) r.push_back(static_cast<double>(g[i]));
				return r;
			};
			if (v.IsHolding<pxr::GfVec2f>()) return vec(v.UncheckedGet<pxr::GfVec2f>(), 2);
			if (v.IsHolding<pxr::GfVec2d>()) return vec(v.UncheckedGet<pxr::GfVec2d>(), 2);
			if (v.IsHolding<pxr::GfVec3f>()) return vec(v.UncheckedGet<pxr::GfVec3f>(), 3);
			if (v.IsHolding<pxr::GfVec3d>()) return vec(v.UncheckedGet<pxr::GfVec3d>(), 3);
			if (v.IsHolding<pxr::GfVec4f>()) return vec(v.UncheckedGet<pxr::GfVec4f>(), 4);
			if (v.IsHolding<pxr::GfVec4d>()) return vec(v.UncheckedGet<pxr::GfVec4d>(), 4);
			return std::nullopt;
		}

		std::optional<std::string> Text(const pxr::VtValue& v) {
			if (v.IsHolding<std::string>()) return v.UncheckedGet<std::string>();
			if (v.IsHolding<pxr::TfToken>()) return v.UncheckedGet<pxr::TfToken>().GetString();
			if (v.IsHolding<pxr::SdfAssetPath>()) {
				return UsdAssetFile(v.UncheckedGet<pxr::SdfAssetPath>()); // as descriptions name it
			}
			return std::nullopt;
		}

		ProceduralInput ValueInput(std::string name, std::vector<double> value) {
			ProceduralInput in;
			in.name = std::move(name);
			in.hasValue = true;
			in.value = std::move(value);
			return in;
		}

		ProceduralInput TextInput(std::string name, std::string text, std::string colorspace = {}) {
			ProceduralInput in;
			in.name = std::move(name);
			in.hasValue = true;
			in.text = std::move(text);
			in.colorspace = std::move(colorspace);
			return in;
		}

		ProceduralInput LinkInput(std::string name, int32_t node, std::string output = {}) {
			ProceduralInput in;
			in.name = std::move(name);
			in.node = node;
			in.output = std::move(output);
			return in;
		}

		std::string UsdWrapToAddressMode(const std::string& wrap) {
			if (wrap == "black") return "constant";
			if (wrap == "clamp") return "clamp";
			if (wrap == "mirror") return "mirror";
			return "periodic"; // repeat, useMetadata
		}

		class NetworkReader {
		public:
			explicit NetworkReader(std::string name) { m_g.name = std::move(name); }

			ProceduralGraph Take() { return std::move(m_g); }

			// The surface shader, as node 0. With `displaced` its displacement input is left out: the row states it.
			void Surface(const pxr::UsdShadeShader& shader, const std::string& nodedef, bool displaced) {
				const org::materials::graph::SurfaceShader kind = org::materials::graph::RecogniseSurfaceShader(nodedef);
				m_g.nodes.emplace_back();
				ProceduralNode node;
				node.name = shader.GetPrim().GetName().GetString();
				node.nodedef = nodedef;
				for (const pxr::UsdShadeInput& input : shader.GetInputs()) {
					const std::string name = input.GetBaseName().GetString();
					if (displaced && name == "displacement") continue;
					const org::materials::graph::SurfaceShaderInputDef* def = org::materials::graph::FindSurfaceShaderInput(kind, name, nodedef);
					if (std::optional<ProceduralInput> in = Input(input, name, def ? def->type : BaseType::Invalid, node.name)) {
						if (IsLength(name)) ToMetres(*in, shader.GetPrim(), def && def->type == BaseType::Color3);
						node.inputs.push_back(std::move(*in));
					}
				}
				// The surface's own radius is one unit of the stage: said where it is not a metre and subsurface is on.
				const auto authored = [&](std::string_view name) {
					return std::ranges::any_of(node.inputs, [&](const ProceduralInput& in) { return in.name == name; });
				};
				const double metres = pxr::UsdGeomGetStageMetersPerUnit(shader.GetPrim().GetStage());
				if (metres != 1.0 && nodedef.starts_with("ND_open_pbr_surface") && authored("subsurface_weight") && !authored("subsurface_radius"))
					node.inputs.push_back(ValueInput("subsurface_radius", { metres }));
				if (metres != 1.0 && nodedef.starts_with("ND_standard_surface") && authored("subsurface") && !authored("subsurface_radius"))
					node.inputs.push_back(ValueInput("subsurface_radius", { metres, metres, metres }));
				m_g.nodes[0] = std::move(node);
			}

		private:
			// The surface inputs that are lengths in the scene's units (thin film thicknesses have units of their own).
			static bool IsLength(std::string_view name) {
				return name == "orgm_transmission_thickness" || name == "transmission_depth" || name == "subsurface_radius";
			}

			// A length in the stage's units as the mesh's points are stored: metres, before the prim's scale.
			void ToMetres(ProceduralInput& in, const pxr::UsdPrim& prim, bool colour) {
				const double metres = pxr::UsdGeomGetStageMetersPerUnit(prim.GetStage());
				if (metres == 1.0) return;
				if (in.node < 0) {
					for (double& v : in.value) v *= metres;
					return;
				}
				ProceduralInput length = in;
				length.name = "in1";
				in = LinkInput(in.name, Add(Node(prim.GetName().GetString() + "_" + in.name + "_metres", colour ? "ND_multiply_color3FA" : "ND_multiply_float",
					{ std::move(length), ValueInput("in2", { metres }) })));
			}

			int32_t Add(ProceduralNode node) {
				m_g.nodes.push_back(std::move(node));
				return static_cast<int32_t>(m_g.nodes.size() - 1);
			}

			static ProceduralNode Node(std::string name, std::string nodedef, std::vector<ProceduralInput> inputs) {
				ProceduralNode n;
				n.name = std::move(name);
				n.nodedef = std::move(nodedef);
				n.inputs = std::move(inputs);
				return n;
			}

			// An input's source for a consumer taking `wanted` (Invalid: unknown, the walker checks): a link to the node that
			// produces it, the value of the interface input or the input itself, or nullopt when nothing is authored.
			std::optional<ProceduralInput> Input(const pxr::UsdShadeInput& input, const std::string& name, BaseType wanted, const std::string& where) {
				const pxr::UsdShadeAttributeVector sources = input.GetValueProducingAttributes(false);
				if (sources.empty()) return std::nullopt;
				const pxr::UsdAttribute& attr = sources.front();
				if (pxr::UsdShadeOutput::IsOutput(attr)) {
					const pxr::UsdShadeShader producer(attr.GetPrim());
					if (!producer) throw Unmapped(where + " input '" + name + "' connects to " + attr.GetPath().GetString() + ", not a shader's output");
					return Linked(producer, pxr::UsdShadeOutput(attr).GetBaseName().GetString(), wanted, name);
				}
				pxr::VtValue value;
				if (!attr.Get(&value) || value.IsEmpty()) return std::nullopt;
				if (wanted == BaseType::Filename || wanted == BaseType::String || value.IsHolding<pxr::SdfAssetPath>() ||
					value.IsHolding<std::string>() || value.IsHolding<pxr::TfToken>()) {
					const std::optional<std::string> text = Text(value);
					if (!text) throw Unmapped(where + " input '" + name + "' holds a " + value.GetTypeName() + ", not text");
					std::string colorspace;
					if (wanted == BaseType::Filename || value.IsHolding<pxr::SdfAssetPath>()) colorspace = attr.GetColorSpace().GetString();
					return TextInput(name, *text, colorspace);
				}
				std::optional<std::vector<double>> numbers = Numbers(value);
				if (!numbers) throw Unmapped(where + " input '" + name + "' holds a " + value.GetTypeName());
				if (wanted == BaseType::Color3 || wanted == BaseType::Color4) ToWorkingSpace(*numbers, attr, name, where);
				// A colour3 input authored as a colour4 or a scalar broadcast: the walker checks the count against the definition.
				return ValueInput(name, std::move(*numbers));
			}

			// A colour constant from its attribute's colour space to the working space, which a network's values are in. A name the
			// materials module does not know leaves the value as it is.
			static void ToWorkingSpace(std::vector<double>& colour, const pxr::UsdAttribute& attr, const std::string& name, const std::string& where) {
				const std::string stated = attr.GetColorSpace().GetString();
				if (stated.empty() || colour.size() < 3u) return;
				const std::optional<org::materials::graph::ColorSpace> space = org::materials::graph::ParseColorSpace(stated);
				if (!space) {
					spdlog::warn("USD material {} input '{}': unknown colour space '{}'; the value is taken as linear", where, name, stated);
					return;
				}
				if (org::materials::graph::IsIdentityColorSpace(*space)) return;
				const std::array<double, 3> rgb = org::materials::graph::DecodeToWorking(*space, { colour[0], colour[1], colour[2] });
				std::copy(rgb.begin(), rgb.end(), colour.begin());
			}

			// A link to output `output` of `producer` for a consumer taking `wanted`.
			ProceduralInput Linked(const pxr::UsdShadeShader& producer, const std::string& output, BaseType wanted, const std::string& name) {
				pxr::TfToken id;
				producer.GetShaderId(&id);
				const std::string sid = id.GetString();
				const std::string where = "node '" + producer.GetPrim().GetName().GetString() + "' (" + sid + ")";
				if (sid.rfind("ND_", 0) == 0) return LinkInput(name, MtlxNode(producer, sid), output == "out" ? std::string() : output);
				if (sid == "UsdUVTexture" || sid == "UsdUVTexture_23") return LinkInput(name, TextureOutput(producer, output, wanted, where));
				if (sid.rfind("UsdPrimvarReader_", 0) == 0) return LinkInput(name, PrimvarReader(producer, sid, where));
				if (sid == "UsdTransform2d") return LinkInput(name, Transform2d(producer, where));
				throw Unmapped(where + ": the shader id is not mapped in material networks");
			}

			// Guards the recursion: a node met again while its inputs are read is a cycle.
			struct Visit {
				NetworkReader& r;
				std::string key;
				Visit(NetworkReader& reader, std::string k, const std::string& where) : r(reader), key(std::move(k)) {
					if (!r.m_building.insert(key).second) throw Unmapped(where + ": a cycle through this node");
				}
				~Visit() { r.m_building.erase(key); }
			};

			// A node whose id is a MaterialX definition: that node, each input as the network has it.
			int32_t MtlxNode(const pxr::UsdShadeShader& shader, const std::string& nodedef) {
				const std::string key = shader.GetPath().GetString();
				if (const auto found = m_built.find(key); found != m_built.end()) return found->second;
				const std::string where = "node '" + shader.GetPrim().GetName().GetString() + "' (" + nodedef + ")";
				Visit visit(*this, key, where);
				// A row of the node table, or a function of the library table (a stdlib node MaterialX implements as a graph, or
				// orgmlib's: place2d, tiledimage, ...).
				const org::materials::graph::NodeDefId defId = org::materials::graph::FindNodeDef(nodedef);
				const org::materials::graph::library::LibraryFunctionSignature* function =
					defId == org::materials::graph::kInvalid ? org::materials::graph::library::FindLibraryFunction(nodedef) : nullptr;
				if (defId == org::materials::graph::kInvalid && !function) throw Unmapped(where + ": the node and library tables have no " + nodedef);
				const auto inputType = [&](const std::string& name) {
					if (function) {
						for (const org::materials::graph::library::LibraryFunctionPort& port : function->inputs) {
							if (port.name == name) return port.type;
						}
						return BaseType::Invalid;
					}
					const org::materials::graph::NodeDef& def = org::materials::graph::GetNodeDef(defId);
					const uint32_t k = def.InputIndex(name);
					return k == org::materials::graph::kInvalid ? BaseType::Invalid : def.inputs[k].type;
				};
				ProceduralNode node = Node(shader.GetPrim().GetName().GetString(), nodedef, {});
				for (const pxr::UsdShadeInput& input : shader.GetInputs()) {
					const std::string name = input.GetBaseName().GetString();
					if (std::optional<ProceduralInput> in = Input(input, name, inputType(name), where)) {
						node.inputs.push_back(std::move(*in));
					}
				}
				const int32_t index = Add(std::move(node));
				m_built.emplace(key, index);
				return index;
			}

			// UsdUVTexture as MaterialX's IMP_UsdUVTexture_23: image (colour4: file, fallback, st, wrap modes), times scale, plus bias,
			// then the output: r, g, b, a extracted; rgb combined from r, g and b as the consumer's colour3 or vector3 (a normal
			// takes a vector3), rgba the colour4. sourceColorSpace sRGB reads the file as srgb_texture, raw as data; auto by
			// UsdPreviewSurface's rule from the file's header (UsdTextureReadsSrgb).
			int32_t TextureOutput(const pxr::UsdShadeShader& shader, const std::string& output, BaseType wanted, const std::string& where) {
				const std::string path = shader.GetPath().GetString();
				const std::string base = shader.GetPrim().GetName().GetString();
				const int32_t tail = TextureTail(shader, path, base, where);
				const auto channel = [&](int c) {
					const std::string key = path + "|extract" + std::to_string(c);
					if (const auto found = m_built.find(key); found != m_built.end()) return found->second;
					const int32_t index = Add(Node(base + "_" + "rgba"[c], "ND_extract_color4", { LinkInput("in", tail), ValueInput("index", { double(c) }) }));
					m_built.emplace(key, index);
					return index;
				};
				if (output == "r" || output == "g" || output == "b" || output == "a") {
					return channel(output == "r" ? 0 : output == "g" ? 1 : output == "b" ? 2 : 3);
				}
				if (output == "rgba") return tail;
				if (output != "rgb") throw Unmapped(where + ": no output '" + output + "'");
				const bool vector = wanted == BaseType::Vector3;
				const std::string key = path + (vector ? "|rgb_vector3" : "|rgb_color3");
				if (const auto found = m_built.find(key); found != m_built.end()) return found->second;
				const int32_t r = channel(0), g = channel(1), b = channel(2);
				const int32_t index = Add(Node(base + (vector ? "_xyz" : "_rgb"), vector ? "ND_combine3_vector3" : "ND_combine3_color3",
					{ LinkInput("in1", r), LinkInput("in2", g), LinkInput("in3", b) }));
				m_built.emplace(key, index);
				return index;
			}

			int32_t TextureTail(const pxr::UsdShadeShader& shader, const std::string& path, const std::string& base, const std::string& where) {
				const std::string key = path + "|tail";
				if (const auto found = m_built.find(key); found != m_built.end()) return found->second;
				Visit visit(*this, key, where);
				std::string file;
				if (const pxr::UsdShadeInput in = shader.GetInput(pxr::TfToken("file"))) {
					if (std::optional<ProceduralInput> f = Input(in, "file", BaseType::Filename, where); f && f->hasValue) file = f->text;
					else if (f) throw Unmapped(where + ": a connected file is not mapped");
				}
				const bool srgb = UsdTextureReadsSrgb(shader, file, shader.GetPrim().GetStage());
				std::vector<ProceduralInput> inputs{ TextInput("file", file, srgb ? "srgb_texture" : "") };
				std::vector<double> fallback{ 0.0, 0.0, 0.0, 1.0 };
				if (const pxr::UsdShadeInput in = shader.GetInput(pxr::TfToken("fallback"))) {
					pxr::VtValue v;
					if (in.Get(&v)) {
						if (auto n = Numbers(v); n && n->size() == 4) fallback = *n;
					}
				}
				inputs.push_back(ValueInput("default", fallback));
				if (const pxr::UsdShadeInput in = shader.GetInput(pxr::TfToken("st"))) {
					if (std::optional<ProceduralInput> st = Input(in, "texcoord", BaseType::Vector2, where)) inputs.push_back(std::move(*st));
				}
				for (const auto& [usd, mtlx] : { std::pair{ "wrapS", "uaddressmode" }, std::pair{ "wrapT", "vaddressmode" } }) {
					if (const pxr::UsdShadeInput in = shader.GetInput(pxr::TfToken(usd))) {
						pxr::VtValue v;
						if (in.Get(&v)) {
							const std::string mode = UsdWrapToAddressMode(Text(v).value_or("repeat"));
							if (mode != "periodic") inputs.push_back(TextInput(mtlx, mode));
						}
					}
				}
				int32_t tail = Add(Node(base, "ND_image_color4", std::move(inputs)));
				// A two-channel unsigned texture (BC5, R8G8) has no blue: blue is the unit normal's z from red and green,
				// 0.5 + 0.5 sqrt(max(1 - x^2 - y^2, 0)) with x = 2r - 1, y = 2g - 1, before scale and bias (as the
				// description path reconstructs such a normal).
				if (const auto header = ReadUsdImageHeader(file, shader.GetPrim().GetStage()); header && header->twoChannelUnorm) {
					const auto extract = [&](int c) { return Add(Node(base + "_texel_" + "rgba"[c], "ND_extract_color4", { LinkInput("in", tail), ValueInput("index", { double(c) }) })); };
					const auto signedOf = [&](int32_t channel, const char* name) {
						const int32_t twice = Add(Node(base + "_" + name + "2", "ND_multiply_float", { LinkInput("in1", channel), ValueInput("in2", { 2.0 }) }));
						return Add(Node(base + "_" + name + "s", "ND_subtract_float", { LinkInput("in1", twice), ValueInput("in2", { 1.0 }) }));
					};
					const int32_t r = extract(0), g = extract(1), a = extract(3);
					const int32_t xy = Add(Node(base + "_xy", "ND_combine2_vector2", { LinkInput("in1", signedOf(r, "x")), LinkInput("in2", signedOf(g, "y")) }));
					const int32_t d = Add(Node(base + "_xy2", "ND_dotproduct_vector2", { LinkInput("in1", xy), LinkInput("in2", xy) }));
					const int32_t rest = Add(Node(base + "_z2", "ND_subtract_float", { ValueInput("in1", { 1.0 }), LinkInput("in2", d) }));
					const int32_t clamped = Add(Node(base + "_z2c", "ND_max_float", { LinkInput("in1", rest), ValueInput("in2", { 0.0 }) }));
					const int32_t z = Add(Node(base + "_z", "ND_sqrt_float", { LinkInput("in", clamped) }));
					const int32_t half = Add(Node(base + "_zh", "ND_multiply_float", { LinkInput("in1", z), ValueInput("in2", { 0.5 }) }));
					const int32_t b = Add(Node(base + "_zb", "ND_add_float", { LinkInput("in1", half), ValueInput("in2", { 0.5 }) }));
					tail = Add(Node(base + "_rgz", "ND_combine4_color4", { LinkInput("in1", r), LinkInput("in2", g), LinkInput("in3", b), LinkInput("in4", a) }));
				}
				for (const auto& [usd, nodedef, identity] : { std::tuple{ "scale", "ND_multiply_color4", 1.0 }, std::tuple{ "bias", "ND_add_color4", 0.0 } }) {
					const pxr::UsdShadeInput in = shader.GetInput(pxr::TfToken(usd));
					if (!in) continue;
					pxr::VtValue v;
					if (!in.GetValueProducingAttributes(false).empty() && pxr::UsdShadeOutput::IsOutput(in.GetValueProducingAttributes(false).front())) {
						throw Unmapped(where + ": a connected " + usd + " is not mapped");
					}
					if (!in.Get(&v)) continue;
					const std::optional<std::vector<double>> n = Numbers(v);
					if (!n || n->size() != 4) throw Unmapped(where + ": " + usd + " is not a float4");
					if (std::all_of(n->begin(), n->end(), [&](double x) { return x == identity; })) continue;
					tail = Add(Node(base + "_" + usd, nodedef, { LinkInput("in1", tail), ValueInput("in2", *n) }));
				}
				m_built.emplace(key, tail);
				return tail;
			}

			// UsdPrimvarReader_<type> as MaterialX's IMP_UsdPrimvarReader_<type>: geompropvalue of the primvar.
			int32_t PrimvarReader(const pxr::UsdShadeShader& shader, const std::string& id, const std::string& where) {
				const std::string key = shader.GetPath().GetString();
				if (const auto found = m_built.find(key); found != m_built.end()) return found->second;
				Visit visit(*this, key, where);
				static const std::map<std::string, std::pair<std::string, BaseType>, std::less<>> kReaders{
					{ "UsdPrimvarReader_float", { "ND_geompropvalue_float", BaseType::Float } },
					{ "UsdPrimvarReader_float2", { "ND_geompropvalue_vector2", BaseType::Vector2 } },
					{ "UsdPrimvarReader_float3", { "ND_geompropvalue_vector3", BaseType::Vector3 } },
					{ "UsdPrimvarReader_normal", { "ND_geompropvalue_vector3", BaseType::Vector3 } },
					{ "UsdPrimvarReader_point", { "ND_geompropvalue_vector3", BaseType::Vector3 } },
					{ "UsdPrimvarReader_vector", { "ND_geompropvalue_vector3", BaseType::Vector3 } },
					{ "UsdPrimvarReader_float4", { "ND_geompropvalue_vector4", BaseType::Vector4 } },
					{ "UsdPrimvarReader_int", { "ND_geompropvalue_integer", BaseType::Integer } },
				};
				const auto reader = kReaders.find(id);
				if (reader == kReaders.end()) throw Unmapped(where + ": the primvar reader is not mapped");
				std::vector<ProceduralInput> inputs;
				if (const pxr::UsdShadeInput in = shader.GetInput(pxr::TfToken("varname"))) {
					std::optional<ProceduralInput> name = Input(in, "geomprop", BaseType::String, where);
					if (!name || !name->hasValue) throw Unmapped(where + ": varname is not a value");
					inputs.push_back(std::move(*name));
				}
				if (const pxr::UsdShadeInput in = shader.GetInput(pxr::TfToken("fallback"))) {
					if (std::optional<ProceduralInput> fallback = Input(in, "default", reader->second.second, where)) inputs.push_back(std::move(*fallback));
				}
				const int32_t index = Add(Node(shader.GetPrim().GetName().GetString(), reader->second.first, std::move(inputs)));
				m_built.emplace(key, index);
				return index;
			}

			// UsdTransform2d as MaterialX's IMP_UsdTransform2d (in * scale, rotate2d by -rotation, + translation), on st as USD
			// states it: the importer stores a primvar's texture coordinate as (s, 1 - t) (USDGeometryExtractor) and the host's
			// texcoord returns (u, 1 - v), so a network's texcoord is st already (no flip around the transform).
			int32_t Transform2d(const pxr::UsdShadeShader& shader, const std::string& where) {
				const std::string key = shader.GetPath().GetString();
				if (const auto found = m_built.find(key); found != m_built.end()) return found->second;
				Visit visit(*this, key, where);
				const std::string base = shader.GetPrim().GetName().GetString();
				const auto input = [&](const char* usd, const char* name, BaseType type, std::vector<double> fallback) {
					if (const pxr::UsdShadeInput in = shader.GetInput(pxr::TfToken(usd))) {
						if (std::optional<ProceduralInput> r = Input(in, name, type, where)) return std::move(*r);
					}
					return ValueInput(name, std::move(fallback));
				};
				const int32_t scaled = Add(Node(base + "_applyscale", "ND_multiply_vector2", { input("in", "in1", BaseType::Vector2, { 0.0, 0.0 }),
					input("scale", "in2", BaseType::Vector2, { 1.0, 1.0 }) }));
				const int32_t amount = Add(Node(base + "_invrot", "ND_multiply_float", { ValueInput("in1", { -1.0 }), input("rotation", "in2", BaseType::Float, { 0.0 }) }));
				const int32_t rotated = Add(Node(base + "_applyrot", "ND_rotate2d_vector2", { LinkInput("in", scaled), LinkInput("amount", amount) }));
				const int32_t offset = Add(Node(base + "_applyoffset", "ND_add_vector2", { LinkInput("in1", rotated), input("translation", "in2", BaseType::Vector2, { 0.0, 0.0 }) }));
				m_built.emplace(key, offset);
				return offset;
			}

			ProceduralGraph m_g;
			std::map<std::string, int32_t> m_built;
			std::set<std::string> m_building;
		};

		// The shader that produces the material's surface: the mtlx render context's output, else the universal one.
		pxr::UsdShadeShader SurfaceShader(const pxr::UsdShadeMaterial& material) {
			for (const pxr::TfToken& context : { kMtlxContext, pxr::UsdShadeTokens->universalRenderContext }) {
				const pxr::UsdShadeOutput output = material.GetSurfaceOutput(context);
				if (!output) continue;
				const pxr::UsdShadeAttributeVector sources = output.GetValueProducingAttributes(true);
				if (sources.empty()) continue;
				if (pxr::UsdShadeShader shader(sources.front().GetPrim()); shader) return shader;
			}
			return pxr::UsdShadeShader();
		}

		// The value a shader's input states itself, `fallback` when it has none. A connected input has no value of its own.
		std::vector<double> OwnValue(const pxr::UsdShadeShader& shader, const char* name, std::vector<double> fallback) {
			const pxr::UsdShadeInput in = shader.GetInput(pxr::TfToken(name));
			if (!in) return fallback;
			const std::string where = "its displacement's " + shader.GetPrim().GetName().GetString() + " " + name;
			if (in.HasConnectedSource()) throw Unmapped(where + " is connected");
			pxr::VtValue v;
			if (!in.Get(&v)) return fallback;
			std::optional<std::vector<double>> n = Numbers(v);
			if (!n || n->size() != fallback.size()) throw Unmapped(where + " is not of its type");
			return std::move(*n);
		}

		// ReadMaterialNetworkDisplacement, throwing Unmapped for a displacement that is not a height texture.
		std::optional<MaterialNetworkDisplacement> NetworkDisplacement(const pxr::UsdShadeMaterial& material) {
			const pxr::UsdShadeShader surface = SurfaceShader(material);
			if (!surface) return std::nullopt;
			const auto idOf = [](const pxr::UsdShadeShader& shader) {
				pxr::TfToken id;
				shader.GetShaderId(&id);
				return id.GetString();
			};
			pxr::UsdAttribute source;       // the texture's output
			pxr::UsdShadeShader statedBy;   // the shader whose displacement input states it
			double amount = 1.0;
			for (const pxr::UsdShadeOutput& output : material.GetDisplacementOutputs()) {
				if (!output.HasConnectedSource()) continue;
				if (output.GetBaseName() != pxr::TfToken("displacement")) {
					throw Unmapped("its displacement is the output of a render context, " + output.GetFullName().GetString());
				}
				const pxr::UsdShadeAttributeVector sources = output.GetValueProducingAttributes(true);
				const pxr::UsdShadeShader producer = sources.empty() ? pxr::UsdShadeShader() : pxr::UsdShadeShader(sources.front().GetPrim());
				if (!producer) throw Unmapped("its displacement output connects to no shader");
				const std::string id = idOf(producer);
				if (id == "UsdUVTexture") {
					source = sources.front();
				} else if (id == "ND_displacement_float") {
					statedBy = producer;
					amount = OwnValue(producer, "scale", { 1.0 })[0];
				} else if (producer.GetPrim() == surface.GetPrim() && (id == "UsdPreviewSurface" || id == kPreviewSurfaceDef)) {
					statedBy = producer;
				} else {
					throw Unmapped("its displacement output is node '" + producer.GetPrim().GetName().GetString() + "' (" + id +
						"), not a height texture's");
				}
			}
			const bool terminal = source || statedBy;
			if (!terminal) {
				const std::string id = idOf(surface);
				if (id != "UsdPreviewSurface" && id != kPreviewSurfaceDef) return std::nullopt;
				statedBy = surface;
			}
			if (statedBy) {
				const pxr::UsdShadeInput input = statedBy.GetInput(pxr::TfToken("displacement"));
				const pxr::UsdShadeAttributeVector sources = input ? input.GetValueProducingAttributes(false) : pxr::UsdShadeAttributeVector();
				if (sources.empty() || !pxr::UsdShadeOutput::IsOutput(sources.front())) {
					float value = 0.0f;
					const bool stated = !sources.empty() && sources.front().Get(&value) && value != 0.0f;
					if (!terminal && !stated && !(input && input.HasConnectedSource())) return std::nullopt;
					throw Unmapped(stated ? "its displacement is a constant, not a height texture" : "its displacement output is connected but reads no height texture");
				}
				source = sources.front();
			}

			const pxr::UsdShadeShader texture(source.GetPrim());
			const std::string id = texture ? idOf(texture) : std::string();
			if (id != "UsdUVTexture") {
				throw Unmapped("its displacement is node '" + source.GetPrim().GetName().GetString() + "' (" + id + "), not a height texture");
			}
			if (const std::string channel = pxr::UsdShadeOutput(source).GetBaseName().GetString(); channel != "r") {
				throw Unmapped("its displacement reads channel '" + channel + "' of its texture, not r");
			}
			MaterialNetworkDisplacement result;
			if (const pxr::UsdShadeInput file = texture.GetInput(pxr::TfToken("file"))) {
				if (file.HasConnectedSource()) throw Unmapped("its displacement texture's file is connected");
				pxr::VtValue v;
				if (file.Get(&v)) result.file = Text(v).value_or(std::string());
			}
			if (result.file.empty()) throw Unmapped("its displacement texture names no file");
			// The atlas bake places the height map by a texture coordinate set alone.
			if (const pxr::UsdShadeInput st = texture.GetInput(pxr::TfToken("st")); st && st.HasConnectedSource()) {
				const pxr::UsdShadeAttributeVector sources = st.GetValueProducingAttributes(true);
				const pxr::UsdShadeShader reader = sources.empty() ? pxr::UsdShadeShader() : pxr::UsdShadeShader(sources.front().GetPrim());
				if (!reader || idOf(reader) != "UsdPrimvarReader_float2") throw Unmapped("its displacement texture is not placed by a primvar alone");
			}
			result.srgb = UsdTextureReadsSrgb(texture, result.file, material.GetPrim().GetStage());
			result.scale = static_cast<float>(amount * OwnValue(texture, "scale", { 1.0, 1.0, 1.0, 1.0 })[0]);
			result.bias = static_cast<float>(amount * OwnValue(texture, "bias", { 0.0, 0.0, 0.0, 0.0 })[0]);
			if (!std::isfinite(result.scale) || !std::isfinite(result.bias) || result.scale <= 0.0f) {
				throw Unmapped("its displacement's scale is not above 0");
			}
			return result;
		}

	} // namespace

	std::optional<MaterialNetworkDisplacement> ReadMaterialNetworkDisplacement(const pxr::UsdShadeMaterial& material, std::string* why) {
		if (why) why->clear();
		if (!material) return std::nullopt;
		try {
			return NetworkDisplacement(material);
		} catch (const Unmapped& e) {
			if (why) *why = e.what();
			return std::nullopt;
		}
	}

	void ApplyMaterialNetworkDisplacement(const MaterialNetworkDisplacement& displacement, MaterialDescription& row) {
		row.enableGeometricDisplacement = true;
		row.geometricDisplacementMin = displacement.bias;
		row.geometricDisplacementMax = displacement.bias + displacement.scale;
	}

	std::optional<MaterialGraphSource> ReadMaterialNetwork(const pxr::UsdShadeMaterial& material, std::string* why) {
		const auto refuse = [&](std::string reason) -> std::optional<MaterialGraphSource> {
			if (why) *why = std::move(reason);
			return std::nullopt;
		};
		if (why) why->clear();
		if (!material) return std::nullopt;
		if (CarriesBrniflyMetadata(material.GetPrim())) return std::nullopt; // SARP's content keeps its descriptions (W139)
		const pxr::UsdShadeShader shader = SurfaceShader(material);
		if (!shader) return std::nullopt;

		// A MaterialX document named by the shader's source asset.
		pxr::TfToken implementation = shader.GetImplementationSource();
		if (implementation == pxr::UsdShadeTokens->sourceAsset) {
			pxr::SdfAssetPath asset;
			if (!shader.GetSourceAsset(&asset, kMtlxContext)) return std::nullopt;
			MaterialGraphSource source;
			source.kind = MaterialGraphSourceKind::Document;
			source.document = asset.GetResolvedPath();
			if (source.document.empty() && !asset.GetAssetPath().empty()) {
				source.document = material.GetPrim().GetStage()->ResolveIdentifierToEditTarget(asset.GetAssetPath());
			}
			if (source.document.empty()) return refuse("its MaterialX document '" + asset.GetAssetPath() + "' does not resolve");
			pxr::TfToken sub;
			shader.GetSourceAssetSubIdentifier(&sub, kMtlxContext);
			source.documentMaterial = sub.GetString();
			return source;
		}

		pxr::TfToken id;
		if (!shader.GetShaderId(&id)) return std::nullopt;
		std::string nodedef = id.GetString();
		if (nodedef == "UsdPreviewSurface") nodedef = std::string(kPreviewSurfaceDef);
		const org::materials::graph::SurfaceShader kind = org::materials::graph::RecogniseSurfaceShader(nodedef);
		if (kind == org::materials::graph::SurfaceShader::None) return std::nullopt; // not a standard surface shader: the description path's
		// A height texture displaces through the row; any other displacement keeps the description path.
		std::string displacementReason;
		const std::optional<MaterialNetworkDisplacement> displacement = ReadMaterialNetworkDisplacement(material, &displacementReason);
		if (!displacementReason.empty()) return refuse(std::move(displacementReason));

		MaterialGraphSource source;
		source.kind = MaterialGraphSourceKind::Network;
		source.displacement = displacement.has_value();
		try {
			NetworkReader reader(material.GetPrim().GetPath().GetString());
			reader.Surface(shader, nodedef, source.displacement);
			source.network = reader.Take();
		} catch (const Unmapped& e) {
			return refuse(e.what());
		}
		source.shaderNode = 0;
		if (std::string check = org::materials::graph::CheckSurfaceNetwork(source.network, 0); !check.empty()) return refuse(std::move(check));
		if (displacement) {
			// A program names a texture by its file, so one file is read in one colour space.
			for (const MaterialNetworkImage& image : MaterialNetworkImages(source.network)) {
				if (image.file == displacement->file && image.srgb != displacement->srgb) {
					return refuse("its displacement reads '" + image.file + "' in another colour space than its surface");
				}
			}
		}
		return source;
	}

	namespace {
		const ProceduralInput* FindInput(const ProceduralNode& node, std::string_view name) {
			const auto in = std::find_if(node.inputs.begin(), node.inputs.end(), [&](const ProceduralInput& i) { return i.name == name; });
			return in == node.inputs.end() ? nullptr : &*in;
		}

		// The channel an extract node takes; -1 for any other node.
		int ExtractedChannel(const ProceduralNode& node) {
			if (node.nodedef != "ND_extract_color4") return -1;
			const ProceduralInput* index = FindInput(node, "index");
			return index && index->hasValue && !index->value.empty() ? static_cast<int>(index->value[0]) : -1;
		}

		// Whether the network reads only the red channel of its node `image`.
		bool ReadsRedOnly(const org::materials::graph::ProceduralGraph& network, size_t image) {
			if (network.nodes[image].nodedef == "ND_image_float") return true;
			const auto links = [&](const auto& link) { return link.node == static_cast<int32_t>(image); };
			if (std::any_of(network.outputs.begin(), network.outputs.end(), links)) return false;
			return std::all_of(network.nodes.begin(), network.nodes.end(), [&](const ProceduralNode& node) {
				return std::none_of(node.inputs.begin(), node.inputs.end(), links) || ExtractedChannel(node) == 0;
			});
		}

		// What keeps ReadMaterialNetworkCutOut from following a network.
		struct NotRead : std::runtime_error {
			using std::runtime_error::runtime_error;
		};
		std::string NodeLabel(const ProceduralNode& node) { return "'" + node.name + "' (" + node.nodedef + ")"; }

		bool IsLinked(const org::materials::graph::ProceduralGraph& network, const ProceduralInput* in) {
			return in && in->node >= 0 && static_cast<size_t>(in->node) < network.nodes.size();
		}

		const ProceduralNode& LinkedNode(const org::materials::graph::ProceduralGraph& network, const ProceduralInput& in) {
			if (!in.output.empty() && in.output != "out") throw NotRead("an output of " + NodeLabel(network.nodes[in.node]));
			return network.nodes[static_cast<size_t>(in.node)];
		}

		// The number of nodedef "ND_<operation>_<type>[FA]"; false for any other operation.
		bool Is(const ProceduralNode& node, std::string_view operation) {
			return node.nodedef.size() > operation.size() + 4u && node.nodedef.starts_with("ND_") &&
				std::string_view(node.nodedef).substr(3u, operation.size()) == operation && node.nodedef[operation.size() + 3u] == '_';
		}

		// An input's value, stated or made of stated ones; nullopt when it depends on the surface.
		std::optional<std::vector<double>> ConstantValue(const org::materials::graph::ProceduralGraph& network, const ProceduralInput* in, size_t depth = 0) {
			if (!in || depth > network.nodes.size()) return std::nullopt;
			if (in->node < 0) return in->hasValue && !in->value.empty() ? std::optional(in->value) : std::nullopt;
			if (!IsLinked(network, in)) return std::nullopt;
			const ProceduralNode& node = LinkedNode(network, *in);
			if (Is(node, "constant") || Is(node, "dot")) return ConstantValue(network, FindInput(node, Is(node, "dot") ? "in" : "value"), depth + 1u);
			const bool multiply = Is(node, "multiply"), add = Is(node, "add"), subtract = Is(node, "subtract");
			if (!multiply && !add && !subtract) return std::nullopt;
			const auto left = ConstantValue(network, FindInput(node, "in1"), depth + 1u), right = ConstantValue(network, FindInput(node, "in2"), depth + 1u);
			if (!left || !right) return std::nullopt;
			std::vector<double> value(std::max(left->size(), right->size()));
			for (size_t i = 0; i < value.size(); ++i) {
				const double l = (*left)[std::min(i, left->size() - 1u)], r = (*right)[std::min(i, right->size() - 1u)];
				value[i] = multiply ? l * r : add ? l + r : l - r;
			}
			return value;
		}

		// A node of two inputs of which one is constant: that one's value, whether it is the first, and the other.
		struct WithConstant {
			std::vector<double> value;
			bool first = false;
			const ProceduralInput* other = nullptr;
			double At(int component) const { return value[std::min(static_cast<size_t>(std::max(component, 0)), value.size() - 1u)]; }
		};
		WithConstant ReadWithConstant(const org::materials::graph::ProceduralGraph& network, const ProceduralNode& node) {
			const ProceduralInput* left = FindInput(node, "in1");
			const ProceduralInput* right = FindInput(node, "in2");
			if (auto value = ConstantValue(network, right)) return { std::move(*value), false, left };
			if (auto value = ConstantValue(network, left)) return { std::move(*value), true, right };
			throw NotRead("the inputs of " + NodeLabel(node));
		}

		// Where an image node reads its texture, from the coordinates the mesh stores.
		void ReadImageCoordinates(const org::materials::graph::ProceduralGraph& network, const ProceduralNode& image, br::import::AlphaCoverage& lookup) {
			// The texture's (s, t) = m x + b, x the coordinates at the node reached.
			double m[2][2] = { { 1.0, 0.0 }, { 0.0, 1.0 } }, b[2] = { 0.0, 0.0 };
			const auto offset = [&](const std::vector<double>& by, double sign) {
				if (by.size() < 2u) throw NotRead("an offset of its coordinates");
				for (int i = 0; i < 2; ++i) b[i] += sign * (m[i][0] * by[0] + m[i][1] * by[1]);
			};
			const auto transform = [&](double xx, double xy, double yx, double yy) {
				for (auto& row : m) {
					const double x = row[0], y = row[1];
					row[0] = x * xx + y * yx;
					row[1] = x * xy + y * yy;
				}
			};
			const ProceduralInput* in = FindInput(image, "texcoord");
			for (size_t steps = 0; IsLinked(network, in); ++steps) {
				const ProceduralNode& node = LinkedNode(network, *in);
				if (node.nodedef == "ND_texcoord_vector2") {
					const ProceduralInput* index = FindInput(node, "index");
					const auto set = index ? ConstantValue(network, index) : std::vector<double>{ 0.0 };
					if (!set) throw NotRead("the set of " + NodeLabel(node));
					lookup.uvSet = static_cast<std::uint32_t>(std::max((*set)[0], 0.0));
					in = nullptr;
				}
				else if (steps > network.nodes.size()) {
					throw NotRead("its coordinates");
				}
				else if (Is(node, "add") || Is(node, "subtract") || Is(node, "multiply")) {
					const WithConstant of = ReadWithConstant(network, node);
					if (Is(node, "multiply")) transform(of.At(0), 0.0, 0.0, of.At(1));
					else if (Is(node, "subtract") && of.first) { offset({ of.At(0), of.At(1) }, 1.0); transform(-1.0, 0.0, 0.0, -1.0); }
					else offset({ of.At(0), of.At(1) }, Is(node, "add") ? 1.0 : -1.0);
					in = of.other;
				}
				else if (Is(node, "rotate2d")) {
					// MaterialX's mx_rotate_vector2, in degrees.
					const ProceduralInput* amount = FindInput(node, "amount");
					const auto degrees = amount ? ConstantValue(network, amount) : std::vector<double>{ 0.0 };
					if (!degrees) throw NotRead("the angle of " + NodeLabel(node));
					const double radians = (*degrees)[0] * 3.14159265358979323846 / 180.0;
					transform(std::cos(radians), std::sin(radians), -std::sin(radians), std::cos(radians));
					in = FindInput(node, "in");
				}
				else {
					throw NotRead("its coordinates from " + NodeLabel(node));
				}
			}
			if (in && in->hasValue) throw NotRead("its coordinates, which are constant");
			lookup.voxelsKeepUvSet = lookup.uvSet != 0u && std::ranges::all_of(network.nodes, [&](const ProceduralNode& node) {
				if (node.nodedef != "ND_texcoord_vector2") return true;
				const ProceduralInput* index = FindInput(node, "index");
				const auto set = index ? ConstantValue(network, index) : std::vector<double>{ 0.0 };
				return set && (*set)[0] == lookup.uvSet;
			});
			// A mesh stores (s, 1 - t), and a texture's first row is t = 1.
			lookup.uvScale = { static_cast<float>(m[0][0]), static_cast<float>(m[1][1]) };
			lookup.uvSkew = { static_cast<float>(0.0 - m[0][1]), static_cast<float>(0.0 - m[1][0]) };
			lookup.uvOffset = { static_cast<float>(m[0][1] + b[0]), static_cast<float>(1.0 - m[1][1] - b[1]) };

			for (const auto& [name, axis] : { std::pair{ "uaddressmode", std::uint8_t{ 2 } }, std::pair{ "vaddressmode", std::uint8_t{ 1 } } }) {
				const ProceduralInput* mode = FindInput(image, name);
				if (!mode || mode->text.empty() || mode->text == "periodic") continue;
				if (mode->text == "mirror") {
					lookup.mirror |= axis;
				}
				else {
					lookup.textureClampMode &= static_cast<std::uint8_t>(~axis);
					if (mode->text == "constant") lookup.border |= axis;
				}
			}
		}
	} // namespace

	std::optional<MaterialNetworkCutOut> ReadMaterialNetworkCutOut(const org::materials::graph::ProceduralGraph& network) {
		if (network.nodes.empty()) return std::nullopt;
		const ProceduralNode& surface = network.nodes[0];
		const ProceduralInput* opacity = nullptr;
		const ProceduralInput* threshold = nullptr;
		double cutoff = 0.0;
		if (surface.nodedef == kPreviewSurfaceDef) {
			threshold = FindInput(surface, "opacityThreshold");
			opacity = FindInput(surface, "opacity");
			if (!threshold) return std::nullopt;
		}
		else if (surface.nodedef == "ND_gltf_pbr_surfaceshader") {
			const ProceduralInput* mode = FindInput(surface, "alpha_mode");
			if (!mode || !mode->hasValue || mode->value.empty() || mode->value[0] != 1.0) return std::nullopt; // mask
			threshold = FindInput(surface, "alpha_cutoff");
			opacity = FindInput(surface, "alpha");
			cutoff = 0.5;
		}
		if (!IsLinked(network, opacity)) return std::nullopt; // the surface is drawn whole or not at all

		MaterialNetworkCutOut result;
		try {
			if (threshold) {
				const auto stated = ConstantValue(network, threshold);
				if (!stated) throw NotRead("its opacity threshold");
				cutoff = (*stated)[0];
			}
			if (!(cutoff > 0.0)) return std::nullopt; // not a test
			// The opacity = scale x + bias, x the component of the node reached.
			double scale = 1.0, bias = 0.0;
			int component = -1; // of a scalar
			const ProceduralInput* in = opacity;
			for (size_t steps = 0; result.file.empty(); ++steps) {
				if (!IsLinked(network, in) || steps > network.nodes.size()) throw NotRead("its opacity, which no image gives");
				const ProceduralNode& node = LinkedNode(network, *in);
				if (Is(node, "image")) {
					const std::string_view type = std::string_view(node.nodedef).substr(9u);
					if (type != "float" && component < 0) throw NotRead("the channels of " + NodeLabel(node));
					const ProceduralInput* file = FindInput(node, "file");
					if (!file || file->text.empty()) throw NotRead("the file of " + NodeLabel(node));
					result.node = static_cast<size_t>(in->node);
					result.file = file->text;
					result.channel = static_cast<std::uint8_t>(std::max(component, 0));
					double tested = scale != 0.0 ? (cutoff - bias) / scale : 0.0;
					// Outside a texture with constant addressing the program reads the node's default.
					const ProceduralInput* outside = FindInput(node, "default");
					const double borderValue = outside && outside->hasValue && !outside->value.empty()
						? outside->value[std::min(static_cast<size_t>(result.channel), outside->value.size() - 1u)] : 0.0;
					result.lookup.borderDrawn = scale * borderValue + bias >= cutoff;
					if (result.channel < 3u && !file->colorspace.empty()) {
						const auto space = org::materials::graph::ParseColorSpace(file->colorspace);
						const bool srgb = space == org::materials::graph::ColorSpace::SrgbRec709;
						if (!srgb && space != org::materials::graph::ColorSpace::Data && space != org::materials::graph::kWorkingColorSpace) {
							throw NotRead("the colour space of " + NodeLabel(node));
						}
						if (srgb && tested > 0.0) tested = tested <= 0.0031308 ? tested * 12.92 : 1.055 * std::pow(tested, 1.0 / 2.4) - 0.055;
					}
					result.drawnBelow = scale < 0.0;
					// The first value that passes, or the last one.
					result.reference = AlphaCoverageReference(true, static_cast<float>(result.drawnBelow ? tested - 0.5 / 255.0 : tested));
					ReadImageCoordinates(network, node, result.lookup);
				}
				else if (Is(node, "extract")) {
					const auto index = ConstantValue(network, FindInput(node, "index"));
					if (component >= 0 || !index) throw NotRead("the channel of " + NodeLabel(node));
					component = static_cast<int>((*index)[0]);
					in = FindInput(node, "in");
				}
				else if (Is(node, "combine2") || Is(node, "combine3") || Is(node, "combine4")) {
					const ProceduralInput* part = component < 0 ? nullptr : FindInput(node, "in" + std::to_string(component + 1));
					if (!part) throw NotRead("the channels of " + NodeLabel(node));
					component = -1;
					in = part;
				}
				else if (Is(node, "dot")) {
					in = FindInput(node, "in");
				}
				else if (Is(node, "invert")) {
					const ProceduralInput* amount = FindInput(node, "amount");
					const auto from = amount ? ConstantValue(network, amount) : std::vector<double>{ 1.0 };
					if (!from) throw NotRead("the amount of " + NodeLabel(node));
					bias += scale * WithConstant{ *from }.At(component);
					scale = -scale;
					in = FindInput(node, "in");
				}
				else if (Is(node, "multiply") || Is(node, "add") || Is(node, "subtract")) {
					const WithConstant of = ReadWithConstant(network, node);
					const double value = of.At(component);
					if (Is(node, "multiply")) {
						scale *= value;
					}
					else if (Is(node, "subtract") && of.first) {
						bias += scale * value;
						scale = -scale;
					}
					else {
						bias += (Is(node, "add") ? scale : -scale) * value;
					}
					in = of.other;
				}
				else {
					throw NotRead("its opacity from " + NodeLabel(node));
				}
			}
		} catch (const NotRead& e) {
			result.unread = e.what();
		}
		return result;
	}

	std::vector<MaterialNetworkImage> MaterialNetworkImages(const org::materials::graph::ProceduralGraph& network) {
		std::vector<MaterialNetworkImage> images;
		ProceduralGraph files = network; // the visitor takes the graph to edit
		org::materials::graph::VisitProceduralFiles(files, [&](ProceduralInput& in, org::materials::graph::ColorSpace space) {
			if (in.text.empty()) return;
			const bool srgb = space == org::materials::graph::ColorSpace::SrgbRec709;
			const auto same = [&](const MaterialNetworkImage& i) { return i.file == in.text && i.srgb == srgb; };
			if (std::none_of(images.begin(), images.end(), same)) images.push_back({ .file = in.text, .srgb = srgb, .redOnly = true });
		});
		const std::optional<MaterialNetworkCutOut> cutOut = ReadMaterialNetworkCutOut(network);
		for (size_t i = 0; i < network.nodes.size(); ++i) {
			const ProceduralInput* file = FindInput(network.nodes[i], "file");
			if (!file || file->text.empty()) continue;
			const bool redOnly = ReadsRedOnly(network, i);
			for (MaterialNetworkImage& image : images) {
				if (image.file != file->text) continue;
				image.redOnly = image.redOnly && redOnly;
				if (cutOut && !cutOut->file.empty() && cutOut->node == i && cutOut->channel == 3u && !cutOut->drawnBelow) image.alphaCoverageReference = cutOut->reference;
			}
		}
		return images;
	}

	void BindNetworkUvSets(org::materials::graph::ProceduralGraph& network, const std::vector<std::string>& uvSetNames) {
		for (ProceduralNode& node : network.nodes) {
			if (node.nodedef != "ND_geompropvalue_vector2") continue;
			const auto geomprop = std::find_if(node.inputs.begin(), node.inputs.end(), [](const ProceduralInput& in) { return in.name == "geomprop"; });
			if (geomprop == node.inputs.end() || !geomprop->hasValue) continue;
			const auto set = std::find(uvSetNames.begin(), uvSetNames.end(), geomprop->text);
			if (set == uvSetNames.end()) continue;
			node.nodedef = "ND_texcoord_vector2";
			node.inputs = { ValueInput("index", { static_cast<double>(set - uvSetNames.begin()) }) };
		}
	}

	std::vector<std::string> MaterialNetworkStreams(const org::materials::graph::ProceduralGraph& network) {
		std::vector<std::string> streams;
		for (const ProceduralNode& node : network.nodes) {
			if (node.nodedef.rfind("ND_geompropvalue_", 0) != 0) continue;
			for (const ProceduralInput& in : node.inputs) {
				if (in.name == "geomprop" && in.hasValue && !in.text.empty() &&
					std::find(streams.begin(), streams.end(), in.text) == streams.end()) {
					streams.push_back(in.text);
				}
			}
		}
		return streams;
	}

} // namespace USDLoader
