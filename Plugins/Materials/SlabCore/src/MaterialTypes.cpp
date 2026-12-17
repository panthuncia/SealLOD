#include "SlabCore/MaterialTypes.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <vector>

namespace slab::mg {

	namespace {
		struct TypeNameRow {
			BaseType type;
			const char* name;
			uint32_t components;
		};
		constexpr TypeNameRow kTypeNames[] = {
			{ BaseType::Boolean, "boolean", 0 },
			{ BaseType::Integer, "integer", 0 },
			{ BaseType::Float, "float", 1 },
			{ BaseType::Color3, "color3", 3 },
			{ BaseType::Color4, "color4", 4 },
			{ BaseType::Vector2, "vector2", 2 },
			{ BaseType::Vector3, "vector3", 3 },
			{ BaseType::Vector4, "vector4", 4 },
			{ BaseType::Matrix33, "matrix33", 9 },
			{ BaseType::Matrix44, "matrix44", 16 },
			{ BaseType::String, "string", 0 },
			{ BaseType::Filename, "filename", 0 },
			{ BaseType::Surface, "brsurface", 0 },
			{ BaseType::Material, "material", 0 },
			{ BaseType::TextureArray, "brtexture2darray", 0 },
			{ BaseType::Texture3D, "brtexture3d", 0 },
			{ BaseType::TextureCube, "brtexturecube", 0 },
		};

		struct ColorSpaceRow {
			ColorSpace space;
			const char* name;
		};
		// The first row of each space is its 1.39 name; later rows are MaterialX's deprecated aliases.
		constexpr ColorSpaceRow kColorSpaces[] = {
			{ ColorSpace::Data, "data" },
			{ ColorSpace::Data, "none" },
			{ ColorSpace::Data, "raw" },
			{ ColorSpace::LinRec709, "lin_rec709_scene" },
			{ ColorSpace::LinRec709, "lin_rec709" },
			{ ColorSpace::SrgbRec709, "srgb_rec709_scene" },
			{ ColorSpace::SrgbRec709, "srgb_texture" },
			{ ColorSpace::G24Rec709, "g24_rec709_scene" },
			{ ColorSpace::G24Rec709, "rec709_display" },
			{ ColorSpace::G22Rec709, "g22_rec709_scene" },
			{ ColorSpace::G22Rec709, "g22_rec709" },
			{ ColorSpace::G18Rec709, "g18_rec709_scene" },
			{ ColorSpace::G18Rec709, "g18_rec709" },
			{ ColorSpace::LinAp1, "lin_ap1_scene" },
			{ ColorSpace::LinAp1, "acescg" },
			{ ColorSpace::LinAp1, "lin_ap1" },
			{ ColorSpace::SrgbAp1, "srgb_ap1_scene" },
			{ ColorSpace::G22Ap1, "g22_ap1_scene" },
			{ ColorSpace::G22Ap1, "g22_ap1" },
			{ ColorSpace::LinAp0, "lin_ap0_scene" },
			{ ColorSpace::LinP3D65, "lin_p3d65_scene" },
			{ ColorSpace::LinP3D65, "lin_displayp3" },
			{ ColorSpace::SrgbP3D65, "srgb_p3d65_scene" },
			{ ColorSpace::SrgbP3D65, "srgb_displayp3" },
			{ ColorSpace::LinRec2020, "lin_rec2020_scene" },
			{ ColorSpace::LinAdobeRgb, "lin_adobergb_scene" },
			{ ColorSpace::LinAdobeRgb, "lin_adobergb" },
			{ ColorSpace::G22AdobeRgb, "g22_adobergb_scene" },
			{ ColorSpace::G22AdobeRgb, "adobergb" },
			{ ColorSpace::LinCieXyzD65, "lin_ciexyzd65_scene" },
		};

		using Matrix3 = std::array<double, 9>; // row-major; out_j = sum_i in_i M[i][j] (MaterialX's transformmatrix)

