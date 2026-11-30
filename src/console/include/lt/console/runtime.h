#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include "lt/console/libraries.h"

// El motor de juego de la consola (`xgameruntime.dll`): usuarios, colas de tareas,
// datos del sistema y del paquete, guardados...
//
// El juego no lo importa: un trozo enlazado en él carga la biblioteca con
// LoadLibraryExW, busca las funciones `*ApiImpl` y `XErrorReport` con GetProcAddress e
// inicia. Cada llamada al motor pide después a `QueryApiImpl` un objeto de su área
// (proveedor e interfaz, dos identificadores), llama a un método y lo suelta. En este PC
// hay otro motor del mismo nombre (el de Windows para juegos de PC): sin esto el juego
// cargaba ese. Aquí la biblioteca la contesta la capa con un manejador propio; un área
// sin escribir falla su petición y la llamada devuelve ese error sin tocar el objeto.
// Comportamiento de la capa de referencia (cool_fox, GPL-3.0-or-later,
// `crates/victory-hle/src/modules/xgameruntime.rs` y los de cada área).
namespace lt::console {

// Lo que contesta las peticiones de la biblioteca (para `set_library_answerer`).
LibraryAnswerer runtime_answerer();

struct RuntimeOptions {
    std::filesystem::path title_folder;   // la del juego: su manifiesto da su identificador y su cuota
    std::filesystem::path storage_folder; // el almacenamiento local persistente, en este equipo
    wchar_t storage_drive = L'T';         // la letra con la que lo ve el juego (la de FilesOptions)
    std::filesystem::path saves_folder;   // los guardados del juego, en este equipo
    bool series_x = false;
};
void runtime_reset(const RuntimeOptions& options);

// Identificador con la forma que tiene en memoria.
struct RuntimeGuid {
    std::uint32_t a;
    std::uint16_t b;
    std::uint16_t c;
    std::uint8_t d[8];

    bool operator==(const RuntimeGuid&) const = default;
};

// Un objeto del motor como lo llama el juego: su primera palabra apunta a la tabla.
struct RuntimeObject {
    const void* const* table;
    const char* area;
};

// Una pareja (proveedor, interfaz) que el juego puede pedir, y nuestro objeto.
struct RuntimeInterface {
    RuntimeGuid provider;
    RuntimeGuid iid;
    const RuntimeObject* object;
};

// Lo que el juego ha pedido al motor, para el informe: cada pareja una vez, si se le
// dio objeto, cuántas veces y desde dónde la primera.
struct RuntimeQuery {
    RuntimeGuid provider;
    RuntimeGuid iid;
    const char* area = nullptr; // nulo: sin escribir
    unsigned long long count = 0;
    std::uint64_t caller = 0;
    double first_seconds = 0;
};
std::vector<RuntimeQuery> runtime_queries();
std::vector<std::string> runtime_notes();

// Para las pruebas: busca una función de la biblioteca como lo haría GetProcAddress.
void* runtime_function(const char* name);

} // namespace lt::console
