// Pruebas del cargador.
//
// Uso: lt_loader_tests <título de prueba> <título de prueba con importaciones ausentes>
//                      <carpeta de trabajo>
// Lo primero: la reserva del principio del almacenamiento por hilo de este ejecutable.
#include "lt/loader/title_tls_reserve.h"

#include <cstdint>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#include <windows.h>

#include "check.h"
#include "lt/loader/address_plan.h"
#include "lt/loader/gateway.h"
#include "lt/loader/import_policy.h"
#include "lt/loader/instruction_pass.h"
#include "lt/loader/instruction_scan.h"
#include "lt/loader/prepare.h"
#include "lt/loader/title_loader.h"
#include "lt/loader/zone_unwind.h"
#include "lt/titledb/files.h"
#include "lt/titledb/pe.h"

namespace fs = std::filesystem;
using namespace lt::loader;
using lt::hook::CodeZone;
using lt::titledb::PeImage;

namespace {

#define LT_NOINLINE __declspec(noinline)

std::unique_ptr<CodeZone> zone_near(const void* address)
{
    std::string error;
    CodeZone::Sizes sizes;
    sizes.code_bytes = std::size_t{64} << 10;
    sizes.data_bytes = std::size_t{64} << 10;
    return CodeZone::create_near(address, 1, sizes, error);
}

// Deshace un marco con las tablas de Windows, como haría un recorrido de pila con un
// hilo parado en `pc`. La pila es de mentira: `frame_bytes` de marco y, encima, una
// dirección de retorno conocida.
bool unwinds_through(const std::uint8_t* pc, std::size_t frame_bytes)
{
    std::uint64_t stack[64] = {};
    const std::uint64_t planted = 0x1122334455ull;
    stack[frame_bytes / 8] = planted;
    CONTEXT context{};
    context.Rip = reinterpret_cast<DWORD64>(pc);
    context.Rsp = reinterpret_cast<DWORD64>(stack);
    DWORD64 image_base = 0;
    const PRUNTIME_FUNCTION entry = RtlLookupFunctionEntry(context.Rip, &image_base, nullptr);
    if (entry == nullptr) {
        // Sin descripción, Windows la trata como función hoja.
        return frame_bytes == 0;
    }
    void* handler_data = nullptr;
    DWORD64 establisher = 0;
    RtlVirtualUnwind(UNW_FLAG_NHANDLER, image_base, context.Rip, entry, &context, &handler_data, &establisher, nullptr);
    return context.Rip == planted && context.Rsp == reinterpret_cast<DWORD64>(stack + frame_bytes / 8 + 1);
}

std::uint64_t insert_reference(std::uint64_t into, std::uint64_t from, unsigned length, unsigned index)
{
    const std::uint64_t field = length == 0 ? ~std::uint64_t{0} : (std::uint64_t{1} << length) - 1;
    const std::uint64_t mask = field << index;
    return (into & ~mask) | ((from << index) & mask);
}

// --- reglas de importación --------------------------------------------------------

void test_policy()
{
    std::puts("-- reglas de importación");
    ImportPolicy policy = ImportPolicy::defaults();
    ImportClass cls = ImportClass::denied;
    LT_CHECK(policy.classify("KERNEL32.dll", "CreateFileW", cls) && cls == ImportClass::windows);
    LT_CHECK(policy.classify("api-ms-win-crt-heap-l1-1-0.dll", "malloc", cls) && cls == ImportClass::windows);
    LT_CHECK(policy.classify("VCRUNTIME140_1.dll", "__CxxFrameHandler4", cls) && cls == ImportClass::windows);
    LT_CHECK(policy.classify("WS2_32.dll", "#3", cls) && cls == ImportClass::denied);
    // Sin regla: decide quien pregunta, y la respuesta por defecto es no.
    LT_CHECK(!policy.classify("consola_inventada.dll", "Algo", cls));
    LT_CHECK(!policy.classify("kernel32.dll.falso", "Algo", cls));

    policy.add(ImportRule{"Consola_Inventada.dll", "*", ImportClass::own});
    policy.add(ImportRule{"kernel32.dll", "Sleep", ImportClass::denied});
    LT_CHECK(policy.classify("consola_inventada.DLL", "Algo", cls) && cls == ImportClass::own);
    LT_CHECK(policy.classify("kernel32.dll", "Sleep", cls) && cls == ImportClass::denied);
    LT_CHECK(policy.classify("kernel32.dll", "SleepEx", cls) && cls == ImportClass::windows);

    lt::titledb::PeImport by_name;
    by_name.name = "Función";
    lt::titledb::PeImport by_ordinal;
    by_ordinal.by_ordinal = true;
    by_ordinal.ordinal = 17;
    LT_CHECK_EQ(import_symbol(by_name), std::string("Función"));
    LT_CHECK_EQ(import_symbol(by_ordinal), std::string("#17"));
}

void test_policy_file(const fs::path& work)
{
    std::puts("-- fichero de reglas");
    const fs::path file = work / "reglas.tsv";
    const std::string text = "# comentario\n\nxmem.dll\t*\tpropia\r\nkernel32.dll\tBeep\tdenegada\n";
    std::string error;
    LT_CHECK(lt::titledb::write_file(file, std::vector<std::uint8_t>(text.begin(), text.end()), error));
    ImportPolicy policy = ImportPolicy::defaults();
    const std::size_t before = policy.size();
    LT_CHECK(policy.load_file(file, error));
    LT_CHECK_EQ(policy.size(), before + 2);
    ImportClass cls = ImportClass::windows;
    LT_CHECK(policy.classify("XMEM.DLL", "XMemAlloc", cls) && cls == ImportClass::own);
    LT_CHECK(policy.classify("kernel32.dll", "Beep", cls) && cls == ImportClass::denied);
    // Un fichero que no existe no es un error; uno mal escrito, sí.
    LT_CHECK(policy.load_file(work / "no-existe.tsv", error));
    const std::string bad = "xmem.dll\tXMemAlloc\tquizá\n";
    LT_CHECK(lt::titledb::write_file(file, std::vector<std::uint8_t>(bad.begin(), bad.end()), error));
    LT_CHECK(!policy.load_file(file, error));
    LT_CHECK(lt_test::contains(error, "línea 1"));
}

// --- plan de direcciones -----------------------------------------------------------

void test_address_plan()
{
    std::puts("-- plan de direcciones");
    // Un sitio libre cualquiera: se reserva, se anota dónde cayó y se suelta.
    const std::uint64_t unit = std::uint64_t{1} << 16;
    void* probe = VirtualAlloc(nullptr, 4 * unit, MEM_RESERVE, PAGE_NOACCESS);
    LT_CHECK(probe != nullptr);
    const auto base = reinterpret_cast<std::uint64_t>(probe);
    VirtualFree(probe, 0, MEM_RELEASE);

    AddressPlan plan;
    std::string error;
    LT_CHECK(plan.reserve("juego", RangeClass::image, base, 2 * unit, error));
    LT_CHECK(!plan.reserve("otro", RangeClass::reserved, base + unit, 2 * unit, error));
    LT_CHECK(lt_test::contains(error, "otro"));
    LT_CHECK(plan.find(base + 2 * unit - 1) != nullptr && plan.find(base + 2 * unit - 1)->owner == "juego");
    LT_CHECK(plan.find(base + 2 * unit) == nullptr);
    // Reservada de verdad: Windows no deja a nadie más caer ahí.
    LT_CHECK(VirtualAlloc(reinterpret_cast<void*>(base), unit, MEM_RESERVE, PAGE_NOACCESS) == nullptr);

    LT_CHECK(plan.release(base));
    LT_CHECK(!plan.release(base));
    LT_CHECK(plan.find(base) == nullptr);
    plan.record("capa", RangeClass::code_zone, RangeBacking::private_memory, base + 3 * unit, 4096);
    plan.record("imagen", RangeClass::image, RangeBacking::windows_image, base, 2 * unit);
    LT_CHECK_EQ(plan.ranges().size(), std::size_t{2});
    LT_CHECK(plan.ranges().front().owner == "imagen"); // ordenadas por dirección
    plan.forget(base);
    LT_CHECK_EQ(plan.ranges().size(), std::size_t{1});
}

// --- copia preparada ---------------------------------------------------------------

void test_prepare(const fs::path& title)
{
    std::puts("-- copia preparada");
    std::vector<std::uint8_t> file;
    std::string error;
    PeImage image;
    LT_CHECK(lt::titledb::read_file(title, file, error));
    LT_CHECK(PeImage::parse(file, image, error));
    LT_CHECK(!image.imports.empty());
    LT_CHECK(!image.tls.callbacks.empty());

    std::vector<std::uint8_t> prepared;
    PrepareReport report;
    LT_CHECK(prepare_image(file, image, PrepareOptions{}, prepared, report, error));
    LT_CHECK_EQ(prepared.size(), file.size());
    LT_CHECK_EQ(report.entry_rva, image.headers.entry_rva);
    LT_CHECK(report.tls_callbacks == image.tls.callbacks);
    LT_CHECK_EQ(report.imports_detached, static_cast<std::uint32_t>(image.imports.size()));

    PeImage after;
    LT_CHECK(PeImage::parse(prepared, after, error));
    LT_CHECK((after.headers.characteristics & 0x2000) != 0);     // biblioteca
    LT_CHECK_EQ(after.headers.entry_rva, std::uint32_t{0});      // sin punto de entrada
    LT_CHECK((after.headers.dll_characteristics & 0x0040) == 0); // base fija
    LT_CHECK(after.imports.empty());
    // Un ejecutable preparado como biblioteca no lleva directorio TLS: su almacenamiento
    // por hilo lo instala la capa. Con keep_tls se queda, sin la lista de avisos.
    LT_CHECK(!after.tls.present);
    PrepareOptions keeping;
    keeping.keep_tls = true;
    std::vector<std::uint8_t> kept_bytes;
    PeImage kept;
    LT_CHECK(prepare_image(file, image, keeping, kept_bytes, report, error));
    LT_CHECK(PeImage::parse(kept_bytes, kept, error));
    LT_CHECK(kept.tls.present && kept.tls.callbacks.empty());
    // Al quitar la lista de avisos, su campo ya no se reubica: si no, dejaría de ser cero.
    LT_CHECK_EQ(kept.relocations.size() + 1, image.relocations.size());
    LT_CHECK_EQ(kept.tls.template_size, image.tls.template_size);
    LT_CHECK_EQ(after.exports.size(), image.exports.size());
    LT_CHECK_EQ(after.runtime_functions.size(), image.runtime_functions.size());
    LT_CHECK_EQ(after.relocations.size(), image.relocations.size());
    // El código no se toca.
    for (const auto& section : image.sections) {
        if (section.executable()) {
            LT_CHECK(std::memcmp(prepared.data() + section.raw_offset, file.data() + section.raw_offset,
                         section.backed_size) == 0);
        }
    }

    // Modo ejecutable: una sola importación, la del ancla.
    PrepareOptions executable;
    executable.mode = PrepareMode::executable;
    LT_CHECK(!prepare_image(file, image, executable, prepared, report, error)); // falta el ancla
    executable.anchor_library = "ancla.dll";
    executable.anchor_symbol = "entrar";
    executable.trap_entry = true;
    LT_CHECK(prepare_image(file, image, executable, prepared, report, error));
    PeImage as_process;
    LT_CHECK(PeImage::parse(prepared, as_process, error));
    LT_CHECK((as_process.headers.characteristics & 0x2000) == 0);
    LT_CHECK_EQ(as_process.headers.entry_rva, image.headers.entry_rva);
    LT_CHECK_EQ(as_process.imports.size(), std::size_t{1});
    if (as_process.imports.size() == 1) {
        LT_CHECK_EQ(as_process.imports.front().dll, std::string("ancla.dll"));
        LT_CHECK_EQ(as_process.imports.front().name, std::string("entrar"));
    }
    std::uint8_t entry[2] = {};
    LT_CHECK(as_process.read(image.headers.entry_rva, entry));
    LT_CHECK(entry[0] == 0xCC && entry[1] == 0xCC);
}

// --- descripciones de pila ---------------------------------------------------------

void test_unwind_info()
{
    std::puts("-- descripciones de pila");
    const std::vector<std::uint8_t> alloc = unwind_info_for_alloc(0x28);
    LT_CHECK_EQ(alloc.size(), std::size_t{8});
    LT_CHECK(alloc[0] == 1 && alloc[1] == 0 && alloc[2] == 1 && alloc[3] == 0);
    LT_CHECK(alloc[5] == 0x42); // bajar 28h: (28h/8 - 1) en los bits altos, código 2 en los bajos

    // Una función con marco: push rbp; sub rsp, 20h; guarda rbx. Versión 2, con un
    // código de epílogo delante que hay que saltarse.
    const std::uint8_t function[] = {
        0x02, 0x0A, 0x05, 0x00, //
        0x02, 0x06,             // epílogo (solo versión 2)
        0x0A, 0x34, 0x06, 0x00, // guardar rbx en [rsp+30h]: dos casillas
        0x05, 0x32,             // bajar 20h
        0x01, 0x50,             // push rbp
    };
    std::vector<std::uint8_t> body;
    LT_CHECK(unwind_info_as_body(nullptr, function, 0, body));
    LT_CHECK(body[0] == 1 && body[1] == 0 && body[2] == 4);
    LT_CHECK(body[4] == 0 && body[5] == 0x34 && body[6] == 0x06 && body[7] == 0x00);
    LT_CHECK(body[8] == 0 && body[9] == 0x32);
    LT_CHECK(body[10] == 0 && body[11] == 0x50);

    std::vector<std::uint8_t> lowered;
    LT_CHECK(unwind_info_as_body(nullptr, function, 32, lowered));
    LT_CHECK(lowered[2] == 5);
    LT_CHECK(lowered[5] == 0x32); // los 32 bytes de más, lo primero que se deshace
    LT_CHECK(lowered[7] == 0x34);

    // Un código desconocido o una versión rara: no se copia a ciegas.
    const std::uint8_t unknown[] = {0x01, 0x04, 0x01, 0x00, 0x04, 0x07, 0x00, 0x00};
    LT_CHECK(!unwind_info_as_body(nullptr, unknown, 0, body));
    const std::uint8_t version[] = {0x03, 0x00, 0x00, 0x00};
    LT_CHECK(!unwind_info_as_body(nullptr, version, 0, body));
}

// --- pasarelas ---------------------------------------------------------------------

LT_NOINLINE std::uint64_t target_add(std::uint64_t value)
{
    return value + 1;
}

LT_NOINLINE std::uint64_t target_double(std::uint64_t value)
{
    return value * 2;
}

struct DeniedSeen {
    int calls = 0;
    std::string symbol;
    std::uint64_t caller = 0;
    void* frames[16] = {};
    unsigned frame_count = 0;
};

void on_denied(const Gate& gate, std::uint64_t caller, void* context)
{
    auto& seen = *static_cast<DeniedSeen*>(context);
    ++seen.calls;
    seen.symbol = gate.symbol();
    seen.caller = caller;
    // Un recorrido de pila desde dentro, con las mismas tablas que usa Windows para
    // repartir excepciones: tiene que atravesar el tramo común de las pasarelas y llegar
    // a quien llamó.
    CONTEXT walk;
    RtlCaptureContext(&walk);
    seen.frame_count = 0;
    while (seen.frame_count < 16 && walk.Rip != 0) {
        seen.frames[seen.frame_count++] = reinterpret_cast<void*>(walk.Rip);
        DWORD64 base = 0;
        const PRUNTIME_FUNCTION entry = RtlLookupFunctionEntry(walk.Rip, &base, nullptr);
        if (entry == nullptr) {
            walk.Rip = *reinterpret_cast<DWORD64*>(walk.Rsp);
            walk.Rsp += 8;
        } else {
            void* handler_data = nullptr;
            DWORD64 establisher = 0;
            RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, walk.Rip, entry, &walk, &handler_data, &establisher, nullptr);
        }
    }
}

