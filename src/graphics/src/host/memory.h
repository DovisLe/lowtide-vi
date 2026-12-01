// La memoria del juego vista por la tarjeta.
//
// En la consola el procesador y la tarjeta comparten una sola memoria: el juego escribe
// sus búferes (constantes, vértices, índices, tablas) donde quiere y los nombra por su
// dirección. Aquí hay dos caminos para que la tarjeta lea esos bytes:
//
// - en su sitio: la memoria del juego que está en lotes de páginas se abre, el lote
//   entero, como un montón de Direct3D 12 con un búfer encima. La tarjeta lee y escribe
//   los mismos bytes que el juego; nada se copia, nada se vigila, y lo que el juego
//   escriba después lo ve la tarjeta sin que nadie avise. Medido en una RTX 2080 SUPER:
//   abrir un lote fija su memoria en la RAM de golpe (2 GiB en 230 ms);
// - copia pasajera: lo que no está en un lote abierto (o no va seguido dentro de él) se
//   copia a un búfer de subida que dura hasta que la tarjeta termina lo enviado. Se
//   cuenta aparte: es lo que queda por pasar al primer camino.
#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include <d3d12.h>
#include <wrl/client.h>

namespace lt::graphics::host {

// Dónde cae una dirección del juego dentro de un lote de páginas (lo sabe la capa de
// consola; el anfitrión la conecta).
struct Located {
    std::uint64_t lot = 0;
    void* section = nullptr;
    std::uint64_t lot_bytes = 0;
    std::uint64_t offset = 0;
    std::uint64_t run = 0;
    bool openable = false;
};
using Locator = bool (*)(std::uint64_t address, Located& out);
void set_locator(Locator locator);

// Unos bytes del juego tal como los ve la tarjeta.
struct Place {
    ID3D12Resource* buffer = nullptr;
    std::uint64_t offset = 0;
    D3D12_GPU_VIRTUAL_ADDRESS address = 0;
    bool in_place = false;
};

class CardMemory {
public:
    void start(ID3D12Device* device);
    void stop();

    // Los bytes [address, address + size) del juego. Falso si no son legibles.
    bool view(std::uint64_t address, std::uint64_t size, Place& out);
    // Lo mismo, pero siempre por copia: para lo que Direct3D de PC no admite en su
    // sitio (las constantes tienen que empezar en un múltiplo de 256 y el juego, que
    // viene de una consola sin esa regla, las pone donde quiere).
    // `multiple`: la copia empieza en un múltiplo de ese número de bytes dentro de su
    // búfer (lo que pide una vista de elementos de ese tamaño).
    bool copy(std::uint64_t address, std::uint64_t size, Place& out, std::uint64_t multiple = 1);
    // Sitio pasajero para bytes nuestros (tablas auxiliares, constantes compuestas).
    bool scratch(std::uint64_t size, Place& out, void*& mapped);
    // La tarjeta ha terminado todo lo enviado: las copias pasajeras se pueden reutilizar.
    void finished();

    std::vector<std::string> summary() const;

private:
    struct Lot {
        Microsoft::WRL::ComPtr<ID3D12Heap> heap;
        Microsoft::WRL::ComPtr<ID3D12Resource> buffer;
        D3D12_GPU_VIRTUAL_ADDRESS address = 0;
        bool failed = false;
    };
    struct Block {
        Microsoft::WRL::ComPtr<ID3D12Resource> buffer;
        std::uint8_t* mapped = nullptr;
        D3D12_GPU_VIRTUAL_ADDRESS address = 0;
        std::uint64_t size = 0;
    };

    Lot* lot_for(const Located& where);
    bool take(std::uint64_t size, Place& out, void*& mapped);

    Microsoft::WRL::ComPtr<ID3D12Device> device_;
    Microsoft::WRL::ComPtr<ID3D12Device3> device3_;
    std::map<std::uint64_t, Lot> lots_;
    std::vector<Block> blocks_;
    std::size_t block_ = 0;      // el bloque del que se está repartiendo
    std::uint64_t block_used_ = 0;

    std::uint64_t lots_opened_ = 0;
    std::uint64_t lots_failed_ = 0;
    std::uint64_t lot_bytes_ = 0;
    double lot_ms_ = 0;
    std::uint64_t views_in_place_ = 0;
    std::uint64_t bytes_in_place_ = 0;
    std::uint64_t views_copied_ = 0;
    std::uint64_t bytes_copied_ = 0;
    std::uint64_t views_unreadable_ = 0;
    std::uint64_t copied_no_lot_ = 0;      // la dirección no está en ningún lote
    std::uint64_t copied_not_openable_ = 0; // el lote no se pudo abrir
    std::uint64_t copied_split_ = 0;        // en el lote, pero no va seguido
    std::uint64_t copied_unaligned_ = 0;    // legible en su sitio, pero mal alineada para PC
    std::uint64_t block_bytes_ = 0;
};

} // namespace lt::graphics::host
