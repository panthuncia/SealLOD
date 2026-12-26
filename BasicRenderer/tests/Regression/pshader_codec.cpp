// Review 2026-12-26, round 4 (pshader): the shader's BC7 mode 6 and BC4/BC5 encoders on WARP, decoded here as the formats define.
#include "pshader_support.h"

#include <array>

using namespace pshader;

namespace {

	using Texel = std::array<double, 4>;
	using Block = std::array<Texel, 16>;

	std::vector<std::array<uint32_t, 4>> Encode(const wchar_t* codec, const std::vector<Block>& blocks) {
		std::vector<float> texels;
		texels.reserve(blocks.size() * 64);
		for (const Block& block : blocks) {
			for (const Texel& texel : block) {
				for (double v : texel) {
					texels.push_back(float(v));
				}
			}
		}
		const Kernel kernel(PSHADER_CODEC_SHADER, { std::wstring(L"PSHADER_CODEC=") + codec });
		const std::vector<uint8_t> bytes =
			slab_gpu_test::RunOnGpu(kernel.dxil, { slab_gpu_test::Bytes(texels) }, blocks.size() * 16, uint32_t((blocks.size() + 15) / 16));
		std::vector<std::array<uint32_t, 4>> words(blocks.size());
		std::memcpy(words.data(), bytes.data(), blocks.size() * 16);
		return words;
	}

	uint32_t Bits(const std::array<uint32_t, 4>& words, uint32_t& at, uint32_t count) {
		uint32_t value = 0;
		for (uint32_t i = 0; i < count; ++i, ++at) {
			value |= ((words[at / 32] >> (at % 32)) & 1u) << i;
		}
		return value;
	}

	// BC7 mode 6 (the Direct3D 11 functional specification): one subset, RGBA 7-bit endpoints with a p-bit each, 4-bit indices, the first
	// texel's highest index bit left out. False when the block is of another mode.
	bool DecodeMode6(const std::array<uint32_t, 4>& words, Block& out) {
		static constexpr int kWeights[16] = { 0, 4, 9, 13, 17, 21, 26, 30, 34, 38, 43, 47, 51, 55, 60, 64 };
		uint32_t at = 0;
		if (Bits(words, at, 7) != 64u) {
			return false;
		}
		int endpoints[2][4];
		for (int channel = 0; channel < 4; ++channel) {
			for (auto& endpoint : endpoints) {
				endpoint[channel] = int(Bits(words, at, 7)) << 1;
			}
		}
		for (auto& endpoint : endpoints) {
			const int p = int(Bits(words, at, 1));
			for (int& channel : endpoint) {
				channel |= p;
			}
		}
		for (int texel = 0; texel < 16; ++texel) {
			const int weight = kWeights[Bits(words, at, texel == 0 ? 3 : 4)];
			for (size_t channel = 0; channel < 4; ++channel) {
				out[size_t(texel)][channel] = ((64 - weight) * endpoints[0][channel] + weight * endpoints[1][channel] + 32) >> 6;
			}
		}
		return at == 128;
	}

	double WorstError(const Block& a, const Block& b) {
		double worst = 0.0;
		for (size_t t = 0; t < 16; ++t) {
			for (size_t c = 0; c < 4; ++c) {
				worst = std::max(worst, std::abs(a[t][c] - b[t][c]));
			}
		}
		return worst;
	}
	double Rms(const Block& a, const Block& b) {
		double sum = 0.0;
		for (size_t t = 0; t < 16; ++t) {
			for (size_t c = 0; c < 4; ++c) {
				sum += (a[t][c] - b[t][c]) * (a[t][c] - b[t][c]);
			}
		}
		return std::sqrt(sum / 16.0);
	}

	Block TwoColours(const Texel& a, const Texel& b, uint32_t mask) {
		Block block;
		for (size_t t = 0; t < 16; ++t) {
			block[t] = (mask >> t) & 1u ? b : a;
		}
		return block;
	}

	const wchar_t* const kBc7Codecs[] = { L"0", L"1" }; // BasicRenderer's and the terrain module's copies.

