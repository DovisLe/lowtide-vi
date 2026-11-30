#pragma once

#include <string>
#include <vector>

#include "lt/loader/import_policy.h"
#include "lt/loader/title_loader.h"

// Red: una consola sin cable. El juego solo alcanza el propio equipo.
//
// El criterio es el de la capa de referencia (cool_fox, GPL-3.0-or-later,
// `crates/victory-hle/src/modules/net.rs`): la red de Windows se usa tal cual, y lo que
// se vigila son las salidas. Conectar o enviar a otra máquina falla como falla sin red,
// los nombres que no son este equipo no se resuelven, y escuchar en todas las
// interfaces se reduce a escuchar en este equipo.
//
// Aquí además la lista de funciones de red permitidas es cerrada: una función de red
// que no esté en ella sigue denegada, en vez de pasar a Windows sin vigilar.
namespace lt::console {

// Las funciones propias: las salidas vigiladas.
std::vector<loader::OwnExport> network_exports();

// Las reglas que dejan pasar a Windows el resto de funciones de red conocidas.
std::vector<loader::ImportRule> network_rules();

// Lo que el juego ha intentado y no se le ha dejado, sin repetir: qué y adónde.
std::vector<std::string> network_blocked();

} // namespace lt::console
