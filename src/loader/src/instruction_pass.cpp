#include "lt/loader/instruction_pass.h"

#include <algorithm>
#include <cstring>
#include <initializer_list>

#include <windows.h>

#include <Zydis/Zydis.h>

#include "lt/hook/decode.h"

namespace lt::loader {

namespace {

constexpr std::size_t jump_size = 5;
constexpr std::size_t max_window = sizeof(RewrittenBytes::original);

const ZydisDecoder& decoder()
{
    static const ZydisDecoder instance = [] {
        ZydisDecoder created;
        ZydisDecoderInit(&created, ZYDIS_MACHINE_MODE_LONG_64, ZYDIS_STACK_WIDTH_64);
        return created;
    }();
    return instance;
}

// Código en construcción. Los saltos y las referencias a datos se apuntan aparte y se
// resuelven cuando se sabe dónde va a quedar el código.
class Emitter {
public:
    void bytes(std::initializer_list<std::uint8_t> values) { code_.insert(code_.end(), values); }
    void byte(std::uint8_t value) { code_.push_back(value); }
    void copy(const std::uint8_t* data, std::size_t size) { code_.insert(code_.end(), data, data + size); }

    // Desplazamiento de 32 bits relativo al final del campo, hacia `target`.
    void rel32(const std::uint8_t* target)
    {
        fixups_.push_back(Fixup{code_.size(), target});
        code_.insert(code_.end(), 4, 0);
    }

    std::size_t size() const { return code_.size(); }

