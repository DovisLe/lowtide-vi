#include "lt/loader/instruction_scan.h"

#include <algorithm>
#include <chrono>

#include <intrin.h>

#include <Zydis/Zydis.h>

namespace lt::loader {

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

bool classify(const ZydisDecodedInstruction& decoded, CpuFeature& feature, ConsoleOp& op)
{
    op = ConsoleOp::other;
    switch (decoded.meta.isa_ext) {
    case ZYDIS_ISA_EXT_CLWB:
        feature = CpuFeature::clwb;
        op = ConsoleOp::clwb;
        return true;
    case ZYDIS_ISA_EXT_CLZERO:
        feature = CpuFeature::clzero;
        op = ConsoleOp::clzero;
        return true;
    case ZYDIS_ISA_EXT_MONITORX:
        feature = CpuFeature::monitorx;
        op = decoded.mnemonic == ZYDIS_MNEMONIC_MONITORX ? ConsoleOp::monitorx : ConsoleOp::mwaitx;
        return true;
    case ZYDIS_ISA_EXT_SSE4A:
        feature = CpuFeature::sse4a;
        return true;
    case ZYDIS_ISA_EXT_SHA:
        feature = CpuFeature::sha;
        return true;
    case ZYDIS_ISA_EXT_RDPRU:
        feature = CpuFeature::rdpru;
        return true;
    case ZYDIS_ISA_EXT_MCOMMIT:
        feature = CpuFeature::mcommit;
        return true;
    case ZYDIS_ISA_EXT_RDPID:
        feature = CpuFeature::rdpid;
        return true;
    default:
        return false;
    }
}

bool is_padding(std::uint8_t byte)
{
    return byte == 0xCC || byte == 0x00;
}

bool ends_flow(const ZydisDecodedInstruction& decoded)
{
    switch (decoded.meta.category) {
    case ZYDIS_CATEGORY_RET:
    case ZYDIS_CATEGORY_SYSRET:
    case ZYDIS_CATEGORY_UNCOND_BR:
    case ZYDIS_CATEGORY_INTERRUPT:
        return true;
    default:
        return false;
    }
}

class Scanner {
public:
    Scanner(std::vector<ConsoleInstruction>& found, ScanStats& stats) : found_(found), stats_(stats) {}

    // Una función de la tabla: se conoce su principio y su final.
    void function(const std::uint8_t* bytes, std::uint32_t rva, std::uint32_t size)
    {
        const std::size_t first = found_.size();
        bool clean = true;
        std::uint32_t offset = 0;
        while (offset < size) {
            ZydisDecodedInstruction decoded;
            if (!ZYAN_SUCCESS(ZydisDecoderDecodeInstruction(&decoder(), nullptr, bytes + offset, size - offset, &decoded))) {
                clean = false;
                ++offset;
                continue;
            }
            ++stats_.instructions;
            record(decoded, rva + offset, rva);
            offset += decoded.length;
        }
        for (std::size_t index = first; index < found_.size(); ++index) {
            found_[index].trusted = clean;
            found_[index].extent_rva = rva;
            found_[index].extent_size = size;
        }
        ++stats_.functions;
        stats_.functions_unclean += clean ? 0 : 1;
        stats_.function_bytes += size;
    }

    // Código entre funciones de la tabla: funciones hoja, relleno y a veces datos. Se
    // parte en tramos separados por relleno, y cada tramo se juzga por separado.
    void gap(const std::uint8_t* bytes, std::uint32_t rva, std::uint32_t size)
    {
        stats_.gap_bytes += size;
        std::uint32_t offset = 0;
        while (offset < size) {
            if (is_padding(bytes[offset])) {
                ++offset;
                continue;
            }
            const std::size_t first = found_.size();
            const std::uint32_t run_begin = offset;
            bool clean = true;
            bool closed = false; // la última instrucción corta el flujo
            while (offset < size && !(closed && is_padding(bytes[offset]))) {
                ZydisDecodedInstruction decoded;
                if (!ZYAN_SUCCESS(
                        ZydisDecoderDecodeInstruction(&decoder(), nullptr, bytes + offset, size - offset, &decoded))) {
                    clean = false;
                    closed = false;
                    ++offset;
                    continue;
                }
                ++stats_.instructions;
                record(decoded, rva + offset, 0);
                closed = ends_flow(decoded);
                offset += decoded.length;
            }
            // Un tramo de código de verdad acaba en una instrucción que corta el flujo.
            for (std::size_t index = first; index < found_.size(); ++index) {
                found_[index].trusted = clean && closed;
                found_[index].extent_rva = rva + run_begin;
                found_[index].extent_size = offset - run_begin;
            }
        }
    }

private:
    void record(const ZydisDecodedInstruction& decoded, std::uint32_t rva, std::uint32_t function_rva)
    {
        CpuFeature feature = CpuFeature::count;
        ConsoleOp op = ConsoleOp::other;
        if (!classify(decoded, feature, op)) {
            return;
        }
        ConsoleInstruction instruction;
        instruction.rva = rva;
        instruction.length = decoded.length;
        instruction.feature = feature;
        instruction.op = op;
        instruction.function_rva = function_rva;
        found_.push_back(instruction);
    }

