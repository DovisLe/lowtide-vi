// BCPack: ver la cabecera. Traducción del algoritmo de la capa de referencia (cool_fox,
// `crates/victory-formats/src/bcpack.rs`); las tablas se leen de fuera.
#include "lt/console/bcpack.h"

#include <algorithm>
#include <fstream>
#include <iterator>

namespace lt::console::bcpack {

namespace {

constexpr std::size_t history_size = 256;
constexpr std::uint32_t low = 1u << 24; // rANS: se descomprime por encima, se lee por debajo
constexpr int round_bytes = 8;          // bytes de entrada por vuelta del calendario

struct Reader {
    std::span<const std::uint8_t> bytes;
    std::size_t at = 0;

    std::uint8_t u8() { return at < bytes.size() ? bytes[at++] : 0; }
    std::uint16_t u16()
    {
        const std::uint8_t a = u8();
        const std::uint8_t b = u8();
        return static_cast<std::uint16_t>(a | (b << 8));
    }
    template <std::size_t N>
    void copy(std::uint8_t (&out)[N])
    {
        for (std::uint8_t& value : out) {
            value = u8();
        }
    }
};

// --- carriles ------------------------------------------------------------------------------

struct Lane {
    std::uint8_t width = 0; // bits del símbolo - 1 con el alfabeto entero
    std::uint8_t phase = 0; // 0 cabecera, 1 longitud (byte bajo), 2 byte alto, 3 contenido
    bool is_long = false;
    bool reset = false;
    std::uint8_t model = 0;
    bool need = false;
    int latch = -1; // byte recibido y sin usar, o -1
    int out = -1;   // símbolo sin entregar, o -1
    bool stalled = false;
    std::uint32_t x = 0;
    std::uint32_t left = 0;
};

// El cubo que tiene `slot`: el último cuyo comienzo está en él o antes.
std::size_t bucket_of(const Tables& t, std::uint8_t model, std::uint32_t slot)
{
    const std::uint32_t* start = t.start[model];
    std::size_t b = t.bucket[model][slot >> 8];
    while (start[b + 1] <= slot) {
        ++b;
    }
    return b;
}

// Un paso: tomar el byte recibido (cabecera, longitud o contenido) y descomprimir como
// mucho un símbolo.
void step(Lane& lane, const Tables& t)
{
    if (lane.phase != 3) {
        if (lane.latch < 0) {
            return;
        }
        const auto b = static_cast<std::uint8_t>(lane.latch);
        lane.latch = -1;
        lane.need = true;
        switch (lane.phase) {
        case 0: {
            // Los dos bits altos encogen el alfabeto; el ancho es al menos 3.
            const auto group = static_cast<std::uint8_t>(lane.width - (b >> 6));
            lane.model = static_cast<std::uint8_t>(group * 16 + (b & 15));
            lane.reset = (b & 0x10) != 0;
            lane.is_long = (b & 0x20) != 0;
            lane.left = 0;
            lane.phase = 1;
            break;
        }
        case 1:
            if (lane.is_long) {
                lane.left = b;
                lane.phase = 2;
            } else {
                lane.left = std::uint32_t{b} + 1;
                lane.phase = 3;
            }
            break;
        default:
            lane.left = ((std::uint32_t{b} << 8) | lane.left) + 257;
            lane.phase = 3;
            break;
        }
        return;
    }
    std::uint32_t x = lane.x;
    if (x < low && lane.latch >= 0) {
        lane.left -= 1;
        x = (x << 8) | static_cast<std::uint32_t>(lane.latch);
        lane.latch = -1;
    }
    lane.need = lane.left != 0 && lane.latch < 0;
    if (x > low) {
        const std::uint32_t* freq = t.freq[lane.model];
        const std::uint32_t* start = t.start[lane.model];
        const std::uint32_t slot = x & 0xffff;
        const std::size_t b = bucket_of(t, lane.model, slot);
        // El cubo 0 tiene el símbolo 0, dueño de los huecos 1 .. f[0] - 1 (el 0 no se usa).
        // El cubo b > 0 tiene 2^(b-1) símbolos de frecuencia f[b] desde start[b].
        std::uint32_t symbol = 0;
        std::uint32_t f = 0;
        std::uint32_t rem = 0;
        if (b == 0) {
            f = freq[0] - 1;
            rem = slot - 1;
        } else {
            const std::uint32_t offset = slot - start[b];
            const auto q = static_cast<std::uint32_t>((std::uint64_t{offset} * t.recip[lane.model][b]) >> 32);
            symbol = (1u << (b - 1)) + q;
            f = freq[b];
            rem = offset - q * freq[b];
        }
        lane.x = (x >> 16) * f + rem;
        lane.out = static_cast<std::uint8_t>(symbol);
    } else if (lane.left != 0) {
        // Justo en 2^24 el carril ni lee ni descomprime más; solo le pasa al que ya acabó.
        lane.x = x;
    } else {
        // El trozo acaba; un byte leído en este paso no llega al estado que sigue.
        lane.phase = 0;
        lane.need = lane.latch < 0;
        if (lane.reset) {
            lane.x = 0;
        }
    }
}

// Descomprime `per` símbolos por bloque en cada carril, en `records` (un registro de
// `widths.size() * per` símbolos por bloque), tomando la entrada en el orden del
// calendario: en cada vuelta los carriles dan un paso por orden y se llevan como mucho 8
// bytes entre todos.
template <typename Fetch>
bool run_lanes(const Tables& t, std::span<const std::uint8_t> widths, std::size_t per, std::size_t blocks, Fetch fetch,
    std::uint8_t* records, std::string& why)
{
    Lane lanes[16];
    const std::size_t count = widths.size();
    for (std::size_t j = 0; j < count; ++j) {
        lanes[j].width = widths[j];
        lanes[j].need = true;
    }
    const std::size_t stride = count * per;
    const std::uint32_t full = (1u << count) - 1;
    std::size_t pos = 0;
    std::uint32_t done = 0;
    int idle = 0;
    std::size_t at = 0; // dónde va el símbolo `pos` del carril 0; el del carril j, per * j más allá
    while (pos < blocks * per) {
        int taken = 0;
        bool moved = false;
        for (std::size_t j = 0; j < count; ++j) {
            Lane& lane = lanes[j];
            const std::uint32_t bit = 1u << j;
            const int before = taken;
            if (!lane.stalled) {
                step(lane, t);
            }
            const bool waiting = lane.out >= 0 && (done & bit) != 0;
            if (lane.need && !waiting && taken < round_bytes) {
                // Pasado el final no llega nada; en un flujo bueno solo piden los que acabaron.
                const int b = fetch(j);
                if (b >= 0) {
                    lane.latch = b;
                    ++taken;
                }
            }
            lane.stalled = (lane.need && before >= round_bytes) || waiting;
            if (!lane.stalled && lane.out >= 0) {
                records[at + j * per] = static_cast<std::uint8_t>(lane.out);
                lane.out = -1;
                done |= bit;
                moved = true;
            }
        }
        if (done == full) {
            ++pos;
            at += pos % per == 0 ? stride - per + 1 : 1;
            done = 0;
            moved = true;
        }
        // Ni se lee ni se entrega nada en unas vueltas: ningún carril puede seguir.
        idle = taken > 0 || moved ? 0 : idle + 1;
        if (idle > 3) {
            why = "el flujo se acaba antes de tiempo o está dañado";
            return false;
        }
    }
    return true;
}

// --- bloques -------------------------------------------------------------------------------

// Dos símbolos de 4 bits, el primero en los bits pares.
std::uint8_t interleave(std::uint8_t a, std::uint8_t b)
{
    const auto spread = [](std::uint8_t v) {
        std::uint8_t out = 0;
        for (int k = 0; k < 4; ++k) {
            out = static_cast<std::uint8_t>(out | (((v >> k) & 1) << (2 * k)));
        }
        return out;
    };
    return static_cast<std::uint8_t>(spread(a) | (spread(b) << 1));
}

// Las referencias de extremos e índices del registro.
void references(const std::uint8_t* s, bool paired, std::size_t& ep_ref, std::size_t& ix_ref)
{
    const std::uint8_t d = paired ? interleave(s[0], s[1]) : s[0];
    const std::uint8_t ix = paired ? interleave(s[2], s[3]) : s[1];
    const auto delta = static_cast<std::uint8_t>((d >> 1) ^ static_cast<std::uint8_t>(-(d & 1)));
    ep_ref = static_cast<std::uint8_t>(ix + delta);
    ix_ref = ix;
}

// La referencia `r` del bloque `i`: 0 ninguna; si no, `r` bloques atrás, y antes del
// primero, el diccionario.
template <typename T>
const T& pick(std::size_t i, std::size_t r, const std::vector<T>& history, const std::vector<T>& dictionary, const T& zero)
{
    if (r == 0) {
        return zero;
    }
    if (r <= i) {
        return history[(i - r) % history_size];
    }
    return dictionary[r - i - 1];
}

// Diferencia en zigzag (0, -1, 1, -2...) módulo 2^bits.
std::uint8_t zz(std::uint8_t v, unsigned bits)
{
    const auto mask = static_cast<std::uint8_t>((1u << bits) - 1);
    return static_cast<std::uint8_t>(((v >> 1) ^ ((v & 1) != 0 ? mask : 0)) & mask);
}

struct Widths {
    std::uint8_t ep[8];
    std::uint8_t ix[32];
    bool paired;
};

Widths make_widths(std::initializer_list<std::uint8_t> ep, std::size_t ix3, std::size_t ix2, bool paired)
{
    Widths w{};
    std::copy(ep.begin(), ep.end(), w.ep);
    for (std::size_t k = 0; k < ix3 + ix2; ++k) {
        w.ix[k] = k < ix3 ? 3 : 2;
    }
    w.paired = paired;
    return w;
}

const Widths bc1_widths = make_widths({5, 6, 5, 5, 6, 5, 0, 0}, 0, 16, false);
const Widths bc3_widths = make_widths({5, 6, 5, 5, 6, 5, 8, 8}, 16, 16, true);
const Widths bc4_widths = make_widths({8, 8, 0, 0, 0, 0, 0, 0}, 16, 0, false);
const Widths bc5_widths = make_widths({8, 8, 8, 8, 0, 0, 0, 0}, 32, 0, true);

// Índices de 2 bits: un símbolo por cuadro de 2x2.
void quads(const std::uint8_t (&rank)[256], const std::uint8_t* s, std::size_t count, std::uint8_t* ix)
{
    static constexpr std::size_t offsets[4] = {0, 1, 4, 5};
    for (std::size_t q = 0; q < count; ++q) {
        const std::uint8_t v = rank[s[q]];
        const std::size_t base = (q >> 1) * 8 + (q & 1) * 2;
        for (std::size_t k = 0; k < 4; ++k) {
            ix[base + offsets[k]] = static_cast<std::uint8_t>((v >> (2 * k)) & 3);
        }
    }
}

// Índices de 3 bits: un símbolo por dos píxeles, por filas.
void pairs(const std::uint8_t (&rank)[64], const std::uint8_t* s, std::size_t count, std::uint8_t* ix)
{
    for (std::size_t k = 0; k < count; ++k) {
        const std::uint8_t v = rank[s[k] & 63];
        ix[2 * k] = v & 7;
        ix[2 * k + 1] = (v >> 4) & 7;
    }
}

Plain bc1_residual(const Tables& t, const std::uint8_t* s)
{
    Plain v;
    static constexpr unsigned bits[6] = {5, 6, 5, 5, 6, 5};
    for (std::size_t k = 0; k < 6; ++k) {
        v.ep[k] = zz(s[2 + k], bits[k]);
    }
    quads(t.rank1, s + 8, 4, v.ix.data());
    return v;
}

Plain bc3_residual(const Tables& t, const std::uint8_t* s)
{
    // Los carriles de color llevan juntos los dos extremos de cada canal.
    Plain v;
    v.ep = {zz(s[14], 5), zz(s[16], 6), zz(s[18], 5), zz(s[15], 5), zz(s[17], 6), zz(s[19], 5), zz(s[4], 8), zz(s[5], 8)};
    pairs(t.rank3a, s + 6, 8, v.ix.data());
    quads(t.rank3c, s + 20, 4, v.ix.data() + 16);
    return v;
}

Plain bc4_residual(const Tables& t, const std::uint8_t* s)
{
    Plain v;
    v.ep[0] = zz(s[2], 8);
    v.ep[1] = zz(s[3], 8);
    pairs(t.rank4, s + 4, 8, v.ix.data());
    return v;
}

Plain bc5_residual(const Tables& t, const std::uint8_t* s)
{
    Plain v;
    for (std::size_t k = 0; k < 4; ++k) {
        v.ep[k] = zz(s[4 + k], 8);
    }
    pairs(t.rank5, s + 8, 16, v.ix.data());
    return v;
}

// Índices a lo largo de la línea de extremos -> códigos de BC1 y BC4.
constexpr std::uint32_t bc1_code[4] = {0, 2, 3, 1};
constexpr std::uint64_t bc4_code[8] = {0, 2, 3, 4, 5, 6, 7, 1};

void put16(std::uint8_t* out, std::uint16_t v)
{
    out[0] = static_cast<std::uint8_t>(v);
    out[1] = static_cast<std::uint8_t>(v >> 8);
}

void put_le(std::uint8_t* out, std::uint64_t v, int bytes)
{
    for (int k = 0; k < bytes; ++k) {
        out[k] = static_cast<std::uint8_t>(v >> (8 * k));
    }
}

void bc1_color(const std::uint8_t* ep, const std::uint8_t* ix, std::uint8_t* out)
{
    const auto c0 = static_cast<std::uint16_t>((ep[0] << 11) | (ep[1] << 5) | ep[2]);
    const auto c1 = static_cast<std::uint16_t>((ep[3] << 11) | (ep[4] << 5) | ep[5]);
    std::uint32_t bits = 0;
    for (int p = 0; p < 16; ++p) {
        bits |= bc1_code[ix[p] & 3] << (2 * p);
    }
    put16(out, c0);
    put16(out + 2, c1);
    put_le(out + 4, bits, 4);
}

// Media de BC4: los extremos se guardan 128 por debajo de su valor.
void bc4_alpha(std::uint8_t e0, std::uint8_t e1, const std::uint8_t* ix, std::uint8_t* out)
{
    std::uint64_t bits = 0;
    for (int p = 0; p < 16; ++p) {
        bits |= bc4_code[ix[p] & 7] << (16 + 3 * p);
    }
    const std::uint64_t v = std::uint64_t{static_cast<std::uint8_t>(e0 ^ 0x80)} |
        (std::uint64_t{static_cast<std::uint8_t>(e1 ^ 0x80)} << 8) | bits;
    put_le(out, v, 8);
}

using Residual = Plain (*)(const Tables&, const std::uint8_t*);
using Pack = void (*)(const Plain&, std::uint8_t*);

void bc1_pack(const Plain& v, std::uint8_t* out)
{
    bc1_color(v.ep.data(), v.ix.data(), out);
}

void bc3_pack(const Plain& v, std::uint8_t* out)
{
    bc4_alpha(v.ep[6], v.ep[7], v.ix.data(), out);
    bc1_color(v.ep.data(), v.ix.data() + 16, out + 8);
}

void bc4_pack(const Plain& v, std::uint8_t* out)
{
    bc4_alpha(v.ep[0], v.ep[1], v.ix.data(), out);
}

void bc5_pack(const Plain& v, std::uint8_t* out)
{
    bc4_alpha(v.ep[0], v.ep[1], v.ix.data(), out);
    bc4_alpha(v.ep[2], v.ep[3], v.ix.data() + 16, out + 8);
}

void plain(const std::uint8_t* records, std::size_t stride, std::uint8_t* out, std::size_t block, std::size_t blocks,
    const Tables& t, const std::vector<Plain>& dictionary, const Widths& w, Residual residual, Pack pack)
{
    std::vector<Plain> history(history_size);
    const Plain zero;
    for (std::size_t i = 0; i < blocks; ++i) {
        const std::uint8_t* s = records + i * stride;
        std::size_t ep_ref = 0;
        std::size_t ix_ref = 0;
        references(s, w.paired, ep_ref, ix_ref);
        const Plain& ep_from = pick(i, ep_ref, history, dictionary, zero);
        const Plain& ix_from = pick(i, ix_ref, history, dictionary, zero);
        Plain v = residual(t, s);
        for (std::size_t k = 0; k < 8; ++k) {
            v.ep[k] = static_cast<std::uint8_t>((v.ep[k] + ep_from.ep[k]) & ((1u << w.ep[k]) - 1));
        }
        for (std::size_t k = 0; k < 32; ++k) {
            v.ix[k] = static_cast<std::uint8_t>((v.ix[k] + ix_from.ix[k]) & ((1u << w.ix[k]) - 1));
        }
        history[i % history_size] = v;
        pack(v, out + i * block);
    }
}

// Los bits pares e impares de un byte como dos diferencias en zigzag de 4 bits.
void nibbles(std::uint8_t b, bool odd_first, std::int16_t out[2])
{
    const auto half = [](std::uint8_t v) {
        std::uint8_t r = 0;
        for (int k = 0; k < 4; ++k) {
            r = static_cast<std::uint8_t>(r | (((v >> (2 * k)) & 1) << k));
        }
        return r;
    };
    const auto z = [](std::uint8_t u) { return static_cast<std::int16_t>((u >> 1) ^ -static_cast<int>(u & 1)); };
    const std::int16_t even = z(half(b));
    const std::int16_t odd = z(half(static_cast<std::uint8_t>(b >> 1)));
    out[0] = odd_first ? odd : even;
    out[1] = odd_first ? even : odd;
}

// Índice más referencia, alineados a 16 bits cada uno con su ancho, vuelto a `bits` bits
// (con signo).
std::int16_t add_index(std::int16_t cur, std::uint8_t bits, std::int16_t ref, std::uint8_t ref_bits)
{
    const auto up = [](std::int16_t v, std::uint8_t b) -> std::uint16_t {
        return b == 0 || b > 16 ? 0 : static_cast<std::uint16_t>(static_cast<std::uint16_t>(v) << (16 - b));
    };
    const auto sum = static_cast<std::int16_t>(static_cast<std::uint16_t>(up(cur, bits) + up(ref, ref_bits)));
    return bits == 0 ? 0 : static_cast<std::int16_t>(sum >> (16 - bits));
}

// Escritor de bits, de menor a mayor, de un bloque de 128 bits.
struct Bits {
    std::uint64_t v[2] = {0, 0};
    unsigned at = 0;

