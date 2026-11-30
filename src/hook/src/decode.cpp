#include "lt/hook/decode.h"

#include <Zydis/Zydis.h>

namespace lt::hook {

namespace {

const ZydisDecoder& decoder()
{
    static const ZydisDecoder instance = [] {
        ZydisDecoder created;
        ZydisDecoderInit(&created, ZYDIS_MACHINE_MODE_LONG_64, ZYDIS_STACK_WIDTH_64);
        return created;
    }();
    return instance;
}

} // namespace

bool decode(const std::uint8_t* code, std::size_t available, Instruction& out)
{
    out = Instruction{};
    ZydisDecodedInstruction decoded;
    if (!ZYAN_SUCCESS(ZydisDecoderDecodeInstruction(&decoder(), nullptr, code, available, &decoded))) {
        return false;
    }
    out.length = decoded.length;

    switch (decoded.meta.category) {
    case ZYDIS_CATEGORY_RET:
    case ZYDIS_CATEGORY_SYSRET:
        out.flow = Instruction::Flow::ret;
        break;
    case ZYDIS_CATEGORY_UNCOND_BR:
        out.flow = Instruction::Flow::jump;
        break;
    case ZYDIS_CATEGORY_COND_BR:
        out.flow = Instruction::Flow::cond_jump;
        break;
    case ZYDIS_CATEGORY_CALL:
        out.flow = Instruction::Flow::call;
        break;
    case ZYDIS_CATEGORY_INTERRUPT:
        out.flow = Instruction::Flow::trap;
        break;
    default:
        break;
    }

    for (const auto& immediate : decoded.raw.imm) {
        if (immediate.is_relative && immediate.size != 0) {
            out.has_relative_immediate = true;
            out.immediate_offset = immediate.offset;
            out.immediate_size = static_cast<std::uint8_t>(immediate.size / 8);
            out.immediate_value = immediate.value.s;
        }
    }

    const bool has_modrm = (decoded.attributes & ZYDIS_ATTRIB_HAS_MODRM) != 0;
    if (has_modrm && decoded.raw.modrm.mod == 0 && decoded.raw.modrm.rm == 5) {
        // Con el prefijo de tamaño de dirección el operando sería relativo a eip: no se
        // usa en código de 64 bits y recolocarlo bien exigiría otra aritmética.
        if (decoded.address_width != 64 || decoded.raw.disp.size != 32) {
            out.unsupported_relative = true;
        } else {
            out.has_rip_displacement = true;
            out.displacement_offset = decoded.raw.disp.offset;
            out.displacement_value = static_cast<std::int32_t>(decoded.raw.disp.value);
        }
    }

    const bool direct_branch = out.has_relative_immediate
        && (out.flow == Instruction::Flow::jump || out.flow == Instruction::Flow::cond_jump
            || out.flow == Instruction::Flow::call);
    if (out.has_relative_immediate && !direct_branch) {
        // xbegin y similares: relativos, pero no son saltos que se sepan recolocar.
        out.unsupported_relative = true;
    }
    if (out.flow != Instruction::Flow::none && out.flow != Instruction::Flow::ret
        && out.flow != Instruction::Flow::trap && !out.has_relative_immediate) {
        out.indirect = true;
    }

    if (out.flow == Instruction::Flow::call && out.indirect) {
        ZydisDecodedInstruction full;
        ZydisDecodedOperand operands[ZYDIS_MAX_OPERAND_COUNT];
        if (!has_modrm || decoded.raw.modrm.reg != 2
            || !ZYAN_SUCCESS(ZydisDecoderDecodeFull(&decoder(), code, available, &full, operands))
            || full.operand_count_visible < 1) {
            // Llamada lejana u otra forma rara: no se sabe convertir en salto.
            out.unsupported_relative = true;
        } else {
            out.modrm_offset = decoded.raw.modrm.offset;
            const ZydisDecodedOperand& operand = operands[0];
            if (operand.type == ZYDIS_OPERAND_TYPE_REGISTER) {
                out.uses_stack_pointer = operand.reg.value == ZYDIS_REGISTER_RSP;
            } else if (operand.type == ZYDIS_OPERAND_TYPE_MEMORY) {
                out.uses_stack_pointer = operand.mem.base == ZYDIS_REGISTER_RSP
                    || operand.mem.index == ZYDIS_REGISTER_RSP;
            } else {
                out.unsupported_relative = true;
            }
        }
    }

    switch (decoded.mnemonic) {
    case ZYDIS_MNEMONIC_LOOP:
    case ZYDIS_MNEMONIC_LOOPE:
    case ZYDIS_MNEMONIC_LOOPNE:
    case ZYDIS_MNEMONIC_JCXZ:
    case ZYDIS_MNEMONIC_JECXZ:
    case ZYDIS_MNEMONIC_JRCXZ:
    case ZYDIS_MNEMONIC_JKZD:
    case ZYDIS_MNEMONIC_JKNZD:
        // Solo existen con desplazamiento de un byte: no hay forma larga a la que pasar.
        out.unsupported_relative = true;
        break;
    default:
        break;
    }
    if (out.has_relative_immediate && out.immediate_size != 1 && out.immediate_size != 4) {
        out.unsupported_relative = true;
    }
    return true;
}

} // namespace lt::hook
