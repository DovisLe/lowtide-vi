// Pruebas del gestor de ganchos. Cargan el título de prueba como biblioteca dentro de
// este proceso y enganchan sus funciones, que es lo que más adelante se hará con el
// ejecutable de verdad.
//
// Uso: lt_hook_tests <ruta de lt_fixture_module.dll>

#include "lt/core/telemetry.h"
#include "lt/hook/code_zone.h"
#include "lt/hook/decode.h"
#include "lt/hook/hook_manager.h"
#include "lt/hook/patch_plan.h"
#include "lt/hook/typed.h"
#include "lt/titledb/database.h"
#include "lt/titledb/files.h"
#include "lt/titledb/symbolize.h"

#include "check.h"
#include "fixture.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <filesystem>
#include <map>
#include <string>
#include <thread>
#include <vector>

#include <windows.h>

using namespace lt::hook;
using lt::fixture::Shape;
using lt::fixture::ThreadReport;
using lt::fixture::UnaryOp;
using lt::titledb::FunctionRow;
using lt::titledb::TitleDb;

namespace {

using U64 = std::uint64_t;
using U32 = std::uint32_t;

// ---------------------------------------------------------------------------------
// El título de prueba, cargado
// ---------------------------------------------------------------------------------

struct Title {
    HMODULE module = nullptr;
    std::uint8_t* base = nullptr;
    TitleDb db;

    ModuleView view() const
    {
        ModuleView result;
        result.base = base;
        result.size = db.image_size;
        result.db = &db;
        return result;
    }

    void* address(const char* name) const { return reinterpret_cast<void*>(GetProcAddress(module, name)); }

    U32 rva(const char* name) const
    {
        return static_cast<U32>(static_cast<std::uint8_t*>(address(name)) - base);
    }

    template <class Signature>
    Signature* fn(const char* name) const
    {
        return reinterpret_cast<Signature*>(address(name));
    }
};

Title g_title;

bool load_title(const std::filesystem::path& path)
{
    std::string error;
    std::vector<std::uint8_t> file;
    lt::titledb::FunctionTableStats stats;
    if (!lt::titledb::read_file(path, file, error) || !lt::titledb::scan_file_bytes(file, g_title.db, stats, error)) {
        std::printf("no se puede analizar el título de prueba: %s\n", error.c_str());
        return false;
    }
    g_title.module = LoadLibraryW(path.c_str());
    if (g_title.module == nullptr) {
        std::printf("no se puede cargar el título de prueba (error %lu)\n", GetLastError());
        return false;
    }
    g_title.base = reinterpret_cast<std::uint8_t*>(g_title.module);
    std::printf("título de prueba: %zu funciones en la tabla, cargado en %p\n", g_title.db.functions.size(),
        static_cast<void*>(g_title.base));
    return true;
}

std::unique_ptr<HookManager> make_manager(const HookManager::Options& options = {})
{
    std::string error;
    std::unique_ptr<HookManager> manager = HookManager::create(g_title.view(), options, error);
    if (manager == nullptr) {
        std::printf("no se puede crear el gestor: %s\n", error.c_str());
    }
    return manager;
}

// Extensión de la función que contiene `address`, según la tabla de Windows.
bool in_function(U64 address, const void* function)
{
    DWORD64 base = 0;
    const RUNTIME_FUNCTION* entry = RtlLookupFunctionEntry(reinterpret_cast<DWORD64>(function), &base, nullptr);
    return entry != nullptr && address >= base + entry->BeginAddress && address < base + entry->EndAddress;
}

// Recorre la pila desde aquí con el mismo mecanismo que usan las excepciones y los
// depuradores, y devuelve la dirección de cada marco.
__declspec(noinline) std::size_t walk_stack(U64* frames, std::size_t capacity)
{
    CONTEXT context;
    RtlCaptureContext(&context);
    std::size_t count = 0;
    while (count < capacity && context.Rip != 0) {
        frames[count++] = context.Rip;
        DWORD64 base = 0;
        RUNTIME_FUNCTION* entry = RtlLookupFunctionEntry(context.Rip, &base, nullptr);
        if (entry == nullptr) {
            // Sin datos de desenrollado se trata como función hoja.
            context.Rip = *reinterpret_cast<DWORD64*>(context.Rsp);
            context.Rsp += 8;
        } else {
            void* handler_data = nullptr;
            DWORD64 establisher = 0;
            RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, context.Rip, entry, &context, &handler_data, &establisher,
                nullptr);
        }
    }
    return count;
}

// Cuenta cuántas veces se destruye: hace visible que un marco se desenrolló.
int g_guard_destroyed = 0;
struct Guard {
    ~Guard() { ++g_guard_destroyed; }
};

// ---------------------------------------------------------------------------------
// Lectura de instrucciones y plan de parche, sobre bytes escritos a mano
// ---------------------------------------------------------------------------------

void test_decode()
{
    Instruction instruction;

    const std::uint8_t rip_load[] = {0x48, 0x8B, 0x05, 0x10, 0x00, 0x00, 0x00};
    LT_CHECK(decode(rip_load, sizeof(rip_load), instruction));
    LT_CHECK_EQ(int{instruction.length}, 7);
    LT_CHECK(instruction.has_rip_displacement && !instruction.has_relative_immediate);
    LT_CHECK_EQ(int{instruction.displacement_offset}, 3);
    LT_CHECK_EQ(instruction.rip_target(1000), U64{1000 + 7 + 0x10});
    LT_CHECK(instruction.flow == Instruction::Flow::none);

    const std::uint8_t call_near[] = {0xE8, 0xFB, 0xFF, 0xFF, 0xFF};
    LT_CHECK(decode(call_near, sizeof(call_near), instruction));
    LT_CHECK(instruction.flow == Instruction::Flow::call && instruction.has_relative_immediate);
    LT_CHECK_EQ(int{instruction.immediate_size}, 4);
    LT_CHECK_EQ(instruction.branch_target(1000), U64{1000}); // se llama a sí misma

    const std::uint8_t short_cond[] = {0x74, 0x05};
    LT_CHECK(decode(short_cond, sizeof(short_cond), instruction));
    LT_CHECK(instruction.flow == Instruction::Flow::cond_jump);
    LT_CHECK_EQ(int{instruction.immediate_size}, 1);
    LT_CHECK(!instruction.unsupported_relative);

    const std::uint8_t short_jump[] = {0xEB, 0xFE};
    LT_CHECK(decode(short_jump, sizeof(short_jump), instruction));
    LT_CHECK(instruction.flow == Instruction::Flow::jump && !instruction.indirect);

    const std::uint8_t jump_register[] = {0xFF, 0xE0};
    LT_CHECK(decode(jump_register, sizeof(jump_register), instruction));
    LT_CHECK(instruction.flow == Instruction::Flow::jump && instruction.indirect);

    const std::uint8_t jump_slot[] = {0xFF, 0x25, 0x00, 0x01, 0x00, 0x00};
    LT_CHECK(decode(jump_slot, sizeof(jump_slot), instruction));
    LT_CHECK(instruction.flow == Instruction::Flow::jump && instruction.indirect && instruction.has_rip_displacement);

    const std::uint8_t count_branch[] = {0xE3, 0x02};
    LT_CHECK(decode(count_branch, sizeof(count_branch), instruction));
    LT_CHECK(instruction.unsupported_relative);

    const std::uint8_t loop_branch[] = {0xE2, 0xFE};
    LT_CHECK(decode(loop_branch, sizeof(loop_branch), instruction));
    LT_CHECK(instruction.unsupported_relative);

    const std::uint8_t ret[] = {0xC3};
    LT_CHECK(decode(ret, sizeof(ret), instruction));
    LT_CHECK(instruction.flow == Instruction::Flow::ret);
    LT_CHECK_EQ(int{instruction.length}, 1);

    const std::uint8_t trap[] = {0xCC};
    LT_CHECK(decode(trap, sizeof(trap), instruction));
    LT_CHECK(instruction.flow == Instruction::Flow::trap);

    // Lectura segmentada: mov rax, gs:[58h]. No es relativa a rip.
    const std::uint8_t tls_load[] = {0x65, 0x48, 0x8B, 0x04, 0x25, 0x58, 0x00, 0x00, 0x00};
    LT_CHECK(decode(tls_load, sizeof(tls_load), instruction));
    LT_CHECK_EQ(int{instruction.length}, 9);
    LT_CHECK(!instruction.is_relative());

    // Instrucción cortada: nunca se lee más allá de lo disponible.
    LT_CHECK(!decode(rip_load, 3, instruction));
    LT_CHECK(!decode(call_near, 1, instruction));
    LT_CHECK(!decode(rip_load, 0, instruction));
}

