#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include "lt/titledb/pe.h"

namespace lt::loader {

// Quién responde a una importación del juego.
enum class ImportClass : std::uint8_t {
    own,     // la capa: código de Lowtide VI
    windows, // la biblioteca del mismo nombre de este Windows
    title,   // una biblioteca que viene con el juego, cargada igual que él
    denied,  // nadie: llamarla es un error que queda anotado con su llamador
};

const char* class_name(ImportClass cls);
bool parse_class(std::string_view text, ImportClass& out);

struct ImportRule {
    std::string library; // nombre de biblioteca en minúsculas; admite '*'
    std::string symbol;  // nombre exacto, "#ordinal", o vacío para todas
    ImportClass cls = ImportClass::denied;
};

// Nombre con el que se identifica una importación: el suyo, o "#ordinal".
std::string import_symbol(const titledb::PeImport& import);

// Tabla declarativa de importaciones. Se deniega por defecto: una importación solo va a
// Windows si una regla lo dice. Las reglas que trae el repositorio hablan de familias de
// bibliotecas de Windows; las que dependen de un juego concreto viven en su carpeta
// local.
class ImportPolicy {
public:
    // Bibliotecas de C y de Windows a Windows; red denegada; lo demás sin regla.
    static ImportPolicy defaults();

    // Las reglas añadidas después mandan sobre las anteriores.
    void add(ImportRule rule);

    // Fichero de texto, una regla por línea: biblioteca, símbolo ("*" para todas) y
    // clase, separados por tabuladores. Las líneas vacías y las que empiezan por '#' se
    // saltan. Que el fichero no exista no es un error.
    bool load_file(const std::filesystem::path& path, std::string& error);

    // Devuelve false si ninguna regla habla de esa importación.
    bool classify(std::string_view library, std::string_view symbol, ImportClass& out) const;

    std::size_t size() const { return rules_.size(); }

private:
    std::vector<ImportRule> rules_;
};

inline constexpr char import_rules_file_name[] = "imports.tsv";

} // namespace lt::loader
