#pragma once

#include <cstdint>
#include <string>

#include "layout.h"
#include "lt/graphics/capture.h"

// Los volcados de estado: lo que el motor tiene pendiente en su contexto de dibujo se
// escribe en la lista de órdenes justo antes de dibujar o de calcular.
//
// Aquí está la lógica de los cuatro volcados, separada de todo lo demás para poder
// ejecutarla de tres maneras:
// - de verdad (modo sustituir): lee y escribe el contexto del juego, llama a la lista y,
//   donde el motor llama a una función suya, la llama por su dirección;
// - en seco (modo comprobar): lee el contexto tal como estaba antes de que corriera el
//   motor, escribe en una copia aparte y apunta las llamadas a la lista en vez de
//   hacerlas, para compararlas con las que hizo el motor;
// - en la prueba, sobre memoria inventada con una forma inventada.
//
// Las posiciones de los campos, los bits de las máscaras y los valores con significado
// para el motor vienen todos del fichero de formas.
namespace lt::port {

using graphics::capture::Sequence;

// --- dónde está cada cosa --------------------------------------------------------------

// Posiciones de la tabla de la lista que llama el motor (las de la capa de la consola
// para la que se compiló) y el sitio de la lista donde copia la operación de dibujo.
struct ListSlots {
    std::uint32_t topology = 0, viewports = 0, scissors = 0, blend = 0, stencil = 0, pipeline = 0;
    std::uint32_t compute_signature = 0, draw_signature = 0, compute_table = 0, draw_table = 0;
    std::uint32_t compute_constants = 0, draw_constants = 0, compute_read = 0, draw_read = 0;
    std::uint32_t compute_write = 0, draw_write = 0, index = 0, vertices = 0, targets = 0;
    std::uint32_t depth_bounds = 0, op75 = 0, op126 = 0, op142 = 0;
    std::uint64_t pipeline_copy = 0;
};

// Dónde lleva un programa (de dibujo o de cálculo) sus tablas y sus argumentos por raíz.
struct ProgramFields {
    std::uint64_t descriptions = 0; // puntero a la descripción de la tabla i, cada 8 bytes
    std::uint64_t roots = 0;        // byte con la raíz de la tabla i
    std::uint64_t constants_root = 0, constants_count = 0;
    std::uint64_t read_root = 0, read_count = 0;
    std::uint64_t write_root = 0, write_count = 0;
    std::uint64_t signature = 0;
};

// Bits de las máscaras de cambios.
struct Masks {
    std::uint64_t table_change = 0;  // se desplaza por el número de tabla
    std::uint64_t draw_reemit = 0, compute_reemit = 0;
    std::uint64_t root_read = 0, root_write = 0, root_constants = 0;
    std::uint64_t pipeline_key = 0, index = 0, vertices = 0, stencil = 0, op142 = 0, blend = 0;
    std::uint64_t targets = 0, targets_emit = 0, depth_bounds = 0, scissor = 0, viewport = 0;
    std::uint64_t bindings = 0, after_signature = 0, after_signature_op142 = 0;
    std::uint64_t compute_reset = 0, compute_after_signature = 0;
};

// Campos del contexto ancho (el que dibuja y calcula) y de los objetos a los que apunta.
struct DrawFields {
    std::uint64_t list = 0, list_block = 0;
    std::uint64_t draw_program = 0, compute_program = 0;
    std::uint64_t blend = 0, blend_applied = 0, key_low = 0, given_pipeline = 0, applied_pipeline = 0;
    std::uint64_t viewport = 0, viewport_applied = 0, scissor = 0, scissor_applied = 0;
    std::uint64_t op142 = 0, op142_applied = 0, stencil = 0, stencil_applied = 0;
    std::uint64_t key_byte = 0, key_state = 0, key_state_applied = 0, depth_bounds = 0, depth_bounds_applied = 0;
    std::uint64_t key_word = 0, key_bits = 0, topology = 0, topology_applied = 0, op126 = 0, op126_applied = 0;
    std::uint64_t key_formats = 0, key_formats_tail = 0;
    std::uint64_t vertex_buffers = 0, vertex_count = 0, vertex_layout = 0;
    std::uint64_t draw_mask = 0, compute_mask = 0, index_buffer = 0;
    std::uint64_t color_targets = 0, depth_target = 0, color_count = 0;
    std::uint64_t pipeline_wait = 0, track_active = 0, emitted_any = 0;
    std::uint64_t pipeline = 0, compute_signature = 0, given_tables = 0, draw_tables = 0, compute_tables = 0;
    std::uint64_t draw_read = 0, draw_write = 0, compute_read = 0, compute_write = 0;
    std::uint64_t draw_constants = 0, compute_constants = 0, op75_applied = 0;
};

// Campos propios del contexto estrecho (el que solo calcula).
struct NarrowFields {
    std::uint64_t list = 0, list_block = 0, mask = 0, pipeline = 0, signature = 0, given_tables = 0, tables = 0;
    std::uint64_t constants = 0;
};

// Campos de los objetos y valores con significado.
struct ObjectFields {
    ProgramFields draw_program, compute_program;
    std::uint64_t draw_shared = 0, shared_flags = 0, shared_op75 = 0; // programa → sub-objeto con banderas
    std::uint64_t compute_pipeline = 0, compute_flags = 0, compute_skip_mask = 0, compute_skip_value = 0;
    std::uint64_t table_count = 0, no_root = 0;
    std::uint64_t pipeline_ready = 0, pipeline_record = 0, pipeline_object = 0, object_signature = 0;
    std::uint64_t record_bytes = 0;
    std::uint64_t buffer_count = 0, buffer_element = 0, buffer_element_mask = 0, buffer_address = 0;
    std::uint64_t index_format_wide = 0, index_format_narrow = 0, index_wide_size = 0;
    std::uint64_t view_resource = 0, view_handle = 0, resource_track_id = 0;
    std::uint64_t depth_state_bounds = 0;
    std::uint64_t topology_fan = 0, topology_quads = 0, topology_emulated = 0;
    std::uint64_t class_point = 0, class_line = 0, class_special = 0, class_triangle = 0, class_patch = 0;
    std::uint64_t class_patch_first = 0;
    std::uint64_t op126_shift_a = 0, op126_shift_b = 0, op126_mask = 0, op126_compare = 0;
};

// La clave con la que el motor busca la operación de dibujo ya compilada: 32 bytes que
// arma con el estado pendiente. Dónde va cada parte.
struct KeyPlaces {
    std::uint64_t program = 0, low = 0, word = 0, state = 0, byte = 0, bits = 0, bits_mask = 0, topology_class = 0;
    std::uint64_t formats = 0, formats_tail = 0;
};
constexpr std::size_t key_bytes = 32;

// Dónde están, en la imagen del juego, las tablas y valores que leen los volcados
// (desplazamientos; quien instala los convierte en punteros).
struct ImageData {
    const std::uint16_t* track_count = nullptr;      // cuántos recursos sigue el motor
    const std::uint64_t* descriptor_delta = nullptr; // de dirección de procesador a la de la tarjeta
    const std::uint64_t* depth_states = nullptr;     // tabla de estados de profundidad
    const std::uint64_t* depth_bounds_default = nullptr;
};

struct FlushLayout {
    ListSlots slots;
    Masks masks;
    DrawFields draw;
    NarrowFields narrow;
    ObjectFields objects;
    KeyPlaces key;
    ImageData image;
};

// Lo que hay en el fichero de formas para los volcados. Las direcciones de la imagen
// vuelven en `ImagePlaces` y las convierte en punteros quien instala.
struct ImagePlaces {
    std::uint64_t track_count = 0, descriptor_delta = 0, depth_states = 0, depth_bounds_default = 0;
    std::uint64_t table_fill_entry = 0, table_fill_entry_b = 0, table_alloc_b = 0, barriers = 0, barriers_b = 0;
};
bool read_flush_layout(const Layout& layout, FlushLayout& out, ImagePlaces& places, std::string& error);

// --- el contexto, leído y escrito ------------------------------------------------------

// Un trozo de contexto que escribe el volcado.
struct Window {
    std::uint64_t offset = 0;
    std::uint32_t size = 0;
};

// Acceso al contexto. De verdad, lee y escribe el del juego. En seco, los campos que el
// volcado escribe se copian antes de que corra el motor: se leen y se escriben en esa
// copia, y el resto se lee del juego (el motor no lo cambia en el volcado).
class Context {
public:
    static constexpr std::size_t max_windows = 16;
    static constexpr std::size_t max_bytes = 256;