void test_plan()
{
    PatchPlan plan;
    PatchReject reject = PatchReject::none;
    std::string detail;

    // Prólogo corriente: mov [rsp+8], rbx / push rdi / sub rsp, 20h / ... / ret
    const std::uint8_t plain[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83, 0xEC, 0x20, 0x90, 0xC3};
    LT_CHECK(plan_patch(plain, sizeof(plain), sizeof(plain), plan, reject, detail));
    LT_CHECK_EQ(plan.moved_bytes, std::size_t{5});
    LT_CHECK_EQ(plan.moved.size(), std::size_t{1});
    LT_CHECK(!plan.ends_flow);
    LT_CHECK_EQ(plan.trampoline_bytes, std::size_t{5 + 6});
    LT_CHECK_EQ(plan.first_resized_offset, std::size_t{5});
    LT_CHECK(plan.body_scanned);
    LT_CHECK_EQ(plan.body_bytes, sizeof(plain));

    // Instrucciones cortas: se mueven enteras las que haga falta, nunca media.
    const std::uint8_t pushes[] = {0x55, 0x53, 0x48, 0x83, 0xEC, 0x28, 0x90, 0xC3};
    LT_CHECK(plan_patch(pushes, sizeof(pushes), sizeof(pushes), plan, reject, detail));
    LT_CHECK_EQ(plan.moved_bytes, std::size_t{6});
    LT_CHECK_EQ(plan.moved.size(), std::size_t{3});

    // Una sola instrucción y ret: no queda sitio.
    const std::uint8_t only_ret[] = {0xC3, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC};
    LT_CHECK(!plan_patch(only_ret, 0, sizeof(only_ret), plan, reject, detail));
    LT_CHECK(reject == PatchReject::too_short);
    LT_CHECK(!plan_patch(plain, 4, sizeof(plain), plan, reject, detail));
    LT_CHECK(reject == PatchReject::too_short);

    // Cinco bytes justos acabados en ret: cabe, y el trampolín no salta de vuelta.
    const std::uint8_t tiny[] = {0x48, 0x8D, 0x04, 0x51, 0xC3};
    LT_CHECK(plan_patch(tiny, 0, sizeof(tiny), plan, reject, detail));
    LT_CHECK(plan.ends_flow);
    LT_CHECK_EQ(plan.trampoline_bytes, std::size_t{5});
    LT_CHECK_EQ(plan.body_bytes, std::size_t{5});

    // xor eax, eax / otra: add rax, rcx / dec rcx / jnz otra / ret
    const std::uint8_t backedge[] = {0x33, 0xC0, 0x48, 0x03, 0xC1, 0x48, 0xFF, 0xC9, 0x75, 0xF8, 0xC3};
    LT_CHECK(!plan_patch(backedge, 0, sizeof(backedge), plan, reject, detail));
    LT_CHECK(reject == PatchReject::incoming_branch);
    LT_CHECK(lt_test::contains(detail, "+0x8") && lt_test::contains(detail, "+0x2"));
    LT_CHECK(!plan_patch(backedge, sizeof(backedge), sizeof(backedge), plan, reject, detail));
    LT_CHECK(reject == PatchReject::incoming_branch);

    // Un bucle que vuelve al inicio exacto de la función: con el gancho puesto cada
    // vuelta pasaría por él, como una llamada nueva. Se rechaza, esté el salto en el
    // cuerpo o entre las instrucciones movidas.
    const std::uint8_t self_loop[] = {0x48, 0xFF, 0xC9, 0x90, 0x90, 0x75, 0xF9, 0xC3};
    LT_CHECK(!plan_patch(self_loop, 0, sizeof(self_loop), plan, reject, detail));
    LT_CHECK(reject == PatchReject::loops_to_start);
    LT_CHECK(lt_test::contains(detail, "+0x5"));
    const std::uint8_t tight_loop[] = {0x48, 0xFF, 0xC9, 0x75, 0xFB, 0xC3};
    LT_CHECK(!plan_patch(tight_loop, 0, sizeof(tight_loop), plan, reject, detail));
    LT_CHECK(reject == PatchReject::loops_to_start);
    LT_CHECK(!plan_patch(tight_loop, sizeof(tight_loop), sizeof(tight_loop), plan, reject, detail));
    LT_CHECK(reject == PatchReject::loops_to_start);

    // Tamaño desconocido: la función no acaba en el primer ret si un salto ya visto
    // apunta justo detrás. Aquí "je" salta al byte siguiente al ret, y desde allí otro
    // salto vuelve a los bytes movidos.
    //   xor eax, eax / L0: inc rax / cmp rax, rcx / je L1 / ret / L1: dec rcx / jnz L0 / ret
    const std::uint8_t after_ret[] = {0x33, 0xC0, 0x48, 0xFF, 0xC0, 0x48, 0x3B, 0xC1, 0x74, 0x01, 0xC3, // lt-guard: allow bytes escritos para la prueba
        0x48, 0xFF, 0xC9, 0x75, 0xF2, 0xC3};
    LT_CHECK(!plan_patch(after_ret, sizeof(after_ret), sizeof(after_ret), plan, reject, detail));
    LT_CHECK(reject == PatchReject::incoming_branch);
    LT_CHECK(!plan_patch(after_ret, 0, sizeof(after_ret), plan, reject, detail));
    LT_CHECK(reject == PatchReject::incoming_branch);

    // Lo mismo cuando el salto que alarga la función es una de las instrucciones movidas.
    //   test ecx, ecx / jnz L1 / L0: xor eax, eax / ret / L1: dec ecx / js L0 / mov eax, ecx / ret
    const std::uint8_t moved_branch[] = {0x85, 0xC9, 0x75, 0x03, 0x33, 0xC0, 0xC3, 0xFF, 0xC9, 0x78, 0xF9,
        0x8B, 0xC1, 0xC3};
    LT_CHECK(!plan_patch(moved_branch, sizeof(moved_branch), sizeof(moved_branch), plan, reject, detail));
    LT_CHECK(reject == PatchReject::incoming_branch);
    LT_CHECK(!plan_patch(moved_branch, 0, sizeof(moved_branch), plan, reject, detail));
    LT_CHECK(reject == PatchReject::incoming_branch);

    // Y sin salto de vuelta la misma forma se acepta, leída hasta su último ret.
    const std::uint8_t two_exits[] = {0x85, 0xC9, 0x75, 0x03, 0x33, 0xC0, 0xC3, 0xFF, 0xC9, 0x90, 0x90,
        0x8B, 0xC1, 0xC3};
    LT_CHECK(plan_patch(two_exits, 0, sizeof(two_exits), plan, reject, detail));
    LT_CHECK(plan.body_scanned);
    LT_CHECK_EQ(plan.body_bytes, sizeof(two_exits));

    // Salto condicional dentro de los propios bytes movidos.
    const std::uint8_t inner[] = {0x74, 0x01, 0x90, 0x90, 0x90, 0xC3};
    LT_CHECK(!plan_patch(inner, 0, sizeof(inner), plan, reject, detail));
    LT_CHECK(reject == PatchReject::incoming_branch);

    const std::uint8_t count_branch[] = {0xE3, 0x05, 0x90, 0x90, 0x90, 0x90, 0x90, 0xC3};
    LT_CHECK(!plan_patch(count_branch, 0, sizeof(count_branch), plan, reject, detail));
    LT_CHECK(reject == PatchReject::unsupported_relative);

    // Bytes que no son ninguna instrucción (prefijos sin nada detrás).
    const std::uint8_t garbage[] = {0xF0, 0xF0, 0xF0, 0xF0, 0xF0, 0xF0, 0xF0, 0xF0};
    LT_CHECK(!plan_patch(garbage, 0, sizeof(garbage), plan, reject, detail));
    LT_CHECK(reject == PatchReject::undecodable);
}

