#include "replaydelta/core/util/sha256.hpp"
#include "replaydelta/core/util/utf8_path.hpp"

#include <array>
#include <bit>
#include <cstring>
#include <fstream>

namespace replaydelta::core {
namespace {

class Sha256Hasher {
public:
  Sha256Hasher() { Reset(); }

  void Reset() {
    state_ = {
        0x6a09e667U, 0xbb67ae85U, 0x3c6ef372U, 0xa54ff53aU,
        0x510e527fU, 0x9b05688cU, 0x1f83d9abU, 0x5be0cd19U};
    total_bytes_ = 0;
    buffer_len_ = 0;
  }

  void Update(const uint8_t* data, size_t len) {
    if (len == 0) {
      return;
    }
    total_bytes_ += static_cast<uint64_t>(len);
    size_t offset = 0;
    if (buffer_len_ > 0) {
      const size_t needed = 64 - buffer_len_;
      const size_t take = len < needed ? len : needed;
      std::memcpy(buffer_.data() + buffer_len_, data, take);
      buffer_len_ += take;
      offset += take;
      if (buffer_len_ == 64) {
        Transform(buffer_.data());
        buffer_len_ = 0;
      }
    }
    while (offset + 64 <= len) {
      Transform(data + offset);
      offset += 64;
    }
    if (offset < len) {
      const size_t rem = len - offset;
      std::memcpy(buffer_.data(), data + offset, rem);
      buffer_len_ = rem;
    }
  }

  std::string FinalHex() {
    const uint64_t total_bits = total_bytes_ * 8ULL;

    const uint8_t pad_one = 0x80U;
    Update(&pad_one, 1);

    // Update incremented total_bytes_, so reset bit length for padding calculation using buffer_len_
    std::array<uint8_t, 64> zeros{};
    if (buffer_len_ > 56) {
      const size_t pad_zeros = 64 - buffer_len_;
      std::memcpy(buffer_.data() + buffer_len_, zeros.data(), pad_zeros);
      Transform(buffer_.data());
      buffer_len_ = 0;
    }
    if (buffer_len_ < 56) {
      const size_t pad_zeros = 56 - buffer_len_;
      std::memcpy(buffer_.data() + buffer_len_, zeros.data(), pad_zeros);
      buffer_len_ = 56;
    }

    for (size_t i = 0; i < 8; ++i) {
      const unsigned shift = static_cast<unsigned>((7U - i) * 8U);
      buffer_[56 + i] = static_cast<uint8_t>((total_bits >> shift) & 0xFFULL);
    }
    Transform(buffer_.data());
    buffer_len_ = 0;

    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(64);
    for (const uint32_t word : state_) {
      for (int shift = 28; shift >= 0; shift -= 4) {
        out.push_back(kHex[(word >> static_cast<unsigned>(shift)) & 0xFU]);
      }
    }
    return out;
  }

private:
  void Transform(const uint8_t block[64]) {
    static constexpr std::array<uint32_t, 64> kRoundConstants = {
        0x428a2f98U, 0x71374491U, 0xb5c0fbcfU, 0xe9b5dba5U, 0x3956c25bU, 0x59f111f1U, 0x923f82a4U, 0xab1c5ed5U,
        0xd807aa98U, 0x12835b01U, 0x243185beU, 0x550c7dc3U, 0x72be5d74U, 0x80deb1feU, 0x9bdc06a7U, 0xc19bf174U,
        0xe49b69c1U, 0xefbe4786U, 0x0fc19dc6U, 0x240ca1ccU, 0x2de92c6fU, 0x4a7484aaU, 0x5cb0a9dcU, 0x76f988daU,
        0x983e5152U, 0xa831c66dU, 0xb00327c8U, 0xbf597fc7U, 0xc6e00bf3U, 0xd5a79147U, 0x06ca6351U, 0x14292967U,
        0x27b70a85U, 0x2e1b2138U, 0x4d2c6dfcU, 0x53380d13U, 0x650a7354U, 0x766a0abbU, 0x81c2c92eU, 0x92722c85U,
        0xa2bfe8a1U, 0xa81a664bU, 0xc24b8b70U, 0xc76c51a3U, 0xd192e819U, 0xd6990624U, 0xf40e3585U, 0x106aa070U,
        0x19a4c116U, 0x1e376c08U, 0x2748774cU, 0x34b0bcb5U, 0x391c0cb3U, 0x4ed8aa4aU, 0x5b9cca4fU, 0x682e6ff3U,
        0x748f82eeU, 0x78a5636fU, 0x84c87814U, 0x8cc70208U, 0x90befffaU, 0xa4506cebU, 0xbef9a3f7U, 0xc67178f2U};

    std::array<uint32_t, 64> w{};
    for (size_t i = 0; i < 16; ++i) {
      const size_t idx = i * 4;
      w[i] = (static_cast<uint32_t>(block[idx]) << 24) |
             (static_cast<uint32_t>(block[idx + 1]) << 16) |
             (static_cast<uint32_t>(block[idx + 2]) << 8) |
             static_cast<uint32_t>(block[idx + 3]);
    }
    for (size_t i = 16; i < 64; ++i) {
      const uint32_t s0 = std::rotr(w[i - 15], 7) ^ std::rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
      const uint32_t s1 = std::rotr(w[i - 2], 17) ^ std::rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
      w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }

    uint32_t a = state_[0];
    uint32_t b = state_[1];
    uint32_t c = state_[2];
    uint32_t d = state_[3];
    uint32_t e = state_[4];
    uint32_t f = state_[5];
    uint32_t g = state_[6];
    uint32_t h = state_[7];

    for (size_t i = 0; i < 64; ++i) {
      const uint32_t S1 = std::rotr(e, 6) ^ std::rotr(e, 11) ^ std::rotr(e, 25);
      const uint32_t ch = (e & f) ^ ((~e) & g);
      const uint32_t temp1 = h + S1 + ch + kRoundConstants[i] + w[i];
      const uint32_t S0 = std::rotr(a, 2) ^ std::rotr(a, 13) ^ std::rotr(a, 22);
      const uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
      const uint32_t temp2 = S0 + maj;

      h = g;
      g = f;
      f = e;
      e = d + temp1;
      d = c;
      c = b;
      b = a;
      a = temp1 + temp2;
    }

    state_[0] += a;
    state_[1] += b;
    state_[2] += c;
    state_[3] += d;
    state_[4] += e;
    state_[5] += f;
    state_[6] += g;
    state_[7] += h;
  }

