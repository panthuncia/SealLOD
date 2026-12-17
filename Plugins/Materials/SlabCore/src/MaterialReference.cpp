#include "SlabCore/MaterialReference.h"

#include <algorithm>
#include <bit>
#include <cfloat>
#include <cmath>
#include <limits>
#include <stdexcept>

#include "SlabCore/MaterialNodeImport.h"
#include "SlabCore/MaterialValidate.h"
#include "SlabCore/SlabFit.h"
#include "SlabCore/SlabKinds.h"
#include "SlabCore/SlabRecord.h"
#include "SlabCore/SlabValidate.h"

namespace slab::mg {

	// Finiteness at a boundary (language reference §2.4) is float's: a value beyond FLT_MAX is +-inf in the generated code
	// (exp(100) overflows there, §2.3), so the reference treats it as non-finite too, or the two disagree at every boundary.
	inline bool FiniteInFloat(double x) { return std::isfinite(x) && std::abs(x) <= static_cast<double>(FLT_MAX); }

	// --- Numeric rules (language reference §2.3) ------------------------------------------------------------------------

	namespace rules {
		double Divide(double a, double b) { return b == 0.0 ? 0.0 : a / b; }
		double Sqrt(double x) { return std::sqrt(std::max(x, 0.0)); }
		double Power(double x, double y) {
			const double base = std::max(x, 0.0);
			if (base == 0.0) {
				return y == 0.0 ? 1.0 : (y < 0.0 ? 0.0 : 0.0);
			}
			return std::pow(base, y);
		}
		double Ln(double x) { return std::log(std::max(x, static_cast<double>(FLT_MIN))); }
		double Modulo(double a, double b) { return b == 0.0 ? 0.0 : a - b * std::floor(a / b); }
		double Clamp(double x, double low, double high) { return std::min(std::max(x, low), high); }
		double Smoothstep(double x, double low, double high) {
			if (x >= high) {
				return 1.0;
			}
			if (x <= low) {
				return 0.0;
			}
			const double t = std::clamp((x - low) / (high - low), 0.0, 1.0);
			return t * t * (3.0 - 2.0 * t);
		}
		double Remap(double x, double inLow, double inHigh, double outLow, double outHigh) {
			return outLow + Divide((x - inLow) * (outHigh - outLow), inHigh - inLow);
		}
		double Asin(double x) { return std::asin(std::clamp(x, -1.0, 1.0)); }
		double Acos(double x) { return std::acos(std::clamp(x, -1.0, 1.0)); }
		double Atan2(double y, double x) { return (y == 0.0 && x == 0.0) ? 0.0 : std::atan2(y, x); }
		double Round(double x) { return std::nearbyint(x); }
		int32_t ToInteger(double x) {
			if (std::isnan(x)) {
				return 0;
			}
			if (x >= 2147483647.0) {
				return std::numeric_limits<int32_t>::max();
			}
			if (x <= -2147483648.0) {
				return std::numeric_limits<int32_t>::min();
			}
			return static_cast<int32_t>(x);
		}
	} // namespace rules

	namespace {

		double Scalar(const Value& v) {
			if (v.type == BaseType::Integer) {
				return v.i;
			}
			if (v.type == BaseType::Boolean) {
				return v.b ? 1.0 : 0.0;
			}
			return v.f[0];
		}
		// Component k of a, a scalar operand broadcast.
		double Component(const Value& a, uint32_t k) {
			const uint32_t n = a.Components();
			if (n == 0) {
				return Scalar(a);
			}
			return n == 1 ? a.f[0] : a.f[k];
		}
		template <typename F>
		Value Map(BaseType type, F f) {
			Value out = Value::Of(type);
			for (uint32_t k = 0; k < FloatComponents(type); ++k) {
				out.f[k] = f(k);
			}
			return out;
		}
		Vec3 ToVec3(const Value& v) { return { Component(v, 0), Component(v, 1), Component(v, 2) }; }
		Value FromVec3(BaseType type, Vec3 v) {
			Value out = Value::Of(type);
			out.f[0] = v.x;
			out.f[1] = v.y;
			out.f[2] = v.z;
			return out;
		}

		// --- Matrices: row-major, row vectors (language reference §2.5) ---

		uint32_t MatrixSize(BaseType t) { return t == BaseType::Matrix44 ? 4u : 3u; }

		Value MatMul(const Value& a, const Value& b) {
			const uint32_t n = MatrixSize(a.type);
			Value out = Value::Of(a.type);
			for (uint32_t r = 0; r < n; ++r) {
				for (uint32_t c = 0; c < n; ++c) {
					double s = 0.0;
					for (uint32_t k = 0; k < n; ++k) {
						s += a.f[r * n + k] * b.f[k * n + c];
					}
					out.f[r * n + c] = s;
				}
			}
			return out;
		}

		Value Transpose(const Value& a) {
			const uint32_t n = MatrixSize(a.type);
			Value out = Value::Of(a.type);
			for (uint32_t r = 0; r < n; ++r) {
				for (uint32_t c = 0; c < n; ++c) {
					out.f[c * n + r] = a.f[r * n + c];
				}
			}
			return out;
		}

		double Determinant(const Value& a) {
			const uint32_t n = MatrixSize(a.type);
			std::array<double, 16> m = a.f;
			double det = 1.0;
			for (uint32_t c = 0; c < n; ++c) {
				uint32_t pivot = c;
				for (uint32_t r = c + 1; r < n; ++r) {
					if (std::abs(m[r * n + c]) > std::abs(m[pivot * n + c])) {
						pivot = r;
					}
				}
				if (m[pivot * n + c] == 0.0) {
					return 0.0;
				}
				if (pivot != c) {
					for (uint32_t k = 0; k < n; ++k) {
						std::swap(m[pivot * n + k], m[c * n + k]);
					}
					det = -det;
				}
				det *= m[c * n + c];
				for (uint32_t r = c + 1; r < n; ++r) {
					const double f = m[r * n + c] / m[c * n + c];
					for (uint32_t k = c; k < n; ++k) {
						m[r * n + k] -= f * m[c * n + k];
					}
				}
			}
			return det;
		}

		// The inverse; the zero matrix when singular (§2.3).
		Value Inverse(const Value& a) {
			const uint32_t n = MatrixSize(a.type);
			std::array<double, 16> m = a.f;
			Value inv = Value::Identity(a.type);
			for (uint32_t c = 0; c < n; ++c) {
				uint32_t pivot = c;
				for (uint32_t r = c + 1; r < n; ++r) {
					if (std::abs(m[r * n + c]) > std::abs(m[pivot * n + c])) {
						pivot = r;
					}
				}
				if (m[pivot * n + c] == 0.0) {
					return Value::Of(a.type);
				}
				for (uint32_t k = 0; k < n; ++k) {
					std::swap(m[pivot * n + k], m[c * n + k]);
					std::swap(inv.f[pivot * n + k], inv.f[c * n + k]);
				}
				const double d = m[c * n + c];
				for (uint32_t k = 0; k < n; ++k) {
					m[c * n + k] /= d;
					inv.f[c * n + k] /= d;
				}
				for (uint32_t r = 0; r < n; ++r) {
					if (r == c) {
						continue;
					}
					const double f = m[r * n + c];
					for (uint32_t k = 0; k < n; ++k) {
						m[r * n + k] -= f * m[c * n + k];
						inv.f[r * n + k] -= f * inv.f[c * n + k];
					}
				}
			}
			return inv;
		}

		// v·M for a row vector of length n (n = the matrix size), or (v, 1)·M dropping the last component when v is one shorter.
		std::array<double, 4> RowTimes(const std::array<double, 4>& v, uint32_t length, const Value& m) {
			const uint32_t n = MatrixSize(m.type);
			std::array<double, 4> in{};
			for (uint32_t k = 0; k < n; ++k) {
				in[k] = k < length ? v[k] : 1.0;
			}
			std::array<double, 4> out{};
			for (uint32_t c = 0; c < n; ++c) {
				double s = 0.0;
				for (uint32_t k = 0; k < n; ++k) {
					s += in[k] * m.f[k * n + c];
				}
				out[c] = s;
			}
			return out;
		}

		// --- Geometric spaces for transforms ---

		struct Warnings {
			std::vector<std::string>* out = nullptr;
			void Add(std::string s) const {
				if (out) {
					out->push_back(std::move(s));
				}
			}
		};

		Value SampleMatrix(const SampleInputs* sample, const std::string& name, bool& found) {
			const Value* m = sample ? sample->Find(name) : nullptr;
			found = m && m->type == BaseType::Matrix44;
			return found ? *m : Value::Identity(BaseType::Matrix44);
		}

		Vec3 SampleVec3(const SampleInputs* sample, const char* name, Vec3 fallback) {
			const Value* v = sample ? sample->Find(name) : nullptr;
			return v && v->Components() >= 3 ? ToVec3(*v) : fallback;
		}

		enum class TransformKind { Point, Vector, Normal };

		Vec3 Mul3(Vec3 v, const Value& m, bool translate) {
			const std::array<double, 4> r = RowTimes({ v.x, v.y, v.z, 1.0 }, translate ? 3u : 4u, m);
			if (!translate) {
				// a direction: (v, 0)·M
				const std::array<double, 4> d = RowTimes({ v.x, v.y, v.z, 0.0 }, 4u, m);
				return { d[0], d[1], d[2] };
			}
			return { r[0], r[1], r[2] };
		}

		Vec3 ToWorld(Space from, Vec3 v, TransformKind kind, const SampleInputs* sample, const Warnings& w) {
			switch (from) {
			case Space::World:
			case Space::None: return v;
			case Space::Tangent: {
				const Vec3 t = SampleVec3(sample, "Tworld", { 1.0, 0.0, 0.0 });
				const Vec3 b = SampleVec3(sample, "Bworld", { 0.0, 1.0, 0.0 });
				const Vec3 n = SampleVec3(sample, "Nworld", { 0.0, 0.0, 1.0 });
				return t * Splat(v.x) + b * Splat(v.y) + n * Splat(v.z);
			}
			case Space::Object:
			case Space::Model: {
				bool found = false;
				const std::string name = std::string("matrix.") + SpaceName(from) + "_to_world";
				const Value m = SampleMatrix(sample, name, found);
				if (!found) {
					w.Add("no " + name + " in the sample: identity");
				}
				if (kind == TransformKind::Normal) {
					return Mul3(v, Transpose(Inverse(m)), false);
				}
				return Mul3(v, m, kind == TransformKind::Point);
			}
			}
			return v;
		}

		Vec3 FromWorld(Space to, Vec3 v, TransformKind kind, const SampleInputs* sample, const Warnings& w) {
			switch (to) {
			case Space::World:
			case Space::None: return v;
			case Space::Tangent: {
				const Vec3 t = SampleVec3(sample, "Tworld", { 1.0, 0.0, 0.0 });
				const Vec3 b = SampleVec3(sample, "Bworld", { 0.0, 1.0, 0.0 });
				const Vec3 n = SampleVec3(sample, "Nworld", { 0.0, 0.0, 1.0 });
				return { Dot(v, t), Dot(v, b), Dot(v, n) };
			}
			case Space::Object:
			case Space::Model: {
				bool found = false;
				const std::string name = std::string("matrix.") + SpaceName(to) + "_to_world";
				const Value m = SampleMatrix(sample, name, found);
				if (!found) {
					w.Add("no " + name + " in the sample: identity");
				}
				if (kind == TransformKind::Normal) {
					return Mul3(v, Transpose(m), false); // n·((M^-1)^-1)^T
				}
				return Mul3(v, Inverse(m), kind == TransformKind::Point);
			}
			}
			return v;
		}