		// libraries/cmlib/cmlib_ng.mtlx (MaterialX v1.39.6), *_to_lin_rec709.
		constexpr Matrix3 kAp1ToRec709 = { 1.705050992658, -0.130256417507, -0.024003356805, -0.621792120657, 1.140804736575, -0.128968976065,
			-0.083258872001, -0.010548319068, 1.15297233287 };
		constexpr Matrix3 kAp0ToRec709 = { 2.521686186744, -0.276479914230, -0.015378064966, -1.134130988240, 1.372719087668, -0.152975335867,
			-0.387555198504, -0.096239173438, 1.16835340083 };
		constexpr Matrix3 kP3ToRec709 = { 1.224940176281, -0.04205695470969, -0.01963755459033, -0.2249401762806, 1.042056954710, -0.07863604555063,
			0.0, 0.0, 1.098273600141 };
		constexpr Matrix3 kRec2020ToRec709 = { 1.660491002108, -0.124550474522, -0.018150763355, -0.587641138788, 1.132899897126, -0.100578898008,
			-0.072849863320, -0.008349422604, 1.11872966136 };
		constexpr Matrix3 kAdobeRgbToRec709 = { 1.39835574e+00, -2.50233861e-16, 2.77555756e-17, -3.98355744e-01, 1.00000000e+00, -4.29289893e-02,
			0.00000000e+00, 0.00000000e+00, 1.04292899e+00 };
		constexpr Matrix3 kXyzD65ToRec709 = { 3.240969941905, -0.969243636281, 0.055630079697, -1.53738317757, 1.875967501508, -0.203976958889,
			-0.498610760293, 0.041555057407, 1.056971514243 };

		std::array<double, 3> Apply(const Matrix3& m, std::array<double, 3> c) {
			std::array<double, 3> out{};
			for (int j = 0; j < 3; ++j) {
				out[j] = c[0] * m[0 * 3 + j] + c[1] * m[1 * 3 + j] + c[2] * m[2 * 3 + j];
			}
			return out;
		}
		std::array<double, 3> Gamma(std::array<double, 3> c, double g) {
			for (double& x : c) {
				x = std::pow((std::max)(x, 0.0), g);
			}
			return c;
		}
		std::array<double, 3> SrgbDecode(std::array<double, 3> c) {
			for (double& x : c) {
				x = x > 0.04045 ? std::pow((std::max)((x + 0.055) / 1.055, 0.0), 2.4) : x / 12.92;
			}
			return c;
		}

		bool ParseDouble(std::string_view text, double& out) {
			while (!text.empty() && (text.front() == ' ' || text.front() == '\t' || text.front() == '\n' || text.front() == '\r')) {
				text.remove_prefix(1);
			}
			while (!text.empty() && (text.back() == ' ' || text.back() == '\t' || text.back() == '\n' || text.back() == '\r')) {
				text.remove_suffix(1);
			}
			if (text.empty()) {
				return false;
			}
			if (text.front() == '+') {
				text.remove_prefix(1);
			}
			const auto result = std::from_chars(text.data(), text.data() + text.size(), out);
			return result.ec == std::errc() && result.ptr == text.data() + text.size();
		}

		std::string_view Trim(std::string_view text) {
			while (!text.empty() && (text.front() == ' ' || text.front() == '\t')) {
				text.remove_prefix(1);
			}
			while (!text.empty() && (text.back() == ' ' || text.back() == '\t')) {
				text.remove_suffix(1);
			}
			return text;
		}
	} // namespace

	const char* TypeName(BaseType type) {
		for (const TypeNameRow& row : kTypeNames) {
			if (row.type == type) {
				return row.name;
			}
		}
		return "invalid";
	}

	BaseType ParseType(std::string_view name) {
		for (const TypeNameRow& row : kTypeNames) {
			if (name == row.name) {
				return row.type;
			}
		}
		return BaseType::Invalid;
	}

