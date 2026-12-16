#include "guest_fips.h"

#include <windows.h>
#include <bcrypt.h>

namespace winand::elf {

FipsDigest BoringCryptoHmac(std::span<const char> image,
                                       const std::vector<FipsRange>& ranges) {
    for (const auto range : ranges) {
        if (!range.size || range.offset > image.size() || range.size > image.size() - range.offset)
            throw std::runtime_error("Invalid BoringCrypto integrity range");
    }
    struct Provider {
        BCRYPT_ALG_HANDLE handle{};
        ~Provider() { if (handle) BCryptCloseAlgorithmProvider(handle, 0); }
    } provider;
    if (BCryptOpenAlgorithmProvider(&provider.handle, BCRYPT_SHA256_ALGORITHM, nullptr,
                                    BCRYPT_ALG_HANDLE_HMAC_FLAG) < 0)
        throw std::runtime_error("Cannot open BoringCrypto HMAC provider");
    struct Hash {
        BCRYPT_HASH_HANDLE handle{};
        ~Hash() { if (handle) BCryptDestroyHash(handle); }
    } hash;
    unsigned char key[64]{};
    if (BCryptCreateHash(provider.handle, &hash.handle, nullptr, 0, key, sizeof(key), 0) < 0)
        throw std::runtime_error("Cannot create BoringCrypto HMAC");
    const auto update = [&](std::span<const char> bytes) {
        if (bytes.size() > UINT32_MAX || BCryptHashData(hash.handle,
            reinterpret_cast<unsigned char*>(const_cast<char*>(bytes.data())),
            static_cast<ULONG>(bytes.size()), 0) < 0)
            throw std::runtime_error("Cannot hash BoringCrypto integrity range");
    };
    for (const auto range : ranges) {
        if (ranges.size() == 2) {
            const uint64_t length = range.size;
            update({reinterpret_cast<const char*>(&length), sizeof(length)});
        }
        update(image.subspan(range.offset, range.size));
    }
    FipsDigest result{};
    if (BCryptFinishHash(hash.handle, result.data(), static_cast<ULONG>(result.size()), 0) < 0)
        throw std::runtime_error("Cannot finalize BoringCrypto HMAC");
    return result;
}

} // namespace winand::elf
