// Autocomprobación del "título" de prueba. Ejercita cada marcador y, además,
// comprueba en la propia imagen cargada que la forma del código es la prometida
// (exportaciones, directorio TLS, datos de desenrollado, tabla de saltos), porque un
// marcador que funciona pero ha perdido su forma no sirve a las herramientas.
#include "fixture.h"

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <exception>
#include <string>
#include <vector>

#include <intrin.h>
#include <windows.h>

namespace lt::fixture {

namespace {

using Bytes = const std::uint8_t*;

std::string describe(const char* format, ...)
{
    char buffer[256];
    va_list arguments;
    va_start(arguments, format);
    std::vsnprintf(buffer, sizeof(buffer), format, arguments);
    va_end(arguments);
    return buffer;
}

// El paso por una variable volátil es deliberado: MSVC 14.29 sufre un error interno
// al optimizar lecturas de bytes a través de la dirección constante de una función.
template <typename Function>
Bytes code_of(Function* function)
{
    Function* volatile opaque = function;
    return reinterpret_cast<Bytes>(opaque);
}

Bytes image_base()
{
    return reinterpret_cast<Bytes>(GetModuleHandleW(nullptr));
}

const IMAGE_NT_HEADERS64* nt_headers()
{
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(image_base());
    return reinterpret_cast<const IMAGE_NT_HEADERS64*>(image_base() + dos->e_lfanew);
}

const IMAGE_DATA_DIRECTORY& data_directory(unsigned index)
{
    return nt_headers()->OptionalHeader.DataDirectory[index];
}

struct Extent {
    Bytes begin = nullptr;
    Bytes end = nullptr;
    bool found = false;
};

// Extensión de una función según la tabla de desenrollado de la imagen.
Extent unwind_extent(Bytes address)
{
    DWORD64 base = 0;
    const RUNTIME_FUNCTION* entry =
        RtlLookupFunctionEntry(reinterpret_cast<DWORD64>(address), &base, nullptr);
    if (entry == nullptr) {
        return {};
    }
    const auto* origin = reinterpret_cast<Bytes>(base);
    return {origin + entry->BeginAddress, origin + entry->EndAddress, true};
}

struct ExpectedExport {
    const char* name;
    const void* address;
    bool is_function;
};

template <typename Function>
ExpectedExport function_export(const char* name, Function* function)
{
    return {name, code_of(function), true};
}

std::vector<ExpectedExport> expected_exports()
{
    return {
        function_export("fx_riprel_global", &fx_riprel_global),
        function_export("fx_cxx_throw", &fx_cxx_throw),
        function_export("fx_cxx_middle", &fx_cxx_middle),
        function_export("fx_cxx_catch", &fx_cxx_catch),
        function_export("fx_seh_fault", &fx_seh_fault),
        function_export("fx_seh_filter", &fx_seh_filter),
        function_export("fx_seh_guard", &fx_seh_guard),
        function_export("fx_tls_touch", &fx_tls_touch),
        function_export("fx_tls_cell", &fx_tls_cell),
        function_export("fx_tls_owner_id", &fx_tls_owner_id),
        function_export("fx_tls_stat", &fx_tls_stat),
        function_export("fx_tls_callback", &fx_tls_callback),
        function_export("fx_thread_body", &fx_thread_body),
        function_export("fx_thread_native", &fx_thread_native),
        function_export("fx_thread_std", &fx_thread_std),
        function_export("fx_virtual_make", &fx_virtual_make),
        function_export("fx_virtual_call", &fx_virtual_call),
        function_export("fx_op_add", &fx_op_add),
        function_export("fx_op_sub", &fx_op_sub),
        function_export("fx_op_xor", &fx_op_xor),
        function_export("fx_op_rol", &fx_op_rol),
        function_export("fx_table_call", &fx_table_call),
        function_export("fx_switch_dense", &fx_switch_dense),
        function_export("fx_asm_frame", &fx_asm_frame),
        function_export("fx_asm_leaf", &fx_asm_leaf),
        function_export("fx_asm_tls_base", &fx_asm_tls_base),
        function_export("fx_asm_ret", &fx_asm_ret),
        function_export("fx_asm_backedge", &fx_asm_backedge),
        function_export("fx_asm_riprel", &fx_asm_riprel),
        function_export("fx_asm_call_target", &fx_asm_call_target),
        function_export("fx_asm_call_first", &fx_asm_call_first),
        function_export("fx_asm_short_branch", &fx_asm_short_branch),
        function_export("fx_asm_scan_clwb", &fx_asm_scan_clwb),
        function_export("fx_asm_scan_clzero", &fx_asm_scan_clzero),
        function_export("fx_asm_zero_lines", &fx_asm_zero_lines),
        function_export("fx_asm_insert_field", &fx_asm_insert_field),
        {"fx_riprel_cell", &fx_riprel_cell, false},
        {"fx_op_table", &fx_op_table, false},
    };
}

// Tramo en el que buscar una forma de código dentro de un marcador. Si el compilador
// lo dejó como función hoja no hay datos de desenrollado que lo delimiten: entonces
// se acota con la siguiente exportación y un máximo fijo.
Extent scan_extent(Bytes code)
{
    const Extent unwind = unwind_extent(code);
    if (unwind.found) {
        return unwind;
    }
    constexpr std::ptrdiff_t kMaxLeaf = 256;
    Bytes end = code + kMaxLeaf;
    for (const ExpectedExport& entry : expected_exports()) {
        const auto* other = static_cast<Bytes>(entry.address);
        if (entry.is_function && other > code && other < end) {
            end = other;
        }
    }
    return {code, end, true};
}

// --- Exportaciones -------------------------------------------------------------

std::string check_export_table()
{
    const IMAGE_DATA_DIRECTORY& directory = data_directory(IMAGE_DIRECTORY_ENTRY_EXPORT);
    if (directory.VirtualAddress == 0 || directory.Size == 0) {
        return "the image has no export directory";
    }
    const Bytes base = image_base();
    const auto* exports =
        reinterpret_cast<const IMAGE_EXPORT_DIRECTORY*>(base + directory.VirtualAddress);
    const auto* names = reinterpret_cast<const DWORD*>(base + exports->AddressOfNames);
    const auto* ordinals = reinterpret_cast<const WORD*>(base + exports->AddressOfNameOrdinals);
    const auto* functions = reinterpret_cast<const DWORD*>(base + exports->AddressOfFunctions);

    const std::vector<ExpectedExport> expected = expected_exports();
    if (exports->NumberOfNames != expected.size()) {
        return describe("%lu exported names, expected %zu",
                        exports->NumberOfNames, expected.size());
    }
    for (const ExpectedExport& entry : expected) {
        const void* from_table = nullptr;
        for (DWORD index = 0; index < exports->NumberOfNames; ++index) {
            const char* name = reinterpret_cast<const char*>(base + names[index]);
            if (std::strcmp(name, entry.name) == 0) {
                from_table = base + functions[ordinals[index]];
                break;
            }
        }
        if (from_table == nullptr) {
            return describe("export %s is missing", entry.name);
        }
        if (from_table != entry.address) {
            return describe("export %s does not point at its symbol", entry.name);
        }
        const HMODULE module = GetModuleHandleW(nullptr);
        if (reinterpret_cast<const void*>(GetProcAddress(module, entry.name)) != entry.address) {
            return describe("the loader resolves %s to a different address", entry.name);
        }
    }
    return {};
}

// Detecta que el enlazador haya fusionado dos marcadores de código idéntico.
std::string check_exports_distinct()
{
    std::vector<const void*> addresses;
    for (const ExpectedExport& entry : expected_exports()) {
        addresses.push_back(entry.address);
    }
    std::sort(addresses.begin(), addresses.end());
    if (std::adjacent_find(addresses.begin(), addresses.end()) != addresses.end()) {
        return "two exports share one address";
    }
    return {};
}

// --- Direccionamiento relativo a rip -------------------------------------------

std::string check_riprel_value()
{
    const std::uint64_t before = fx_riprel_cell;
    const std::uint64_t first = fx_riprel_global();
    const std::uint64_t second = fx_riprel_global();
    if (first != before + 1 || second != before + 2 || fx_riprel_cell != before + 2) {
        return describe("got %llu then %llu starting from %llu", first, second, before);
    }
    return {};
}

// Un gancho sobrescribe los primeros bytes de la función: dentro de ellos tiene que
// empezar una instrucción con operando [rip+desplazamiento] que apunte a la variable
// exportada. Sin optimizar, el compilador puede anteponerle guardados de registros.
std::string check_riprel_at(Bytes code, std::ptrdiff_t max_offset)
{
    Bytes cursor = code;
    for (;;) {
        // push de registro: 50..57, con prefijo REX opcional.
        if ((cursor[0] & 0xF0) == 0x40 && (cursor[1] & 0xF8) == 0x50) {
            cursor += 2;
        } else if ((cursor[0] & 0xF8) == 0x50) {
            cursor += 1;
        } else {
            break;
        }
    }
    const std::ptrdiff_t offset = cursor - code;
    if (offset > max_offset) {
        return describe("the first non-push instruction starts at offset %td", offset);
    }
    while (*cursor == 0x66 || *cursor == 0xF2 || *cursor == 0xF3) {
        ++cursor;
    }
    if ((*cursor & 0xF0) == 0x40) {
        ++cursor;
    }
    cursor += (*cursor == 0x0F) ? 2 : 1;
    const std::uint8_t modrm = *cursor++;
    if ((modrm & 0xC7) != 0x05) {
        return describe("the instruction at offset %td is not rip-relative (modrm %02X)",
                        offset, modrm);
    }
    std::int32_t displacement = 0;
    std::memcpy(&displacement, cursor, sizeof(displacement));
    cursor += sizeof(displacement);
    const auto* cell = reinterpret_cast<Bytes>(&fx_riprel_cell);
    // Tras el desplazamiento puede venir un inmediato de 0, 1 o 4 bytes.
    for (const int immediate : {0, 1, 4}) {
        if (cursor + immediate + displacement == cell) {
            return {};
        }
    }
    return "the rip-relative operand does not point at fx_riprel_cell";
}

std::string check_riprel_shape()
{
    return check_riprel_at(code_of(&fx_riprel_global), 4);
}

// --- Excepciones de C++ --------------------------------------------------------

std::string check_cxx_no_throw()
{
    std::uint32_t unwound = 0;
    const std::uint32_t result = fx_cxx_catch(0, &unwound);
    if (result != 0 || unwound != 1) {
        return describe("result %u, destructors run %u", result, unwound);
    }
    return {};
}

std::string check_cxx_throw_catch()
{
    std::uint32_t unwound = 0;
    const std::uint32_t result = fx_cxx_catch(5, &unwound);
    if (result != 5 + kCaughtBias || unwound != 1) {
        return describe("result %u, destructors run %u", result, unwound);
    }
    return {};
}

// --- Excepciones estructuradas -------------------------------------------------

std::string check_seh(std::uint32_t mode, std::uint32_t expected_result, std::uint32_t expected_code)
{
    std::uint32_t seen = 0;
    const std::uint32_t result = fx_seh_guard(mode, &seen);
    if (result != expected_result || seen != expected_code) {
        return describe("result %u, exception code seen %08X", result, seen);
    }
    return {};
}

// --- Almacenamiento por hilo ---------------------------------------------------

// Modelo de fx_tls_touch sobre un estado explícito.
std::uint64_t tls_model(std::uint32_t& zero, std::uint32_t& seed, std::uint32_t index,
                        std::uint32_t rounds)
{
    for (std::uint32_t round = 0; round < rounds; ++round) {
        zero += index + round;
        seed = seed * 31u + zero;
    }
    return (std::uint64_t{seed} << 32) | zero;
}

const IMAGE_TLS_DIRECTORY64* tls_directory()
{
    const IMAGE_DATA_DIRECTORY& directory = data_directory(IMAGE_DIRECTORY_ENTRY_TLS);
    if (directory.VirtualAddress == 0) {
        return nullptr;
    }
    return reinterpret_cast<const IMAGE_TLS_DIRECTORY64*>(image_base() + directory.VirtualAddress);
}

std::string check_tls_directory()
{
    const IMAGE_TLS_DIRECTORY64* tls = tls_directory();
    if (tls == nullptr) {
        return "the image has no TLS directory";
    }
    const auto* begin = reinterpret_cast<Bytes>(tls->StartAddressOfRawData);
    const auto* end = reinterpret_cast<Bytes>(tls->EndAddressOfRawData);
    if (end <= begin) {
        return "the TLS template is empty";
    }
    const auto* tag = reinterpret_cast<Bytes>(kTlsTag);
    if (std::search(begin, end, tag, tag + sizeof(kTlsTag)) == end) {
        return "the TLS template lacks the text tag";
    }
    std::uint8_t seed[sizeof(kTlsSeed)];
    std::memcpy(seed, &kTlsSeed, sizeof(seed));
    if (std::search(begin, end, seed, seed + sizeof(seed)) == end) {
        return "the TLS template lacks the seed value";
    }
    const auto* callbacks = reinterpret_cast<const PIMAGE_TLS_CALLBACK*>(tls->AddressOfCallBacks);
    if (callbacks == nullptr) {
        return "the TLS directory has no callback list";
    }
    for (; *callbacks != nullptr; ++callbacks) {
        if (*callbacks == &fx_tls_callback) {
            return {};
        }
    }
    return "fx_tls_callback is not in the TLS callback list";
}

std::string check_tls_process_attach()
{
    const std::uint32_t attached = fx_tls_stat(kTlsStatProcessAttach);
    const std::uint32_t seen = fx_tls_stat(kTlsStatTemplateSeen);
    if (attached != 1 || seen < 1) {
        return describe("process attach callbacks %u, templates seen %u", attached, seen);
    }
    return {};
}

// El bloque que el sistema da al hilo debe contener nuestras variables: se llega a
// él con el puntero de fx_asm_tls_base y el índice que guarda el directorio.
std::string check_tls_block_layout()
{
    const IMAGE_TLS_DIRECTORY64* tls = tls_directory();
    if (tls == nullptr) {
        return "the image has no TLS directory";
    }
    const DWORD index = *reinterpret_cast<const DWORD*>(tls->AddressOfIndex);
    const auto* blocks = static_cast<Bytes const*>(fx_asm_tls_base());
    const Bytes block = blocks[index];
    const std::size_t size = static_cast<std::size_t>(tls->EndAddressOfRawData
                                                      - tls->StartAddressOfRawData)
        + tls->SizeOfZeroFill;
    const auto* cell = reinterpret_cast<Bytes>(fx_tls_cell());
    if (cell < block || cell >= block + size) {
        return "the thread_local is outside the thread's TLS block";
    }
    return {};
}

struct MainTlsState {
    std::uint32_t zero = 0;
    std::uint32_t seed = kTlsSeed;
};

std::string check_tls_main(MainTlsState& state, std::uint32_t index, std::uint32_t rounds)
{
    const std::uint64_t expected = tls_model(state.zero, state.seed, index, rounds);
    const std::uint64_t actual = fx_tls_touch(index, rounds);
    if (actual != expected) {
        return describe("got %016llX, expected %016llX", actual, expected);
    }
    if (fx_tls_owner_id() != GetCurrentThreadId()) {
        return "the thread_local object does not belong to the main thread";
    }
    return {};
}

struct TlsCounters {
    std::uint32_t attach;
    std::uint32_t detach;
    std::uint32_t seen;
    std::uint32_t built;
    std::uint32_t destroyed;
};

TlsCounters read_tls_counters()
{
    return {fx_tls_stat(kTlsStatThreadAttach), fx_tls_stat(kTlsStatThreadDetach),
            fx_tls_stat(kTlsStatTemplateSeen), fx_tls_stat(kTlsStatOwnerBuilt),
            fx_tls_stat(kTlsStatOwnerDestroyed)};
}

using ThreadLauncher = std::uint32_t (*)(std::uint32_t, std::uint32_t, ThreadReport*);

std::string check_threads(ThreadLauncher launcher, std::uint32_t count, std::uint32_t rounds)
{
    std::vector<ThreadReport> reports(count);
    const TlsCounters before = read_tls_counters();
    const std::uint32_t completed = launcher(count, rounds, reports.data());
    const TlsCounters after = read_tls_counters();
    if (completed != count) {
        return describe("%u of %u threads completed", completed, count);
    }
    const std::uintptr_t main_cell = fx_tls_cell();
    for (std::uint32_t index = 0; index < count; ++index) {
        const ThreadReport& report = reports[index];
        std::uint32_t zero = 0;
        std::uint32_t seed = kTlsSeed;
        const std::uint64_t first = tls_model(zero, seed, index, rounds);
        const std::uint64_t second = tls_model(zero, seed, index + 1, rounds);
        if (report.template_ok != 1) {
            return describe("thread %u did not start from the pristine template", index);
        }
        if (report.owner_ok != 1) {
            return describe("thread %u did not construct its thread_local object", index);
        }
        if (report.first != first || report.second != second) {
            return describe("thread %u computed %016llX and %016llX", index, report.first,
                            report.second);
        }
        if (report.tls_cell == main_cell) {
            return describe("thread %u shares its TLS block with the main thread", index);
        }
        for (std::uint32_t other = 0; other < index; ++other) {
            if (reports[other].tls_cell == report.tls_cell) {
                return describe("threads %u and %u share a TLS block", other, index);
            }
        }
    }
    // Otros hilos del sistema también disparan avisos: solo se exige un mínimo.
    if (after.attach - before.attach < count || after.detach - before.detach < count
        || after.seen - before.seen < count) {
        return describe("thread callbacks: %u attach, %u detach, %u templates seen",
                        after.attach - before.attach, after.detach - before.detach,
                        after.seen - before.seen);
    }
    if (after.built - before.built < count || after.destroyed - before.destroyed < count) {
        return describe("thread_local objects: %u built, %u destroyed",
                        after.built - before.built, after.destroyed - before.destroyed);
    }
    return {};
}

std::string check_tls_access_shape()
{
    const Extent extent = scan_extent(code_of(&fx_tls_touch));
    // mov r64, gs:[58h]: prefijo gs, REX.W, 8B, modrm con SIB, SIB sin base, disp32.
    for (Bytes cursor = extent.begin; cursor + 9 <= extent.end; ++cursor) {
        std::uint32_t displacement = 0;
        std::memcpy(&displacement, cursor + 5, sizeof(displacement));
        if (cursor[0] == 0x65 && (cursor[1] & 0xFB) == 0x48 && cursor[2] == 0x8B
            && (cursor[3] & 0xC7) == 0x04 && cursor[4] == 0x25 && displacement == 0x58) {
            return {};
        }
    }
    return "fx_tls_touch does not read gs:[58h]";
}

// --- Despacho virtual y tabla de punteros --------------------------------------

std::string check_virtual()
{
    Shape* const rect = fx_virtual_make(0);
    Shape* const triangle = fx_virtual_make(1);
    if (rect == nullptr || triangle == nullptr || fx_virtual_make(2) != nullptr) {
        return "the factory did not return both implementations";
    }
    // Rectángulo 3x4 crecido en 2: lados 5 y 6, suma 11, área 30.
    // Triángulo de base 6 y altura 5 crecido en 2: base 10, área 25.
    const std::uint64_t rect_value = fx_virtual_call(rect, 2);
    const std::uint64_t triangle_value = fx_virtual_call(triangle, 2);
    if (rect_value != 41 || triangle_value != 35) {
        return describe("got %llu and %llu", rect_value, triangle_value);
    }
    return {};
}

std::string check_table_call()
{
    const std::uint64_t a = 1000;
    const std::uint64_t b = 37;
    // Cada entrada suma su propio índice al resultado de la operación.
    const std::uint64_t expected[kOpCount] = {a + b, a - b + 1, (a ^ b) + 2, (a << b) + 3};
    for (std::uint32_t index = 0; index < kOpCount; ++index) {
        const std::uint64_t actual = fx_table_call(index, a, b);
        if (actual != expected[index]) {
            return describe("entry %u: got %llu, expected %llu", index, actual, expected[index]);
        }
    }
    return {};
}

// Cambiar una entrada de la tabla debe cambiar a quién se llama.
std::string check_table_swap()
{
    const BinaryOp original = fx_op_table[0];
    fx_op_table[0] = fx_op_table[1];
    const std::uint64_t swapped = fx_table_call(0, 50, 8);
    fx_op_table[0] = original;
    const std::uint64_t restored = fx_table_call(0, 50, 8);
    if (swapped != 42 || restored != 58) {
        return describe("got %llu and %llu", swapped, restored);
    }
    return {};
}

// --- Tabla de saltos -----------------------------------------------------------

std::uint64_t switch_model(std::uint32_t selector, std::uint64_t value, std::uint64_t cell)
{
    const std::uint64_t by_case[kSwitchCases] = {
        value + 11,
        value * 3,
        value ^ 0x5A5A,
        value >> 3,
        value << 5,
        ~value,
        value - 77,
        ((value << 9) | (value >> 55)) ^ 1,
        value / 7,
        value % 1000,
        value + value + 1,
        value | 0xF0F0,
        value & 0x0FF0,
        value * value,
        cell + value,
        value + 15,
    };
    return selector < kSwitchCases ? by_case[selector] : 0;
}

std::string check_switch_values()
{
    const std::uint64_t value = 123456789;
    for (std::uint32_t selector = 0; selector < kSwitchCases + 2; ++selector) {
        const std::uint64_t expected = switch_model(selector, value, fx_riprel_cell);
        const std::uint64_t actual = fx_switch_dense(selector, value);
        if (actual != expected) {
            return describe("case %u: got %llu, expected %llu", selector, actual, expected);
        }
    }
    return {};
}

std::string check_switch_shape()
{
    const Extent extent = scan_extent(code_of(&fx_switch_dense));
    // Una tabla de saltos acaba en un salto indirecto por registro (FF /4).
    for (Bytes cursor = extent.begin; cursor + 2 <= extent.end; ++cursor) {
        if (cursor[0] == 0xFF && (cursor[1] & 0xF8) == 0xE0) {
            return {};
        }
    }
    return "fx_switch_dense has no indirect jump through a register";
}

// --- Ensamblador ---------------------------------------------------------------

struct Crossing {
    std::uint64_t value;
};

std::uint64_t triple(std::uint64_t value)
{
    return value * 3;
}

std::uint64_t throwing_callback(std::uint64_t value)
{
    throw Crossing{value};
}

std::string check_asm_frame()
{
    const std::uint64_t result = fx_asm_frame(&triple, 14);
    if (result != 56) {
        return describe("result %llu", result);
    }
    const Extent extent = unwind_extent(code_of(&fx_asm_frame));
    if (!extent.found || extent.begin != code_of(&fx_asm_frame)) {
        return "fx_asm_frame has no unwind entry of its own";
    }
    return {};
}

// Si las directivas de desenrollado del marco fuesen incorrectas, la excepción no
// llegaría hasta aquí.
std::string check_asm_frame_unwind()
{
    try {
        const std::uint64_t result = fx_asm_frame(&throwing_callback, 77);
        return describe("no exception arrived (result %llu)", result);
    } catch (const Crossing& crossing) {
        if (crossing.value != 77) {
            return describe("the exception arrived carrying %llu", crossing.value);
        }
    }
    return {};
}

std::string check_asm_leaf()
{
    const std::uint64_t result = fx_asm_leaf(5, 7);
    if (result != 19) {
        return describe("result %llu", result);
    }
    if (unwind_extent(code_of(&fx_asm_leaf)).found) {
        return "fx_asm_leaf has unwind data and should not";
    }
    return {};
}

std::string check_asm_tls_base()
{
    const void* from_asm = fx_asm_tls_base();
    const void* from_block = reinterpret_cast<const void*>(__readgsqword(0x58));
    if (from_asm == nullptr || from_asm != from_block) {
        return "the pointer differs from the one in the thread environment block";
    }
    // mov rax, gs:[58h] seguido de ret.
    const std::uint8_t expected[] = {0x65, 0x48, 0x8B, 0x04, 0x25, 0x58, 0, 0, 0, 0xC3};
    if (std::memcmp(code_of(&fx_asm_tls_base), expected, sizeof(expected)) != 0) {
        return "fx_asm_tls_base does not have the expected encoding";
    }
    return {};
}

std::string check_asm_ret()
{
    fx_asm_ret();
    if (*code_of(&fx_asm_ret) != 0xC3) {
        return "fx_asm_ret does not start with ret";
    }
    if (unwind_extent(code_of(&fx_asm_ret)).found) {
        return "fx_asm_ret has unwind data and should not";
    }
    return {};
}

std::string check_asm_backedge()
{
    const std::uint64_t result = fx_asm_backedge(100);
    if (result != 5050) {
        return describe("result %llu", result);
    }
    return {};
}

std::string check_asm_riprel()
{
    const std::uint64_t result = fx_asm_riprel(1000);
    if (result != fx_riprel_cell + 1000) {
        return describe("result %llu", result);
    }
    return check_riprel_at(code_of(&fx_asm_riprel), 0);
}

std::string check_asm_call_first()
{
    const std::uint64_t result = fx_asm_call_first(&triple, 14);
    if (result != 43) {
        return describe("result %llu", result);
    }
    // sub rsp, 28h (4 bytes) y a continuación la llamada relativa.
    if (code_of(&fx_asm_call_first)[4] != 0xE8) {
        return "fx_asm_call_first does not call within its first bytes";
    }
    if (!unwind_extent(code_of(&fx_asm_call_first)).found) {
        return "fx_asm_call_first has no unwind entry";
    }
    return {};
}

std::string check_asm_short_branch()
{
    if (fx_asm_short_branch(0) != 7 || fx_asm_short_branch(21) != 42) {
        return "wrong result";
    }
    // test rcx, rcx (3 bytes) y un salto condicional corto.
    if (code_of(&fx_asm_short_branch)[3] != 0x74) {
        return "fx_asm_short_branch does not have a short branch at offset 3";
    }
    return {};
}

// Los objetivos de búsqueda no se ejecutan: solo se leen sus bytes.
std::string check_scan_target(Bytes code, const std::uint8_t* pattern, std::size_t length)
{
    constexpr std::size_t kWindow = 16;
    if (std::search(code, code + kWindow, pattern, pattern + length) == code + kWindow) {
        return "the instruction is not present in the function";
    }
    return {};
}

std::string check_scan_clwb()
{
    // clwb byte ptr [rcx]
    const std::uint8_t pattern[] = {0x66, 0x0F, 0xAE, 0x31};
    return check_scan_target(code_of(&fx_asm_scan_clwb), pattern, sizeof(pattern));
}

std::string check_scan_clzero()
{
    // clzero
    const std::uint8_t pattern[] = {0x0F, 0x01, 0xFC};
    return check_scan_target(code_of(&fx_asm_scan_clzero), pattern, sizeof(pattern));
}

// --- Ejecución -----------------------------------------------------------------

class Runner {
public:
    template <typename Check>
    void run(const char* name, Check&& check)
    {
        std::string failure;
        try {
            failure = check();
        } catch (const std::exception& error) {
            failure = describe("unexpected exception: %s", error.what());
        } catch (...) {
            failure = "unexpected exception";
        }
        if (failure.empty()) {
            std::printf("ok   %s\n", name);
        } else {
            std::printf("FAIL %s: %s\n", name, failure.c_str());
            ++failures_;
        }
    }

