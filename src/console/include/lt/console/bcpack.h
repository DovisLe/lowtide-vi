#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <vector>

// BCPack: el empaquetado sin pérdida de bloques BC1-BC7 que deshace el hardware de
// lectura de la consola. Solo se descomprime; BC2 queda fuera (ningún dato lo usa).
//
// Un flujo empaquetado no tiene cabecera: son 12 o 16 carriles rANS entrelazados; cada
// carril es una serie de trozos (byte de cabecera, longitud, contenido) codificados con
// uno de 128 modelos fijos, y un calendario fijo dice qué carril se lleva el siguiente
// byte. Los símbolos de los carriles forman un registro por bloque: dos referencias
// (a uno de los últimos 256 bloques, o a un diccionario por formato que hace de bloques
// -1 a -255) y lo que les falta a los extremos e índices para ser los del bloque.
//
// Los modelos, las tablas de rango, los códigos de control de BC7 y los diccionarios son
// constantes del formato. NO van en el repositorio: se leen al arrancar de un fichero
// (`bcpack-tables.bin`) de la carpeta local del juego, que se copia de la capa de
// referencia. Algoritmo de la capa de referencia (cool_fox, GPL-3.0-or-later,
// `crates/victory-formats/src/bcpack.rs`).
namespace lt::console::bcpack {

constexpr std::size_t models = 128;
constexpr std::size_t buckets = 9;
constexpr std::size_t dictionary_size = 255;

// Bytes exactos del fichero de tablas.
constexpr std::size_t tables_size = models * buckets * 2 + 256 + 64 + 256 + 64 + 64 + 512 * 2 +
    dictionary_size * (6 + 16 + 8 + 32 + 2 + 16 + 4 + 32 + 25 + 33 + 50 + 66);

// Extremos e índices de BC1, BC3, BC4 y BC5: valores pequeños sin signo.
struct Plain {
    std::array<std::uint8_t, 8> ep{};
    std::array<std::uint8_t, 32> ix{};
};

struct Bc6Ep {
    std::uint16_t e[4][3]{}; // extremo 0 R G B, luego 1 a 3, alineados a la izquierda y desplazados
};

struct Bc6Ix {
    std::uint8_t mode = 0;
    std::int16_t ix[16]{};
};

struct Bc7Ep {
    std::uint16_t ctrl = 0;
    std::uint16_t rows[3][8]{}; // por subconjunto: R0 R1 G0 G1 B0 B1 A0 A1, alineados a la izquierda
};

struct Bc7Ix {
    std::uint8_t bits[2]{};
    std::int16_t ix[2][16]{};
};

// Las tablas del formato, ya preparadas para descomprimir.
struct Tables {
    std::uint32_t freq[models][buckets]{};
    std::uint32_t start[models][buckets + 1]{}; // el primer hueco de cada cubo; 65536 tras el último
    std::uint8_t bucket[models][256]{};         // el cubo del primer hueco de cada ventana de 256
    std::uint64_t recip[models][buckets]{};     // techo(2^32 / frecuencia): división exacta
    std::uint8_t rank1[256]{};
    std::uint8_t rank3a[64]{};
    std::uint8_t rank3c[256]{};
    std::uint8_t rank4[64]{};
    std::uint8_t rank5[64]{};
    std::uint16_t ctrl7[512]{};
    std::vector<Plain> bc1, bc3, bc4, bc5;
    std::vector<std::pair<Bc6Ep, Bc6Ix>> bc6;
    std::vector<std::pair<Bc7Ep, Bc7Ix>> bc7;
};

// Lee y comprueba el fichero de tablas: tamaño exacto, ningún cubo vacío y cada modelo
// cubriendo justo 65536. Vacío si no vale; `why` dice por qué.
std::unique_ptr<Tables> parse_tables(std::span<const std::uint8_t> bytes, std::string& why);
std::unique_ptr<Tables> load_tables(const std::filesystem::path& file, std::string& why);

// Descomprime `source` (formato BC 1 y 3 a 7) en `destination`, cuyo tamaño da el
// número de bloques. El flujo no dice su tamaño: lo que sobre detrás se ignora; uno que
// se acaba antes es un error. Falso y `why` si no se puede.
bool decode(int bc, std::span<const std::uint8_t> source, std::span<std::uint8_t> destination, const Tables& tables,
    std::string& why);

// Para las pruebas: los carriles de un formato, sin montar los bloques.
bool decode_lanes(const Tables& tables, std::span<const std::uint8_t> widths, std::size_t per, std::size_t blocks,
    std::span<const std::uint8_t> source, std::vector<std::uint8_t>& records, std::string& why);
// Lo mismo, con la entrada pedida carril a carril (`fetch` da el byte o -1): así una
// prueba ve en qué orden toman los carriles los bytes.
bool decode_lanes_from(const Tables& tables, std::span<const std::uint8_t> widths, std::size_t per, std::size_t blocks,
    const std::function<int(std::size_t lane)>& fetch, std::vector<std::uint8_t>& records, std::string& why);

} // namespace lt::console::bcpack
