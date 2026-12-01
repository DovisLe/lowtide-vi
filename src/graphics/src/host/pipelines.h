// Las operaciones de dibujo en la tarjeta: de lo que el juego describe al crear una
// operación y de sus sombreadores ya traducidos, la firma de raíz y la operación que la
// tarjeta ejecuta.
//
// Lo que un sombreador traducido espera encontrar (el contrato de quien lo tradujo, la
// capa de referencia Whiplash, `crates/victory-shader/src/emit/mod.rs`):
// - sus «datos de usuario» en `b0, espacio 0`, como constantes de raíz de su etapa: la
//   palabra `index` lleva el valor de un parámetro de raíz del juego. Una constante es
//   la constante; una tabla, la posición de su primer descriptor en su montón, en bytes
//   de consola (32 por vista, 16 por muestreador);
// - las vistas y los muestreadores, por su posición en los montones del juego (los
//   montones de la tarjeta guardan el mismo orden);
// - los muestreadores inmediatos, como muestreadores fijos `s<n>, espacio 0`;
// - los búferes que el juego da por raíz, como vistas sueltas `b<i>` / `t<i>` / `u<i>`
//   en el espacio 1, con `i` el parámetro de raíz del juego;
// - algunos, además, una tabla auxiliar en `t255` o `t252` del espacio 1 con el paso de
//   cada vista de búfer del montón, y unos pocos de cálculo un directorio de memoria.
#pragma once

#include <compare>
#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include <d3d12.h>
#include <wrl/client.h>

#include "shaders.h"

namespace lt::graphics::host {

// Un sombreador distinto del juego y dónde está su traducción.
struct ShaderSource {
    Digest name{};               // el resumen de su contenido de consola
    std::filesystem::path entry; // el archivo de la caché; vacío si no lo tiene
    // Un sombreador que no dio el juego sino que está en un fichero (los de las
    // operaciones precompiladas): dónde está su traducción se averigua al crear la
    // operación, que es cuando hace falta leerlo, y no al pedirla.
    std::filesystem::path container;
    // Es de trazado de rayos y aquí no se hace: la operación que lo lleve no se crea
    // (son cientos y atascarían la cola de las que sí hacen falta).
    bool left_out = false;
};

// Si un sombreador de consola es de los de trazado de rayos que no se atienden. Los
// mismos que deja fuera la capa de referencia (`pipeline/make.rs`, `left_out`).
bool ray_tracing_only(std::span<const std::uint8_t> console_code);

// Las etapas, en el orden en que las nombra una descripción de operación.
enum PipelineStage : unsigned {
    stage_vertex,
    stage_pixel,
    stage_domain,
    stage_hull,
    stage_geometry,
    stage_compute,
    stage_amplification,
    stage_mesh,
    stage_count,
};

struct InputElement {
    std::string name;
    std::uint32_t index = 0;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    std::uint32_t slot = 0;
    std::uint32_t offset = 0;
    D3D12_INPUT_CLASSIFICATION per = D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA;
    std::uint32_t step = 0;
};

// El estado de dibujo de una operación; lo que la descripción no dice se queda como lo
// deja Direct3D 12 por omisión.
struct GraphicsState {
    D3D12_BLEND_DESC blend{};
    std::uint32_t sample_mask = ~0u;
    D3D12_RASTERIZER_DESC rasterizer{};
    D3D12_DEPTH_STENCIL_DESC1 depth{};
    std::vector<InputElement> inputs;
    D3D12_INDEX_BUFFER_STRIP_CUT_VALUE strip_cut = D3D12_INDEX_BUFFER_STRIP_CUT_VALUE_DISABLED;
    std::int32_t topology = D3D12_PRIMITIVE_TOPOLOGY_TYPE_UNDEFINED; // con los tipos propios de la consola
    D3D12_RT_FORMAT_ARRAY targets{};
    DXGI_FORMAT depth_format = DXGI_FORMAT_UNKNOWN;
    DXGI_SAMPLE_DESC samples{1, 0};

    GraphicsState();
    // Una pieza de una descripción por piezas: su tipo y dónde empieza (por su tipo).
    // Las que no son de estado se dejan pasar.
    void read(std::uint32_t kind, const std::uint8_t* piece);
};

// Tipos de topología que solo tiene la consola: rectángulos de tres vértices y cuadrados.
constexpr std::int32_t topology_rectangles = 19;
constexpr std::int32_t topology_quads = 32;

// Dónde se va a dibujar y con qué forma: lo que una operación precompilada no dice y
// hay que saber para crearla.
struct BoundTargets {
    DXGI_FORMAT colour[8] = {};
    std::uint32_t colours = 0;
    DXGI_FORMAT depth = DXGI_FORMAT_UNKNOWN;
    std::uint32_t samples = 1;
    std::uint32_t kind = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE; // puntos, líneas o triángulos
    bool rectangles = false;                                     // la lista dibuja rectángulos de consola