// El trampolín se escribe en otra dirección: todo lo relativo tiene que seguir apuntando
// al mismo sitio que en la función.
void test_trampoline_bytes()
{
    PatchPlan plan;
    PatchReject reject = PatchReject::none;
    std::string detail;
    std::uint8_t out[64];
    const U64 function_address = 0x10000;
    const U64 trampoline_address = 0x90000;

    auto rel32_at = [&](std::size_t offset) {
        std::int32_t value = 0;
        std::memcpy(&value, out + offset, 4);
        return value;
    };

    // mov rax, [rip+100h] / ret ...
    const std::uint8_t rip_load[] = {0x48, 0x8B, 0x05, 0x00, 0x01, 0x00, 0x00, 0xC3};
    LT_CHECK(plan_patch(rip_load, sizeof(rip_load), sizeof(rip_load), plan, reject, detail));
    LT_CHECK_EQ(plan.moved_bytes, std::size_t{7});
    LT_CHECK(plan.moved[0].kind == MovedInstruction::Kind::rip_operand);
    // El plan guarda destinos absolutos calculados sobre los bytes de verdad; aquí se
    // simula que la función está en otra dirección, y los destinos se corrigen igual.
    const U64 real_address = reinterpret_cast<U64>(&rip_load[0]);
    for (MovedInstruction& moved : plan.moved) {
        moved.target = moved.target - real_address + function_address;
    }
    LT_CHECK(emit_trampoline(rip_load, function_address, plan, out, trampoline_address, 0, detail));
    LT_CHECK(std::memcmp(out, rip_load, 3) == 0);
    LT_CHECK_EQ(trampoline_address + 7 + static_cast<U64>(static_cast<std::int64_t>(rel32_at(3))),
        function_address + 7 + 0x100);
    // Salto de vuelta: prefijo, salto relativo y destino la primera instrucción no movida.
    LT_CHECK_EQ(int{out[7]}, 0x3E);
    LT_CHECK_EQ(int{out[8]}, 0xE9);
    LT_CHECK_EQ(trampoline_address + 13 + static_cast<U64>(static_cast<std::int64_t>(rel32_at(9))),
        function_address + 7);

    // test rcx, rcx / jz +10h / ...: el salto corto pasa a la forma larga.
    const std::uint8_t short_cond[] = {0x48, 0x85, 0xC9, 0x74, 0x10, 0x90, 0x90, 0xC3};
    LT_CHECK(plan_patch(short_cond, sizeof(short_cond), sizeof(short_cond), plan, reject, detail));
    LT_CHECK_EQ(plan.moved_bytes, std::size_t{5});
    LT_CHECK_EQ(plan.first_resized_offset, std::size_t{3});
    LT_CHECK(plan.moved[1].kind == MovedInstruction::Kind::widen_cond);
    LT_CHECK_EQ(plan.trampoline_bytes, std::size_t{3 + 6 + 6});
    const U64 short_real = reinterpret_cast<U64>(&short_cond[0]);
    for (MovedInstruction& moved : plan.moved) {
        if (moved.kind != MovedInstruction::Kind::copy) {
            moved.target = moved.target - short_real + function_address;
        }
    }
    LT_CHECK(emit_trampoline(short_cond, function_address, plan, out, trampoline_address, 0, detail));
    LT_CHECK_EQ(int{out[3]}, 0x0F);
    LT_CHECK_EQ(int{out[4]}, 0x84);
    LT_CHECK_EQ(trampoline_address + 9 + static_cast<U64>(static_cast<std::int64_t>(rel32_at(5))),
        function_address + 5 + 0x10);

    // jmp corto al principio: pasa a salto largo y, como corta el flujo, no hay vuelta.
    const std::uint8_t short_jump[] = {0xEB, 0x20, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC};
    LT_CHECK(!plan_patch(short_jump, 0, sizeof(short_jump), plan, reject, detail));
    LT_CHECK(reject == PatchReject::too_short);

    // sub rsp, 28h / call +10h / ...: una llamada entre los bytes movidos. En el trampolín
    // se convierte en "apila la dirección de retorno original y salta", para que quien es
    // llamado vuelva a la función y no al trampolín.
    const std::uint8_t early_call[] = {0x48, 0x83, 0xEC, 0x28, 0xE8, 0x10, 0x00, 0x00, 0x00, 0x90, 0xC3};
    const U64 slot_address = 0x98000;
    LT_CHECK(plan_patch(early_call, sizeof(early_call), sizeof(early_call), plan, reject, detail));
    LT_CHECK_EQ(plan.moved_bytes, std::size_t{9});
    LT_CHECK(plan.call_returns_to_function && !plan.ends_flow);
    LT_CHECK(plan.moved[1].kind == MovedInstruction::Kind::call_direct);
    LT_CHECK_EQ(plan.first_resized_offset, std::size_t{4});
    LT_CHECK_EQ(plan.trampoline_bytes, std::size_t{4 + 6 + 5}); // sin salto de vuelta
    const U64 call_real = reinterpret_cast<U64>(&early_call[0]);
    plan.moved[1].target = plan.moved[1].target - call_real + function_address;
    LT_CHECK(!emit_trampoline(early_call, function_address, plan, out, trampoline_address, 0, detail));
    LT_CHECK(emit_trampoline(early_call, function_address, plan, out, trampoline_address, slot_address, detail));
    LT_CHECK(std::memcmp(out, early_call, 4) == 0);
    LT_CHECK_EQ(int{out[4]}, 0xFF);
    LT_CHECK_EQ(int{out[5]}, 0x35);
    LT_CHECK_EQ(trampoline_address + 10 + static_cast<U64>(static_cast<std::int64_t>(rel32_at(6))), slot_address);
    LT_CHECK_EQ(int{out[10]}, 0xE9);
    LT_CHECK_EQ(trampoline_address + 15 + static_cast<U64>(static_cast<std::int64_t>(rel32_at(11))),
        function_address + 9 + 0x10);

    // Llamada por una casilla relativa a rip: llamar pasa a saltar, y la casilla se
    // sigue encontrando.
    const std::uint8_t slot_call[] = {0x48, 0x83, 0xEC, 0x28, 0xFF, 0x15, 0x00, 0x01, 0x00, 0x00, 0x90, 0xC3};
    LT_CHECK(plan_patch(slot_call, sizeof(slot_call), sizeof(slot_call), plan, reject, detail));
    LT_CHECK_EQ(plan.moved_bytes, std::size_t{10});
    LT_CHECK(plan.moved[1].kind == MovedInstruction::Kind::call_indirect && plan.moved[1].rip_relative);
    // El salto que sustituye a una llamada indirecta lleva delante el prefijo de 64
    // bits: es la forma que el desenrollado de Windows toma por un salto de salida.
    LT_CHECK_EQ(plan.trampoline_bytes, std::size_t{4 + 6 + 7});
    const U64 slot_real = reinterpret_cast<U64>(&slot_call[0]);
    plan.moved[1].target = plan.moved[1].target - slot_real + function_address;
    LT_CHECK(emit_trampoline(slot_call, function_address, plan, out, trampoline_address, slot_address, detail));
    LT_CHECK_EQ(int{out[10]}, 0x48);
    LT_CHECK_EQ(int{out[11]}, 0xFF);
    LT_CHECK_EQ(int{out[12]}, 0x25);
    LT_CHECK_EQ(trampoline_address + 17 + static_cast<U64>(static_cast<std::int64_t>(rel32_at(13))),
        function_address + 10 + 0x100);

    // Llamada por registro.
    const std::uint8_t register_call[] = {0x48, 0x83, 0xEC, 0x28, 0xFF, 0xD0, 0x90, 0xC3};
    LT_CHECK(plan_patch(register_call, sizeof(register_call), sizeof(register_call), plan, reject, detail));
    LT_CHECK_EQ(plan.moved_bytes, std::size_t{6});
    LT_CHECK_EQ(plan.trampoline_bytes, std::size_t{4 + 6 + 3});
    LT_CHECK(emit_trampoline(register_call, function_address, plan, out, trampoline_address, slot_address, detail));
    LT_CHECK_EQ(int{out[10]}, 0x48);
    LT_CHECK_EQ(int{out[11]}, 0xFF);
    LT_CHECK_EQ(int{out[12]}, 0xE0); // jmp rax

    // Por un registro extendido (call r8): el prefijo que ya traía gana el bit de 64 bits.
    const std::uint8_t extended_call[] = {0x48, 0x83, 0xEC, 0x28, 0x41, 0xFF, 0xD0, 0x90, 0xC3};
    LT_CHECK(plan_patch(extended_call, sizeof(extended_call), sizeof(extended_call), plan, reject, detail));
    LT_CHECK_EQ(plan.moved_bytes, std::size_t{7});
    LT_CHECK_EQ(plan.trampoline_bytes, std::size_t{4 + 6 + 3});
    LT_CHECK(emit_trampoline(extended_call, function_address, plan, out, trampoline_address, slot_address, detail));
    LT_CHECK_EQ(int{out[10]}, 0x49);
    LT_CHECK_EQ(int{out[11]}, 0xFF);
    LT_CHECK_EQ(int{out[12]}, 0xE0); // jmp r8

    // Por memoria que no es relativa a rip (call [rcx+8]).
    const std::uint8_t member_call[] = {0x48, 0x83, 0xEC, 0x28, 0xFF, 0x51, 0x08, 0x90, 0xC3};
    LT_CHECK(plan_patch(member_call, sizeof(member_call), sizeof(member_call), plan, reject, detail));
    LT_CHECK(emit_trampoline(member_call, function_address, plan, out, trampoline_address, slot_address, detail));
    LT_CHECK_EQ(int{out[10]}, 0x48);
    LT_CHECK_EQ(int{out[11]}, 0xFF);
    LT_CHECK_EQ(int{out[12]}, 0x61); // jmp [rcx+8]
    LT_CHECK_EQ(int{out[13]}, 0x08);

    // Con otro prefijo delante no se sabe poner el de 64 bits donde hace falta.
    const std::uint8_t prefixed_call[] = {0x48, 0x83, 0xEC, 0x28, 0x3E, 0xFF, 0xD0, 0x90, 0xC3};
    LT_CHECK(!plan_patch(prefixed_call, sizeof(prefixed_call), sizeof(prefixed_call), plan, reject, detail));
    LT_CHECK(reject == PatchReject::unsupported_relative);

    // Salto incondicional directo entre los bytes movidos, con la pila ya reservada:
    // sale con el mismo prefijo que el salto de vuelta, corto o largo.
    const std::uint8_t moved_jump[] = {0x48, 0x83, 0xEC, 0x28, 0xEB, 0x10, 0x90, 0xC3};
    LT_CHECK(plan_patch(moved_jump, sizeof(moved_jump), sizeof(moved_jump), plan, reject, detail));
    LT_CHECK_EQ(plan.moved_bytes, std::size_t{6});
    LT_CHECK(plan.ends_flow);
    LT_CHECK_EQ(plan.trampoline_bytes, std::size_t{4 + 6});
    const U64 jump_real = reinterpret_cast<U64>(&moved_jump[0]);
    plan.moved[1].target = plan.moved[1].target - jump_real + function_address;
    LT_CHECK(emit_trampoline(moved_jump, function_address, plan, out, trampoline_address, 0, detail));
    LT_CHECK_EQ(int{out[4]}, 0x3E);
    LT_CHECK_EQ(int{out[5]}, 0xE9);
    LT_CHECK_EQ(trampoline_address + 10 + static_cast<U64>(static_cast<std::int64_t>(rel32_at(6))),
        function_address + 6 + 0x10);
    const std::uint8_t moved_long_jump[] = {0x48, 0x83, 0xEC, 0x28, 0xE9, 0x00, 0x01, 0x00, 0x00, 0xC3};
    LT_CHECK(plan_patch(moved_long_jump, sizeof(moved_long_jump), sizeof(moved_long_jump), plan, reject, detail));
    LT_CHECK_EQ(plan.trampoline_bytes, std::size_t{4 + 6});
    LT_CHECK_EQ(plan.first_resized_offset, std::size_t{4});
    const U64 long_real = reinterpret_cast<U64>(&moved_long_jump[0]);
    plan.moved[1].target = plan.moved[1].target - long_real + function_address;
    LT_CHECK(emit_trampoline(moved_long_jump, function_address, plan, out, trampoline_address, 0, detail));
    LT_CHECK_EQ(int{out[4]}, 0x3E);
    LT_CHECK_EQ(int{out[5]}, 0xE9);
    LT_CHECK_EQ(trampoline_address + 10 + static_cast<U64>(static_cast<std::int64_t>(rel32_at(6))),
        function_address + 9 + 0x100);

    // Llamada que no es la última instrucción movida: lo que la sigue no se ejecutaría.
    const std::uint8_t first_call[] = {0xFF, 0xD0, 0x90, 0x90, 0x90, 0x90, 0xC3};
    LT_CHECK(!plan_patch(first_call, sizeof(first_call), sizeof(first_call), plan, reject, detail));
    LT_CHECK(reject == PatchReject::early_call);

    // Llamada a través de rsp: apilar la dirección de retorno cambiaría el operando.
    const std::uint8_t stack_call[] = {0x48, 0x83, 0xEC, 0x28, 0xFF, 0x14, 0x24, 0x90, 0xC3};
    LT_CHECK(!plan_patch(stack_call, sizeof(stack_call), sizeof(stack_call), plan, reject, detail));
    LT_CHECK(reject == PatchReject::unsupported_relative);

    // Un destino a más de 2 GiB del trampolín no se puede alcanzar.
    LT_CHECK(plan_patch(rip_load, sizeof(rip_load), sizeof(rip_load), plan, reject, detail));
    plan.moved[0].target = 0x10000;
    LT_CHECK(!emit_trampoline(rip_load, 0x10000, plan, out, 0x300000000ull, 0, detail));

    LT_CHECK(fits_rel32(0x1000, 0x1000 + 0x7FFFFFFFull));
    LT_CHECK(!fits_rel32(0x1000, 0x1000 + 0x80000000ull));
    LT_CHECK(fits_rel32(0x80001000ull, 0x1000));
    LT_CHECK(!fits_rel32(0x80001001ull, 0x1000));
}

// ---------------------------------------------------------------------------------
// Zona de código
// ---------------------------------------------------------------------------------

void test_zone()
{
    std::string error;
    CodeZone::Sizes sizes;
    sizes.code_bytes = 0x3000;
    sizes.data_bytes = 0x2000;
    std::unique_ptr<CodeZone> zone = CodeZone::create_near(g_title.base, g_title.db.image_size, sizes, error);
    LT_CHECK(zone != nullptr);
    if (zone == nullptr) {
        std::printf("zona: %s\n", error.c_str());
        return;
    }
    // Cualquier byte de la zona alcanza cualquier byte del módulo y al revés.
    const auto zone_low = reinterpret_cast<U64>(zone->base());
    const U64 zone_high = zone_low + zone->size();
    const auto module_low = reinterpret_cast<U64>(g_title.base);
    const U64 module_high = module_low + g_title.db.image_size;
    LT_CHECK(fits_rel32(zone_low, module_high) && fits_rel32(zone_high, module_low));
    LT_CHECK(fits_rel32(module_low, zone_high) && fits_rel32(module_high, zone_low));
    LT_CHECK(zone_high <= module_low || zone_low >= module_high);

    std::uint8_t* first = zone->allocate_code(10);
    std::uint8_t* second = zone->allocate_code(1, 16);
    LT_CHECK(first == zone->code_begin());
    LT_CHECK(second == first + 16);
    LT_CHECK_EQ(int{first[0]}, 0xCC);
    first[0] = 0xC3; // se puede escribir mientras no esté sellada
    LT_CHECK(zone->contains_code(first) && zone->contains(first));
    LT_CHECK(zone->allocate_code(0x4000) == nullptr);
    LT_CHECK(zone->allocate_code(0) == nullptr);

    std::uint8_t* data = zone->allocate_data(8);
    LT_CHECK(data != nullptr && data == zone->code_end());
    LT_CHECK(!zone->contains_code(data) && zone->contains(data));
    LT_CHECK_EQ(int{data[0]}, 0);
    LT_CHECK(zone->allocate_data(0x2000) == nullptr);
    LT_CHECK(!zone->contains(zone->base() + zone->size()));

    // El código se ejecuta de verdad.
    LT_CHECK_EQ(int{first[0]}, 0xC3);
    reinterpret_cast<void (*)()>(first)();

    LT_CHECK(zone->seal());
    LT_CHECK(zone->sealed());
    LT_CHECK(zone->allocate_code(1) == nullptr);
    MEMORY_BASIC_INFORMATION info;
    LT_CHECK(VirtualQuery(first, &info, sizeof(info)) != 0);
    LT_CHECK_EQ(static_cast<unsigned long>(info.Protect), static_cast<unsigned long>(PAGE_EXECUTE_READ));
    LT_CHECK(VirtualQuery(data, &info, sizeof(info)) != 0);
    LT_CHECK_EQ(static_cast<unsigned long>(info.Protect), static_cast<unsigned long>(PAGE_READWRITE));
    // Los datos siguen admitiendo reservas y escrituras: ahí viven los interruptores.
    std::uint8_t* more = zone->allocate_data(8);
    LT_CHECK(more != nullptr);
    if (more != nullptr) {
        more[0] = 1;
    }
    reinterpret_cast<void (*)()>(first)();
}

