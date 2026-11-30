#include "lt/hook/patch_plan.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "lt/hook/code_zone.h"
#include "lt/hook/decode.h"

namespace lt::hook {

namespace {

// Tope de lectura para una función de tamaño desconocido. Las que no figuran en la
// tabla de funciones son hojas: pequeñas por naturaleza.
constexpr std::size_t unknown_size_limit = 4096;

constexpr std::size_t jump_back_size = 6; // prefijo + salto de 4 bytes
constexpr std::size_t push_slot_size = 6; // push qword ptr [rip+casilla]

std::string offset_text(std::size_t offset)
{
    char buffer[24];
    std::snprintf(buffer, sizeof(buffer), "+0x%zx", offset);
    return buffer;
}

void write_rel32(std::uint8_t* field, std::uint64_t next_instruction, std::uint64_t target)
{
    const auto delta = static_cast<std::int32_t>(static_cast<std::int64_t>(target - next_instruction));
    std::memcpy(field, &delta, sizeof(delta));
}

} // namespace

const char* reject_text(PatchReject reject)
{
    switch (reject) {
    case PatchReject::none:
        return "sin rechazo";
    case PatchReject::too_short:
        return "la función es demasiado corta";
    case PatchReject::undecodable:
        return "el inicio no se puede leer como instrucciones";
    case PatchReject::incoming_branch:
        return "hay un salto hacia los bytes que se moverían";
    case PatchReject::unsupported_relative:
        return "instrucción relativa que no se sabe recolocar";
    case PatchReject::loops_to_start:
        return "una instrucción de la función salta a su propio inicio";
    case PatchReject::early_call:
        return "hay una llamada entre los bytes que se moverían y no es la última instrucción";
    case PatchReject::out_of_range:
        break;
    }
    return "un destino queda fuera de alcance";
}

bool plan_patch(const std::uint8_t* function, std::size_t known_size, std::size_t readable, PatchPlan& plan,
    PatchReject& reject, std::string& detail)
{
    plan = PatchPlan{};
    reject = PatchReject::none;
    detail.clear();
    const auto address = reinterpret_cast<std::uint64_t>(function);

    const std::size_t limit = std::min(readable, known_size != 0 ? known_size : unknown_size_limit);
    if (limit < patch_size) {
        reject = PatchReject::too_short;
        detail = "mide " + std::to_string(limit) + " bytes y el salto necesita " + std::to_string(patch_size);
        return false;
    }

    // Instrucciones que ocupan los primeros bytes: las que hay que mover.
    std::size_t offset = 0;
    bool resized = false;
    while (offset < patch_size) {
        if (plan.ends_flow) {
            // El flujo ya acabó (ret o salto) y faltan bytes: lo que sigue es relleno u
            // otra función, y no es de esta.
            reject = PatchReject::too_short;
            detail = "acaba en " + offset_text(offset) + ", antes de dejar sitio para el salto";
            return false;
        }
        Instruction instruction;
        if (offset >= limit || !decode(function + offset, limit - offset, instruction)) {
            reject = offset >= limit ? PatchReject::too_short : PatchReject::undecodable;
            detail = "en " + offset_text(offset);
            return false;
        }
        if (instruction.unsupported_relative) {
            reject = PatchReject::unsupported_relative;
            detail = "en " + offset_text(offset);
            return false;
        }

        MovedInstruction moved;
        moved.source_offset = static_cast<std::uint8_t>(offset);
        moved.length = instruction.length;
        moved.new_length = instruction.length;
        if (instruction.flow == Instruction::Flow::call && instruction.indirect) {
            if (instruction.uses_stack_pointer) {
                reject = PatchReject::unsupported_relative;
                detail = "llamada a través de rsp en " + offset_text(offset);
                return false;
            }
            // El salto que sustituye a la llamada lleva el prefijo de 64 bits: con él
            // el desenrollado de pila de Windows lo toma por un salto de salida y busca
            // la dirección de retorno en la cima de la pila, que es donde está la que
            // se acaba de apilar. Solo se sabe poner si la instrucción empieza por su
            // código o por un prefijo de registros extendidos.
            const std::uint8_t first = function[offset];
            const bool bare = first == 0xFF && instruction.modrm_offset == 1;
            const bool extended = (first & 0xF0) == 0x40 && instruction.modrm_offset == 2
                && function[offset + 1] == 0xFF;
            if (!bare && !extended) {
                reject = PatchReject::unsupported_relative;
                detail = "llamada indirecta con prefijos en " + offset_text(offset);
                return false;
            }
            moved.kind = MovedInstruction::Kind::call_indirect;
            moved.new_length = static_cast<std::uint8_t>(push_slot_size + instruction.length + (bare ? 1 : 0));
            moved.modrm_offset = instruction.modrm_offset;
            if (instruction.has_rip_displacement) {
                moved.rip_relative = true;
                moved.target = instruction.rip_target(address + offset);
                moved.field_offset = instruction.displacement_offset;
            }
        } else if (instruction.has_relative_immediate) {
            moved.target = instruction.branch_target(address + offset);
            moved.field_offset = instruction.immediate_offset;
            if (instruction.flow == Instruction::Flow::call && instruction.immediate_size == 4) {
                moved.kind = MovedInstruction::Kind::call_direct;
                moved.new_length = static_cast<std::uint8_t>(push_slot_size + 5);
            } else if (instruction.flow == Instruction::Flow::jump) {
                moved.kind = MovedInstruction::Kind::widen_jump;
                moved.new_length = static_cast<std::uint8_t>(jump_back_size);
            } else if (instruction.immediate_size == 4) {
                moved.kind = MovedInstruction::Kind::rel32;
            } else if (instruction.flow == Instruction::Flow::cond_jump) {
                moved.kind = MovedInstruction::Kind::widen_cond;
                moved.new_length = 6;
            } else {
                reject = PatchReject::unsupported_relative;
                detail = "en " + offset_text(offset);
                return false;
            }
        } else if (instruction.has_rip_displacement) {
            moved.kind = MovedInstruction::Kind::rip_operand;
            moved.target = instruction.rip_target(address + offset);
            moved.field_offset = instruction.displacement_offset;
        }
        if (moved.new_length != moved.length && !resized) {
            resized = true;
            plan.first_resized_offset = offset;
        }
        plan.trampoline_bytes += moved.new_length;
        plan.moved.push_back(moved);

        plan.ends_flow = instruction.flow == Instruction::Flow::ret || instruction.flow == Instruction::Flow::jump
            || instruction.flow == Instruction::Flow::trap;
        offset += instruction.length;
    }
    plan.moved_bytes = offset;
    if (!resized) {
        plan.first_resized_offset = plan.moved_bytes;
    }
    // Una llamada solo se puede mover si es la última: quien es llamado vuelve a la
    // función, y lo que hubiera detrás de la llamada en el trampolín no se ejecutaría.
    for (std::size_t index = 0; index < plan.moved.size(); ++index) {
        const MovedInstruction& moved = plan.moved[index];
        const bool is_call = moved.kind == MovedInstruction::Kind::call_direct
            || moved.kind == MovedInstruction::Kind::call_indirect;
        if (!is_call) {
            continue;
        }
        if (index + 1 != plan.moved.size()) {
            reject = PatchReject::early_call;
            detail = "en " + offset_text(moved.source_offset);
            return false;
        }
        plan.call_returns_to_function = true;
    }
    if (!plan.ends_flow && !plan.call_returns_to_function) {
        plan.trampoline_bytes += jump_back_size;
    }

    // Un salto de una instrucción movida a otro byte movido tendría que apuntar dentro
    // del trampolín. Y un salto al inicio exacto de la función pasaría por el gancho en
    // cada vuelta, como si la función se llamara a sí misma: la sustitución vería
    // llamadas que nadie hizo. Son muy pocas funciones y se rechazan.
    const std::uint64_t moved_begin = address;
    const std::uint64_t moved_end = address + plan.moved_bytes;
    // Destino más lejano, dentro de la función, de los saltos vistos hasta ahora. Cero
    // mientras no haya ninguno. Con tamaño desconocido es lo que dice hasta dónde hay que
    // seguir leyendo aunque el flujo se haya cortado: allí sigue habiendo código vivo.
    std::uint64_t furthest_target = 0;
    for (const MovedInstruction& moved : plan.moved) {
        const bool is_jump = moved.kind == MovedInstruction::Kind::rel32
            || moved.kind == MovedInstruction::Kind::widen_jump || moved.kind == MovedInstruction::Kind::widen_cond;
        const bool is_branch = is_jump || moved.kind == MovedInstruction::Kind::call_direct;
        if (is_branch && moved.target > moved_begin && moved.target < moved_end) {
            reject = PatchReject::incoming_branch;
            detail = "la instrucción de " + offset_text(moved.source_offset) + " salta a "
                + offset_text(static_cast<std::size_t>(moved.target - moved_begin));
            return false;
        }
        if (is_jump && moved.target == moved_begin) {
            reject = PatchReject::loops_to_start;
            detail = "desde " + offset_text(moved.source_offset);
            return false;
        }
        if (is_jump && moved.target >= moved_end && moved.target < address + limit) {
            furthest_target = std::max(furthest_target, moved.target);
        }
    }

    // Resto del cuerpo: cualquier salto directo a los bytes movidos aterrizaría en mitad
    // del salto del gancho, o en el gancho mismo.
    bool flow_open = !plan.ends_flow;
    plan.body_scanned = true;
    while (true) {
        if (known_size != 0) {
            if (offset >= limit) {
                break;
            }
        } else if (!flow_open && furthest_target < address + offset) {
            // Tamaño desconocido: la función acaba donde el flujo se corta y ningún
            // salto visto apunta aquí ni más allá.
            break;
        }
        Instruction instruction;
        if (offset >= limit || !decode(function + offset, limit - offset, instruction)) {
            // Datos entre el código, o el tope: hasta aquí llega la lectura.
            plan.body_scanned = false;
            break;
        }
        const bool direct_branch = instruction.has_relative_immediate
            && (instruction.flow == Instruction::Flow::jump || instruction.flow == Instruction::Flow::cond_jump);
        if (direct_branch) {
            const std::uint64_t target = instruction.branch_target(address + offset);
            if (target > moved_begin && target < moved_end) {
                reject = PatchReject::incoming_branch;
                detail = "la instrucción de " + offset_text(offset) + " salta a "
                    + offset_text(static_cast<std::size_t>(target - moved_begin));
                return false;
            }
            if (target == moved_begin) {
                reject = PatchReject::loops_to_start;
                detail = "desde " + offset_text(offset);
                return false;
            }
            if (target > furthest_target && target < address + limit) {
                furthest_target = target;
            }
        }
        offset += instruction.length;
        flow_open = !(instruction.flow == Instruction::Flow::ret || instruction.flow == Instruction::Flow::jump
            || instruction.flow == Instruction::Flow::trap);
    }
    plan.body_bytes = offset;
    return true;
}

bool emit_trampoline(const std::uint8_t* function, std::uint64_t function_address, const PatchPlan& plan,
    std::uint8_t* out, std::uint64_t address, std::uint64_t return_slot, std::string& detail)
{
    std::size_t at = 0;
    for (const MovedInstruction& moved : plan.moved) {
        const std::uint8_t* source = function + moved.source_offset;
        std::uint8_t* destination = out + at;
        const std::uint64_t next = address + at + moved.new_length;
        const bool is_call = moved.kind == MovedInstruction::Kind::call_direct
            || moved.kind == MovedInstruction::Kind::call_indirect;
        if (is_call) {
            // push qword ptr [rip+casilla]: la dirección de retorno que habría dejado la
            // llamada si siguiera en su sitio.
            const std::uint64_t after_push = address + at + push_slot_size;
            if (return_slot == 0 || !fits_rel32(after_push, return_slot)) {
                detail = "la casilla de la dirección de retorno no está al alcance del trampolín";
                return false;
            }
            destination[0] = 0xFF;
            destination[1] = 0x35;
            write_rel32(destination + 2, after_push, return_slot);
            destination += push_slot_size;
        }
        const bool needs_reach = moved.kind != MovedInstruction::Kind::copy
            && (moved.kind != MovedInstruction::Kind::call_indirect || moved.rip_relative);
        if (needs_reach && !fits_rel32(next, moved.target)) {
            detail = "la instrucción de " + offset_text(moved.source_offset) + " no alcanza su destino desde el trampolín";
            return false;
        }
        switch (moved.kind) {
        case MovedInstruction::Kind::copy:
            std::memcpy(destination, source, moved.length);
            break;
        case MovedInstruction::Kind::rip_operand:
        case MovedInstruction::Kind::rel32:
            std::memcpy(destination, source, moved.length);
            write_rel32(destination + moved.field_offset, next, moved.target);
            break;
        case MovedInstruction::Kind::widen_jump:
            // Con el mismo prefijo que el salto de vuelta, y por lo mismo: las
            // instrucciones anteriores pueden haber reservado pila.
            destination[0] = 0x3E;
            destination[1] = 0xE9;
            write_rel32(destination + 2, next, moved.target);
            break;
        case MovedInstruction::Kind::call_direct:
            // Sin prefijo, a propósito: aquí el desenrollado tiene que tomarlo por un
            // salto de salida y leer la dirección de retorno recién apilada.
            destination[0] = 0xE9;
            write_rel32(destination + 1, next, moved.target);
            break;
        case MovedInstruction::Kind::call_indirect: {
            // FF /2 (llamar) pasa a FF /4 (saltar): mismo operando, otro verbo. Y con el
            // prefijo de 64 bits, que es la forma que el desenrollado reconoce.
            std::size_t shift = 0;
            if (source[0] == 0xFF) {
                destination[0] = 0x48;
                shift = 1;
            }
            std::memcpy(destination + shift, source, moved.length);
            if (shift == 0) {
                destination[0] = static_cast<std::uint8_t>(destination[0] | 0x08);
            }
            std::uint8_t& modrm = destination[shift + moved.modrm_offset];
            modrm = static_cast<std::uint8_t>((modrm & ~0x38) | 0x20);
            if (moved.rip_relative) {
                write_rel32(destination + shift + moved.field_offset, next, moved.target);
            }
            break;
        }
        case MovedInstruction::Kind::widen_cond:
            // 7x cc  ->  0F 8x cc: la condición son los cuatro bits bajos del código.
            destination[0] = 0x0F;
            destination[1] = static_cast<std::uint8_t>(0x80 | (source[moved.field_offset - 1] & 0x0F));
            write_rel32(destination + 2, next, moved.target);
            break;
        }
        at += moved.new_length;
    }

    if (!plan.ends_flow && !plan.call_returns_to_function) {
        const std::uint64_t back = function_address + plan.moved_bytes;
        const std::uint64_t next = address + at + jump_back_size;
        if (!fits_rel32(next, back)) {
            detail = "el trampolín no alcanza la función para saltar de vuelta";
            return false;
        }
        // El prefijo no cambia lo que hace el salto. Está para el desenrollado de pila
        // de Windows, que toma un salto relativo "desnudo" hacia fuera de la función por
        // el final de la función, con la pila ya recogida. Aquí la pila no está
        // recogida: las instrucciones movidas pueden haberla reservado.
        out[at] = 0x3E;
        out[at + 1] = 0xE9;
        write_rel32(out + at + 2, next, back);
        at += jump_back_size;
    }
    return at == plan.trampoline_bytes;
}

} // namespace lt::hook
