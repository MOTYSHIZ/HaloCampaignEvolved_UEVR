#pragma once
#include <filesystem>
#include <string>

namespace hcevr {
// Lower-case hex SHA-256 of a file's bytes, or an empty string when it cannot be read. `error` receives the Win32
// error (ERROR_VIRUS_INFECTED when an antivirus blocked the read).
std::string Sha256File(const std::filesystem::path& file, unsigned long* error = nullptr);
std::string Sha256Bytes(const void* data, size_t size);
} // namespace hcevr
