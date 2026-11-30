#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "lt/titledb/hash.h"

namespace lt::titledb {

struct PeHeaders {
    std::uint64_t image_base = 0;
    std::uint32_t image_size = 0;
    std::uint32_t entry_rva = 0;
    std::uint32_t headers_size = 0;
    std::uint32_t section_alignment = 0;
    std::uint32_t file_alignment = 0;
    std::uint32_t timestamp = 0;
    std::uint32_t checksum = 0;
    std::uint16_t characteristics = 0;
    std::uint16_t subsystem = 0;
    std::uint16_t dll_characteristics = 0;
};

struct PeSection {
    std::string name;
    std::uint32_t rva = 0;
    std::uint32_t virtual_size = 0;
    std::uint32_t raw_offset = 0;
    std::uint32_t raw_size = 0;
    std::uint32_t characteristics = 0;
    // Extensión en memoria y parte de ella que sale del fichero; el resto son ceros.
    std::uint32_t mapped_size = 0;
    std::uint32_t backed_size = 0;

    bool executable() const;
};

struct PeDataDirectory {
    std::uint32_t rva = 0;
    std::uint32_t size = 0;
};

struct PeImport {
    std::string dll;
    std::string name;           // vacío si se importa por ordinal
    std::uint32_t slot_rva = 0; // la casilla de 8 bytes que rellena el cargador
    std::uint16_t ordinal = 0;  // ordinal, o la pista del enlazador si hay nombre
    bool by_ordinal = false;
    bool delay_load = false;

    friend bool operator==(const PeImport&, const PeImport&) = default;
};

struct PeExport {
    std::string name;      // vacío si solo tiene ordinal
    std::string forwarder; // no vacío si reenvía a otra biblioteca
    std::uint32_t rva = 0;
    std::uint32_t ordinal = 0;

    friend bool operator==(const PeExport&, const PeExport&) = default;
};

struct PeTls {
    bool present = false;
    std::uint32_t template_rva = 0;
    std::uint32_t template_size = 0;
    std::uint32_t zero_fill = 0;
    std::uint32_t alignment = 0; // en bytes; 0 si el fichero no lo indica
    std::uint32_t index_rva = 0;
    std::uint32_t callbacks_rva = 0;
    std::vector<std::uint32_t> callbacks;
};

struct PeRuntimeFunction {
    std::uint32_t begin = 0;
    std::uint32_t end = 0;
    std::uint32_t unwind = 0;
};

// Lector de solo lectura para PE32+ de AMD64. El fichero no es de fiar: cada
// desplazamiento y tamaño se comprueba y un fichero incoherente da un error, nunca una
// lectura fuera de los bytes recibidos.
//
// No copia el fichero: `file` debe seguir vivo mientras se use el objeto.
class PeImage {
public:
    static constexpr std::size_t directory_count = 16;

    static bool parse(std::span<const std::uint8_t> file, PeImage& out, std::string& error);

    PeHeaders headers;
    std::vector<PeSection> sections;
    std::array<PeDataDirectory, directory_count> directories{};
    std::vector<PeImport> imports; // normales y de carga diferida
    std::vector<PeExport> exports;
    std::string export_name;
    PeTls tls;
    std::vector<RelocSite> relocations;               // ordenadas por rva
    std::vector<PeRuntimeFunction> runtime_functions; // en el orden del fichero

    std::span<const std::uint8_t> file() const { return file_; }

    const PeSection* section_containing(std::uint32_t rva) const;

    // Lee como lo vería el proceso: lo que no sale del fichero son ceros. Falla si el
    // rango se sale de la imagen.
    bool read(std::uint32_t rva, std::span<std::uint8_t> out) const;

    // Bytes contiguos que salen del fichero a partir de `rva`; vacío si no hay ninguno.
    std::span<const std::uint8_t> backed(std::uint32_t rva) const;

    // Cierto si [rva, rva + size) cae entero en la parte con bytes de una sección ejecutable.
    bool in_backed_executable(std::uint32_t rva, std::uint32_t size) const;

    bool va_to_rva(std::uint64_t va, std::uint32_t& rva) const;
    bool read_string(std::uint32_t rva, std::string& out) const;

private:
    bool parse_headers(std::string& error);
    bool parse_exports(std::string& error);
    bool parse_imports(std::string& error);
    bool parse_delay_imports(std::string& error);
    bool parse_thunks(const std::string& dll, std::uint32_t lookup_rva, std::uint32_t slots_rva, bool delay_load,
        std::string& error);
    bool parse_exceptions(std::string& error);
    bool parse_relocations(std::string& error);
    bool parse_tls(std::string& error);

    std::span<const std::uint8_t> file_;
    std::uint32_t backed_headers_ = 0;
};

} // namespace lt::titledb
