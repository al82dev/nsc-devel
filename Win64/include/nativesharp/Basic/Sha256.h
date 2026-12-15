#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <span>
#include <string>

namespace nativesharp::basic {
using Sha256Digest = std::array<std::uint8_t, 32>;

class Sha256Accumulator final {
public:
  Sha256Accumulator();
  void update(std::span<const std::uint8_t> input);
  Sha256Digest digest() const;

private:
  std::array<std::uint32_t, 8> state_;
  std::array<std::uint8_t, 64> tail_{};
  std::uint64_t size_ = 0;
};

Sha256Digest sha256(std::span<const std::uint8_t> input);

bool sha256File(const std::filesystem::path &path, Sha256Digest &digest,
                std::uintmax_t &size, std::string &error);

std::string sha256Hex(const Sha256Digest &digest);
} // namespace nativesharp::basic
