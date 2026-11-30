#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

namespace lt::hook {

// Memoria propia pegada a un módulo: aquí vive el código puente de los ganchos y sus
// datos. Tiene que estar a menos de 2 GiB de cualquier byte del módulo, porque los
// saltos y los operandos relativos de x86-64 solo alcanzan esa distancia.
//
// Dos partes: código, que se puede ejecutar, y datos, que se pueden escribir siempre.
// El código se escribe mientras se instalan ganchos y después se sella.
class CodeZone {
public:
    struct Sizes {
        std::size_t code_bytes = std::size_t{1} << 20;
        std::size_t data_bytes = std::size_t{1} << 20;
    };

    static std::unique_ptr<CodeZone> create_near(const void* module_begin, std::size_t module_size, Sizes sizes,
        std::string& error);
    ~CodeZone();

    CodeZone(const CodeZone&) = delete;
    CodeZone& operator=(const CodeZone&) = delete;

    // nullptr si no cabe, o si la zona está sellada y se pide código. La memoria de
    // código nace llena de int3; la de datos, a cero.
    std::uint8_t* allocate_code(std::size_t size, std::size_t alignment = 16);
    std::uint8_t* allocate_data(std::size_t size, std::size_t alignment = 8);

    // Deja el código sin permiso de escritura. A partir de aquí no se reserva más código.
    bool seal();
    bool sealed() const { return sealed_; }

    std::uint8_t* base() const { return base_; }
    std::size_t size() const { return code_bytes_ + data_bytes_; }
    std::uint8_t* code_begin() const { return base_; }
    std::uint8_t* code_end() const { return base_ + code_bytes_; }
    std::size_t code_used() const { return code_used_; }
    std::size_t data_used() const { return data_used_; }

    bool contains(const void* address) const;
    bool contains_code(const void* address) const;

private:
    CodeZone() = default;

    std::uint8_t* base_ = nullptr;
    std::size_t code_bytes_ = 0;
    std::size_t data_bytes_ = 0;
    std::size_t code_used_ = 0;
    std::size_t data_used_ = 0;
    bool sealed_ = false;
};

// Cierto si un desplazamiento de 32 bits alcanza de `from` a `to`.
bool fits_rel32(std::uint64_t from, std::uint64_t to);

} // namespace lt::hook
