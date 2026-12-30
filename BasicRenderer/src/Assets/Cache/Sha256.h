#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <stdexcept>

#include <Windows.h>
#include <bcrypt.h>

// SHA-256 of bytes given in pieces. Throws when Windows gives no hash: a digest names content, so there is none to fall back to.
class Sha256Stream {
public:
	Sha256Stream()
	{
		if (BCryptOpenAlgorithmProvider(&m_algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0) throw std::runtime_error("SHA-256 is unavailable");
		if (BCryptCreateHash(m_algorithm, &m_hash, nullptr, 0, nullptr, 0, 0) < 0) {
			BCryptCloseAlgorithmProvider(m_algorithm, 0);
			throw std::runtime_error("SHA-256 is unavailable");
		}
	}
	~Sha256Stream()
	{
		BCryptDestroyHash(m_hash);
		BCryptCloseAlgorithmProvider(m_algorithm, 0);
	}
	Sha256Stream(const Sha256Stream&) = delete;
	Sha256Stream& operator=(const Sha256Stream&) = delete;

	void Add(std::span<const std::byte> bytes)
	{
		constexpr std::size_t kPiece = std::size_t{ 1 } << 30; // the API counts bytes in 32 bits
		while (!bytes.empty()) {
			const std::span<const std::byte> piece = bytes.first((std::min)(bytes.size(), kPiece));
			if (BCryptHashData(m_hash, reinterpret_cast<PUCHAR>(const_cast<std::byte*>(piece.data())), static_cast<ULONG>(piece.size()), 0) < 0) {
				throw std::runtime_error("SHA-256 failed");
			}
			bytes = bytes.subspan(piece.size());
		}
	}
	// Once, after the last Add.
	[[nodiscard]] std::array<std::uint8_t, 32> Finish()
	{
		std::array<std::uint8_t, 32> digest{};
		if (BCryptFinishHash(m_hash, digest.data(), static_cast<ULONG>(digest.size()), 0) < 0) throw std::runtime_error("SHA-256 failed");
		return digest;
	}

private:
	BCRYPT_ALG_HANDLE m_algorithm = nullptr;
	BCRYPT_HASH_HANDLE m_hash = nullptr;
};
