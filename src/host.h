#pragma once

#include <filesystem>
#include <string>

#include "lt/loader/title_tls.h"

namespace lt::host {

struct RunOptions {
    std::filesystem::path executable;
    std::filesystem::path local;
    bool rewrite_instructions = true;
    unsigned seconds = 30; // cuánto se le deja correr antes de pararlo e informar
    // En vez de parar en la primera función sin implementar, la anota, le devuelve un
    // cero al juego y sigue. Sirve para ver de una pasada qué pide el arranque; lo que
    // pase después de un cero inventado ya no es de fiar.
    bool keep_going = false;
    // Qué consola se le dice al juego que es. El modelo pequeño pide bastante menos
    // memoria; el grande es lo que el juego supone si nadie le dice nada.
    bool series_x = false;
    // Sustituciones de funciones del motor: 0 ninguna, 1 comprobar (la nuestra al lado de
    // la del juego, comparando), 2 sustituir. Necesitan el fichero de formas local.
    int port = 0;
    // Pone la tarjeta de verdad debajo del dispositivo gráfico: lo que el juego borra y
    // presenta llega a su ventana. Sin esto el dispositivo solo escucha.
    bool draw = false;
    // Teclas guionizadas para el mando de teclado ("<segundos>:<tecla>,..."), contadas
    // desde el arranque; vacío, ninguna.
    std::string keys;
};

// Carga el juego y le da el control. Vuelve cuando el juego termina; si se para en una
// función sin implementar, falla o agota el tiempo, informa y termina el proceso.
int command_run(const RunOptions& options);

// El principio del almacenamiento por hilo del anfitrión, apartado para el juego.
loader::HostTlsReserve tls_reserve();

} // namespace lt::host