		Value Convert(const Value& in, BaseType to) {
			Value out = Value::Of(to);
			const uint32_t inN = in.Components();
			const uint32_t outN = FloatComponents(to);
			if (to == BaseType::Boolean) {
				out.b = Scalar(in) != 0.0;
				return out;
			}
			if (to == BaseType::Integer) {
				out.i = in.type == BaseType::Boolean ? (in.b ? 1 : 0) : rules::ToInteger(Scalar(in));
				return out;
			}
			if (inN <= 1) {
				const double s = Scalar(in);
				for (uint32_t k = 0; k < outN; ++k) {
					out.f[k] = s;
				}
				return out;
			}
			for (uint32_t k = 0; k < outN; ++k) {
				out.f[k] = k < inN ? in.f[k] : (k == 3 ? 1.0 : 0.0);
			}
			return out;
		}

		bool IsColor(BaseType t) { return t == BaseType::Color3 || t == BaseType::Color4; }

		Value Decode(Value v, ColorSpace space) {
			if (!IsColor(v.type) || IsIdentityColorSpace(space)) {
				return v;
			}
			const std::array<double, 3> rgb = DecodeToWorking(space, { v.f[0], v.f[1], v.f[2] });
			v.f[0] = rgb[0];
			v.f[1] = rgb[1];
			v.f[2] = rgb[2];
			return v;
		}

		// Leading components of a value as a type (a provider's stream into a declaration).
		Value Reshape(const Value& in, BaseType to) {
			if (in.type == to) {
				return in;
			}
			if (IsFloatValued(to) && IsFloatValued(in.type)) {
				Value out = Value::Of(to);
				for (uint32_t k = 0; k < FloatComponents(to); ++k) {
					out.f[k] = k < in.Components() ? in.f[k] : (k == 3 ? 1.0 : 0.0);
				}
				return out;
			}
			return Convert(in, to);
		}

		// --- Value nodes ---

		struct Inputs {
			const NodeDef& def;
			std::span<const Value> values;
			const Value& operator[](std::string_view name) const {
				const uint32_t k = def.InputIndex(name);
				if (k == kInvalid || k >= values.size()) {
					throw std::invalid_argument(def.name + ": no input " + std::string(name));
				}
				return values[k];
			}
			bool Has(std::string_view name) const { return def.InputIndex(name) != kInvalid; }
		};

		template <typename F>
		Value Unary(const Inputs& in, BaseType type, F f) {
			const Value& a = in["in"];
			return Map(type, [&](uint32_t k) { return f(Component(a, k)); });
		}
		template <typename F>
		Value Binary(const Inputs& in, BaseType type, F f, const char* a = "in1", const char* b = "in2") {
			const Value& x = in[a];
			const Value& y = in[b];
			return Map(type, [&](uint32_t k) { return f(Component(x, k), Component(y, k)); });
		}

		// Calls the C++ twin of an imported function (MaterialNodeImport.h): the inputs packed as 32-bit words in the function's
		// parameter order, the outputs unpacked. Gradient parameters are zero: the reference has no screen footprint, so
		// splitlr's and splittb's antialiased step is a step (mx_aastep as patched by MaterialsNodeImport).
		bool EvaluateImportedNode(const ImportedFunction& f, const Inputs& in, const NodeDef& def, std::vector<Value>& out, std::string& error) {
			std::vector<uint32_t> words(f.inWords, 0u);
			std::vector<uint32_t> results(f.outWords, 0u);
			uint32_t w = 0;
			for (const ImportedParam& p : ImportedParams(f)) {
				if (p.role == ImportedRole::Output) {
					continue;
				}
				const uint32_t n = ImportedTypeWords(p.type);
				if (p.role == ImportedRole::Input) {
					const Value& v = in[p.port];
					if (p.type == ImportedType::Integer) {
						words[w] = static_cast<uint32_t>(v.type == BaseType::Integer ? v.i : static_cast<int32_t>(Scalar(v)));
					} else if (p.type == ImportedType::Boolean) {
						words[w] = Scalar(v) != 0.0 ? 1u : 0u;
					} else {
						for (uint32_t k = 0; k < n; ++k) {
							words[w + k] = std::bit_cast<uint32_t>(static_cast<float>(Component(v, k)));
						}
					}
				}
				w += n;
			}
			if (!EvaluateImported(ImportedFunctionIndex(f), words, results)) {
				error = def.name + ": the imported function " + std::string(f.function) + " did not evaluate";
				return false;
			}
			w = 0;
			for (const ImportedParam& p : ImportedParams(f)) {
				if (p.role != ImportedRole::Output) {
					continue;
				}
				const uint32_t n = ImportedTypeWords(p.type);
				Value& v = out[def.OutputIndex(p.port)];
				if (p.type == ImportedType::Integer) {
					v.i = static_cast<int32_t>(results[w]);
				} else if (p.type == ImportedType::Boolean) {
					v.b = results[w] != 0u;
				} else {
					for (uint32_t k = 0; k < n && k < v.Components(); ++k) {
						v.f[k] = static_cast<double>(std::bit_cast<float>(results[w + k]));
					}
				}
				w += n;
			}
			return true;
		}

		// Integer arithmetic wraps as HLSL's does.
		int32_t Wrap(int64_t v) { return static_cast<int32_t>(static_cast<uint32_t>(static_cast<uint64_t>(v))); }