    bool place(std::uint8_t* at) const
    {
        std::memcpy(at, code_.data(), code_.size());
        for (const Fixup& fixup : fixups_) {
            const std::uint8_t* next = at + fixup.offset + 4;
            if (!hook::fits_rel32(reinterpret_cast<std::uint64_t>(next), reinterpret_cast<std::uint64_t>(fixup.target))) {
                return false;
            }
            const auto delta = static_cast<std::int32_t>(fixup.target - next);
            std::memcpy(at + fixup.offset, &delta, sizeof(delta));
        }
        return true;
    }

private:
    struct Fixup {
        std::size_t offset = 0;
        const std::uint8_t* target = nullptr;
    };
    std::vector<std::uint8_t> code_;
    std::vector<Fixup> fixups_;
};

// Tramo del código de sustitución en el que la pila está `stack_bytes` más abajo.
struct Lowered {
    std::size_t begin = 0;
    std::size_t end = 0;
    std::uint32_t stack_bytes = 0;
};

// clzero: pone a cero la línea de caché de 64 bytes que contiene la dirección de rax.
// No cambia registros ni indicadores, así que el sustituto guarda y repone los que usa.
Lowered emit_clzero(Emitter& out)
{
    Lowered lowered;
    lowered.stack_bytes = 16;
    out.bytes({0x48, 0x8D, 0x64, 0x24, 0xF0}); // lea rsp, [rsp-16]
    lowered.begin = out.size();
    out.bytes({0x48, 0x89, 0x04, 0x24});       // mov [rsp], rax
    out.bytes({0x48, 0x89, 0x4C, 0x24, 0x08}); // mov [rsp+8], rcx
    out.byte(0x9F);                            // lahf: cinco indicadores a ah
    out.bytes({0x0F, 0x90, 0xC0});             // seto al: el sexto
    out.bytes({0x48, 0x8B, 0x0C, 0x24});       // mov rcx, [rsp]
    out.bytes({0x48, 0x83, 0xE1, 0xC0});       // and rcx, -64
    out.bytes({0x48, 0xC7, 0x01, 0, 0, 0, 0}); // mov qword [rcx], 0
    for (std::uint8_t offset = 8; offset < 64; offset = static_cast<std::uint8_t>(offset + 8)) {
        out.bytes({0x48, 0xC7, 0x41, offset, 0, 0, 0, 0}); // mov qword [rcx+offset], 0
    }
    out.bytes({0x04, 0x7F});                   // add al, 7Fh: repone el indicador de desbordamiento
    out.byte(0x9E);                            // sahf: repone los otros cinco
    out.bytes({0x48, 0x8B, 0x4C, 0x24, 0x08}); // mov rcx, [rsp+8]
    out.bytes({0x48, 0x8B, 0x04, 0x24});       // mov rax, [rsp]
    out.bytes({0x48, 0x8D, 0x64, 0x24, 0x10}); // lea rsp, [rsp+16]
    lowered.end = out.size();
    return lowered;
}

// insertq dst, src, largo, índice: copia `largo` bits bajos de src a dst a partir del bit
// `índice`, dentro de los 64 bits bajos. Solo usa instrucciones vectoriales, que no
// tocan indicadores; los dos registros auxiliares se guardan en la pila y se reponen.
// `mask` apunta a 16 bytes de la zona: la máscara del campo ya desplazada, y ceros.
Lowered emit_insertq(Emitter& out, std::uint8_t dst, std::uint8_t src, std::uint8_t index, const std::uint8_t* mask)
{
    std::uint8_t scratch[2] = {};
    std::size_t chosen = 0;
    for (std::uint8_t candidate = 0; chosen < 2; ++candidate) {
        if (candidate != dst && candidate != src) {
            scratch[chosen++] = candidate;
        }
    }
    const std::uint8_t a = scratch[0]; // el campo de src, colocado
    const std::uint8_t b = scratch[1]; // la máscara, y luego el resultado
    const auto modrm = [](std::uint8_t reg, std::uint8_t rm) {
        return static_cast<std::uint8_t>(0xC0 | ((reg & 7) << 3) | (rm & 7));
    };

    Lowered lowered;
    lowered.stack_bytes = 32;
    out.bytes({0x48, 0x8D, 0x64, 0x24, 0xE0}); // lea rsp, [rsp-32]
    lowered.begin = out.size();
    out.bytes({0xF3, 0x0F, 0x7F, static_cast<std::uint8_t>(0x04 | (a << 3)), 0x24});       // movdqu [rsp], a
    out.bytes({0xF3, 0x0F, 0x7F, static_cast<std::uint8_t>(0x44 | (b << 3)), 0x24, 0x10}); // movdqu [rsp+16], b
    out.byte(0x66);                                                                         // movdqa a, src
    if (src >= 8) {
        out.byte(0x41);
    }
    out.bytes({0x0F, 0x6F, modrm(a, src)});
    out.bytes({0x66, 0x0F, 0x73, static_cast<std::uint8_t>(0xF0 | a), index});             // psllq a, índice
    out.bytes({0xF3, 0x0F, 0x6F, static_cast<std::uint8_t>(0x05 | (b << 3))});             // movdqu b, [máscara]
    out.rel32(mask);
    out.bytes({0x66, 0x0F, 0xDB, modrm(a, b)}); // pand a, b: el campo nuevo
    out.byte(0x66);                             // pandn b, dst: dst sin el campo
    if (dst >= 8) {
        out.byte(0x41);
    }
    out.bytes({0x0F, 0xDF, modrm(b, dst)});
    out.bytes({0x66, 0x0F, 0xEB, modrm(b, a)}); // por b, a
    out.byte(0x66);                             // movdqa dst, b
    if (dst >= 8) {
        out.byte(0x44);
    }
    out.bytes({0x0F, 0x6F, modrm(dst, b)});
    out.bytes({0xF3, 0x0F, 0x6F, static_cast<std::uint8_t>(0x04 | (a << 3)), 0x24});       // movdqu a, [rsp]
    out.bytes({0xF3, 0x0F, 0x6F, static_cast<std::uint8_t>(0x44 | (b << 3)), 0x24, 0x10}); // movdqu b, [rsp+16]
    out.bytes({0x48, 0x8D, 0x64, 0x24, 0x20}); // lea rsp, [rsp+32]
    lowered.end = out.size();
    return lowered;
}

void write_nop(std::uint8_t* at, std::size_t length)
{
    static constexpr std::uint8_t forms[][9] = {
        {0x90},
        {0x66, 0x90},
        {0x0F, 0x1F, 0x00},
        {0x0F, 0x1F, 0x40, 0x00},
        {0x0F, 0x1F, 0x44, 0x00, 0x00},
        {0x66, 0x0F, 0x1F, 0x44, 0x00, 0x00},
        {0x0F, 0x1F, 0x80, 0x00, 0x00, 0x00, 0x00},
        {0x0F, 0x1F, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00},
        {0x66, 0x0F, 0x1F, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00},
    };
    while (length != 0) {
        const std::size_t piece = std::min<std::size_t>(length, 9);
        std::memcpy(at, forms[piece - 1], piece);
        at += piece;
        length -= piece;
    }
}

// Una instrucción que el salto pisa y hay que ejecutar en otro sitio. Solo se aceptan
// las que dan igual dónde estén y no mueven la pila.
bool movable_as_is(const std::uint8_t* code, std::size_t available, std::uint8_t& length)
{
    ZydisDecodedInstruction decoded;
    ZydisDecodedOperand operands[ZYDIS_MAX_OPERAND_COUNT];
    if (!ZYAN_SUCCESS(ZydisDecoderDecodeFull(&decoder(), code, available, &decoded, operands))) {
        return false;
    }
    length = decoded.length;
    if ((decoded.attributes & ZYDIS_ATTRIB_IS_RELATIVE) != 0) {
        return false;
    }
    switch (decoded.meta.category) {
    case ZYDIS_CATEGORY_RET:
    case ZYDIS_CATEGORY_SYSRET:
    case ZYDIS_CATEGORY_UNCOND_BR:
    case ZYDIS_CATEGORY_COND_BR:
    case ZYDIS_CATEGORY_CALL:
    case ZYDIS_CATEGORY_INTERRUPT:
    case ZYDIS_CATEGORY_SYSCALL:
    case ZYDIS_CATEGORY_SYSTEM:
        return false;
    default:
        break;
    }
    for (std::uint8_t index = 0; index < decoded.operand_count; ++index) {
        const ZydisDecodedOperand& operand = operands[index];
        if (operand.type == ZYDIS_OPERAND_TYPE_REGISTER && (operand.actions & ZYDIS_OPERAND_ACTION_MASK_WRITE) != 0 &&
            ZydisRegisterGetLargestEnclosing(ZYDIS_MACHINE_MODE_LONG_64, operand.reg.value) == ZYDIS_REGISTER_RSP) {
            return false;
        }
    }
    return true;
}

// Cierto si algún salto directo del tramo aterriza dentro de (begin, end).
bool branch_lands_inside(const std::uint8_t* base, const ConsoleInstruction& site, std::uint32_t begin, std::uint32_t end)
{
    std::uint32_t offset = 0;
    while (offset < site.extent_size) {
        hook::Instruction instruction;
        if (!hook::decode(base + site.extent_rva + offset, site.extent_size - offset, instruction)) {
            return true; // no debería pasar en un tramo limpio; ante la duda, no se toca
        }
        if (instruction.has_relative_immediate) {
            const std::uint64_t target = instruction.branch_target(std::uint64_t{site.extent_rva} + offset);
            if (target > begin && target < end) {
                return true;
            }
        }
        offset += instruction.length;
    }
    return false;
}

class Pass {
public:
    Pass(std::uint8_t* base, std::uint32_t image_size, std::span<const ConsoleInstruction> found, hook::CodeZone& zone,
        ZoneUnwind& unwind, PassReport& report)
        : base_(base), image_size_(image_size), found_(found), zone_(zone), unwind_(unwind), report_(report)
    {
    }