	// Mode 6 holds any flat colour within a step (7 bits and one parity bit shared by the channels), any two colours within two, a straight
	// ramp within the weights' spacing, and never does worse than the block's mean by more than the rounding.
	// Mutations caught: the anchor index not flipped with its endpoints, a p-bit written before the endpoints, weights off by one entry.
	void Bc7(Report& report) {
		Rng rng(report.seed);
		std::vector<Block> blocks;
		std::vector<int> kinds; // 0 flat, 1 two colours, 2 ramp, 3 noise
		const auto random = [&] {
			Texel t;
			for (double& c : t) {
				c = rng.Below(256);
			}
			return t;
		};
		blocks.push_back(TwoColours({ 0, 0, 0, 255 }, { 255, 255, 255, 255 }, 0xF0F0));
		kinds.push_back(1);
		for (uint32_t i = 0; i < 2000 * report.scale; ++i) {
			const Texel a = random(), b = random();
			blocks.push_back(TwoColours(a, a, 0));
			kinds.push_back(0);
			double trade = 0.0;
			for (size_t c = 0; c < 4; ++c) {
				trade += (b[c] - a[c]) * std::abs(b[c] - a[c]);
			}
			if (std::abs(trade) > 500.0) { // Even trades between channels are pshader-3's.
				blocks.push_back(TwoColours(a, b, 1u + rng.Below(0xFFFE)));
				kinds.push_back(1);
			}
			Block ramp, noise;
			for (size_t t = 0; t < 16; ++t) {
				for (size_t c = 0; c < 4; ++c) {
					ramp[t][c] = a[c] + (b[c] - a[c]) * double((t * 7) % 16) / 15.0;
					noise[t][c] = std::clamp(a[c] + rng.Range(-40.0, 40.0), 0.0, 255.0);
				}
			}
			if (std::abs(trade) > 500.0) {
				blocks.push_back(ramp);
				kinds.push_back(2);
			}
			blocks.push_back(noise);
			kinds.push_back(3);
		}
		for (const wchar_t* codec : kBc7Codecs) {
			const auto words = Encode(codec, blocks);
			for (size_t i = 0; i < blocks.size(); ++i) {
				Block decoded{};
				const bool mode6 = DecodeMode6(words[i], decoded);
				if (i == 0) {
					report.Control(mode6 && WorstError(blocks[0], decoded) <= 1.0, "a black and white block comes back");
					if (codec == kBc7Codecs[0]) {
						report.ControlOk();
					}
				}
				if (!mode6) {
					report.Bug("bc7-mode", "encoder %ls block %zu is not mode 6: %#x", codec, i, words[i][0]);
					continue;
				}
				static constexpr double kBounds[3] = { 1.0, 2.5, 5.0 };
				static constexpr const char* kNames[3] = { "a flat colour", "two colours", "a ramp" };
				const int kind = kinds[i];
				if (kind < 3) {
					if (const double error = WorstError(blocks[i], decoded); error > kBounds[kind]) {
						report.Bug("bc7-error", "encoder %ls: %s is off by %g steps, expected at most %g (block %zu)", codec, kNames[kind], error,
							kBounds[kind], i);
					}
					continue;
				}
				Texel mean{};
				for (const Texel& t : blocks[i]) {
					for (size_t c = 0; c < 4; ++c) {
						mean[c] += t[c] / 16.0;
					}
				}
				if (Rms(blocks[i], decoded) > Rms(blocks[i], TwoColours(mean, mean, 0)) * 1.02 + 3.0) {
					report.Bug("bc7-noise", "encoder %ls: noise is off by %g, its mean by %g (block %zu)", codec, Rms(blocks[i], decoded),
						Rms(blocks[i], TwoColours(mean, mean, 0)), i);
				}
			}
		}
	}

	// pshader-3: two colours that trade as much of one channel as of another, a mask texture's red and green texels. Mode 6 holds them
	// exactly. The control is the same pair with a slightly uneven trade.
	void Bc7EvenTrade(Report& report) {
		struct Pair {
			Texel a, b;
		};
		const Pair pairs[] = { { { 255, 0, 0, 255 }, { 0, 200, 0, 255 } }, { { 255, 0, 0, 255 }, { 0, 255, 0, 255 } }, { { 200, 40, 90, 255 }, { 40, 200, 90,
			255 } },
			{ { 0, 0, 255, 255 }, { 0, 255, 0, 255 } }, { { 255, 128, 128, 0 }, { 0, 128, 128, 255 } } };
		std::vector<Block> blocks;
		for (const Pair& pair : pairs) {
			blocks.push_back(TwoColours(pair.a, pair.b, 0xFF00));
			blocks.push_back(TwoColours(pair.a, pair.b, 0x0180));
		}
		for (const wchar_t* codec : kBc7Codecs) {
			const auto words = Encode(codec, blocks);
			for (size_t i = 0; i < blocks.size(); ++i) {
				Block decoded{};
				const bool mode6 = DecodeMode6(words[i], decoded);
				const double error = mode6 ? WorstError(blocks[i], decoded) : 255.0;
				if (i < 2) {
					report.Control(error <= 2.5, "encoder %ls: red and a darker green come back, off by %g", codec, error);
					if (i == 1 && codec == kBc7Codecs[0]) {
						report.ControlOk();
					}
				} else if (error > 2.5) {
					report.Bug("pshader-3", "encoder %ls: texel 0 expected (%g, %g, %g, %g), got (%g, %g, %g, %g); the block's worst error is %g steps", codec,
						blocks[i][0][0], blocks[i][0][1], blocks[i][0][2], blocks[i][0][3], decoded[0][0], decoded[0][1], decoded[0][2], decoded[0][3], error);
				}
			}
		}
	}