		bool EvaluatePrimitiveImpl(const NodeDef& def, std::span<const Value> values, const SampleInputs* sample, std::vector<Value>& out,
			std::string& error, const Warnings& warnings) {
			const Inputs in{ def, values };
			const BaseType type = def.outputs.empty() ? BaseType::Invalid : def.outputs[0].type;
			out.assign(def.outputs.size(), Value());
			for (size_t k = 0; k < def.outputs.size(); ++k) {
				out[k] = Value::Of(def.outputs[k].type);
			}
			Value& r = out.empty() ? out.emplace_back() : out[0];
			const auto fg = [&] { return std::pair<const Value&, const Value&>(in["fg"], in["bg"]); };
			// Imported function bodies (mxStdlib.hlsli): their float32 C++ twins, the same source as the HLSL.
			if (const ImportedFunction* imported = FindImportedFunction(def.name); imported && !imported->referenceF64) {
				return EvaluateImportedNode(*imported, in, def, out, error);
			}
			switch (def.op) {
			case Op::Constant: r = in["value"]; return true;
			case Op::Dot: r = in["in"]; return true;
			case Op::Absval: r = Unary(in, type, [](double x) { return std::abs(x); }); return true;
			case Op::Ceil:
			case Op::Floor:
			case Op::Round: {
				const auto f = [&](double x) { return def.op == Op::Ceil ? std::ceil(x) : def.op == Op::Floor ? std::floor(x) : rules::Round(x); };
				if (type == BaseType::Integer) {
					r.i = rules::ToInteger(f(Scalar(in["in"])));
				} else {
					r = Unary(in, type, f);
				}
				return true;
			}
			case Op::Fract: r = Unary(in, type, [](double x) { return x - std::floor(x); }); return true;
			case Op::Sign: r = Unary(in, type, [](double x) { return x > 0.0 ? 1.0 : (x < 0.0 ? -1.0 : 0.0); }); return true;
			case Op::Sin: r = Unary(in, type, [](double x) { return std::sin(x); }); return true;
			case Op::Cos: r = Unary(in, type, [](double x) { return std::cos(x); }); return true;
			case Op::Tan: r = Unary(in, type, [](double x) { return std::tan(x); }); return true;
			case Op::Asin: r = Unary(in, type, rules::Asin); return true;
			case Op::Acos: r = Unary(in, type, rules::Acos); return true;
			case Op::Exp: r = Unary(in, type, [](double x) { return std::exp(x); }); return true;
			case Op::Ln: r = Unary(in, type, rules::Ln); return true;
			case Op::Sqrt: r = Unary(in, type, rules::Sqrt); return true;
			case Op::Atan2: r = Binary(in, type, rules::Atan2, "iny", "inx"); return true;
			case Op::Add:
			case Op::Subtract:
			case Op::Multiply:
			case Op::Divide: {
				const Value& a = in["in1"];
				const Value& b = in["in2"];
				if (type == BaseType::Integer) {
					const int64_t x = a.i, y = b.i;
					r.i = def.op == Op::Add ? Wrap(x + y) : def.op == Op::Subtract ? Wrap(x - y) : def.op == Op::Multiply ? Wrap(x * y)
						: (y == 0 ? 0 : Wrap(x / y));
					return true;
				}
				if (IsMatrix(type) && IsMatrix(b.type)) {
					if (def.op == Op::Multiply) {
						r = MatMul(a, b);
						return true;
					}
					if (def.op == Op::Divide) {
						r = MatMul(a, Inverse(b));
						return true;
					}
				}
				switch (def.op) {
				case Op::Add: r = Map(type, [&](uint32_t k) { return Component(a, k) + Component(b, k); }); break;
				case Op::Subtract: r = Map(type, [&](uint32_t k) { return Component(a, k) - Component(b, k); }); break;
				case Op::Multiply: r = Map(type, [&](uint32_t k) { return Component(a, k) * Component(b, k); }); break;
				default: r = Map(type, [&](uint32_t k) { return rules::Divide(Component(a, k), Component(b, k)); }); break;
				}
				return true;
			}
			case Op::Modulo: r = Binary(in, type, rules::Modulo); return true;
			case Op::Power: r = Binary(in, type, rules::Power); return true;
			case Op::Min: r = Binary(in, type, [](double a, double b) { return b < a ? b : a; }); return true;
			case Op::Max: r = Binary(in, type, [](double a, double b) { return b > a ? b : a; }); return true;
			case Op::Invert: r = Binary(in, type, [](double x, double amount) { return amount - x; }, "in", "amount"); return true;
			case Op::Clamp: {
				const Value &x = in["in"], &lo = in["low"], &hi = in["high"];
				r = Map(type, [&](uint32_t k) { return rules::Clamp(Component(x, k), Component(lo, k), Component(hi, k)); });
				return true;
			}
			case Op::Smoothstep: {
				const Value &x = in["in"], &lo = in["low"], &hi = in["high"];
				r = Map(type, [&](uint32_t k) { return rules::Smoothstep(Component(x, k), Component(lo, k), Component(hi, k)); });
				return true;
			}
			case Op::Remap: {
				const Value &x = in["in"], &il = in["inlow"], &ih = in["inhigh"], &ol = in["outlow"], &oh = in["outhigh"];
				r = Map(type, [&](uint32_t k) { return rules::Remap(Component(x, k), Component(il, k), Component(ih, k), Component(ol, k), Component(oh, k)); });
				return true;
			}
			case Op::Mix: {
				const auto [f, b] = fg();
				const Value& m = in["mix"];
				r = Map(type, [&](uint32_t k) { return Component(b, k) * (1.0 - Component(m, k)) + Component(f, k) * Component(m, k); });
				return true;
			}
			case Op::Dotproduct: {
				const Value &a = in["in1"], &b = in["in2"];
				double s = 0.0;
				for (uint32_t k = 0; k < a.Components(); ++k) {
					s += a.f[k] * b.f[k];
				}
				r.f[0] = s;
				return true;
			}
			case Op::Crossproduct: r = FromVec3(type, Cross(ToVec3(in["in1"]), ToVec3(in["in2"]))); return true;
			case Op::Magnitude: {
				const Value& a = in["in"];
				double s = 0.0;
				for (uint32_t k = 0; k < a.Components(); ++k) {
					s += a.f[k] * a.f[k];
				}
				r.f[0] = std::sqrt(s);
				return true;
			}
			case Op::Normalize: {
				const Value& a = in["in"];
				double s = 0.0;
				for (uint32_t k = 0; k < a.Components(); ++k) {
					s += a.f[k] * a.f[k];
				}
				const double l = std::sqrt(s);
				r = Map(type, [&](uint32_t k) { return l == 0.0 ? 0.0 : a.f[k] / l; });
				return true;
			}
			case Op::Combine2:
			case Op::Combine3:
			case Op::Combine4: {
				uint32_t k = 0;
				for (const Value& v : values) {
					const uint32_t n = std::max(v.Components(), 1u);
					for (uint32_t c = 0; c < n && k < FloatComponents(type); ++c) {
						r.f[k++] = Component(v, c);
					}
				}
				return true;
			}
			case Op::Extract: {
				const Value& a = in["in"];
				const int32_t index = in["index"].i;
				if (IsMatrix(a.type)) {
					// A matrix gives its row `index` (MaterialX writes matrices row-major; genglsl's `in[index]`).
					const uint32_t n = a.type == BaseType::Matrix33 ? 3u : 4u;
					for (uint32_t c = 0; c < n; ++c) {
						r.f[c] = index >= 0 && static_cast<uint32_t>(index) < n ? a.f[static_cast<uint32_t>(index) * n + c] : 0.0;
					}
					return true;
				}
				r.f[0] = index >= 0 && static_cast<uint32_t>(index) < a.Components() ? a.f[index] : 0.0;
				return true;
			}
			case Op::Convert: r = Convert(in["in"], type); return true;
			case Op::And: r.b = in["in1"].b && in["in2"].b; return true;
			case Op::Or: r.b = in["in1"].b || in["in2"].b; return true;
			case Op::Not: r.b = !in["in"].b; return true;
			case Op::Ifgreater:
			case Op::Ifgreatereq:
			case Op::Ifequal: {
				const Value &a = in["value1"], &b = in["value2"];
				bool c = false;
				if (def.op == Op::Ifequal) {
					c = true;
					const uint32_t n = std::max(a.Components(), 1u);
					for (uint32_t k = 0; k < n; ++k) {
						c = c && Component(a, k) == Component(b, k);
					}
					if (a.type == BaseType::Boolean) {
						c = a.b == b.b;
					}
				} else {
					c = def.op == Op::Ifgreater ? Scalar(a) > Scalar(b) : Scalar(a) >= Scalar(b);
				}
				if (in.Has("in1")) {
					r = c ? in["in1"] : in["in2"];
				} else {
					r.b = c;
				}
				return true;
			}
			case Op::Creatematrix: {
				const uint32_t n = MatrixSize(type);
				const char* names[] = { "in1", "in2", "in3", "in4" };
				for (uint32_t row = 0; row < n; ++row) {
					if (!in.Has(names[row])) {
						continue;
					}
					const Value& v = in[names[row]];
					for (uint32_t c = 0; c < n; ++c) {
						r.f[row * n + c] = c < v.Components() ? v.f[c] : (c == 3 && row == 3 ? 1.0 : 0.0);
					}
				}
				return true;
			}
			case Op::Transpose: r = Transpose(in["in"]); return true;
			case Op::Determinant: r.f[0] = Determinant(in["in"]); return true;
			case Op::Invertmatrix: r = Inverse(in["in"]); return true;
			case Op::Transformmatrix: {
				const Value& v = in["in"];
				const Value& m = in["mat"];
				std::array<double, 4> a{};
				for (uint32_t k = 0; k < v.Components(); ++k) {
					a[k] = v.f[k];
				}
				const std::array<double, 4> res = RowTimes(a, v.Components(), m);
				for (uint32_t k = 0; k < FloatComponents(type); ++k) {
					r.f[k] = res[k];
				}
				return true;
			}
			case Op::Transformpoint:
			case Op::Transformvector:
			case Op::Transformnormal: {
				const std::optional<Space> from = ParseSpace(in["fromspace"].s);
				const std::optional<Space> to = ParseSpace(in["tospace"].s);
				if (!from || !to) {
					error = "unknown space " + in["fromspace"].s + " or " + in["tospace"].s;
					return false;
				}
				const TransformKind kind = def.op == Op::Transformpoint ? TransformKind::Point
					: def.op == Op::Transformvector                     ? TransformKind::Vector
																		: TransformKind::Normal;
				Vec3 v = ToVec3(in["in"]);
				if (*from != *to) {
					v = FromWorld(*to, ToWorld(*from, v, kind, sample, warnings), kind, sample, warnings);
				}
				if (kind == TransformKind::Normal) {
					const double l = std::sqrt(Dot(v, v));
					v = l == 0.0 ? v : v * Splat(1.0 / l);
				}
				r = FromVec3(type, v);
				return true;
			}
			// Compositing node rules (inline genglsl expressions): f64.
			case Op::Plus:
			case Op::Minus:
			case Op::Difference:
			case Op::Screen: {
				const auto [f, b] = fg();
				const Value& m = in["mix"];
				r = Map(type, [&](uint32_t k) {
					const double F = Component(f, k), B = Component(b, k), M = Component(m, k);
					const double blend = def.op == Op::Plus ? B + F : def.op == Op::Minus ? B - F : def.op == Op::Difference ? std::abs(B - F)
						: 1.0 - (1.0 - F) * (1.0 - B);
					return M * blend + (1.0 - M) * B;
				});
				return true;
			}
			case Op::Over:
			case Op::In:
			case Op::Out:
			case Op::Mask:
			case Op::Matte: {
				const auto [f, b] = fg();
				const double m = Scalar(in["mix"]);
				Value blend = Value::Of(type);
				for (uint32_t k = 0; k < 4; ++k) {
					switch (def.op) {
					case Op::Over: blend.f[k] = f.f[k] + b.f[k] * (1.0 - f.f[3]); break;
					case Op::In: blend.f[k] = f.f[k] * b.f[3]; break;
					case Op::Out: blend.f[k] = f.f[k] * (1.0 - b.f[3]); break;
					case Op::Mask: blend.f[k] = b.f[k] * f.f[3]; break;
					default: blend.f[k] = k < 3 ? f.f[k] * f.f[3] + b.f[k] * (1.0 - f.f[3]) : f.f[3] + b.f[3] * (1.0 - f.f[3]); break;
					}
				}
				r = Map(type, [&](uint32_t k) { return blend.f[k] * m + b.f[k] * (1.0 - m); });
				return true;
			}
			case Op::Inside: r = Map(type, [&](uint32_t k) { return Component(in["in"], k) * Component(in["mask"], k); }); return true;
			case Op::Outside: r = Map(type, [&](uint32_t k) { return Component(in["in"], k) * (1.0 - Component(in["mask"], k)); }); return true;
			default: break;
			}
			error = std::string("the reference does not evaluate ") + def.name;
			return false;
		}

		// --- Surfaces ---

		enum class SurfKind : uint8_t { Closure, Mix, ParamMix, Weight, Layer, FoldMix };

		struct SurfNode {
			SurfKind kind = SurfKind::Closure;
			ReferenceClosure closure;
			KindSchemaId schema = kInvalid;
			std::vector<double> record; // a registered kind's record inputs, flattened
			uint32_t a = 0, b = 0;      // handles: 0 is the empty surface. Mix: a = bg, b = fg. Layer: a = top, b = base.
			double w = 0.0;             // mix or weight; Layer: thickness
			uint64_t wId = 0;           // identity of w (0: unique)
			double darkening = 1.0;
			std::string label;          // a closure's lowered label: its outermost extension node's name, else empty (closure.node)
			// FoldMix (a parameter fold, OP9.3): the closures merged and their coefficients; w: the coverage of the merge
			// (min(1, W) without a default, else 1); closure.node: the fold's name.
			std::vector<std::pair<uint32_t, double>> parts;
		};

		uint32_t HandleOf(const Value& v) { return v.type == BaseType::Surface ? static_cast<uint32_t>(v.i) : 0u; }
		Value SurfaceValue(uint32_t handle) {
			Value v = Value::EmptySurface();
			v.i = static_cast<int32_t>(handle);
			return v;
		}

	} // namespace

	std::optional<std::vector<Value>> EvaluateValueNode(NodeDefId def, std::span<const Value> inputs, const SampleInputs* sample, std::string& error) {
		if (def >= NodeDefs().size()) {
			error = "no node definition";
			return std::nullopt;
		}
		const NodeDef& d = GetNodeDef(def);
		if (inputs.size() != d.inputs.size()) {
			error = d.name + ": wrong input count";
			return std::nullopt;
		}
		std::vector<Value> out;
		try {
			if (!EvaluatePrimitiveImpl(d, inputs, sample, out, error, Warnings{})) {
				return std::nullopt;
			}
		} catch (const std::exception& e) {
			error = e.what();
			return std::nullopt;
		}
		return out;
	}

	// --- The interpreter ------------------------------------------------------------------------------------------------

	struct MaterialReference::Impl {
		struct Result {
			std::vector<Value> values;
			std::vector<uint64_t> ids;
		};
		struct Frame {
			uint32_t function = kInvalid;
			Slice slice = Slice::Surface;
			std::vector<Value> args;
			std::vector<uint64_t> argIds;
			std::vector<std::optional<Result>> memo;
		};

		const MaterialGraph& graph;
		const LinkResult& link;
		ReferenceInputs inputs;
		const SlabTables* tables;
		std::vector<Diagnostic> diagnostics;
		std::vector<std::string> markers;
		std::vector<SurfNode> arena{ SurfNode{} }; // handle 0: the empty surface
		uint64_t nextId = 1;
		std::array<Frame, kSliceCount> roots;

		Impl(const MaterialGraph& g, const LinkResult& l, ReferenceInputs in, const SlabTables* t) : graph(g), link(l), inputs(std::move(in)), tables(t) {
			for (uint32_t s = 0; s < kSliceCount; ++s) {
				roots[s].slice = static_cast<Slice>(s);
				roots[s].memo.resize(graph.body.nodes.size());
			}
		}

		void Report(Severity severity, DiagnosticCode code, const Frame& frame, NodeId node, std::string message) {
			Diagnostic d;
			d.severity = severity;
			d.code = code;
			d.function = frame.function;
			d.node = node;
			const GraphBody& body = graph.Body(frame.function);
			if (node != kInvalid && node < body.nodes.size()) {
				d.nodeName = body.nodes[node].name;
			}
			d.message = std::move(message);
			// One report per node and message: a frame re-evaluated per slice reports once.
			for (const Diagnostic& e : diagnostics) {
				if (e.code == d.code && e.function == d.function && e.node == d.node && e.message == d.message) {
					return;
				}
			}
			diagnostics.push_back(std::move(d));
		}

