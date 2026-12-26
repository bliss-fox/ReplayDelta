#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace replaydelta::core {

std::string sha256_hex(std::span<const uint8_t> data);
std::string sha256_hex(std::string_view text);
std::optional<std::string> sha256_file_hex(const std::filesystem::path& path, std::string& error);
bool IsLowerHexSha256(std::string_view text) noexcept;

} // namespace replaydelta::core