    friend auto operator<=>(const BoundTargets&, const BoundTargets&) = default;
};

// Lo que se guarda de una operación del juego para poder crearla en la tarjeta.
struct PipelineDescription {
    const ShaderSource* stages[stage_count] = {};
    bool has_state = false;
    GraphicsState state;
    // Una operación precompilada: el juego da programas ya compilados para la consola y,
    // en vez de un estado de dibujo, el bloque de registros de su tarjeta. No nombra
    // destinos ni forma: se crea una en la tarjeta por cada juego de destinos con que
    // se use.
    bool per_targets = false;
    std::vector<std::uint8_t> registers;
    std::vector<std::uint8_t> layout;
    // Estado que el juego cambió al derivarla de otra: piezas (su tipo y sus bytes, con
    // el valor a +4) que se leen encima del estado que sale de los registros.
    std::vector<std::pair<std::uint32_t, std::vector<std::uint8_t>>> overrides;
};

// El estado de dibujo de una operación precompilada para unos destinos. De la capa de
// referencia (`GraphicsState::precompiled`, `crates/victory-gpu/src/pipeline/host.rs`).
GraphicsState precompiled_state(std::span<const std::uint8_t> registers, std::span<const std::uint8_t> layout,
    const BoundTargets& bound);

// Si la operación prueba o escribe profundidad o plantilla (sin crearla).
bool uses_depth(const PipelineDescription& description);

// Si sus dibujos son un pase sobre la pantalla: sin vértices de entrada, sin profundidad
// y con destino. Esos pases rellenan tablas una sola vez (las de luz, al primer
// fotograma del mundo) y son pocos: se les espera más. De la capa de referencia
// (`GraphicsState::screen_pass`).
bool screen_pass(const PipelineDescription& description, const BoundTargets& bound);

// Dónde van en la raíz las cosas de una etapa.
struct StageBinding {
    Stage stage = Stage::vs;
    int user_data_parameter = -1;    // el parámetro de sus constantes, o -1
    std::uint32_t user_data_dwords = 0;
    std::vector<UserData> user_data; // de qué parámetro del juego sale cada palabra
    // (parámetro de raíz del juego, parámetro de la firma de la tarjeta)
    std::vector<std::pair<std::uint8_t, std::uint32_t>> root_cbvs;
    std::vector<std::pair<std::uint8_t, std::uint32_t>> root_srvs;
    std::vector<std::pair<std::uint8_t, std::uint32_t>> root_uavs;
};

// La firma de raíz que piden unos sombreadores traducidos.
struct RootLayout {
    std::vector<D3D12_ROOT_PARAMETER1> parameters;
    std::vector<D3D12_STATIC_SAMPLER_DESC> samplers;
    std::vector<StageBinding> stages;
    D3D12_ROOT_SIGNATURE_FLAGS flags = D3D12_ROOT_SIGNATURE_FLAG_NONE;
};
struct StageShader {
    const Translated* shader = nullptr;
    D3D12_SHADER_VISIBILITY visibility = D3D12_SHADER_VISIBILITY_ALL;
};
RootLayout root_layout(const std::vector<StageShader>& stages, bool compute, bool anisotropic_point_mip);

// Vistas sueltas que no son del juego sino de quien tradujo.
constexpr std::uint8_t slot_strides = 255;
constexpr std::uint8_t slot_table_strides = 252;
constexpr std::uint8_t slot_memory = 254;
constexpr std::uint8_t slot_faults = 253;
constexpr std::uint8_t slot_addresses = 251;
constexpr std::uint8_t slot_nan = 250;

struct HostPipeline {
    Microsoft::WRL::ComPtr<ID3D12PipelineState> state;
    Microsoft::WRL::ComPtr<ID3D12RootSignature> root;
    std::vector<StageBinding> stages;
    bool compute = false;
    bool mesh = false;
    bool rectangles = false; // el juego la dibuja con rectángulos de tres vértices y no hay quien los complete
    bool completes_rectangles = false; // lleva la etapa que dibuja el rectángulo entero
    bool depth_used = false; // prueba o escribe profundidad o plantilla
};

// Crea la operación; `bound` solo cuenta para las precompiladas. Falso, con el motivo en
// una frase, si falta algo o la tarjeta la rechaza.
bool make_pipeline(ID3D12Device* device, const PipelineDescription& description, const BoundTargets& bound,
    HostPipeline& out, std::string& why);

// La etapa que completa los rectángulos de consola detrás de un sombreador de vértices
// traducido (`dxil`): su texto, con las mismas salidas que él registro por registro.
// Falso si su firma no se deja leer o no lleva posición. (rectangles.cpp)
bool rectangle_stage_source(std::span<const std::uint8_t> dxil, std::string& source);

// El formato de PC de un formato de la consola (los suyos de 16 bits de profundidad con
// plantilla no existen en PC), y el formato en que la tarjeta puede dibujar.
DXGI_FORMAT pc_format(std::uint32_t console_format);
DXGI_FORMAT target_format(DXGI_FORMAT format);

} // namespace lt::graphics::host
