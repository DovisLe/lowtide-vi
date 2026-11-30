#pragma once

#include <filesystem>
#include <string>
#include <vector>

#include "lt/loader/title_loader.h"

// El port del apartado gráfico: funciones del motor del juego sustituidas por versiones
// nuestras.
//
// Aquí solo va el mecanismo. Todo lo que depende de una versión concreta del juego (en
// qué función se engancha, dónde está cada campo de sus estructuras, qué bits lleva cada
// palabra) se lee de un fichero de la carpeta local, que no entra en el repositorio. Sin
// ese fichero no se sustituye nada.
//
// Cada sustitución tiene dos modos. En «comprobar» el juego sigue usando su función y la
// nuestra se ejecuta al lado, sin tocar nada, para comparar los resultados. En
// «sustituir» solo se ejecuta la nuestra.
namespace lt::port {

enum class Mode {
    off,
    verify,
    replace,
};

struct Options {
    Mode mode = Mode::off;
    std::filesystem::path layout; // el fichero local con la forma de las estructuras del juego
};

// Engancha las sustituciones. Hay que llamarla antes de sellar el título. Devuelve falso
// si falta algo (el fichero, un campo, una función con nombre), y lo dice en `error`.
bool install(loader::LoadedTitle& title, const Options& options, std::string& error);

// Lo que ha pasado por cada sustitución, una frase por línea.
std::vector<std::string> summary();

} // namespace lt::port