    explicit Context(std::uint8_t* live) : live_(live) {}

    // En seco: copia ahora los trozos que el volcado escribe.
    bool shadow(const Window* windows, std::size_t count);
    bool dry() const { return dry_; }
    std::uint8_t* live() const { return live_; }

    template <typename T>
    T get(std::uint64_t offset) const
    {
        T value;
        read(offset, &value, sizeof(T));
        return value;
    }
    template <typename T>
    void put(std::uint64_t offset, T value)
    {
        write(offset, &value, sizeof(T));
    }
    void copy(std::uint64_t to, std::uint64_t from, std::size_t size);
    // Los bytes de un campo: en el juego si es de verdad, en `scratch` si es en seco.
    const void* bytes(std::uint64_t offset, std::size_t size, void* scratch) const;

    void read(std::uint64_t offset, void* out, std::size_t size) const;
    void write(std::uint64_t offset, const void* in, std::size_t size);

    // Después de correr en seco: el primer trozo en que la copia no coincide con lo que
    // dejó el motor. Devuelve falso si todo coincide.
    bool first_difference(std::uint64_t& offset, std::uint64_t& engine, std::uint64_t& ours) const;
    std::uint64_t stray_writes() const { return stray_; }

private:
    int find(std::uint64_t offset) const; // índice del trozo que contiene el byte, o -1

