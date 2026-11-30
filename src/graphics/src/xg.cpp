// La biblioteca de la consola que ordena las texturas en memoria (`xg_xs`).
//
// El juego le pregunta qué modo de orden debe usar una textura, cuánto ocupa, dónde cae
// cada nivel y cada capa, y le pide copiar datos normales a memoria ordenada y al revés.
// Se sirve de `texture_layout`. Formas y orden de los métodos del calculador, de
// `crates/victory-hle/src/modules/xg.rs` de la capa de referencia.
#include "xg.h"

#include <algorithm>
#include <cstring>

#include "object.h"
#include "resource_types.h"

namespace lt::graphics {

namespace {

constexpr std::uint32_t swizzled = 0x100;
constexpr std::uint32_t row_major = 1;
constexpr std::uint32_t allow_render_target = 1;
constexpr std::uint32_t allow_depth_stencil = 2;
constexpr std::size_t max_mips = 15; // los que caben en la estructura que lee el juego
constexpr std::uint64_t tile_bytes = 64ull << 10;

std::atomic<std::uint64_t> g_computers{0};
std::atomic<std::uint64_t> g_refused{0};
std::atomic<std::uint64_t> g_copies{0};
std::atomic<std::uint64_t> g_copies_failed{0};

// (descripción, indicadores, salida): el juego pone el resultado en el campo de
// disposición de su descripción.
HRESULT WINAPI suggest_swizzle_mode(const ResourceDescription* description, std::uint32_t, std::uint32_t* out)
{
    if (description == nullptr || out == nullptr) {
        return E_INVALIDARG;
    }
    *out = swizzled | suggested_swizzle(*description);
    return S_OK;
}

struct Computer {
    Object object;
    ResourceDescription description{};
    std::uint32_t mips = 0;
    texture::Texture texture;
};

// Un nivel en la estructura que lee el juego.
struct MipOut {
    std::uint64_t size;
    std::uint64_t offset;
    std::uint64_t slice_size;
    std::uint32_t pitch_texels;
    std::uint32_t pitch_bytes;
    std::uint32_t alignment;
    std::uint32_t padded[3]; // ancho y alto en elementos, profundidad o capas
    std::uint32_t elements[2];
    std::uint32_t texels[2];
    std::uint32_t depth_or_array;
    std::uint32_t samples;
    std::uint32_t swizzle;
    std::uint64_t bank_rotation[2];
    std::uint32_t slice_depth;
    std::uint32_t in_tail;
    std::uint32_t tail_position; // dónde empieza un nivel de la cola: x en los bits 0 a 10, y en 11 a 21
};
static_assert(sizeof(MipOut) == 0x70);

struct PlaneOut {
    std::uint32_t usage; // 1 datos, 7 profundidad, 8 plantilla
    std::uint64_t size;
    std::uint64_t slice_size;
    std::uint64_t offset;
    std::uint64_t alignment;
    std::uint32_t element_bytes;
    std::uint32_t standard_mips;
    std::uint32_t tail_mips;
    MipOut mips[max_mips];
};
static_assert(sizeof(PlaneOut) == 0x6c8);

struct LayoutOut {
    std::uint64_t size;
    std::uint64_t alignment;
    std::uint32_t mips;
    std::uint32_t planes;
    PlaneOut plane[4];
    std::uint32_t dimension;
};
static_assert(sizeof(LayoutOut) == 0x1b40);

// El modo en que se anuncia un nivel de la cola: el de 256 bytes de su clase.
std::uint32_t tail_swizzle(std::uint32_t mode)
{
    switch (mode) {
    case 2:
    case 6:
    case 10:
    case 18:
    case 22:
    case 26:
        return texture::swizzle::d_256b;
    case 23:
    case 27:
        return 3;
    case 24:
        return mode;
    default:
        return texture::swizzle::s_256b;
    }
}

MipOut mip_out(const ResourceDescription& description, const texture::Layout& layout, std::size_t index)
{
    const texture::Mip& mip = layout.mips[index];
    const std::uint64_t bpe = layout.desc.element_bytes;
    const bool three_d = description.dimension == resource_dimension::texture_3d;
    const std::uint32_t array = std::max<std::uint32_t>(description.depth_or_array_size, 1);
    MipOut out{};
    out.pitch_texels = mip.pitch * layout.desc.block;
    out.pitch_bytes = mip.pitch * layout.desc.element_bytes;
    out.padded[0] = mip.pitch;
    out.padded[1] = mip.rows;
    out.padded[2] = three_d ? mip.depth_pitch : array;
    out.elements[0] = mip.width;
    out.elements[1] = mip.height;
    out.texels[0] = std::max<std::uint32_t>(static_cast<std::uint32_t>(description.width >> index), 1);
    out.texels[1] = std::max<std::uint32_t>(description.height >> index, 1);
    out.depth_or_array = three_d ? mip.depth : array;
    out.samples = layout.desc.samples;
    out.slice_depth = layout.block[2];
    const std::uint64_t slice = static_cast<std::uint64_t>(mip.pitch) * mip.rows * bpe;
    const std::uint64_t depth = three_d ? mip.depth_pitch : 1;
    if (!mip.in_tail) {
        out.offset = mip.offset;
        out.slice_size = slice * layout.desc.samples;
        out.size = out.slice_size * depth;
        out.alignment = static_cast<std::uint32_t>(layout.alignment);
        out.swizzle = layout.desc.swizzle;
        return out;
    }
    out.in_tail = 1;
    out.alignment = 256;
    out.swizzle = tail_swizzle(layout.desc.swizzle);
    if (layout.thick) {
        // Un nivel de cola en 3D se coloca por posición, no por desplazamiento.
        out.slice_size = layout.alignment / layout.block[2];
        out.tail_position = mip.tail.x | mip.tail.y << 11;
    } else {
        out.offset = mip.tail.offset;
        out.slice_size = slice;
    }
    out.size = out.slice_size * depth;
    return out;
}

Computer& computer_of(This self)
{
    return *reinterpret_cast<Computer*>(self);
}

ULONG WINAPI release(This self)
{
    const std::uint32_t left = self->references.fetch_sub(1, std::memory_order_acq_rel) - 1;
    if (left == 0) {
        delete reinterpret_cast<Computer*>(self);
    }
    return left;
}

HRESULT WINAPI layout(This self, LayoutOut* out)
{
    tally(Kind::texture_computer, 2);
    if (out == nullptr) {
        return E_INVALIDARG;
    }
    const Computer& computer = computer_of(self);
    std::memset(out, 0, sizeof(*out));
    out->size = computer.texture.size;
    out->alignment = computer.texture.alignment;
    out->mips = computer.mips;
    out->planes = static_cast<std::uint32_t>(computer.texture.planes.size());
    out->dimension = computer.description.dimension;
    // La biblioteca llama «profundidad» a un plano solo junto a la plantilla o sin niveles.
    const bool depth = (computer.description.flags & allow_depth_stencil) != 0 &&
        (computer.texture.planes.size() > 1 || computer.mips == 1);
    for (std::size_t index = 0; index < computer.texture.planes.size() && index < 4; ++index) {
        const texture::Plane& plane = computer.texture.planes[index];
        const texture::Layout& one = plane.layout;
        PlaneOut& target = out->plane[index];
        target.usage = plane.stencil ? 8 : depth ? 7 : 1;
        target.size = one.size;
        target.slice_size = one.slice_size;
        target.offset = plane.offset;
        target.alignment = one.alignment;
        target.element_bytes = one.desc.element_bytes;
        target.standard_mips = one.first_tail_mip;
        target.tail_mips = computer.mips - one.first_tail_mip;
        for (std::size_t mip = 0; mip < one.mips.size() && mip < max_mips; ++mip) {
            target.mips[mip] = mip_out(computer.description, one, mip);
        }
    }
    return S_OK;
}

// El plano, su nivel y su capa para un número de subrecurso, y los bytes que toca la copia.
struct CopyPlan {
    const texture::Layout* layout = nullptr;
    std::uint32_t mip = 0;
    std::uint32_t slice = 0;
    std::size_t plane_offset = 0;
    std::size_t tiled = 0;
    std::size_t rows = 0;
};

bool plan_copy(const Computer& computer, std::uint32_t plane, std::uint32_t subresource, std::uint32_t row,
    std::uint32_t depth, CopyPlan& out)
{
    if (plane >= computer.texture.planes.size() || computer.mips == 0) {
        return false;
    }
    const texture::Plane& found = computer.texture.planes[plane];
    const texture::Layout& one = found.layout;
    out.mip = subresource % computer.mips;
    out.slice = subresource / computer.mips;
    if (out.mip >= one.mips.size()) {
        return false;
    }
    const texture::Mip& mip = one.mips[out.mip];
    const std::size_t bytes = static_cast<std::size_t>(mip.width) * one.desc.element_bytes;
    const std::size_t depths = one.subresource_depth(out.mip);
    out.layout = &one;
    out.plane_offset = static_cast<std::size_t>(found.offset);
    out.tiled = static_cast<std::size_t>(one.size);
    out.rows = (depths - 1) * depth + static_cast<std::size_t>(mip.height - 1) * row + bytes;
    return true;
}

HRESULT copy_result(texture::Error error)
{
    g_copies.fetch_add(1, std::memory_order_relaxed);
    if (error == texture::Error::none) {
        return S_OK;
    }
    g_copies_failed.fetch_add(1, std::memory_order_relaxed);
    return error == texture::Error::unsupported ? E_NOTIMPL : E_INVALIDARG;
}

// (base ordenada, plano, subrecurso, filas, paso de fila, paso de profundidad)
HRESULT WINAPI copy_into(This self, std::uint8_t* tiled, std::uint32_t plane, std::uint32_t subresource,
    const std::uint8_t* rows, std::uint32_t row, std::uint32_t depth)
{
    tally(Kind::texture_computer, 8);
    CopyPlan plan;
    if (!plan_copy(computer_of(self), plane, subresource, row, depth, plan) || tiled == nullptr || rows == nullptr) {
        return E_INVALIDARG;
    }
    return copy_result(
        plan.layout->tile(tiled + plan.plane_offset, plan.tiled, plan.mip, plan.slice, rows, plan.rows, row, depth));
}

// (filas, plano, subrecurso, muestra, base ordenada, paso de fila, paso de profundidad)
HRESULT WINAPI copy_from(This self, std::uint8_t* rows, std::uint32_t plane, std::uint32_t subresource, std::uint32_t,
    const std::uint8_t* tiled, std::uint32_t row, std::uint32_t depth)
{
    tally(Kind::texture_computer, 9);
    CopyPlan plan;
    if (!plan_copy(computer_of(self), plane, subresource, row, depth, plan) || tiled == nullptr || rows == nullptr) {
        return E_INVALIDARG;
    }
    return copy_result(
        plan.layout->detile(tiled + plan.plane_offset, plan.tiled, plan.mip, plan.slice, rows, plan.rows, row, depth));
}

struct PackedMips {
    std::uint8_t standard;
    std::uint8_t packed;
    std::uint32_t tiles;
    std::uint32_t start;
};

struct SubresourceTiling {
    std::uint32_t width;
    std::uint16_t height;
    std::uint16_t depth;
    std::uint32_t start;
};

// (trozos en total, niveles empaquetados, forma del trozo en píxeles, entra: sitio /
// sale: cuántos, primero, trozos por subrecurso), en trozos de 64 KiB del plano 0 y solo
// para los modos 2D de 64 KiB. La cola es la parte empaquetada, el trozo 0 de cada capa.
// Con cola, la biblioteca de la consola lista como mucho dos capas y deja a cero todas
// menos la primera.
HRESULT WINAPI tiling(This self, std::uint32_t* tiles, PackedMips* packed, std::uint32_t* shape, std::uint32_t* count,
    std::uint32_t first, SubresourceTiling* out)
{
    tally(Kind::texture_computer, 10);
    const Computer& computer = computer_of(self);
    const texture::Layout& one = computer.texture.planes[0].layout;
    if (one.alignment != tile_bytes) {
        return E_FAIL;
    }
    if (one.thick) {
        return E_NOTIMPL;
    }
    const std::uint32_t standard = one.first_tail_mip;
    const bool tail = standard < computer.mips;
    const std::uint64_t tail_tiles =
        standard == 0 ? one.slice_size / tile_bytes : tail ? one.mips[standard - 1].offset / tile_bytes : 0;
    if (tiles != nullptr) {
        *tiles = static_cast<std::uint32_t>(one.size / tile_bytes);
    }
    if (packed != nullptr) {
        *packed = PackedMips{static_cast<std::uint8_t>(standard), static_cast<std::uint8_t>(computer.mips - standard),
            static_cast<std::uint32_t>(tail_tiles), 0};
    }
    if (shape != nullptr) {
        shape[0] = one.block[0] * one.desc.block;
        shape[1] = one.block[1] * one.desc.block;
        shape[2] = one.block[2];
    }
    if (count != nullptr) {
        const std::uint32_t slices = tail ? std::min<std::uint32_t>(one.slices, 2) : one.slices;
        const std::uint32_t all = standard * slices;
        const std::uint32_t wanted = std::min(all > first ? all - first : 0, *count);
        for (std::uint32_t index = 0; index < wanted; ++index) {
            const std::uint32_t slice = (first + index) / standard;
            const texture::Mip& mip = one.mips[(first + index) % standard];
            if (tail && slice > 0) {
                out[index] = SubresourceTiling{0, 0, 0, 0};
            } else {
                out[index] = SubresourceTiling{mip.pitch / one.block[0],
                    static_cast<std::uint16_t>(mip.rows / one.block[1]), 1,
                    static_cast<std::uint32_t>((static_cast<std::uint64_t>(slice) * one.slice_size + mip.offset) /
                                               tile_bytes)};
            }
        }
        *count = wanted;
    }
    return S_OK;
}

// (plano, nivel, x, y, z o capa, muestra, posición de bit): el byte de un elemento desde
// el inicio de la textura; 0 si cae fuera. El juego lee píxeles con el procesador así.
std::uint64_t WINAPI element_offset(This self, std::uint32_t plane, std::uint32_t mip, std::uint64_t x, std::uint32_t y,
    std::uint32_t z, std::uint32_t, std::uint32_t* bit)
{
    tally(Kind::texture_computer, 6);
    if (bit != nullptr) {
        *bit = 0;
    }
    const Computer& computer = computer_of(self);
    if (plane >= computer.texture.planes.size()) {
        return 0;
    }
    const texture::Plane& found = computer.texture.planes[plane];
    std::uint64_t at = 0;
    const std::uint32_t column = x > 0xffffffffull ? 0xffffffffu : static_cast<std::uint32_t>(x);
    if (found.layout.offset(mip, column, y, z, at) != texture::Error::none) {
        return 0;
    }
    return found.offset + at;
}

const Table& computer_table()
{
    static const Table built = [] {
        Table made = missing_table<Kind::texture_computer>();
        made[0] = slot(&add_reference);
        made[1] = slot(&release);
        made[2] = slot(&layout);
        made[6] = slot(&element_offset);
        made[8] = slot(&copy_into);
        made[9] = slot(&copy_from);
        made[10] = slot(&tiling);
        return made;
    }();
    return built;
}

HRESULT WINAPI create_texture_computer(const ResourceDescription* description, This* out)
{
    if (description == nullptr || out == nullptr) {
        return E_INVALIDARG;
    }
    Computer* computer = new Computer;
    if (!console_texture(*description, computer->texture) ||
        computer->texture.planes[0].layout.mips.size() > max_mips) {
        delete computer;
        g_refused.fetch_add(1, std::memory_order_relaxed);
        return E_INVALIDARG;
    }
    computer->object.table = computer_table().data();
    computer->object.references.store(1, std::memory_order_relaxed);
    computer->description = *description;
    computer->mips = static_cast<std::uint32_t>(computer->texture.planes[0].layout.mips.size());
    g_computers.fetch_add(1, std::memory_order_relaxed);
    *out = &computer->object;
    return S_OK;
}

} // namespace

std::uint32_t suggested_swizzle(const ResourceDescription& description)
{
    if (description.dimension == resource_dimension::texture_1d) {
        return texture::swizzle::linear;
    }
    if ((description.flags & allow_depth_stencil) != 0) {
        return texture::swizzle::z_x_64kb;
    }
    if ((description.flags & allow_render_target) != 0) {
        return texture::swizzle::r_x_64kb;
    }
    return texture::swizzle::s_4kb;
}

bool console_texture(const ResourceDescription& description, texture::Texture& out)
{
    texture::TextureDesc desc;
    switch (description.dimension) {
    case resource_dimension::texture_1d:
        desc.dimension = texture::Dimension::one;
        break;
    case resource_dimension::texture_2d:
        desc.dimension = texture::Dimension::two;
        break;
    case resource_dimension::texture_3d:
        desc.dimension = texture::Dimension::three;
        break;
    default:
        return false;
    }
    if (description.layout == 0) {
        desc.swizzle = suggested_swizzle(description);
    } else if (description.layout == row_major) {
        desc.swizzle = texture::swizzle::linear;
    } else if ((description.layout & ~0xffu) == swizzled) {
        desc.swizzle = description.layout & 0xff;
    } else {
        return false;
    }
    if (description.width > 0xffffffffull) {
        return false;
    }
    desc.width = static_cast<std::uint32_t>(description.width);
    desc.height = description.height;
    desc.depth_or_array = description.depth_or_array_size;
    desc.mips = description.mip_levels;
    desc.format = description.format;
    desc.samples = std::max<std::uint32_t>(description.sample_count, 1);
    return texture::make_texture(desc, out) == texture::Error::none;
}

std::vector<loader::OwnExport> xg_exports()
{
    return {
        loader::OwnExport{"xg_xs.dll", "XGSuggestSwizzleMode", reinterpret_cast<void*>(&suggest_swizzle_mode)},
        loader::OwnExport{"xg_xs.dll", "XGCreateTextureComputer", reinterpret_cast<void*>(&create_texture_computer)},
    };
}

std::vector<std::string> xg_summary()
{
    std::vector<std::string> out;
    const auto value = [](const std::atomic<std::uint64_t>& counter) { return counter.load(std::memory_order_relaxed); };
    if (value(g_computers) + value(g_refused) != 0) {
        out.push_back("calculadores de orden de textura creados: " + std::to_string(value(g_computers)) +
                      "; descripciones sin orden conocido: " + std::to_string(value(g_refused)));
    }
    if (value(g_copies) != 0) {
        out.push_back("copias entre memoria ordenada y filas: " + std::to_string(value(g_copies)) + ", de ellas " +
                      std::to_string(value(g_copies_failed)) + " sin poder hacerse");
    }
    return out;
}

} // namespace lt::graphics
