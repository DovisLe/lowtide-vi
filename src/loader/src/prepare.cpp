#include "lt/loader/prepare.h"

#include <cstring>

namespace lt::loader {

namespace {

using titledb::PeImage;
using titledb::PeSection;

constexpr std::uint16_t file_is_library = 0x2000;
constexpr std::uint16_t dll_high_entropy = 0x0020;
constexpr std::uint16_t dll_dynamic_base = 0x0040;
constexpr std::uint16_t dll_force_integrity = 0x0080;

constexpr std::size_t directory_import = 1;
constexpr std::size_t directory_security = 4;
constexpr std::size_t directory_relocation = 5;
constexpr std::size_t directory_tls = 9;
constexpr std::size_t directory_bound_import = 11;
constexpr std::size_t directory_address_table = 12;
constexpr std::size_t directory_delay_import = 13;

constexpr std::uint16_t reloc_dir64 = 10;

// Escritor sobre la copia. Todas las posiciones se comprueban: el fichero no es de fiar.
class Patcher {
public:
    Patcher(std::vector<std::uint8_t>& bytes, const PeImage& image) : bytes_(bytes), image_(image) {}

    bool file_offset(std::uint32_t rva, std::size_t size, std::size_t& offset) const
    {
        if (rva < image_.headers.headers_size) {
            offset = rva;
            return size <= bytes_.size() && rva <= bytes_.size() - size;
        }
        const PeSection* section = image_.section_containing(rva);
        if (section == nullptr) {
            return false;
        }
        const std::uint32_t inside = rva - section->rva;
        if (inside > section->backed_size || size > section->backed_size - inside) {
            return false;
        }
        offset = std::size_t{section->raw_offset} + inside;
        return size <= bytes_.size() && offset <= bytes_.size() - size;
    }

    template <typename T>
    bool read_at(std::size_t offset, T& value) const
    {
        if (sizeof(T) > bytes_.size() || offset > bytes_.size() - sizeof(T)) {
            return false;
        }
        std::memcpy(&value, bytes_.data() + offset, sizeof(T));
        return true;
    }

    template <typename T>
    bool write_at(std::size_t offset, T value)
    {
        if (sizeof(T) > bytes_.size() || offset > bytes_.size() - sizeof(T)) {
            return false;
        }
        std::memcpy(bytes_.data() + offset, &value, sizeof(T));
        return true;
    }

    template <typename T>
    bool write_rva(std::uint32_t rva, T value)
    {
        std::size_t offset = 0;
        return file_offset(rva, sizeof(T), offset) && write_at(offset, value);
    }

    bool fill_rva(std::uint32_t rva, std::size_t size, std::uint8_t value)
    {
        std::size_t offset = 0;
        if (!file_offset(rva, size, offset)) {
            return false;
        }
        std::memset(bytes_.data() + offset, value, size);
        return true;
    }

    bool copy_rva(std::uint32_t rva, const void* data, std::size_t size)
    {
        std::size_t offset = 0;
        if (!file_offset(rva, size, offset)) {
            return false;
        }
        std::memcpy(bytes_.data() + offset, data, size);
        return true;
    }

