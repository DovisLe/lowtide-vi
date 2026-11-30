#include "lt/titledb/database.h"

#include <algorithm>
#include <cstring>
#include <limits>
#include <unordered_map>

#include "bytes.h"
#include "lt/titledb/files.h"

namespace lt::titledb {

namespace {

using detail::append_le;
using detail::peek_le;

constexpr char magic[4] = {'L', 'T', 'D', 'B'};
constexpr std::size_t header_size = 128;
constexpr std::size_t content_hash_offset = 24;
constexpr std::size_t function_record = 32;
constexpr std::size_t import_record = 16;
constexpr std::size_t export_record = 16;
constexpr std::size_t reloc_record = 8;
constexpr std::uint32_t no_string = std::numeric_limits<std::uint32_t>::max();

constexpr std::uint16_t import_delay_load = 1;
constexpr std::uint16_t import_by_ordinal = 2;

bool fail(std::string& error, std::string message)
{
    error = std::move(message);
    return false;
}

class StringTable {
public:
    std::uint32_t add(const std::string& text)
    {
        if (text.empty()) {
            return no_string;
        }
        const auto found = offsets_.find(text);
        if (found != offsets_.end()) {
            return found->second;
        }
        const std::uint32_t offset = static_cast<std::uint32_t>(bytes_.size());
        bytes_.insert(bytes_.end(), text.begin(), text.end());
        bytes_.push_back(0);
        offsets_.emplace(text, offset);
        return offset;
    }

