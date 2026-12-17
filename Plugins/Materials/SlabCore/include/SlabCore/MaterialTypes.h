#pragma once

// Types and values of the material graph IR (docs/material/Materials_Graph_IR.md; Materials_Overhaul_Plan.md §3.1;
// Materials_Language_Reference.md §1.3 and §2.1). The type names are MaterialX's, so a loader maps a document's types one
// to one. Values are held at f64 for the reference interpreter; the generated HLSL evaluates them at f32.

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace slab::mg {

	inline constexpr uint32_t kInvalid = 0xffffffffu;

	enum class BaseType : uint8_t {
		Boolean = 0,
		Integer,
		Float,
		Color3,
		Color4,
		Vector2,
		Vector3,
		Vector4,
		Matrix33,
		Matrix44,
		String,
		Filename, // a 2D texture handle: a binding role of the program (language reference §1.1 rule 3, §3.8)
		Surface,  // brlib's brsurface: a closure or a surface operator's result
		Material, // br_material's output
		// Texture handles beyond 2D (plan §3.1). brlib has no type names for them yet (brlib README, Open); the IR reserves them
		// so handles are values a custom node can take.
		TextureArray,
		Texture3D,
		TextureCube,
		Invalid,
	};

	// MaterialX's name ("float", "color3", ...; "brsurface" for Surface, "material"; brlib's brtexture2darray, brtexture3d and
	// brtexturecube for the handle types beyond 2D, W103).
	const char* TypeName(BaseType type);
	BaseType ParseType(std::string_view name);
	// The number of float components of a float-valued type (1 to 16, matrices row-major), 0 for any other type.
	uint32_t FloatComponents(BaseType type);
	inline bool IsFloatValued(BaseType type) { return FloatComponents(type) != 0; }
	inline bool IsMatrix(BaseType type) { return type == BaseType::Matrix33 || type == BaseType::Matrix44; }
	inline bool IsTextureHandle(BaseType type) {
		return type == BaseType::Filename || type == BaseType::TextureArray || type == BaseType::Texture3D || type == BaseType::TextureCube;
	}

	// The space a position or direction is expressed in (MaterialX's space names; plan §3.1). None: not a geometric quantity, or
	// a constant valid in any space.
	enum class Space : uint8_t {
		None = 0,
		Object,
		World,
		Tangent,
		Model,
	};
	const char* SpaceName(Space space); // "none", "object", "world", "tangent", "model"
	std::optional<Space> ParseSpace(std::string_view name);

	struct ValueType {
		BaseType base = BaseType::Invalid;
		Space space = Space::None;
		bool operator==(const ValueType&) const = default;
	};
	std::string FormatType(ValueType type); // "vector3" or "vector3 (world)"

	// The colour spaces of MaterialX 1.39's specification table, with the deprecated names as aliases (language reference §1.3).
	// The rendering (working) space is LinRec709. A colour value inside the graph is always in the working space: constants are
	// converted at load; a node that reads encoded data (image, geomcolor, geompropvalue, br_external) carries the space its
	// data is in, and decoding to the working space is part of that node.
	enum class ColorSpace : uint8_t {
		Data = 0,     // "data", alias "none", "raw": no conversion
		LinRec709,    // lin_rec709_scene (lin_rec709): the working space
		SrgbRec709,   // srgb_rec709_scene (srgb_texture)
		G24Rec709,    // g24_rec709_scene (rec709_display)
		G22Rec709,    // g22_rec709_scene (g22_rec709)
		G18Rec709,    // g18_rec709_scene (g18_rec709)
		LinAp1,       // lin_ap1_scene (acescg, lin_ap1)
		SrgbAp1,      // srgb_ap1_scene
		G22Ap1,       // g22_ap1_scene (g22_ap1)
		LinAp0,       // lin_ap0_scene
		LinP3D65,     // lin_p3d65_scene (lin_displayp3)
		SrgbP3D65,    // srgb_p3d65_scene (srgb_displayp3)
		LinRec2020,   // lin_rec2020_scene
		LinAdobeRgb,  // lin_adobergb_scene (lin_adobergb)
		G22AdobeRgb,  // g22_adobergb_scene (adobergb)
		LinCieXyzD65, // lin_ciexyzd65_scene
	};
	inline constexpr ColorSpace kWorkingColorSpace = ColorSpace::LinRec709;
	const char* ColorSpaceName(ColorSpace space); // the 1.39 scene-referred name
	// nullopt for an unknown name: a load error for the material (language reference §1.3).
	std::optional<ColorSpace> ParseColorSpace(std::string_view name);
	// Whether decoding is the identity (the working space or data).
	inline bool IsIdentityColorSpace(ColorSpace space) { return space == ColorSpace::Data || space == ColorSpace::LinRec709; }
	// Decodes RGB from `space` to the working space, as MaterialX's cmlib does (its constants and matrices, in f64).
	std::array<double, 3> DecodeToWorking(ColorSpace space, std::array<double, 3> rgb);

	// A literal value. Float-valued types use f (matrices row-major: f[row * n + column]); integer i; boolean b; string and
	// filename s. A Surface literal is the empty surface (brlib's value=""): no closures, coverage 0.
	struct Value {
		BaseType type = BaseType::Invalid;
		std::array<double, 16> f{};
		int32_t i = 0;
		bool b = false;
		std::string s;

		static Value Of(BaseType type);
		static Value Float(double v);
		static Value Integer(int32_t v);
		static Value Boolean(bool v);
		static Value Color3(double r, double g, double b);
		static Value Color4(double r, double g, double b, double a);
		static Value Vector2(double x, double y);
		static Value Vector3(double x, double y, double z);
		static Value Vector4(double x, double y, double z, double w);
		static Value String(std::string v);
		static Value Filename(std::string v);
		static Value EmptySurface();
		static Value Identity(BaseType matrixType);
		// A float-valued type with every component v (a scalar broadcast).
		static Value Splat(BaseType type, double v);

		uint32_t Components() const { return FloatComponents(type); }
		bool operator==(const Value&) const = default;
	};

	// MaterialX value strings: "0.5", "1, 0, 0", "true", an integer, a string as is. nullopt when the text does not parse or has
	// the wrong number of components.
	std::optional<Value> ParseValue(BaseType type, std::string_view text);
	std::string FormatValue(const Value& value);

} // namespace slab::mg
