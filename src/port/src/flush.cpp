// Los volcados de estado (ver flush.h). Leídos del código del motor; el orden de las
// órdenes y de las escrituras en el contexto es el suyo, porque es lo que se compara.
#include "flush.h"

#include <cstdio>
#include <cstring>

#include <immintrin.h>
#include <windows.h>

namespace lt::port {

namespace {

template <typename T>
T at(std::uint64_t address)
{
    T value;
    std::memcpy(&value, reinterpret_cast<const void*>(address), sizeof(T));
    return value;
}

template <typename T>
T at(const std::uint8_t* base, std::uint64_t offset)
{
    T value;
    std::memcpy(&value, base + offset, sizeof(T));
    return value;
}

// Lectura que el compilador no puede quitar de un bucle de espera.
template <typename T>
T fresh(const std::uint8_t* base, std::uint64_t offset)
{
    return *reinterpret_cast<const volatile T*>(base + offset);
}

std::uint64_t bits_of(float value)
{
    std::uint32_t out;
    std::memcpy(&out, &value, sizeof(out));
    return out;
}

// Truncar como la instrucción del motor (fuera de rango da el entero más pequeño).
std::int32_t truncate(float value)
{
    return _mm_cvttss_si32(_mm_set_ss(value));
}

std::int32_t wrapping_add(std::int32_t a, std::int32_t b)
{
    return static_cast<std::int32_t>(static_cast<std::uint32_t>(a) + static_cast<std::uint32_t>(b));
}

void program_fields(Reader& take, const std::string& prefix, ProgramFields& out)
{
    take(prefix + ".descriptions", out.descriptions)(prefix + ".roots", out.roots)(prefix + ".constants_root",
        out.constants_root)(prefix + ".constants_count", out.constants_count)(prefix + ".read_root",
        out.read_root)(prefix + ".read_count", out.read_count)(prefix + ".write_root", out.write_root)(
        prefix + ".write_count", out.write_count)(prefix + ".signature", out.signature);
}

} // namespace

// --- el fichero de formas --------------------------------------------------------------

bool read_flush_layout(const Layout& layout, FlushLayout& out, ImagePlaces& places, std::string& error)
{
    Reader take(layout, error);
    ListSlots& s = out.slots;
    take("list.topology", s.topology)("list.viewports", s.viewports)("list.scissors", s.scissors)("list.blend",
        s.blend)("list.stencil", s.stencil)("list.pipeline", s.pipeline)("list.compute_signature",
        s.compute_signature)("list.draw_signature", s.draw_signature)("list.compute_table", s.compute_table)(
        "list.draw_table", s.draw_table)("list.compute_constants", s.compute_constants)("list.draw_constants",
        s.draw_constants)("list.compute_read", s.compute_read)("list.draw_read", s.draw_read)(
        "list.compute_write", s.compute_write)("list.draw_write", s.draw_write)("list.index", s.index)(
        "list.vertices", s.vertices)("list.targets", s.targets)("list.depth_bounds", s.depth_bounds)("list.op75",
        s.op75)("list.op126", s.op126)("list.op142", s.op142)("list.pipeline_copy", s.pipeline_copy);

    Masks& m = out.masks;
    take("mask.table_change", m.table_change)("mask.draw_reemit", m.draw_reemit)("mask.compute_reemit",
        m.compute_reemit)("mask.root_read", m.root_read)("mask.root_write", m.root_write)("mask.root_constants",
        m.root_constants)("mask.pipeline_key", m.pipeline_key)("mask.index", m.index)("mask.vertices",
        m.vertices)("mask.stencil", m.stencil)("mask.op142", m.op142)("mask.blend", m.blend)("mask.targets",
        m.targets)("mask.targets_emit", m.targets_emit)("mask.depth_bounds", m.depth_bounds)("mask.scissor",
        m.scissor)("mask.viewport", m.viewport)("mask.bindings", m.bindings)("mask.after_signature",
        m.after_signature)("mask.after_signature_op142", m.after_signature_op142)("mask.compute_reset",
        m.compute_reset)("mask.compute_after_signature", m.compute_after_signature);

    DrawFields& d = out.draw;
    take("ctx.list", d.list)("ctx.list_block", d.list_block)("ctx.draw_program", d.draw_program)(
        "ctx.compute_program", d.compute_program)("ctx.blend", d.blend)("ctx.blend_applied", d.blend_applied)(
        "ctx.key_low", d.key_low)("ctx.given_pipeline", d.given_pipeline)("ctx.applied_pipeline",
        d.applied_pipeline)("ctx.viewport", d.viewport)("ctx.viewport_applied", d.viewport_applied)(
        "ctx.scissor", d.scissor)("ctx.scissor_applied", d.scissor_applied)("ctx.op142", d.op142)(
        "ctx.op142_applied", d.op142_applied)("ctx.stencil", d.stencil)("ctx.stencil_applied", d.stencil_applied)(
        "ctx.key_byte", d.key_byte)("ctx.key_state", d.key_state)("ctx.key_state_applied", d.key_state_applied)(
        "ctx.depth_bounds", d.depth_bounds)("ctx.depth_bounds_applied", d.depth_bounds_applied)("ctx.key_word",
        d.key_word)("ctx.key_bits", d.key_bits)("ctx.topology", d.topology)("ctx.topology_applied",
        d.topology_applied)("ctx.op126", d.op126)("ctx.op126_applied", d.op126_applied)("ctx.key_formats",
        d.key_formats)("ctx.key_formats_tail", d.key_formats_tail)("ctx.vertex_buffers", d.vertex_buffers)(
        "ctx.vertex_count", d.vertex_count)("ctx.vertex_layout", d.vertex_layout)("ctx.draw_mask", d.draw_mask)(
        "ctx.compute_mask", d.compute_mask)("ctx.index_buffer", d.index_buffer)("ctx.color_targets",
        d.color_targets)("ctx.depth_target", d.depth_target)("ctx.color_count", d.color_count)(
        "ctx.pipeline_wait", d.pipeline_wait)("ctx.track_active", d.track_active)("ctx.emitted_any",
        d.emitted_any)("ctx.pipeline", d.pipeline)("ctx.compute_signature", d.compute_signature)(
        "ctx.given_tables", d.given_tables)("ctx.draw_tables", d.draw_tables)("ctx.compute_tables",
        d.compute_tables)("ctx.draw_read", d.draw_read)("ctx.draw_write", d.draw_write)("ctx.compute_read",
        d.compute_read)("ctx.compute_write", d.compute_write)("ctx.draw_constants", d.draw_constants)(
        "ctx.compute_constants", d.compute_constants)("ctx.op75_applied", d.op75_applied);

    NarrowFields& n = out.narrow;
    take("narrow.list", n.list)("narrow.list_block", n.list_block)("narrow.mask", n.mask)("narrow.pipeline",
        n.pipeline)("narrow.signature", n.signature)("narrow.given_tables", n.given_tables)("narrow.tables",
        n.tables)("narrow.constants", n.constants);

    ObjectFields& o = out.objects;
    program_fields(take, "draw_program", o.draw_program);
    program_fields(take, "compute_program", o.compute_program);
    take("draw_program.shared", o.draw_shared)("shared.flags", o.shared_flags)("shared.op75", o.shared_op75)(
        "compute_program.pipeline", o.compute_pipeline)("compute_program.flags", o.compute_flags)(
        "compute_program.skip_mask", o.compute_skip_mask)("compute_program.skip_value", o.compute_skip_value)(
        "table.count", o.table_count)("table.no_root", o.no_root)("pipeline.ready", o.pipeline_ready)(
        "pipeline.record", o.pipeline_record)("pipeline.object", o.pipeline_object)("pipeline_object.signature",
        o.object_signature)("record.bytes", o.record_bytes)("buffer.count", o.buffer_count)("buffer.element",
        o.buffer_element)("buffer.element_mask", o.buffer_element_mask)("buffer.address", o.buffer_address)(
        "index.format_wide", o.index_format_wide)("index.format_narrow", o.index_format_narrow)(
        "index.wide_size", o.index_wide_size)("view.resource", o.view_resource)("view.handle", o.view_handle)(
        "resource.track_id", o.resource_track_id)("depth_state.bounds", o.depth_state_bounds)("topology.fan",
        o.topology_fan)("topology.quads", o.topology_quads)("topology.emulated", o.topology_emulated)(
        "key_class.point", o.class_point)("key_class.line", o.class_line)("key_class.special", o.class_special)(
        "key_class.triangle", o.class_triangle)("key_class.patch", o.class_patch)("key_class.patch_first",
        o.class_patch_first)("op126.shift_a", o.op126_shift_a)("op126.shift_b", o.op126_shift_b)("op126.mask",
        o.op126_mask)("op126.compare", o.op126_compare);

    KeyPlaces& k = out.key;
    take("key.program", k.program)("key.low", k.low)("key.word", k.word)("key.state", k.state)("key.byte", k.byte)(
        "key.bits", k.bits)("key.bits_mask", k.bits_mask)("key.topology_class", k.topology_class)("key.formats",
        k.formats)("key.formats_tail", k.formats_tail);

    take("image.track_count", places.track_count)("image.descriptor_delta", places.descriptor_delta)(
        "image.depth_states", places.depth_states)("image.depth_bounds_default", places.depth_bounds_default)(
        "image.table_fill_entry", places.table_fill_entry)("image.table_fill_entry_b", places.table_fill_entry_b)(
        "image.table_alloc_b", places.table_alloc_b)("image.barriers", places.barriers)("image.barriers_b",
        places.barriers_b);
    if (take.ok() && (k.formats_tail >= key_bytes || k.formats + 8 > key_bytes)) {
        error = "la clave de operación de dibujo no cabe en 32 bytes";
        return false;
    }
    return take.ok();
}

// --- el contexto -----------------------------------------------------------------------

bool Context::shadow(const Window* windows, std::size_t count)
{
    std::size_t used = 0;
    if (count > max_windows) {
        return false;
    }
    for (std::size_t index = 0; index < count; ++index) {
        if (used + windows[index].size > max_bytes) {
            return false;
        }
        windows_[index] = windows[index];
        starts_[index] = static_cast<std::uint32_t>(used);
        std::memcpy(copy_ + used, live_ + windows[index].offset, windows[index].size);
        used += windows[index].size;
    }
    count_ = count;
    dry_ = true;
    return true;
}

int Context::find(std::uint64_t offset) const
{
    for (std::size_t index = 0; index < count_; ++index) {
        if (offset >= windows_[index].offset && offset < windows_[index].offset + windows_[index].size) {
            return static_cast<int>(index);
        }
    }
    return -1;
}

void Context::read(std::uint64_t offset, void* out, std::size_t size) const
{
    auto* to = static_cast<std::uint8_t*>(out);
    if (!dry_) {
        std::memcpy(to, live_ + offset, size);
        return;
    }
    for (std::size_t index = 0; index < size; ++index) {
        const int window = find(offset + index);
        to[index] = window < 0 ? live_[offset + index]
                               : copy_[starts_[window] + (offset + index - windows_[window].offset)];
    }
}

void Context::write(std::uint64_t offset, const void* in, std::size_t size)
{
    const auto* from = static_cast<const std::uint8_t*>(in);
    if (!dry_) {
        std::memcpy(live_ + offset, from, size);
        return;
    }
    for (std::size_t index = 0; index < size; ++index) {
        const int window = find(offset + index);
        if (window < 0) {
            ++stray_; // escritura que el volcado no debería hacer: cuenta como diferencia
            continue;
        }
        copy_[starts_[window] + (offset + index - windows_[window].offset)] = from[index];
    }
}

void Context::copy(std::uint64_t to, std::uint64_t from, std::size_t size)
{
    std::uint8_t buffer[64];
    while (size != 0) {
        const std::size_t step = size < sizeof(buffer) ? size : sizeof(buffer);
        read(from, buffer, step);
        write(to, buffer, step);
        to += step;
        from += step;
        size -= step;
    }
}

const void* Context::bytes(std::uint64_t offset, std::size_t size, void* scratch) const
{
    if (!dry_) {
        return live_ + offset;
    }
    read(offset, scratch, size);
    return scratch;
}

bool Context::first_difference(std::uint64_t& offset, std::uint64_t& engine, std::uint64_t& ours) const
{
    for (std::size_t index = 0; index < count_; ++index) {
        const Window& window = windows_[index];
        const std::uint8_t* mine = copy_ + starts_[index];
        const std::uint8_t* theirs = live_ + window.offset;
        for (std::uint32_t byte = 0; byte < window.size; ++byte) {
            if (mine[byte] == theirs[byte]) {
                continue;
            }
            // El campo entero (hasta 8 bytes desde el principio del trozo o de su palabra).
            const std::uint32_t start = byte & ~7u;
            const std::uint32_t take = window.size - start < 8 ? window.size - start : 8;
            offset = window.offset + start;
            engine = 0;
            ours = 0;
            std::memcpy(&engine, theirs + start, take);
            std::memcpy(&ours, mine + start, take);
            return true;
        }
    }
    return false;
}

// --- las órdenes a la lista ------------------------------------------------------------

void Out::add(std::uint32_t slot, std::initializer_list<std::uint64_t> arguments, const void* data,
    std::size_t size, const void* more, std::size_t more_size)
{
    record_->add(slot, depth_, 0, arguments, data, size, more, more_size);
}

void Out::topology(std::uint32_t value)
{
    if (record_ != nullptr) {
        return add(slots_.topology, {value});
    }
    method<void (*)(void*, std::uint32_t)>(slots_.topology)(list_, value);
}

void Out::op126(std::uint32_t value, const std::uint32_t (&pair)[2])
{
    if (record_ != nullptr) {
        return add(slots_.op126, {value, 1}, pair, sizeof(pair));
    }
    method<void (*)(void*, std::uint32_t, const void*)>(slots_.op126)(list_, value, pair);
}

void Out::pipeline(std::uint64_t record, const void* copy, std::size_t copy_size)
{
    if (record_ != nullptr) {
        return add(slots_.pipeline, {record});
    }
    // El motor deja en la lista una copia de la operación antes de mandarla.
    std::memcpy(list_ + slots_.pipeline_copy, copy, copy_size);
    method<void (*)(void*, std::uint64_t)>(slots_.pipeline)(list_, record);
}

void Out::signature(bool compute, std::uint64_t signature)
{
    const std::uint32_t slot = compute ? slots_.compute_signature : slots_.draw_signature;
    if (record_ != nullptr) {
        return add(slot, {signature});
    }
    method<void (*)(void*, std::uint64_t)>(slot)(list_, signature);
}

void Out::op75(std::uint32_t value)
{
    if (record_ != nullptr) {
        return add(slots_.op75, {value});
    }
    method<void (*)(void*, std::uint32_t)>(slots_.op75)(list_, value);
}

void Out::index(const IndexView* view)
{
    static_assert(sizeof(IndexView) == 16);
    if (record_ != nullptr) {
        return add(slots_.index, {view != nullptr ? 1u : 0u}, view, view != nullptr ? sizeof(*view) : 0);
    }
    method<void (*)(void*, const void*)>(slots_.index)(list_, view);
}

void Out::vertices(std::uint32_t count, const VertexView* views)
{
    static_assert(sizeof(VertexView) == 16);
    if (record_ != nullptr) {
        return add(slots_.vertices, {0, count, 1}, views, count * sizeof(VertexView));
    }
    method<void (*)(void*, std::uint32_t, std::uint32_t, const void*)>(slots_.vertices)(list_, 0, count, views);
}

void Out::stencil(std::uint32_t value)
{
    if (record_ != nullptr) {
        return add(slots_.stencil, {value});
    }
    method<void (*)(void*, std::uint32_t)>(slots_.stencil)(list_, value);
}

void Out::op142(std::uint64_t value)
{
    if (record_ != nullptr) {
        return add(slots_.op142, {value});
    }
    method<void (*)(void*, std::uint64_t)>(slots_.op142)(list_, value);
}

void Out::blend(const void* factor)
{
    if (record_ != nullptr) {
        return add(slots_.blend, {1}, factor, 16);
    }
    method<void (*)(void*, const void*)>(slots_.blend)(list_, factor);
}

void Out::targets(std::uint32_t count, const std::uint64_t* colors, const std::uint64_t* depth)
{
    if (record_ != nullptr) {
        return add(slots_.targets, {count, 1, 0, depth != nullptr ? 1u : 0u}, colors, count * 8u, depth,
            depth != nullptr ? 8 : 0);
    }
    method<void (*)(void*, std::uint32_t, const std::uint64_t*, BOOL, const std::uint64_t*)>(slots_.targets)(
        list_, count, colors, FALSE, depth);
}

void Out::depth_bounds(float minimum, float maximum)
{
    if (record_ != nullptr) {
        return add(slots_.depth_bounds, {bits_of(minimum), bits_of(maximum)});
    }
    method<void (*)(void*, float, float)>(slots_.depth_bounds)(list_, minimum, maximum);
}

void Out::scissors(const std::int32_t (&rect)[4])
{
    if (record_ != nullptr) {
        return add(slots_.scissors, {1, 1}, rect, sizeof(rect));
    }
    method<void (*)(void*, std::uint32_t, const void*)>(slots_.scissors)(list_, 1, rect);
}

void Out::viewports(const void* viewport)
{
    if (record_ != nullptr) {
        return add(slots_.viewports, {1, 1}, viewport, 24);
    }
    method<void (*)(void*, std::uint32_t, const void*)>(slots_.viewports)(list_, 1, viewport);
}

void Out::table(bool compute, std::uint32_t root, std::uint64_t handle)
{
    const std::uint32_t slot = compute ? slots_.compute_table : slots_.draw_table;
    if (record_ != nullptr) {
        return add(slot, {root, handle});
    }
    method<void (*)(void*, std::uint32_t, std::uint64_t)>(slot)(list_, root, handle);
}

void Out::root_view(std::uint32_t slot, std::uint32_t root, std::uint64_t address)
{
    if (record_ != nullptr) {
        return add(slot, {root, address});
    }
    method<void (*)(void*, std::uint32_t, std::uint64_t)>(slot)(list_, root, address);
}

void Out::constants(bool compute, std::uint32_t root, std::uint32_t count, const void* values)
{
    const std::uint32_t slot = compute ? slots_.compute_constants : slots_.draw_constants;
    if (record_ != nullptr) {
        return add(slot, {root, count, 1, 0}, values, count * 4u);
    }
    method<void (*)(void*, std::uint32_t, std::uint32_t, const void*, std::uint32_t)>(slot)(list_, root, count,
        values, 0);
}

// --- en seco ---------------------------------------------------------------------------

std::uint8_t* DryEngine::list(std::uint8_t* context, bool narrow)
{
    return at<std::uint8_t*>(context, narrow ? layout_.narrow.list : layout_.draw.list);
}

std::uint64_t DryEngine::table(std::uint8_t* context, const std::uint8_t* description, std::uint64_t field,
    bool narrow)
{
    // Lo que el motor guardó en el campo es el asa que le dio su reparto.
    const std::uint64_t handle = at<std::uint64_t>(context, field);
    if (!narrow) {
        // El relleno del contexto ancho está enganchado: el motor lo llamó con esto.
        const std::uint64_t destination = handle - *layout_.image.descriptor_delta;
        record_->add(note_table_fill, depth_, 0, {reinterpret_cast<std::uint64_t>(description), destination});
    }
    return handle;
}

const std::uint8_t* DryEngine::pipeline(const std::uint8_t (&key)[key_bytes], bool wait, std::uint64_t field)
{
    if (lookup_hooked) {
        record_->add(note_pipeline_lookup, depth_, 0, {wait ? 1u : 0u}, key, key_bytes);
    }
    return at<const std::uint8_t*>(context_.live(), field);
}

void DryEngine::bindings(std::uint8_t*, std::uint64_t mask)
{
    record_->add(note_draw_bindings, depth_, 0, {mask});
}

std::uint64_t DryEngine::pipeline_record(std::uint8_t* context, std::uint64_t computed, std::uint64_t field)
{
    const std::uint64_t seen = at<std::uint64_t>(context, field);
    if (seen != computed) {
        ++late_records;
    }
    return seen;
}

// --- los trozos que escribe cada volcado -----------------------------------------------

std::size_t draw_bindings_writes(const FlushLayout& layout, Window* out)
{
    out[0] = {layout.draw.draw_tables, 32};
    return 1;
}

std::size_t draw_state_writes(const FlushLayout& layout, Window* out)
{
    const DrawFields& d = layout.draw;
    const Window windows[] = {
        {d.topology_applied, 1},
        {d.op126_applied, 4},
        {d.applied_pipeline, 8},
        {d.pipeline, 8},
        {d.op142_applied, 8},
        {d.op75_applied, 1},
        {d.stencil_applied, 4},
        {d.blend_applied, 16},
        {d.emitted_any, 1},
        {d.key_state_applied, 2},
        {d.depth_bounds_applied, 8},
        {d.scissor_applied, 16},
        {d.viewport_applied, 24},
    };
    std::memcpy(out, windows, sizeof(windows));
    return sizeof(windows) / sizeof(windows[0]);
}

std::size_t compute_writes(const FlushLayout& layout, bool narrow, Window* out)
{
    if (narrow) {
        const NarrowFields& n = layout.narrow;
        out[0] = {n.pipeline, 8};
        out[1] = {n.signature, 8};
        out[2] = {n.mask, 8};
        out[3] = {n.tables, 32};
        return 4;
    }
    const DrawFields& d = layout.draw;
    out[0] = {d.pipeline, 8};
    out[1] = {d.applied_pipeline, 8};
    out[2] = {d.draw_mask, 8};
    out[3] = {d.compute_signature, 8};
    out[4] = {d.compute_mask, 8};
    out[5] = {d.compute_tables, 32};
    return 6;
}

// --- los volcados ----------------------------------------------------------------------

namespace {

// Los argumentos por raíz que vienen detrás de las tablas: búferes de lectura, de
// escritura y constantes. Igual en dibujo y en cálculo, con sus campos.
void root_arguments(const FlushLayout& layout, Context& context, Out& out, const std::uint8_t* program,
    const ProgramFields& fields, std::uint64_t mask, bool compute, std::uint64_t constants)
{
    const DrawFields& d = layout.draw;
    const Masks& m = layout.masks;
    if ((mask & m.root_read) != 0) {
        for (std::uint32_t index = 0; index < std::uint32_t{at<std::uint8_t>(program, fields.read_count)}; ++index) {
            const std::uint64_t address = context.get<std::uint64_t>((compute ? d.compute_read : d.draw_read) + index * 8);
            out.root_view(compute ? layout.slots.compute_read : layout.slots.draw_read,
                at<std::uint8_t>(program, fields.read_root) + index, address);
        }
    }
    if ((mask & m.root_write) != 0) {
        for (std::uint32_t index = 0; index < std::uint32_t{at<std::uint8_t>(program, fields.write_count)}; ++index) {
            const std::uint64_t address =
                context.get<std::uint64_t>((compute ? d.compute_write : d.draw_write) + index * 8);
            out.root_view(compute ? layout.slots.compute_write : layout.slots.draw_write,
                at<std::uint8_t>(program, fields.write_root) + index, address);
        }
    }
    if ((mask & m.root_constants) != 0) {
        const std::uint8_t count = at<std::uint8_t>(program, fields.constants_count);
        if (count != 0) {
            std::uint8_t scratch[256 * 4];
            out.constants(compute, at<std::uint8_t>(program, fields.constants_root), count,
                context.bytes(constants, count * 4u, scratch));
        }
    }
}

// Si el recurso de una vista de destino es de los que sigue el motor.
bool tracked(const FlushLayout& layout, std::uint64_t resource)
{
    if (resource == 0) {
        return false;
    }
    const std::uint16_t id = at<std::uint16_t>(resource + layout.objects.resource_track_id);
    return static_cast<std::uint16_t>(id - 1) < *layout.image.track_count;
}

} // namespace

void draw_bindings(const FlushLayout& layout, Context& context, Out& out, Engine& engine, std::uint64_t mask)
{
    const DrawFields& d = layout.draw;
    const ObjectFields& o = layout.objects;
    const Masks& m = layout.masks;
    out.set_list(engine.list(context.live(), false));
    const auto* program = context.get<const std::uint8_t*>(d.draw_program);
    for (std::uint32_t index = 0; index < 4; ++index) {
        const std::uint8_t root = at<std::uint8_t>(program, o.draw_program.roots + index);
        if (std::uint64_t{root} == o.no_root) {
            continue;
        }
        const auto* description = at<const std::uint8_t*>(program, o.draw_program.descriptions + index * 8);
        const std::uint64_t given = context.get<std::uint64_t>(d.given_tables + index * 8);
        const std::uint64_t field = d.draw_tables + index * 8;
        if (((mask >> index) & m.table_change) == 0) {
            const std::uint64_t emitted = context.get<std::uint64_t>(field);
            if (emitted != 0) {
                if ((mask & m.draw_reemit) != 0) {
                    out.table(false, root, emitted);
                }
                continue;
            }
        }
        std::uint64_t handle = given;
        if (handle == 0) {
            if (at<std::uint16_t>(description, o.table_count) == 0) {
                continue; // tabla vacía: ni se compone ni se emite
            }
            handle = engine.table(context.live(), description, field, false);
        }
        context.put<std::uint64_t>(field, handle);
        out.table(false, at<std::uint8_t>(program, o.draw_program.roots + index), handle);
    }
    root_arguments(layout, context, out, program, o.draw_program, mask, false, d.draw_constants);
}

void pipeline_key(const FlushLayout& layout, const Context& context, std::uint8_t (&key)[key_bytes])
{
    const DrawFields& d = layout.draw;
    const ObjectFields& o = layout.objects;
    const KeyPlaces& k = layout.key;
    std::memset(key, 0, sizeof(key));
    context.read(d.draw_program, key + k.program, 8);
    context.read(d.key_low, key + k.low, 8);
    context.read(d.key_word, key + k.word, 2);
    context.read(d.key_state, key + k.state, 2);
    context.read(d.key_byte, key + k.byte, 1);
    key[k.bits] = static_cast<std::uint8_t>(context.get<std::uint8_t>(d.key_bits) & k.bits_mask);
    const std::uint64_t topology = context.get<std::uint8_t>(d.topology);
    std::uint64_t kind = 0;
    if (topology == o.class_point) {
        kind = o.class_point;
    } else if ((topology & ~1ull) == o.class_line) {
        kind = o.class_line;
    } else if (topology == o.class_special) {
        kind = o.class_special;
    } else {
        kind = topology < o.class_patch_first ? o.class_triangle : o.class_patch;
    }
    key[k.topology_class] = static_cast<std::uint8_t>(kind);
    context.read(d.key_formats, key + k.formats, 8);
    context.read(d.key_formats_tail, key + k.formats_tail, 1);
}

bool draw_state_needs_engine(const FlushLayout& layout, const Context& context, std::uint64_t mask)
{
    return (mask & layout.masks.targets) != 0 && context.get<std::uint8_t>(layout.draw.track_active) == 1;
}

void draw_state(const FlushLayout& layout, Context& context, Out& out, Engine& engine, std::uint64_t mask)
{
    const DrawFields& d = layout.draw;
    const ObjectFields& o = layout.objects;
    const Masks& m = layout.masks;
    std::uint8_t* const live = context.live();
    out.set_list(engine.list(live, false));
    const auto* program = context.get<const std::uint8_t*>(d.draw_program);

    // Topología: sin bit, se compara con la aplicada. Abanicos y cuadriláteros se
    // emulan con triángulos.
    const std::uint8_t topology = context.get<std::uint8_t>(d.topology);
    if (topology != context.get<std::uint8_t>(d.topology_applied)) {
        context.put<std::uint8_t>(d.topology_applied, topology);
        const std::uint64_t value = topology;
        const bool emulated = value == o.topology_fan || value == o.topology_quads;
        out.topology(static_cast<std::uint32_t>(emulated ? o.topology_emulated : value));
    }

    // La orden 126: tampoco tiene bit.
    const std::uint32_t op126 = context.get<std::uint32_t>(d.op126);
    if (((op126 ^ context.get<std::uint32_t>(d.op126_applied)) & o.op126_compare) != 0) {
        const std::uint32_t pair[2] = {static_cast<std::uint32_t>((op126 >> o.op126_shift_a) & o.op126_mask),
            static_cast<std::uint32_t>((op126 >> o.op126_shift_b) & o.op126_mask)};
        out.set_list(engine.list(live, false));
        out.op126(static_cast<std::uint32_t>(op126 & o.op126_mask), pair);
        context.put<std::uint32_t>(d.op126_applied, op126);
    }

    // La operación de dibujo: la dada a mano, o la buscada por clave si cambió algo de la
    // clave. Detrás, la firma raíz y la orden 75.
    std::uint64_t record = 0;
    std::uint64_t signature = 0;
    bool emit = false;
    std::uint64_t given = context.get<std::uint64_t>(d.given_pipeline);
    if (given == 0) {
        if ((mask & m.pipeline_key) != 0) {
            std::uint8_t key[key_bytes];
            pipeline_key(layout, context, key);
            const bool wait = context.get<std::uint8_t>(d.pipeline_wait) != 0;
            const std::uint8_t* found = engine.pipeline(key, wait, d.applied_pipeline);
            context.put<std::uint64_t>(d.applied_pipeline, reinterpret_cast<std::uint64_t>(found));
            record = engine.pipeline_record(live, at<std::uint64_t>(found, o.pipeline_record), d.pipeline);
            context.put<std::uint64_t>(d.pipeline, record);
            signature = at<std::uint64_t>(at<std::uint64_t>(found, o.pipeline_object) + o.object_signature);
            emit = true;
        }
    } else if (given != context.get<std::uint64_t>(d.applied_pipeline)) {
        signature = at<std::uint64_t>(program, o.draw_program.signature);
        context.put<std::uint64_t>(d.applied_pipeline, given);
        if (!context.dry() && fresh<std::uint8_t>(live, d.pipeline_wait) == 1) {
            // Esperar a que la operación termine de compilarse, o a que dejen de pedirlo.
            for (;;) {
                given = fresh<std::uint64_t>(live, d.given_pipeline);
                if (static_cast<std::int8_t>(fresh<std::uint8_t>(reinterpret_cast<const std::uint8_t*>(given),
                        o.pipeline_ready)) < 0) {
                    break;
                }
                _mm_pause();
                if (fresh<std::uint8_t>(live, d.pipeline_wait) == 0) {
                    given = fresh<std::uint64_t>(live, d.given_pipeline);
                    break;
                }
            }
        }
        record = engine.pipeline_record(live, at<std::uint64_t>(given + o.pipeline_record), d.pipeline);
        context.put<std::uint64_t>(d.pipeline, record);
        emit = true;
    }
    if (emit) {
        if (record != 0) {
            out.pipeline(record, reinterpret_cast<const void*>(record + o.record_bytes), 32);
        }
        out.signature(false, signature);
        if (context.get<std::uint64_t>(d.op142) == ~0ull) {
            mask |= m.after_signature;
        } else {
            mask |= m.after_signature_op142;
            context.put<std::uint64_t>(d.op142_applied, ~0ull);
        }
        const std::uint64_t shared = at<std::uint64_t>(program, o.draw_shared);
        const std::uint8_t op75 =
            shared != 0 && (at<std::uint8_t>(shared + o.shared_flags) & o.shared_op75) != 0 ? 1 : 0;
        if (context.get<std::uint8_t>(d.op75_applied) != op75) {
            out.op75(op75);
            context.put<std::uint8_t>(d.op75_applied, op75);
        }
    }

    // Búfer de índices.
    if ((mask & m.index) != 0) {
        const std::uint64_t buffer = context.get<std::uint64_t>(d.index_buffer);
        if (buffer == 0) {
            out.index(nullptr);
        } else {
            const std::uint32_t element =
                at<std::uint16_t>(buffer + o.buffer_element) & static_cast<std::uint32_t>(o.buffer_element_mask);
            Out::IndexView view;
            view.address = at<std::uint64_t>(buffer + o.buffer_address);
            view.size = at<std::uint32_t>(buffer + o.buffer_count) * element;
            view.format = static_cast<std::uint32_t>(element == o.index_wide_size ? o.index_format_wide
                                                                                   : o.index_format_narrow);
            out.index(&view);
        }
    }

    // Búferes de vértices: los que hay, juntos.
    if ((mask & m.vertices) != 0) {
        const std::uint32_t count = context.get<std::uint32_t>(d.vertex_count);
        Out::VertexView views[32];
        std::uint32_t used = 0;
        for (std::uint32_t index = 0; index < count && used < 32; ++index) {
            const std::uint64_t buffer = context.get<std::uint64_t>(d.vertex_buffers + index * 8);
            if (buffer == 0) {
                continue;
            }
            const std::uint64_t packed = context.get<std::uint64_t>(d.vertex_layout + index * 8);
            const std::uint32_t offset = static_cast<std::uint32_t>(packed >> 32);
            const std::uint32_t element =
                at<std::uint16_t>(buffer + o.buffer_element) & static_cast<std::uint32_t>(o.buffer_element_mask);
            views[used].address = at<std::uint64_t>(buffer + o.buffer_address) + offset;
            views[used].size = element * at<std::uint32_t>(buffer + o.buffer_count) - offset;
            views[used].stride = static_cast<std::uint32_t>(packed);
            ++used;
        }
        if (used != 0) {
            out.vertices(used, views);
        }
    }

    // Referencia de plantilla.
    if ((mask & m.stencil) != 0) {
        const std::uint32_t stencil = context.get<std::uint32_t>(d.stencil);
        context.put<std::uint32_t>(d.stencil_applied, stencil);
        out.stencil(stencil);
    }

    // La orden 142.
    if ((mask & m.op142) != 0) {
        const std::uint64_t value = context.get<std::uint64_t>(d.op142);
        if (context.get<std::uint64_t>(d.op142_applied) != value) {
            out.set_list(engine.list(live, false));
            context.put<std::uint64_t>(d.op142_applied, value);
            out.op142(value);
        }
    }

    // Factor de mezcla.
    if ((mask & m.blend) != 0) {
        std::uint8_t scratch[16];
        out.blend(context.bytes(d.blend, 16, scratch));
        context.copy(d.blend_applied, d.blend, 16);
    }

    // Destinos. El seguimiento de estados de recursos no está aquí: con él activo el
    // volcado entero lo hace el motor (draw_state_needs_engine).
    if ((mask & m.targets) != 0) {
        const std::uint32_t count = context.get<std::uint32_t>(d.color_count);
        std::uint64_t colors[8] = {};
        for (std::uint32_t index = 0; index < count && index < 8; ++index) {
            const std::uint64_t view = context.get<std::uint64_t>(d.color_targets + index * 8);
            if (view == 0) {
                break;
            }
            colors[index] = at<std::uint64_t>(view + o.view_handle);
            if (tracked(layout, at<std::uint64_t>(view + o.view_resource))) {
                context.put<std::uint8_t>(d.emitted_any, 1);
            }
        }
        const std::uint64_t depth_view = context.get<std::uint64_t>(d.depth_target);
        std::uint64_t depth = 0;
        if (depth_view != 0) {
            depth = at<std::uint64_t>(depth_view + o.view_handle);
            if (tracked(layout, at<std::uint64_t>(depth_view + o.view_resource))) {
                context.put<std::uint8_t>(d.emitted_any, 1);
            }
        }
        engine.barriers(live, false);
        if ((mask & m.targets_emit) != 0) {
            out.set_list(engine.list(live, false));
            out.targets(count, colors, depth_view != 0 ? &depth : nullptr);
        }
        context.put<std::uint16_t>(d.key_state_applied, context.get<std::uint16_t>(d.key_state));
    }

    // La orden 70 (límites de profundidad, deducido): el par del contexto si el estado de
    // profundidad los usa, si no el par por defecto.
    if ((mask & m.depth_bounds) != 0) {
        const std::uint16_t state = context.get<std::uint16_t>(d.key_state);
        const std::uint64_t entry = layout.image.depth_states[state];
        const std::uint64_t pair = at<std::uint32_t>(entry + o.depth_state_bounds) != 0
            ? context.get<std::uint64_t>(d.depth_bounds)
            : *layout.image.depth_bounds_default;
        float minimum;
        float maximum;
        std::memcpy(&minimum, &pair, 4);
        std::memcpy(&maximum, reinterpret_cast<const std::uint8_t*>(&pair) + 4, 4);
        const bool same = context.get<float>(d.depth_bounds_applied) == minimum &&
            context.get<float>(d.depth_bounds_applied + 4) == maximum;
        if ((mask & m.targets_emit) != 0 || !same) {
            context.put<std::uint64_t>(d.depth_bounds_applied, pair);
            out.depth_bounds(minimum, maximum);
        }
    }

    // Recorte, acotado al visor.
    if ((mask & m.scissor) != 0) {
        const float x = context.get<float>(d.viewport);
        const float y = context.get<float>(d.viewport + 4);
        const float width = context.get<float>(d.viewport + 8);
        const float height = context.get<float>(d.viewport + 12);
        const std::int32_t low[2] = {truncate(x), truncate(y)};
        const std::int32_t high[2] = {truncate(width + x), truncate(height + y)};
        std::int32_t scissor[4];
        context.read(d.scissor, scissor, sizeof(scissor));
        const std::int32_t rect_in[4] = {scissor[0], scissor[1], wrapping_add(scissor[2], scissor[0]),
            wrapping_add(scissor[3], scissor[1])};
        std::int32_t rect[4];
        for (int index = 0; index < 4; ++index) {
            const std::int32_t lowest = low[index & 1];
            const std::int32_t highest = high[index & 1];
            const std::int32_t clipped = rect_in[index] < highest ? rect_in[index] : highest;
            rect[index] = lowest > rect_in[index] ? lowest : clipped;
        }
        out.scissors(rect);
        context.copy(d.scissor_applied, d.scissor, 16);
    }

    // Visor.
    if ((mask & m.viewport) != 0) {
        std::uint8_t scratch[24];
        out.viewports(context.bytes(d.viewport, 24, scratch));
        context.copy(d.viewport_applied, d.viewport, 24);
    }

    engine.barriers(live, false);
    if ((mask & m.bindings) != 0) {
        engine.bindings(live, mask);
    }
}

void compute_state(const FlushLayout& layout, Context& context, Out& out, Engine& engine, bool narrow)
{
    const DrawFields& d = layout.draw;
    const NarrowFields& n = layout.narrow;
    const ObjectFields& o = layout.objects;
    const ProgramFields& p = o.compute_program;
    const Masks& m = layout.masks;
    std::uint8_t* const live = context.live();
    const std::uint64_t pipeline_field = narrow ? n.pipeline : d.pipeline;
    const std::uint64_t signature_field = narrow ? n.signature : d.compute_signature;
    const std::uint64_t mask_field = narrow ? n.mask : d.compute_mask;
    const std::uint64_t given_field = narrow ? n.given_tables : d.given_tables;
    const std::uint64_t tables_field = narrow ? n.tables : d.compute_tables;
    out.set_list(engine.list(live, narrow));
    const auto* program = context.get<const std::uint8_t*>(d.compute_program);

    // La operación de cálculo. En el contexto ancho, salvo las de cierta clase, deja todo
    // el estado de dibujo por volcar otra vez.
    const std::uint64_t pipeline = at<std::uint64_t>(program, o.compute_pipeline);
    if (context.get<std::uint64_t>(pipeline_field) != pipeline &&
        (narrow || (at<std::uint64_t>(program, o.compute_flags) & o.compute_skip_mask) != o.compute_skip_value)) {
        context.put<std::uint64_t>(pipeline_field, pipeline);
        out.pipeline(pipeline, reinterpret_cast<const void*>(pipeline + o.record_bytes), 32);
        if (!narrow) {
            context.put<std::uint64_t>(d.applied_pipeline, 0);
            context.put<std::uint64_t>(d.draw_mask, m.compute_reset);
        }
    }
    const std::uint64_t signature = at<std::uint64_t>(program, p.signature);
    if (context.get<std::uint64_t>(signature_field) != signature) {
        out.signature(true, signature);
        context.put<std::uint64_t>(signature_field, signature);
        context.put<std::uint64_t>(mask_field, context.get<std::uint64_t>(mask_field) | m.compute_after_signature);
    }
    engine.barriers(live, narrow);

    // El ancho mira primero si el programa tiene alguna tabla.
    const std::uint32_t all_empty = static_cast<std::uint32_t>(o.no_root * 0x01010101u);
    if (narrow || at<std::uint32_t>(program, p.roots) != all_empty) {
        for (std::uint32_t index = 0; index < 4; ++index) {
            const std::uint8_t root = at<std::uint8_t>(program, p.roots + index);
            if (std::uint64_t{root} == o.no_root) {
                continue;
            }
            const auto* description = at<const std::uint8_t*>(program, p.descriptions + index * 8);
            const std::uint64_t given = context.get<std::uint64_t>(given_field + index * 8);
            const std::uint64_t field = tables_field + index * 8;
            const std::uint64_t mask = context.get<std::uint64_t>(mask_field);
            if (((mask >> index) & m.table_change) == 0) {
                const std::uint64_t emitted = context.get<std::uint64_t>(field);
                if (emitted != 0) {
                    if ((mask & m.compute_reemit) != 0) {
                        out.table(true, root, emitted);
                    }
                    continue;
                }
            }
            std::uint64_t handle = given;
            if (handle == 0) {
                handle = engine.table(live, description, field, narrow);
            }
            context.put<std::uint64_t>(field, handle);
            out.table(true, at<std::uint8_t>(program, p.roots + index), handle);
        }
    }
    root_arguments(layout, context, out, program, p, context.get<std::uint64_t>(mask_field), true,
        narrow ? n.constants : d.compute_constants);
    context.put<std::uint64_t>(mask_field, 0);
}

// --- comparar --------------------------------------------------------------------------

std::string slot_name(const ListSlots& slots, std::uint32_t slot)
{
    struct Named {
        std::uint32_t slot;
        const char* name;
    };
    const Named names[] = {
        {slots.topology, "topología"},
        {slots.viewports, "visor"},
        {slots.scissors, "recorte"},
        {slots.blend, "factor de mezcla"},
        {slots.stencil, "referencia de plantilla"},
        {slots.pipeline, "operación"},
        {slots.compute_signature, "firma raíz de cálculo"},
        {slots.draw_signature, "firma raíz de dibujo"},
        {slots.compute_table, "tabla de cálculo"},
        {slots.draw_table, "tabla de dibujo"},
        {slots.compute_constants, "constantes de cálculo"},
        {slots.draw_constants, "constantes de dibujo"},
        {slots.compute_read, "lectura por raíz de cálculo"},
        {slots.draw_read, "lectura por raíz de dibujo"},
        {slots.compute_write, "escritura por raíz de cálculo"},
        {slots.draw_write, "escritura por raíz de dibujo"},
        {slots.index, "índices"},
        {slots.vertices, "vértices"},
        {slots.targets, "destinos"},
        {slots.depth_bounds, "orden 70"},
        {slots.op75, "orden 75"},
        {slots.op126, "orden 126"},
        {slots.op142, "orden 142"},
        {note_table_fill, "relleno de tabla"},
        {note_pipeline_lookup, "búsqueda de operación"},
        {note_draw_bindings, "volcado de enlaces"},
    };
    for (const Named& named : names) {
        if (named.slot == slot) {
            return named.name;
        }
    }
    return "posición " + std::to_string(slot);
}

namespace {

std::string hex(std::uint64_t value)
{
    char text[24];
    std::snprintf(text, sizeof(text), "0x%llx", static_cast<unsigned long long>(value));
    return text;
}

std::string describe(const ListSlots& slots, const graphics::capture::Call& call)
{
    std::string text = slot_name(slots, call.slot) + " (";
    for (std::size_t index = 0; index < graphics::capture::max_arguments; ++index) {
        text += (index == 0 ? "" : ", ") + hex(call.arguments[index]);
    }
    text += ")";
    if (call.byte_count != 0) {
        text += " y " + std::to_string(call.byte_count) + " bytes";
    }
    return text;
}

// Los datos de dos llamadas iguales en todo lo demás. En destinos, las asas de color
// detrás de la primera vista vacía no las escribe el motor (son lo que hubiera en su
// pila): se comparan solo las que la nuestra rellena.
bool same_bytes(const ListSlots& slots, const graphics::capture::Call& engine_call, const std::uint8_t* engine_data,
    const graphics::capture::Call& our_call, const std::uint8_t* our_data, std::size_t& where)
{
    if (engine_call.byte_count != our_call.byte_count) {
        where = 0;
        return false;
    }
    const std::size_t colors = our_call.slot == slots.targets ? static_cast<std::size_t>(our_call.arguments[0]) * 8 : 0;
    for (std::size_t index = 0; index < our_call.byte_count; index += 8) {
        const std::size_t step = our_call.byte_count - index < 8 ? our_call.byte_count - index : 8;
        if (index < colors) {
            std::uint64_t ours = 0;
            std::memcpy(&ours, our_data + index, step);
            if (ours == 0) {
                continue;
            }
        }
        if (std::memcmp(engine_data + index, our_data + index, step) != 0) {
            where = index;
            return false;
        }
    }
    return true;
}

} // namespace

std::string compare_sequences(const ListSlots& slots, const Sequence& engine, const Sequence& ours)
{
    const std::size_t count = engine.calls.size() < ours.calls.size() ? engine.calls.size() : ours.calls.size();
    for (std::size_t index = 0; index < count; ++index) {
        const graphics::capture::Call& theirs = engine.calls[index];
        const graphics::capture::Call& mine = ours.calls[index];
        const std::string where = "orden " + std::to_string(index + 1) + " de " + std::to_string(engine.calls.size());
        if (theirs.slot != mine.slot) {
            return where + ": el motor llamó a " + describe(slots, theirs) + " y la nuestra a " + describe(slots, mine);
        }
        for (std::size_t argument = 0; argument < graphics::capture::max_arguments; ++argument) {
            if (theirs.arguments[argument] != mine.arguments[argument]) {
                return where + ", " + slot_name(slots, mine.slot) + ", argumento " + std::to_string(argument + 1) +
                    ": motor " + hex(theirs.arguments[argument]) + ", nuestra " + hex(mine.arguments[argument]);
            }
        }
        std::size_t byte = 0;
        if (!same_bytes(slots, theirs, engine.data(theirs), mine, ours.data(mine), byte)) {
            if (theirs.byte_count != mine.byte_count) {
                return where + ", " + slot_name(slots, mine.slot) + ": el motor pasó " +
                    std::to_string(theirs.byte_count) + " bytes y la nuestra " + std::to_string(mine.byte_count);
            }
            std::uint64_t engine_word = 0;
            std::uint64_t our_word = 0;
            const std::size_t step = mine.byte_count - byte < 8 ? mine.byte_count - byte : 8;
            std::memcpy(&engine_word, engine.data(theirs) + byte, step);
            std::memcpy(&our_word, ours.data(mine) + byte, step);
            return where + ", " + slot_name(slots, mine.slot) + ", datos desde el byte " + std::to_string(byte) +
                ": motor " + hex(engine_word) + ", nuestra " + hex(our_word);
        }
    }
    if (engine.calls.size() != ours.calls.size()) {
        std::string text = "el motor hizo " + std::to_string(engine.calls.size()) + " órdenes y la nuestra " +
            std::to_string(ours.calls.size());
        if (engine.calls.size() > count) {
            text += "; la primera que falta: " + describe(slots, engine.calls[count]);
        } else {
            text += "; la primera que sobra: " + describe(slots, ours.calls[count]);
        }
        return text;
    }
    return {};
}

} // namespace lt::port
