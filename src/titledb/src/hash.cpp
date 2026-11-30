#include "lt/titledb/hash.h"

#include <algorithm>
#include <cstring>

#include <windows.h>

#include <bcrypt.h>

namespace lt::titledb {

namespace {

bool succeeded(NTSTATUS status)
{
    return status >= 0;
}

} // namespace

Sha256::Sha256()
{
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    if (!succeeded(BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr,
            BCRYPT_HASH_REUSABLE_FLAG))) {
        return;
    }
    BCRYPT_HASH_HANDLE hash = nullptr;
    if (!succeeded(BCryptCreateHash(algorithm, &hash, nullptr, 0, nullptr, 0, BCRYPT_HASH_REUSABLE_FLAG))) {
        BCryptCloseAlgorithmProvider(algorithm, 0);
        return;
    }
    algorithm_ = algorithm;
    hash_ = hash;
}

Sha256::~Sha256()
{
    if (hash_ != nullptr) {
        BCryptDestroyHash(static_cast<BCRYPT_HASH_HANDLE>(hash_));
    }
    if (algorithm_ != nullptr) {
        BCryptCloseAlgorithmProvider(static_cast<BCRYPT_ALG_HANDLE>(algorithm_), 0);
    }
}

bool Sha256::update(std::span<const std::uint8_t> data)
{
    if (hash_ == nullptr) {
        return false;
    }
    // BCrypt recibe el tamaño en 32 bits.
    constexpr std::size_t chunk_limit = std::size_t{1} << 30;
    std::size_t done = 0;
    while (done < data.size()) {
        const std::size_t chunk = std::min(chunk_limit, data.size() - done);
        // La API no declara const el puntero de entrada, pero no escribe en él.
        auto* input = const_cast<PUCHAR>(data.data() + done);
        if (!succeeded(BCryptHashData(static_cast<BCRYPT_HASH_HANDLE>(hash_), input, static_cast<ULONG>(chunk), 0))) {
            return false;
        }
        done += chunk;
    }
    return true;
}

bool Sha256::finish(Digest256& out)
{
    if (hash_ == nullptr) {
        return false;
    }
    return succeeded(BCryptFinishHash(static_cast<BCRYPT_HASH_HANDLE>(hash_), out.data(),
        static_cast<ULONG>(out.size()), 0));
}

bool Sha256::digest(std::span<const std::uint8_t> data, Digest256& out)
{
    return update(data) && finish(out);
}

std::string to_hex(std::span<const std::uint8_t> bytes)
{
    static constexpr char digits[] = "0123456789abcdef";
    std::string text;
    text.reserve(bytes.size() * 2);
    for (const std::uint8_t byte : bytes) {
        text.push_back(digits[byte >> 4]);
        text.push_back(digits[byte & 15]);
    }
    return text;
}

bool from_hex(std::string_view text, std::span<std::uint8_t> out)
{
    if (text.size() != out.size() * 2) {
        return false;
    }
    auto nibble = [](char c) -> int {
        if (c >= '0' && c <= '9') {
            return c - '0';
        }
        if (c >= 'a' && c <= 'f') {
            return c - 'a' + 10;
        }
        if (c >= 'A' && c <= 'F') {
            return c - 'A' + 10;
        }
        return -1;
    };
    for (std::size_t i = 0; i < out.size(); ++i) {
        const int high = nibble(text[i * 2]);
        const int low = nibble(text[i * 2 + 1]);
        if (high < 0 || low < 0) {
            return false;
        }
        out[i] = static_cast<std::uint8_t>((high << 4) | low);
    }
    return true;
}

Fingerprinter::Fingerprinter(std::span<const RelocSite> sorted_sites)
    : sites_(sorted_sites)
{
}

bool Fingerprinter::compute(std::span<const std::uint8_t> bytes, std::uint32_t rva, Fingerprint& out)
{
    const std::uint64_t begin = rva;
    const std::uint64_t end = begin + bytes.size();

    // Un punto puede empezar antes del rango y solaparlo; ninguno mide más de 8 bytes.
    constexpr std::uint64_t max_width = 8;
    const std::uint64_t search_from = begin >= max_width ? begin - max_width : 0;
    auto first = std::lower_bound(sites_.begin(), sites_.end(), search_from,
        [](const RelocSite& site, std::uint64_t value) { return site.rva < value; });

    std::span<const std::uint8_t> input = bytes;
    bool copied = false;
    for (auto it = first; it != sites_.end() && it->rva < end; ++it) {
        const std::uint64_t site_begin = it->rva;
        const std::uint64_t site_end = site_begin + it->width;
        const std::uint64_t from = std::max(site_begin, begin);
        const std::uint64_t to = std::min(site_end, end);
        if (from >= to) {
            continue;
        }
        if (!copied) {
            scratch_.assign(bytes.begin(), bytes.end());
            copied = true;
        }
        std::memset(scratch_.data() + (from - begin), 0, static_cast<std::size_t>(to - from));
    }
    if (copied) {
        input = scratch_;
    }

    Digest256 full{};
    if (!sha_.digest(input, full)) {
        return false;
    }
    std::copy_n(full.begin(), out.size(), out.begin());
    return true;
}

} // namespace lt::titledb