// La zona se busca primero por encima del módulo y, si no hay sitio, por debajo. Aquí se
// fabrica un módulo que no tiene nada libre por encima ni en los 512 MiB de debajo: la
// zona tiene que aparecer más abajo todavía, pero al alcance.
void test_zone_below()
{
    const std::size_t reserved_size = std::size_t{3} << 30;
    const std::size_t module_offset = std::size_t{512} << 20;
    auto* const reserved = static_cast<std::uint8_t*>(VirtualAlloc(nullptr, reserved_size, MEM_RESERVE, PAGE_NOACCESS));
    LT_CHECK(reserved != nullptr);
    if (reserved == nullptr) {
        return;
    }
    const std::uint8_t* const fake_module = reserved + module_offset;
    const std::size_t fake_size = 0x10000;
    std::string error;
    std::unique_ptr<CodeZone> zone = CodeZone::create_near(fake_module, fake_size, CodeZone::Sizes{}, error);
    LT_CHECK(zone != nullptr);
    if (zone != nullptr) {
        const auto zone_low = reinterpret_cast<U64>(zone->base());
        const U64 zone_high = zone_low + zone->size();
        const auto module_low = reinterpret_cast<U64>(fake_module);
        LT_CHECK(zone_high <= reinterpret_cast<U64>(reserved));
        LT_CHECK(fits_rel32(zone_low, module_low + fake_size) && fits_rel32(module_low + fake_size, zone_low));
        LT_CHECK(fits_rel32(zone_high, module_low) && fits_rel32(module_low, zone_high));
    } else {
        std::printf("zona por debajo: %s\n", error.c_str());
    }
    zone.reset();

    // Un módulo sin nada libre a su alcance, ni por encima ni por debajo: no hay zona, y
    // se dice por qué.
    const std::uint8_t* const buried = reserved + (std::size_t{3} << 29);
    // El módulo queda a 1,5 GiB de cada extremo de la reserva, menos de los 2 GiB de
    // alcance: solo es un caso sin salida si lo de fuera también está ocupado, así que
    // aquí basta con comprobar que la zona, si sale, no pisa la reserva.
    zone = CodeZone::create_near(buried, fake_size, CodeZone::Sizes{}, error);
    if (zone != nullptr) {
        const auto zone_low = reinterpret_cast<U64>(zone->base());
        LT_CHECK(zone_low + zone->size() <= reinterpret_cast<U64>(reserved)
            || zone_low >= reinterpret_cast<U64>(reserved) + reserved_size);
    }
    zone.reset();
    VirtualFree(reserved, 0, MEM_RELEASE);
}

// ---------------------------------------------------------------------------------
// 1. Sustituir una función cuyo inicio usa direcciones relativas
// ---------------------------------------------------------------------------------

TypedHook<U64()> g_riprel_hook;
TypedHook<U64(U64)> g_asm_riprel_hook;

U64 riprel_replacement()
{
    return g_riprel_hook.original() + 1000;
}

U64 asm_riprel_replacement(U64 addend)
{
    return g_asm_riprel_hook.original(addend) * 2;
}

void test_replace_relative_start()
{
    std::unique_ptr<HookManager> manager = make_manager();
    LT_CHECK(manager != nullptr);
    if (manager == nullptr) {
        return;
    }
    auto* const cell = static_cast<volatile U64*>(g_title.address("fx_riprel_cell"));
    auto* const riprel_global = g_title.fn<U64()>("fx_riprel_global");
    auto* const asm_riprel = g_title.fn<U64(U64)>("fx_asm_riprel");

    HookResult result;
    g_riprel_hook = install_typed(*manager, g_title.rva("fx_riprel_global"), &riprel_replacement, result);
    LT_CHECK(result.ok());
    if (!result.ok()) {
        std::printf("fx_riprel_global: %s\n", result.message.c_str());
        return;
    }
    LT_CHECK_EQ(g_riprel_hook.get()->name(), std::string("fx_riprel_global"));
    // La primera instrucción de la función nombra la variable por su distancia: movida al
    // trampolín tiene que seguir encontrándola.
    LT_CHECK(g_riprel_hook.get()->plan().moved[0].kind == MovedInstruction::Kind::rip_operand
        || g_riprel_hook.get()->plan().moved[1].kind == MovedInstruction::Kind::rip_operand);

    U64 before = *cell;
    LT_CHECK_EQ(riprel_global(), before + 1 + 1000);
    LT_CHECK_EQ(U64{*cell}, before + 1);
    LT_CHECK_EQ(g_riprel_hook.original(), before + 2);
    LT_CHECK_EQ(U64{*cell}, before + 2);

    g_riprel_hook.set_enabled(false);
    LT_CHECK(!g_riprel_hook.enabled());
    LT_CHECK_EQ(riprel_global(), before + 3);
    g_riprel_hook.set_enabled(true);
    LT_CHECK_EQ(riprel_global(), before + 4 + 1000);

    g_asm_riprel_hook = install_typed(*manager, g_title.rva("fx_asm_riprel"), &asm_riprel_replacement, result);
    LT_CHECK(result.ok());
    if (result.ok()) {
        LT_CHECK(g_asm_riprel_hook.get()->plan().moved[0].kind == MovedInstruction::Kind::rip_operand);
        before = *cell;
        LT_CHECK_EQ(asm_riprel(9), (before + 9) * 2);
        LT_CHECK_EQ(g_asm_riprel_hook.original(9), before + 9);
    }

    // Al destruir el gestor las funciones vuelven a ser las de antes.
    manager.reset();
    before = *cell;
    LT_CHECK_EQ(riprel_global(), before + 1);
    LT_CHECK_EQ(asm_riprel(9), before + 1 + 9);
}

// ---------------------------------------------------------------------------------
// 2. Envoltorio que cambia un argumento y el resultado
// ---------------------------------------------------------------------------------

TypedHook<U64(U64, U64)> g_add_hook;

U64 add_wrapper(U64 a, U64 b)
{
    return g_add_hook.original(a * 2, b) + 1;
}

U64 add_constant(U64, U64)
{
    return 999;
}

void test_wrapper()
{
    std::unique_ptr<HookManager> manager = make_manager();
    if (manager == nullptr) {
        return;
    }
    auto* const op_add = g_title.fn<U64(U64, U64)>("fx_op_add");
    auto* const table_call = g_title.fn<U64(U32, U64, U64)>("fx_table_call");
    auto* const switch_dense = g_title.fn<U64(U32, U64)>("fx_switch_dense");
    LT_CHECK_EQ(op_add(5, 7), U64{12});

    HookResult result;
    g_add_hook = install_typed(*manager, g_title.rva("fx_op_add"), &add_wrapper, result);
    LT_CHECK(result.ok());
    if (!result.ok()) {
        std::printf("fx_op_add: %s\n", result.message.c_str());
        return;
    }
    LT_CHECK_EQ(op_add(5, 7), U64{5 * 2 + 7 + 1});
    LT_CHECK_EQ(g_add_hook.original(5, 7), U64{12});
    // También lo ven quienes la llaman desde dentro del título: por la tabla de punteros
    // y directamente.
    LT_CHECK_EQ(table_call(0, 5, 7), U64{18});
    LT_CHECK_EQ(switch_dense(10, 4), U64{(4 * 2 + 4 + 1) + 1});

    // Cambiar la sustitución en marcha.
    g_add_hook.set_target(&add_constant);
    LT_CHECK_EQ(op_add(5, 7), U64{999});
    LT_CHECK_EQ(g_add_hook.original(5, 7), U64{12});
    g_add_hook.set_enabled(false);
    LT_CHECK_EQ(op_add(5, 7), U64{12});
    // Con el gancho apagado el cambio se recuerda pero no actúa.
    g_add_hook.set_target(&add_wrapper);
    LT_CHECK_EQ(op_add(5, 7), U64{12});
    g_add_hook.set_enabled(true);
    LT_CHECK_EQ(op_add(5, 7), U64{18});

    // Instalado apagado: no cambia nada hasta que se enciende.
    HookResult second;
    Hook* sub = manager->install(g_title.rva("fx_op_sub"), reinterpret_cast<void*>(&add_constant), second, false);
    LT_CHECK(second.ok() && sub != nullptr);
    auto* const op_sub = g_title.fn<U64(U64, U64)>("fx_op_sub");
    LT_CHECK_EQ(op_sub(9, 4), U64{5});
    if (sub != nullptr) {
        LT_CHECK(!sub->enabled());
        sub->set_enabled(true);
        LT_CHECK_EQ(op_sub(9, 4), U64{999});
        LT_CHECK(manager->find(g_title.rva("fx_op_sub")) == sub);
    }
    LT_CHECK_EQ(manager->count(), std::size_t{2});
}

// ---------------------------------------------------------------------------------
// 3. Sonda que registra llamadores
// ---------------------------------------------------------------------------------

// Un único punto de llamada, para que la sonda vea un único llamador desde esta prueba.
__declspec(noinline) U64 call_binary(U64 (*function)(U64, U64), U64 a, U64 b)
{
    volatile U64 result = function(a, b);
    return result;
}

void test_probe()
{
    lt::Telemetry telemetry;
    HookManager::Options options;
    options.telemetry = &telemetry;
    std::unique_ptr<HookManager> manager = make_manager(options);
    if (manager == nullptr) {
        return;
    }
    auto* const op_xor = g_title.fn<U64(U64, U64)>("fx_op_xor");
    auto* const table_call = g_title.fn<U64(U32, U64, U64)>("fx_table_call");

    HookResult result;
    Hook* probe = manager->install_probe(g_title.rva("fx_op_xor"), result);
    LT_CHECK(result.ok() && probe != nullptr);
    if (probe == nullptr) {
        std::printf("fx_op_xor: %s\n", result.message.c_str());
        return;
    }
    LT_CHECK(probe->is_probe());
    LT_CHECK_EQ(probe->calls(), U64{0});

    // La sonda no cambia nada: mismos argumentos, mismo resultado.
    for (U64 i = 0; i < 100; ++i) {
        LT_CHECK_EQ(table_call(2, i * 0x0101010101010101ull, ~i), ((i * 0x0101010101010101ull) ^ ~i) + 2);
    }
    for (U64 i = 0; i < 7; ++i) {
        LT_CHECK_EQ(call_binary(op_xor, i, 0xFF), i ^ 0xFF);
    }
    LT_CHECK_EQ(probe->calls(), U64{107});
    LT_CHECK_EQ(probe->callers_dropped(), U64{0});

    // Quién llamó: la función del título que usa la tabla, y esta prueba.
    const std::vector<CallerCount> callers = probe->callers();
    LT_CHECK_EQ(callers.size(), std::size_t{2});
    if (callers.size() == 2) {
        LT_CHECK_EQ(callers[0].calls, U64{100});
        LT_CHECK_EQ(callers[1].calls, U64{7});
        const lt::titledb::Symbolizer symbolizer(g_title.db);
        const auto module_low = reinterpret_cast<U64>(g_title.base);
        const std::string name = symbolizer.describe(static_cast<U32>(callers[0].address - module_low));
        LT_CHECK(lt_test::contains(name, "fx_table_call+"));
        // La segunda dirección está fuera del título: es este ejecutable.
        LT_CHECK(in_function(callers[1].address, &call_binary));
    }

    // El contador de telemetría lleva el nombre de la función.
    bool found = false;
    for (const lt::CounterValue& counter : telemetry.counters()) {
        if (counter.name == "probe.fx_op_xor") {
            found = true;
            LT_CHECK_EQ(counter.value, U64{107});
        }
    }
    LT_CHECK(found);

    probe->set_enabled(false);
    LT_CHECK_EQ(op_xor(1, 2), U64{3});
    LT_CHECK_EQ(probe->calls(), U64{107});
    probe->set_enabled(true);
    LT_CHECK_EQ(op_xor(1, 2), U64{3});
    LT_CHECK_EQ(probe->calls(), U64{108});
    // Una sonda no admite sustitución.
    probe->set_target(reinterpret_cast<void*>(&add_constant));
    LT_CHECK_EQ(op_xor(1, 2), U64{3});

    // Lo repartido entre llamadores y lo que no cupo en la tabla suman el total.
    U64 distributed = 0;
    for (const CallerCount& caller : probe->callers()) {
        distributed += caller.calls;
    }
    LT_CHECK_EQ(distributed + probe->callers_dropped(), probe->calls());
}

