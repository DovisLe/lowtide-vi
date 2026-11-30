#pragma once

// La reserva del anfitrión para el almacenamiento por hilo del juego.
//
// Este fichero se incluye en UN solo fichero fuente del ejecutable anfitrión, y ese
// fichero tiene que ser el primero de la lista de fuentes del ejecutable y no declarar
// ninguna otra variable por hilo antes: el enlazador coloca las variables por hilo en
// el orden en que las encuentra, y la reserva tiene que quedar al principio del bloque.
// Que ha quedado ahí no se da por hecho: host_tls_reserve() lo comprueba al arrancar.

#include <cstddef>
#include <cstdint>

#include <intrin.h>

#include "lt/loader/title_tls.h"

extern "C" {
extern unsigned long _tls_index; // el puesto de este ejecutable, que pone Windows
// Algo menos de 64 KiB: el almacenamiento por hilo de un juego grande ocupa unos pocos.
__declspec(thread) alignas(16) unsigned char lt_title_tls_reserve[(64 << 10) - 64] = {};
}

namespace lt::loader {

inline HostTlsReserve host_tls_reserve()
{
    HostTlsReserve reserve;
    reserve.index = _tls_index;
    auto** blocks = reinterpret_cast<unsigned char**>(__readgsqword(0x58));
    const unsigned char* block = blocks != nullptr ? blocks[_tls_index] : nullptr;
    const unsigned char* mine = lt_title_tls_reserve;
    if (block == nullptr || mine < block) {
        return reserve;
    }
    // Delante de la reserva solo puede estar el byte con el que la biblioteca de C
    // marca el principio del bloque, y el relleno hasta alinear.
    const std::size_t offset = static_cast<std::size_t>(mine - block);
    reserve.offset = offset;
    reserve.usable = _tls_index == 0 && offset <= 64;
    reserve.size = offset + sizeof(lt_title_tls_reserve);
    return reserve;
}

} // namespace lt::loader