    const std::vector<std::uint8_t>& bytes() const { return bytes_; }

private:
    std::vector<std::uint8_t> bytes_;
    std::unordered_map<std::string, std::uint32_t> offsets_;
};

// El resumen del contenido cubre el fichero entero con su propio campo a cero.
bool content_hash(std::span<const std::uint8_t> data, Digest256& out)
{
    Sha256 sha;
    const Digest256 zeros{};
    return sha.ok() && sha.update(data.first(content_hash_offset)) && sha.update(zeros)
        && sha.update(data.subspan(content_hash_offset + zeros.size())) && sha.finish(out);
}

bool read_string(std::span<const std::uint8_t> strings, std::uint32_t offset, std::string& out)
{
    out.clear();
    if (offset == no_string) {
        return true;
    }
    if (offset >= strings.size()) {
        return false;
    }
    // La validación ya ha comprobado que la tabla acaba en cero.
    out.assign(reinterpret_cast<const char*>(strings.data() + offset));
    return true;
}

void collect_sites(std::span<const RelocSite> sorted, const FunctionRow& row, std::vector<RelocSite>& out)
{
    const std::uint64_t begin = row.rva;
    const std::uint64_t end = begin + row.size;
    const std::uint64_t from = begin >= 8 ? begin - 8 : 0;
    auto it = std::lower_bound(sorted.begin(), sorted.end(), from,
        [](const RelocSite& site, std::uint64_t value) { return site.rva < value; });
    for (; it != sorted.end() && it->rva < end; ++it) {
        if (std::uint64_t{it->rva} + it->width > begin) {
            out.push_back(*it);
        }
    }
}

} // namespace

std::string TitleDb::build_id() const
{
    return to_hex(build_hash);
}

std::string TitleDb::short_id() const
{
    return build_id().substr(0, 16);
}

const FunctionRow* TitleDb::find_start(std::uint32_t rva) const
{
    const auto it = std::lower_bound(functions.begin(), functions.end(), rva,
        [](const FunctionRow& row, std::uint32_t value) { return row.rva < value; });
    return it != functions.end() && it->rva == rva ? &*it : nullptr;
}

const FunctionRow* TitleDb::find_containing(std::uint32_t rva) const
{
    auto it = std::upper_bound(functions.begin(), functions.end(), rva,
        [](std::uint32_t value, const FunctionRow& row) { return value < row.rva; });
    // Sin solapamientos basta mirar la fila anterior; con ellos puede contenerla una
    // algo más atrás, así que se retrocede un poco más.
    for (int steps = 0; it != functions.begin() && steps < 16; ++steps) {
        --it;
        if (rva - it->rva < it->size) {
            return &*it;
        }
    }
    return nullptr;
}

std::uint64_t TitleDb::total_bytes() const
{
    std::uint64_t total = 0;
    for (const FunctionRow& row : functions) {
        total += row.size;
    }
    return total;
}

std::size_t TitleDb::fragment_count() const
{
    return static_cast<std::size_t>(
        std::count_if(functions.begin(), functions.end(), [](const FunctionRow& row) { return row.is_fragment(); }));
}

bool scan_image(const PeImage& image, TitleDb& db, FunctionTableStats& stats, std::string& error)
{
    db = TitleDb{};
    Sha256 sha;
    if (!sha.ok() || !sha.digest(image.file(), db.build_hash)) {
        return fail(error, "no se puede calcular SHA-256 con BCrypt");
    }
    db.image_base = image.headers.image_base;
    db.image_size = image.headers.image_size;
    db.entry_rva = image.headers.entry_rva;
    db.imports = image.imports;
    db.exports = image.exports;

    build_function_table(image, db.functions, stats);

    Fingerprinter fingerprinter(image.relocations);
    if (!fingerprinter.ok()) {
        return fail(error, "no se puede calcular SHA-256 con BCrypt");
    }
    // Filas solapadas a propósito harían resumir el mismo código una y otra vez.
    std::uint64_t budget = std::uint64_t{16} * image.file().size() + (std::uint64_t{1} << 20);
    for (FunctionRow& row : db.functions) {
        if (row.size == 0 || (row.flags & (fn_not_executable | fn_bad_range)) != 0) {
            continue;
        }
        if (row.size > budget) {
            return fail(error, "la tabla de funciones cubre muchas veces el tamaño del fichero; no parece legítima");
        }
        budget -= row.size;
        const std::span<const std::uint8_t> bytes = image.backed(row.rva).first(row.size);
        if (!fingerprinter.compute(bytes, row.rva, row.fingerprint)) {
            return fail(error, "no se puede calcular SHA-256 con BCrypt");
        }
        collect_sites(image.relocations, row, db.code_relocs);
    }

    auto by_rva = [](const RelocSite& a, const RelocSite& b) { return a.rva < b.rva; };
    std::stable_sort(db.code_relocs.begin(), db.code_relocs.end(), by_rva);
    db.code_relocs.erase(std::unique(db.code_relocs.begin(), db.code_relocs.end()), db.code_relocs.end());
    return true;
}

bool scan_file_bytes(std::span<const std::uint8_t> file, TitleDb& db, FunctionTableStats& stats, std::string& error)
{
    PeImage image;
    return PeImage::parse(file, image, error) && scan_image(image, db, stats, error);
}

bool fingerprint_in_memory(Fingerprinter& fingerprinter, const FunctionRow& row, const void* module_base,
    Fingerprint& out)
{
    const auto* start = static_cast<const std::uint8_t*>(module_base) + row.rva;
    return fingerprinter.compute(std::span<const std::uint8_t>(start, row.size), row.rva, out);
}

bool serialize_db(const TitleDb& db, std::vector<std::uint8_t>& out, std::string& error)
{
    constexpr std::size_t limit = std::numeric_limits<std::uint32_t>::max();
    if (db.functions.size() > limit || db.imports.size() > limit || db.exports.size() > limit
        || db.code_relocs.size() > limit) {
        return fail(error, "la base tiene demasiadas entradas para el formato");
    }

    StringTable strings;
    std::vector<std::uint8_t> body;
    body.reserve(db.functions.size() * function_record + db.imports.size() * import_record
        + db.exports.size() * export_record + db.code_relocs.size() * reloc_record);

    for (const FunctionRow& row : db.functions) {
        append_le(body, row.rva);
        append_le(body, row.size);
        append_le(body, row.flags);
        append_le(body, row.parent);
        body.insert(body.end(), row.fingerprint.begin(), row.fingerprint.end());
    }
    for (const PeImport& item : db.imports) {
        std::uint16_t flags = 0;
        flags |= item.delay_load ? import_delay_load : std::uint16_t{0};
        flags |= item.by_ordinal ? import_by_ordinal : std::uint16_t{0};
        append_le(body, strings.add(item.dll));
        append_le(body, strings.add(item.name));
        append_le(body, item.slot_rva);
        append_le(body, item.ordinal);
        append_le(body, flags);
    }
    for (const PeExport& item : db.exports) {
        append_le(body, strings.add(item.name));
        append_le(body, strings.add(item.forwarder));
        append_le(body, item.rva);
        append_le(body, item.ordinal);
    }
    for (const RelocSite& site : db.code_relocs) {
        append_le(body, site.rva);
        append_le(body, site.width);
        append_le(body, site.type);
    }
    if (strings.bytes().size() > limit) {
        return fail(error, "la tabla de cadenas de la base es demasiado grande");
    }

    out.clear();
    out.reserve(header_size + body.size() + strings.bytes().size());
    out.insert(out.end(), std::begin(magic), std::end(magic));
    append_le(out, database_version);
    append_le(out, static_cast<std::uint32_t>(header_size));
    append_le(out, std::uint32_t{0});
    append_le(out, static_cast<std::uint64_t>(header_size + body.size() + strings.bytes().size()));
    out.insert(out.end(), Digest256{}.size(), std::uint8_t{0});
    out.insert(out.end(), db.build_hash.begin(), db.build_hash.end());
    append_le(out, db.image_base);
    append_le(out, db.image_size);
    append_le(out, db.entry_rva);
    append_le(out, static_cast<std::uint32_t>(db.functions.size()));
    append_le(out, static_cast<std::uint32_t>(db.imports.size()));
    append_le(out, static_cast<std::uint32_t>(db.exports.size()));
    append_le(out, static_cast<std::uint32_t>(db.code_relocs.size()));
    append_le(out, static_cast<std::uint32_t>(strings.bytes().size()));
    append_le(out, std::uint32_t{0});
    out.insert(out.end(), body.begin(), body.end());
    out.insert(out.end(), strings.bytes().begin(), strings.bytes().end());

    Digest256 hash{};
    if (!content_hash(out, hash)) {
        return fail(error, "no se puede calcular SHA-256 con BCrypt");
    }
    std::copy(hash.begin(), hash.end(), out.begin() + content_hash_offset);
    return true;
}

bool parse_db(std::span<const std::uint8_t> data, TitleDb& db, std::string& error)
{
    db = TitleDb{};
    if (data.size() < header_size) {
        return fail(error, "base truncada: no cabe la cabecera");
    }
    if (std::memcmp(data.data(), magic, sizeof(magic)) != 0) {
        return fail(error, "no es una base de Lowtide: falta la magia");
    }
    const std::uint8_t* head = data.data();
    const std::uint32_t version = peek_le<std::uint32_t>(head + 4);
    if (version != database_version) {
        return fail(error, "versión de base no admitida (" + std::to_string(version) + ")");
    }
    if (peek_le<std::uint32_t>(head + 8) != header_size) {
        return fail(error, "base corrupta: tamaño de cabecera inesperado");
    }
    const std::uint64_t declared_size = peek_le<std::uint64_t>(head + 16);
    if (declared_size != data.size()) {
        return fail(error, "base truncada o con bytes de más: la cabecera declara " + std::to_string(declared_size)
            + " bytes y el fichero mide " + std::to_string(data.size()));
    }

    const std::uint32_t function_count = peek_le<std::uint32_t>(head + 104);
    const std::uint32_t import_count = peek_le<std::uint32_t>(head + 108);
    const std::uint32_t export_count = peek_le<std::uint32_t>(head + 112);
    const std::uint32_t reloc_count = peek_le<std::uint32_t>(head + 116);
    const std::uint32_t string_bytes = peek_le<std::uint32_t>(head + 120);
    const std::uint64_t expected = header_size + std::uint64_t{function_count} * function_record
        + std::uint64_t{import_count} * import_record + std::uint64_t{export_count} * export_record
        + std::uint64_t{reloc_count} * reloc_record + string_bytes;
    if (expected != data.size()) {
        return fail(error, "base corrupta: las cuentas de la cabecera no cuadran con el tamaño del fichero");
    }

    Digest256 computed{};
    if (!content_hash(data, computed)) {
        return fail(error, "no se puede calcular SHA-256 con BCrypt");
    }
    if (std::memcmp(computed.data(), head + content_hash_offset, computed.size()) != 0) {
        return fail(error, "base corrupta: el resumen del contenido no coincide");
    }

    std::copy_n(head + 56, db.build_hash.size(), db.build_hash.begin());
    db.image_base = peek_le<std::uint64_t>(head + 88);
    db.image_size = peek_le<std::uint32_t>(head + 96);
    db.entry_rva = peek_le<std::uint32_t>(head + 100);
    const std::uint64_t image_size = db.image_size;

    const std::uint8_t* cursor = head + header_size;
    const std::uint8_t* imports_at = cursor + std::size_t{function_count} * function_record;
    const std::uint8_t* exports_at = imports_at + std::size_t{import_count} * import_record;
    const std::uint8_t* relocs_at = exports_at + std::size_t{export_count} * export_record;
    const std::span<const std::uint8_t> strings(relocs_at + std::size_t{reloc_count} * reloc_record, string_bytes);
    if (!strings.empty() && strings.back() != 0) {
        return fail(error, "base corrupta: la tabla de cadenas no termina");
    }

    db.functions.resize(function_count);
    for (std::uint32_t i = 0; i < function_count; ++i, cursor += function_record) {
        FunctionRow& row = db.functions[i];
        row.rva = peek_le<std::uint32_t>(cursor);
        row.size = peek_le<std::uint32_t>(cursor + 4);
        row.flags = peek_le<std::uint32_t>(cursor + 8);
        row.parent = peek_le<std::uint32_t>(cursor + 12);
        std::copy_n(cursor + 16, row.fingerprint.size(), row.fingerprint.begin());
        if (row.rva >= image_size || std::uint64_t{row.rva} + row.size > image_size || row.parent >= image_size) {
            return fail(error, "base corrupta: la fila " + std::to_string(i) + " se sale de la imagen");
        }
        if (i != 0 && db.functions[i - 1].rva >= row.rva) {
            return fail(error, "base corrupta: las filas no están ordenadas (fila " + std::to_string(i) + ")");
        }
    }

    db.imports.resize(import_count);
    cursor = imports_at;
    for (std::uint32_t i = 0; i < import_count; ++i, cursor += import_record) {
        PeImport& item = db.imports[i];
        item.slot_rva = peek_le<std::uint32_t>(cursor + 8);
        item.ordinal = peek_le<std::uint16_t>(cursor + 12);
        const std::uint16_t flags = peek_le<std::uint16_t>(cursor + 14);
        item.delay_load = (flags & import_delay_load) != 0;
        item.by_ordinal = (flags & import_by_ordinal) != 0;
        if (!read_string(strings, peek_le<std::uint32_t>(cursor), item.dll)
            || !read_string(strings, peek_le<std::uint32_t>(cursor + 4), item.name)
            || (flags & ~(import_delay_load | import_by_ordinal)) != 0
            || std::uint64_t{item.slot_rva} + 8 > image_size) {
            return fail(error, "base corrupta: importación " + std::to_string(i) + " inválida");
        }
    }

    db.exports.resize(export_count);
    cursor = exports_at;
    for (std::uint32_t i = 0; i < export_count; ++i, cursor += export_record) {
        PeExport& item = db.exports[i];
        item.rva = peek_le<std::uint32_t>(cursor + 8);
        item.ordinal = peek_le<std::uint32_t>(cursor + 12);
        if (!read_string(strings, peek_le<std::uint32_t>(cursor), item.name)
            || !read_string(strings, peek_le<std::uint32_t>(cursor + 4), item.forwarder)
            || item.rva >= image_size) {
            return fail(error, "base corrupta: exportación " + std::to_string(i) + " inválida");
        }
    }

    db.code_relocs.resize(reloc_count);
    cursor = relocs_at;
    for (std::uint32_t i = 0; i < reloc_count; ++i, cursor += reloc_record) {
        RelocSite& site = db.code_relocs[i];
        site.rva = peek_le<std::uint32_t>(cursor);
        site.width = peek_le<std::uint16_t>(cursor + 4);
        site.type = peek_le<std::uint16_t>(cursor + 6);
        const bool width_ok = site.width == 2 || site.width == 4 || site.width == 8;
        if (!width_ok || std::uint64_t{site.rva} + site.width > image_size
            || (i != 0 && db.code_relocs[i - 1].rva > site.rva)) {
            return fail(error, "base corrupta: reubicación " + std::to_string(i) + " inválida");
        }
    }
    return true;
}

bool validate_db(std::span<const std::uint8_t> data, std::string& error)
{
    TitleDb scratch;
    return parse_db(data, scratch, error);
}

bool save_db(const std::filesystem::path& path, const TitleDb& db, std::string& error)
{
    std::vector<std::uint8_t> bytes;
    return serialize_db(db, bytes, error) && write_file(path, bytes, error);
}

bool load_db(const std::filesystem::path& path, TitleDb& db, std::string& error)
{
    std::vector<std::uint8_t> bytes;
    if (!read_file(path, bytes, error)) {
        return false;
    }
    if (!parse_db(bytes, db, error)) {
        error = "'" + path_text(path) + "': " + error;
        return false;
    }
    return true;
}

} // namespace lt::titledb
