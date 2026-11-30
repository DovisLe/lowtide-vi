#include "lt/titledb/pe.h"

#include <algorithm>
#include <cstring>
#include <limits>

#include "bytes.h"

namespace lt::titledb {

namespace {

using detail::hex;
using detail::load_le;
using detail::peek_le;

constexpr std::size_t dos_header_size = 64;
constexpr std::size_t lfanew_offset = 60;
constexpr std::size_t coff_header_size = 20;
constexpr std::size_t section_header_size = 40;
constexpr std::size_t optional_fixed_size = 112;
constexpr std::size_t runtime_function_size = 12;

constexpr std::uint16_t dos_signature = 0x5A4D;
constexpr std::uint32_t pe_signature = 0x4550;
constexpr std::uint16_t machine_amd64 = 0x8664;
constexpr std::uint16_t magic_pe32_plus = 0x20B;

constexpr std::uint32_t section_executable = std::uint32_t{1} << 29;

constexpr std::size_t dir_export = 0;
constexpr std::size_t dir_import = 1;
constexpr std::size_t dir_exception = 3;
constexpr std::size_t dir_base_reloc = 5;
constexpr std::size_t dir_tls = 9;
constexpr std::size_t dir_delay_import = 13;

// Topes para que un fichero hostil no haga reservar memoria sin relación con su tamaño.
constexpr std::uint32_t max_sections = 96;
constexpr std::uint32_t max_import_libraries = 4096;
constexpr std::size_t max_imports = std::size_t{1} << 20;
constexpr std::uint32_t max_export_functions = 65536;
constexpr std::uint32_t max_export_names = std::uint32_t{1} << 20;
constexpr std::uint32_t max_tls_callbacks = 1024;
constexpr std::size_t max_string = 4096;

constexpr std::uint16_t reloc_absolute = 0;
constexpr std::uint16_t reloc_high = 1;
constexpr std::uint16_t reloc_low = 2;
constexpr std::uint16_t reloc_highlow = 3;
constexpr std::uint16_t reloc_dir64 = 10;

std::uint64_t align_up(std::uint64_t value, std::uint64_t alignment)
{
    return (value + alignment - 1) & ~(alignment - 1);
}

bool fail(std::string& error, std::string message)
{
    error = std::move(message);
    return false;
}

} // namespace

bool PeSection::executable() const
{
    return (characteristics & section_executable) != 0;
}

bool PeImage::parse(std::span<const std::uint8_t> file, PeImage& out, std::string& error)
{
    out = PeImage{};
    out.file_ = file;
    if (file.size() > std::numeric_limits<std::uint32_t>::max()) {
        return fail(error, "el fichero supera los 4 GiB que admite el formato");
    }
    return out.parse_headers(error) && out.parse_exports(error) && out.parse_imports(error)
        && out.parse_delay_imports(error) && out.parse_exceptions(error) && out.parse_relocations(error)
        && out.parse_tls(error);
}

bool PeImage::parse_headers(std::string& error)
{
    const std::size_t size = file_.size();
    if (size < dos_header_size) {
        return fail(error, "el fichero es demasiado pequeño para ser un ejecutable");
    }
    if (peek_le<std::uint16_t>(file_.data()) != dos_signature) {
        return fail(error, "falta la firma MZ: no es un ejecutable de Windows");
    }

    const std::uint32_t lfanew = peek_le<std::uint32_t>(file_.data() + lfanew_offset);
    if (lfanew > size || size - lfanew < 4 + coff_header_size) {
        return fail(error, "el desplazamiento de la cabecera PE (" + hex(lfanew) + ") cae fuera del fichero");
    }
    if (peek_le<std::uint32_t>(file_.data() + lfanew) != pe_signature) {
        return fail(error, "falta la firma PE en " + hex(lfanew));
    }

    const std::uint8_t* coff = file_.data() + lfanew + 4;
    const std::uint16_t machine = peek_le<std::uint16_t>(coff);
    const std::uint16_t section_count = peek_le<std::uint16_t>(coff + 2);
    const std::uint16_t optional_size = peek_le<std::uint16_t>(coff + 16);
    headers.timestamp = peek_le<std::uint32_t>(coff + 4);
    headers.characteristics = peek_le<std::uint16_t>(coff + 18);
    if (machine != machine_amd64) {
        return fail(error, "solo se admite AMD64; el fichero declara la máquina " + hex(machine));
    }

    const std::size_t optional_at = std::size_t{lfanew} + 4 + coff_header_size;
    if (size - optional_at < optional_size) {
        return fail(error, "la cabecera opcional se sale del fichero");
    }
    const std::span<const std::uint8_t> optional = file_.subspan(optional_at, optional_size);
    std::uint16_t magic = 0;
    if (!load_le(optional, 0, magic)) {
        return fail(error, "el fichero no tiene cabecera opcional");
    }
    if (magic != magic_pe32_plus) {
        return fail(error, "solo se admite PE32+; la cabecera opcional declara " + hex(magic));
    }
    if (optional.size() < optional_fixed_size) {
        return fail(error, "la cabecera opcional es demasiado corta");
    }

    const std::uint8_t* opt = optional.data();
    headers.entry_rva = peek_le<std::uint32_t>(opt + 16);
    headers.image_base = peek_le<std::uint64_t>(opt + 24);
    headers.section_alignment = peek_le<std::uint32_t>(opt + 32);
    headers.file_alignment = peek_le<std::uint32_t>(opt + 36);
    headers.image_size = peek_le<std::uint32_t>(opt + 56);
    headers.headers_size = peek_le<std::uint32_t>(opt + 60);
    headers.checksum = peek_le<std::uint32_t>(opt + 64);
    headers.subsystem = peek_le<std::uint16_t>(opt + 68);
    headers.dll_characteristics = peek_le<std::uint16_t>(opt + 70);

    if (!detail::is_power_of_two(headers.file_alignment) || !detail::is_power_of_two(headers.section_alignment)
        || headers.section_alignment < headers.file_alignment) {
        return fail(error, "las alineaciones de la cabecera no son válidas");
    }
    if (headers.image_size == 0) {
        return fail(error, "la cabecera declara una imagen de tamaño cero");
    }
    if (headers.headers_size > headers.image_size) {
        return fail(error, "el tamaño de las cabeceras supera el de la imagen");
    }
    if (headers.entry_rva >= headers.image_size) {
        return fail(error, "el punto de entrada (" + hex(headers.entry_rva) + ") cae fuera de la imagen");
    }

    const std::uint32_t declared_directories = peek_le<std::uint32_t>(opt + 108);
    const std::size_t used_directories = std::min<std::size_t>(declared_directories, directory_count);
    if (optional_fixed_size + used_directories * 8 > optional.size()) {
        return fail(error, "la tabla de directorios se sale de la cabecera opcional");
    }
    for (std::size_t i = 0; i < used_directories; ++i) {
        const std::uint8_t* entry = opt + optional_fixed_size + i * 8;
        directories[i].rva = peek_le<std::uint32_t>(entry);
        directories[i].size = peek_le<std::uint32_t>(entry + 4);
    }

    if (section_count > max_sections) {
        return fail(error, "el fichero declara demasiadas secciones (" + std::to_string(section_count) + ")");
    }
    const std::size_t table_at = optional_at + optional_size;
    if ((size - table_at) / section_header_size < section_count) {
        return fail(error, "la tabla de secciones se sale del fichero");
    }

    sections.reserve(section_count);
    for (std::size_t i = 0; i < section_count; ++i) {
        const std::uint8_t* raw = file_.data() + table_at + i * section_header_size;
        PeSection section;
        const char* name = reinterpret_cast<const char*>(raw);
        section.name.assign(name, strnlen(name, 8));
        section.virtual_size = peek_le<std::uint32_t>(raw + 8);
        section.rva = peek_le<std::uint32_t>(raw + 12);
        section.raw_size = peek_le<std::uint32_t>(raw + 16);
        section.raw_offset = peek_le<std::uint32_t>(raw + 20);
        section.characteristics = peek_le<std::uint32_t>(raw + 36);

        const std::uint64_t extent = section.virtual_size != 0 ? section.virtual_size : section.raw_size;
        if (std::uint64_t{section.rva} + extent > headers.image_size) {
            return fail(error, "la sección '" + section.name + "' se sale de la imagen");
        }
        if (section.raw_size != 0) {
            if (headers.section_alignment >= 4096) {
                // El cargador de Windows redondea este puntero hacia abajo a un sector.
                section.raw_offset &= ~std::uint32_t{511};
            }
            if (std::uint64_t{section.raw_offset} + section.raw_size > size) {
                return fail(error, "la sección '" + section.name + "' apunta más allá del final del fichero");
            }
        }
        const std::uint64_t room = std::uint64_t{headers.image_size} - section.rva;
        section.mapped_size = static_cast<std::uint32_t>(std::min(align_up(extent, headers.section_alignment), room));
        section.backed_size = std::min(section.raw_size, section.mapped_size);
        sections.push_back(std::move(section));
    }

    backed_headers_ = static_cast<std::uint32_t>(std::min<std::size_t>(headers.headers_size, size));
    return true;
}

const PeSection* PeImage::section_containing(std::uint32_t rva) const
{
    for (const PeSection& section : sections) {
        if (rva >= section.rva && rva - section.rva < section.mapped_size) {
            return &section;
        }
    }
    return nullptr;
}

bool PeImage::read(std::uint32_t rva, std::span<std::uint8_t> out) const
{
    if (rva > headers.image_size || out.size() > headers.image_size - rva) {
        return false;
    }
    if (out.empty()) {
        return true;
    }
    std::memset(out.data(), 0, out.size());

    const std::uint64_t want_begin = rva;
    const std::uint64_t want_end = want_begin + out.size();
    auto overlay = [&](std::uint64_t region_rva, std::span<const std::uint8_t> bytes) {
        const std::uint64_t begin = std::max(want_begin, region_rva);
        const std::uint64_t end = std::min(want_end, region_rva + bytes.size());
        if (begin < end) {
            std::memcpy(out.data() + (begin - want_begin), bytes.data() + (begin - region_rva),
                static_cast<std::size_t>(end - begin));
        }
    };

    // Mismo orden que el cargador: cabeceras primero y las secciones encima.
    overlay(0, file_.first(backed_headers_));
    for (const PeSection& section : sections) {
        if (section.backed_size != 0) {
            overlay(section.rva, file_.subspan(section.raw_offset, section.backed_size));
        }
    }
    return true;
}

std::span<const std::uint8_t> PeImage::backed(std::uint32_t rva) const
{
    if (const PeSection* section = section_containing(rva)) {
        const std::uint32_t offset = rva - section->rva;
        if (offset < section->backed_size) {
            return file_.subspan(std::size_t{section->raw_offset} + offset, section->backed_size - offset);
        }
        return {};
    }
    if (rva < backed_headers_) {
        return file_.subspan(rva, backed_headers_ - rva);
    }
    return {};
}

bool PeImage::in_backed_executable(std::uint32_t rva, std::uint32_t size) const
{
    const PeSection* section = section_containing(rva);
    if (section == nullptr || !section->executable()) {
        return false;
    }
    return std::uint64_t{rva - section->rva} + size <= section->backed_size;
}

bool PeImage::va_to_rva(std::uint64_t va, std::uint32_t& rva) const
{
    if (va < headers.image_base || va - headers.image_base >= headers.image_size) {
        return false;
    }
    rva = static_cast<std::uint32_t>(va - headers.image_base);
    return true;
}

bool PeImage::read_string(std::uint32_t rva, std::string& out) const
{
    out.clear();
    std::uint32_t at = rva;
    while (out.size() < max_string) {
        if (at >= headers.image_size) {
            return false;
        }
        std::uint8_t chunk[128];
        const std::size_t count = std::min<std::size_t>(sizeof(chunk), headers.image_size - at);
        if (!read(at, std::span<std::uint8_t>(chunk, count))) {
            return false;
        }
        if (const void* end = std::memchr(chunk, 0, count)) {
            out.append(reinterpret_cast<const char*>(chunk), static_cast<const std::uint8_t*>(end) - chunk);
            return true;
        }
        out.append(reinterpret_cast<const char*>(chunk), count);
        at += static_cast<std::uint32_t>(count);
    }
    return false;
}

bool PeImage::parse_exports(std::string& error)
{
    const PeDataDirectory dir = directories[dir_export];
    if (dir.rva == 0) {
        return true;
    }
    std::uint8_t raw[40];
    if (dir.size < sizeof(raw) || !read(dir.rva, raw)) {
        return fail(error, "el directorio de exportaciones (" + hex(dir.rva) + ") no cabe en la imagen");
    }
    const std::uint32_t name_rva = peek_le<std::uint32_t>(raw + 12);
    const std::uint32_t ordinal_base = peek_le<std::uint32_t>(raw + 16);
    const std::uint32_t function_count = peek_le<std::uint32_t>(raw + 20);
    const std::uint32_t name_count = peek_le<std::uint32_t>(raw + 24);
    const std::uint32_t functions_rva = peek_le<std::uint32_t>(raw + 28);
    const std::uint32_t names_rva = peek_le<std::uint32_t>(raw + 32);
    const std::uint32_t ordinals_rva = peek_le<std::uint32_t>(raw + 36);

    if (function_count > max_export_functions || name_count > max_export_names) {
        return fail(error, "el directorio de exportaciones declara demasiadas entradas");
    }
    if (name_rva != 0 && !read_string(name_rva, export_name)) {
        return fail(error, "el nombre del directorio de exportaciones cae fuera de la imagen");
    }

    std::vector<std::uint8_t> functions(std::size_t{function_count} * 4);
    std::vector<std::uint8_t> names(std::size_t{name_count} * 4);
    std::vector<std::uint8_t> ordinals(std::size_t{name_count} * 2);
    if (!read(functions_rva, functions) || !read(names_rva, names) || !read(ordinals_rva, ordinals)) {
        return fail(error, "las tablas de exportaciones se salen de la imagen");
    }

    auto make = [&](std::uint32_t index, PeExport& item) {
        item.rva = peek_le<std::uint32_t>(functions.data() + std::size_t{index} * 4);
        item.ordinal = ordinal_base + index;
        if (item.rva >= headers.image_size) {
            return fail(error, "la exportación con ordinal " + std::to_string(item.ordinal) + " apunta fuera de la imagen");
        }
        // Una dirección dentro del propio directorio es el texto de un reenvío.
        if (item.rva >= dir.rva && item.rva - dir.rva < dir.size && !read_string(item.rva, item.forwarder)) {
            return fail(error, "el reenvío de la exportación " + std::to_string(item.ordinal) + " no termina");
        }
        return true;
    };

    std::vector<bool> named(function_count, false);
    for (std::uint32_t i = 0; i < name_count; ++i) {
        const std::uint16_t index = peek_le<std::uint16_t>(ordinals.data() + std::size_t{i} * 2);
        if (index >= function_count) {
            return fail(error, "un nombre exportado apunta a un ordinal que no existe");
        }
        PeExport item;
        if (!read_string(peek_le<std::uint32_t>(names.data() + std::size_t{i} * 4), item.name)) {
            return fail(error, "un nombre exportado cae fuera de la imagen");
        }
        if (!make(index, item)) {
            return false;
        }
        named[index] = true;
        if (item.rva != 0) {
            exports.push_back(std::move(item));
        }
    }
    for (std::uint32_t index = 0; index < function_count; ++index) {
        if (named[index]) {
            continue;
        }
        PeExport item;
        if (!make(index, item)) {
            return false;
        }
        if (item.rva != 0) {
            exports.push_back(std::move(item));
        }
    }

    std::sort(exports.begin(), exports.end(), [](const PeExport& a, const PeExport& b) {
        return a.ordinal != b.ordinal ? a.ordinal < b.ordinal : a.name < b.name;
    });
    return true;
}

bool PeImage::parse_thunks(const std::string& dll, std::uint32_t lookup_rva, std::uint32_t slots_rva, bool delay_load,
    std::string& error)
{
    for (std::uint64_t index = 0;; ++index) {
        if (imports.size() >= max_imports) {
            return fail(error, "el fichero declara demasiadas importaciones");
        }
        const std::uint64_t lookup_at = lookup_rva + index * 8;
        const std::uint64_t slot_at = slots_rva + index * 8;
        std::uint8_t raw[8];
        if (lookup_at > headers.image_size || !read(static_cast<std::uint32_t>(lookup_at), raw)) {
            return fail(error, "la tabla de nombres de '" + dll + "' se sale de la imagen");
        }
        const std::uint64_t entry = peek_le<std::uint64_t>(raw);
        if (entry == 0) {
            return true;
        }
        if (slot_at + 8 > headers.image_size) {
            return fail(error, "la tabla de direcciones de '" + dll + "' se sale de la imagen");
        }

        PeImport item;
        item.dll = dll;
        item.slot_rva = static_cast<std::uint32_t>(slot_at);
        item.delay_load = delay_load;
        if ((entry >> 63) != 0) {
            item.by_ordinal = true;
            item.ordinal = static_cast<std::uint16_t>(entry & 0xFFFF);
        } else {
            std::uint8_t hint[2];
            if ((entry >> 31) != 0 || !read(static_cast<std::uint32_t>(entry), hint)) {
                return fail(error, "una importación de '" + dll + "' apunta fuera de la imagen");
            }
            item.ordinal = peek_le<std::uint16_t>(hint);
            if (!read_string(static_cast<std::uint32_t>(entry) + 2, item.name)) {
                return fail(error, "el nombre de una importación de '" + dll + "' no termina dentro de la imagen");
            }
        }
        imports.push_back(std::move(item));
    }
}

bool PeImage::parse_imports(std::string& error)
{
    const PeDataDirectory dir = directories[dir_import];
    if (dir.rva == 0) {
        return true;
    }
    constexpr std::uint64_t descriptor_size = 20;
    for (std::uint32_t index = 0;; ++index) {
        if (index >= max_import_libraries) {
            return fail(error, "el fichero importa de demasiadas bibliotecas");
        }
        const std::uint64_t at = dir.rva + index * descriptor_size;
        std::uint8_t raw[descriptor_size];
        if (at > headers.image_size || !read(static_cast<std::uint32_t>(at), raw)) {
            return fail(error, "la tabla de importaciones (" + hex(dir.rva) + ") se sale de la imagen");
        }
        const std::uint32_t lookup_rva = peek_le<std::uint32_t>(raw);
        const std::uint32_t name_rva = peek_le<std::uint32_t>(raw + 12);
        const std::uint32_t slots_rva = peek_le<std::uint32_t>(raw + 16);
        if (name_rva == 0) {
            return true;
        }
        std::string dll;
        if (!read_string(name_rva, dll)) {
            return fail(error, "el nombre de una biblioteca importada cae fuera de la imagen");
        }
        // Sin tabla de nombres aparte, la de direcciones contiene lo mismo en disco.
        if (!parse_thunks(dll, lookup_rva != 0 ? lookup_rva : slots_rva, slots_rva, false, error)) {
            return false;
        }
    }
}

bool PeImage::parse_delay_imports(std::string& error)
{
    const PeDataDirectory dir = directories[dir_delay_import];
    if (dir.rva == 0) {
        return true;
    }
    constexpr std::uint64_t descriptor_size = 32;
    for (std::uint32_t index = 0;; ++index) {
        if (index >= max_import_libraries) {
            return fail(error, "el fichero importa de demasiadas bibliotecas con carga diferida");
        }
        const std::uint64_t at = dir.rva + index * descriptor_size;
        std::uint8_t raw[descriptor_size];
        if (at > headers.image_size || !read(static_cast<std::uint32_t>(at), raw)) {
            return fail(error, "la tabla de carga diferida (" + hex(dir.rva) + ") se sale de la imagen");
        }
        const std::uint32_t attributes = peek_le<std::uint32_t>(raw);
        const std::uint32_t name_rva = peek_le<std::uint32_t>(raw + 4);
        const std::uint32_t slots_rva = peek_le<std::uint32_t>(raw + 12);
        const std::uint32_t lookup_rva = peek_le<std::uint32_t>(raw + 16);
        if (name_rva == 0) {
            return true;
        }
        // El formato antiguo guarda direcciones absolutas de 32 bits; no existe en AMD64.
        if ((attributes & 1) == 0) {
            return fail(error, "la tabla de carga diferida usa direcciones absolutas, que no se admiten");
        }
        std::string dll;
        if (!read_string(name_rva, dll)) {
            return fail(error, "el nombre de una biblioteca de carga diferida cae fuera de la imagen");
        }
        if (lookup_rva == 0) {
            return fail(error, "la biblioteca de carga diferida '" + dll + "' no tiene tabla de nombres");
        }
        if (!parse_thunks(dll, lookup_rva, slots_rva, true, error)) {
            return false;
        }
    }
}

bool PeImage::parse_exceptions(std::string& error)
{
    const PeDataDirectory dir = directories[dir_exception];
    if (dir.rva == 0 || dir.size == 0) {
        return true;
    }
    if (std::uint64_t{dir.rva} + dir.size > headers.image_size) {
        return fail(error, "el directorio de excepciones (" + hex(dir.rva) + ", " + std::to_string(dir.size)
            + " bytes) se sale de la imagen");
    }
    // Lo que el fichero no respalda serían entradas a cero: no hace falta recorrerlo.
    const std::span<const std::uint8_t> view = backed(dir.rva);
    const std::size_t usable = std::min<std::size_t>(dir.size, view.size());
    const std::size_t count = usable / runtime_function_size;
    runtime_functions.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        const std::uint8_t* raw = view.data() + i * runtime_function_size;
        PeRuntimeFunction entry;
        entry.begin = peek_le<std::uint32_t>(raw);
        entry.end = peek_le<std::uint32_t>(raw + 4);
        entry.unwind = peek_le<std::uint32_t>(raw + 8);
        runtime_functions.push_back(entry);
    }
    return true;
}

