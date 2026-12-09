#include "sha256.h"
#include <windows.h>
#include <bcrypt.h>
#include <vector>

namespace hcevr {
namespace {
struct Hasher
{
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    bool ok = false;
    Hasher()
    {
        ok = BCRYPT_SUCCESS(BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0)) &&
             BCRYPT_SUCCESS(BCryptCreateHash(alg, &hash, nullptr, 0, nullptr, 0, 0));
    }
    ~Hasher()
    {
        if (hash)
            BCryptDestroyHash(hash);
        if (alg)
            BCryptCloseAlgorithmProvider(alg, 0);
    }
    bool Add(const void* data, ULONG size)
    {
        return ok && BCRYPT_SUCCESS(BCryptHashData(hash, static_cast<PUCHAR>(const_cast<void*>(data)), size, 0));
    }
    std::string Hex()
    {
        unsigned char digest[32]{};
        if (!ok || !BCRYPT_SUCCESS(BCryptFinishHash(hash, digest, sizeof(digest), 0)))
            return {};
        static const char* const kHex = "0123456789abcdef";
        std::string text;
        for (unsigned char byte : digest)
        {
            text.push_back(kHex[byte >> 4]);
            text.push_back(kHex[byte & 15]);
        }
        return text;
    }
};
} // namespace

std::string Sha256Bytes(const void* data, size_t size)
{
    Hasher hasher;
    return hasher.Add(data, static_cast<ULONG>(size)) ? hasher.Hex() : std::string();
}

std::string Sha256File(const std::filesystem::path& file, unsigned long* error)
{
    if (error)
        *error = ERROR_SUCCESS;
    HANDLE handle = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (handle == INVALID_HANDLE_VALUE)
    {
        if (error)
            *error = GetLastError();
        return {};
    }
    Hasher hasher;
    std::vector<char> buffer(1 << 20);
    bool good = hasher.ok;
    for (;;)
    {
        DWORD read = 0;
        if (!ReadFile(handle, buffer.data(), static_cast<DWORD>(buffer.size()), &read, nullptr))
        {
            if (error)
                *error = GetLastError();
            good = false;
            break;
        }
        if (!read)
            break;
        if (!hasher.Add(buffer.data(), read))
        {
            good = false;
            break;
        }
    }
    CloseHandle(handle);
    return good ? hasher.Hex() : std::string();
}
} // namespace hcevr