    void put(std::uint64_t value, unsigned n)
    {
        if (n > 0 && at < 128) {
            if (n < 64) {
                value &= (std::uint64_t{1} << n) - 1;
            }
            if (at < 64) {
                v[0] |= value << at;
                if (at > 0 && at + n > 64) {
                    v[1] |= value >> (64 - at);
                }
            } else {
                v[1] |= value << (at - 64);
            }
        }
        at += n;
    }

    void store(std::uint8_t* out) const
    {
        put_le(out, v[0], 8);
        put_le(out + 8, v[1], 8);
    }
};

// --- BC7 -----------------------------------------------------------------------------------

// Índices ancla públicos de BC7: segundo subconjunto de dos; segundo y tercero de tres.
constexpr std::uint8_t anchor2[64] = {15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 2, 8, 2, 2, 8,
    8, 15, 2, 8, 2, 2, 8, 8, 2, 2, 15, 15, 6, 8, 2, 8, 15, 15, 2, 8, 2, 2, 2, 15, 15, 6, 6, 2, 6, 8, 15, 15, 2, 2, 15,
    15, 15, 15, 15, 2, 2, 15};
constexpr std::uint8_t anchor3a[64] = {3, 3, 15, 15, 8, 3, 15, 15, 8, 8, 6, 6, 6, 5, 3, 3, 3, 3, 8, 15, 3, 3, 6, 10, 5,
    8, 8, 6, 8, 5, 15, 15, 8, 15, 3, 5, 6, 10, 8, 15, 15, 3, 15, 5, 15, 15, 15, 15, 3, 15, 5, 5, 5, 8, 5, 10, 5, 10, 8,
    13, 15, 12, 3, 3};
constexpr std::uint8_t anchor3b[64] = {15, 8, 8, 3, 15, 15, 3, 8, 15, 15, 15, 15, 15, 15, 15, 8, 15, 8, 15, 3, 15, 8,
    15, 8, 3, 15, 6, 10, 15, 15, 10, 8, 15, 3, 15, 10, 10, 8, 9, 10, 6, 15, 8, 15, 3, 6, 6, 8, 15, 3, 15, 15, 15, 15, 15,
    15, 15, 15, 15, 15, 3, 15, 15, 8};

// Bits de extremo de R G B A por modo (públicos), antes de bits p y rotación.
constexpr std::uint8_t bc7_bits[8][4] = {
    {4, 4, 4, 0}, {6, 6, 6, 0}, {5, 5, 5, 0}, {7, 7, 7, 0}, {5, 5, 5, 6}, {7, 7, 7, 8}, {7, 7, 7, 7}, {5, 5, 5, 5}};
// Bits de índice de los conjuntos primero y segundo por modo.
constexpr std::uint8_t bc7_index[8][2] = {{3, 0}, {3, 0}, {2, 0}, {2, 0}, {3, 2}, {2, 2}, {4, 0}, {2, 0}};

bool pbits(unsigned mode)
{
    return mode == 0 || mode == 1 || mode == 3 || mode == 6 || mode == 7;
}

// Precisión por canal: el bit p es el más bajo del rojo; la rotación cambia el alfa
// por el canal rotado.
std::array<std::uint8_t, 4> bc7_precision(std::uint16_t ctrl)
{
    const unsigned mode = ctrl & 7;
    const unsigned rot = (ctrl >> 3) & 3;
    std::array<std::uint8_t, 4> p = {bc7_bits[mode][0], bc7_bits[mode][1], bc7_bits[mode][2], bc7_bits[mode][3]};
    if (rot != 0) {
        std::swap(p[3], p[rot - 1]);
    } else if (pbits(mode)) {
        p[0] = static_cast<std::uint8_t>(p[0] + 1);
    }
    return p;
}

void bc7_pack(const Bc7Ep& ep, const Bc7Ix& ix, const std::array<std::uint8_t, 4>& prec, std::uint8_t* out)
{
    const std::uint16_t ctrl = ep.ctrl;
    const unsigned mode = ctrl & 7;
    const std::size_t subsets = (ctrl & 0xff) >> 6;
    const std::size_t part = (ctrl >> 8) & 63;
    const unsigned rot = (ctrl >> 3) & 3;
    Bits w;
    w.put(std::uint64_t{1} << mode, mode + 1);
    switch (mode) {
    case 0:
        w.put(part, 4);
        break;
    case 1:
    case 2:
    case 3:
    case 7:
        w.put(part, 6);
        break;
    case 4:
        w.put(rot, 2);
        w.put((ctrl >> 5) & 1, 1);
        break;
    case 5:
        w.put(rot, 2);
        break;
    default:
        break;
    }
    const std::size_t ends = 2 * subsets;
    const auto field = [&ep](std::size_t row, std::size_t col, unsigned p) {
        return std::uint64_t{static_cast<std::uint16_t>(ep.rows[row][col] >> (16 - p))};
    };
    std::size_t order[4] = {0, 1, 2, 3};
    if (rot != 0) {
        std::swap(order[3], order[rot - 1]);
    }
    for (const std::size_t ch : order) {
        const unsigned p = prec[ch];
        if (p == 0) {
            continue;
        }
        const unsigned drop = ch == 0 && pbits(mode) ? 1 : 0;
        for (std::size_t e = 0; e < ends; ++e) {
            w.put(field(e / 2, 2 * ch + e % 2, p) >> drop, p - drop);
        }
    }
    if (mode == 1) {
        for (std::size_t row = 0; row < subsets; ++row) {
            w.put(field(row, 0, prec[0]) & 1, 1);
        }
    } else if (pbits(mode)) {
        for (std::size_t e = 0; e < ends; ++e) {
            w.put(field(e / 2, e % 2, prec[0]) & 1, 1);
        }
    }
    std::uint8_t anchors[3] = {0, 255, 255};
    if (subsets == 2) {
        anchors[1] = anchor2[part];
    } else if (subsets == 3) {
        anchors[1] = anchor3a[part];
        anchors[2] = anchor3b[part];
    }
    const auto indices = [&](std::size_t set) {
        const unsigned bits = ix.bits[set];
        for (std::size_t p = 0; p < 16; ++p) {
            const bool anchor = p == anchors[0] || p == anchors[1] || p == anchors[2];
            w.put(static_cast<std::uint16_t>(ix.ix[set][p]), bits - (anchor ? 1 : 0));
        }
    };
    if (mode == 4) {
        indices(1);
        indices(0);
    } else if (mode == 5) {
        indices(0);
        indices(1);
    } else {
        indices(0);
    }
    w.store(out);
}

bool bc7(const std::uint8_t* records, std::size_t stride, std::uint8_t* out, std::size_t blocks, const Tables& t,
    std::string& why)
{
    using Entry = std::pair<Bc7Ep, Bc7Ix>;
    std::vector<Entry> history(history_size);
    const Entry zero{};
    for (std::size_t i = 0; i < blocks; ++i) {
        const std::uint8_t* s = records + i * stride;
        std::size_t ep_ref = 0;
        std::size_t ix_ref = 0;
        references(s, true, ep_ref, ix_ref);
        const std::uint16_t ctrl = t.ctrl7[(static_cast<std::size_t>(s[31] & 15) << 5) | (s[30] & 31)];
        if (ctrl == 0) {
            why = "código de control de BC7 sin usar";
            return false;
        }
        const unsigned mode = ctrl & 7;
        const std::size_t subsets = (ctrl & 0xff) >> 6;
        const std::array<std::uint8_t, 4> prec = bc7_precision(ctrl);
        const bool three = subsets == 3;
        const auto or0 = [three](std::uint8_t v) { return three ? std::uint8_t{0} : v; };
        const auto if3 = [three](std::uint8_t v) { return three ? v : std::uint8_t{0}; };
        const std::uint8_t stored[3][8] = {
            {s[4], s[5], s[6], s[7], s[8], s[9], or0(s[10]), or0(s[11])},
            {s[12], s[13], s[14], s[15], s[16], s[17], or0(s[18]), or0(s[19])},
            {s[20], s[21], if3(s[10]), if3(s[11]), if3(s[18]), if3(s[19]), 0, 0},
        };
        const Bc7Ep& r = pick(i, ep_ref, history, t.bc7, zero).first;
        Bc7Ep ep;
        ep.ctrl = ctrl;
        // Las filas que la referencia no tiene se apoyan en su primera fila.
        const std::size_t common = std::min<std::size_t>(subsets, (r.ctrl & 0xff) >> 6);
        const std::size_t columns = prec[3] > 0 ? 8 : 6;
        for (std::size_t c = 0; c < columns; ++c) {
            const unsigned p = prec[c / 2];
            if (p == 0) {
                continue;
            }
            const auto mask = static_cast<std::uint16_t>(0xffffu << (16 - p));
            for (std::size_t row = 0; row < subsets; ++row) {
                const std::uint8_t v = stored[row][c];
                const auto sign = static_cast<std::uint16_t>(static_cast<std::int16_t>(static_cast<std::int8_t>(-(v & 1))));
                const auto residual = static_cast<std::uint16_t>(((v >> 1) ^ sign) << (16 - p));
                const auto base = static_cast<std::uint16_t>(r.rows[row < common ? row : 0][c] & mask);
                ep.rows[row][c] = static_cast<std::uint16_t>(base + residual);
            }
        }
        const Bc7Ix& rx = pick(i, ix_ref, history, t.bc7, zero).second;
        Bc7Ix ix;
        ix.bits[0] = bc7_index[mode][0];
        ix.bits[1] = bc7_index[mode][1];
        static constexpr std::size_t offsets[2][4] = {{22, 24, 26, 28}, {12, 14, 16, 20}};
        for (std::size_t set = 0; set < 2; ++set) {
            if (ix.bits[set] == 0) {
                continue;
            }
            for (std::size_t k = 0; k < 4; ++k) {
                for (std::size_t b = 0; b < 2; ++b) {
                    std::int16_t pair[2];
                    nibbles(s[offsets[set][k] + b], k < 3, pair);
                    for (std::size_t h = 0; h < 2; ++h) {
                        const std::size_t p = 4 * k + 2 * b + h;
                        ix.ix[set][p] = add_index(pair[h], ix.bits[set], rx.ix[set][p], rx.bits[set]);
                    }
                }
            }
        }
        history[i % history_size] = Entry{ep, ix};
        bc7_pack(ep, ix, prec, out + i * 16);
    }
    return true;
}

// --- BC6H ----------------------------------------------------------------------------------

// Bits del extremo 0 y luego de R, G, B de los demás, por modo 1-14.
constexpr std::uint8_t bc6_bits[15][4] = {{0, 0, 0, 0}, {10, 5, 5, 5}, {7, 6, 6, 6}, {11, 5, 4, 4}, {11, 4, 5, 4},
    {11, 4, 4, 5}, {9, 5, 5, 5}, {8, 6, 5, 5}, {8, 5, 6, 5}, {8, 5, 5, 6}, {6, 6, 6, 6}, {10, 10, 10, 10},
    {11, 9, 9, 9}, {12, 8, 8, 8}, {16, 4, 4, 4}};
// Código del modo y su ancho, modos 1-14.
constexpr std::uint8_t bc6_code[15][2] = {{0, 0}, {0, 2}, {1, 2}, {2, 5}, {6, 5}, {10, 5}, {14, 5}, {18, 5}, {22, 5},
    {26, 5}, {30, 5}, {3, 5}, {7, 5}, {11, 5}, {15, 5}};

// Un tramo de la disposición pública de BC6H: `len` bits del canal `ch` (0-2; 3 es la
// partición) del extremo `ep`, desde el bit `first`.
struct Run {
    std::uint8_t ch, ep, first, len;
};
constexpr std::uint8_t R = 0;
constexpr std::uint8_t G = 1;
constexpr std::uint8_t B = 2;
constexpr Run D{3, 0, 0, 5};

// La cabecera tras los bits del modo, por modo 1-14. Los modos 13 y 14 escriben los bits
// altos de la base en orden ascendente (como el empaquetador de la consola).
const std::vector<Run> bc6_layout[15] = {
    {},
    {{G, 2, 4, 1}, {B, 2, 4, 1}, {B, 3, 4, 1}, {R, 0, 0, 10}, {G, 0, 0, 10}, {B, 0, 0, 10}, {R, 1, 0, 5}, {G, 3, 4, 1},
        {G, 2, 0, 4}, {G, 1, 0, 5}, {B, 3, 0, 1}, {G, 3, 0, 4}, {B, 1, 0, 5}, {B, 3, 1, 1}, {B, 2, 0, 4}, {R, 2, 0, 5},
        {B, 3, 2, 1}, {R, 3, 0, 5}, {B, 3, 3, 1}, D},
    {{G, 2, 5, 1}, {G, 3, 4, 1}, {G, 3, 5, 1}, {R, 0, 0, 7}, {B, 3, 0, 1}, {B, 3, 1, 1}, {B, 2, 4, 1}, {G, 0, 0, 7},
        {B, 2, 5, 1}, {B, 3, 2, 1}, {G, 2, 4, 1}, {B, 0, 0, 7}, {B, 3, 3, 1}, {B, 3, 5, 1}, {B, 3, 4, 1}, {R, 1, 0, 6},
        {G, 2, 0, 4}, {G, 1, 0, 6}, {G, 3, 0, 4}, {B, 1, 0, 6}, {B, 2, 0, 4}, {R, 2, 0, 6}, {R, 3, 0, 6}, D},
    {{R, 0, 0, 10}, {G, 0, 0, 10}, {B, 0, 0, 10}, {R, 1, 0, 5}, {R, 0, 10, 1}, {G, 2, 0, 4}, {G, 1, 0, 4},
        {G, 0, 10, 1}, {B, 3, 0, 1}, {G, 3, 0, 4}, {B, 1, 0, 4}, {B, 0, 10, 1}, {B, 3, 1, 1}, {B, 2, 0, 4},
        {R, 2, 0, 5}, {B, 3, 2, 1}, {R, 3, 0, 5}, {B, 3, 3, 1}, D},
    {{R, 0, 0, 10}, {G, 0, 0, 10}, {B, 0, 0, 10}, {R, 1, 0, 4}, {R, 0, 10, 1}, {G, 3, 4, 1}, {G, 2, 0, 4},
        {G, 1, 0, 5}, {G, 0, 10, 1}, {G, 3, 0, 4}, {B, 1, 0, 4}, {B, 0, 10, 1}, {B, 3, 1, 1}, {B, 2, 0, 4},
        {R, 2, 0, 4}, {B, 3, 0, 1}, {B, 3, 2, 1}, {R, 3, 0, 4}, {G, 2, 4, 1}, {B, 3, 3, 1}, D},
    {{R, 0, 0, 10}, {G, 0, 0, 10}, {B, 0, 0, 10}, {R, 1, 0, 4}, {R, 0, 10, 1}, {B, 2, 4, 1}, {G, 2, 0, 4},
        {G, 1, 0, 4}, {G, 0, 10, 1}, {B, 3, 0, 1}, {G, 3, 0, 4}, {B, 1, 0, 5}, {B, 0, 10, 1}, {B, 2, 0, 4},
        {R, 2, 0, 4}, {B, 3, 1, 1}, {B, 3, 2, 1}, {R, 3, 0, 4}, {B, 3, 4, 1}, {B, 3, 3, 1}, D},
    {{R, 0, 0, 9}, {B, 2, 4, 1}, {G, 0, 0, 9}, {G, 2, 4, 1}, {B, 0, 0, 9}, {B, 3, 4, 1}, {R, 1, 0, 5}, {G, 3, 4, 1},
        {G, 2, 0, 4}, {G, 1, 0, 5}, {B, 3, 0, 1}, {G, 3, 0, 4}, {B, 1, 0, 5}, {B, 3, 1, 1}, {B, 2, 0, 4}, {R, 2, 0, 5},
        {B, 3, 2, 1}, {R, 3, 0, 5}, {B, 3, 3, 1}, D},
    {{R, 0, 0, 8}, {G, 3, 4, 1}, {B, 2, 4, 1}, {G, 0, 0, 8}, {B, 3, 2, 1}, {G, 2, 4, 1}, {B, 0, 0, 8}, {B, 3, 3, 1},
        {B, 3, 4, 1}, {R, 1, 0, 6}, {G, 2, 0, 4}, {G, 1, 0, 5}, {B, 3, 0, 1}, {G, 3, 0, 4}, {B, 1, 0, 5}, {B, 3, 1, 1},
        {B, 2, 0, 4}, {R, 2, 0, 6}, {R, 3, 0, 6}, D},
    {{R, 0, 0, 8}, {B, 3, 0, 1}, {B, 2, 4, 1}, {G, 0, 0, 8}, {G, 2, 5, 1}, {G, 2, 4, 1}, {B, 0, 0, 8}, {G, 3, 5, 1},
        {B, 3, 4, 1}, {R, 1, 0, 5}, {G, 3, 4, 1}, {G, 2, 0, 4}, {G, 1, 0, 6}, {G, 3, 0, 4}, {B, 1, 0, 5}, {B, 3, 1, 1},
        {B, 2, 0, 4}, {R, 2, 0, 5}, {B, 3, 2, 1}, {R, 3, 0, 5}, {B, 3, 3, 1}, D},
    {{R, 0, 0, 8}, {B, 3, 1, 1}, {B, 2, 4, 1}, {G, 0, 0, 8}, {B, 2, 5, 1}, {G, 2, 4, 1}, {B, 0, 0, 8}, {B, 3, 5, 1},
        {B, 3, 4, 1}, {R, 1, 0, 5}, {G, 3, 4, 1}, {G, 2, 0, 4}, {G, 1, 0, 5}, {B, 3, 0, 1}, {G, 3, 0, 4}, {B, 1, 0, 6},
        {B, 2, 0, 4}, {R, 2, 0, 5}, {B, 3, 2, 1}, {R, 3, 0, 5}, {B, 3, 3, 1}, D},
    {{R, 0, 0, 6}, {G, 3, 4, 1}, {B, 3, 0, 1}, {B, 3, 1, 1}, {B, 2, 4, 1}, {G, 0, 0, 6}, {G, 2, 5, 1}, {B, 2, 5, 1},
        {B, 3, 2, 1}, {G, 2, 4, 1}, {B, 0, 0, 6}, {G, 3, 5, 1}, {B, 3, 3, 1}, {B, 3, 5, 1}, {B, 3, 4, 1}, {R, 1, 0, 6},
        {G, 2, 0, 4}, {G, 1, 0, 6}, {G, 3, 0, 4}, {B, 1, 0, 6}, {B, 2, 0, 4}, {R, 2, 0, 6}, {R, 3, 0, 6}, D},
    {{R, 0, 0, 10}, {G, 0, 0, 10}, {B, 0, 0, 10}, {R, 1, 0, 10}, {G, 1, 0, 10}, {B, 1, 0, 10}},
    {{R, 0, 0, 10}, {G, 0, 0, 10}, {B, 0, 0, 10}, {R, 1, 0, 9}, {R, 0, 10, 1}, {G, 1, 0, 9}, {G, 0, 10, 1},
        {B, 1, 0, 9}, {B, 0, 10, 1}},
    {{R, 0, 0, 10}, {G, 0, 0, 10}, {B, 0, 0, 10}, {R, 1, 0, 8}, {R, 0, 10, 2}, {G, 1, 0, 8}, {G, 0, 10, 2},
        {B, 1, 0, 8}, {B, 0, 10, 2}},
    {{R, 0, 0, 10}, {G, 0, 0, 10}, {B, 0, 0, 10}, {R, 1, 0, 4}, {R, 0, 10, 6}, {G, 1, 0, 4}, {G, 0, 10, 6},
        {B, 1, 0, 4}, {B, 0, 10, 6}},
};

std::uint8_t bc6_index_bits(std::uint8_t mode)
{
    return mode >= 1 && mode <= 10 ? 3 : mode >= 11 && mode <= 14 ? 4 : 0;
}

bool bc6(const std::uint8_t* records, std::size_t stride, std::uint8_t* out, std::size_t blocks,
    const std::vector<std::pair<Bc6Ep, Bc6Ix>>& dictionary, std::string& why)
{
    using Entry = std::pair<Bc6Ep, Bc6Ix>;
    std::vector<Entry> history(history_size);
    Entry zero{};
    zero.second.mode = 11;
    const auto z = [](std::uint16_t v) { return static_cast<std::uint16_t>((v >> 1) ^ static_cast<std::uint16_t>(-(v & 1))); };
    const auto wide = [](std::uint8_t a, std::uint8_t b) {
        std::uint16_t r = 0;
        for (int k = 0; k < 8; ++k) {
            r = static_cast<std::uint16_t>(r | (((a >> k) & 1) << (2 * k)) | (((b >> k) & 1) << (2 * k + 1)));
        }
        return r;
    };
    for (std::size_t i = 0; i < blocks; ++i) {
        const std::uint8_t* s = records + i * stride;
        std::size_t ep_ref = 0;
        std::size_t ix_ref = 0;
        references(s, true, ep_ref, ix_ref);
        const auto mode = static_cast<std::uint8_t>(s[30] + 1);
        if (mode < 1 || mode > 14) {
            why = "modo de BC6H fuera de rango";
            return false;
        }
        const bool two = mode < 11;
        unsigned shift[4];
        for (int k = 0; k < 4; ++k) {
            shift[k] = 16u - bc6_bits[mode][k];
        }
        const std::uint16_t e0[3] = {z(wide(s[4], s[5])), z(wide(s[6], s[7])), z(wide(s[8], s[9]))};
        const std::uint16_t e1[3] = {z(wide(s[10], s[11])), z(wide(s[12], s[13])), z(wide(s[14], s[15]))};
        std::uint16_t e2[3];
        std::uint16_t e3[3];
        for (int c = 0; c < 3; ++c) {
            e2[c] = two ? z(s[16 + 2 * c]) : e0[c];
            e3[c] = two ? z(s[17 + 2 * c]) : e1[c];
        }
        const Bc6Ep& r = pick(i, ep_ref, history, dictionary, zero).first;
        Bc6Ep ep;
        // El extremo 0 con la precisión de base, los demás por canal; la referencia se
        // corta con la máscara tras la suma.
        const auto mask = [](unsigned sh) { return static_cast<std::uint16_t>(0xffffu << sh); };
        for (int c = 0; c < 3; ++c) {
            ep.e[0][c] = static_cast<std::uint16_t>((r.e[0][c] + (e0[c] << shift[0])) & mask(shift[0]));
        }
        const std::uint16_t* rest[3] = {e1, e2, e3};
        for (int k = 0; k < (two ? 3 : 1); ++k) {
            for (int c = 0; c < 3; ++c) {
                ep.e[k + 1][c] =
                    static_cast<std::uint16_t>((r.e[k + 1][c] + (rest[k][c] << shift[1 + c])) & mask(shift[1 + c]));
            }
        }
        if (!two) {
            for (int c = 0; c < 3; ++c) {
                ep.e[2][c] = static_cast<std::uint16_t>((ep.e[0][c] >> shift[0]) << shift[1]);
                ep.e[3][c] = ep.e[1][c];
            }
        }
        const Bc6Ix& rx = pick(i, ix_ref, history, dictionary, zero).second;
        const std::uint8_t bits = bc6_index_bits(mode);
        Bc6Ix ix;
        ix.mode = mode;
        for (int k = 0; k < 8; ++k) {
            std::int16_t pair[2];
            nibbles(s[22 + k], k < 6, pair);
            for (int h = 0; h < 2; ++h) {
                const int p = 2 * k + h;
                ix.ix[p] = add_index(pair[h], bits, rx.ix[p], bc6_index_bits(rx.mode));
            }
        }
        history[i % history_size] = Entry{ep, ix};
        // Los campos: el valor de trabajo lleva el bit alto cambiado.
        const auto field = [&](std::size_t k, std::size_t c) {
            const unsigned sh = k == 0 ? shift[0] : shift[1 + c];
            return std::uint64_t{static_cast<std::uint16_t>((ep.e[k][c] ^ 0x8000) >> sh)};
        };
        Bits w;
        w.put(bc6_code[mode][0], bc6_code[mode][1]);
        const std::uint8_t part = s[31] & 31;
        for (const Run& run : bc6_layout[mode]) {
            if (run.ch == 3) {
                w.put(part, 5);
            } else {
                w.put(field(run.ep, run.ch) >> run.first, run.len);
            }
        }
        const std::uint8_t anchor = two ? anchor2[part] : 0;
        for (int p = 0; p < 16; ++p) {
            const bool is_short = p == 0 || p == anchor;
            const auto v = static_cast<std::uint16_t>(static_cast<std::uint16_t>(ix.ix[p]) + (1u << (bits - 1)));
            w.put(v, bits - (is_short ? 1u : 0u));
        }
        w.store(out + i * 16);
    }
    return true;
}

struct Layout {
    std::size_t block;
    std::vector<std::uint8_t> widths;
    std::size_t per;
};

bool layout_of(int bc, Layout& out)
{
    switch (bc) {
    case 1:
        out = {8, {7, 7, 4, 5, 4, 4, 5, 4, 7, 7, 7, 7}, 1};
        return true;
    case 3:
        out = {16, {3, 3, 7, 5, 5, 5, 5, 4, 5, 4, 7, 7}, 2};
        return true;
    case 4:
        out = {8, {7, 7, 7, 7, 5, 5, 5, 5, 5, 5, 5, 5}, 1};
        return true;
    case 5:
        out = {16, {3, 3, 7, 7, 5, 5, 5, 5, 5, 5, 5, 5}, 2};
        return true;
    case 6:
        out = {16, {3, 3, 7, 7, 7, 4, 4, 4, 5, 5, 5, 7, 7, 7, 7, 4}, 2};
        return true;
    case 7:
        out = {16, {3, 3, 7, 7, 7, 7, 7, 6, 6, 4, 5, 7, 7, 7, 7, 4}, 2};
        return true;
    default:
        return false;
    }
}

} // namespace

std::unique_ptr<Tables> parse_tables(std::span<const std::uint8_t> bytes, std::string& why)
{
    if (bytes.size() != tables_size) {
        why = "el fichero de tablas no tiene el tamaño del formato (" + std::to_string(bytes.size()) + " bytes, se esperan " +
            std::to_string(tables_size) + ")";
        return nullptr;
    }
    auto t = std::make_unique<Tables>();
    Reader r{bytes};
    for (std::size_t m = 0; m < models; ++m) {
        for (std::uint32_t& f : t->freq[m]) {
            f = r.u16();
        }
        // El modelo 16 g + forma tiene g + 2 cubos; el cubo b > 0 tiene 2^(b-1) símbolos.
        const std::size_t used = m / 16 + 2;
        std::uint32_t at = 0;
        for (std::size_t b = 0; b < used; ++b) {
            if (t->freq[m][b] == 0) {
                why = "un modelo del fichero de tablas tiene un cubo vacío";
                return nullptr;
            }
            t->start[m][b] = at;
            t->recip[m][b] = ((std::uint64_t{1} << 32) + t->freq[m][b] - 1) / t->freq[m][b];
            at += t->freq[m][b] << (b > 0 ? b - 1 : 0);
        }
        if (at != (1u << 16)) {
            why = "un modelo del fichero de tablas no cubre 65536";
            return nullptr;
        }
        for (std::size_t b = used; b <= buckets; ++b) {
            t->start[m][b] = 1u << 16;
        }
        for (std::size_t window = 0; window < 256; ++window) {
            const std::uint32_t first = static_cast<std::uint32_t>(window) << 8;
            std::uint8_t count = 0;
            for (std::size_t b = 1; b <= buckets; ++b) {
                count = static_cast<std::uint8_t>(count + (t->start[m][b] <= first ? 1 : 0));
            }
            t->bucket[m][window] = count;
        }
    }
    r.copy(t->rank1);
    r.copy(t->rank3a);
    r.copy(t->rank3c);
    r.copy(t->rank4);
    r.copy(t->rank5);
    for (std::uint16_t& c : t->ctrl7) {
        c = r.u16();
    }
    const auto plain_entries = [&r](std::size_t ep, std::size_t ix) {
        std::vector<Plain> out(dictionary_size);
        for (Plain& p : out) {
            for (std::size_t k = 0; k < ep; ++k) {
                p.ep[k] = r.u8();
            }
            for (std::size_t k = 0; k < ix; ++k) {
                p.ix[k] = r.u8();
            }
        }
        return out;
    };
    t->bc1 = plain_entries(6, 16);
    t->bc3 = plain_entries(8, 32);
    t->bc4 = plain_entries(2, 16);
    t->bc5 = plain_entries(4, 32);
    t->bc6.resize(dictionary_size);
    for (auto& [ep, ix] : t->bc6) {
        r.u8(); // el byte de modo del extremo no interviene
        for (auto& row : ep.e) {
            for (std::uint16_t& v : row) {
                v = r.u16();
            }
        }
        ix.mode = r.u8();
        for (std::int16_t& v : ix.ix) {
            v = static_cast<std::int16_t>(r.u16());
        }
    }
    t->bc7.resize(dictionary_size);
    for (auto& [ep, ix] : t->bc7) {
        ep.ctrl = r.u16();
        for (auto& row : ep.rows) {
            for (std::uint16_t& v : row) {
                v = r.u16();
            }
        }
        ix.bits[0] = r.u8();
        ix.bits[1] = r.u8();
        r.u16(); // sin uso: los anchos otra vez en todas menos la primera
        // Solo 15 huecos para el conjunto 1, que ninguna usa (0 bits).
        for (std::size_t k = 0; k < 31; ++k) {
            ix.ix[k / 16][k % 16] = static_cast<std::int16_t>(r.u16());
        }
    }
    return t;
}

std::unique_ptr<Tables> load_tables(const std::filesystem::path& file, std::string& why)
{
    std::ifstream in(file, std::ios::binary);
    if (!in) {
        why = "no está el fichero de tablas de BCPack";
        return nullptr;
    }
    const std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    return parse_tables(bytes, why);
}

bool decode_lanes(const Tables& tables, std::span<const std::uint8_t> widths, std::size_t per, std::size_t blocks,
    std::span<const std::uint8_t> source, std::vector<std::uint8_t>& records, std::string& why)
{
    if (widths.empty() || widths.size() > 16) {
        why = "número de carriles fuera de rango";
        return false;
    }
    records.assign(blocks * widths.size() * per, 0);
    std::size_t next = 0;
    const auto fetch = [&](std::size_t) { return next < source.size() ? static_cast<int>(source[next++]) : -1; };
    return run_lanes(tables, widths, per, blocks, fetch, records.data(), why);
}

bool decode_lanes_from(const Tables& tables, std::span<const std::uint8_t> widths, std::size_t per, std::size_t blocks,
    const std::function<int(std::size_t lane)>& fetch, std::vector<std::uint8_t>& records, std::string& why)
{
    if (widths.empty() || widths.size() > 16) {
        why = "número de carriles fuera de rango";
        return false;
    }
    records.assign(blocks * widths.size() * per, 0);
    return run_lanes(tables, widths, per, blocks, fetch, records.data(), why);
}

bool decode(int bc, std::span<const std::uint8_t> source, std::span<std::uint8_t> destination, const Tables& tables,
    std::string& why)
{
    Layout layout;
    if (!layout_of(bc, layout)) {
        why = "formato BC sin escribir (" + std::to_string(bc) + ")";
        return false;
    }
    if (destination.empty() || destination.size() % layout.block != 0) {
        why = "el destino no es un número entero de bloques";
        return false;
    }
    const std::size_t blocks = destination.size() / layout.block;
    const std::size_t stride = layout.widths.size() * layout.per;
    std::vector<std::uint8_t> records;
    if (!decode_lanes(tables, layout.widths, layout.per, blocks, source, records, why)) {
        return false;
    }
    std::uint8_t* out = destination.data();
    const Tables& t = tables;
    switch (bc) {
    case 1:
        plain(records.data(), stride, out, 8, blocks, t, t.bc1, bc1_widths, &bc1_residual, &bc1_pack);
        return true;
    case 3:
        plain(records.data(), stride, out, 16, blocks, t, t.bc3, bc3_widths, &bc3_residual, &bc3_pack);
        return true;
    case 4:
        plain(records.data(), stride, out, 8, blocks, t, t.bc4, bc4_widths, &bc4_residual, &bc4_pack);
        return true;
    case 5:
        plain(records.data(), stride, out, 16, blocks, t, t.bc5, bc5_widths, &bc5_residual, &bc5_pack);
        return true;
    case 6:
        return bc6(records.data(), stride, out, blocks, t.bc6, why);
    default:
        return bc7(records.data(), stride, out, blocks, t, why);
    }
}

} // namespace lt::console::bcpack
