#pragma once

#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <vector>

#include "lt/titledb/function_table.h"
#include "lt/titledb/hash.h"
#include "lt/titledb/pe.h"

namespace lt::titledb {

inline constexpr std::uint32_t database_version = 0;
inline constexpr char database_file_name[] = "title.ltdb";

// La base de funciones de una compilación concreta del ejecutable. Depende de la versión
// del juego, así que vive en la carpeta local y nunca en el repositorio.
struct TitleDb {
    Digest256 build_hash{};
    std::uint64_t image_base = 0;
    std::uint32_t image_size = 0;
    std::uint32_t entry_rva = 0;

    std::vector<FunctionRow> functions; // ordenadas por rva, sin inicios repetidos
    std::vector<PeImport> imports;
    std::vector<PeExport> exports;
    // Reubicaciones que tocan alguna fila: bastan para recalcular huellas sobre la imagen
    // cargada sin tener el fichero delante.
    std::vector<RelocSite> code_relocs;

    std::string build_id() const; // SHA-256 del fichero, 64 dígitos
    std::string short_id() const; // sus 16 primeros dígitos; nombra la carpeta local

    const FunctionRow* find_start(std::uint32_t rva) const;
    const FunctionRow* find_containing(std::uint32_t rva) const;

    std::uint64_t total_bytes() const;
    std::size_t fragment_count() const;
};

// Analiza un ejecutable ya leído: tabla de funciones, huellas e identidad.
bool scan_image(const PeImage& image, TitleDb& db, FunctionTableStats& stats, std::string& error);
bool scan_file_bytes(std::span<const std::uint8_t> file, TitleDb& db, FunctionTableStats& stats, std::string& error);

// Huella de una fila calculada sobre un módulo cargado en `module_base`, para comparar
// con la guardada antes de tocar nada. El llamador garantiza que la memoria es legible.
bool fingerprint_in_memory(Fingerprinter& fingerprinter, const FunctionRow& row, const void* module_base,
    Fingerprint& out);

// Fichero de base, versión 0. Un único fichero binario little-endian:
//   cabecera fija (128 bytes): magia, versión, tamaño total, resumen del contenido,
//   resumen del ejecutable, base preferida, tamaño de imagen, punto de entrada y cuentas;
//   filas de función (32 bytes), importaciones (16), exportaciones (16),
//   reubicaciones de código (8) y una tabla de cadenas terminadas en cero.
bool serialize_db(const TitleDb& db, std::vector<std::uint8_t>& out, std::string& error);
bool parse_db(std::span<const std::uint8_t> data, TitleDb& db, std::string& error);
bool validate_db(std::span<const std::uint8_t> data, std::string& error);

bool save_db(const std::filesystem::path& path, const TitleDb& db, std::string& error);
bool load_db(const std::filesystem::path& path, TitleDb& db, std::string& error);

} // namespace lt::titledb
