// Declaraciones compartidas entre los marcadores del "título" de prueba y su
// autocomprobación. Todo lo exportado lleva enlace C para que su nombre en la tabla
// de exportaciones sea exactamente el que aparece aquí.
#pragma once

#include <cstdint>

#define LT_FX_NOINLINE __declspec(noinline)

namespace lt::fixture {

struct Shape;

struct ThreadReport {
    std::uint64_t first;
    std::uint64_t second;
    std::uintptr_t tls_cell;
    std::uint32_t template_ok;
    std::uint32_t owner_ok;
};

using BinaryOp = std::uint64_t (*)(std::uint64_t, std::uint64_t);
using UnaryOp = std::uint64_t (*)(std::uint64_t);

inline constexpr std::uint32_t kTlsSeed = 2654435761u;
inline constexpr char kTlsTag[16] = "lt-fixture-tls";
inline constexpr std::uint32_t kMaxThreads = 16;
inline constexpr std::uint32_t kCaughtBias = 1000;
inline constexpr std::uint32_t kSehHandled = 4242;
// Código de excepción propio: bits de "definido por la aplicación" más una marca.
inline constexpr std::uint32_t kSehCustomCode = (std::uint32_t{0xE} << 28) | 0x4C54u;
inline constexpr std::uint32_t kOpCount = 4;
inline constexpr std::uint32_t kSwitchCases = 16;

enum TlsStat : std::uint32_t {
    kTlsStatProcessAttach = 0,
    kTlsStatThreadAttach = 1,
    kTlsStatThreadDetach = 2,
    kTlsStatTemplateSeen = 3,
    kTlsStatOwnerBuilt = 4,
    kTlsStatOwnerDestroyed = 5,
    kTlsStatCount = 6,
};

enum SehMode : std::uint32_t {
    kSehModeNone = 0,
    kSehModeAccessViolation = 1,
    kSehModeRaise = 2,
};

extern "C" {

// Datos exportados.
extern std::uint64_t fx_riprel_cell;
extern BinaryOp fx_op_table[kOpCount];

// Direccionamiento relativo a rip.
std::uint64_t fx_riprel_global();

// Excepciones de C++.
void fx_cxx_throw(std::uint32_t code);
std::uint32_t fx_cxx_middle(std::uint32_t code, std::uint32_t* unwound);
std::uint32_t fx_cxx_catch(std::uint32_t code, std::uint32_t* unwound);

// Excepciones estructuradas.
std::uint32_t fx_seh_fault(std::uint32_t mode);
int fx_seh_filter(std::uint32_t code, std::uint32_t* seen_code);
std::uint32_t fx_seh_guard(std::uint32_t mode, std::uint32_t* seen_code);

// Almacenamiento por hilo e hilos.
std::uint64_t fx_tls_touch(std::uint32_t index, std::uint32_t rounds);
std::uintptr_t fx_tls_cell();
std::uint32_t fx_tls_owner_id();
std::uint32_t fx_tls_stat(std::uint32_t which);
void __stdcall fx_tls_callback(void* module, unsigned long reason, void* reserved);
void fx_thread_body(std::uint32_t index, std::uint32_t rounds, ThreadReport* report);
std::uint32_t fx_thread_native(std::uint32_t count, std::uint32_t rounds, ThreadReport* reports);
std::uint32_t fx_thread_std(std::uint32_t count, std::uint32_t rounds, ThreadReport* reports);

// Despacho virtual y tabla de punteros a función.
Shape* fx_virtual_make(std::uint32_t kind);
std::uint64_t fx_virtual_call(Shape* shape, std::uint64_t by);
std::uint64_t fx_op_add(std::uint64_t a, std::uint64_t b);
std::uint64_t fx_op_sub(std::uint64_t a, std::uint64_t b);
std::uint64_t fx_op_xor(std::uint64_t a, std::uint64_t b);
std::uint64_t fx_op_rol(std::uint64_t a, std::uint64_t b);
std::uint64_t fx_table_call(std::uint32_t index, std::uint64_t a, std::uint64_t b);

// Tabla de saltos.
std::uint64_t fx_switch_dense(std::uint32_t selector, std::uint64_t value);

// Funciones en ensamblador (fixture_asm.asm).
std::uint64_t fx_asm_frame(UnaryOp callback, std::uint64_t argument);
std::uint64_t fx_asm_leaf(std::uint64_t a, std::uint64_t b);
void* fx_asm_tls_base();
void fx_asm_ret();
std::uint64_t fx_asm_backedge(std::uint64_t count);
std::uint64_t fx_asm_riprel(std::uint64_t addend);
std::uint64_t fx_asm_call_target(UnaryOp callback, std::uint64_t argument);
std::uint64_t fx_asm_call_first(UnaryOp callback, std::uint64_t argument);
std::uint64_t fx_asm_short_branch(std::uint64_t a);
void fx_asm_scan_clwb(void* line);
void fx_asm_scan_clzero(void* line);
void fx_asm_zero_lines(void* begin, void* end);
std::uint64_t fx_asm_insert_field(std::uint64_t into, std::uint64_t from);

}  // extern "C"

}  // namespace lt::fixture