bool PeImage::parse_relocations(std::string& error)
{
    const PeDataDirectory dir = directories[dir_base_reloc];
    if (dir.rva == 0 || dir.size == 0) {
        return true;
    }
    if (std::uint64_t{dir.rva} + dir.size > headers.image_size) {
        return fail(error, "el directorio de reubicaciones (" + hex(dir.rva) + ") se sale de la imagen");
    }
    const std::span<const std::uint8_t> view = backed(dir.rva);
    const std::size_t usable = std::min<std::size_t>(dir.size, view.size());

    std::size_t offset = 0;
    while (usable - offset >= 8) {
        const std::uint32_t page_rva = peek_le<std::uint32_t>(view.data() + offset);
        const std::uint32_t block_size = peek_le<std::uint32_t>(view.data() + offset + 4);
        if (block_size == 0) {
            break;
        }
        if (block_size < 8 || block_size > usable - offset) {
            return fail(error, "un bloque de reubicaciones tiene un tamaño inválido (" + std::to_string(block_size) + ")");
        }
        const std::size_t entries = (block_size - 8) / 2;
        for (std::size_t i = 0; i < entries; ++i) {
            const std::uint16_t entry = peek_le<std::uint16_t>(view.data() + offset + 8 + i * 2);
            const std::uint16_t type = static_cast<std::uint16_t>(entry >> 12);
            std::uint16_t width = 0;
            switch (type) {
            case reloc_absolute:
                continue; // relleno
            case reloc_dir64:
                width = 8;
                break;
            case reloc_highlow:
                width = 4;
                break;
            case reloc_high:
            case reloc_low:
                width = 2;
                break;
            default:
                return fail(error, "tipo de reubicación no admitido (" + std::to_string(type) + ")");
            }
            const std::uint64_t site = std::uint64_t{page_rva} + (entry & 0xFFF);
            if (site + width > headers.image_size) {
                return fail(error, "una reubicación apunta fuera de la imagen");
            }
            relocations.push_back(RelocSite{static_cast<std::uint32_t>(site), width, type});
        }
        offset += block_size;
    }

    auto by_rva = [](const RelocSite& a, const RelocSite& b) { return a.rva < b.rva; };
    if (!std::is_sorted(relocations.begin(), relocations.end(), by_rva)) {
        std::stable_sort(relocations.begin(), relocations.end(), by_rva);
    }
    return true;
}