    // Anula la reubicación que apunta a `rva`, si existe. Hace falta al poner a cero un
    // campo que guardaba una dirección: si la imagen se moviera, Windows le sumaría el
    // desplazamiento y el cero dejaría de serlo.
    bool drop_relocation(std::uint32_t rva, bool& found, std::string& error)
    {
        found = false;
        const titledb::PeDataDirectory directory = image_.directories[directory_relocation];
        if (directory.rva == 0 || directory.size == 0) {
            return true;
        }
        std::size_t cursor = 0;
        if (!file_offset(directory.rva, directory.size, cursor)) {
            error = "la tabla de reubicaciones no está en el fichero";
            return false;
        }
        const std::size_t end = cursor + directory.size;
        while (cursor + 8 <= end) {
            std::uint32_t page = 0;
            std::uint32_t block = 0;
            read_at(cursor, page);
            read_at(cursor + 4, block);
            if (block < 8 || block > end - cursor) {
                break;
            }
            if (rva >= page && rva - page < 0x1000) {
                for (std::size_t entry = cursor + 8; entry + 2 <= cursor + block; entry += 2) {
                    std::uint16_t value = 0;
                    read_at(entry, value);
                    if ((value >> 12) == reloc_dir64 && (value & 0x0FFFu) == rva - page) {
                        write_at(entry, std::uint16_t{0});
                        found = true;
                    }
                }
            }
            cursor += block;
        }
        return true;
    }

private:
    std::vector<std::uint8_t>& bytes_;
    const PeImage& image_;
};

bool put_string(Patcher& patcher, std::uint32_t rva, const std::string& text)
{
    return patcher.copy_rva(rva, text.c_str(), text.size() + 1);
}

} // namespace

bool prepare_image(std::span<const std::uint8_t> file, const PeImage& image, const PrepareOptions& options,
    std::vector<std::uint8_t>& out, PrepareReport& report, std::string& error)
{
    report = PrepareReport{};
    out.assign(file.begin(), file.end());
    Patcher patcher(out, image);

    std::uint32_t pe = 0;
    if (!patcher.read_at(0x3C, pe)) {
        error = "el fichero es demasiado corto";
        return false;
    }
    const std::size_t file_header = std::size_t{pe} + 4;
    const std::size_t optional = std::size_t{pe} + 24;
    const std::size_t characteristics_at = file_header + 18;
    const std::size_t entry_at = optional + 16;
    const std::size_t checksum_at = optional + 64;
    const std::size_t dll_characteristics_at = optional + 70;
    const std::size_t directories_at = optional + 112;
    const auto directory_at = [&](std::size_t index) { return directories_at + index * 8; };
    const auto clear_directory = [&](std::size_t index) {
        return patcher.write_at(directory_at(index), std::uint64_t{0});
    };

    std::uint16_t characteristics = 0;
    std::uint16_t dll_characteristics = 0;
    if (!patcher.read_at(characteristics_at, characteristics) ||
        !patcher.read_at(dll_characteristics_at, dll_characteristics)) {
        error = "la cabecera no cabe en el fichero";
        return false;
    }

    report.entry_rva = image.headers.entry_rva;
    report.tls_callbacks = image.tls.callbacks;
    report.imports_detached = static_cast<std::uint32_t>(image.imports.size());

    // Base fija. Una imagen con permiso de moverse al azar no cae nunca en su dirección
    // preferida, y entonces Windows reescribe todas sus páginas con direcciones.
    const std::uint16_t fixed =
        static_cast<std::uint16_t>(dll_characteristics & ~(dll_dynamic_base | dll_high_entropy | dll_force_integrity));
    if (fixed != dll_characteristics) {
        patcher.write_at(dll_characteristics_at, fixed);
        report.fixed_base = (dll_characteristics & dll_dynamic_base) != 0;
        report.changes.push_back("base fija: se carga en su dirección preferida si está libre");
    }
    patcher.write_at(checksum_at, std::uint32_t{0});
    if (image.directories[directory_security].rva != 0) {
        clear_directory(directory_security);
        report.changes.push_back("firma retirada: ya no corresponde a los bytes de la copia");
    }

    // Avisos TLS. Son código del juego que Windows llamaría al cargar y al nacer cada
    // hilo. Se quita la lista entera; el bloque por hilo y su índice se quedan.
    // Un ejecutable preparado como biblioteca pierde la entrada de su directorio TLS:
    // Windows no le da almacenamiento por hilo ni llama a sus avisos, y el directorio en
    // sí queda intacto para que el cargador vuelva a enseñárselo al juego ya en memoria.
    const bool drop_tls = image.tls.present && options.mode == PrepareMode::library &&
        (characteristics & file_is_library) == 0 && !options.keep_tls;
    if (image.tls.present && image.tls.callbacks_rva != 0 && !drop_tls) {
        const std::uint32_t field = image.directories[directory_tls].rva + 24;
        bool found = false;
        if (!patcher.write_rva(field, std::uint64_t{0}) || !patcher.drop_relocation(field, found, error)) {
            if (error.empty()) {
                error = "el directorio TLS no está en el fichero";
            }
            return false;
        }
        report.changes.push_back("lista de avisos TLS retirada (" + std::to_string(image.tls.callbacks.size()) +
            " avisos quedan a cargo de la capa)");
    }

    if (image.directories[directory_bound_import].rva != 0) {
        clear_directory(directory_bound_import);
    }
    if (image.directories[directory_delay_import].rva != 0) {
        clear_directory(directory_delay_import);
        report.changes.push_back("tabla de carga diferida retirada");
    }

    if (options.mode == PrepareMode::library) {
        patcher.write_at(characteristics_at, static_cast<std::uint16_t>(characteristics | file_is_library));
        patcher.write_at(entry_at, std::uint32_t{0});
        clear_directory(directory_import);
        if (drop_tls) {
            clear_directory(directory_tls);
            report.changes.push_back("directorio TLS retirado: el almacenamiento por hilo lo instala la capa");
        }
        report.changes.push_back("marcada como biblioteca y sin punto de entrada: Windows no ejecuta nada al cargarla");
        report.changes.push_back("tabla de importaciones retirada: " + std::to_string(image.imports.size()) +
            " casillas quedan para la capa");
    } else {
        // Una sola importación, la del ancla, escrita en el hueco de la tabla original.
        const titledb::PeDataDirectory table = image.directories[directory_import];
        const titledb::PeDataDirectory slots = image.directories[directory_address_table];
        // La tabla en sí solo necesita dos entradas. Los nombres van en el hueco de las
        // casillas: Windows solo escribe la primera, y la capa las rellena todas después,
        // cuando Windows ya ha terminado de leerlos.
        const std::size_t needed = 16 + 16 + 2 + options.anchor_symbol.size() + 1 + options.anchor_library.size() + 1;
        if (options.anchor_library.empty() || options.anchor_symbol.empty()) {
            error = "el modo ejecutable necesita el nombre de la biblioteca ancla y de su función";
            return false;
        }
        if (table.rva == 0 || table.size < 40 || slots.rva == 0 || slots.size < needed) {
            error = "las tablas de importación originales no dejan sitio para la del ancla";
            return false;
        }
        const std::uint32_t lookup_rva = slots.rva + 16;
        const std::uint32_t hint_rva = lookup_rva + 16;
        const std::uint32_t library_rva = hint_rva + 2 + static_cast<std::uint32_t>(options.anchor_symbol.size()) + 1;
        bool ok = patcher.fill_rva(table.rva, table.size, 0);
        ok = ok && patcher.fill_rva(slots.rva, needed, 0);
        ok = ok && patcher.write_rva(table.rva + 0, lookup_rva);   // tabla de búsqueda
        ok = ok && patcher.write_rva(table.rva + 12, library_rva); // nombre de la biblioteca
        ok = ok && patcher.write_rva(table.rva + 16, slots.rva);   // primera casilla
        ok = ok && patcher.write_rva(lookup_rva, std::uint64_t{hint_rva});
        ok = ok && put_string(patcher, hint_rva + 2, options.anchor_symbol);
        ok = ok && put_string(patcher, library_rva, options.anchor_library);
        ok = ok && patcher.write_rva(slots.rva, std::uint64_t{hint_rva});
        if (!ok) {
            error = "la tabla de importaciones original no está entera en el fichero";
            return false;
        }
        report.changes.push_back("tabla de importaciones sustituida por la del ancla (" + options.anchor_library + ")");
    }

    if (options.trap_entry && image.headers.entry_rva != 0) {
        if (!patcher.fill_rva(image.headers.entry_rva, 16, 0xCC)) {
            error = "el punto de entrada no está en el fichero";
            return false;
        }
        report.changes.push_back("punto de entrada sustituido por instrucciones de parada (copia de experimento)");
    }
    return true;
}

} // namespace lt::loader