    void nop(RewriteOutcome& outcome)
    {
        const ConsoleInstruction& site = outcome.instruction;
        std::uint8_t replacement[max_window];
        write_nop(replacement, site.length);
        if (!overwrite(site.rva, replacement, site.length)) {
            outcome.reason = "Windows no deja escribir en el código";
            return;
        }
        outcome.action = RewriteAction::nop;
        outcome.patched_bytes = site.length;
    }

    void detour(RewriteOutcome& outcome)
    {
        const ConsoleInstruction& site = outcome.instruction;
        const std::uint32_t extent_end = site.extent_rva + site.extent_size;

        // Lo que pisa el salto: la instrucción y, si mide menos que él, las siguientes.
        std::uint32_t window = site.length;
        while (window < jump_size) {
            const std::uint32_t next = site.rva + window;
            std::uint8_t length = 0;
            if (next >= extent_end || is_site(next) ||
                !movable_as_is(base_ + next, extent_end - next, length)) {
                outcome.reason = "no hay sitio para el salto: la instrucción siguiente no se puede mover";
                return;
            }
            window += length;
        }
        if (window > max_window || site.rva + window > extent_end) {
            outcome.reason = "no hay sitio para el salto dentro del tramo";
            return;
        }
        if (branch_lands_inside(base_, site, site.rva, site.rva + window)) {
            outcome.reason = "otro salto del mismo tramo entra en los bytes que pisaría el salto";
            return;
        }

        Emitter stub;
        Lowered lowered;
        if (site.op == ConsoleOp::clzero) {
            lowered = emit_clzero(stub);
        } else {
            ZydisDecodedInstruction decoded;
            if (!ZYAN_SUCCESS(ZydisDecoderDecodeInstruction(&decoder(), nullptr, base_ + site.rva, site.length, &decoded)) ||
                decoded.mnemonic != ZYDIS_MNEMONIC_INSERTQ || decoded.raw.modrm.mod != 3 || decoded.raw.imm[0].size != 8 ||
                decoded.raw.imm[1].size != 8) {
                outcome.reason = "forma de la instrucción sin sustituto";
                return;
            }
            const bool rex = (decoded.attributes & ZYDIS_ATTRIB_HAS_REX) != 0;
            const auto dst = static_cast<std::uint8_t>(decoded.raw.modrm.reg | (rex && decoded.raw.rex.R ? 8 : 0));
            const auto src = static_cast<std::uint8_t>(decoded.raw.modrm.rm | (rex && decoded.raw.rex.B ? 8 : 0));
            const auto length = static_cast<std::uint8_t>(decoded.raw.imm[0].value.u & 63);
            const auto index = static_cast<std::uint8_t>(decoded.raw.imm[1].value.u & 63);
            const std::uint64_t field = length == 0 ? ~std::uint64_t{0} : (std::uint64_t{1} << length) - 1;
            std::uint8_t* mask = zone_.allocate_data(16, 16);
            if (mask == nullptr) {
                outcome.reason = "la zona de código está llena";
                return;
            }
            const std::uint64_t placed = field << index;
            std::memcpy(mask, &placed, sizeof(placed));
            lowered = emit_insertq(stub, dst, src, index, mask);
        }
        stub.copy(base_ + site.rva + site.length, window - site.length);
        // Con prefijo: un salto a secas en ese punto le parecería a Windows el final de
        // la función, y desharía la pila como si ya estuviera vacía.
        stub.bytes({0x3E, 0xE9});
        stub.rel32(base_ + site.rva + window);

        std::uint8_t* code = zone_.allocate_code(stub.size(), 16);
        if (code == nullptr || !stub.place(code)) {
            outcome.reason = "la zona de código está llena o queda demasiado lejos";
            return;
        }
        if (!describe_stack(site, code, stub.size(), lowered)) {
            outcome.reason = "la descripción de pila de la función no se sabe copiar";
            return;
        }

        std::uint8_t replacement[max_window];
        std::memset(replacement, 0xCC, sizeof(replacement));
        replacement[0] = 0xE9;
        const auto delta = static_cast<std::int32_t>(code - (base_ + site.rva + jump_size));
        std::memcpy(replacement + 1, &delta, sizeof(delta));
        if (!overwrite(site.rva, replacement, window)) {
            outcome.reason = "Windows no deja escribir en el código";
            return;
        }
        outcome.action = RewriteAction::detour;
        outcome.patched_bytes = static_cast<std::uint8_t>(window);
    }

private:
    bool is_site(std::uint32_t rva) const
    {
        return std::any_of(found_.begin(), found_.end(), [&](const ConsoleInstruction& other) { return other.rva == rva; });
    }