		const Result& Eval(Frame& frame, NodeId id) {
			if (frame.memo[id]) {
				return *frame.memo[id];
			}
			Result r = Compute(frame, id);
			frame.memo[id] = std::move(r);
			return *frame.memo[id];
		}

		// A node's input values and identities.
		void Gather(Frame& frame, NodeId id, std::vector<Value>& values, std::vector<uint64_t>& ids) {
			const GraphBody& body = graph.Body(frame.function);
			const std::span<const Input> in = graph.InputsOf(body, id);
			values.resize(in.size());
			ids.resize(in.size());
			for (size_t k = 0; k < in.size(); ++k) {
				if (in[k].source == InputSource::Connection) {
					const Result& src = Eval(frame, in[k].port.node);
					values[k] = src.values[in[k].port.output];
					ids[k] = src.ids[in[k].port.output];
				} else {
					values[k] = graph.literals[in[k].literal];
					ids[k] = nextId++;
				}
			}
		}

		Result Fresh(std::vector<Value> values) {
			Result r;
			r.ids.resize(values.size());
			for (uint64_t& id : r.ids) {
				id = nextId++;
			}
			r.values = std::move(values);
			return r;
		}

		Result Compute(Frame& frame, NodeId id) {
			const GraphBody& body = graph.Body(frame.function);
			const Node& n = body.nodes[id];
			std::vector<Value> in;
			std::vector<uint64_t> inIds;
			if (n.cls == NodeClass::Parameter) {
				Result r;
				r.values.push_back(frame.args[n.def]);
				r.ids.push_back(frame.argIds[n.def]);
				return r;
			}
			if (n.cls == NodeClass::Value && n.def < NodeDefs().size()) {
				const Op op = GetNodeDef(n.def).op;
				if (IsBrFoldCombineOp(op)) {
					return CanonicalFold(frame, id); // its per-element inputs are read inside its loop
				}
				if (op == Op::BrFoldIndex) {
					return Fresh({ Value::Integer(0) }); // read outside its fold's loop (CanonicalFold sets it inside)
				}
			}
			Gather(frame, id, in, inIds);
			switch (n.cls) {
			case NodeClass::Value: return ValueNode(frame, id, in, inIds);
			case NodeClass::External: return External(frame, id, in, inIds);
			case NodeClass::Closure: return Fresh({ SurfaceValue(MakeClosure(frame, id, in)) });
			case NodeClass::Extension: return Fresh({ SurfaceValue(Extend(frame, id, in)) });
			case NodeClass::Mix: {
				SurfNode s;
				const NodeDef& def = GetNodeDef(n.def);
				const uint32_t m = def.InputIndex("mix");
				s.kind = in[def.InputIndex("mode")].s == "parameter" ? SurfKind::ParamMix : SurfKind::Mix;
				s.a = HandleOf(in[def.InputIndex("bg")]);
				s.b = HandleOf(in[def.InputIndex("fg")]);
				s.w = Weight01(frame, id, in[m].f[0]);
				s.wId = inIds[m];
				return Fresh({ SurfaceValue(Push(std::move(s))) });
			}
			case NodeClass::Weight: {
				SurfNode s;
				const NodeDef& def = GetNodeDef(n.def);
				s.kind = SurfKind::Weight;
				s.a = HandleOf(in[def.InputIndex("in")]);
				const uint32_t w = def.InputIndex("weight");
				s.w = Weight01(frame, id, in[w].f[0]);
				s.wId = inIds[w];
				return Fresh({ SurfaceValue(Push(std::move(s))) });
			}
			case NodeClass::Layer: {
				SurfNode s;
				const NodeDef& def = GetNodeDef(n.def);
				s.kind = SurfKind::Layer;
				s.a = HandleOf(in[def.InputIndex("top")]);
				s.b = HandleOf(in[def.InputIndex("base")]);
				const uint32_t t = def.InputIndex("thickness");
				s.w = FiniteInFloat(in[t].f[0]) ? std::max(in[t].f[0], 0.0) : 0.0;
				s.wId = inIds[t];
				s.darkening = in[def.InputIndex("darkening")].f[0];
				if (s.darkening != 1.0) {
					Report(Severity::Warning, DiagnosticCode::NotImplemented, frame, id, "darkening other than 1: the normal form composes with darkening 1");
				}
				return Fresh({ SurfaceValue(Push(std::move(s))) });
			}
			case NodeClass::Call: {
				const GraphFunction& f = graph.functions[n.def];
				Frame inner;
				inner.function = n.def;
				inner.slice = frame.slice;
				inner.args = in;
				inner.argIds = inIds;
				inner.memo.resize(f.body.nodes.size());
				Result r;
				for (const FunctionOutput& o : f.outputs) {
					const Result& v = Eval(inner, o.port.node);
					r.values.push_back(v.values[o.port.output]);
					r.ids.push_back(v.ids[o.port.output]);
				}
				return r;
			}
			case NodeClass::Custom: {
				const CustomNodeDef& def = graph.customDefs[n.def];
				if (def.IsSurface()) {
					// A custom surface node (OP7.2): one Slab closure of its declared shape, its parameters a constant twin's or the
					// default slab's (validation refuses other shapes, W28).
					SurfNode s;
					s.closure.node = n.name;
					auto twin = inputs.customSurfaces.find(n.name);
					if (twin == inputs.customSurfaces.end()) {
						twin = inputs.customSurfaces.find(def.name);
					}
					if (twin != inputs.customSurfaces.end()) {
						s.closure.parameters = twin->second;
					} else {
						Report(Severity::Note, DiagnosticCode::ReferenceValue, frame, id, "no CPU twin for custom surface node " + def.name + ": the default slab");
					}
					s.closure.parameters.kind = ClosureKind::Slab;
					s.closure.glint = def.surface.Glints() > 0;
					s.schema = FindKindSchema("br_slab");
					return Fresh({ SurfaceValue(Push(std::move(s))) });
				}
				std::vector<Value> out;
				for (const FunctionOutput& o : def.outputs) {
					out.push_back(Value::Of(o.type.base));
				}
				auto twin = inputs.customTwins.find(n.name);
				if (twin == inputs.customTwins.end()) {
					twin = inputs.customTwins.find(def.name);
				}
				if (twin != inputs.customTwins.end() && twin->second) {
					const CustomNodeCall call{ def, n.name, in, {}, inputs.sample, inputs.texels };
					std::optional<std::vector<Value>> computed = twin->second(call);
					if (!computed || computed->size() != out.size()) {
						Report(Severity::Error, DiagnosticCode::ReferenceValue, frame, id, "the CPU twin of custom node " + def.name + " returned no outputs: zeros");
					} else {
						out = std::move(*computed);
					}
					return Fresh(std::move(out));
				}
				auto it = inputs.customOutputs.find(n.name);
				if (it == inputs.customOutputs.end()) {
					it = inputs.customOutputs.find(def.name);
				}
				if (it == inputs.customOutputs.end() || it->second.size() != out.size()) {
					Report(Severity::Error, DiagnosticCode::ReferenceValue, frame, id, "no CPU twin for custom node " + def.name + " in the inputs: zeros");
				} else {
					out = it->second;
				}
				return Fresh(std::move(out));
			}
			case NodeClass::Fold: return SourceFold(frame, id, in, inIds);
			case NodeClass::Parameter: break;
			}
			return Fresh({});
		}

		double Weight01(Frame& frame, NodeId id, double w) {
			if (!FiniteInFloat(w)) {
				Report(Severity::Warning, DiagnosticCode::ReferenceValue, frame, id, "a non-finite weight: 0");
				return 0.0;
			}
			return std::clamp(w, 0.0, 1.0);
		}

		uint32_t Push(SurfNode s) {
			arena.push_back(std::move(s));
			return static_cast<uint32_t>(arena.size() - 1);
		}

		Result ValueNode(Frame& frame, NodeId id, const std::vector<Value>& in, const std::vector<uint64_t>& inIds) {
			const Node& n = graph.Body(frame.function).nodes[id];
			const NodeDef& def = GetNodeDef(n.def);
			if (def.op == Op::Image) {
				return Fresh({ Image(frame, id, def, in) });
			}
			if (IsBrImageDimsOp(def.op)) {
				return Fresh({ ImageDims(frame, id, def, in) });
			}
			if (def.cls == NodeDefClass::Texture) {
				Report(Severity::Warning, DiagnosticCode::NotImplemented, frame, id, def.node + " is not in the reference yet: its default");
				const uint32_t k = def.InputIndex("default");
				return Fresh({ k != kInvalid ? in[k] : Value::Of(def.outputs[0].type) });
			}
			std::vector<Value> out;
			std::string error;
			std::vector<std::string> warnings;
			bool ok = false;
			try {
				ok = EvaluatePrimitiveImpl(def, in, &inputs.sample, out, error, Warnings{ &warnings });
			} catch (const std::exception& e) {
				error = e.what();
			}
			for (const std::string& w : warnings) {
				Report(Severity::Warning, DiagnosticCode::ReferenceValue, frame, id, w);
			}
			if (!ok) {
				Report(Severity::Error, DiagnosticCode::NotImplemented, frame, id, error);
				out.clear();
				for (const NodeDefOutput& o : def.outputs) {
					out.push_back(Value::Of(o.type));
				}
			}
			if (def.op == Op::Dot && !inIds.empty()) {
				Result r;
				r.values = std::move(out);
				r.ids = { inIds[def.InputIndex("in")] }; // a no-op keeps its value's identity
				return r;
			}
			return Fresh(std::move(out));
		}

		Value Image(Frame& frame, NodeId id, const NodeDef& def, const std::vector<Value>& in) {
			const Node& n = graph.Body(frame.function).nodes[id];
			const Inputs args{ def, in };
			const Value& fallback = args["default"];
			const BaseType type = def.outputs[0].type;
			double u = args["texcoord"].f[0];
			double v = args["texcoord"].f[1];
			bool outside = false;
			const auto address = [&](double x, const std::string& mode) {
				if (mode == "clamp") {
					return std::clamp(x, 0.0, 1.0);
				}
				if (mode == "mirror") {
					const double t = x - 2.0 * std::floor(x / 2.0);
					return t > 1.0 ? 2.0 - t : t;
				}
				if (mode == "constant") {
					outside = outside || x < 0.0 || x > 1.0;
					return x;
				}
				return x - std::floor(x); // periodic
			};
			u = address(u, args["uaddressmode"].s);
			v = address(v, args["vaddressmode"].s);
			if (outside) {
				return fallback;
			}
			// A texture handle from data (OP9.2): an empty handle is no texture, and the image reads its default.
			{
				const GraphBody& body = graph.Body(frame.function);
				const uint32_t k = def.InputIndex("file");
				const std::span<const Input> ins = graph.InputsOf(body, id);
				if (k < ins.size() && ins[k].source == InputSource::Connection) {
					const Node& src = body.nodes[ins[k].port.node];
					if (src.cls == NodeClass::External && src.external < graph.externals.size() &&
						graph.externals[src.external].read == ExternalRead::ListField && args["file"].s.empty()) {
						return fallback;
					}
				}
			}
			TextureQuery q;
			q.file = args["file"].s;
			q.colorSpace = n.colorSpace;
			q.uv = { u, 1.0 - v };
			q.node = n.name;
			const std::optional<std::array<double, 4>> texel = inputs.texels ? inputs.texels(q) : std::nullopt;
			if (!texel) {
				return fallback;
			}
			Value out = Value::Of(type);
			for (uint32_t k = 0; k < FloatComponents(type); ++k) {
				out.f[k] = (*texel)[k];
			}
			return Decode(out, n.colorSpace);
		}