  std::array<uint32_t, 8> state_{};
  uint64_t total_bytes_{0};
  std::array<uint8_t, 64> buffer_{};
  size_t buffer_len_{0};
};

} // namespace

std::string sha256_hex(std::span<const uint8_t> data) {
  Sha256Hasher hasher;
  hasher.Update(data.data(), data.size());
  return hasher.FinalHex();
}

std::string sha256_hex(std::string_view text) {
  return sha256_hex(std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(text.data()), text.size()));
}

std::optional<std::string> sha256_file_hex(const std::filesystem::path& path, std::string& error) {
  std::ifstream ifs(path, std::ios::binary);
  if (!ifs.is_open()) {
    error = "Failed to open file for SHA-256: " + PathToUtf8(path);
    return std::nullopt;
  }

  Sha256Hasher hasher;
  std::array<uint8_t, 65536> buf{};
  while (ifs) {
    ifs.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(buf.size()));
    const std::streamsize count = ifs.gcount();
    if (count > 0) {
      hasher.Update(buf.data(), static_cast<size_t>(count));
    }
  }
  if (ifs.bad()) {
    error = "I/O error while reading file for SHA-256: " + PathToUtf8(path);
    return std::nullopt;
  }
  return hasher.FinalHex();
}

bool IsLowerHexSha256(std::string_view text) noexcept {
  if (text.size() != 64) {
    return false;
  }
  for (const char ch : text) {
    const unsigned char uch = static_cast<unsigned char>(ch);
    if (!((uch >= '0' && uch <= '9') || (uch >= 'a' && uch <= 'f'))) {
      return false;
    }
  }
  return true;
}

} // namespace replaydelta::core