	uint32_t FloatComponents(BaseType type) {
		for (const TypeNameRow& row : kTypeNames) {
			if (row.type == type) {
				return row.components;
			}
		}
		return 0;
	}

	const char* SpaceName(Space space) {
		switch (space) {
		case Space::None: return "none";
		case Space::Object: return "object";
		case Space::World: return "world";
		case Space::Tangent: return "tangent";
		case Space::Model: return "model";
		}
		return "none";
	}

	std::optional<Space> ParseSpace(std::string_view name) {
		for (Space s : { Space::None, Space::Object, Space::World, Space::Tangent, Space::Model }) {
			if (name == SpaceName(s)) {
				return s;
			}
		}
		return std::nullopt;
	}

	std::string FormatType(ValueType type) {
		std::string out = TypeName(type.base);
		if (type.space != Space::None) {
			out += " (";
			out += SpaceName(type.space);
			out += ")";
		}
		return out;
	}

	const char* ColorSpaceName(ColorSpace space) {
		for (const ColorSpaceRow& row : kColorSpaces) {
			if (row.space == space) {
				return row.name;
			}
		}
		return "data";
	}

	std::optional<ColorSpace> ParseColorSpace(std::string_view name) {
		if (name.empty()) {
			return kWorkingColorSpace;
		}
		for (const ColorSpaceRow& row : kColorSpaces) {
			if (name == row.name) {
				return row.space;
			}
		}
		return std::nullopt;
	}

	std::array<double, 3> DecodeToWorking(ColorSpace space, std::array<double, 3> rgb) {
		switch (space) {
		case ColorSpace::Data:
		case ColorSpace::LinRec709: return rgb;
		case ColorSpace::SrgbRec709: return SrgbDecode(rgb);
		case ColorSpace::G24Rec709: return Gamma(rgb, 2.4);
		case ColorSpace::G22Rec709: return Gamma(rgb, 2.2);
		case ColorSpace::G18Rec709: return Gamma(rgb, 1.8);
		case ColorSpace::LinAp1: return Apply(kAp1ToRec709, rgb);
		case ColorSpace::SrgbAp1: return Apply(kAp1ToRec709, SrgbDecode(rgb));
		case ColorSpace::G22Ap1: return Apply(kAp1ToRec709, Gamma(rgb, 2.2));
		case ColorSpace::LinAp0: return Apply(kAp0ToRec709, rgb);
		case ColorSpace::LinP3D65: return Apply(kP3ToRec709, rgb);
		case ColorSpace::SrgbP3D65: return Apply(kP3ToRec709, SrgbDecode(rgb));
		case ColorSpace::LinRec2020: return Apply(kRec2020ToRec709, rgb);
		case ColorSpace::LinAdobeRgb: return Apply(kAdobeRgbToRec709, rgb);
		case ColorSpace::G22AdobeRgb: return Apply(kAdobeRgbToRec709, Gamma(rgb, 563.0 / 256.0));
		case ColorSpace::LinCieXyzD65: return Apply(kXyzD65ToRec709, rgb);
		}
		return rgb;
	}