using Unary = std::uint64_t (*)(std::uint64_t);

LT_NOINLINE std::uint64_t call_through(void* gate, std::uint64_t value)
{
    // El resultado pasa por una variable volátil para que la llamada no se convierta en
    // un salto: la dirección de retorno tiene que quedar dentro de esta función.
    volatile Unary function = reinterpret_cast<Unary>(gate);
    volatile std::uint64_t result = function(value);
    return result;
}

void test_gateways()
{
    std::puts("-- pasarelas");
    std::string error;
    std::unique_ptr<CodeZone> zone = zone_near(&test_gateways);
    LT_CHECK(zone != nullptr);
    ZoneUnwind unwind(*zone);
    std::unique_ptr<GatewayTable> table = GatewayTable::create(*zone, unwind, error);
    LT_CHECK(table != nullptr);
    LT_CHECK(unwind.publish());

    Gate* gate = table->add("Biblioteca.dll", "Sumar", ImportClass::windows, reinterpret_cast<void*>(&target_add));
    LT_CHECK(gate != nullptr);
    LT_CHECK(gate->mode() == GateMode::forward);
    LT_CHECK(zone->contains_code(gate->address()));
    LT_CHECK_EQ(call_through(gate->address(), 41), std::uint64_t{42});
    LT_CHECK_EQ(gate->calls(), std::uint64_t{0}); // en modo directo no se cuenta nada

    gate->set_mode(GateMode::count);
    for (int index = 0; index < 5; ++index) {
        LT_CHECK_EQ(call_through(gate->address(), 1), std::uint64_t{2});
    }
    LT_CHECK_EQ(gate->calls(), std::uint64_t{5});

    // Cambiar el destino no cambia la dirección de la pasarela.
    void* const address = gate->address();
    gate->set_target(reinterpret_cast<void*>(&target_double));
    LT_CHECK(gate->address() == address);
    LT_CHECK_EQ(call_through(address, 21), std::uint64_t{42});
    LT_CHECK_EQ(gate->calls(), std::uint64_t{6});
    gate->set_mode(GateMode::forward);
    LT_CHECK_EQ(call_through(address, 4), std::uint64_t{8});
    LT_CHECK_EQ(gate->calls(), std::uint64_t{6});

    LT_CHECK(table->find("biblioteca.DLL", "Sumar") == gate);
    LT_CHECK(table->find("biblioteca.dll", "sumar") == nullptr); // los símbolos distinguen mayúsculas

    // Denegación: se anota quién llamó y, si se pide, la ejecución sigue con un cero.
    DeniedSeen seen;
    table->set_deny_action(DenyAction::return_zero);
    table->set_denied_handler(&on_denied, &seen);
    Gate* denied = table->add("consola.dll", "Ausente", ImportClass::denied, nullptr);
    LT_CHECK(denied != nullptr && denied->mode() == GateMode::deny);
    LT_CHECK_EQ(call_through(denied->address(), 7), std::uint64_t{0});
    LT_CHECK_EQ(call_through(denied->address(), 7), std::uint64_t{0});
    LT_CHECK_EQ(seen.calls, 2);
    LT_CHECK_EQ(seen.symbol, std::string("Ausente"));
    LT_CHECK_EQ(denied->calls(), std::uint64_t{2});
    const std::vector<DeniedCaller> callers = denied->denied_callers();
    LT_CHECK_EQ(callers.size(), std::size_t{1});
    const auto begin = reinterpret_cast<std::uint64_t>(&call_through);
    if (!callers.empty()) {
        LT_CHECK(callers.front().calls == 2);
        LT_CHECK(callers.front().address > begin && callers.front().address < begin + 128);
    }
    bool walked = false;
    for (unsigned index = 0; index < seen.frame_count; ++index) {
        const auto frame = reinterpret_cast<std::uint64_t>(seen.frames[index]);
        walked = walked || (frame > begin && frame < begin + 128);
    }
    LT_CHECK(walked);

    // Sin destino no hay otro modo que denegar; con destino vuelve a servir.
    denied->set_mode(GateMode::count);
    LT_CHECK(denied->mode() == GateMode::deny);
    denied->set_target(reinterpret_cast<void*>(&target_add));
    LT_CHECK(denied->mode() == GateMode::forward);
    LT_CHECK_EQ(call_through(denied->address(), 9), std::uint64_t{10});
    denied->set_target(nullptr);
    LT_CHECK_EQ(call_through(denied->address(), 9), std::uint64_t{0});
}

