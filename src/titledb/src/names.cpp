#include "lt/titledb/names.h"

#include <algorithm>
#include <system_error>

#include "bytes.h"
#include "lt/titledb/files.h"

namespace lt::titledb {

namespace {

using detail::hex;

constexpr std::size_t max_name_length = 200;
constexpr std::size_t max_note_length = 1000;

bool is_letter(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

bool is_digit(char c)
{
    return c >= '0' && c <= '9';
}

bool is_hex_digit(char c)
{
    return is_digit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

std::string_view trim(std::string_view text)
{
    auto is_space = [](char c) { return c == ' ' || c == '\t' || c == '\r'; };
    while (!text.empty() && is_space(text.front())) {
        text.remove_prefix(1);
    }
    while (!text.empty() && is_space(text.back())) {
        text.remove_suffix(1);
    }
    return text;
}

std::vector<std::string_view> split(std::string_view line, char separator)
{
    std::vector<std::string_view> fields;
    for (;;) {
        const std::size_t at = line.find(separator);
        if (at == std::string_view::npos) {
            fields.push_back(line);
            return fields;
        }
        fields.push_back(line.substr(0, at));
        line.remove_prefix(at + 1);
    }
}

std::vector<std::string_view> split_spaces(std::string_view line)
{
    std::vector<std::string_view> fields;
    for (;;) {
        line = trim(line);
        if (line.empty()) {
            return fields;
        }
        const std::size_t at = line.find(' ');
        fields.push_back(line.substr(0, at));
        if (at == std::string_view::npos) {
            return fields;
        }
        line.remove_prefix(at);
    }
}

// Recorre las líneas de `text` sin el salto final; acepta "\n" y "\r\n".
template <class Visit>
void for_each_line(std::string_view text, Visit visit)
{
    // Marca de orden de bytes de UTF-8: algunos editores la añaden sin avisar.
    if (text.size() >= 3 && text.substr(0, 3) == "\xEF\xBB\xBF") {
        text.remove_prefix(3);
    }
    std::size_t number = 0;
    while (!text.empty()) {
        const std::size_t at = text.find('\n');
        std::string_view line = text.substr(0, at);
        text.remove_prefix(at == std::string_view::npos ? text.size() : at + 1);
        if (!line.empty() && line.back() == '\r') {
            line.remove_suffix(1);
        }
        visit(++number, line);
    }
}

bool note_is_clean(std::string_view note)
{
    if (note.size() > max_note_length) {
        return false;
    }
    return std::none_of(note.begin(), note.end(),
        [](char c) { return static_cast<unsigned char>(c) < 0x20 || c == 0x7F; });
}

std::string rva_text(std::uint32_t rva)
{
    return hex(rva, 8);
}

} // namespace

std::string_view evidence_text(Evidence evidence)
{
    switch (evidence) {
    case Evidence::read:
        return "leido";
    case Evidence::measured:
        return "medido";
    case Evidence::deduced:
        break;
    }
    return "deducido";
}

bool parse_evidence(std::string_view text, Evidence& out)
{
    // Con y sin tilde: el fichero lo escribe una persona.
    if (text == "leido" || text == "le\xC3\xAD" "do") {
        out = Evidence::read;
        return true;
    }
    if (text == "medido") {
        out = Evidence::measured;
        return true;
    }
    if (text == "deducido") {
        out = Evidence::deduced;
        return true;
    }
    return false;
}

bool parse_hex_u64(std::string_view text, std::uint64_t& out)
{
    if (text.size() >= 2 && text[0] == '0' && (text[1] == 'x' || text[1] == 'X')) {
        text.remove_prefix(2);
    }
    if (text.empty() || text.size() > 16) {
        return false;
    }
    std::uint64_t value = 0;
    for (const char c : text) {
        if (!is_hex_digit(c)) {
            return false;
        }
        const unsigned digit = is_digit(c) ? static_cast<unsigned>(c - '0')
                                           : static_cast<unsigned>((c | 0x20) - 'a') + 10;
        value = (value << 4) | digit;
    }
    out = value;
    return true;
}

bool is_valid_name(std::string_view name)
{
    if (name.empty() || name.size() > max_name_length || is_digit(name.front())) {
        return false;
    }
    for (const char c : name) {
        const bool allowed = is_letter(c) || is_digit(c) || c == '_' || c == ':' || c == '.' || c == '$' || c == '@'
            || c == '~' || c == '<' || c == '>';
        if (!allowed) {
            return false;
        }
    }
    // Reservado para las funciones sin nombre.
    if (name.size() == 11 && name.substr(0, 3) == "fn_"
        && std::all_of(name.begin() + 3, name.end(), [](char c) { return is_hex_digit(c); })) {
        return false;
    }
    return true;
}

const NameEntry* NameTable::find_rva(std::uint32_t rva) const
{
    const auto it = std::lower_bound(entries_.begin(), entries_.end(), rva,
        [](const NameEntry& entry, std::uint32_t value) { return entry.rva < value; });
    return it != entries_.end() && it->rva == rva ? &*it : nullptr;
}

const NameEntry* NameTable::find_name(std::string_view name) const
{
    const auto found = by_name_.find(name);
    return found != by_name_.end() ? find_rva(found->second) : nullptr;
}

bool NameTable::add(NameEntry entry, bool replace, std::string& error)
{
    if (!is_valid_name(entry.name)) {
        error = "el nombre '" + entry.name + "' no es válido";
        return false;
    }
    if (!note_is_clean(entry.note)) {
        error = "la nota de '" + entry.name + "' es demasiado larga o tiene caracteres de control";
        return false;
    }
    if (const auto owner = by_name_.find(entry.name); owner != by_name_.end() && owner->second != entry.rva) {
        error = "el nombre '" + entry.name + "' ya pertenece a " + rva_text(owner->second);
        return false;
    }

    const auto it = std::lower_bound(entries_.begin(), entries_.end(), entry.rva,
        [](const NameEntry& existing, std::uint32_t value) { return existing.rva < value; });
    if (it != entries_.end() && it->rva == entry.rva) {
        if (it->name != entry.name) {
            if (!replace) {
                error = rva_text(entry.rva) + " ya se llama '" + it->name + "'";
                return false;
            }
            by_name_.erase(it->name);
            by_name_.emplace(entry.name, entry.rva);
        }
        *it = std::move(entry);
        return true;
    }
    by_name_.emplace(entry.name, entry.rva);
    entries_.insert(it, std::move(entry));
    return true;
}

bool NameTable::remove(std::uint32_t rva)
{
    const auto it = std::lower_bound(entries_.begin(), entries_.end(), rva,
        [](const NameEntry& entry, std::uint32_t value) { return entry.rva < value; });
    if (it == entries_.end() || it->rva != rva) {
        return false;
    }
    by_name_.erase(it->name);
    entries_.erase(it);
    return true;
}

void NameTable::clear()
{
    entries_.clear();
    by_name_.clear();
}

bool parse_names(std::string_view text, NameTable& table, std::vector<NameIssue>& issues)
{
    table.clear();
    const std::size_t issues_before = issues.size();
    for_each_line(text, [&](std::size_t number, std::string_view line) {
        if (trim(line).empty() || trim(line).front() == '#') {
            return;
        }
        const std::vector<std::string_view> fields = split(line, '\t');
        if (fields.size() < 4 || fields.size() > 5) {
            issues.push_back({number, "se esperaban cinco columnas separadas por tabuladores"});
            return;
        }
        NameEntry entry;
        std::uint64_t rva = 0;
        if (!parse_hex_u64(trim(fields[0]), rva) || rva > 0xFFFFFFFFull) {
            issues.push_back({number, "la dirección '" + std::string(trim(fields[0])) + "' no es hexadecimal de 32 bits"});
            return;
        }
        entry.rva = static_cast<std::uint32_t>(rva);
        entry.name = std::string(trim(fields[1]));
        if (!parse_evidence(trim(fields[2]), entry.evidence)) {
            issues.push_back({number, "evidencia desconocida '" + std::string(trim(fields[2]))
                + "': use leido, medido o deducido"});
            return;
        }
        const std::string_view fingerprint = trim(fields[3]);
        if (fingerprint != "-") {
            if (!from_hex(fingerprint, entry.fingerprint)) {
                issues.push_back({number, "la huella debe tener 32 dígitos hexadecimales, o ser '-'"});
                return;
            }
            entry.has_fingerprint = true;
        }
        if (fields.size() == 5) {
            entry.note = std::string(trim(fields[4]));
        }
        std::string error;
        if (!table.add(std::move(entry), false, error)) {
            issues.push_back({number, std::move(error)});
        }
    });
    return issues.size() == issues_before;
}

std::string serialize_names(const NameTable& table, std::string_view build_short_id)
{
    std::string text;
    text += "# Lowtide VI - nombres de funciones, formato 0\n";
    text += "# compilacion ";
    text += build_short_id;
    text += "\n";
    text += "# Este fichero es local: contiene direcciones de una copia concreta del ejecutable.\n";
    text += "# rva\tnombre\tevidencia\thuella\tnota\n";
    for (const NameEntry& entry : table.entries()) {
        text += rva_text(entry.rva);
        text += '\t';
        text += entry.name;
        text += '\t';
        text += evidence_text(entry.evidence);
        text += '\t';
        text += entry.has_fingerprint ? to_hex(entry.fingerprint) : std::string("-");
        text += '\t';
        text += entry.note;
        text += '\n';
    }
    return text;
}

bool load_names(const std::filesystem::path& path, NameTable& table, std::string& error)
{
    table.clear();
    std::error_code code;
    if (!std::filesystem::exists(path, code)) {
        return true;
    }
    std::vector<std::uint8_t> bytes;
    if (!read_file(path, bytes, error)) {
        return false;
    }
    std::vector<NameIssue> issues;
    const std::string_view text(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    if (!parse_names(text, table, issues)) {
        error = "'" + path_text(path) + "', línea " + std::to_string(issues.front().line) + ": " + issues.front().message;
        if (issues.size() > 1) {
            error += " (y " + std::to_string(issues.size() - 1) + " más)";
        }
        table.clear();
        return false;
    }
    return true;
}

bool save_names(const std::filesystem::path& path, const NameTable& table, std::string_view build_short_id,
    std::string& error)
{
    const std::string text = serialize_names(table, build_short_id);
    return write_file(path, std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(text.data()), text.size()),
        error);
}

bool address_to_rva(const TitleDb& db, std::uint64_t address, std::uint32_t& rva)
{
    if (address >= db.image_base && address - db.image_base < db.image_size) {
        rva = static_cast<std::uint32_t>(address - db.image_base);
        return true;
    }
    if (address < db.image_size) {
        rva = static_cast<std::uint32_t>(address);
        return true;
    }
    return false;
}

bool import_names(const TitleDb& db, std::string_view text, NameTable& table, const ImportOptions& options,
    ImportReport& report)
{
    const std::size_t issues_before = report.issues.size();
    for_each_line(text, [&](std::size_t number, std::string_view line) {
        if (trim(line).empty() || trim(line).front() == '#') {
            return;
        }
        std::vector<std::string_view> fields;
        if (line.find('\t') != std::string_view::npos) {
            fields = split(line, '\t');
            for (std::string_view& field : fields) {
                field = trim(field);
            }
            // Tabuladores de sobra al final de la línea.
            while (fields.size() > 2 && fields.back().empty()) {
                fields.pop_back();
            }
            if (fields.size() > 4) {
                report.issues.push_back({number, "sobran columnas: dirección, nombre, evidencia y nota"});
                return;
            }
        } else {
            fields = split_spaces(line);
            if (fields.size() > 3) {
                report.issues.push_back({number, "sobran columnas: para añadir una nota separe con tabuladores"});
                return;
            }
        }
        if (fields.size() < 2 || fields[0].empty() || fields[1].empty()) {
            report.issues.push_back({number, "se esperaba al menos una dirección y un nombre"});
            return;
        }

        std::uint64_t address = 0;
        if (!parse_hex_u64(fields[0], address)) {
            report.issues.push_back({number, "la dirección '" + std::string(fields[0]) + "' no es hexadecimal"});
            return;
        }
        NameEntry entry;
        if (!address_to_rva(db, address, entry.rva)) {
            report.issues.push_back({number, "la dirección " + hex(address) + " cae fuera de la imagen"});
            return;
        }
        entry.name = std::string(fields[1]);
        if (!is_valid_name(entry.name)) {
            report.issues.push_back({number, "el nombre '" + entry.name + "' no es válido"});
            return;
        }
        if (fields.size() >= 3 && !fields[2].empty() && !parse_evidence(fields[2], entry.evidence)) {
            report.issues.push_back({number, "evidencia desconocida '" + std::string(fields[2])
                + "': use leido, medido o deducido"});
            return;
        }
        if (fields.size() == 4) {
            entry.note = std::string(fields[3]);
        }

        const FunctionRow* row = db.find_start(entry.rva);
        if (row == nullptr) {
            std::string message = rva_text(entry.rva) + " no es el inicio de ninguna función";
            if (const FunctionRow* container = db.find_containing(entry.rva)) {
                message += "; cae dentro de la que empieza en " + rva_text(container->rva);
            }
            report.issues.push_back({number, std::move(message)});
            return;
        }
        if (row->is_fragment()) {
            report.issues.push_back({number, rva_text(entry.rva) + " es un fragmento de la función " + rva_text(row->parent)
                + "; el nombre va en esa"});
            return;
        }
        // Una fila sin bytes que resumir no tiene huella que sellar.
        if (row->size != 0 && (row->flags & (fn_not_executable | fn_bad_range)) == 0) {
            entry.has_fingerprint = true;
            entry.fingerprint = row->fingerprint;
        }

        const NameEntry* existing = table.find_rva(entry.rva);
        const bool same = existing != nullptr && *existing == entry;
        const bool known = existing != nullptr;
        std::string error;
        if (!table.add(std::move(entry), options.replace, error)) {
            report.issues.push_back({number, std::move(error)});
            return;
        }
        if (same) {
            ++report.unchanged;
        } else if (known) {
            ++report.updated;
        } else {
            ++report.added;
        }
    });
    return report.issues.size() == issues_before;
}

std::vector<NameCheck> check_names(const TitleDb& db, const NameTable& table)
{
    std::vector<NameCheck> result;
    result.reserve(table.size());
    for (const NameEntry& entry : table.entries()) {
        NameCheck check;
        check.entry = &entry;
        const FunctionRow* row = db.find_start(entry.rva);
        if (row == nullptr || row->is_fragment()) {
            check.status = NameStatus::not_a_function;
        } else if (!entry.has_fingerprint) {
            check.status = NameStatus::no_fingerprint;
        } else if (entry.fingerprint != row->fingerprint) {
            check.status = NameStatus::fingerprint_mismatch;
        }
        result.push_back(check);
    }
    return result;
}

} // namespace lt::titledb
