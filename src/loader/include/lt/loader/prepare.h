#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "lt/titledb/pe.h"

namespace lt::loader {

// Versión de las reglas de preparación. Forma parte de la identidad de una copia
// preparada: si cambia, las copias guardadas dejan de valer.
inline constexpr std::uint32_t prepare_version = 3;

enum class PrepareMode : std::uint8_t {
    // Para cargarla dentro del anfitrión con el cargador de Windows: se marca como
    // biblioteca, sin punto de entrada y sin importaciones.
    library,
    // Para arrancarla como proceso: sigue siendo un ejecutable, y su única importación
    // es la biblioteca ancla, que así entra en el proceso antes que el código del juego.
    executable,
};

struct PrepareOptions {
    PrepareMode mode = PrepareMode::library;
    // Solo en modo ejecutable.
    std::string anchor_library;
    std::string anchor_symbol;
    // Sustituye los primeros bytes del punto de entrada por instrucciones de parada.
    // Solo para experimentos: la copia resultante no puede ejecutarse nunca.
    bool trap_entry = false;
    // Deja el directorio TLS de un ejecutable preparado como biblioteca, para que sea
    // Windows quien le dé almacenamiento por hilo. Solo para experimentos: Windows le
    // daría un puesto que no es el primero, y el código de un ejecutable cuenta con él.
    bool keep_tls = false;
};

// Lo que la copia preparada ya no dice y el cargador tiene que recordar.
struct PrepareReport {
    std::uint32_t entry_rva = 0;              // punto de entrada original
    std::vector<std::uint32_t> tls_callbacks; // avisos TLS que Windows ya no llamará
    std::uint32_t imports_detached = 0;       // importaciones que enlazará la capa
    bool fixed_base = false;                  // se quitó el permiso de moverla al azar
    std::vector<std::string> changes;         // para una persona
};

// Devuelve una copia del ejecutable con los cambios justos para que el cargador de
// Windows la acepte sin ejecutar nada de ella ni buscar sus bibliotecas:
//
//   - sin punto de entrada (biblioteca) y sin lista de avisos TLS; un ejecutable
//     preparado como biblioteca pierde además su directorio TLS entero, porque su
//     almacenamiento por hilo lo instala la capa (title_tls.h);
//   - sin tabla de importaciones (biblioteca) o con la del ancla (ejecutable): las
//     casillas las rellena después la capa, una por una;
//   - con base fija, para que caiga en su dirección preferida si está libre.
//
// El código y los datos no se tocan, salvo con `trap_entry`. La copia contiene bytes
// del juego: su sitio es la carpeta local.
bool prepare_image(std::span<const std::uint8_t> file, const titledb::PeImage& image, const PrepareOptions& options,
    std::vector<std::uint8_t>& out, PrepareReport& report, std::string& error);

} // namespace lt::loader
