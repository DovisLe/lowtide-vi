#pragma once

#include <filesystem>
#include <string>
#include <vector>

#include "lt/loader/title_loader.h"

// Ficheros: la carpeta del juego es de solo lectura.
//
// Todas las funciones del juego que reciben una ruta pasan por aquí. Lo que el juego
// lee sale de su carpeta; lo que escribe, crea, borra o renombra dentro de ella va a
// una carpeta aparte (la "capa de escritura"), y al leer se mira primero ahí. Así el
// juego ve sus propios cambios y sus ficheros originales no se tocan nunca.
//
// En la consola el juego vive en una unidad propia y construye sus rutas con esa letra.
// Aquí esa unidad es la carpeta del juego, tenga o no este equipo una unidad con la
// misma letra. Las rutas sin unidad se entienden también desde la carpeta del juego.
namespace lt::console {

struct FilesOptions {
    std::filesystem::path title_root; // la carpeta del juego
    std::filesystem::path write_root; // dónde va lo que el juego escribe
    wchar_t title_drive = L'G';       // la letra con la que el juego nombra su unidad
    // El almacenamiento local persistente: en la consola, otra unidad del juego. Aquí es
    // una carpeta de este equipo (vacía: no hay) que el juego nombra con esta letra.
    std::filesystem::path storage_root;
    wchar_t storage_drive = L'T';
};

void files_reset(const FilesOptions& options);

std::vector<loader::OwnExport> files_exports();

// Dónde acaba en este equipo una ruta que da el juego, según vaya a leer o a escribir.
// `inside` dice si la ruta cae en la carpeta del juego.
std::filesystem::path files_resolve(const std::wstring& title_path, bool for_write, bool* inside = nullptr);

// Cierto si files_reset() ha recibido una carpeta de juego.
bool files_configured();

// Para una persona: qué rutas ha pedido el juego y para qué, sin repetir.
std::vector<std::string> files_notes();

} // namespace lt::console
