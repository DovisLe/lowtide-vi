#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include "lt/loader/title_loader.h"

// Lectura rápida de disco (`XCRDAPI.dll`): una fábrica que abre ficheros y crea colas de
// peticiones y tablas de estado que el juego consulta.
//
// Qué espera el juego (qué funciones de cada objeto llama, cómo es una petición, cuándo
// se da por terminada) está tomado de la capa de referencia (cool_fox,
// GPL-3.0-or-later, `crates/victory-hle/src/modules/dstorage.rs`). El reparto del
// trabajo entre hilos es más simple aquí: las peticiones corren en paralelo y lo que se
// mantiene en orden, como allí, es cuándo se da cada una por terminada.
namespace lt::console {

struct StorageOptions {
    // La carpeta del juego. Los ficheros se abren desde aquí y solo para leer.
    std::filesystem::path root;
    unsigned workers = 0; // 0: según los núcleos del equipo
    // Las tablas del formato de texturas empaquetadas (BCPack), fuera del repositorio
    // (ver bcpack.h). Vacío o un fichero que no vale: esas peticiones fallan, y se dice.
    std::filesystem::path bcpack_tables;
};

// Antes de cargar el juego. Cierra lo que hubiera de una carga anterior.
void storage_reset(const StorageOptions& options);

std::vector<loader::OwnExport> storage_exports();

struct StorageTotals {
    std::uint64_t files_opened = 0;
    std::uint64_t files_missing = 0;
    std::uint64_t requests = 0;
    std::uint64_t requests_failed = 0;
    std::uint64_t bytes_read = 0;    // del disco
    std::uint64_t bytes_written = 0; // al destino, ya descomprimidos
    std::uint64_t queues = 0;
};

StorageTotals storage_totals();

// Para una persona: ficheros abiertos o no encontrados, peticiones fallidas y funciones
// de estos objetos que el juego ha llamado y todavía no existen. Sin repetir.
std::vector<std::string> storage_notes();

// Carga (o quita, con una ruta vacía) las tablas de BCPack. Falso si no valen.
bool storage_use_bcpack_tables(const std::filesystem::path& file);

// Si hay tablas de BCPack cargadas; si no, `why` dice por qué.
bool storage_bcpack_ready(std::string& why);

// Dónde busca la capa un fichero que el juego nombra así.
std::filesystem::path storage_resolve(const std::wstring& title_path);

} // namespace lt::console