	// One BC4 channel: endpoints, then sixteen 3-bit indices; six values between when the first endpoint is larger, else four and 0 and 255.
	std::array<double, 16> DecodeBc4(uint64_t bits) {
		const double a = double(bits & 0xFF), b = double((bits >> 8) & 0xFF);
		double palette[8] = { a, b };
		for (int i = 2; i < 8; ++i) {
			palette[i] = a > b ? ((8 - i) * a + (i - 1) * b) / 7.0 : i == 6 ? 0.0 : i == 7 ? 255.0 : ((6 - i) * a + (i - 1) * b) / 5.0;
		}
		std::array<double, 16> out;
		for (size_t t = 0; t < 16; ++t) {
			out[t] = palette[(bits >> (16 + 3 * t)) & 7];
		}
		return out;
	}

	// The encoder keeps the best of its candidates, the plain range among them. That one is within half of a seventh of the range at every
	// texel, plus half a step for its rounded ends, so the kept block's summed square is at most sixteen times that bound's.
	// Mutations caught: an index that straddles the two words losing its top bits, green written over red, the exact 0 and 255 swapped.
	void Bc5(Report& report) {
		Rng rng(report.seed);
		std::vector<Block> blocks;
		{
			Block ramp{};
			for (size_t t = 0; t < 16; ++t) {
				ramp[t] = { double(t % 8) * 7.0, 255.0 - double(t % 8) * 14.0, 0, 0 };
			}
			blocks.push_back(ramp);
		}
		for (uint32_t i = 0; i < 1500 * report.scale; ++i) {
			Block block{};
			for (size_t c = 0; c < 2; ++c) {
				const int kind = int(rng.Below(5));
				const double centre = rng.Range(0, 255), spread = kind == 0 ? 0.0 : kind == 1 ? 1.0 : rng.Range(1, 200);
				for (Texel& texel : block) {
					texel[c] = std::clamp(centre + rng.Range(-spread, spread), 0.0, 255.0);
					if (kind == 4 && rng.Below(3) == 0) {
						texel[c] = rng.Below(2) ? 0.0 : 255.0;
					}
				}
			}
			blocks.push_back(block);
		}
		const auto words = Encode(L"2", blocks);
		for (size_t i = 0; i < blocks.size(); ++i) {
			for (size_t c = 0; c < 2; ++c) {
				const std::array<double, 16> decoded = DecodeBc4(uint64_t(words[i][2 * c + 1]) << 32 | words[i][2 * c]);
				double lo = 255.0, hi = 0.0, sum = 0.0;
				for (size_t t = 0; t < 16; ++t) {
					lo = std::min(lo, blocks[i][t][c]);
					hi = std::max(hi, blocks[i][t][c]);
					sum += (decoded[t] - blocks[i][t][c]) * (decoded[t] - blocks[i][t][c]);
				}
				// Rounded ends up to a step further apart than the range.
				const double each = (hi - lo + 1.0) / 14.0 + 0.5, rms = std::sqrt(sum / 16.0);
				if (i == 0) {
					report.Control(rms < 0.01, "a ramp of eight even values is exact, off by %g", rms);
				} else if (rms > each * 1.0001) {
					report.Bug("bc5-error", "block %zu channel %zu (%g to %g): off by %g rms, expected at most %g", i, c, lo, hi, rms, each);
				}
			}
			if (i == 0) {
				report.ControlOk();
			}
		}
	}

} // namespace

int main(int argc, char** argv) {
	return Main(argc, argv, { { "bc7", Bc7 }, { "pshader-3", Bc7EvenTrade }, { "bc5", Bc5 } });
}