    std::uint8_t* live_;
    bool dry_ = false;
    Window windows_[max_windows] = {};
    std::uint32_t starts_[max_windows] = {};
    std::size_t count_ = 0;
    std::uint8_t copy_[max_bytes] = {};
    std::uint64_t stray_ = 0;
};

// --- las órdenes a la lista ------------------------------------------------------------

// De verdad, llama al método de la lista por su posición; en seco, lo apunta con la
// misma forma con la que lo apunta la lista (lt/graphics/capture.h).
class Out {
public:
    // En seco: apunta en `record`.
    Out(const ListSlots& slots, Sequence* record, std::uint32_t depth)
        : slots_(slots), record_(record), depth_(depth)
    {
    }
    void set_list(std::uint8_t* list) { list_ = list; }

    struct IndexView {
        std::uint64_t address;
        std::uint32_t size;
        std::uint32_t format;
    };
    struct VertexView {
        std::uint64_t address;
        std::uint32_t size;
        std::uint32_t stride;
    };

    void topology(std::uint32_t value);
    void op126(std::uint32_t value, const std::uint32_t (&pair)[2]);
    void pipeline(std::uint64_t record, const void* copy, std::size_t copy_size);
    void signature(bool compute, std::uint64_t signature);
    void op75(std::uint32_t value);
    void index(const IndexView* view);
    void vertices(std::uint32_t count, const VertexView* views);
    void stencil(std::uint32_t value);
    void op142(std::uint64_t value);
    void blend(const void* factor);
    void targets(std::uint32_t count, const std::uint64_t* colors, const std::uint64_t* depth);
    void depth_bounds(float minimum, float maximum);
    void scissors(const std::int32_t (&rect)[4]);
    void viewports(const void* viewport);
    void table(bool compute, std::uint32_t root, std::uint64_t handle);
    void root_view(std::uint32_t slot, std::uint32_t root, std::uint64_t address);
    void constants(bool compute, std::uint32_t root, std::uint32_t count, const void* values);

private:
    template <typename Function>
    Function method(std::uint32_t slot) const
    {
        const void* const* table = *reinterpret_cast<const void* const* const*>(list_);
        return reinterpret_cast<Function>(table[slot]);
    }
    void add(std::uint32_t slot, std::initializer_list<std::uint64_t> arguments, const void* data = nullptr,
        std::size_t size = 0, const void* more = nullptr, std::size_t more_size = 0);