    // El código de sustitución se ejecuta en mitad de la función: si Windows tiene que
    // recorrer la pila mientras un hilo está ahí, necesita saber cómo es el marco.
    bool describe_stack(const ConsoleInstruction& site, const std::uint8_t* code, std::size_t size, const Lowered& lowered)
    {
        DWORD64 found_base = 0;
        const PRUNTIME_FUNCTION entry =
            RtlLookupFunctionEntry(reinterpret_cast<DWORD64>(base_) + site.rva, &found_base, nullptr);
        if (entry == nullptr || found_base != reinterpret_cast<DWORD64>(base_)) {
            // Función hoja: solo hace falta describir el tramo con la pila bajada.
            const std::uint8_t* info = unwind_.store_info(unwind_info_for_alloc(lowered.stack_bytes));
            unwind_.add(code + lowered.begin, lowered.end - lowered.begin, info);
            return info != nullptr;
        }
        if ((entry->UnwindData & 1) != 0) {
            return false; // la entrada remite a otra entrada: no se sigue
        }
        const std::uint8_t* function_info = base_ + entry->UnwindData;
        std::vector<std::uint8_t> body;
        std::vector<std::uint8_t> body_lowered;
        if (!unwind_info_as_body(base_, function_info, 0, body) ||
            !unwind_info_as_body(base_, function_info, lowered.stack_bytes, body_lowered)) {
            return false;
        }
        const std::uint8_t* plain = unwind_.store_info(body);
        const std::uint8_t* low = unwind_.store_info(body_lowered);
        if (plain == nullptr || low == nullptr) {
            return false;
        }
        unwind_.add(code, lowered.begin, plain);
        unwind_.add(code + lowered.begin, lowered.end - lowered.begin, low);
        unwind_.add(code + lowered.end, size - lowered.end, plain);
        return true;
    }