		// brlib's image nodes beyond 2D (W103), as MaterialHlsl.cpp EmitImageDims: a handle from data only (else the default), the
		// coordinate in D3D space (v flipped, not a cube's direction), the texel from the fixture.
		Value ImageDims(Frame& frame, NodeId id, const NodeDef& def, const std::vector<Value>& in) {
			const Node& n = graph.Body(frame.function).nodes[id];
			const Inputs args{ def, in };
			const Value& fallback = args["default"];
			const BaseType type = def.outputs[0].type;
			const GraphBody& body = graph.Body(frame.function);
			const uint32_t k = def.InputIndex("file");
			const std::span<const Input> ins = graph.InputsOf(body, id);
			const bool data = k < ins.size() && ins[k].source == InputSource::Connection && body.nodes[ins[k].port.node].cls == NodeClass::External &&
							  body.nodes[ins[k].port.node].external < graph.externals.size() &&
							  graph.externals[body.nodes[ins[k].port.node].external].read == ExternalRead::ListField;
			if (!data || args["file"].s.empty()) {
				return fallback;
			}
			TextureQuery q;
			q.file = args["file"].s;
			q.colorSpace = n.colorSpace;
			q.node = n.name;
			q.handle = def.op == Op::BrImage2dArray ? BaseType::TextureArray : def.op == Op::BrImage3d ? BaseType::Texture3D : BaseType::TextureCube;
			if (def.op == Op::BrImage2dArray) {
				q.uv = { args["texcoord"].f[0], 1.0 - args["texcoord"].f[1] };
				q.layer = args["layer"].i;
			} else if (def.op == Op::BrImage3d) {
				q.coord = { args["texcoord"].f[0], 1.0 - args["texcoord"].f[1], args["texcoord"].f[2] };
			} else {
				q.coord = { args["direction"].f[0], args["direction"].f[1], args["direction"].f[2] };
			}
			const std::optional<std::array<double, 4>> texel = inputs.texels ? inputs.texels(q) : std::nullopt;
			if (!texel) {
				return fallback;
			}
			Value out = Value::Of(type);
			for (uint32_t c = 0; c < FloatComponents(type); ++c) {
				out.f[c] = (*texel)[c];
			}
			return Decode(out, n.colorSpace);
		}

		Result External(Frame& frame, NodeId id, const std::vector<Value>& in, const std::vector<uint64_t>& inIds) {
			const Node& n = graph.Body(frame.function).nodes[id];
			const ExternalDecl& decl = graph.externals[n.external];
			const NodeDef& def = GetNodeDef(n.def);
			const uint32_t defaultIndex = def.InputIndex("default");
			const Value fallback = defaultIndex != kInvalid ? in[defaultIndex] : decl.fallback;
			const Binding* binding = n.external < link.bindings.size() ? &link.bindings[n.external] : nullptr;
			const BindingState state = binding ? binding->State(frame.slice) : BindingState::Missing;
			const auto useDefault = [&]() {
				if (binding && binding->marker) {
					markers.push_back(decl.name);
				}
				Result r;
				r.values.push_back(fallback);
				r.ids.push_back(defaultIndex != kInvalid ? inIds[defaultIndex] : nextId++);
				return r;
			};
			if (decl.read != ExternalRead::Value) {
				// A record list (OP9.2): the sample's fixture list, empty when absent (the frame case) or unbound (the compile case).
				const std::vector<RecordValues>* list = nullptr;
				if (state == BindingState::Bound) {
					const auto it = inputs.sample.lists.find(decl.name);
					list = it == inputs.sample.lists.end() ? nullptr : &it->second;
				}
				const int32_t count = list ? static_cast<int32_t>(list->size()) : 0;
				if (decl.read == ExternalRead::ListCount) {
					return Fresh({ Value::Integer(count) });
				}
				const uint32_t indexInput = def.InputIndex("index");
				const int32_t index = indexInput != kInvalid ? in[indexInput].i : 0;
				if (index < 0 || index >= count) {
					return useDefault(); // the sample case: past the count
				}
				const auto field = (*list)[static_cast<size_t>(index)].find(decl.field);
				if (field == (*list)[static_cast<size_t>(index)].end()) {
					Report(Severity::Warning, DiagnosticCode::ReferenceValue, frame, id, "record " + std::to_string(index) + " of " + decl.name + " has no " +
						decl.field + ": its default");
					return useDefault();
				}
				if (decl.type.base == BaseType::Filename) {
					return Fresh({ field->second });
				}
				return Fresh({ Decode(Reshape(field->second, decl.type.base), binding ? binding->sourceColorSpace : decl.colorSpace) });
			}
			if (decl.type.base == BaseType::Surface) {
				if (state != BindingState::Bound) {
					return useDefault();
				}
				const auto it = inputs.fieldSurfaces.find(decl.name);
				if (it == inputs.fieldSurfaces.end()) {
					Report(Severity::Warning, DiagnosticCode::ReferenceValue, frame, id, "no field surface " + decl.name + " in the inputs: its default");
					return useDefault();
				}
				SurfNode s;
				s.closure.node = n.name;
				s.closure.parameters = it->second;
				s.schema = FindKindSchema("br_slab");
				return Fresh({ SurfaceValue(Push(std::move(s))) });
			}
			const Value* sampled = nullptr;
			Value computed;
			ColorSpace space = decl.colorSpace;
			if (state == BindingState::Bound) {
				space = binding->sourceColorSpace;
				if (binding->provider && binding->provider->cpuTwin) {
					if (binding->provider->cpuTwin(decl.name, inputs.sample, computed)) {
						sampled = &computed;
					}
				} else {
					sampled = inputs.sample.Find(decl.name);
				}
				if (!sampled && decl.origin == ExternalOrigin::Geometric) {
					// The reference's default sample: the origin, UV (0, 0), the tangent frame (T, B, N) = (x, y, z), time 0.
					computed = GeometricDefault(decl);
					sampled = &computed;
					Report(Severity::Note, DiagnosticCode::ReferenceValue, frame, id, "the sample has no " + decl.name + ": the default sample's");
				} else if (!sampled) {
					Report(Severity::Warning, DiagnosticCode::ReferenceValue, frame, id, "the sample has no value for " + decl.name + ": its default");
				}
			} else if (state == BindingState::Deferred) {
				sampled = inputs.sample.Find(decl.name); // the mesh has the stream, or not
			}
			if (!sampled) {
				return useDefault();
			}
			return Fresh({ Decode(Reshape(*sampled, decl.type.base), space) });
		}

		static Value GeometricDefault(const ExternalDecl& decl) {
			Value v = Value::Of(decl.type.base);
			if (!decl.name.empty() && v.Components() >= 3) {
				const char c = decl.name[0];
				v.f[c == 'T' ? 0 : (c == 'B' ? 1 : 2)] = (c == 'T' || c == 'B' || c == 'N') ? 1.0 : 0.0;
			}
			return v;
		}

		// --- Closures ---

