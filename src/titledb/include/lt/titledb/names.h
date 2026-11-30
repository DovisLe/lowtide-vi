#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "lt/titledb/database.h"
#include "lt/titledb/hash.h"

namespace lt::titledb {

inline constexpr char names_file_name[] = "names.tsv";

// Cómo se sabe que una función es lo que su nombre dice.
enum class Evidence : std::uint8_t {
    read,     // "leido": visto en el código
    measured, // "medido": comprobado en ejecución
    deduced   // "deducido": hipótesis sin comprobar
};

std::string_view evidence_text(Evidence evidence);
bool parse_evidence(std::string_view text, Evidence& out);

struct NameEntry {
    std::uint32_t rva = 0;
    std::string name;
    Evidence evidence = Evidence::deduced;
    // Huella de la función cuando se le puso el nombre. Si la base deja de coincidir,
    // el nombre apunta a otro código y hay que revisarlo.
    bool has_fingerprint = false;
    Fingerprint fingerprint{};
    std::string note;

    friend bool operator==(const NameEntry&, const NameEntry&) = default;
};

struct NameIssue {
    std::size_t line = 0; // 1 es la primera; 0 si no viene de una línea
    std::string message;
};

// Letras ASCII, dígitos y "_ : . $ @ ~ < >", sin empezar por dígito, hasta 200 caracteres.
// Los nombres "fn_" seguidos de ocho dígitos hexadecimales quedan reservados: son los
// que reciben las funciones sin nombre.
bool is_valid_name(std::string_view name);

// Nombres de funciones de una compilación. Cada dirección tiene un nombre y cada nombre,
// una dirección.
class NameTable {
public:
    const std::vector<NameEntry>& entries() const { return entries_; } // ordenadas por rva
    std::size_t size() const { return entries_.size(); }
    bool empty() const { return entries_.empty(); }

    const NameEntry* find_rva(std::uint32_t rva) const;
    const NameEntry* find_name(std::string_view name) const;

    // Añade la entrada. Si la dirección ya tiene otro nombre solo la sustituye con
    // `replace`; un nombre que ya pertenece a otra dirección se rechaza siempre.
    bool add(NameEntry entry, bool replace, std::string& error);
    bool remove(std::uint32_t rva);
    void clear();

private:
    std::vector<NameEntry> entries_;
    std::map<std::string, std::uint32_t, std::less<>> by_name_;
};

// Fichero de nombres de la carpeta local. Texto UTF-8, una función por línea y cinco
// columnas separadas por tabuladores:
//
//   rva (hexadecimal)   nombre   evidencia   huella (32 dígitos, o "-")   nota
//
// Las líneas vacías y las que empiezan por '#' se ignoran. Estricto: devuelve false si
// alguna línea no se entiende, y `issues` dice cuáles.
bool parse_names(std::string_view text, NameTable& table, std::vector<NameIssue>& issues);
std::string serialize_names(const NameTable& table, std::string_view build_short_id);

// Un fichero que no existe es una tabla vacía, no un error.
bool load_names(const std::filesystem::path& path, NameTable& table, std::string& error);
bool save_names(const std::filesystem::path& path, const NameTable& table, std::string_view build_short_id,
    std::string& error);

struct ImportOptions {
    bool replace = false; // permite cambiar el nombre de una dirección que ya tiene uno
};

struct ImportReport {
    std::size_t added = 0;
    std::size_t updated = 0;
    std::size_t unchanged = 0;
    std::vector<NameIssue> issues;
};

// Incorpora a `table` una lista escrita a mano o exportada de otra herramienta:
//
//   dirección   nombre   [evidencia]   [nota]
//
// separadas por tabuladores (o por espacios si la línea no tiene ningún tabulador, en
// cuyo caso no hay nota). La dirección es hexadecimal y puede ser absoluta respecto a la
// base preferida o relativa a la imagen. Sin evidencia se asume "deducido". Cada
// dirección debe ser el inicio de una función de la base; se le sella la huella actual.
//
// Las líneas con problemas no se incorporan y quedan en `report.issues`. Devuelve true
// si no hubo ninguna.
bool import_names(const TitleDb& db, std::string_view text, NameTable& table, const ImportOptions& options,
    ImportReport& report);

enum class NameStatus : std::uint8_t {
    ok,
    no_fingerprint,       // la entrada no tiene huella con la que comparar
    not_a_function,       // la dirección ya no es el inicio de una función
    fingerprint_mismatch, // la función ha cambiado desde que se nombró
};

struct NameCheck {
    const NameEntry* entry = nullptr;
    NameStatus status = NameStatus::ok;
};

// Una fila por entrada de `table`, en su mismo orden.
std::vector<NameCheck> check_names(const TitleDb& db, const NameTable& table);

// Acepta una dirección absoluta (respecto a la base preferida) o relativa a la imagen.
bool address_to_rva(const TitleDb& db, std::uint64_t address, std::uint32_t& rva);

// Hexadecimal con o sin "0x". Falla con texto vacío, dígitos ajenos o desbordamiento.
bool parse_hex_u64(std::string_view text, std::uint64_t& out);

} // namespace lt::titledb
