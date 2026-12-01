#pragma once

// La tarjeta de verdad debajo del dispositivo que recibe el juego.
//
// Mientras el juego graba una lista de órdenes, la lista apunta en un formato nuestro
// las órdenes que esta parte sabe ejecutar. Cuando el juego envía sus listas a una cola,
// se reproducen aquí, en el orden de envío, contra un dispositivo de Direct3D 12, y al
// presentar se copia la textura presentada a la ventana.
//
// Reglas de esta parte:
// - una textura del juego solo tiene su pareja en la tarjeta cuando la tarjeta la
//   escribe o la lee (se borra, se dibuja en ella, se muestrea o se presenta);
// - los búferes del juego no tienen pareja: la tarjeta los lee en la memoria del juego
//   (memory.h). Nada de esa memoria se vigila ni se compara;
// - todas las órdenes a la tarjeta salen de un solo sitio, bajo un cerrojo: las listas
//   del juego son grabaciones baratas, no listas de la tarjeta.

#include <cstdint>
#include <string>
#include <vector>

#include "../object.h"

namespace lt::graphics::host {

struct Options {
    bool software = false; // el adaptador por software de Windows, para pruebas sin tarjeta
};

// Crea el dispositivo. Falso, con el motivo, si la máquina no puede.
bool start(const Options& options, std::string& error);
void stop();
bool active();

struct PipelineDescription;
struct TitleRoot;

enum class OpKind : std::uint32_t {
    clear_colour,   // borrar un destino de color entero: datos = TargetRef, `colour`
    clear_depth,    // borrar uno de profundidad: datos = TargetRef, `a` = qué (1 profundidad, 2 plantilla), `colour[0]`, `b` = plantilla
    set_pipeline,   // poner una operación de dibujo: `pipeline`
    heaps,          // montones puestos: datos = HeapSpan por montón
    graphics_root,  // firma de raíz del juego: `root`
    compute_root,
    graphics_table, // tabla de recursos: `a` = parámetro, `b` = dirección del primer descriptor
    compute_table,
    graphics_constants, // constantes: `a` = parámetro, `b` = primera palabra, datos = palabras
    compute_constants,
    graphics_view, // búfer por raíz: `a` = parámetro, `b` = dirección, `c` = 0 constantes, 1 lectura, 2 escritura
    compute_view,
    topology,       // `a`
    viewports,      // datos = seis números de coma flotante por visor
    scissors,       // datos = cuatro enteros por rectángulo
    blend_factor,   // `colour`
    stencil_ref,    // `a`
    index_buffer,   // `b` = dirección, `a` = bytes, `c` = formato
    vertex_buffers, // `a` = primera ranura, datos = VertexView por búfer
    targets,        // datos = TargetRef por destino de color (`a` de ellos) y, si `b` no es 0, el de profundidad detrás
    draw,           // datos = vértices, instancias, primer vértice, primera instancia
    draw_indexed,   // datos = índices, instancias, primer índice, vértice base, primera instancia
    dispatch,       // datos = x, y, z
    draw_mesh,      // datos = grupos en x
    indirect,       // órdenes cuyos argumentos están en memoria: `a` = clase (0 dibujo, 1 con índices, 2 cálculo, 10 mallas),
                    // `c` = bytes por orden, `b` = dirección de los argumentos, datos = cuántas como mucho
    copy_buffer,    // copiar bytes entre memoria del juego: `b` = destino, `c` = origen, datos = cuántos (64 bits)
    copy_texture,   // copiar una textura entera en otra: `resource` = destino, `b` = origen
    upscale,        // ampliar una imagen: de `b` (recurso) a `resource`; datos = ancho y alto dibujados, ancho y alto de salida
};

// Un montón de descriptores del juego: dónde empieza su memoria y qué guarda.
struct HeapSpan {
    std::uint64_t start = 0;
    std::uint64_t bytes = 0;
    std::uint32_t kind = 0; // 0 vistas, 1 muestreadores
    std::uint32_t count = 0;
};

struct VertexView {
    std::uint64_t address = 0;
    std::uint32_t bytes = 0;
    std::uint32_t stride = 0;
};

// Una vista de destino del juego: la textura y, si la dio, la descripción de la vista
// (formato, clase, y el nivel y la capa que mira).
struct TargetRef {
    This resource = nullptr;
    std::uint32_t view_format = 0; // 0 = el del recurso
    std::uint32_t described = 0;
    std::uint32_t description[6] = {};
};

// Una orden grabada por una lista del juego.
struct Op {
    OpKind kind = OpKind::clear_colour;
    std::uint32_t a = 0;
    std::uint64_t b = 0;
    std::uint64_t c = 0;
    std::uint32_t data_at = 0;    // dónde están sus datos en la grabación
    std::uint32_t data_bytes = 0;
    This resource = nullptr;
    std::uint32_t view_format = 0;
    float colour[4] = {};
    const PipelineDescription* pipeline = nullptr;
    const TitleRoot* root = nullptr;
};

struct Recording {
    std::vector<Op> ops;
    std::vector<std::uint8_t> data;

    void add(Op op, const void* payload = nullptr, std::size_t bytes = 0)
    {
        op.data_at = static_cast<std::uint32_t>(data.size());
        op.data_bytes = static_cast<std::uint32_t>(bytes);
        if (bytes != 0) {
            const std::uint8_t* from = static_cast<const std::uint8_t*>(payload);
            data.insert(data.end(), from, from + bytes);
        }
        ops.push_back(op);
    }
    void clear()
    {
        ops.clear();
        data.clear();
    }
    bool empty() const { return ops.empty(); }
};

// Reproduce una grabación: sus órdenes pasan a la tarjeta detrás de las ya reproducidas.
void replay(const Recording& recording);
// Envía lo pendiente y espera a que la tarjeta lo termine. El juego da por hecho lo
// enviado en cuanto una señal suya se cumple, y entonces reutiliza su memoria.
void finish();
// Presenta: la textura del juego `source` va a la ventana y, mezclada encima, la del
// plano de interfaz `overlay` si la hay.
void present(This source, This overlay = nullptr);
// El juego ha soltado una textura: su pareja en la tarjeta deja de hacer falta.
void forget(This resource);
// Lo mismo con una operación de dibujo.
void forget_pipeline(const PipelineDescription* description);
// Lee un píxel de la pareja en la tarjeta de `resource` (envía lo pendiente y espera).
bool read_pixel(This resource, std::uint32_t x, std::uint32_t y, std::uint8_t rgba[4]);
// Guarda lo último presentado en un fichero de imagen (BMP). Falso si no hay nada.
bool save_presented(const wchar_t* path);

std::vector<std::string> summary();

} // namespace lt::graphics::host