    const ListSlots& slots_;
    Sequence* record_ = nullptr; // nulo = de verdad
    std::uint32_t depth_ = 0;
    std::uint8_t* list_ = nullptr;
};

// --- las funciones del motor que los volcados llaman -----------------------------------

// Marcas que se apuntan en la serie cuando un volcado entra en otra función del motor
// enganchada (o la nuestra lo haría): así se compara también con qué la llama.
enum Note : std::uint32_t {
    note_table_fill = graphics::capture::note_base + 1,      // descripción, destino
    note_pipeline_lookup = graphics::capture::note_base + 2, // espera; datos: la clave
    note_draw_bindings = graphics::capture::note_base + 3,   // máscara
};

class Engine {
public:
    virtual ~Engine() = default;
    // La lista del contexto, pedida al motor si todavía no la tiene.
    virtual std::uint8_t* list(std::uint8_t* context, bool narrow) = 0;
    // Pide sitio para una tabla, la compone y devuelve su asa de tarjeta. `field` es el
    // campo del contexto donde el volcado la guardará.
    virtual std::uint64_t table(std::uint8_t* context, const std::uint8_t* description, std::uint64_t field,
        bool narrow) = 0;
    // Emite las barreras pendientes.
    virtual void barriers(std::uint8_t* context, bool narrow) = 0;
    // Busca la operación de dibujo compilada para la clave. `field` como en `table`.
    virtual const std::uint8_t* pipeline(const std::uint8_t (&key)[key_bytes], bool wait, std::uint64_t field) = 0;
    // El volcado de enlaces de dibujo.
    virtual void bindings(std::uint8_t* context, std::uint64_t mask) = 0;
    // El registro de la operación de dibujo, leído en `computed`. Lo rellena otro hilo
    // cuando termina de compilarla, así que en seco vale lo que el motor vio y guardó en
    // `field`, no lo que hay ahora.
    virtual std::uint64_t pipeline_record(std::uint8_t*, std::uint64_t computed, std::uint64_t) { return computed; }
};

// En seco: no llama a nada. Lo que el motor devolvió lo lee de lo que dejó escrito y
// apunta en `record` las marcas de las funciones enganchadas.
class DryEngine final : public Engine {
public:
    DryEngine(const FlushLayout& layout, const Context& context, Sequence* record, std::uint32_t depth)
        : layout_(layout), context_(context), record_(record), depth_(depth)
    {
    }
    std::uint8_t* list(std::uint8_t* context, bool narrow) override;
    std::uint64_t table(std::uint8_t* context, const std::uint8_t* description, std::uint64_t field,
        bool narrow) override;
    void barriers(std::uint8_t*, bool) override {}
    const std::uint8_t* pipeline(const std::uint8_t (&key)[key_bytes], bool wait, std::uint64_t field) override;
    void bindings(std::uint8_t* context, std::uint64_t mask) override;
    std::uint64_t pipeline_record(std::uint8_t* context, std::uint64_t computed, std::uint64_t field) override;

    // Veces que el registro ya no era el que vio el motor (se compiló mientras tanto).
    std::uint64_t late_records = 0;

    // Si la búsqueda de operación está enganchada (si no, su marca no se apunta).
    bool lookup_hooked = true;

private:
    const FlushLayout& layout_;
    const Context& context_;
    Sequence* record_;
    std::uint32_t depth_;
};

// --- los volcados ----------------------------------------------------------------------

// Los trozos del contexto que escribe cada volcado (para la copia en seco).
std::size_t draw_bindings_writes(const FlushLayout& layout, Window* out);
std::size_t draw_state_writes(const FlushLayout& layout, Window* out);
std::size_t compute_writes(const FlushLayout& layout, bool narrow, Window* out);

void draw_bindings(const FlushLayout& layout, Context& context, Out& out, Engine& engine, std::uint64_t mask);
void draw_state(const FlushLayout& layout, Context& context, Out& out, Engine& engine, std::uint64_t mask);
// `narrow`: el volcado del contexto estrecho.
void compute_state(const FlushLayout& layout, Context& context, Out& out, Engine& engine, bool narrow);

// La clave de búsqueda de la operación de dibujo, armada desde el contexto.
void pipeline_key(const FlushLayout& layout, const Context& context, std::uint8_t (&key)[key_bytes]);

// El volcado de estado tiene una parte que no es nuestra todavía: el seguimiento de
// estados de los destinos. Si tocaría, hay que dejar el volcado entero al motor.
bool draw_state_needs_engine(const FlushLayout& layout, const Context& context, std::uint64_t mask);

// --- comparar --------------------------------------------------------------------------

// Compara lo que mandó el motor con lo que mandaría la nuestra. Vacío si coinciden; si
// no, la primera diferencia contada para encontrar el campo mal leído.
std::string compare_sequences(const ListSlots& slots, const Sequence& engine, const Sequence& ours);

// Nombre legible de una posición de la lista o de una marca.
std::string slot_name(const ListSlots& slots, std::uint32_t slot);

} // namespace lt::port
