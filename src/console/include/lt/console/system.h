#pragma once

#include <string>
#include <vector>

#include "lt/console/memory.h"
#include "lt/loader/title_loader.h"

// Qué consola cree habitar el juego.
//
// El juego lo averigua leyendo una clave del registro del sistema. En un PC esa clave
// no dice nada y el juego se toma por el modelo grande, con sus presupuestos de memoria.
// Aquí el registro que ve el juego es nuestro: responde a esa pregunta con el modelo
// elegido y a ninguna otra, así que el juego tampoco lee nada del registro de este equipo.
namespace lt::console {

void system_reset(ConsoleModel model);

std::vector<loader::OwnExport> system_exports();

// Lo que el juego ha preguntado al registro, sin repetir, y si se le respondió.
std::vector<std::string> system_notes();

} // namespace lt::console