    std::vector<ConsoleInstruction>& found_;
    ScanStats& stats_;
};

} // namespace

const char* feature_name(CpuFeature feature)
{
    switch (feature) {
    case CpuFeature::clwb:
        return "clwb";
    case CpuFeature::clzero:
        return "clzero";
    case CpuFeature::monitorx:
        return "monitorx";
    case CpuFeature::sse4a:
        return "sse4a";
    case CpuFeature::sha:
        return "sha";
    case CpuFeature::rdpru:
        return "rdpru";
    case CpuFeature::mcommit:
        return "mcommit";
    case CpuFeature::rdpid:
        return "rdpid";
    case CpuFeature::count:
        break;
    }
    return "?";
}

const char* op_name(ConsoleOp op)
{
    switch (op) {
    case ConsoleOp::clwb:
        return "clwb";
    case ConsoleOp::clzero:
        return "clzero";
    case ConsoleOp::monitorx:
        return "monitorx";
    case ConsoleOp::mwaitx:
        return "mwaitx";
    case ConsoleOp::other:
        break;
    }
    return "otra";
}

HostFeatures HostFeatures::none()
{
    return HostFeatures{};
}

HostFeatures HostFeatures::detect()
{
    HostFeatures features;
    const auto set = [&](CpuFeature feature, bool value) { features.present[static_cast<std::size_t>(feature)] = value; };
    int regs[4] = {};
    __cpuid(regs, 0);
    const int max_basic = regs[0];
    __cpuid(regs, static_cast<int>(0x80000000u));
    const unsigned max_extended = static_cast<unsigned>(regs[0]);

    if (max_basic >= 7) {
        __cpuidex(regs, 7, 0);
        set(CpuFeature::clwb, (regs[1] >> 24 & 1) != 0);
        set(CpuFeature::sha, (regs[1] >> 29 & 1) != 0);
        set(CpuFeature::rdpid, (regs[2] >> 22 & 1) != 0);
    }
    if (max_extended >= 0x80000001u) {
        __cpuid(regs, static_cast<int>(0x80000001u));
        set(CpuFeature::sse4a, (regs[2] >> 6 & 1) != 0);
        set(CpuFeature::monitorx, (regs[2] >> 29 & 1) != 0);
    }
    if (max_extended >= 0x80000008u) {
        __cpuid(regs, static_cast<int>(0x80000008u));
        set(CpuFeature::clzero, (regs[1] >> 0 & 1) != 0);
        set(CpuFeature::rdpru, (regs[1] >> 4 & 1) != 0);
        set(CpuFeature::mcommit, (regs[1] >> 8 & 1) != 0);
    }
    return features;
}

void scan_console_instructions(std::span<const CodeRange> code, std::span<const FunctionRange> functions,
    std::vector<ConsoleInstruction>& found, ScanStats& stats)
{
    const auto started = std::chrono::steady_clock::now();
    found.clear();
    stats = ScanStats{};
    Scanner scanner(found, stats);

    for (const CodeRange& range : code) {
        const std::uint32_t range_end = range.rva + static_cast<std::uint32_t>(range.bytes.size());
        auto next = std::lower_bound(functions.begin(), functions.end(), range.rva,
            [](const FunctionRange& function, std::uint32_t rva) { return function.rva < rva; });
        std::uint32_t cursor = range.rva;
        for (; next != functions.end() && next->rva < range_end; ++next) {
            if (next->size == 0 || next->rva < cursor || next->size > range_end - next->rva) {
                continue; // solapada, vacía o fuera del rango: la cubre el recorrido de huecos
            }
            if (next->rva > cursor) {
                scanner.gap(range.bytes.data() + (cursor - range.rva), cursor, next->rva - cursor);
            }
            scanner.function(range.bytes.data() + (next->rva - range.rva), next->rva, next->size);
            cursor = next->rva + next->size;
        }
        if (cursor < range_end) {
            scanner.gap(range.bytes.data() + (cursor - range.rva), cursor, range_end - cursor);
        }
    }
    std::sort(found.begin(), found.end(),
        [](const ConsoleInstruction& a, const ConsoleInstruction& b) { return a.rva < b.rva; });
    stats.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
}

} // namespace lt::loader
