#pragma once

// Construye en memoria un PE32+ mínimo para las pruebas: cabeceras y secciones con los
// bytes que la prueba quiera. No pretende que Windows lo cargue; solo que el lector lo
// recorra como recorrería uno real.

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace lt_test {

template <class T>
void put(std::vector<std::uint8_t>& bytes, std::size_t offset, T value)
{
    if (bytes.size() < offset + sizeof(T)) {
        bytes.resize(offset + sizeof(T));
    }
    std::memcpy(bytes.data() + offset, &value, sizeof(T));
}

template <class T>
void push(std::vector<std::uint8_t>& bytes, T value)
{
    put(bytes, bytes.size(), value);
}

struct PeBuilder {
    static constexpr std::uint32_t section_alignment = 0x1000;
    static constexpr std::uint32_t file_alignment = 0x200;
    static constexpr std::uint32_t headers_file_size = 0x400;
    static constexpr std::uint32_t lfanew = 0x80;
    static constexpr std::uint32_t code_flags = 0x60000020;  // código, ejecutable, legible
    static constexpr std::uint32_t data_flags = 0x40000040;  // datos, legible

    struct Section {
        std::string name;
        std::uint32_t characteristics = 0;
        std::vector<std::uint8_t> data;
        std::uint32_t rva = 0;
        std::uint32_t raw_offset = 0;
    };

    std::uint64_t image_base = 0x180000000ull;
    std::uint32_t entry_rva = 0x1000;
    std::uint32_t extra_image_size = 0; // espacio de imagen tras la última sección
    std::uint16_t machine = 0x8664;
    std::uint16_t magic = 0x20B;
    std::array<std::array<std::uint32_t, 2>, 16> directories{};
    std::vector<Section> sections;

    // Cada sección ocupa una página de imagen por cada 4 KiB de datos. Devuelve su rva.
    std::uint32_t add_section(const std::string& name, std::uint32_t characteristics, std::vector<std::uint8_t> data)
    {
        Section section;
        section.name = name;
        section.characteristics = characteristics;
        section.rva = next_rva();
        section.data = std::move(data);
        sections.push_back(std::move(section));
        return sections.back().rva;
    }

    std::uint32_t next_rva() const
    {
        if (sections.empty()) {
            return section_alignment;
        }
        const Section& last = sections.back();
        return last.rva + align(static_cast<std::uint32_t>(last.data.size()), section_alignment);
    }

    std::uint32_t image_size() const { return next_rva() + extra_image_size; }

    void set_directory(std::size_t index, std::uint32_t rva, std::uint32_t size)
    {
        directories[index] = {rva, size};
    }

    // Desplazamiento en el fichero de una dirección que cae en los datos de una sección.
    std::size_t file_offset(std::uint32_t rva) const
    {
        std::uint32_t raw = headers_file_size;
        for (const Section& section : sections) {
            if (rva >= section.rva && rva - section.rva < section.data.size()) {
                return std::size_t{raw} + (rva - section.rva);
            }
            raw += align(static_cast<std::uint32_t>(section.data.size()), file_alignment);
        }
        return 0;
    }

    std::vector<std::uint8_t> build() const
    {
        std::vector<std::uint8_t> file(headers_file_size, 0);
        put<std::uint16_t>(file, 0, 0x5A4D);
        put<std::uint32_t>(file, 60, lfanew);
        put<std::uint32_t>(file, lfanew, 0x4550);

        const std::size_t coff = lfanew + 4;
        put<std::uint16_t>(file, coff, machine);
        put<std::uint16_t>(file, coff + 2, static_cast<std::uint16_t>(sections.size()));
        put<std::uint16_t>(file, coff + 16, 240); // cabecera opcional con 16 directorios
        put<std::uint16_t>(file, coff + 18, 0x22);

        const std::size_t opt = coff + 20;
        put<std::uint16_t>(file, opt, magic);
        put<std::uint32_t>(file, opt + 16, entry_rva);
        put<std::uint64_t>(file, opt + 24, image_base);
        put<std::uint32_t>(file, opt + 32, section_alignment);
        put<std::uint32_t>(file, opt + 36, file_alignment);
        put<std::uint32_t>(file, opt + 56, image_size());
        put<std::uint32_t>(file, opt + 60, headers_file_size);
        put<std::uint16_t>(file, opt + 68, 3);
        put<std::uint16_t>(file, opt + 70, 0x8160);
        put<std::uint32_t>(file, opt + 108, 16);
        for (std::size_t i = 0; i < directories.size(); ++i) {
            put<std::uint32_t>(file, opt + 112 + i * 8, directories[i][0]);
            put<std::uint32_t>(file, opt + 112 + i * 8 + 4, directories[i][1]);
        }

        std::size_t header = opt + 240;
        std::uint32_t raw = headers_file_size;
        for (const Section& section : sections) {
            const std::uint32_t raw_size = align(static_cast<std::uint32_t>(section.data.size()), file_alignment);
            std::memcpy(file.data() + header, section.name.data(), std::min<std::size_t>(section.name.size(), 8));
            put<std::uint32_t>(file, header + 8, static_cast<std::uint32_t>(section.data.size()));
            put<std::uint32_t>(file, header + 12, section.rva);
            put<std::uint32_t>(file, header + 16, raw_size);
            put<std::uint32_t>(file, header + 20, raw);
            put<std::uint32_t>(file, header + 36, section.characteristics);
            header += 40;
            raw += raw_size;
        }

        for (const Section& section : sections) {
            const std::size_t at = file.size();
            file.insert(file.end(), section.data.begin(), section.data.end());
            file.resize(at + align(static_cast<std::uint32_t>(section.data.size()), file_alignment), 0);
        }
        return file;
    }

    static std::uint32_t align(std::uint32_t value, std::uint32_t alignment)
    {
        return (value + alignment - 1) & ~(alignment - 1);
    }
};

} // namespace lt_test