    int failures() const { return failures_; }

private:
    int failures_ = 0;
};

int run_all()
{
    constexpr std::uint32_t kThreads = 6;
    constexpr std::uint32_t kRounds = 2000;
    const auto access_violation = static_cast<std::uint32_t>(EXCEPTION_ACCESS_VIOLATION);

    Runner runner;
    MainTlsState main_tls;

    runner.run("exports.table", check_export_table);
    runner.run("exports.distinct", check_exports_distinct);
    runner.run("riprel.value", check_riprel_value);
    runner.run("riprel.shape", check_riprel_shape);
    runner.run("cxx.no_throw", check_cxx_no_throw);
    runner.run("cxx.throw_catch", check_cxx_throw_catch);
    runner.run("seh.no_fault", [] { return check_seh(kSehModeNone, 7, 0); });
    runner.run("seh.access_violation", [access_violation] {
        return check_seh(kSehModeAccessViolation, kSehHandled, access_violation);
    });
    runner.run("seh.raised_code",
               [] { return check_seh(kSehModeRaise, kSehHandled, kSehCustomCode); });
    runner.run("tls.directory", check_tls_directory);
    runner.run("tls.callback_process_attach", check_tls_process_attach);
    runner.run("tls.block_layout", check_tls_block_layout);
    runner.run("tls.access_shape", check_tls_access_shape);
    runner.run("tls.main_thread", [&main_tls] { return check_tls_main(main_tls, 3, kRounds); });
    runner.run("thread.native",
               [] { return check_threads(&fx_thread_native, kThreads, kRounds); });
    runner.run("thread.std", [] { return check_threads(&fx_thread_std, kThreads, kRounds); });
    // El estado del hilo principal debe seguir donde lo dejó, sin rastro de los demás.
    runner.run("tls.main_thread_isolated",
               [&main_tls] { return check_tls_main(main_tls, 9, kRounds); });
    runner.run("virtual.dispatch", check_virtual);
    runner.run("table.call", check_table_call);
    runner.run("table.pointer_swap", check_table_swap);
    runner.run("switch.values", check_switch_values);
    runner.run("switch.shape", check_switch_shape);
    runner.run("asm.frame", check_asm_frame);
    runner.run("asm.frame_unwind", check_asm_frame_unwind);
    runner.run("asm.leaf", check_asm_leaf);
    runner.run("asm.tls_base", check_asm_tls_base);
    runner.run("asm.ret", check_asm_ret);
    runner.run("asm.backedge", check_asm_backedge);
    runner.run("asm.riprel", check_asm_riprel);
    runner.run("asm.call_first", check_asm_call_first);
    runner.run("asm.short_branch", check_asm_short_branch);
    runner.run("scan.clwb", check_scan_clwb);
    runner.run("scan.clzero", check_scan_clzero);

    if (runner.failures() != 0) {
        std::printf("FIXTURE FAILED (%d)\n", runner.failures());
        return 1;
    }
    std::printf("FIXTURE OK\n");
    return 0;
}

}  // namespace

}  // namespace lt::fixture

int main()
{
    return lt::fixture::run_all();
}