		uint32_t MakeClosure(Frame& frame, NodeId id, const std::vector<Value>& in) {
			const Node& n = graph.Body(frame.function).nodes[id];
			const KindSchema& schema = GetKindSchema(n.def);
			SurfNode s;
			s.schema = n.def;
			s.closure.node = n.name;
			SlabParameters& p = s.closure.parameters;
			p.kind = schema.kind;
			bool hasMedium = false;
			bool f90Derived = false;
			std::vector<std::pair<uint32_t, std::vector<double>>> record;
			for (uint32_t k = 0; k < schema.inputs.size(); ++k) {
				const KindSchemaInput& si = schema.inputs[k];
				Value v = in[k];
				// Finiteness at the closure boundary (language reference §2.4).
				bool replaced = false;
				for (uint32_t c = 0; c < v.Components(); ++c) {
					if (!FiniteInFloat(v.f[c])) {
						v.f[c] = c < si.defaultValue.Components() ? si.defaultValue.f[c] : 0.0;
						replaced = true;
					}
				}
				if (replaced) {
					Report(Severity::Warning, DiagnosticCode::ReferenceValue, frame, id, "input " + si.name + " is not finite: its default");
				}
				// The kind's ranges (language reference §2.4: range clamps are the kind's job, not the value language's). A colour
				// converted from a wider gamut can leave [0, 1] with no error anywhere upstream.
				double low = -std::numeric_limits<double>::infinity(), high = std::numeric_limits<double>::infinity();
				switch (si.role) {
				case KindInputRole::DiffuseAlbedo:
				case KindInputRole::F0:
				case KindInputRole::F90:
				case KindInputRole::Roughness:
				case KindInputRole::DiffuseRoughness:
				case KindInputRole::MediumTransmittance: low = 0.0, high = 1.0; break;
				case KindInputRole::Emission: low = 0.0; break;
				case KindInputRole::MediumDistance: low = 1.0e-9; break;
				default: break;
				}
				bool clamped = false;
				for (uint32_t c = 0; c < v.Components(); ++c) {
					const double x = std::clamp(v.f[c], low, high);
					clamped |= x != v.f[c];
					v.f[c] = x;
				}
				if (clamped) {
					Report(Severity::Note, DiagnosticCode::ReferenceValue, frame, id, "input " + si.name + " outside the kind's range: clamped");
				}
				switch (si.role) {
				case KindInputRole::DiffuseAlbedo: p.diffuseAlbedo = ToVec3(v); break;
				case KindInputRole::F0: p.f0 = ToVec3(v); break;
				case KindInputRole::F90:
					p.f90 = ToVec3(v);
					f90Derived = v.f[0] == 1.0 && v.f[1] == 1.0 && v.f[2] == 1.0;
					break;
				case KindInputRole::Roughness: p.roughness = v.f[0]; break;
				case KindInputRole::DiffuseRoughness: p.diffuseRoughness = v.f[0]; break;
				case KindInputRole::Emission: p.emission = ToVec3(v); break;
				case KindInputRole::Medium: hasMedium = v.b; break;
				case KindInputRole::MediumTransmittance: p.mediumTransmittance = ToVec3(v); break;
				case KindInputRole::MediumDistance: p.mediumDistance = v.f[0]; break;
				case KindInputRole::Glint: s.closure.glint = v.b; break;
				case KindInputRole::GlintDensity: s.closure.glintDensity = v.f[0]; break;
				case KindInputRole::GlintMicroRoughness: s.closure.glintMicroRoughness = v.f[0]; break;
				case KindInputRole::GlintFilterWidth: s.closure.glintFilterWidth = v.f[0]; break;
				case KindInputRole::Normal: {
					Vec3 nn = ToVec3(v);
					const double l = std::sqrt(Dot(nn, nn));
					if (l < 1e-6) {
						nn = SampleVec3(&inputs.sample, "Nworld", { 0.0, 0.0, 1.0 });
					} else {
						nn = nn * Splat(1.0 / l);
					}
					s.closure.normal = nn;
					break;
				}
				case KindInputRole::Record: {
					std::vector<double> comps;
					const uint32_t count = std::max(v.Components(), 1u);
					for (uint32_t c = 0; c < count; ++c) {
						comps.push_back(Component(v, c));
					}
					record.emplace_back(si.recordIndex, std::move(comps));
					break;
				}
				}
			}
			// An F90 of exactly 1, the default, is derived from F0 as saturate(50 F0) (language reference §3.5; the rule storage's
			// simple pixel and the generated code apply), so F0 = 0 reflects nothing at grazing angles either.
			if (f90Derived) {
				p.f90 = F90FromF0(p.f0);
			}
			// A glint whose density is not above 0 at the sample is none (language reference §3.5; materialClosure.hlsli
			// MaterialsApplyFormRules): glint presence is structure, its density says where a glint is (the land function's
			// dominant layer, OP9.4).
			if (s.closure.glint && !(s.closure.glintDensity > 0.0)) {
				s.closure.glint = false;
			}
			p.hasMedium = hasMedium && schema.kind == ClosureKind::Slab;
			if (!p.hasMedium) {
				p.mediumTransmittance = Splat(1.0);
			}
			std::stable_sort(record.begin(), record.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
			for (const auto& [index, comps] : record) {
				s.record.insert(s.record.end(), comps.begin(), comps.end());
			}
			if (IsRegisteredKindId(static_cast<uint32_t>(schema.kind))) {
				p.kindRecord = KindOf(schema.kind).EncodeRecord(s.record);
			}
			return Push(std::move(s));
		}

		// --- Extensions (OP8.1) ---

		// The extension node's extension (its model's payload of its parameters), applied to every closure of its input surface
		// that can take it (MaterialGraph.h ClosureExtensions); the others keep theirs, with a warning.
		uint32_t Extend(Frame& frame, NodeId id, const std::vector<Value>& in) {
			const Node& n = graph.Body(frame.function).nodes[id];
			const ExtensionSchema& schema = GetExtensionSchema(n.def);
			std::vector<std::pair<uint32_t, std::vector<double>>> record;
			for (uint32_t k = 1; k < schema.inputs.size() && k < in.size(); ++k) {
				const KindSchemaInput& si = schema.inputs[k];
				std::vector<double> comps;
				const uint32_t count = std::max(in[k].Components(), 1u);
				bool replaced = false;
				for (uint32_t c = 0; c < count; ++c) {
					double x = Component(in[k], c);
					if (!FiniteInFloat(x)) {
						x = c < si.defaultValue.Components() ? si.defaultValue.f[c] : 0.0;
						replaced = true;
					}
					comps.push_back(x);
				}
				if (replaced) {
					Report(Severity::Warning, DiagnosticCode::ReferenceValue, frame, id, "input " + si.name + " is not finite: its default");
				}
				record.emplace_back(si.recordIndex, std::move(comps));
			}
			std::stable_sort(record.begin(), record.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
			std::vector<double> parameters;
			for (const auto& [index, comps] : record) {
				parameters.insert(parameters.end(), comps.begin(), comps.end());
			}
			const ExtensionKindModel& model = KindOf(schema.kind);
			SurfaceExtension e;
			e.kind = schema.kind;
			e.payload = model.PayloadOf(model.Encode(parameters));
			return Apply(frame, id, in.empty() ? 0u : HandleOf(in[0]), e);
		}

		uint32_t Apply(Frame& frame, NodeId id, uint32_t h, const SurfaceExtension& e) {
			if (h == 0) {
				return 0;
			}
			SurfNode s = arena[h];
			switch (s.kind) {
			case SurfKind::Closure: {
				std::vector<ExtensionKind> applied;
				for (const SurfaceExtension& x : s.closure.extensions) {
					applied.push_back(x.kind);
				}
				applied.push_back(e.kind);
				std::vector<uint32_t> skipped;
				ClosureExtensions(s.closure.parameters.kind, s.closure.glint, applied, &skipped);
				if (std::find(skipped.begin(), skipped.end(), static_cast<uint32_t>(applied.size() - 1)) != skipped.end()) {
					Report(Severity::Warning, DiagnosticCode::Extension, frame, id,
						"closure " + s.closure.node + " cannot take this extension (no specular lobe, already two, or one of this kind): skipped");
					return h;
				}
				s.closure.extensions.push_back(e);
				s.label = graph.Body(frame.function).nodes[id].name;
				return Push(std::move(s));
			}
			case SurfKind::Mix:
			case SurfKind::ParamMix:
			case SurfKind::Layer:
				s.a = Apply(frame, id, s.a, e);
				s.b = Apply(frame, id, s.b, e);
				return Push(std::move(s));
			case SurfKind::Weight:
				s.a = Apply(frame, id, s.a, e);
				return Push(std::move(s));
			case SurfKind::FoldMix:
				for (auto& part : s.parts) {
					part.first = Apply(frame, id, part.first, e);
				}
				return Push(std::move(s));
			}
			return h;
		}

		// --- Parameter mode (plan §3.5; the fit's merge, SlabFit.h) ---

		uint32_t Resolve(Frame& frame, uint32_t h, double crossing) {
			if (h != 0 && arena[h].kind == SurfKind::ParamMix) {
				const SurfNode s = arena[h];
				return Blend(frame, s.a, s.b, s.w, crossing);
			}
			if (h != 0 && arena[h].kind == SurfKind::FoldMix) {
				return MergeFold(frame, h, crossing);
			}
			return h;
		}

		uint32_t ExactFallback(uint32_t bg, uint32_t fg, double m) {
			SurfNode s;
			s.kind = SurfKind::Mix;
			s.a = bg;
			s.b = fg;
			s.w = m;
			return Push(std::move(s));
		}

		uint32_t Blend(Frame& frame, uint32_t bgIn, uint32_t fgIn, double m, double crossing) {
			if (m <= 0.0) {
				return Resolve(frame, bgIn, crossing);
			}
			if (m >= 1.0) {
				return Resolve(frame, fgIn, crossing);
			}
			const uint32_t bg = Resolve(frame, bgIn, crossing);
			const uint32_t fg = Resolve(frame, fgIn, crossing);
			if (bg == 0 && fg == 0) {
				return 0;
			}
			const auto mismatch = [&](const char* what) {
				Report(Severity::Error, DiagnosticCode::ParameterStructure, frame, kInvalid,
					std::string("a parameter-mode mix over different structures (") + what + "): mixed exactly");
				return ExactFallback(bg, fg, m);
			};
			if (bg == 0 || fg == 0) {
				return mismatch("one side empty");
			}
			const SurfNode A = arena[bg];
			const SurfNode B = arena[fg];
			if (A.kind != B.kind) {
				return mismatch("operator");
			}
			const auto lerp = [m](double a, double b) { return a * (1.0 - m) + b * m; };
			SurfNode s;
			s.kind = A.kind;
			switch (A.kind) {
			case SurfKind::Closure: {
				if (A.schema != B.schema || A.closure.parameters.kind != B.closure.parameters.kind) {
					return mismatch("closure kind");
				}
				if (A.closure.extensions.size() != B.closure.extensions.size()) {
					return mismatch("extensions");
				}
				for (size_t k = 0; k < A.closure.extensions.size(); ++k) {
					if (A.closure.extensions[k].kind != B.closure.extensions[k].kind) {
						return mismatch("extensions");
					}
				}
				s = A;
				const ClosureKind kind = A.closure.parameters.kind;
				if (kind == ClosureKind::Slab || kind == ClosureKind::Fuzz) {
					if (!tables) {
						Report(Severity::Error, DiagnosticCode::ReferenceValue, frame, kInvalid, "a parameter-mode mix needs the slab tables: mixed exactly");
						return ExactFallback(bg, fg, m);
					}
					NormalFormClosure a, b;
					a.parameters = A.closure.parameters;
					a.weight = 1.0 - m;
					a.crossing = crossing;
					b.parameters = B.closure.parameters;
					b.weight = m;
					b.crossing = crossing;
					const NormalFormClosure merged = MergeClosures(*tables, a, b);
					s.closure.parameters = merged.parameters;
				} else {
					SlabParameters& p = s.closure.parameters;
					const SlabParameters &pa = A.closure.parameters, &pb = B.closure.parameters;
					const auto lv = [&](Vec3 x, Vec3 y) { return Vec3{ lerp(x.x, y.x), lerp(x.y, y.y), lerp(x.z, y.z) }; };
					p.diffuseAlbedo = lv(pa.diffuseAlbedo, pb.diffuseAlbedo);
					p.f0 = lv(pa.f0, pb.f0);
					p.f90 = lv(pa.f90, pb.f90);
					p.roughness = lerp(pa.roughness, pb.roughness);
					p.diffuseRoughness = lerp(pa.diffuseRoughness, pb.diffuseRoughness);
					p.emission = lv(pa.emission, pb.emission);
					for (size_t k = 0; k < s.record.size() && k < B.record.size(); ++k) {
						s.record[k] = lerp(A.record[k], B.record[k]);
					}
					p.kindRecord = KindOf(kind).EncodeRecord(s.record);
				}
				const Vec3 nrm = A.closure.normal * Splat(1.0 - m) + B.closure.normal * Splat(m);
				const double l = std::sqrt(Dot(nrm, nrm));
				s.closure.normal = l > 1e-6 ? nrm * Splat(1.0 / l) : A.closure.normal;
				s.closure.glintDensity = lerp(A.closure.glintDensity, B.closure.glintDensity);
				s.closure.glintMicroRoughness = lerp(A.closure.glintMicroRoughness, B.closure.glintMicroRoughness);
				s.closure.glintFilterWidth = lerp(A.closure.glintFilterWidth, B.closure.glintFilterWidth);
				for (size_t k = 0; k < s.closure.extensions.size(); ++k) {
					for (size_t c = 0; c < s.closure.extensions[k].payload.size(); ++c) {
						s.closure.extensions[k].payload[c] = lerp(A.closure.extensions[k].payload[c], B.closure.extensions[k].payload[c]);
					}
				}
				s.closure.node = A.closure.node + "|" + B.closure.node;
				if (!A.label.empty() || !B.label.empty()) {
					s.label = (A.label.empty() ? A.closure.node : A.label) + "|" + (B.label.empty() ? B.closure.node : B.label);
				}
				return Push(std::move(s));
			}
			case SurfKind::Mix:
			case SurfKind::Weight: {
				s.w = lerp(A.w, B.w);
				s.wId = A.wId == B.wId ? A.wId : nextId++;
				s.a = Blend(frame, A.a, B.a, m, crossing);
				if (A.kind == SurfKind::Mix) {
					s.b = Blend(frame, A.b, B.b, m, crossing);
				}
				return Push(std::move(s));
			}
			case SurfKind::Layer: {
				s.w = lerp(A.w, B.w);
				s.wId = A.wId == B.wId ? A.wId : nextId++;
				s.darkening = lerp(A.darkening, B.darkening);
				s.a = Blend(frame, A.a, B.a, m, s.w);
				s.b = Blend(frame, A.b, B.b, m, crossing);
				return Push(std::move(s));
			}
			case SurfKind::ParamMix:
			case SurfKind::FoldMix: break; // resolved above
			}
			return mismatch("operator");
		}

		// --- Folds (OP9.3; MaterialGraph.h "Folds") ---
		//
		// The source graph's Fold nodes run as an interpreter loop over the body function; the canonical graph's br_fold_* nodes
		// re-evaluate the nodes between br_fold_index and the combining node once per element. Both combine here.

		struct FoldElement {
			Value value;
			double aux = 0.0; // the weight (mixes) or the key (argmax)
		};

		static double FoldWeight(double w) { return FiniteInFloat(w) ? std::max(w, 0.0) : 0.0; }

		// The combined outputs, by name: out, and weight (mixes) or key (argmax). prototype: an element evaluated at index 0 for
		// the structure of a parameter fold with no element and an empty default (its weight is 0).
		std::pair<Value, Value> CombineFold(Frame& frame, NodeId id, FoldCombine combine, const std::vector<FoldElement>& elements, const Value& def,
			const std::function<FoldElement()>& prototype) {
			switch (combine) {
			case FoldCombine::Sum: {
				Value r = def;
				for (const FoldElement& e : elements) {
					for (uint32_t c = 0; c < r.Components(); ++c) {
						r.f[c] += e.value.f[c];
					}
				}
				return { r, Value::Float(0.0) };
			}
			case FoldCombine::Argmax: {
				int best = -1;
				for (size_t k = 0; k < elements.size(); ++k) {
					if (best < 0 || elements[k].aux > elements[best].aux) {
						best = static_cast<int>(k);
					}
				}
				return best < 0 ? std::pair<Value, Value>{ def, Value::Float(0.0) } : std::pair<Value, Value>{ elements[best].value, Value::Float(elements[best].aux) };
			}
			case FoldCombine::Parameter:
			case FoldCombine::Exact: break;
			}
			double total = 0.0;
			for (const FoldElement& e : elements) {
				total += FoldWeight(e.aux);
			}
			const double scale = 1.0 / std::max(1.0, total);
			const double fill = std::max(0.0, 1.0 - total) * scale;
			const uint32_t defHandle = HandleOf(def);
			if (combine == FoldCombine::Exact) {
				// The unrolled chain (MaterialFold.h ExpandFolds): acc = Mix(acc, element_i, c_i / C_i) from the empty surface, C_i the
				// coefficients so far, then Mix(acc, default, fill) (the coefficients and fill sum to 1).
				uint32_t acc = 0;
				double so = 0.0;
				const auto mix = [&](uint32_t fg, double m) {
					SurfNode s;
					s.kind = SurfKind::Mix;
					s.a = acc;
					s.b = fg;
					s.w = std::clamp(m, 0.0, 1.0);
					s.wId = nextId++;
					acc = Push(std::move(s));
				};
				for (const FoldElement& e : elements) {
					const double c = FoldWeight(e.aux) * scale;
					so += c;
					mix(HandleOf(e.value), so > 0.0 ? c / so : 0.0);
				}
				mix(defHandle, fill);
				return { SurfaceValue(acc), Value::Float(total) };
			}
			// Parameter: one closure, the chain of pairwise merges of the elements' (in order) and the default's (last, at fill), made
			// where the surface is lowered (MergeFold).
			SurfNode f;
			f.kind = SurfKind::FoldMix;
			f.closure.node = graph.Body(frame.function).nodes[id].name;
			for (const FoldElement& e : elements) {
				f.parts.push_back({ HandleOf(e.value), FoldWeight(e.aux) * scale });
			}
			if (defHandle != 0) {
				f.parts.push_back({ defHandle, fill });
			}
			if (f.parts.empty() && prototype) {
				f.parts.push_back({ HandleOf(prototype().value), 0.0 });
			}
			if (f.parts.empty()) {
				return { Value::EmptySurface(), Value::Float(total) };
			}
			f.w = defHandle == 0 ? std::min(1.0, total) : 1.0; // no default: the merge covers min(1, W)
			f.wId = nextId++;
			return { SurfaceValue(Push(std::move(f))), Value::Float(total) };
		}

		// A parameter fold's merge (CombineFold): the chain of pairwise parameter-mode merges (Blend), part k at m = c_k / C_k with
		// C_k the coefficients so far (the elements in order, the default last at fill), as the generated loop merges
		// (materialFold.hlsli MaterialsFoldMerge). Merged at crossing -1, as the loop does: a fold in a Layer's top merges its media
		// at the closures' own distance (LS4).
		uint32_t MergeFold(Frame& frame, uint32_t h, double crossing) {
			(void)crossing;
			const SurfNode fold = arena[h];
			uint32_t acc = 0;
			double so = 0.0;
			for (size_t k = 0; k < fold.parts.size(); ++k) {
				const auto [handle, c] = fold.parts[k];
				if (k == 0) {
					acc = Resolve(frame, handle, -1.0);
					so = c;
					continue;
				}
				so += c;
				acc = Blend(frame, acc, handle, so > 0.0 ? std::clamp(c / so, 0.0, 1.0) : 0.0, -1.0);
			}
			if (acc != 0 && arena[acc].kind == SurfKind::Closure) {
				// The merge is the fold's closure, named by the fold node (as the generated code labels it), whatever merged into it.
				SurfNode named = arena[acc];
				named.closure.node = fold.closure.node;
				named.label.clear();
				acc = Push(std::move(named));
			}
			if (acc != 0 && fold.w < 1.0) {
				SurfNode w;
				w.kind = SurfKind::Weight;
				w.a = acc;
				w.w = fold.w;
				w.wId = fold.wId;
				acc = Push(std::move(w));
			}
			return acc;
		}

		// A source graph's Fold node: the body called per element (an Exact fold's for every i < max, the weights of those past the
		// count 0, as the unrolled expansion has them).
		Result SourceFold(Frame& frame, NodeId id, const std::vector<Value>& in, const std::vector<uint64_t>& inIds) {
			const Node& n = graph.Body(frame.function).nodes[id];
			const GraphFunction& f = graph.functions[n.def];
			const std::optional<FoldCombine> combine = ParseFoldCombine(in[kFoldInputCombine].s);
			if (!combine) {
				Report(Severity::Error, DiagnosticCode::NotImplemented, frame, id, "a fold with an unknown combine: its default");
				return Fresh({ in[kFoldInputDefault] });
			}
			const int32_t max = std::clamp(in[kFoldInputMax].i, 0, kFoldMaxLimit);
			const int32_t count = std::clamp(in[kFoldInputCount].i, 0, max);
			uint32_t indexParameter = kInvalid;
			for (uint32_t p = 0; p < f.parameters.size(); ++p) {
				if (f.parameters[p].name == "index") {
					indexParameter = p;
				}
			}
			const auto outputOf = [&](std::string_view name) -> uint32_t {
				for (uint32_t o = 0; o < f.outputs.size(); ++o) {
					if (f.outputs[o].name == name) {
						return o;
					}
				}
				return kInvalid;
			};
			const uint32_t outIndex = outputOf("out");
			const uint32_t auxIndex = *combine == FoldCombine::Argmax ? outputOf("key") : outputOf("weight");
			const auto element = [&](int32_t i) {
				Frame inner;
				inner.function = n.def;
				inner.slice = frame.slice;
				inner.args.assign(in.begin() + kFoldInputArguments, in.end());
				inner.argIds.assign(inIds.begin() + kFoldInputArguments, inIds.end());
				if (indexParameter < inner.args.size()) {
					inner.args[indexParameter] = Value::Integer(i);
					inner.argIds[indexParameter] = nextId++;
				}
				inner.memo.resize(f.body.nodes.size());
				FoldElement e;
				if (outIndex != kInvalid) {
					const Result& r = Eval(inner, f.outputs[outIndex].port.node);
					e.value = r.values[f.outputs[outIndex].port.output];
				}
				if (auxIndex != kInvalid) {
					const Result& r = Eval(inner, f.outputs[auxIndex].port.node);
					e.aux = r.values[f.outputs[auxIndex].port.output].f[0];
				}
				return e;
			};
			std::vector<FoldElement> elements;
			const int32_t evaluated = *combine == FoldCombine::Exact ? max : count;
			for (int32_t i = 0; i < evaluated; ++i) {
				elements.push_back(element(i));
				if (i >= count) {
					elements.back().aux = 0.0;
				}
			}
			const auto [out, aux] = CombineFold(frame, id, *combine, elements, in[kFoldInputDefault], [&] { return element(0); });
			Result r;
			for (const FunctionOutput& o : f.outputs) {
				r.values.push_back(o.name == "out" ? out : aux);
				r.ids.push_back(nextId++);
			}
			return r;
		}

		// The nodes of `body` between fold index node `index` and combining node `fold` that read the index: what one element
		// re-evaluates. A combining node of the same index (an earlier fold over the same list) is closed: it does not.
		std::vector<NodeId> FoldRegion(const GraphBody& body, NodeId index, NodeId fold) const {
			std::vector<bool> reads(fold, false);
			std::vector<NodeId> region;
			if (index >= fold) {
				return region;
			}
			reads[index] = true;
			for (NodeId x = index + 1; x < fold; ++x) {
				const Node& node = body.nodes[x];
				const std::span<const Input> ins = graph.InputsOf(body, x);
				bool r = false;
				for (const Input& in : ins) {
					r = r || (in.source == InputSource::Connection && in.port.node < x && reads[in.port.node]);
				}
				if (r && node.cls == NodeClass::Value && IsBrFoldCombineOp(GetNodeDef(node.def).op) && !ins.empty() &&
					ins[0].source == InputSource::Connection && ins[0].port.node == index) {
					r = false;
				}
				reads[x] = r;
				if (r) {
					region.push_back(x);
				}
			}
			return region;
		}

		// A canonical br_fold_sum, br_fold_argmax or br_fold_mix: the loop its br_fold_index (input 0) counts.
		Result CanonicalFold(Frame& frame, NodeId id) {
			const GraphBody& body = graph.Body(frame.function);
			const NodeDef& def = GetNodeDef(body.nodes[id].def);
			const std::span<const Input> ins = graph.InputsOf(body, id);
			const auto value = [&](uint32_t k) -> Value {
				if (k == kInvalid || k >= ins.size()) {
					return Value{};
				}
				if (ins[k].source == InputSource::Literal) {
					return graph.literals[ins[k].literal];
				}
				return Eval(frame, ins[k].port.node).values[ins[k].port.output];
			};
			const FoldCombine combine = def.op == Op::BrFoldSum ? FoldCombine::Sum : def.op == Op::BrFoldArgmax ? FoldCombine::Argmax : FoldCombine::Parameter;
			const uint32_t kValue = def.InputIndex("value");
			const uint32_t kAux = combine == FoldCombine::Argmax ? def.InputIndex("key") : def.InputIndex("weight");
			const Value fallback = value(def.InputIndex("default"));
			const Input& indexInput = ins[def.InputIndex("index")];
			std::vector<FoldElement> elements;
			std::function<FoldElement()> prototype;
			if (indexInput.source == InputSource::Connection && indexInput.port.node < id &&
				GetNodeDef(body.nodes[indexInput.port.node].def).op == Op::BrFoldIndex) {
				const NodeId index = indexInput.port.node;
				const std::span<const Input> indexIns = graph.InputsOf(body, index);
				const NodeDef& indexDef = GetNodeDef(body.nodes[index].def);
				const Input& countIn = indexIns[indexDef.InputIndex("count")];
				const Input& maxIn = indexIns[indexDef.InputIndex("max")];
				const int32_t max = maxIn.source == InputSource::Literal ? std::clamp(graph.literals[maxIn.literal].i, 0, kFoldMaxLimit) : 0;
				const int32_t count = std::clamp(countIn.source == InputSource::Literal ? graph.literals[countIn.literal].i
																						: Eval(frame, countIn.port.node).values[countIn.port.output].i, 0, max);
				const std::vector<NodeId> region = FoldRegion(body, index, id);
				const auto element = [&](int32_t i) {
					for (NodeId r : region) {
						frame.memo[r].reset();
					}
					frame.memo[index] = Result{ { Value::Integer(i) }, { nextId++ } };
					FoldElement e;
					e.value = value(kValue);
					e.aux = kAux != kInvalid ? value(kAux).f[0] : 0.0;
					return e;
				};
				for (int32_t i = 0; i < count; ++i) {
					elements.push_back(element(i));
				}
				std::optional<FoldElement> proto;
				if (combine == FoldCombine::Parameter && elements.empty() && HandleOf(fallback) == 0) {
					proto = element(0);
				}
				for (NodeId r : region) {
					frame.memo[r].reset();
				}
				frame.memo[index].reset();
				if (proto) {
					prototype = [proto] { return *proto; };
				}
			} else {
				Report(Severity::Error, DiagnosticCode::InvalidReference, frame, id, "a fold's index is not a br_fold_index: no elements");
			}
			const auto [out, aux] = CombineFold(frame, id, combine, elements, fallback, prototype);
			return Fresh(combine == FoldCombine::Sum ? std::vector<Value>{ out } : std::vector<Value>{ out, aux });
		}

		// --- Lowering to a constant SlabGraph ---

		struct Lowering {
			SlabGraphBuilder b;
			std::map<uint64_t, ValueId> constants; // shared weights stay shared (N6)
			NodeId standIn = kInvalidId;
			std::vector<ReferenceClosure> closures;
		};

		ValueId WeightConstant(Lowering& L, double w, uint64_t id) {
			if (id != 0) {
				const auto it = L.constants.find(id);
				if (it != L.constants.end()) {
					return it->second;
				}
			}
			const ValueId v = L.b.Constant(w);
			if (id != 0) {
				L.constants.emplace(id, v);
			}
			return v;
		}

		// The empty surface where the tree needs a node: a zero-weight slab (coverage 0, no response).
		NodeId StandIn(Lowering& L) {
			if (L.standIn == kInvalidId) {
				L.standIn = L.b.Weight(L.b.Slab(L.b.DefaultSlabDesc(), "empty"), L.b.Constant(0.0), "empty");
			}
			return L.standIn;
		}

		NodeId LowerClosure(Lowering& L, const SurfNode& s) {
			const SlabParameters& p = s.closure.parameters;
			SlabDesc d = L.b.DefaultSlabDesc();
			d.kind = p.kind;
			d.kindRecord = p.kindRecord;
			d.diffuseAlbedo = L.b.Constant(p.diffuseAlbedo.x, p.diffuseAlbedo.y, p.diffuseAlbedo.z);
			d.roughness = L.b.Constant(p.roughness);
			if (p.kind != ClosureKind::Fuzz) {
				d.f0 = L.b.Constant(p.f0.x, p.f0.y, p.f0.z);
				d.f90 = L.b.Constant(p.f90.x, p.f90.y, p.f90.z);
				d.diffuseRoughness = L.b.Constant(p.diffuseRoughness);
				d.emission = L.b.Constant(p.emission.x, p.emission.y, p.emission.z);
				if (p.hasMedium) {
					d.mediumTransmittance = L.b.Constant(p.mediumTransmittance.x, p.mediumTransmittance.y, p.mediumTransmittance.z);
					d.mediumDistance = L.b.Constant(p.mediumDistance);
				}
			}
			L.closures.push_back(s.closure);
			return L.b.Slab(d, s.label.empty() ? s.closure.node : s.label);
		}

		// kInvalidId: the empty surface.
		NodeId Lower(Frame& frame, Lowering& L, uint32_t h, double crossing) {
			if (h == 0) {
				return kInvalidId;
			}
			if (arena[h].kind == SurfKind::ParamMix || arena[h].kind == SurfKind::FoldMix) {
				return Lower(frame, L, Resolve(frame, h, crossing), crossing);
			}
			const SurfNode s = arena[h];
			switch (s.kind) {
			case SurfKind::Closure: return LowerClosure(L, s);
			case SurfKind::Mix: {
				const NodeId bg = Lower(frame, L, s.a, crossing);
				const NodeId fg = Lower(frame, L, s.b, crossing);
				if (bg == kInvalidId && fg == kInvalidId) {
					return kInvalidId;
				}
				const ValueId w = WeightConstant(L, s.w, s.wId);
				if (bg == kInvalidId) {
					return L.b.Weight(fg, w); // (1 - m) empty + m fg
				}
				return L.b.Mix(bg, fg == kInvalidId ? StandIn(L) : fg, w);
			}
			case SurfKind::Weight: {
				const NodeId a = Lower(frame, L, s.a, crossing);
				return a == kInvalidId ? kInvalidId : L.b.Weight(a, WeightConstant(L, s.w, s.wId));
			}
			case SurfKind::Layer: {
				const NodeId top = Lower(frame, L, s.a, s.w);
				const NodeId base = Lower(frame, L, s.b, crossing);
				if (top == kInvalidId) {
					return base;
				}
				return L.b.Layer(top, base == kInvalidId ? StandIn(L) : base, WeightConstant(L, s.w, s.wId));
			}
			case SurfKind::ParamMix:
			case SurfKind::FoldMix: break;
			}
			return kInvalidId;
		}

		ReferenceMaterial Material() {
			ReferenceMaterial out;
			out.diagnostics = link.diagnostics;
			out.proxy = link.proxy;
			std::vector<Diagnostic> validation = ValidateGraph(graph);
			if (inputs.chainedParameterMixes) {
				std::erase_if(validation, [](const Diagnostic& d) { return d.code == DiagnosticCode::ParameterStructure; });
			}
			out.diagnostics.insert(out.diagnostics.end(), validation.begin(), validation.end());
			if (HasErrors(validation)) {
				out.proxy = true;
				return out;
			}
			const MaterialOutputs& o = graph.outputs;
			Frame& surface = roots[static_cast<uint32_t>(Slice::Surface)];
			Frame& coverage = roots[static_cast<uint32_t>(Slice::Coverage)];
			Frame& displacement = roots[static_cast<uint32_t>(Slice::Displacement)];
			const uint32_t root = o.surface.Valid() ? HandleOf(Eval(surface, o.surface.node).values[o.surface.output]) : 0u;

			Lowering L;
			NodeId lowered = Lower(surface, L, root, -1.0);
			if (lowered == kInvalidId) {
				lowered = StandIn(L);
			}
			L.b.SetRoot(lowered);
			slab::VisibilityPolicy visibility;
			visibility.alphaMode = static_cast<slab::AlphaMode>(o.alphaMode);
			out.alphaMode = o.alphaMode;
			out.twoSided = o.twoSided;
			visibility.twoSided = o.twoSided;
			if (o.alphaCutoff.Valid()) {
				out.alphaCutoff = Eval(coverage, o.alphaCutoff.node).values[o.alphaCutoff.output].f[0];
			}
			visibility.alphaCutoff = out.alphaCutoff;
			L.b.SetVisibility(visibility);
			if (o.occlusion.Valid()) {
				const double occ = Eval(surface, o.occlusion.node).values[o.occlusion.output].f[0];
				out.occlusion = FiniteInFloat(occ) ? occ : 1.0;
				L.b.SetAmbientOcclusion(L.b.Constant(out.occlusion));
			}
			out.lowered = L.b.Build();
			out.closures = std::move(L.closures);
			// The render path's placement rules (a Fuzz only on a Layer's top, a registered kind only on the base) are not the
			// language's: the normal form takes any closure kind anywhere a closure may be (Materials_Graph_IR.md §9).
			slab::ValidateOptions slabOptions;
			slabOptions.renderPlacement = false;
			const std::vector<slab::Diagnostic> slabDiagnostics = slab::Validate(out.lowered, slabOptions);
			if (slab::HasErrors(slabDiagnostics)) {
				Diagnostic d;
				d.code = DiagnosticCode::KindSchema;
				d.message = "the surface does not lower to a valid slab graph:\n" + slab::FormatDiagnostics(out.lowered, slabDiagnostics);
				out.diagnostics.push_back(std::move(d));
				out.proxy = true;
			} else {
				const TexelSampler none = [](const SlabGraph&, const slab::ValueNode&) { return std::array<double, 4>{}; };
				out.form = FlattenSurface(out.lowered, none);
				out.rootStatistics = NormalFormStatistics(out.form);
			}
			if (o.coverage.Valid()) {
				const double c = Eval(coverage, o.coverage.node).values[o.coverage.output].f[0];
				out.coverage = FiniteInFloat(c) ? c : 1.0;
			} else {
				out.coverage = out.rootStatistics.coverage;
			}
			if (o.displacement.Valid()) {
				Value d = Eval(displacement, o.displacement.node).values[o.displacement.output];
				for (uint32_t c = 0; c < d.Components(); ++c) {
					d.f[c] = FiniteInFloat(d.f[c]) ? d.f[c] : 0.0;
				}
				out.displacement = d;
			}
			for (const BlendExport& e : o.blend) {
				if (e.port.Valid()) {
					// A blend export is a boundary value too (language reference §2.4): a non-finite component is 0.
					Value v = Eval(surface, e.port.node).values[e.port.output];
					for (uint32_t c = 0; c < v.Components(); ++c) {
						v.f[c] = FiniteInFloat(v.f[c]) ? v.f[c] : 0.0;
					}
					out.blend.emplace_back(e.name, v);
				}
			}
			std::sort(markers.begin(), markers.end());
			markers.erase(std::unique(markers.begin(), markers.end()), markers.end());
			out.markers = markers;
			out.diagnostics.insert(out.diagnostics.end(), diagnostics.begin(), diagnostics.end());
			return out;
		}
	};

	MaterialReference::MaterialReference(const MaterialGraph& graph, const LinkResult& link, ReferenceInputs inputs, const SlabTables* tables)
		: m_impl(new Impl(graph, link, std::move(inputs), tables)) {}

	MaterialReference::~MaterialReference() { delete m_impl; }

	Value MaterialReference::Evaluate(Port port, Slice slice) {
		Impl::Frame& frame = m_impl->roots[static_cast<uint32_t>(slice)];
		if (!port.Valid() || port.node >= frame.memo.size()) {
			return {};
		}
		return m_impl->Eval(frame, port.node).values[port.output];
	}

	Value MaterialReference::EvaluateInFold(Port port, Slice slice, NodeId foldIndex, int32_t element) {
		Impl::Frame frame;
		frame.slice = slice;
		frame.memo.resize(m_impl->graph.body.nodes.size());
		if (!port.Valid() || port.node >= frame.memo.size() || foldIndex >= frame.memo.size()) {
			return {};
		}
		frame.memo[foldIndex] = Impl::Result{ { Value::Integer(element) }, { m_impl->nextId++ } };
		return m_impl->Eval(frame, port.node).values[port.output];
	}

	ReferenceMaterial MaterialReference::EvaluateMaterial() { return m_impl->Material(); }

	const std::vector<Diagnostic>& MaterialReference::Diagnostics() const { return m_impl->diagnostics; }

} // namespace slab::mg
