#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

#include "lt/loader/title_loader.h"

// Almacenamiento por hilo del juego.
//
// Un ejecutable siempre recibe el primer puesto de la tabla de almacenamiento por hilo
// de su proceso, y el compilador lo aprovecha: parte del código del juego lee ese
// puesto sin mirar su número. Dentro del anfitrión el primer puesto es del anfitrión,
// así que es el anfitrión quien le deja sitio: aparta el principio de su propio bloque
// por hilo, y el cargador pone ahí lo del juego y le dice al juego que su número es
// ese.
namespace lt::loader {

// El trozo del bloque por hilo del anfitrión que queda para el juego: desde el byte 0
// hasta `size`. Lo calcula `host_tls_reserve()` (title_tls_reserve.h).
struct HostTlsReserve {
    std::uint32_t index = 0; // puesto del anfitrión en la tabla; tiene que ser el 0
    std::size_t size = 0;    // bytes libres desde el principio de su bloque
    std::size_t offset = 0;  // dónde empieza la reserva dentro del bloque: casi al principio
    bool usable = false;     // la reserva está donde tiene que estar
};

// Pone el almacenamiento por hilo del juego en la reserva del anfitrión: comprueba que
// cabe, le escribe al juego su número de puesto y copia su plantilla en el bloque de
// cada hilo que ya existe. Después hay que llamar a title_tls_thread_started() en cada
// hilo nuevo antes de que ejecute nada del juego.
bool install_title_tls(const LoadedModule& title, const HostTlsReserve& reserve, std::string& error);

// Copia la plantilla del juego en el bloque del hilo que llama. No hace nada si no hay
// almacenamiento del juego instalado.
void title_tls_thread_started();

bool title_tls_installed();

} // namespace lt::loader