	Value Value::Of(BaseType type) {
		Value v;
		v.type = type;
		return v;
	}
	Value Value::Float(double x) {
		Value v = Of(BaseType::Float);
		v.f[0] = x;
		return v;
	}
	Value Value::Integer(int32_t x) {
		Value v = Of(BaseType::Integer);
		v.i = x;
		return v;
	}
	Value Value::Boolean(bool x) {
		Value v = Of(BaseType::Boolean);
		v.b = x;
		return v;
	}
	Value Value::Color3(double r, double g, double b) {
		Value v = Of(BaseType::Color3);
		v.f[0] = r;
		v.f[1] = g;
		v.f[2] = b;
		return v;
	}
	Value Value::Color4(double r, double g, double b, double a) {
		Value v = Of(BaseType::Color4);
		v.f[0] = r;
		v.f[1] = g;
		v.f[2] = b;
		v.f[3] = a;
		return v;
	}
	Value Value::Vector2(double x, double y) {
		Value v = Of(BaseType::Vector2);
		v.f[0] = x;
		v.f[1] = y;
		return v;
	}
	Value Value::Vector3(double x, double y, double z) {
		Value v = Of(BaseType::Vector3);
		v.f[0] = x;
		v.f[1] = y;
		v.f[2] = z;
		return v;
	}
	Value Value::Vector4(double x, double y, double z, double w) {
		Value v = Of(BaseType::Vector4);
		v.f[0] = x;
		v.f[1] = y;
		v.f[2] = z;
		v.f[3] = w;
		return v;
	}
	Value Value::String(std::string x) {
		Value v = Of(BaseType::String);
		v.s = std::move(x);
		return v;
	}
	Value Value::Filename(std::string x) {
		Value v = Of(BaseType::Filename);
		v.s = std::move(x);
		return v;
	}
	Value Value::EmptySurface() { return Of(BaseType::Surface); }
	Value Value::Identity(BaseType matrixType) {
		Value v = Of(matrixType);
		const uint32_t n = matrixType == BaseType::Matrix44 ? 4u : 3u;
		for (uint32_t k = 0; k < n; ++k) {
			v.f[k * n + k] = 1.0;
		}
		return v;
	}
	Value Value::Splat(BaseType type, double x) {
		Value v = Of(type);
		for (uint32_t k = 0; k < FloatComponents(type); ++k) {
			v.f[k] = x;
		}
		return v;
	}

	std::optional<Value> ParseValue(BaseType type, std::string_view text) {
		Value v = Value::Of(type);
		switch (type) {
		case BaseType::Boolean: {
			const std::string_view t = Trim(text);
			if (t == "true") {
				v.b = true;
			} else if (t == "false") {
				v.b = false;
			} else {
				return std::nullopt;
			}
			return v;
		}
		case BaseType::Integer: {
			const std::string_view t = Trim(text);
			const auto result = std::from_chars(t.data(), t.data() + t.size(), v.i);
			if (result.ec != std::errc() || result.ptr != t.data() + t.size()) {
				return std::nullopt;
			}
			return v;
		}
		case BaseType::String:
		case BaseType::Filename:
		case BaseType::TextureArray:
		case BaseType::Texture3D:
		case BaseType::TextureCube:
			v.s = std::string(text);
			return v;
		case BaseType::Surface:
			// brlib's value="" (the empty surface) is the only surface literal.
			if (!Trim(text).empty()) {
				return std::nullopt;
			}
			return v;
		default: break;
		}
		const uint32_t n = FloatComponents(type);
		if (n == 0) {
			return std::nullopt;
		}
		uint32_t k = 0;
		size_t start = 0;
		while (start <= text.size()) {
			size_t end = text.find(',', start);
			if (end == std::string_view::npos) {
				end = text.size();
			}
			if (k >= n || !ParseDouble(text.substr(start, end - start), v.f[k])) {
				return std::nullopt;
			}
			++k;
			start = end + 1;
		}
		if (k != n) {
			return std::nullopt;
		}
		return v;
	}

	std::string FormatValue(const Value& value) {
		switch (value.type) {
		case BaseType::Boolean: return value.b ? "true" : "false";
		case BaseType::Integer: return std::to_string(value.i);
		case BaseType::String:
		case BaseType::Filename:
		case BaseType::TextureArray:
		case BaseType::Texture3D:
		case BaseType::TextureCube: return value.s;
		case BaseType::Surface: return "";
		default: break;
		}
		std::string out;
		for (uint32_t k = 0; k < value.Components(); ++k) {
			char buffer[32];
			std::snprintf(buffer, sizeof(buffer), "%.9g", value.f[k]);
			if (k > 0) {
				out += ", ";
			}
			out += buffer;
		}
		return out;
	}

} // namespace slab::mg