// ---------------------------------------------------------------------------------
// 4. Excepciones que cruzan una sustitución
// ---------------------------------------------------------------------------------

TypedHook<U32(U32, U32*)> g_middle_hook;
TypedHook<U32(U32, U32*)> g_catch_hook;
TypedHook<U32(U32)> g_seh_fault_hook;
int g_middle_calls = 0;

U32 middle_wrapper(U32 code, U32* unwound)
{
    Guard guard;
    ++g_middle_calls;
    return g_middle_hook.original(code, unwound);
}

U32 catch_wrapper(U32 code, U32* unwound)
{
    Guard guard;
    return g_catch_hook.original(code, unwound);
}

U32 seh_fault_wrapper(U32 mode)
{
    Guard guard;
    return g_seh_fault_hook.original(mode);
}

void test_exceptions_cross_replacement()
{
    std::unique_ptr<HookManager> manager = make_manager();
    if (manager == nullptr) {
        return;
    }
    auto* const cxx_catch = g_title.fn<U32(U32, U32*)>("fx_cxx_catch");
    auto* const seh_guard = g_title.fn<U32(U32, U32*)>("fx_seh_guard");

    U32 seen_before = 0;
    const U32 seh_before = seh_guard(lt::fixture::kSehModeAccessViolation, &seen_before);

    HookResult result;
    g_middle_hook = install_typed(*manager, g_title.rva("fx_cxx_middle"), &middle_wrapper, result);
    LT_CHECK(result.ok());
    if (!result.ok()) {
        std::printf("fx_cxx_middle: %s\n", result.message.c_str());
        return;
    }

    // Sin excepción.
    U32 unwound = 0;
    g_guard_destroyed = 0;
    g_middle_calls = 0;
    LT_CHECK_EQ(cxx_catch(0, &unwound), U32{0});
    LT_CHECK_EQ(g_middle_calls, 1);
    LT_CHECK_EQ(unwound, U32{1});
    LT_CHECK_EQ(g_guard_destroyed, 1);

    // La excepción nace dentro del título, cruza la función original, el envoltorio de
    // esta prueba y la captura quien llamó, otra vez dentro del título.
    unwound = 0;
    g_guard_destroyed = 0;
    LT_CHECK_EQ(cxx_catch(5, &unwound), U32{5 + lt::fixture::kCaughtBias});
    LT_CHECK_EQ(g_middle_calls, 2);
    LT_CHECK_EQ(unwound, U32{1});      // el objeto local de la función original
    LT_CHECK_EQ(g_guard_destroyed, 1); // el objeto local del envoltorio

    // La función que captura tiene la llamada entre sus primeros bytes: se mueve al
    // trampolín. Aun así la excepción tiene que encontrar su try, así que quien es
    // llamado debe volver al cuerpo de la función y no al trampolín.
    g_catch_hook = install_typed(*manager, g_title.rva("fx_cxx_catch"), &catch_wrapper, result);
    LT_CHECK(result.ok());
    if (result.ok()) {
        const bool moved_call = g_catch_hook.get()->plan().call_returns_to_function;
        std::printf("fx_cxx_catch: %zu bytes movidos%s\n", g_catch_hook.get()->plan().moved_bytes,
            moved_call ? ", con una llamada entre ellos" : "");
        unwound = 0;
        g_guard_destroyed = 0;
        LT_CHECK_EQ(cxx_catch(6, &unwound), U32{6 + lt::fixture::kCaughtBias});
        LT_CHECK_EQ(unwound, U32{1});
        LT_CHECK_EQ(g_guard_destroyed, 2); // los dos envoltorios; el segundo lo recoge la excepción
        LT_CHECK_EQ(cxx_catch(0, &unwound), U32{0});
    } else {
        std::printf("fx_cxx_catch: %s\n", result.message.c_str());
    }

    // Lo mismo con una excepción estructurada (lectura por puntero nulo).
    g_seh_fault_hook = install_typed(*manager, g_title.rva("fx_seh_fault"), &seh_fault_wrapper, result);
    LT_CHECK(result.ok());
    if (result.ok()) {
        U32 seen = 0;
        LT_CHECK_EQ(seh_guard(lt::fixture::kSehModeAccessViolation, &seen), seh_before);
        LT_CHECK_EQ(seen, seen_before);
        LT_CHECK_EQ(seen, static_cast<U32>(EXCEPTION_ACCESS_VIOLATION));
        seen = 0;
        LT_CHECK_EQ(seh_guard(lt::fixture::kSehModeRaise, &seen), U32{lt::fixture::kSehHandled});
        LT_CHECK_EQ(seen, U32{lt::fixture::kSehCustomCode});
    }
}

// ---------------------------------------------------------------------------------
// 5. Recorrido de pila a través de un trampolín
// ---------------------------------------------------------------------------------

TypedHook<U64(UnaryOp, U64)> g_call_first_hook;
TypedHook<U64(UnaryOp, U64)> g_frame_hook;
const CodeZone* g_walk_zone = nullptr;
U64 g_walk_frames[24];
std::size_t g_walk_count = 0;

U64 call_first_wrapper(UnaryOp callback, U64 argument)
{
    Guard guard;
    return g_call_first_hook.original(callback, argument) + 10;
}

U64 frame_wrapper(UnaryOp callback, U64 argument)
{
    Guard guard;
    return g_frame_hook.original(callback, argument) + 10;
}

__declspec(noinline) U64 walking_callback(U64 value)
{
    g_walk_count = walk_stack(g_walk_frames, std::size(g_walk_frames));
    return value * 3;
}

__declspec(noinline) U64 throwing_callback(U64 value)
{
    throw static_cast<int>(value);
}

// Cierto si alguno de los `span` marcos a partir de `first` cae en `function`. Sin
// optimizar, llamar a la original pasa por una función intermedia que optimizando
// desaparece: entre dos marcos esperados puede haber uno más.
bool frame_near(std::size_t first, std::size_t span, const void* function)
{
    for (std::size_t i = first; i < first + span && i < g_walk_count; ++i) {
        if (in_function(g_walk_frames[i], function)) {
            return true;
        }
    }
    return false;
}

