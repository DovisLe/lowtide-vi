// Primer fichero fuente del anfitrión, y tiene que seguir siéndolo: aquí vive la reserva
// del principio del almacenamiento por hilo, que es donde va el del juego
// (lt/loader/title_tls_reserve.h). No declarar aquí ninguna otra variable por hilo.
#include "lt/loader/title_tls_reserve.h"

#include "host.h"

namespace lt::host {

loader::HostTlsReserve tls_reserve()
{
    return loader::host_tls_reserve();
}

} // namespace lt::host