// --- instrucciones de consola sobre código sintético -------------------------------

struct Synthetic {
    std::uint8_t* base = nullptr;
    std::uint32_t size = 0x4000;
    std::uint32_t used = 0;

    Synthetic()
    {
        base = static_cast<std::uint8_t*>(VirtualAlloc(nullptr, size, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
        std::memset(base, 0xCC, size);
    }
    ~Synthetic() { VirtualFree(base, 0, MEM_RELEASE); }

    // Añade una función, separada de la anterior por relleno. Devuelve su rva.
    std::uint32_t add(std::initializer_list<std::uint8_t> code)
    {
        used = (used + 31) & ~31u;
        const std::uint32_t rva = used;
        std::memcpy(base + rva, code.begin(), code.size());
        used += static_cast<std::uint32_t>(code.size());
        return rva;
    }

    template <typename Function>
    Function at(std::uint32_t rva) const
    {
        return reinterpret_cast<Function>(base + rva);
    }
};

const std::uint8_t* detour_target(const std::uint8_t* site)
{
    std::int32_t delta = 0;
    std::memcpy(&delta, site + 1, sizeof(delta));
    return site + 5 + delta;
}

void test_scan()
{
    std::puts("-- búsqueda de instrucciones");
    Synthetic code;
    const std::uint32_t clwb = code.add({0x66, 0x0F, 0xAE, 0x31, 0xC3});          // clwb [rcx]; ret
    const std::uint32_t wait = code.add({0x0F, 0x01, 0xFA, 0x0F, 0x01, 0xFB, 0xC3}); // monitorx; mwaitx; ret
    const std::uint32_t plain = code.add({0x48, 0x89, 0xC8, 0xC3});               // mov rax, rcx; ret
    // Los mismos bytes de clzero, pero tras algo que no es código.
    const std::uint32_t dirty = code.add({0x06, 0x07, 0x0F, 0x01, 0xFC, 0xC3});
    // Una función de la tabla que no se decodifica entera.
    const std::uint32_t listed = code.add({0x0F, 0x01, 0xFC, 0x06, 0xC3});

    const CodeRange range{0, std::span<const std::uint8_t>(code.base, code.size)};
    const FunctionRange functions[] = {{plain, 4}, {listed, 5}};
    std::vector<ConsoleInstruction> found;
    ScanStats stats;
    scan_console_instructions(std::span(&range, 1), functions, found, stats);
    LT_CHECK_EQ(found.size(), std::size_t{5});
    LT_CHECK_EQ(stats.functions, std::size_t{2});
    LT_CHECK_EQ(stats.functions_unclean, std::size_t{1});
    if (found.size() == 5) {
        LT_CHECK(found[0].rva == clwb && found[0].op == ConsoleOp::clwb && found[0].length == 4 && found[0].trusted);
        LT_CHECK(found[0].function_rva == 0 && found[0].extent_rva == clwb && found[0].extent_size == 5);
        LT_CHECK(found[1].rva == wait && found[1].op == ConsoleOp::monitorx && found[1].trusted);
        LT_CHECK(found[2].rva == wait + 3 && found[2].op == ConsoleOp::mwaitx && found[2].trusted);
        LT_CHECK(found[3].rva == dirty + 2 && found[3].op == ConsoleOp::clzero && !found[3].trusted);
        LT_CHECK(found[4].rva == listed && found[4].function_rva == listed && !found[4].trusted);
    }

    // Con un procesador que lo tiene todo no se toca nada; lo dudoso tampoco se toca nunca.
    std::unique_ptr<CodeZone> zone = zone_near(code.base);
    ZoneUnwind unwind(*zone);
    HostFeatures everything;
    everything.present.fill(true);
    PassReport report;
    std::string error;
    LT_CHECK(apply_instruction_pass(code.base, code.size, found, everything, *zone, unwind, report, error));
    LT_CHECK_EQ(report.native, std::size_t{5});
    LT_CHECK(report.rewritten.empty());
    LT_CHECK(code.base[clwb] == 0x66);

    LT_CHECK(apply_instruction_pass(code.base, code.size, found, HostFeatures::none(), *zone, unwind, report, error));
    LT_CHECK_EQ(report.nops, std::size_t{3});
    LT_CHECK_EQ(report.left, std::size_t{2});
    LT_CHECK_EQ(report.rewritten.size(), std::size_t{3});
    LT_CHECK(code.base[dirty + 2] == 0x0F && code.base[listed] == 0x0F);
    // Anuladas: se pueden ejecutar en cualquier procesador.
    code.at<void (*)(void*)>(clwb)(&report);
    code.at<void (*)()>(wait)();
    if (!report.rewritten.empty()) {
        LT_CHECK(report.rewritten.front().rva == clwb && report.rewritten.front().length == 4);
        LT_CHECK(report.rewritten.front().original[0] == 0x66 && report.rewritten.front().original[3] == 0x31);
    }
}

void test_clzero()
{
    std::puts("-- sustituto de clzero");
    Synthetic code;
    // Bucle con la forma real: el salto vuelve justo a clzero.
    const std::uint32_t loop = code.add({
        0x48, 0x89, 0xC8,       // mov rax, rcx
        0x0F, 0x01, 0xFC,       // clzero
        0x48, 0x83, 0xC0, 0x40, // add rax, 40h
        0x48, 0x39, 0xD0,       // cmp rax, rdx
        0x72, 0xF4,             // jb clzero
        0xC3,
    });
    // No cambia registros: devuelve rcx tal como entró.
    const std::uint32_t keeps = code.add({
        0x48, 0x89, 0xC8, // mov rax, rcx
        0x0F, 0x01, 0xFC, // clzero
        0x49, 0x89, 0xC0, // mov r8, rax
        0x48, 0x89, 0xC8, // mov rax, rcx
        0xC3,
    });
    // No cambia el acarreo ni el desbordamiento.
    const std::uint32_t carry = code.add({
        0x48, 0x89, 0xC8, // mov rax, rcx
        0xF9,             // stc
        0x0F, 0x01, 0xFC, // clzero
        0x49, 0x89, 0xC0, // mov r8, rax
        0x0F, 0x92, 0xC0, // setc al
        0x0F, 0xB6, 0xC0, // movzx eax, al
        0xC3,
    });
    const std::uint32_t overflow = code.add({
        0x49, 0x89, 0xC9, // mov r9, rcx
        0xB0, 0x7F,       // mov al, 7Fh
        0xFE, 0xC0,       // inc al: desborda
        0x4C, 0x89, 0xC8, // mov rax, r9
        0x0F, 0x01, 0xFC, // clzero
        0x49, 0x89, 0xC0, // mov r8, rax
        0x0F, 0x90, 0xC0, // seto al
        0x0F, 0xB6, 0xC0, // movzx eax, al
        0xC3,
    });
    const std::uint32_t no_overflow = code.add({
        0x48, 0x89, 0xC8, // mov rax, rcx
        0x48, 0x85, 0xC0, // test rax, rax: acarreo y desbordamiento a cero
        0x0F, 0x01, 0xFC, // clzero
        0x49, 0x89, 0xC0, // mov r8, rax
        0x0F, 0x90, 0xC0, // seto al
        0x0F, 0x92, 0xC1, // setc cl
        0x08, 0xC8,       // or al, cl
        0x0F, 0xB6, 0xC0, // movzx eax, al
        0xC3,
    });
    // Sin sitio: tras clzero viene el final de la función.
    const std::uint32_t tight = code.add({0x48, 0x89, 0xC8, 0x0F, 0x01, 0xFC, 0xC3});
    // Otro salto entra en los bytes que pisaría el salto nuevo.
    const std::uint32_t entered = code.add({
        0x48, 0x89, 0xC8,       // mov rax, rcx
        0x0F, 0x01, 0xFC,       // clzero
        0x48, 0x83, 0xC0, 0x40, // add rax, 40h   <- aquí vuelve el salto
        0x48, 0x39, 0xD0,       // cmp rax, rdx
        0x72, 0xF7,             // jb add
        0xC3,
    });

    const CodeRange range{0, std::span<const std::uint8_t>(code.base, code.size)};
    std::vector<ConsoleInstruction> found;
    ScanStats stats;
    scan_console_instructions(std::span(&range, 1), {}, found, stats);
    LT_CHECK_EQ(found.size(), std::size_t{7});

    std::unique_ptr<CodeZone> zone = zone_near(code.base);
    ZoneUnwind unwind(*zone);
    PassReport report;
    std::string error;
    LT_CHECK(apply_instruction_pass(code.base, code.size, found, HostFeatures::none(), *zone, unwind, report, error));
    LT_CHECK_EQ(report.detours, std::size_t{5});
    LT_CHECK_EQ(report.left, std::size_t{2});
    for (const RewriteOutcome& outcome : report.outcomes) {
        if (outcome.instruction.rva == tight + 3) {
            LT_CHECK(outcome.action == RewriteAction::left && lt_test::contains(outcome.reason, "no hay sitio"));
        }
        if (outcome.instruction.rva == entered + 3) {
            LT_CHECK(outcome.action == RewriteAction::left && lt_test::contains(outcome.reason, "otro salto"));
        }
    }
    LT_CHECK(code.base[tight + 3] == 0x0F && code.base[entered + 3] == 0x0F);
    LT_CHECK(code.base[loop + 3] == 0xE9);
    LT_CHECK(unwind.publish());
    LT_CHECK(zone->seal());

    // El bucle borra las líneas de caché enteras que tocan el rango, y nada más.
    alignas(64) std::uint8_t memory[320];
    std::memset(memory, 0xEE, sizeof(memory));
    code.at<void (*)(void*, void*)>(loop)(memory + 64 + 13, memory + 64 + 13 + 128);
    bool exact = true;
    for (std::size_t index = 0; index < sizeof(memory); ++index) {
        const bool inside = index >= 64 && index < 64 + 128;
        exact = exact && memory[index] == (inside ? 0x00 : 0xEE);
    }
    LT_CHECK(exact);

    std::memset(memory, 0xEE, sizeof(memory));
    void* const pointer = memory + 200;
    LT_CHECK(code.at<void* (*)(void*)>(keeps)(pointer) == pointer);
    LT_CHECK(memory[191] == 0xEE && memory[192] == 0x00 && memory[255] == 0x00 && memory[256] == 0xEE);
    LT_CHECK_EQ(code.at<std::uint64_t (*)(void*)>(carry)(memory), std::uint64_t{1});
    LT_CHECK_EQ(code.at<std::uint64_t (*)(void*)>(overflow)(memory), std::uint64_t{1});
    LT_CHECK_EQ(code.at<std::uint64_t (*)(void*)>(no_overflow)(memory), std::uint64_t{0});

    // Un hilo parado dentro del sustituto se puede recorrer: fuera del tramo con la pila
    // bajada es una función hoja; dentro, hay 16 bytes de más.
    const std::uint8_t* stub = detour_target(code.base + loop + 3);
    LT_CHECK(zone->contains_code(stub));
    LT_CHECK(unwinds_through(stub, 0));
    LT_CHECK(unwinds_through(stub + 5, 16));
}

void test_insertq()
{
    std::puts("-- sustituto de insertq");
    struct Case {
        std::uint8_t length;
        std::uint8_t index;
    };
    const Case cases[] = {{8, 0}, {0x18, 0}, {0x10, 0x10}, {0x10, 0x30}, {8, 8}, {8, 0x18}, {0, 0}, {1, 63}, {63, 1}, {32, 32}};

    Synthetic code;
    std::vector<std::uint32_t> low;
    std::vector<std::uint32_t> same;
    std::vector<std::uint32_t> high;
    for (const Case& c : cases) {
        low.push_back(code.add({
            0x66, 0x48, 0x0F, 0x6E, 0xC1,             // movq xmm0, rcx
            0x66, 0x48, 0x0F, 0x6E, 0xCA,             // movq xmm1, rdx
            0xF2, 0x0F, 0x78, 0xC1, c.length, c.index, // insertq xmm0, xmm1, largo, índice
            0x66, 0x48, 0x0F, 0x7E, 0xC0,             // movq rax, xmm0
            0xC3,
        }));
        same.push_back(code.add({
            0x66, 0x48, 0x0F, 0x6E, 0xD1,             // movq xmm2, rcx
            0xF2, 0x0F, 0x78, 0xD2, c.length, c.index, // insertq xmm2, xmm2, largo, índice
            0x66, 0x48, 0x0F, 0x7E, 0xD0,             // movq rax, xmm2
            0xC3,
        }));
        high.push_back(code.add({
            0x48, 0x83, 0xEC, 0x28,                         // sub rsp, 28h
            0xF3, 0x44, 0x0F, 0x7F, 0x0C, 0x24,             // movdqu [rsp], xmm9
            0xF3, 0x44, 0x0F, 0x7F, 0x64, 0x24, 0x10,       // movdqu [rsp+16], xmm12
            0x66, 0x4C, 0x0F, 0x6E, 0xC9,                   // movq xmm9, rcx
            0x66, 0x4C, 0x0F, 0x6E, 0xE2,                   // movq xmm12, rdx
            0xF2, 0x45, 0x0F, 0x78, 0xCC, c.length, c.index, // insertq xmm9, xmm12, largo, índice
            0x66, 0x4C, 0x0F, 0x7E, 0xC8,                   // movq rax, xmm9
            0xF3, 0x44, 0x0F, 0x6F, 0x0C, 0x24,             // movdqu xmm9, [rsp]
            0xF3, 0x44, 0x0F, 0x6F, 0x64, 0x24, 0x10,       // movdqu xmm12, [rsp+16]
            0x48, 0x83, 0xC4, 0x28,                         // add rsp, 28h
            0xC3,
        }));
    }

    const CodeRange range{0, std::span<const std::uint8_t>(code.base, code.size)};
    std::vector<ConsoleInstruction> found;
    ScanStats stats;
    scan_console_instructions(std::span(&range, 1), {}, found, stats);
    LT_CHECK_EQ(found.size(), std::size(cases) * 3);

    std::unique_ptr<CodeZone> zone = zone_near(code.base);
    ZoneUnwind unwind(*zone);
    PassReport report;
    std::string error;
    LT_CHECK(apply_instruction_pass(code.base, code.size, found, HostFeatures::none(), *zone, unwind, report, error));
    LT_CHECK_EQ(report.detours, std::size(cases) * 3);
    LT_CHECK(unwind.publish());
    LT_CHECK(zone->seal());

    using Binary = std::uint64_t (*)(std::uint64_t, std::uint64_t);
    using Single = std::uint64_t (*)(std::uint64_t);
    const std::uint64_t into = 0x0123456789ABCDEFull;
    const std::uint64_t from = 0xFEDCBA9876543210ull;
    for (std::size_t index = 0; index < std::size(cases); ++index) {
        const Case& c = cases[index];
        LT_CHECK_EQ(code.at<Binary>(low[index])(into, from), insert_reference(into, from, c.length, c.index));
        LT_CHECK_EQ(code.at<Binary>(low[index])(~into, ~from), insert_reference(~into, ~from, c.length, c.index));
        LT_CHECK_EQ(code.at<Single>(same[index])(into), insert_reference(into, into, c.length, c.index));
        LT_CHECK_EQ(code.at<Binary>(high[index])(into, from), insert_reference(into, from, c.length, c.index));
    }
}

// --- carga del título de prueba ----------------------------------------------------

std::uint32_t g_query_seen = 0;
std::string g_notify_seen;

std::uint32_t own_query(std::uint32_t selector)
{
    g_query_seen = selector;
    return selector * 3 + 1;
}

void own_notify(const char* message)
{
    g_notify_seen = message;
}

DWORD WINAPI tls_cell_thread(LPVOID parameter)
{
    auto* slot = static_cast<std::uintptr_t*>(parameter);
    title_tls_thread_started(); // lo que hace el anfitrión en cada hilo nuevo
    *slot = reinterpret_cast<std::uintptr_t (*)()>(reinterpret_cast<void*>(slot[1]))();
    return 0;
}

void test_title(const fs::path& noload, const fs::path& work)
{
    std::puts("-- carga del título de prueba");
    LoadOptions options;
    options.executable = noload;
    options.local = work / "local";
    options.host = HostFeatures::none();
    options.deny_action = DenyAction::return_zero;
    options.own.push_back(OwnExport{"LT_ABSENT_CONSOLE.dll", "fx_absent_query", reinterpret_cast<void*>(&own_query)});
    std::string error;
    std::unique_ptr<LoadedTitle> title = LoadedTitle::load(options, error);
    LT_CHECK(title != nullptr);
    if (title == nullptr) {
        std::printf("   %s\n", error.c_str());
        return;
    }
    const LoadedModule& module = title->title();
    const auto handle = static_cast<HMODULE>(module.handle);
    const auto exported = [&](const char* name) { return reinterpret_cast<std::uint8_t*>(GetProcAddress(handle, name)); };
    const auto rva_of = [&](const char* name) { return static_cast<std::uint32_t>(exported(name) - module.base); };

    LT_CHECK(module.prepared_now);
    LT_CHECK(fs::exists(module.prepared));
    LT_CHECK(module.prepared.parent_path().parent_path().filename() == fs::path(title->db().short_id()));
    LT_CHECK(module.entry_rva != 0 && title->entry_point() == module.base + module.entry_rva);
    LT_CHECK(!module.tls_callbacks.empty());
    LT_CHECK(title->plan().find(reinterpret_cast<std::uint64_t>(module.base) + 16) != nullptr);
    LT_CHECK(title->plan().find(reinterpret_cast<std::uint64_t>(module.zone->base())) != nullptr);

    // El almacenamiento por hilo del juego va al principio del de este ejecutable, que es
    // el primer puesto de la tabla: el que el código de un ejecutable da por suyo.
    const HostTlsReserve reserve = host_tls_reserve();
    LT_CHECK(reserve.usable);
    LT_CHECK(install_title_tls(module, reserve, error));
    LT_CHECK(title_tls_installed());
    LT_CHECK_EQ(*reinterpret_cast<const std::uint32_t*>(module.base + module.tls_index_rva), std::uint32_t{0});

    // Windows ha registrado su tabla de funciones.
    DWORD64 image_base = 0;
    LT_CHECK(RtlLookupFunctionEntry(reinterpret_cast<DWORD64>(exported("fx_asm_frame")), &image_base, nullptr) != nullptr);
    LT_CHECK(image_base == reinterpret_cast<DWORD64>(module.base));
    LT_CHECK(module.has_tls);
    const auto tls_cell = reinterpret_cast<std::uintptr_t (*)()>(reinterpret_cast<void*>(exported("fx_tls_cell")));
    const std::uintptr_t here = tls_cell();
    std::uintptr_t other[2] = {0, reinterpret_cast<std::uintptr_t>(tls_cell)};
    const HANDLE thread = CreateThread(nullptr, 0, tls_cell_thread, other, 0, nullptr);
    WaitForSingleObject(thread, INFINITE);
    CloseHandle(thread);
    LT_CHECK(here != 0 && other[0] != 0 && here != other[0]);
    // La variable por hilo del juego cae dentro de la reserva de este ejecutable.
    LT_CHECK(here >= reinterpret_cast<std::uintptr_t>(lt_title_tls_reserve) - 64 &&
        here < reinterpret_cast<std::uintptr_t>(lt_title_tls_reserve) + sizeof(lt_title_tls_reserve));
    const auto touch = reinterpret_cast<std::uint64_t (*)(std::uint32_t, std::uint32_t)>(
        reinterpret_cast<void*>(exported("fx_tls_touch")));
    LT_CHECK(touch(1, 4) != 0);

    // Importaciones: las de Windows a Windows, la que pone la capa, y la que nadie pone.
    LT_CHECK_EQ(module.imports.size(), title->db().imports.size());
    LT_CHECK_EQ(module.count(ImportClass::own), std::size_t{1});
    LT_CHECK_EQ(module.count(ImportClass::denied), std::size_t{1});
    LT_CHECK_EQ(module.count(ImportClass::windows), module.imports.size() - 2);
    for (const BoundImport& bound : module.imports) {
        void* const slot = *reinterpret_cast<void**>(module.base + bound.slot_rva);
        LT_CHECK(bound.is_data ? slot != nullptr : (bound.gate != nullptr && slot == bound.gate->address()));
    }
    const auto probe = reinterpret_cast<std::uint32_t (*)(std::uint32_t)>(reinterpret_cast<void*>(exported("fx_absent_probe")));
    LT_CHECK_EQ(probe(5), std::uint32_t{16});
    LT_CHECK_EQ(g_query_seen, std::uint32_t{5});
    Gate* notify = title->gateways().find("lt_absent_console.dll", "fx_absent_notify");
    LT_CHECK(notify != nullptr);
    if (notify != nullptr) {
        LT_CHECK(notify->mode() == GateMode::deny);
        LT_CHECK_EQ(notify->calls(), std::uint64_t{1});
        const std::vector<DeniedCaller> callers = notify->denied_callers();
        const auto begin = reinterpret_cast<std::uint64_t>(exported("fx_absent_probe"));
        LT_CHECK(callers.size() == 1 && callers.front().address > begin && callers.front().address < begin + 96);
        // La misma pasarela, ahora con alguien detrás.
        notify->set_target(reinterpret_cast<void*>(&own_notify));
        LT_CHECK_EQ(probe(2), std::uint32_t{7});
        LT_CHECK_EQ(g_notify_seen, std::string("lt-fixture"));
    }
    Gate* thread_id = title->gateways().find("KERNEL32.dll", "GetCurrentThreadId");
    LT_CHECK(thread_id != nullptr);
    if (thread_id != nullptr) {
        const auto through = reinterpret_cast<DWORD (*)()>(thread_id->address());
        LT_CHECK_EQ(through(), GetCurrentThreadId());
        thread_id->set_mode(GateMode::count);
        LT_CHECK_EQ(through(), GetCurrentThreadId());
        LT_CHECK_EQ(thread_id->calls(), std::uint64_t{1});
    }

    // Instrucciones de consola: cuatro encontradas, tres reescritas y una que no cabe.
    LT_CHECK_EQ(module.console_instructions.size(), std::size_t{4});
    LT_CHECK_EQ(module.pass.nops, std::size_t{1});
    LT_CHECK_EQ(module.pass.detours, std::size_t{2});
    LT_CHECK_EQ(module.pass.left, std::size_t{1});

    alignas(64) std::uint8_t memory[256];
    std::memset(memory, 0xEE, sizeof(memory));
    reinterpret_cast<void (*)(void*)>(reinterpret_cast<void*>(exported("fx_asm_scan_clwb")))(memory);
    reinterpret_cast<void (*)(void*, void*)>(reinterpret_cast<void*>(exported("fx_asm_zero_lines")))(memory + 64, memory + 192);
    LT_CHECK(memory[63] == 0xEE && memory[64] == 0 && memory[191] == 0 && memory[192] == 0xEE);
    const auto insert = reinterpret_cast<std::uint64_t (*)(std::uint64_t, std::uint64_t)>(
        reinterpret_cast<void*>(exported("fx_asm_insert_field")));
    LT_CHECK_EQ(insert(0x1111111111111111ull, 0xABCD), insert_reference(0x1111111111111111ull, 0xABCD, 16, 8));

    // El cerrojo de versión sigue reconociendo la función reescrita, y un gancho cuyo
    // inicio caería sobre código reescrito se rechaza.
    LT_CHECK(title->hooks().check(rva_of("fx_asm_insert_field")).ok());
    LT_CHECK(title->hooks().check(rva_of("fx_asm_frame")).ok());
    const lt::hook::HookResult overlapped = title->hooks().check(rva_of("fx_asm_scan_clwb"));
    LT_CHECK(overlapped.error == lt::hook::HookError::rejected && lt_test::contains(overlapped.message, "reescrito"));
    lt::hook::HookResult result;
    lt::hook::Hook* hook = title->hooks().install_probe(rva_of("fx_asm_insert_field"), result);
    LT_CHECK(hook != nullptr);
    LT_CHECK_EQ(insert(0, 0xFFFF), std::uint64_t{0xFFFF00});
    LT_CHECK(hook != nullptr && hook->calls() == 1);

    LT_CHECK(title->seal(error));
    LT_CHECK(title->sealed());
    LT_CHECK_EQ(insert(0, 0x1234), std::uint64_t{0x123400});

    // Un hilo parado en el sustituto de insertq: la función tiene un marco de 28h, y en
    // el tramo con la pila bajada hay 32 bytes más.
    const std::uint8_t* site = exported("fx_asm_insert_field") + 14;
    const std::uint8_t* hooked_site = static_cast<const std::uint8_t*>(hook != nullptr ? hook->original() : nullptr);
    (void)hooked_site;
    LT_CHECK(*site == 0xE9);
    if (*site == 0xE9) {
        const std::uint8_t* stub = detour_target(site);
        LT_CHECK(module.zone->contains_code(stub));
        LT_CHECK(unwinds_through(stub, 0x28));
        LT_CHECK(unwinds_through(stub + 5, 0x28 + 32));
    }

    // Segunda carga: la copia preparada ya existe y se reutiliza.
    title.reset();
    title = LoadedTitle::load(options, error);
    LT_CHECK(title != nullptr);
    if (title != nullptr) {
        LT_CHECK(!title->title().prepared_now);
        // Sin reescritura, las instrucciones se encuentran pero se dejan como están.
        title.reset();
        options.rewrite_instructions = false;
        title = LoadedTitle::load(options, error);
        LT_CHECK(title != nullptr);
        if (title != nullptr) {
            LT_CHECK_EQ(title->title().console_instructions.size(), std::size_t{4});
            LT_CHECK(title->title().pass.rewritten.empty());
        }
    }
}

} // namespace

int wmain(int argc, wchar_t** argv)
{
    SetConsoleOutputCP(CP_UTF8);
    if (argc < 4) {
        std::puts("uso: lt_loader_tests <título> <título con importaciones ausentes> <carpeta de trabajo>");
        return 2;
    }
    const fs::path title = argv[1];
    const fs::path noload = argv[2];
    const fs::path work = argv[3];
    std::error_code code;
    fs::remove_all(work, code);
    fs::create_directories(work, code);

    test_policy();
    test_policy_file(work);
    test_address_plan();
    test_prepare(title);
    test_unwind_info();
    test_gateways();
    test_scan();
    test_clzero();
    test_insertq();
    test_title(noload, work);
    return lt_test::finish("lt_loader");
}