bool PeImage::parse_tls(std::string& error)
{
    const PeDataDirectory dir = directories[dir_tls];
    if (dir.rva == 0) {
        return true;
    }
    std::uint8_t raw[40];
    if (!read(dir.rva, raw)) {
        return fail(error, "el directorio TLS (" + hex(dir.rva) + ") se sale de la imagen");
    }
    // En disco estos campos son direcciones absolutas respecto a la base preferida.
    const std::uint64_t start_va = peek_le<std::uint64_t>(raw);
    const std::uint64_t end_va = peek_le<std::uint64_t>(raw + 8);
    const std::uint64_t index_va = peek_le<std::uint64_t>(raw + 16);
    const std::uint64_t callbacks_va = peek_le<std::uint64_t>(raw + 24);
    const std::uint32_t characteristics = peek_le<std::uint32_t>(raw + 36);

    tls.present = true;
    tls.zero_fill = peek_le<std::uint32_t>(raw + 32);
    const std::uint32_t alignment_code = (characteristics >> 20) & 15;
    tls.alignment = alignment_code != 0 ? std::uint32_t{1} << (alignment_code - 1) : 0;

    if (start_va != 0 || end_va != 0) {
        if (end_va < start_va || !va_to_rva(start_va, tls.template_rva)
            || end_va - headers.image_base > headers.image_size) {
            return fail(error, "la plantilla TLS cae fuera de la imagen");
        }
        tls.template_size = static_cast<std::uint32_t>(end_va - start_va);
    }
    if (index_va != 0 && !va_to_rva(index_va, tls.index_rva)) {
        return fail(error, "el índice TLS cae fuera de la imagen");
    }
    if (callbacks_va == 0) {
        return true;
    }
    if (!va_to_rva(callbacks_va, tls.callbacks_rva)) {
        return fail(error, "la lista de callbacks TLS cae fuera de la imagen");
    }
    for (std::uint32_t index = 0;; ++index) {
        if (index >= max_tls_callbacks) {
            return fail(error, "la lista de callbacks TLS no termina");
        }
        const std::uint64_t at = std::uint64_t{tls.callbacks_rva} + std::uint64_t{index} * 8;
        std::uint8_t entry[8];
        if (at > headers.image_size || !read(static_cast<std::uint32_t>(at), entry)) {
            return fail(error, "la lista de callbacks TLS se sale de la imagen");
        }
        const std::uint64_t callback_va = peek_le<std::uint64_t>(entry);
        if (callback_va == 0) {
            return true;
        }
        std::uint32_t callback_rva = 0;
        if (!va_to_rva(callback_va, callback_rva)) {
            return fail(error, "un callback TLS apunta fuera de la imagen");
        }
        tls.callbacks.push_back(callback_rva);
    }
}

} // namespace lt::titledb