// Posición del primer marco que cae en el código de la zona, o -1.
int first_zone_frame()
{
    for (std::size_t i = 0; i < g_walk_count; ++i) {
        if (g_walk_zone->contains_code(reinterpret_cast<const void*>(g_walk_frames[i]))) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

void test_stack_walk_through_trampoline()
{
    std::unique_ptr<HookManager> manager = make_manager();
    if (manager == nullptr) {
        return;
    }
    g_walk_zone = &manager->zone();
    auto* const call_first = g_title.fn<U64(UnaryOp, U64)>("fx_asm_call_first");
    auto* const asm_frame = g_title.fn<U64(UnaryOp, U64)>("fx_asm_frame");
    LT_CHECK_EQ(call_first(&walking_callback, 14), U64{43});
    LT_CHECK_EQ(first_zone_frame(), -1);

    HookResult result;
    g_call_first_hook = install_typed(*manager, g_title.rva("fx_asm_call_first"), &call_first_wrapper, result);
    LT_CHECK(result.ok());
    if (!result.ok()) {
        std::printf("fx_asm_call_first: %s\n", result.message.c_str());
        return;
    }
    // La llamada está entre las instrucciones movidas y se lanza desde el trampolín, pero
    // quien es llamado vuelve al cuerpo de la función: en la pila no queda ninguna
    // dirección del trampolín, y el recorrido ve la función como si nadie la hubiera
    // tocado.
    const PatchPlan& plan = g_call_first_hook.get()->plan();
    LT_CHECK_EQ(plan.moved.size(), std::size_t{2});
    LT_CHECK(plan.moved.size() == 2 && plan.moved[1].kind == MovedInstruction::Kind::call_direct);
    LT_CHECK(plan.call_returns_to_function);

    // Un hilo detenido en el trampolín de esa llamada: antes de apilar la dirección de
    // retorno la pila es la del prólogo (28h reservados); justo después, en el salto,
    // Windows tiene que tomar la dirección recién apilada como la de retorno.
    {
        const auto* trampoline = static_cast<const std::uint8_t*>(g_call_first_hook.get()->original());
        DWORD64 table_base = 0;
        RUNTIME_FUNCTION* entry = RtlLookupFunctionEntry(reinterpret_cast<DWORD64>(trampoline), &table_base, nullptr);
        LT_CHECK(entry != nullptr);
        LT_CHECK_EQ(int{trampoline[4]}, 0xFF);
        LT_CHECK_EQ(int{trampoline[10]}, 0xE9);
        const struct {
            std::size_t offset;
            std::size_t return_word; // en qué palabra de la pila está la dirección de retorno
        } stops[] = {{0, 0}, {4, 5}, {10, 0}};
        for (const auto& stop : stops) {
            if (entry == nullptr) {
                break;
            }
            U64 stack[16] = {};
            const U64 fake_return = 0x7777;
            stack[stop.return_word] = fake_return;
            CONTEXT context = {};
            context.Rip = reinterpret_cast<DWORD64>(trampoline) + stop.offset;
            context.Rsp = reinterpret_cast<DWORD64>(&stack[0]);
            void* handler_data = nullptr;
            DWORD64 establisher = 0;
            RtlVirtualUnwind(UNW_FLAG_NHANDLER, table_base, context.Rip, entry, &context, &handler_data, &establisher,
                nullptr);
            LT_CHECK_EQ(U64{context.Rip}, fake_return);
            LT_CHECK_EQ(U64{context.Rsp}, reinterpret_cast<U64>(&stack[stop.return_word + 1]));
        }
    }

    g_walk_count = 0;
    LT_CHECK_EQ(call_first(&walking_callback, 14), U64{43 + 10});
    LT_CHECK_EQ(first_zone_frame(), -1);
    const U64 resume = reinterpret_cast<U64>(call_first) + plan.moved_bytes;
    bool walked = false;
    for (std::size_t i = 1; i + 2 < g_walk_count; ++i) {
        // ... retrollamada -> función del título -> envoltorio -> esta prueba ...
        if (g_walk_frames[i] == resume) {
            walked = in_function(g_walk_frames[i - 1], &walking_callback)
                && frame_near(i + 1, 2, &call_first_wrapper)
                && frame_near(i + 2, 2, &test_stack_walk_through_trampoline);
        }
    }
    LT_CHECK(walked);
    if (!walked) {
        for (std::size_t i = 0; i < g_walk_count; ++i) {
            std::printf("  marco %zu: %p\n", i, reinterpret_cast<void*>(g_walk_frames[i]));
        }
    }

    // El mismo recorrido con el mecanismo de Windows que usan las herramientas.
    void* captured[24] = {};
    // (Se llama desde aquí, no desde la retrollamada: solo comprueba que no se rompe.)
    LT_CHECK(RtlCaptureStackBackTrace(0, 24, captured, nullptr) > 0);

    // Una excepción lanzada por la retrollamada atraviesa el trampolín y el envoltorio.
    g_guard_destroyed = 0;
    int caught = 0;
    try {
        (void)call_first(&throwing_callback, 77);
    } catch (int value) {
        caught = value;
    }
    LT_CHECK_EQ(caught, 77);
    LT_CHECK_EQ(g_guard_destroyed, 1);
    LT_CHECK_EQ(call_first(&walking_callback, 1), U64{4 + 10});

    // Función con marco: su prólogo (dos registros apilados y una reserva) se mueve al
    // trampolín, y una excepción tiene que poder deshacerlo.
    g_frame_hook = install_typed(*manager, g_title.rva("fx_asm_frame"), &frame_wrapper, result);
    LT_CHECK(result.ok());
    if (!result.ok()) {
        std::printf("fx_asm_frame: %s\n", result.message.c_str());
        return;
    }
    LT_CHECK_EQ(g_frame_hook.get()->plan().moved_bytes, std::size_t{6});

    // Un hilo puede ser interrumpido mientras ejecuta el trampolín (un perfilador, un
    // depurador, una excepción en una instrucción movida). Para ese caso el trampolín
    // lleva su propia descripción de pila. Se comprueba pidiendo a Windows que deshaga
    // un marco inventado, detenido en cada instrucción del trampolín.
    {
        const auto* trampoline = static_cast<const std::uint8_t*>(g_frame_hook.get()->original());
        DWORD64 table_base = 0;
        RUNTIME_FUNCTION* entry = RtlLookupFunctionEntry(reinterpret_cast<DWORD64>(trampoline), &table_base, nullptr);
        LT_CHECK(entry != nullptr);
        if (entry != nullptr) {
            LT_CHECK(table_base + entry->BeginAddress == reinterpret_cast<DWORD64>(trampoline));
            LT_CHECK_EQ(static_cast<std::size_t>(entry->EndAddress - entry->BeginAddress),
                g_frame_hook.get()->plan().trampoline_bytes);
            // push rbp / push rbx / sub rsp, 28h / salto de vuelta.
            const struct {
                std::size_t offset;      // dónde está detenido el hilo
                std::size_t stack_words; // cuánta pila ha reservado ya el trampolín
                bool rbp_saved;
                bool rbx_saved;
            } stops[] = {{0, 0, false, false}, {1, 1, true, false}, {2, 2, true, true}, {6, 7, true, true}};
            for (const auto& stop : stops) {
                U64 stack[16] = {};
                const U64 fake_return = 0x7777;
                const U64 fake_rbp = 0x2222;
                const U64 fake_rbx = 0x1111;
                stack[stop.stack_words] = fake_return;
                if (stop.rbp_saved) {
                    stack[stop.stack_words - 1] = fake_rbp;
                }
                if (stop.rbx_saved) {
                    stack[stop.stack_words - 2] = fake_rbx;
                }
                CONTEXT context = {};
                context.Rip = reinterpret_cast<DWORD64>(trampoline) + stop.offset;
                context.Rsp = reinterpret_cast<DWORD64>(&stack[0]);
                context.Rbp = 0xAAAA;
                context.Rbx = 0xBBBB;
                void* handler_data = nullptr;
                DWORD64 establisher = 0;
                RtlVirtualUnwind(UNW_FLAG_NHANDLER, table_base, context.Rip, entry, &context, &handler_data,
                    &establisher, nullptr);
                LT_CHECK_EQ(U64{context.Rip}, fake_return);
                LT_CHECK_EQ(U64{context.Rsp}, reinterpret_cast<U64>(&stack[stop.stack_words + 1]));
                LT_CHECK_EQ(U64{context.Rbp}, stop.rbp_saved ? fake_rbp : U64{0xAAAA});
                LT_CHECK_EQ(U64{context.Rbx}, stop.rbx_saved ? fake_rbx : U64{0xBBBB});
            }
        }
    }
    g_walk_count = 0;
    LT_CHECK_EQ(asm_frame(&walking_callback, 14), U64{14 * 3 + 14 + 10});
    // Aquí la retrollamada se llama desde el cuerpo original, ya fuera del trampolín: el
    // marco siguiente a la función del título es el envoltorio.
    bool chained = false;
    for (std::size_t i = 0; i + 1 < g_walk_count; ++i) {
        if (in_function(g_walk_frames[i], asm_frame) && frame_near(i + 1, 2, &frame_wrapper)) {
            chained = true;
        }
    }
    LT_CHECK(chained);
    g_guard_destroyed = 0;
    caught = 0;
    try {
        (void)asm_frame(&throwing_callback, 55);
    } catch (int value) {
        caught = value;
    }
    LT_CHECK_EQ(caught, 55);
    LT_CHECK_EQ(g_guard_destroyed, 1);
    LT_CHECK_EQ(asm_frame(&walking_callback, 2), U64{2 * 3 + 2 + 10});
    g_walk_zone = nullptr;
}

// ---------------------------------------------------------------------------------
// 6. Rechazos
// ---------------------------------------------------------------------------------

U64 unused_replacement(U64 value)
{
    return value;
}

void test_rejections()
{
    std::unique_ptr<HookManager> manager = make_manager();
    if (manager == nullptr) {
        return;
    }
    void* const replacement = reinterpret_cast<void*>(&unused_replacement);
    HookResult result;

    // Un salto de la propia función cae dentro de los bytes que habría que mover.
    auto* const backedge = g_title.fn<U64(U64)>("fx_asm_backedge");
    std::uint8_t before[16];
    std::memcpy(before, reinterpret_cast<const void*>(backedge), sizeof(before));
    LT_CHECK(manager->install(g_title.rva("fx_asm_backedge"), replacement, result) == nullptr);
    LT_CHECK(result.error == HookError::rejected);
    LT_CHECK(result.reject == PatchReject::incoming_branch);
    LT_CHECK(lt_test::contains(result.message, "fx_asm_backedge"));
    LT_CHECK(std::memcmp(before, reinterpret_cast<const void*>(backedge), sizeof(before)) == 0);
    LT_CHECK_EQ(backedge(100), U64{5050});
    LT_CHECK(manager->install_probe(g_title.rva("fx_asm_backedge"), result) == nullptr);
    LT_CHECK(result.reject == PatchReject::incoming_branch);

    // Una función de un solo byte.
    LT_CHECK(manager->install(g_title.rva("fx_asm_ret"), replacement, result) == nullptr);
    LT_CHECK(result.error == HookError::rejected && result.reject == PatchReject::too_short);

    // En mitad de una función.
    LT_CHECK(manager->install(g_title.rva("fx_switch_dense") + 1, replacement, result) == nullptr);
    LT_CHECK(result.error == HookError::not_function_start);

    // Datos.
    LT_CHECK(manager->install(g_title.rva("fx_riprel_cell"), replacement, result) == nullptr);
    LT_CHECK(result.error == HookError::not_code);
    LT_CHECK(manager->install(g_title.rva("fx_op_table"), replacement, result) == nullptr);
    LT_CHECK(result.error == HookError::not_code);

    // Fuera del módulo.
    LT_CHECK(manager->install(g_title.db.image_size, replacement, result) == nullptr);
    LT_CHECK(result.error == HookError::bad_address);
    LT_CHECK(manager->install(0xFFFFFFF0u, replacement, result) == nullptr);
    LT_CHECK(result.error == HookError::bad_address);

    // Sin función que sustituya.
    LT_CHECK(manager->install(g_title.rva("fx_switch_dense"), nullptr, result) == nullptr);
    LT_CHECK(!result.ok());

    // Un fragmento de otra función.
    for (const FunctionRow& row : g_title.db.functions) {
        if (row.is_fragment() && (row.flags & lt::titledb::fn_orphan_fragment) == 0) {
            LT_CHECK(manager->install(row.rva, replacement, result) == nullptr);
            LT_CHECK(result.error == HookError::fragment);
            break;
        }
    }

    // El análisis solo no instala nada.
    LT_CHECK(manager->check(g_title.rva("fx_switch_dense")).ok());
    LT_CHECK(manager->check(g_title.rva("fx_asm_backedge")).reject == PatchReject::incoming_branch);
    LT_CHECK_EQ(manager->count(), std::size_t{0});
    LT_CHECK(manager->find(g_title.rva("fx_switch_dense")) == nullptr);

    // Dos ganchos en la misma función.
    LT_CHECK(manager->install_probe(g_title.rva("fx_switch_dense"), result) != nullptr);
    LT_CHECK(manager->install_probe(g_title.rva("fx_switch_dense"), result) == nullptr);
    LT_CHECK(result.error == HookError::already_hooked);
    LT_CHECK(manager->install(g_title.rva("fx_switch_dense"), replacement, result) == nullptr);
    LT_CHECK(result.error == HookError::already_hooked);
    LT_CHECK(manager->check(g_title.rva("fx_switch_dense")).error == HookError::already_hooked);
    manager.reset();

    // Cerrojo de versión: si la base describe otro código, no se toca.
    TitleDb other = g_title.db;
    const U32 target = g_title.rva("fx_switch_dense");
    for (FunctionRow& row : other.functions) {
        if (row.rva == target) {
            row.fingerprint[0] ^= 0xFF;
        }
    }
    ModuleView view = g_title.view();
    view.db = &other;
    std::string error;
    std::unique_ptr<HookManager> strict = HookManager::create(view, error);
    LT_CHECK(strict != nullptr);
    if (strict != nullptr) {
        auto* const switch_dense = g_title.fn<U64(U32, U64)>("fx_switch_dense");
        std::memcpy(before, reinterpret_cast<const void*>(switch_dense), sizeof(before));
        LT_CHECK(strict->install_probe(target, result) == nullptr);
        LT_CHECK(result.error == HookError::fingerprint_mismatch);
        LT_CHECK(std::memcmp(before, reinterpret_cast<const void*>(switch_dense), sizeof(before)) == 0);
        // Las demás funciones, que sí coinciden, se enganchan sin problema.
        LT_CHECK(strict->install_probe(g_title.rva("fx_table_call"), result) != nullptr);
    }

    // Módulo vacío.
    LT_CHECK(HookManager::create(ModuleView{}, error) == nullptr);
    LT_CHECK(lt_test::contains(error_text(HookError::fragment), "fragmento"));
    LT_CHECK(lt_test::contains(reject_text(PatchReject::too_short), "corta"));
}

// ---------------------------------------------------------------------------------
// 7. Conmutar el interruptor con hilos en marcha
// ---------------------------------------------------------------------------------

TypedHook<U64(U64, U64)> g_toggle_hook;

U64 add_plus_one(U64 a, U64 b)
{
    return a + b + 1;
}

U64 add_plus_one_again(U64 a, U64 b)
{
    return b + a + 1;
}

void test_toggle_with_threads()
{
    std::unique_ptr<HookManager> manager = make_manager();
    if (manager == nullptr) {
        return;
    }
    auto* const table_call = g_title.fn<U64(U32, U64, U64)>("fx_table_call");
    HookResult result;
    g_toggle_hook = install_typed(*manager, g_title.rva("fx_op_add"), &add_plus_one, result);
    LT_CHECK(result.ok());
    if (!result.ok()) {
        return;
    }
    // A partir de aquí el código ya no se toca: solo cambia la casilla.
    LT_CHECK(manager->seal());

    constexpr int thread_count = 4;
    std::atomic<bool> stop{false};
    std::atomic<U64> plain{0};
    std::atomic<U64> hooked{0};
    std::atomic<U64> wrong{0};
    std::vector<std::thread> threads;
    for (int index = 0; index < thread_count; ++index) {
        threads.emplace_back([&, index] {
            U64 local_plain = 0;
            U64 local_hooked = 0;
            U64 local_wrong = 0;
            for (U64 i = static_cast<U64>(index); !stop.load(std::memory_order_relaxed); i += 7) {
                const U64 seen = table_call(0, i, 1);
                if (seen == i + 1) {
                    ++local_plain;
                } else if (seen == i + 2) {
                    ++local_hooked;
                } else {
                    ++local_wrong;
                }
                // La original, por el trampolín, es siempre la original.
                if (g_toggle_hook.original(i, 1) != i + 1) {
                    ++local_wrong;
                }
            }
            plain.fetch_add(local_plain);
            hooked.fetch_add(local_hooked);
            wrong.fetch_add(local_wrong);
        });
    }

    for (int round = 0; round < 200000; ++round) {
        g_toggle_hook.set_enabled((round & 1) != 0);
        if ((round & 7) == 0) {
            g_toggle_hook.set_target((round & 8) != 0 ? &add_plus_one : &add_plus_one_again);
        }
        if ((round & 1023) == 0) {
            std::this_thread::yield();
        }
    }
    // Asegura que los dos estados se han visto aunque el planificador haya sido caprichoso.
    g_toggle_hook.set_enabled(true);
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    g_toggle_hook.set_enabled(false);
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    stop.store(true);
    for (std::thread& thread : threads) {
        thread.join();
    }
    std::printf("interruptor: %llu llamadas sin gancho, %llu con gancho, %llu incorrectas\n",
        static_cast<unsigned long long>(plain.load()), static_cast<unsigned long long>(hooked.load()),
        static_cast<unsigned long long>(wrong.load()));
    LT_CHECK(plain.load() > 0);
    LT_CHECK(hooked.load() > 0);
    LT_CHECK_EQ(wrong.load(), U64{0});

    // Sellada: no se instala nada más.
    LT_CHECK(manager->install_probe(g_title.rva("fx_op_sub"), result) == nullptr);
    LT_CHECK(result.error == HookError::sealed);
    LT_CHECK(manager->check(g_title.rva("fx_op_sub")).error == HookError::sealed);
}

// ---------------------------------------------------------------------------------
// Casos sueltos: salto corto, función hoja, lectura del bloque del hilo
// ---------------------------------------------------------------------------------

TypedHook<U64(U64)> g_short_hook;
TypedHook<U64(U64, U64)> g_leaf_hook;
TypedHook<void*()> g_tls_base_hook;

U64 short_wrapper(U64 value)
{
    return g_short_hook.original(value) + 100;
}

U64 leaf_wrapper(U64 a, U64 b)
{
    return g_leaf_hook.original(a, b) + 100;
}

void* tls_base_wrapper()
{
    return g_tls_base_hook.original();
}

void test_shapes()
{
    std::unique_ptr<HookManager> manager = make_manager();
    if (manager == nullptr) {
        return;
    }
    HookResult result;

    // Salto condicional corto entre los bytes movidos: en el trampolín se ensancha.
    auto* const short_branch = g_title.fn<U64(U64)>("fx_asm_short_branch");
    g_short_hook = install_typed(*manager, g_title.rva("fx_asm_short_branch"), &short_wrapper, result);
    LT_CHECK(result.ok());
    if (result.ok()) {
        const PatchPlan& plan = g_short_hook.get()->plan();
        LT_CHECK_EQ(plan.first_resized_offset, std::size_t{3});
        LT_CHECK(plan.moved.size() == 2 && plan.moved[1].kind == MovedInstruction::Kind::widen_cond);
        LT_CHECK_EQ(short_branch(0), U64{107});
        LT_CHECK_EQ(short_branch(21), U64{142});
        LT_CHECK_EQ(g_short_hook.original(0), U64{7});
        LT_CHECK_EQ(g_short_hook.original(21), U64{42});
    } else {
        std::printf("fx_asm_short_branch: %s\n", result.message.c_str());
    }

    // Función hoja de cinco bytes justos: no figura en la tabla de funciones y aun así
    // se engancha, leyendo dónde acaba.
    auto* const leaf = g_title.fn<U64(U64, U64)>("fx_asm_leaf");
    LT_CHECK(g_title.db.find_containing(g_title.rva("fx_asm_leaf")) == nullptr);
    g_leaf_hook = install_typed(*manager, g_title.rva("fx_asm_leaf"), &leaf_wrapper, result);
    LT_CHECK(result.ok());
    if (result.ok()) {
        LT_CHECK(g_leaf_hook.get()->plan().ends_flow);
        LT_CHECK_EQ(leaf(5, 7), U64{19 + 100});
        LT_CHECK_EQ(g_leaf_hook.original(5, 7), U64{19});
    } else {
        std::printf("fx_asm_leaf: %s\n", result.message.c_str());
    }

    // Lectura del bloque de variables por hilo: una instrucción de nueve bytes.
    auto* const tls_base = g_title.fn<void*()>("fx_asm_tls_base");
    void* const expected = tls_base();
    g_tls_base_hook = install_typed(*manager, g_title.rva("fx_asm_tls_base"), &tls_base_wrapper, result);
    LT_CHECK(result.ok());
    if (result.ok()) {
        LT_CHECK_EQ(g_tls_base_hook.get()->plan().moved_bytes, std::size_t{9});
        LT_CHECK(tls_base() == expected);
        LT_CHECK(expected != nullptr);
    }
}

// ---------------------------------------------------------------------------------
// Todo a la vez: una sonda en cada función exportada que lo admita
// ---------------------------------------------------------------------------------

__declspec(noinline) U64 triple(U64 value)
{
    return value * 3;
}

// Ejercita el título entero y devuelve todo lo que observa. Tiene que dar lo mismo con
// ganchos y sin ellos. Se ejecuta en un hilo nuevo para partir de variables por hilo
// recién creadas.
std::vector<U64> run_workload()
{
    std::vector<U64> seen;
    std::thread worker([&seen] {
        auto* const cell = static_cast<volatile U64*>(g_title.address("fx_riprel_cell"));
        const U64 cell_before = *cell;
        seen.push_back(g_title.fn<U64()>("fx_riprel_global")() - cell_before);
        seen.push_back(g_title.fn<U64(U64)>("fx_asm_riprel")(5) - cell_before);

        auto* const cxx_catch = g_title.fn<U32(U32, U32*)>("fx_cxx_catch");
        U32 unwound = 0;
        seen.push_back(cxx_catch(0, &unwound));
        seen.push_back(cxx_catch(9, &unwound));
        seen.push_back(unwound);

        auto* const seh_guard = g_title.fn<U32(U32, U32*)>("fx_seh_guard");
        for (const U32 mode : {lt::fixture::kSehModeNone, lt::fixture::kSehModeAccessViolation,
                 lt::fixture::kSehModeRaise}) {
            U32 code = 0;
            seen.push_back(seh_guard(mode, &code));
            seen.push_back(code);
        }

        auto* const tls_touch = g_title.fn<U64(U32, U32)>("fx_tls_touch");
        seen.push_back(tls_touch(3, 50));
        seen.push_back(tls_touch(3, 50));

        ThreadReport reports[4] = {};
        seen.push_back(g_title.fn<U32(U32, U32, ThreadReport*)>("fx_thread_native")(4, 200, reports));
        for (const ThreadReport& report : reports) {
            seen.push_back(report.first);
            seen.push_back(report.second);
            seen.push_back(report.template_ok);
            seen.push_back(report.owner_ok);
        }
        ThreadReport std_reports[4] = {};
        seen.push_back(g_title.fn<U32(U32, U32, ThreadReport*)>("fx_thread_std")(4, 200, std_reports));
        for (const ThreadReport& report : std_reports) {
            seen.push_back(report.first);
            seen.push_back(report.second);
        }

        auto* const virtual_make = g_title.fn<Shape*(U32)>("fx_virtual_make");
        auto* const virtual_call = g_title.fn<U64(Shape*, U64)>("fx_virtual_call");
        seen.push_back(virtual_call(virtual_make(0), 2));
        seen.push_back(virtual_call(virtual_make(1), 3));

        auto* const table_call = g_title.fn<U64(U32, U64, U64)>("fx_table_call");
        for (U32 index = 0; index < 4; ++index) {
            seen.push_back(table_call(index, 1000 + index, 7));
        }
        auto* const switch_dense = g_title.fn<U64(U32, U64)>("fx_switch_dense");
        for (U32 selector = 0; selector < 17; ++selector) {
            const U64 value = switch_dense(selector, 123456);
            seen.push_back(selector == 14 ? value - *cell : value);
        }

        seen.push_back(g_title.fn<U64(UnaryOp, U64)>("fx_asm_frame")(&triple, 14));
        seen.push_back(g_title.fn<U64(UnaryOp, U64)>("fx_asm_call_first")(&triple, 14));
        seen.push_back(g_title.fn<U64(UnaryOp, U64)>("fx_asm_call_target")(&triple, 14));
        seen.push_back(g_title.fn<U64(U64, U64)>("fx_asm_leaf")(5, 7));
        seen.push_back(g_title.fn<U64(U64)>("fx_asm_backedge")(100));
        seen.push_back(g_title.fn<U64(U64)>("fx_asm_short_branch")(0));
        seen.push_back(g_title.fn<U64(U64)>("fx_asm_short_branch")(21));
        g_title.fn<void()>("fx_asm_ret")();
        int caught = 0;
        try {
            (void)g_title.fn<U64(UnaryOp, U64)>("fx_asm_frame")(&throwing_callback, 31);
        } catch (int value) {
            caught = value;
        }
        seen.push_back(static_cast<U64>(caught));
        caught = 0;
        try {
            (void)g_title.fn<U64(UnaryOp, U64)>("fx_asm_call_first")(&throwing_callback, 32);
        } catch (int value) {
            caught = value;
        }
        seen.push_back(static_cast<U64>(caught));
    });
    worker.join();
    return seen;
}

// Cierto si el código de cada función con huella es, en memoria, el que describe la base.
std::size_t functions_differing_from_database()
{
    lt::titledb::Fingerprinter fingerprinter(g_title.db.code_relocs);
    std::size_t different = 0;
    for (const FunctionRow& row : g_title.db.functions) {
        if (row.size == 0 || (row.flags & (lt::titledb::fn_not_executable | lt::titledb::fn_bad_range)) != 0) {
            continue;
        }
        lt::titledb::Fingerprint current{};
        if (!lt::titledb::fingerprint_in_memory(fingerprinter, row, g_title.base, current)
            || current != row.fingerprint) {
            ++different;
        }
    }
    return different;
}

void test_probe_everything()
{
    const std::vector<U64> baseline = run_workload();
    LT_CHECK(baseline.size() > 60);
    LT_CHECK(run_workload() == baseline);
    LT_CHECK_EQ(functions_differing_from_database(), std::size_t{0});

    std::unique_ptr<HookManager> manager = make_manager();
    if (manager == nullptr) {
        return;
    }
    std::map<std::string, int> rejected;
    std::vector<Hook*> probes;
    std::size_t with_row = 0;
    // Con LT_HOOK_ONLY en el entorno solo se sondean las funciones cuyo nombre aparece en
    // la lista: sirve para aislar cuál rompe algo.
    char only[1024] = {};
    const bool filtered = GetEnvironmentVariableA("LT_HOOK_ONLY", only, sizeof(only)) != 0;
    for (const lt::titledb::PeExport& item : g_title.db.exports) {
        if (filtered && !lt_test::contains(only, item.name)) {
            continue;
        }
        HookResult result;
        Hook* probe = manager->install_probe(item.rva, result);
        if (filtered && probe != nullptr) {
            std::printf("  %s: %zu bytes movidos,", item.name.c_str(), probe->plan().moved_bytes);
            for (std::size_t i = 0; i < 16; ++i) {
                std::printf(" %02x", static_cast<const std::uint8_t*>(probe->original())[i]);
            }
            std::printf(" | tiene fila: %d", g_title.db.find_start(item.rva) != nullptr ? 1 : 0);
            std::puts("");
        }
        if (probe != nullptr) {
            probes.push_back(probe);
            with_row += g_title.db.find_start(item.rva) != nullptr ? 1 : 0;
        } else {
            ++rejected[result.error == HookError::rejected ? reject_text(result.reject) : error_text(result.error)];
            if (result.error != HookError::rejected && result.error != HookError::not_code) {
                std::printf("  inesperado: %s\n", result.message.c_str());
                LT_CHECK(false);
            }
        }
    }
    std::printf("sondas: %zu instaladas de %zu exportaciones (%zu con fila en la tabla)\n", probes.size(),
        g_title.db.exports.size(), with_row);
    for (const auto& [reason, count] : rejected) {
        std::printf("  %d sin sonda: %s\n", count, reason.c_str());
    }
    LT_CHECK(filtered || probes.size() >= 28);
    LT_CHECK(functions_differing_from_database() >= with_row);

    // El título se comporta igual con una sonda en cada función: hilos, variables por
    // hilo, excepciones de C++ y estructuradas, tablas de saltos y ensamblador.
    LT_CHECK(run_workload() == baseline);
    // La función de aviso de hilos la llama Windows cada vez que nace o muere un hilo
    // del proceso, también los que no son de esta prueba: se deja fuera de las cuentas.
    const auto count_calls = [&probes] {
        U64 total = 0;
        for (const Hook* probe : probes) {
            total += probe->name() != "fx_tls_callback" ? probe->calls() : 0;
        }
        return total;
    };
    const U64 total_calls = count_calls();
    std::size_t touched = 0;
    for (const Hook* probe : probes) {
        touched += probe->calls() != 0 ? 1 : 0;
    }
    std::printf("sondas: %llu llamadas registradas en %zu funciones\n", static_cast<unsigned long long>(total_calls),
        touched);
    LT_CHECK(filtered || touched >= 20);

    // Sellar no cambia nada de lo ya instalado.
    LT_CHECK(manager->seal());
    MEMORY_BASIC_INFORMATION info;
    LT_CHECK(VirtualQuery(manager->zone().code_begin(), &info, sizeof(info)) != 0);
    LT_CHECK_EQ(static_cast<unsigned long>(info.Protect), static_cast<unsigned long>(PAGE_EXECUTE_READ));
    LT_CHECK(run_workload() == baseline);

    // Apagar todas: mismo comportamiento y ninguna llamada nueva registrada.
    for (Hook* probe : probes) {
        probe->set_enabled(false);
    }
    LT_CHECK(run_workload() == baseline);
    LT_CHECK_EQ(count_calls(), total_calls * 2);

    // Retirar los ganchos devuelve cada función a sus bytes originales.
    LT_CHECK(manager->uninstall_all());
    LT_CHECK_EQ(functions_differing_from_database(), std::size_t{0});
    LT_CHECK(run_workload() == baseline);
    LT_CHECK(manager->find(g_title.db.exports.front().rva) == nullptr);
    for (Hook* probe : probes) {
        probe->set_enabled(true); // ya no hace nada
    }
    LT_CHECK(run_workload() == baseline);
}

// ---------------------------------------------------------------------------------
// Sin base de funciones: el propio ejecutable de la prueba
// ---------------------------------------------------------------------------------

__declspec(noinline) double mix_doubles(double a, double b, double c, double d, int e, double f)
{
    volatile double scratch = a * 2.0 + b * 3.0;
    return scratch + c * 5.0 + d * 7.0 + e * 11.0 + f * 13.0 + static_cast<double>(GetCurrentProcessId() & 0);
}

__declspec(noinline) U64 local_scale(U64 value)
{
    volatile U64 scratch = value * 5;
    return scratch + (GetCurrentThreadId() & 0);
}

TypedHook<U64(U64)> g_local_hook;

U64 local_scale_wrapper(U64 value)
{
    return g_local_hook.original(value) + 1;
}

void test_without_database()
{
    auto* const base = reinterpret_cast<std::uint8_t*>(GetModuleHandleW(nullptr));
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    ModuleView view;
    view.base = base;
    view.size = nt->OptionalHeader.SizeOfImage;
    std::string error;
    std::unique_ptr<HookManager> manager = HookManager::create(view, error);
    LT_CHECK(manager != nullptr);
    if (manager == nullptr) {
        return;
    }
    // Por puntero volátil: el compilador no puede resolver la llamada por su cuenta.
    double (*volatile mix)(double, double, double, double, int, double) = &mix_doubles;
    U64 (*volatile scale)(U64) = &local_scale;
    const double expected = mix(1.5, 2.5, 3.5, 4.5, 6, 7.5);

    // La sonda guarda y repone los registros de coma flotante de los argumentos.
    HookResult result;
    const auto mix_rva = static_cast<U32>(reinterpret_cast<std::uint8_t*>(&mix_doubles) - base);
    Hook* probe = manager->install_probe(mix_rva, result);
    LT_CHECK(result.ok() && probe != nullptr);
    if (probe != nullptr) {
        LT_CHECK(lt_test::contains(probe->name(), "fn_"));
        for (int i = 0; i < 5; ++i) {
            LT_CHECK(mix(1.5, 2.5, 3.5, 4.5, 6, 7.5) == expected);
        }
        LT_CHECK_EQ(probe->calls(), U64{5});
        LT_CHECK_EQ(probe->callers().size(), std::size_t{1});
    } else {
        std::printf("mix_doubles: %s\n", result.message.c_str());
    }

    const auto scale_rva = static_cast<U32>(reinterpret_cast<std::uint8_t*>(&local_scale) - base);
    g_local_hook = install_typed(*manager, scale_rva, &local_scale_wrapper, result);
    LT_CHECK(result.ok());
    if (result.ok()) {
        LT_CHECK_EQ(scale(8), U64{41});
        LT_CHECK_EQ(g_local_hook.original(8), U64{40});
        // En mitad de la función: lo delata la tabla de funciones de Windows.
        LT_CHECK(manager->check(scale_rva + 2).error == HookError::already_hooked
            || manager->check(scale_rva + 2).error == HookError::not_function_start);
    }
    LT_CHECK(manager->check(mix_rva + 3).error == HookError::not_function_start);
    manager.reset();
    LT_CHECK_EQ(scale(8), U64{40});
    LT_CHECK(mix(1.5, 2.5, 3.5, 4.5, 6, 7.5) == expected);
}

// Con LT_HOOK_TRACE en el entorno, cada excepción que pasa por el proceso deja una línea
// con su código y dónde ocurrió. Para diagnosticar una prueba que tumba el proceso.
LONG CALLBACK trace_exception(EXCEPTION_POINTERS* info)
{
    const auto address = reinterpret_cast<U64>(info->ExceptionRecord->ExceptionAddress);
    const auto module_low = reinterpret_cast<U64>(g_title.base);
    std::string where = "fuera del título";
    if (g_title.base != nullptr && address >= module_low && address < module_low + g_title.db.image_size) {
        where = lt::titledb::Symbolizer(g_title.db).describe(static_cast<U32>(address - module_low));
    }
    std::printf("  [excepción %08lx en %p: %s, rsp %p]\n", info->ExceptionRecord->ExceptionCode,
        info->ExceptionRecord->ExceptionAddress, where.c_str(), reinterpret_cast<void*>(info->ContextRecord->Rsp));
    return EXCEPTION_CONTINUE_SEARCH;
}

} // namespace

int wmain(int argc, wchar_t** argv)
{
    SetConsoleOutputCP(CP_UTF8);
    // Sin búfer: si una prueba tumba el proceso, lo ya impreso dice cuál fue.
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    if (argc != 2) {
        std::printf("uso: lt_hook_tests <ruta de lt_fixture_module.dll>\n");
        return 2;
    }
    if (!load_title(std::filesystem::path(argv[1]))) {
        return 2;
    }
    if (GetEnvironmentVariableW(L"LT_HOOK_TRACE", nullptr, 0) != 0) {
        AddVectoredExceptionHandler(1, &trace_exception);
        std::set_terminate([] {
            std::printf("  [std::terminate]\n");
            std::abort();
        });
    }

    const struct {
        const char* name;
        void (*run)();
    } tests[] = {
        {"lectura de instrucciones", test_decode},
        {"plan de parche", test_plan},
        {"bytes del trampolín", test_trampoline_bytes},
        {"zona de código", test_zone},
        {"zona de código por debajo del módulo", test_zone_below},
        {"sustituir un inicio con direcciones relativas", test_replace_relative_start},
        {"envoltorio", test_wrapper},
        {"sonda", test_probe},
        {"excepciones a través de una sustitución", test_exceptions_cross_replacement},
        {"recorrido de pila a través del trampolín", test_stack_walk_through_trampoline},
        {"rechazos", test_rejections},
        {"interruptor con hilos en marcha", test_toggle_with_threads},
        {"formas sueltas", test_shapes},
        {"una sonda en cada función", test_probe_everything},
        {"sin base de funciones", test_without_database},
    };
    for (const auto& test : tests) {
        std::printf("-- %s\n", test.name);
        test.run();
    }
    return lt_test::finish("lt_hook");
}
