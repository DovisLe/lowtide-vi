#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace lt::titledb {

using Digest256 = std::array<std::uint8_t, 32>;
using Fingerprint = std::array<std::uint8_t, 16>;

// SHA-256 sobre la API BCrypt de Windows. El objeto se reutiliza entre cálculos porque
// una base tiene cientos de miles de funciones.
class Sha256 {
public:
    Sha256();
    ~Sha256();
    Sha256(const Sha256&) = delete;
    Sha256& operator=(const Sha256&) = delete;

    bool ok() const { return hash_ != nullptr; }
    bool update(std::span<const std::uint8_t> data);
    bool finish(Digest256& out);
    bool digest(std::span<const std::uint8_t> data, Digest256& out);

private:
    void* algorithm_ = nullptr;
    void* hash_ = nullptr;
};

std::string to_hex(std::span<const std::uint8_t> bytes);
bool from_hex(std::string_view text, std::span<std::uint8_t> out);

// Un punto que el cargador reescribe al mover la imagen: `width` bytes a partir de `rva`.
struct RelocSite {
    std::uint32_t rva = 0;
    std::uint16_t width = 0;
    std::uint16_t type = 0;

    friend bool operator==(const RelocSite&, const RelocSite&) = default;
};

// Huella de un rango de la imagen: SHA-256 truncado a 16 bytes con los bytes reubicables
// puestos a cero. Así sale lo mismo del fichero en disco que de la imagen cargada en
// cualquier dirección.
class Fingerprinter {
public:
    // `sorted_sites` debe estar ordenado por rva y seguir vivo mientras se use el objeto.
    explicit Fingerprinter(std::span<const RelocSite> sorted_sites);

    bool ok() const { return sha_.ok(); }

    // `bytes` es el contenido de [rva, rva + bytes.size()), venga del fichero o de la
    // memoria de un módulo cargado (base + rva).
    bool compute(std::span<const std::uint8_t> bytes, std::uint32_t rva, Fingerprint& out);

private:
    Sha256 sha_;
    std::span<const RelocSite> sites_;
    std::vector<std::uint8_t> scratch_;
};

} // namespace lt::titledb
