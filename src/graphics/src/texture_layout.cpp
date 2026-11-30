#include "texture_layout.h"

#include <algorithm>
#include <cstring>
#include <mutex>

namespace lt::graphics::texture {

namespace swizzle {

int block_log2(std::uint32_t mode)
{
    switch (mode) {
    case 0:
        return 0;
    case 1:
    case 2:
        return 8;
    case 5:
    case 6:
    case 21:
    case 22:
    case 23:
        return 12;
    case 9:
    case 10:
    case 17:
    case 18:
    case 24:
    case 25:
    case 26:
    case 27:
        return 16;
    default:
        return -1;
    }
}

bool with_xor(std::uint32_t mode)
{
    return mode >= 16;
}

} // namespace swizzle

namespace {

bool standard(std::uint32_t mode)
{
    return mode == 1 || mode == 5 || mode == 9 || mode == 17 || mode == 21 || mode == 25;
}

bool display(std::uint32_t mode)
{
    return mode == 2 || mode == 6 || mode == 10 || mode == 18 || mode == 22 || mode == 26;
}

bool z_order(std::uint32_t mode)
{
    return mode == 24;
}

std::uint32_t round_up(std::uint32_t value, std::uint32_t multiple)
{
    return (value + multiple - 1) / multiple * multiple;
}

std::uint32_t log2_of(std::uint32_t power)
{
    std::uint32_t log2 = 0;
    while ((1u << log2) < power) {
        ++log2;
    }
    return log2;
}

bool power_of_two(std::uint32_t value)
{
    return value != 0 && (value & (value - 1)) == 0;
}

// Elementos por lado del nivel `mip` como lo ven los datos y las copias: los píxeles se
// dividen redondeando hacia abajo (mínimo 1) y luego se redondea a elementos enteros.
std::uint32_t dim(std::uint32_t texels, std::uint32_t mip, std::uint32_t block)
{
    return (std::max<std::uint32_t>(texels >> mip, 1) + block - 1) / block;
}

// Lo mismo para colocar (relleno, cola, desplazamientos): se dividen los elementos del
// nivel 0 redondeando hacia arriba, que en tamaños impares puede dar uno más.
std::uint32_t padded_dim(std::uint32_t texels, std::uint32_t mip, std::uint32_t block)
{
    const std::uint32_t elements = (std::max<std::uint32_t>(texels, 1) + block - 1) / block;
    return (elements + (1u << mip) - 1) >> mip;
}

// Patrones del bloque mínimo (256 bytes) por log2 del tamaño de elemento: para cada bit
// de dirección, qué bit de coordenada lleva (`x0`, `y1`, `z0`...), y `--` para los bits
// de dentro de un elemento. Fino estándar, fino de pantalla y grueso. Los bloques
// mayores añaden bits Y, X (finos) o Y, X, Z (gruesos) por turnos.
const char* const micro[3][5] = {
    {"x0x1x2x3y0y1y2y3", "--x0x1x2y0y1y2x3", "----x0x1y0y1y2x2", "------x0y0y1x1x2", "--------y0y1x0x1"},
    {"x0x1x2y1y0y2x3y3", "--x0x1x2y0y1y2x3", "----x0x1y0y1x2y2", "------x0y0x1x2y1", "--------x0y0x1y1"},
    {"x0x1z0y0z1y1x2z2", "--x0z0y0z1y1x1z2", "----x0y0z0y1x1z1", "------x0z0y0x1z1", "--------z0y0x0z1"},
};

// Desplazamientos dentro de un bloque para las coordenadas 0..2^bits de un eje.
std::vector<std::uint32_t> spread(const std::vector<std::uint32_t>& bits)
{
    std::vector<std::uint32_t> out(std::size_t{1} << bits.size());
    for (std::uint32_t coordinate = 0; coordinate < out.size(); ++coordinate) {
        std::uint32_t offset = 0;
        for (std::size_t index = 0; index < bits.size(); ++index) {
            offset += ((coordinate >> index) & 1u) << bits[index];
        }
        out[coordinate] = offset;
    }
    return out;
}

Pattern make_pattern(unsigned kind, std::uint32_t element_log2, std::uint32_t block_log2)
{
    std::vector<std::uint32_t> axes[3];
    const char* text = micro[kind][element_log2];
    for (std::uint32_t bit = 0; bit < 8; ++bit) {
        const char axis_name = text[2 * bit];
        const int axis = axis_name == 'x' ? 0 : axis_name == 'y' ? 1 : axis_name == 'z' ? 2 : -1;
        if (axis < 0) {
            continue;
        }
        const std::size_t index = static_cast<std::size_t>(text[2 * bit + 1] - '0');
        if (axes[axis].size() <= index) {
            axes[axis].resize(index + 1, 0);
        }
        axes[axis][index] = bit;
    }
    const int thick_order[3] = {1, 0, 2};
    const int thin_order[2] = {1, 0};
    const int* order = kind == 2 ? thick_order : thin_order;
    const std::uint32_t order_size = kind == 2 ? 3 : 2;
    for (std::uint32_t bit = 8, turn = 0; bit < block_log2; ++bit, ++turn) {
        axes[order[turn % order_size]].push_back(bit);
    }
    Pattern pattern;
    for (int axis = 0; axis < 3; ++axis) {
        pattern.axis[axis] = spread(axes[axis]);
    }
    return pattern;
}

// Las tablas dependen solo de la clase de bloque mínimo, del tamaño de bloque y del de
// elemento: los órdenes con la misma clave las comparten.
const Pattern* shared_pattern(unsigned kind, std::uint32_t element_log2, std::uint32_t block_log2)
{
    static Pattern patterns[3][3][5];
    static std::once_flag made[3][3][5];
    const std::uint32_t block_index = (block_log2 - 8) / 4;
    std::call_once(made[kind][block_index][element_log2], [&] {
        patterns[kind][block_index][element_log2] = make_pattern(kind, element_log2, block_log2);
    });
    return &patterns[kind][block_index][element_log2];
}

constexpr std::uint32_t max_mips = 16;
// El mayor ancho, alto y profundidad que admite la tarjeta, en píxeles. También deja
// todos los tamaños de abajo dentro de 64 bits.
constexpr std::uint32_t max_extent = 1u << 14;

// Dimensiones del bloque mínimo por log2 del tamaño de elemento, en 2D y en 3D.
constexpr std::uint32_t block_256_2d[5][2] = {{16, 16}, {16, 8}, {8, 8}, {8, 4}, {4, 4}};
constexpr std::uint32_t block_256_3d[5][3] = {{8, 4, 8}, {4, 4, 8}, {4, 4, 4}, {4, 2, 4}, {2, 2, 4}};
constexpr std::uint32_t block_1k_3d[5][3] = {{16, 8, 8}, {8, 8, 8}, {8, 8, 4}, {8, 4, 4}, {4, 4, 4}};

// Filas alineadas a 256 bytes, niveles empaquetados del menor al mayor; cada rebanada de
// una textura 3D lleva la cadena entera.
void make_linear(const Desc& d, Layout& out)
{
    const std::uint64_t bpe = d.element_bytes;
    const std::uint32_t align = 256 / d.element_bytes;
    const bool three_d = d.dimension == Dimension::three;
    out.mips.assign(d.mips, Mip{});
    std::uint64_t offset = 0;
    for (std::uint32_t index = d.mips; index-- > 0;) {
        const std::uint32_t rows = padded_dim(d.height, index, d.block);
        const std::uint32_t pitch = round_up(padded_dim(d.width, index, d.block), align);
        Mip& mip = out.mips[index];
        mip.width = dim(d.width, index, d.block);
        mip.height = dim(d.height, index, d.block);
        mip.depth = three_d ? dim(d.depth, index, 1) : 1;
        mip.pitch = pitch;
        mip.rows = rows;
        mip.depth_pitch = three_d ? d.depth : 1;
        mip.offset = offset;
        offset += static_cast<std::uint64_t>(pitch) * rows * bpe;
    }
    out.desc = d;
    out.block[0] = align;
    out.block[1] = 1;
    out.block[2] = 1;
    out.thick = false;
    out.slices = d.depth;
    out.slice_size = offset;
    out.size = offset * d.depth;
    out.alignment = 256;
    out.first_tail_mip = d.mips;
    out.pattern = nullptr;
}

void make_tiled(const Desc& d, std::uint32_t block_log2, Layout& out)
{
    const std::uint32_t element_log2 = log2_of(d.element_bytes);
    const std::uint64_t bpe = d.element_bytes;
    const std::uint64_t block_bytes = 1ull << block_log2;
    const bool three_d = d.dimension == Dimension::three;
    const bool thick = three_d && (standard(d.swizzle) || display(d.swizzle));
    std::uint32_t block[3];
    if (thick) {
        const std::uint32_t amp = (block_log2 - 10) / 3;
        const std::uint32_t rest = (block_log2 - 10) % 3;
        const std::uint32_t* b = block_1k_3d[element_log2];
        block[0] = b[0] << amp;
        block[1] = b[1] << (amp + rest / 2);
        block[2] = b[2] << (amp + (rest != 0 ? 1u : 0u));
    } else {
        const std::uint32_t samples_log2 = log2_of(d.samples);
        const std::uint32_t elements_log2 = block_log2 - element_log2 - samples_log2;
        const bool wide = (samples_log2 & 1) == 0 || (block_log2 & 1) != 0;
        const std::uint32_t w = (elements_log2 + (wide ? 1u : 0u)) / 2;
        block[0] = 1u << w;
        block[1] = 1u << (elements_log2 - w);
        block[2] = 1;
    }
    std::uint32_t slices = round_up(d.depth, block[2]);
    // Profundidad de cada nivel en un orden grueso (los finos la guardan como capas).
    const auto mip_depth = [&](std::uint32_t index) { return thick ? padded_dim(d.depth, index, 1) : 1u; };
    const auto depth_of = [&](std::uint32_t index) { return three_d ? dim(d.depth, index, 1) : 1u; };
    out.mips.clear();
    out.mips.reserve(d.mips);
    std::uint32_t first_tail_mip = d.mips;
    std::uint64_t slice_size = 0;
    if (d.mips == 1) {
        Mip mip;
        mip.width = dim(d.width, 0, d.block);
        mip.height = dim(d.height, 0, d.block);
        mip.depth = depth_of(0);
        mip.pitch = round_up(mip.width, block[0]);
        mip.rows = round_up(mip.height, block[1]);
        mip.depth_pitch = three_d ? slices : 1;
        out.mips.push_back(mip);
        slice_size = static_cast<std::uint64_t>(mip.pitch) * mip.rows * bpe * d.samples;
    } else {
        // El mayor nivel que entra en la cola.
        std::uint32_t tail_max[3] = {block[0], block[1], block[2]};
        if (thick) {
            switch (block_log2 % 3) {
            case 0:
                tail_max[1] >>= 1;
                break;
            case 1:
                tail_max[0] >>= 1;
                break;
            default:
                tail_max[2] >>= 1;
                break;
            }
        } else {
            tail_max[0] >>= 1;
        }
        // Cuántos niveles caben en la cola; los bloques de 256 bytes no tienen cola.
        const std::uint32_t effective = thick ? block_log2 - (block_log2 - 8) / 3 : block_log2;
        const std::uint32_t max_in_tail =
            effective == 8 ? 0 : effective <= 11 ? 1 + (1u << (effective - 9)) : effective - 4;
        // La profundidad de 8 y 16 bits entra en la cola como si fuera de 32.
        std::uint32_t fixed[2] = {tail_max[0], tail_max[1]};
        if (z_order(d.swizzle) && element_log2 <= 1) {
            fixed[0] /= block_256_2d[element_log2][0] / block_256_2d[2][0];
            fixed[1] /= block_256_2d[element_log2][1] / block_256_2d[2][1];
        }
        std::vector<std::uint64_t> sizes;
        for (std::uint32_t index = 0; index < d.mips; ++index) {
            const std::uint32_t w = padded_dim(d.width, index, d.block);
            const std::uint32_t h = padded_dim(d.height, index, d.block);
            if (w <= fixed[0] && h <= fixed[1] && d.mips - index <= max_in_tail) {
                first_tail_mip = index;
                slice_size += block_bytes / block[2];
                break;
            }
            Mip mip;
            mip.width = dim(d.width, index, d.block);
            mip.height = dim(d.height, index, d.block);
            mip.depth = depth_of(index);
            mip.pitch = round_up(w, block[0]);
            mip.rows = round_up(h, block[1]);
            mip.depth_pitch = three_d ? round_up(mip_depth(index), block[2]) : 1;
            const std::uint64_t one = static_cast<std::uint64_t>(mip.pitch) * mip.rows * bpe;
            slice_size += one;
            sizes.push_back(one * block[2]);
            out.mips.push_back(mip);
        }
        // Los niveles normales, del menor al mayor, detrás del bloque de la cola.
        std::uint64_t offset = first_tail_mip < d.mips ? block_bytes : 0;
        for (std::uint32_t index = first_tail_mip; index-- > 0;) {
            out.mips[index].offset = offset;
            offset += sizes[index];
        }
        const std::uint32_t micro_block[2] = {
            thick ? block_256_3d[element_log2][0] : block_256_2d[element_log2][0],
            thick ? block_256_3d[element_log2][1] : block_256_2d[element_log2][1],
        };
        std::uint32_t pitch = tail_max[0];
        std::uint32_t rows = tail_max[1];
        for (std::uint32_t index = first_tail_mip; index < d.mips; ++index) {
            const std::uint32_t position = max_in_tail - 1 - (index - first_tail_mip);
            const std::uint32_t tail_offset = position > 6 ? 16u << position : position << 8;
            // Los bits de dirección del 8 en adelante: los impares son x y los pares y.
            const auto bits = [tail_offset](std::uint32_t from) {
                std::uint32_t value = 0;
                for (std::uint32_t b = 0; b < 6; ++b) {
                    value += ((tail_offset >> (from + 2 * b)) & 1u) << b;
                }
                return value;
            };
            std::uint32_t x = bits(9);
            std::uint32_t y = bits(8);
            if ((block_log2 & 1) != 0) {
                std::swap(x, y);
                if ((element_log2 & 1) != 0) {
                    y = (y << 1) | (x & 1);
                    x >>= 1;
                }
            }
            Mip mip;
            mip.width = dim(d.width, index, d.block);
            mip.height = dim(d.height, index, d.block);
            mip.depth = depth_of(index);
            mip.pitch = pitch;
            mip.rows = rows;
            mip.depth_pitch = thick ? round_up(mip_depth(index), block_256_3d[element_log2][2]) : 1;
            mip.in_tail = true;
            mip.tail = Tail{tail_offset, x * micro_block[0], y * micro_block[1]};
            out.mips.push_back(mip);
            pitch = std::max(pitch >> 1, micro_block[0]);
            rows = std::max(rows >> 1, micro_block[1]);
        }
    }
    // Los órdenes gruesos guardan junta la cadena de cada rebanada gruesa.
    slice_size *= thick ? block[2] : 1;
    slices /= block[2];
    const bool addressable = !swizzle::with_xor(d.swizzle) && d.samples == 1;
    out.desc = d;
    out.block[0] = block[0];
    out.block[1] = block[1];
    out.block[2] = block[2];
    out.thick = thick;
    out.slices = slices;
    out.slice_size = slice_size;
    out.size = slice_size * slices;
    out.alignment = block_bytes;
    out.first_tail_mip = first_tail_mip;
    out.pattern = addressable ? shared_pattern(thick ? 2 : display(d.swizzle) ? 1 : 0, element_log2, block_log2)
                              : nullptr;
}

} // namespace

Error make_layout(const Desc& d, Layout& out)
{
    const int block_log2 = swizzle::block_log2(d.swizzle);
    const auto in_extent = [](std::uint32_t value) { return value >= 1 && value <= max_extent; };
    const bool three_d_mode = d.swizzle == 0 || d.swizzle == 5 || d.swizzle == 9 || d.swizzle == 17 ||
        d.swizzle == 21 || (d.swizzle >= 24 && d.swizzle <= 27);
    const bool valid = block_log2 >= 0 && in_extent(d.width) && in_extent(d.height) && in_extent(d.depth) &&
        d.mips >= 1 && d.mips <= max_mips && power_of_two(d.element_bytes) && d.element_bytes <= 16 &&
        (d.block == 1 || d.block == 4) && power_of_two(d.samples) && d.samples <= 8 &&
        (d.samples == 1 || (d.dimension == Dimension::two && d.mips == 1 && d.swizzle != swizzle::linear)) &&
        (d.dimension != Dimension::one || d.height == 1) && (d.dimension != Dimension::three || three_d_mode);
    if (!valid) {
        return Error::invalid;
    }
    if (block_log2 == 0) {
        make_linear(d, out);
    } else {
        make_tiled(d, static_cast<std::uint32_t>(block_log2), out);
    }
    return Error::none;
}

bool Layout::addressable() const
{
    return desc.swizzle == swizzle::linear || pattern != nullptr;
}

// La parte de una dirección que depende de la fila (y de la profundidad en un bloque grueso).
std::uint64_t Layout::row_part(const Mip& mip, std::uint32_t y, std::uint32_t z) const
{
    // En la cola, el patrón de la posición desplazada da el sitio del nivel en su bloque.
    const std::uint32_t at = y + (mip.in_tail ? mip.tail.y : 0);
    const std::uint64_t blocks = static_cast<std::uint64_t>(at / block[1]) * (mip.pitch / block[0]);
    return blocks * alignment + (pattern->axis[1][at % block[1]] | pattern->axis[2][z]);
}

// La parte que depende de la columna.
std::uint64_t Layout::column_part(const Mip& mip, std::uint32_t x) const
{
    const std::uint32_t at = x + (mip.in_tail ? mip.tail.x : 0);
    return static_cast<std::uint64_t>(at / block[0]) * alignment + pattern->axis[0][at % block[0]];
}

Error Layout::offset(std::uint32_t mip, std::uint32_t x, std::uint32_t y, std::uint32_t z, std::uint64_t& out) const
{
    if (mip >= mips.size()) {
        return Error::invalid;
    }
    const Mip& m = mips[mip];
    const std::uint32_t depth = desc.dimension == Dimension::three ? m.depth : slices;
    if (x >= m.width || y >= m.height || z >= depth) {
        return Error::invalid;
    }
    if (!addressable()) {
        return Error::unsupported;
    }
    const std::uint32_t slice = thick ? z / block[2] : z;
    const std::uint32_t inner = thick ? z % block[2] : 0;
    const std::uint64_t base = static_cast<std::uint64_t>(slice) * slice_size + m.offset;
    if (desc.swizzle == swizzle::linear) {
        out = base + (static_cast<std::uint64_t>(y) * m.pitch + x) * desc.element_bytes;
        return Error::none;
    }
    out = base + row_part(m, y, inner) + column_part(m, x);
    return Error::none;
}

std::uint32_t Layout::subresource_depth(std::uint32_t mip) const
{
    return mip < mips.size() ? mips[mip].depth : 0;
}

// Cuanto menor es un nivel, más cerca del inicio está: un juego que carga texturas por
// niveles tiene memoria solo para los pequeños y otra textura justo detrás.
std::uint64_t Layout::bytes_from(std::uint32_t first) const
{
    const bool whole = first == 0 || slices != 1 || thick || desc.dimension == Dimension::three ||
        desc.samples != 1 || first >= desc.mips;
    if (whole) {
        return size;
    }
    std::uint64_t most = 0;
    for (std::size_t index = first; index < mips.size(); ++index) {
        const Mip& m = mips[index];
        const std::uint64_t end =
            m.in_tail ? alignment : m.offset + static_cast<std::uint64_t>(m.pitch) * m.rows * desc.element_bytes;
        most = std::max(most, end);
    }
    return std::min(most, size);
}

template <bool Detile>
Error Layout::walk(const std::uint8_t* source, std::size_t source_size, std::uint8_t* destination,
    std::size_t destination_size, std::uint32_t mip, std::uint32_t slice, std::size_t row_pitch,
    std::size_t depth_pitch) const
{
    if (mip >= mips.size()) {
        return Error::invalid;
    }
    const Mip& m = mips[mip];
    const std::uint32_t depth = m.depth;
    if (desc.dimension == Dimension::three && slice != 0) {
        return Error::invalid;
    }
    const std::uint32_t first = desc.dimension == Dimension::three ? 0 : slice;
    if (first >= slices) {
        return Error::invalid;
    }
    if (!addressable()) {
        return Error::unsupported;
    }
    const std::size_t element = desc.element_bytes;
    const std::size_t bytes = static_cast<std::size_t>(m.width) * element;
    const std::size_t slice_bytes = static_cast<std::size_t>(m.height - 1) * row_pitch + bytes;
    // Varias rebanadas no pueden pisarse.
    if (depth > 1 && depth_pitch < slice_bytes) {
        return Error::too_small;
    }
    const std::size_t need = static_cast<std::size_t>(depth - 1) * depth_pitch + slice_bytes;
    const std::size_t tiled_size = Detile ? source_size : destination_size;
    const std::size_t rows_size = Detile ? destination_size : source_size;
    const std::uint64_t tiled_need = Detile ? bytes_from(mip) : size;
    if (tiled_size < tiled_need || rows_size < need || row_pitch < bytes) {
        return Error::too_small;
    }
    const bool is_linear = desc.swizzle == swizzle::linear;
    // La fila y la profundidad dan una base común a todas las columnas, así que los
    // mismos tramos seguidos se repiten en cada fila, también en la cola.
    struct Run {
        std::size_t tiled;
        std::size_t row;
        std::size_t length;
    };
    std::vector<Run> runs;
    if (!is_linear) {
        std::size_t first_row = 0;
        std::size_t first_tiled = static_cast<std::size_t>(column_part(m, 0));
        for (std::uint32_t x = 1; x < m.width; ++x) {
            const std::size_t at_tiled = static_cast<std::size_t>(column_part(m, x));
            const std::size_t at_row = static_cast<std::size_t>(x) * element;
            if (at_tiled != first_tiled + (at_row - first_row)) {
                runs.push_back(Run{first_tiled, first_row, at_row - first_row});
                first_tiled = at_tiled;
                first_row = at_row;
            }
        }
        runs.push_back(Run{first_tiled, first_row, bytes - first_row});
    }
    const auto copy = [&](std::size_t tiled, std::size_t row, std::size_t length) {
        if (Detile) {
            std::memcpy(destination + row, source + tiled, length);
        } else {
            std::memcpy(destination + tiled, source + row, length);
        }
    };
    for (std::uint32_t z = 0; z < depth; ++z) {
        const std::uint32_t at = first + z;
        const std::uint32_t s = thick ? at / block[2] : at;
        const std::uint32_t inner = thick ? at % block[2] : 0;
        const std::uint64_t base = static_cast<std::uint64_t>(s) * slice_size + m.offset;
        for (std::uint32_t y = 0; y < m.height; ++y) {
            const std::size_t row = static_cast<std::size_t>(z) * depth_pitch + static_cast<std::size_t>(y) * row_pitch;
            if (is_linear) {
                copy(static_cast<std::size_t>(base + static_cast<std::uint64_t>(y) * m.pitch * element), row, bytes);
                continue;
            }
            const std::size_t tiled_row = static_cast<std::size_t>(base + row_part(m, y, inner));
            for (const Run& run : runs) {
                // Los modos con direcciones dejan cada tramo dentro de la textura; la
                // comprobación protege de una memoria dada más corta que el nivel.
                if (tiled_row + run.tiled + run.length > tiled_size) {
                    return Error::too_small;
                }
                copy(tiled_row + run.tiled, row + run.row, run.length);
            }
        }
    }
    return Error::none;
}

Error Layout::detile(const std::uint8_t* tiled, std::size_t tiled_size, std::uint32_t mip, std::uint32_t slice,
    std::uint8_t* rows, std::size_t rows_size, std::size_t row_pitch, std::size_t depth_pitch) const
{
    return walk<true>(tiled, tiled_size, rows, rows_size, mip, slice, row_pitch, depth_pitch);
}

Error Layout::tile(std::uint8_t* tiled, std::size_t tiled_size, std::uint32_t mip, std::uint32_t slice,
    const std::uint8_t* rows, std::size_t rows_size, std::size_t row_pitch, std::size_t depth_pitch) const
{
    return walk<false>(rows, rows_size, tiled, tiled_size, mip, slice, row_pitch, depth_pitch);
}

bool format_of(std::uint32_t number, Format& out)
{
    const auto in = [number](std::uint32_t first, std::uint32_t last) { return number >= first && number <= last; };
    if (in(1, 4)) {
        out = Format{16, 1, false};
    } else if (in(9, 18)) {
        out = Format{8, 1, false};
    } else if (in(19, 22) || in(44, 47)) {
        out = Format{4, 1, true};
    } else if (in(23, 43) || number == 67 || in(87, 93) || number == 116 || number == 117) {
        out = Format{4, 1, false};
    } else if (in(48, 59) || number == 85 || number == 86 || number == 115) {
        out = Format{2, 1, false};
    } else if (in(118, 120)) {
        out = Format{2, 1, true};
    } else if (in(60, 65)) {
        out = Format{1, 1, false};
    } else if (in(70, 72) || in(79, 81)) {
        out = Format{8, 4, false};
    } else if (in(73, 78) || in(82, 84) || in(94, 99)) {
        out = Format{16, 4, false};
    } else {
        return false;
    }
    return true;
}

Error make_texture(const TextureDesc& desc, Texture& out)
{
    Format format;
    if (!format_of(desc.format, format)) {
        return Error::invalid;
    }
    std::uint32_t mips = desc.mips;
    if (mips == 0) {
        std::uint32_t largest = std::max(desc.width, desc.height);
        if (desc.dimension == Dimension::three) {
            largest = std::max(largest, desc.depth_or_array);
        }
        for (largest = std::max<std::uint32_t>(largest, 1); largest != 0; largest >>= 1) {
            ++mips;
        }
    }
    Desc plane;
    plane.dimension = desc.dimension;
    plane.width = desc.width;
    plane.height = desc.height;
    plane.depth = desc.depth_or_array;
    plane.mips = mips;
    plane.element_bytes = format.bytes;
    plane.block = format.block;
    plane.samples = std::max<std::uint32_t>(desc.samples, 1);
    plane.swizzle = desc.swizzle;
    out.planes.clear();
    out.planes.emplace_back();
    Error error = make_layout(plane, out.planes[0].layout);
    if (error != Error::none) {
        return error;
    }
    if (format.stencil) {
        plane.element_bytes = 1;
        Plane stencil;
        stencil.stencil = true;
        error = make_layout(plane, stencil.layout);
        if (error != Error::none) {
            return error;
        }
        const std::uint64_t alignment = stencil.layout.alignment;
        stencil.offset = (out.planes[0].layout.size + alignment - 1) / alignment * alignment;
        out.planes.push_back(std::move(stencil));
    }
    const Plane& last = out.planes.back();
    out.size = last.offset + last.layout.size;
    out.alignment = 1;
    for (const Plane& one : out.planes) {
        out.alignment = std::max(out.alignment, one.layout.alignment);
    }
    return Error::none;
}

} // namespace lt::graphics::texture
