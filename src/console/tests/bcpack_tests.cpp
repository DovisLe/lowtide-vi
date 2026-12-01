// Pruebas de BCPack sin datos del juego: tablas hechas aquí (modelos uniformes) y flujos
// codificados aquí. Si se le pasa la ruta del fichero de tablas de verdad y existe,
// también lo lee y lo comprueba; si no está, lo dice y sigue.
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <string>
#include <vector>

#include "check.h"
#include "lt/console/bcpack.h"

using namespace lt::console;

namespace {

constexpr std::uint32_t low = 1u << 24;

// Tablas nuestras: modelos uniformes, rangos idénticos, un código de BC7 (el 0, modo 6)
// y diccionarios vacíos.
std::vector<std::uint8_t> synthetic_tables()
{
    std::vector<std::uint8_t> t;
    const auto u16 = [&t](std::uint16_t v) {
        t.push_back(static_cast<std::uint8_t>(v));
        t.push_back(static_cast<std::uint8_t>(v >> 8));
    };
    for (std::size_t m = 0; m < bcpack::models; ++m) {
        const std::size_t g = m / 16;
        for (std::size_t b = 0; b < bcpack::buckets; ++b) {
            u16(b < g + 2 ? static_cast<std::uint16_t>(1u << (15 - g)) : 0);
        }
    }
    for (int v = 0; v < 256; ++v) {
        t.push_back(static_cast<std::uint8_t>(v & 0x77)); // rango de BC1
    }
    for (int v = 0; v < 64; ++v) {
        t.push_back(static_cast<std::uint8_t>(v)); // BC3, alfa
    }
    for (int v = 0; v < 256; ++v) {
        t.push_back(static_cast<std::uint8_t>(v)); // BC3, color
    }
    for (int v = 0; v < 64; ++v) {
        t.push_back(static_cast<std::uint8_t>((v & 7) | ((v >> 3) << 4))); // BC4: 3 bits bajos y los 3 siguientes
    }
    for (int v = 0; v < 64; ++v) {
        t.push_back(static_cast<std::uint8_t>(v)); // BC5
    }
    for (int code = 0; code < 512; ++code) {
        u16(code == 0 ? 0x46 : 0); // código 0: modo 6, un subconjunto
    }
    t.resize(bcpack::tables_size, 0);
    return t;
}

// Los símbolos de un carril como un trozo: modelo uniforme, rANS desde 2^24, sin
// reinicio, así que el carril se queda en 2^24 al acabar.
std::vector<std::uint8_t> fragment(std::uint8_t width, const std::vector<std::uint8_t>& symbols)
{
    const std::uint32_t f = 1u << (15 - width);
    std::uint32_t x = low;
    std::vector<std::uint8_t> bytes;
    for (auto it = symbols.rbegin(); it != symbols.rend(); ++it) {
        const std::uint32_t s = *it;
        const std::uint32_t freq = s == 0 ? f - 1 : f;
        const std::uint32_t start = s == 0 ? 1 : s * f;
        while (x >= (freq << 16)) {
            bytes.push_back(static_cast<std::uint8_t>(x));
            x >>= 8;
        }
        x = ((x / freq) << 16) + x % freq + start;
    }
    for (int k = 0; k < 4; ++k) {
        bytes.push_back(static_cast<std::uint8_t>(x >> (8 * k)));
    }
    std::vector<std::uint8_t> reversed(bytes.rbegin(), bytes.rend());
    std::vector<std::uint8_t> out{0};
    if (reversed.size() > 256) {
        out[0] |= 0x20;
        const std::size_t n = reversed.size() - 257;
        out.push_back(static_cast<std::uint8_t>(n));
        out.push_back(static_cast<std::uint8_t>(n >> 8));
    } else {
        out.push_back(static_cast<std::uint8_t>(reversed.size() - 1));
    }
    out.insert(out.end(), reversed.begin(), reversed.end());
    return out;
}

// Entrelaza los trozos de los carriles como los toma el descompresor. Un carril que ya
// acabó sigue pidiendo: un trozo de relleno (dos bytes de contenido) lo deja en 2^24 con
// un byte recibido, y ahí se queda para siempre.
std::vector<std::uint8_t> stream(const bcpack::Tables& t, const std::vector<std::uint8_t>& widths, std::size_t per,
    const std::vector<std::vector<std::uint8_t>>& records)
{
    std::vector<std::deque<std::uint8_t>> queues(widths.size());
    for (std::size_t j = 0; j < widths.size(); ++j) {
        std::vector<std::uint8_t> symbols;
        for (const auto& record : records) {
            symbols.insert(symbols.end(), record.begin() + static_cast<std::ptrdiff_t>(j * per),
                record.begin() + static_cast<std::ptrdiff_t>(j * per + per));
        }
        std::vector<std::uint8_t> bytes = fragment(widths[j], symbols);
        bytes.insert(bytes.end(), {0, 1, 0, 0});
        queues[j].assign(bytes.begin(), bytes.end());
    }
    std::vector<std::uint8_t> out;
    bool overrun = false;
    const auto fetch = [&](std::size_t lane) -> int {
        if (queues[lane].empty()) {
            overrun = true;
            return -1;
        }
        const std::uint8_t b = queues[lane].front();
        queues[lane].pop_front();
        out.push_back(b);
        return b;
    };
    std::vector<std::uint8_t> check;
    std::string why;
    const bool ok = bcpack::decode_lanes_from(t, widths, per, records.size(), fetch, check, why);
    std::vector<std::uint8_t> all;
    for (const auto& record : records) {
        all.insert(all.end(), record.begin(), record.end());
    }
    LT_CHECK(ok && !overrun && check == all);
    return out;
}

const std::vector<std::uint8_t> bc4_lanes = {7, 7, 7, 7, 5, 5, 5, 5, 5, 5, 5, 5};

std::uint8_t zigzag(int v)
{
    return static_cast<std::uint8_t>(v >= 0 ? 2 * v : -2 * v - 1);
}

std::uint64_t seed_step(std::uint64_t& seed)
{
    seed ^= seed << 13;
    seed ^= seed >> 7;
    seed ^= seed << 17;
    return seed;
}

void test_bc4(const bcpack::Tables& t)
{
    std::puts("-- BC4 con y sin referencias");
    // Bloque 0: extremos 10 y -3 (más 128 al guardarse), índices p -> p & 7.
    std::vector<std::uint8_t> b0 = {0, 0, zigzag(10), zigzag(-3)};
    for (int k = 0; k < 8; ++k) {
        b0.push_back(static_cast<std::uint8_t>(((2 * k) & 7) | (((2 * k + 1) & 7) << 3)));
    }
    // El bloque 1 se apoya en el 0 para todo: extremos +1, +1; índices +1.
    std::vector<std::uint8_t> b1 = {0, 1, zigzag(1), zigzag(1)};
    for (int k = 0; k < 8; ++k) {
        b1.push_back(1 | (1 << 3));
    }
    const std::vector<std::uint8_t> src = stream(t, bc4_lanes, 1, {b0, b1});
    std::uint8_t dst[16] = {};
    std::string why;
    LT_CHECK(bcpack::decode(4, src, dst, t, why));
    static constexpr std::uint64_t code[8] = {0, 2, 3, 4, 5, 6, 7, 1};
    const auto block = [](std::uint8_t e0, std::uint8_t e1, int add) {
        std::uint64_t bits = 0;
        for (int p = 0; p < 16; ++p) {
            bits |= code[(p + add) & 7] << (16 + 3 * p);
        }
        return std::uint64_t{e0} | (std::uint64_t{e1} << 8) | bits;
    };
    std::uint64_t first = 0;
    std::uint64_t second = 0;
    std::memcpy(&first, dst, 8);
    std::memcpy(&second, dst + 8, 8);
    LT_CHECK_EQ(first, block(138, 125, 0));
    LT_CHECK_EQ(second, block(139, 126, 1));
}

void test_long_fragments(const bcpack::Tables& t)
{
    std::puts("-- trozos largos y orden del calendario");
    std::vector<std::vector<std::uint8_t>> records;
    for (std::uint32_t i = 0; i < 400; ++i) {
        std::vector<std::uint8_t> r = {0, 0, static_cast<std::uint8_t>(i * 7), static_cast<std::uint8_t>(i * 13)};
        for (std::uint32_t k = 0; k < 8; ++k) {
            r.push_back(static_cast<std::uint8_t>((i + k) * 5 % 64));
        }
        records.push_back(r);
    }
    const std::vector<std::uint8_t> src = stream(t, bc4_lanes, 1, records);
    std::vector<std::uint8_t> got;
    std::string why;
    LT_CHECK(bcpack::decode_lanes(t, bc4_lanes, 1, records.size(), src, got, why));
    std::vector<std::uint8_t> all;
    for (const auto& r : records) {
        all.insert(all.end(), r.begin(), r.end());
    }
    LT_CHECK(got == all);
}

void test_bc7(const bcpack::Tables& t)
{
    std::puts("-- BC7, modo 6");
    // Código 0 -> modo 6; extremos R de 8 bits (bit p abajo), G B A de 7 bits.
    std::vector<std::uint8_t> s(32, 0);
    s[4] = zigzag(0x55); // R0 = 0x55: campo 0x2a, bit p 1
    s[5] = zigzag(-1);   // R1 = 0xff
    s[6] = zigzag(3);
    s[10] = zigzag(0x7f >> 1);
    const std::vector<std::uint8_t> src = stream(t, {3, 3, 7, 7, 7, 7, 7, 6, 6, 4, 5, 7, 7, 7, 7, 4}, 2, {s});
    std::uint8_t dst[16] = {};
    std::string why;
    LT_CHECK(bcpack::decode(7, src, dst, t, why));
    // Lo esperado, escrito bit a bit: modo, R0 R1 G0 G1 B0 B1 A0 A1 (7 bits), bits p.
    std::uint8_t want[16] = {};
    unsigned at = 0;
    const auto put = [&](std::uint32_t value, unsigned n) {
        for (unsigned k = 0; k < n; ++k, ++at) {
            if ((value >> k) & 1) {
                want[at / 8] = static_cast<std::uint8_t>(want[at / 8] | (1u << (at % 8)));
            }
        }
    };
    put(1u << 6, 7);
    for (const std::uint32_t v : {0x2au, 0x7fu, 3u, 0u, 0u, 0u, 0x3fu, 0u}) {
        put(v, 7);
    }
    put(1, 1);
    put(1, 1);
    LT_CHECK(std::memcmp(dst, want, 16) == 0);
}

void test_malformed(const bcpack::Tables& t)
{
    std::puts("-- entradas que no valen");
    std::vector<std::vector<std::uint8_t>> records;
    for (std::uint8_t i = 0; i < 64; ++i) {
        records.push_back({0, 0, i, i, 1, 2, 3, 4, 5, 6, 7, 8});
    }
    const std::vector<std::uint8_t> src = stream(t, bc4_lanes, 1, records);
    std::vector<std::uint8_t> dst(64 * 8);
    std::string why;
    LT_CHECK(bcpack::decode(4, src, dst, t, why));
    // Cortado.
    LT_CHECK(!bcpack::decode(4, std::span(src).first(src.size() / 2), dst, t, why));
    // Cabeceras que prometen más contenido del que hay.
    std::vector<std::uint8_t> headers(8, 0x30);
    headers.insert(headers.end(), 8, 0xff);
    LT_CHECK(!bcpack::decode(4, headers, std::span(dst).first(8), t, why));
    LT_CHECK(!bcpack::decode(4, {}, dst, t, why));
    // Destino que no es de bloques enteros, vacío, o con más bloques de los que hay.
    LT_CHECK(!bcpack::decode(4, src, std::span(dst).first(12), t, why));
    LT_CHECK(!bcpack::decode(4, src, std::span<std::uint8_t>(), t, why));
    std::vector<std::uint8_t> more(65 * 8);
    LT_CHECK(!bcpack::decode(4, src, more, t, why));
    // Formato sin escribir, tablas que no valen.
    LT_CHECK(!bcpack::decode(2, src, dst, t, why));
    const std::vector<std::uint8_t> small(16, 0);
    LT_CHECK(bcpack::parse_tables(small, why) == nullptr);
    std::vector<std::uint8_t> no_tiling = synthetic_tables();
    no_tiling[0] = 1;
    LT_CHECK(bcpack::parse_tables(no_tiling, why) == nullptr);
}

void test_noise(const bcpack::Tables& t)
{
    std::puts("-- ruido");
    std::uint64_t seed = 2685821657736338717ull;
    std::string why;
    for (std::size_t round = 0; round < 300; ++round) {
        std::vector<std::uint8_t> src(round * 7 % 900);
        for (std::uint8_t& b : src) {
            b = static_cast<std::uint8_t>(seed_step(seed));
        }
        for (const int bc : {1, 3, 4, 5, 6, 7}) {
            std::vector<std::uint8_t> dst(16 * (1 + round % 40));
            bcpack::decode(bc, src, dst, t, why); // no debe romper nada
        }
    }
    LT_CHECK(true);
}

void test_layouts(const bcpack::Tables& t)
{
    std::puts("-- todos los carriles de todos los formatos");
    const std::vector<std::pair<std::vector<std::uint8_t>, std::size_t>> layouts = {
        {{7, 7, 4, 5, 4, 4, 5, 4, 7, 7, 7, 7}, 1},
        {{3, 3, 7, 5, 5, 5, 5, 4, 5, 4, 7, 7}, 2},
        {bc4_lanes, 1},
        {{3, 3, 7, 7, 5, 5, 5, 5, 5, 5, 5, 5}, 2},
        {{3, 3, 7, 7, 7, 4, 4, 4, 5, 5, 5, 7, 7, 7, 7, 4}, 2},
        {{3, 3, 7, 7, 7, 7, 7, 6, 6, 4, 5, 7, 7, 7, 7, 4}, 2},
    };
    std::uint64_t seed = 11400714819323198485ull;
    for (const auto& [widths, per] : layouts) {
        for (const std::size_t blocks : {1, 2, 17, 300}) {
            std::vector<std::vector<std::uint8_t>> records(blocks);
            for (auto& r : records) {
                for (std::size_t k = 0; k < widths.size() * per; ++k) {
                    const std::uint32_t alphabet = 1u << (widths[k / per] + 1);
                    r.push_back(static_cast<std::uint8_t>(seed_step(seed) % alphabet));
                }
            }
            const std::vector<std::uint8_t> src = stream(t, widths, per, records);
            std::vector<std::uint8_t> got;
            std::string why;
            LT_CHECK(bcpack::decode_lanes(t, widths, per, blocks, src, got, why));
            std::vector<std::uint8_t> all;
            for (const auto& r : records) {
                all.insert(all.end(), r.begin(), r.end());
            }
            LT_CHECK(got == all);
        }
    }
}

// El fichero de tablas de verdad, si se dio y existe: se lee, cada ventana da el cubo
// que da recorrer los comienzos, y las entradas del diccionario de BC7 cuadran.
void test_real_tables(const char* path)
{
    std::puts("-- tablas de verdad");
    std::string why;
    std::unique_ptr<bcpack::Tables> t = path != nullptr ? bcpack::load_tables(path, why) : nullptr;
    if (t == nullptr) {
        std::printf("   se salta: %s\n", path == nullptr ? "no se dio ruta" : why.c_str());
        return;
    }
    for (std::size_t m = 0; m < bcpack::models; ++m) {
        for (std::uint32_t slot = 0; slot < (1u << 16); slot += 37) {
            std::size_t scan = 0;
            for (std::size_t b = 1; b <= bcpack::buckets; ++b) {
                scan += t->start[m][b] <= slot ? 1 : 0;
            }
            std::size_t b = t->bucket[m][slot >> 8];
            while (t->start[m][b + 1] <= slot) {
                ++b;
            }
            if (b != scan) {
                LT_CHECK(b == scan);
                return;
            }
        }
    }
    bool aligned = true;
    for (const auto& [ep, ix] : t->bc7) {
        bool rest_zero = true;
        for (const std::int16_t v : ix.ix[1]) {
            rest_zero = rest_zero && v == 0;
        }
        const bool anchor = ix.bits[0] > 0 && ix.ix[0][0] >= 0 && ix.ix[0][0] < (1 << (ix.bits[0] - 1));
        aligned = aligned && (ix.bits[1] != 0 || rest_zero) && anchor;
    }
    LT_CHECK(aligned);
}

} // namespace

int main(int argc, char** argv)
{
    std::string why;
    const std::vector<std::uint8_t> bytes = synthetic_tables();
    const std::unique_ptr<bcpack::Tables> t = bcpack::parse_tables(bytes, why);
    LT_CHECK(t != nullptr);
    if (t != nullptr) {
        test_bc4(*t);
        test_long_fragments(*t);
        test_bc7(*t);
        test_malformed(*t);
        test_noise(*t);
        test_layouts(*t);
    }
    test_real_tables(argc > 1 ? argv[1] : nullptr);
    return lt_test::finish("lt_bcpack");
}