    bool overwrite(std::uint32_t rva, const std::uint8_t* replacement, std::size_t length)
    {
        if (rva > image_size_ || length > image_size_ - rva) {
            return false;
        }
        std::uint8_t* at = base_ + rva;
        DWORD previous = 0;
        if (!VirtualProtect(at, length, PAGE_EXECUTE_READWRITE, &previous)) {
            return false;
        }
        RewrittenBytes saved;
        saved.rva = rva;
        saved.length = static_cast<std::uint8_t>(length);
        std::memcpy(saved.original, at, length);
        std::memcpy(at, replacement, length);
        DWORD ignored = 0;
        VirtualProtect(at, length, previous, &ignored);
        FlushInstructionCache(GetCurrentProcess(), at, length);
        report_.rewritten.push_back(saved);
        return true;
    }

    std::uint8_t* base_;
    std::uint32_t image_size_;
    std::span<const ConsoleInstruction> found_;
    hook::CodeZone& zone_;
    ZoneUnwind& unwind_;
    PassReport& report_;
};

} // namespace

bool apply_instruction_pass(std::uint8_t* base, std::uint32_t image_size, std::span<const ConsoleInstruction> found,
    const HostFeatures& host, hook::CodeZone& zone, ZoneUnwind& unwind, PassReport& report, std::string& error)
{
    report = PassReport{};
    if (zone.sealed()) {
        error = "la zona de código ya está sellada";
        return false;
    }
    Pass pass(base, image_size, found, zone, unwind, report);
    for (const ConsoleInstruction& site : found) {
        RewriteOutcome outcome;
        outcome.instruction = site;
        if (host.has(site.feature)) {
            outcome.action = RewriteAction::native;
        } else if (!site.trusted) {
            outcome.reason = "está en un tramo que no se decodifica entero: puede no ser código";
        } else if (site.rva > image_size || site.length > image_size - site.rva) {
            outcome.reason = "cae fuera de la imagen";
        } else {
            switch (site.op) {
            case ConsoleOp::clwb:
            case ConsoleOp::monitorx:
            case ConsoleOp::mwaitx:
                pass.nop(outcome);
                break;
            case ConsoleOp::clzero:
                pass.detour(outcome);
                break;
            case ConsoleOp::other:
                if (site.feature == CpuFeature::sse4a) {
                    pass.detour(outcome);
                } else {
                    outcome.reason = "no hay sustituto para este juego de instrucciones";
                }
                break;
            }
        }
        switch (outcome.action) {
        case RewriteAction::native:
            ++report.native;
            break;
        case RewriteAction::nop:
            ++report.nops;
            break;
        case RewriteAction::detour:
            ++report.detours;
            break;
        case RewriteAction::left:
            ++report.left;
            break;
        }
        report.outcomes.push_back(std::move(outcome));
    }
    std::sort(report.rewritten.begin(), report.rewritten.end(),
        [](const RewrittenBytes& a, const RewrittenBytes& b) { return a.rva < b.rva; });
    return true;
}

} // namespace lt::loader
