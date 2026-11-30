#include "lt/hook/hook_manager.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <new>

#include <windows.h>

#include "lt/core/telemetry.h"
#include "lt/hook/decode.h"
#include "lt/titledb/symbolize.h"

namespace lt::hook {

// ---------------------------------------------------------------------------------
// Sonda
// ---------------------------------------------------------------------------------

struct Hook::Probe {
    static constexpr std::size_t slot_count = 64;

    struct Slot {
        std::atomic<std::uint64_t> address{0};
        std::atomic<std::uint64_t> calls{0};
    };

    std::atomic<std::uint64_t> calls{0};
    std::atomic<std::uint64_t> dropped{0};
    Slot table[slot_count];
    Counter counter;

    // Se ejecuta en el hilo que llama a la función sondeada, antes de la función. No
    // toma cerrojos ni reserva memoria.
    void record(std::uint64_t caller) noexcept
    {
        calls.fetch_add(1, std::memory_order_relaxed);
        counter.increment();
        const std::size_t first = static_cast<std::size_t>((caller * 0x9E3779B97F4A7C15ull) >> 58);
        for (std::size_t step = 0; step < slot_count; ++step) {
            Slot& slot = table[(first + step) % slot_count];
            std::uint64_t seen = slot.address.load(std::memory_order_relaxed);
            if (seen == 0 && slot.address.compare_exchange_strong(seen, caller, std::memory_order_relaxed)) {
                seen = caller;
            }
            if (seen == caller) {
                slot.calls.fetch_add(1, std::memory_order_relaxed);
                return;
            }
        }
        dropped.fetch_add(1, std::memory_order_relaxed);
    }
};

namespace {

void probe_enter(Hook::Probe* probe, std::uint64_t caller) noexcept
{
    probe->record(caller);
}

// Código de la sonda. Guarda todo lo que la función sondeada puede esperar intacto al
// entrar (registros de argumentos, enteros y de coma flotante, y los volátiles que
// algunas convenciones usan), avisa y sigue hacia la función original.
//
//   push rax, rcx, rdx, r8, r9, r10, r11
//   sub  rsp, 80h                  ; 20h de sombra + xmm0..xmm5
//   movups [rsp+20h..70h], xmm0..5
//   mov  rcx, [rip+contexto]
//   mov  rdx, [rsp+0B8h]           ; dirección de retorno de quien llamó
//   call [rip+manejador]
//   movups xmm0..5, [rsp+20h..70h]
//   add  rsp, 80h
//   pop  r11, r10, r9, r8, rdx, rcx, rax
//   jmp  [rip+trampolín]
constexpr std::uint8_t probe_prologue[] = {
    0x50, 0x51, 0x52, 0x41, 0x50, 0x41, 0x51, 0x41, 0x52, 0x41, 0x53, // lt-guard: allow código propio de la sonda
    0x48, 0x81, 0xEC, 0x80, 0x00, 0x00, 0x00,                         // lt-guard: allow código propio de la sonda
};
constexpr std::uint8_t probe_epilogue[] = {
    0x48, 0x81, 0xC4, 0x80, 0x00, 0x00, 0x00,                         // lt-guard: allow código propio de la sonda
    0x41, 0x5B, 0x41, 0x5A, 0x41, 0x59, 0x41, 0x58, 0x5A, 0x59, 0x58, // lt-guard: allow código propio de la sonda
};
constexpr std::size_t probe_xmm_count = 6;
constexpr std::size_t probe_thunk_size = sizeof(probe_prologue) + probe_xmm_count * 5 + 7 + 8 + 6
    + probe_xmm_count * 5 + sizeof(probe_epilogue) + 6;

// Desenrollado de la sonda: siete registros apilados (8 bytes cada uno) y una reserva
// de 80h, en el orden inverso al del prólogo, como pide el formato.
constexpr std::uint8_t probe_unwind_info[] = {
    0x01, 18, 9, 0x00,     // versión 1, prólogo de 18 bytes, 9 casillas
    18, 0x01, 0x10, 0x00,  // reserva grande: 10h * 8 bytes
    11, 0x02, 9, 0x02, 7, 0x02, 5, 0x02, 3, 0x02, 2, 0x02, 1, 0x02, // reservas de 8 bytes
    0x00, 0x00,            // relleno hasta un número par de casillas
};

std::size_t put_bytes(std::uint8_t* out, std::size_t at, const std::uint8_t* bytes, std::size_t count)
{
    std::memcpy(out + at, bytes, count);
    return at + count;
}

// Instrucción con operando relativo a rip que nombra `target`: los bytes de código y, a
// continuación, el desplazamiento de 4 bytes.
std::size_t put_rip_relative(std::uint8_t* out, std::size_t at, std::uint64_t address, const std::uint8_t* opcode,
    std::size_t opcode_size, std::uint64_t target)
{
    at = put_bytes(out, at, opcode, opcode_size);
    const auto delta = static_cast<std::int32_t>(static_cast<std::int64_t>(target - (address + at + 4)));
    std::memcpy(out + at, &delta, 4);
    return at + 4;
}

void emit_probe_thunk(std::uint8_t* out, std::uint64_t address, std::uint64_t context_slot, std::uint64_t handler_slot,
    std::uint64_t trampoline_slot)
{
    std::size_t at = put_bytes(out, 0, probe_prologue, sizeof(probe_prologue));
    for (std::size_t index = 0; index < probe_xmm_count; ++index) {
        const std::uint8_t save[] = {0x0F, 0x11, static_cast<std::uint8_t>(0x44 | (index << 3)), 0x24,
            static_cast<std::uint8_t>(0x20 + index * 0x10)};
        at = put_bytes(out, at, save, sizeof(save));
    }
    const std::uint8_t load_context[] = {0x48, 0x8B, 0x0D};
    at = put_rip_relative(out, at, address, load_context, sizeof(load_context), context_slot);
    const std::uint8_t load_caller[] = {0x48, 0x8B, 0x94, 0x24, 0xB8, 0x00, 0x00, 0x00};
    at = put_bytes(out, at, load_caller, sizeof(load_caller));
    const std::uint8_t call_handler[] = {0xFF, 0x15};
    at = put_rip_relative(out, at, address, call_handler, sizeof(call_handler), handler_slot);
    for (std::size_t index = 0; index < probe_xmm_count; ++index) {
        const std::uint8_t restore[] = {0x0F, 0x10, static_cast<std::uint8_t>(0x44 | (index << 3)), 0x24,
            static_cast<std::uint8_t>(0x20 + index * 0x10)};
        at = put_bytes(out, at, restore, sizeof(restore));
    }
    at = put_bytes(out, at, probe_epilogue, sizeof(probe_epilogue));
    const std::uint8_t jump_on[] = {0xFF, 0x25};
    put_rip_relative(out, at, address, jump_on, sizeof(jump_on), trampoline_slot);
}

std::string hex_text(std::uint64_t value)
{
    char buffer[24];
    std::snprintf(buffer, sizeof(buffer), "0x%llx", static_cast<unsigned long long>(value));
    return buffer;
}

bool is_executable(DWORD protect)
{
    if ((protect & PAGE_GUARD) != 0) {
        return false;
    }
    const DWORD access = protect & 0xFF;
    return access == PAGE_EXECUTE || access == PAGE_EXECUTE_READ || access == PAGE_EXECUTE_READWRITE
        || access == PAGE_EXECUTE_WRITECOPY;
}

// Copia la información de desenrollado de una función para que describa también su
// trampolín: mismos códigos de prólogo, sin manejador y sin encadenar. Vale porque el
// trampolín empieza con las mismas instrucciones, en los mismos desplazamientos.
bool copy_unwind_info(const std::uint8_t* info, std::vector<std::uint8_t>& out, std::uint8_t& prolog_size, bool& chained)
{
    constexpr std::uint8_t flag_chain = 4;
    constexpr std::uint8_t op_epilog = 6;
    const std::uint8_t version = info[0] & 7;
    const std::uint8_t flags = static_cast<std::uint8_t>(info[0] >> 3);
    prolog_size = info[1];
    chained = (flags & flag_chain) != 0;
    if (version != 1 && version != 2) {
        return false;
    }
    std::size_t first = 0;
    const std::size_t count = info[2];
    if (version == 2) {
        // La versión 2 antepone la descripción de los epílogos, que cuenta desde el
        // final de la función y no tiene sentido en el trampolín.
        while (first < count && (info[4 + first * 2 + 1] & 0x0F) == op_epilog) {
            ++first;
        }
    }
    const std::size_t kept = count - first;
    out.assign(4 + ((kept + 1) & ~std::size_t{1}) * 2, 0);
    out[0] = 1;
    out[1] = prolog_size;
    out[2] = static_cast<std::uint8_t>(kept);
    out[3] = info[3];
    std::memcpy(out.data() + 4, info + 4 + first * 2, kept * 2);
    return true;
}

HookResult failure(HookError error, std::string message, PatchReject reject = PatchReject::none)
{
    HookResult result;
    result.error = error;
    result.reject = reject;
    result.message = std::move(message);
    return result;
}

} // namespace

const char* error_text(HookError error)
{
    switch (error) {
    case HookError::none:
        return "sin error";
    case HookError::sealed:
        return "la zona de código está sellada";
    case HookError::bad_address:
        return "la dirección está fuera del módulo";
    case HookError::not_code:
        return "la dirección no es código";
    case HookError::not_function_start:
        return "la dirección no es el inicio de una función";
    case HookError::fragment:
        return "es un fragmento de otra función";
    case HookError::fingerprint_mismatch:
        return "el código en memoria no coincide con la base de funciones";
    case HookError::already_hooked:
        return "la función ya tiene un gancho";
    case HookError::rejected:
        return "el inicio de la función no se puede mover";
    case HookError::zone_full:
        return "no queda sitio en la zona de código";
    case HookError::protect_failed:
        return "no se puede escribir en el código de la función";
    case HookError::unwind_failed:
        break;
    }
    return "no se puede preparar el desenrollado del trampolín";
}

// ---------------------------------------------------------------------------------
// Hook
// ---------------------------------------------------------------------------------

Hook::~Hook() = default;

void Hook::set_enabled(bool enabled) noexcept
{
    std::lock_guard lock(switch_mutex_);
    if (!installed_) {
        return;
    }
    enabled_.store(enabled, std::memory_order_release);
    slot_->store(enabled ? target_.load(std::memory_order_acquire) : trampoline_, std::memory_order_release);
}

void Hook::set_target(void* replacement) noexcept
{
    std::lock_guard lock(switch_mutex_);
    if (!installed_ || probe_ != nullptr || replacement == nullptr) {
        return;
    }
    target_.store(replacement, std::memory_order_release);
    if (enabled_.load(std::memory_order_acquire)) {
        slot_->store(replacement, std::memory_order_release);
    }
}

std::uint64_t Hook::calls() const noexcept
{
    return probe_ != nullptr ? probe_->calls.load(std::memory_order_relaxed) : 0;
}

std::uint64_t Hook::callers_dropped() const noexcept
{
    return probe_ != nullptr ? probe_->dropped.load(std::memory_order_relaxed) : 0;
}

std::vector<CallerCount> Hook::callers() const
{
    std::vector<CallerCount> result;
    if (probe_ == nullptr) {
        return result;
    }
    for (const Probe::Slot& slot : probe_->table) {
        const std::uint64_t address = slot.address.load(std::memory_order_relaxed);
        if (address != 0) {
            result.push_back(CallerCount{address, slot.calls.load(std::memory_order_relaxed)});
        }
    }
    std::sort(result.begin(), result.end(), [](const CallerCount& a, const CallerCount& b) {
        return a.calls != b.calls ? a.calls > b.calls : a.address < b.address;
    });
    return result;
}

// ---------------------------------------------------------------------------------
// HookManager
// ---------------------------------------------------------------------------------

struct HookManager::Prepared {
    std::uint32_t rva = 0;
    std::uint8_t* function = nullptr;
    PatchPlan plan;
    bool has_unwind = false;
    std::vector<std::uint8_t> unwind_info;
    std::string name;
};

std::unique_ptr<HookManager> HookManager::create(const ModuleView& module, std::string& error)
{
    return create(module, Options{}, error);
}

std::unique_ptr<HookManager> HookManager::create(const ModuleView& module, const Options& options, std::string& error)
{
    static_assert(sizeof(std::atomic<void*>) == sizeof(void*));
    if (module.base == nullptr || module.size == 0) {
        error = "falta el módulo";
        return nullptr;
    }
    std::unique_ptr<HookManager> manager(new HookManager());
    manager->module_ = module;
    manager->options_ = options;
    manager->zone_ = CodeZone::create_near(module.base, module.size, options.zone, error);
    if (manager->zone_ == nullptr) {
        return nullptr;
    }
    if (module.db != nullptr) {
        manager->fingerprinter_ = std::make_unique<titledb::Fingerprinter>(module.db->code_relocs);
        if (!manager->fingerprinter_->ok()) {
            error = "no se puede calcular SHA-256 con BCrypt";
            return nullptr;
        }
    }

    CodeZone& zone = *manager->zone_;
    manager->unwind_table_ = zone.allocate_data(std::size_t{options.max_unwind_entries} * sizeof(RUNTIME_FUNCTION), 8);
    manager->probe_unwind_info_ = zone.allocate_data(sizeof(probe_unwind_info), 4);
    manager->probe_handler_slot_ = reinterpret_cast<void**>(zone.allocate_data(sizeof(void*), 8));
    if (manager->unwind_table_ == nullptr || manager->probe_unwind_info_ == nullptr
        || manager->probe_handler_slot_ == nullptr) {
        error = "la zona de datos es demasiado pequeña para la tabla de desenrollado";
        return nullptr;
    }
    std::memcpy(manager->probe_unwind_info_, probe_unwind_info, sizeof(probe_unwind_info));
    *manager->probe_handler_slot_ = reinterpret_cast<void*>(&probe_enter);
    return manager;
}

HookManager::~HookManager()
{
    uninstall_all();
    if (unwind_handle_ != nullptr) {
        RtlDeleteGrowableFunctionTable(unwind_handle_);
    }
}

Hook* HookManager::find(std::uint32_t rva) const
{
    for (const auto& hook : hooks_) {
        if (hook->rva_ == rva && hook->installed_) {
            return hook.get();
        }
    }
    return nullptr;
}

bool HookManager::seal()
{
    return zone_->seal();
}

bool HookManager::prepare(std::uint32_t rva, Prepared& prepared, HookResult& result)
{
    using namespace titledb;
    result = HookResult{};
    prepared = Prepared{};
    prepared.rva = rva;

    const TitleDb* db = module_.db;
    if (db != nullptr) {
        prepared.name = Symbolizer(*db, module_.names).function_name(rva);
    } else {
        char buffer[16];
        std::snprintf(buffer, sizeof(buffer), "fn_%08x", rva);
        prepared.name = buffer;
    }
    const std::string where = prepared.name + " (+" + hex_text(rva) + ")";

    if (zone_->sealed()) {
        result = failure(HookError::sealed, where + ": " + error_text(HookError::sealed));
        return false;
    }
    if (rva >= module_.size) {
        result = failure(HookError::bad_address, where + ": " + error_text(HookError::bad_address));
        return false;
    }
    if (find(rva) != nullptr) {
        result = failure(HookError::already_hooked, where + ": " + error_text(HookError::already_hooked));
        return false;
    }

    std::uint8_t* const function = module_.base + rva;
    prepared.function = function;
    MEMORY_BASIC_INFORMATION info;
    if (VirtualQuery(function, &info, sizeof(info)) == 0 || info.State != MEM_COMMIT || !is_executable(info.Protect)) {
        result = failure(HookError::not_code, where + ": " + error_text(HookError::not_code));
        return false;
    }
    const std::size_t region_left = static_cast<std::size_t>(
        static_cast<std::uint8_t*>(info.BaseAddress) + info.RegionSize - function);
    const std::size_t readable = std::min<std::size_t>(region_left, module_.size - rva);

    const FunctionRow* row = nullptr;
    if (db != nullptr) {
        const FunctionRow* container = db->find_containing(rva);
        if (container != nullptr && container->rva != rva) {
            result = failure(HookError::not_function_start,
                where + ": cae dentro de la función que empieza en +" + hex_text(container->rva));
            return false;
        }
        row = db->find_start(rva);
        if (row != nullptr && row->is_fragment()) {
            result = failure(HookError::fragment,
                where + ": es un fragmento de la función que empieza en +" + hex_text(row->parent));
            return false;
        }
    }

    // La tabla de funciones del propio Windows, que existe aunque no haya base.
    DWORD64 image_base = 0;
    const RUNTIME_FUNCTION* entry = RtlLookupFunctionEntry(reinterpret_cast<DWORD64>(function), &image_base, nullptr);
    if (entry != nullptr && image_base + entry->BeginAddress != reinterpret_cast<DWORD64>(function)) {
        result = failure(HookError::not_function_start, where + ": " + error_text(HookError::not_function_start));
        return false;
    }

    // Cerrojo de versión: no se toca una función que no sea la que describe la base.
    const bool has_fingerprint = row != nullptr && row->size != 0
        && (row->flags & (fn_not_executable | fn_bad_range)) == 0;
    if (has_fingerprint) {
        Fingerprint current{};
        if (row->size > readable || !current_fingerprint(*row, current) || current != row->fingerprint) {
            result = failure(HookError::fingerprint_mismatch, where + ": " + error_text(HookError::fingerprint_mismatch));
            return false;
        }
    }

    std::size_t known_size = 0;
    if (row != nullptr && row->size != 0) {
        known_size = row->size;
    } else if (entry != nullptr) {
        known_size = entry->EndAddress - entry->BeginAddress;
    }
    PatchReject reject = PatchReject::none;
    std::string detail;
    if (!plan_patch(function, known_size, readable, prepared.plan, reject, detail)) {
        result = failure(HookError::rejected, where + ": " + reject_text(reject) + " (" + detail + ")", reject);
        return false;
    }

    for (const ModifiedBytes& modified : module_.modified) {
        if (modified.rva < rva + prepared.plan.moved_bytes && rva < modified.rva + modified.length) {
            result = failure(HookError::rejected, where + ": el inicio contiene código ya reescrito al cargar");
            return false;
        }
    }

    if (entry != nullptr) {
        // La entrada puede remitir a otra en vez de llevar su propia información.
        DWORD unwind_rva = entry->UnwindData;
        for (int hops = 0; (unwind_rva & 1) != 0; ++hops) {
            if (hops == 8) {
                result = failure(HookError::unwind_failed, where + ": " + error_text(HookError::unwind_failed));
                return false;
            }
            const auto* other = reinterpret_cast<const RUNTIME_FUNCTION*>(image_base + (unwind_rva & ~DWORD{1}));
            unwind_rva = other->UnwindData;
        }
        std::uint8_t prolog_size = 0;
        bool chained = false;
        if (!copy_unwind_info(reinterpret_cast<const std::uint8_t*>(image_base + unwind_rva), prepared.unwind_info,
                prolog_size, chained)) {
            result = failure(HookError::unwind_failed, where + ": " + error_text(HookError::unwind_failed));
            return false;
        }
        if (chained) {
            result = failure(HookError::fragment, where + ": " + error_text(HookError::fragment));
            return false;
        }
        // La copia solo describe bien el trampolín mientras sus instrucciones estén en
        // los mismos desplazamientos que en la función. Después del prólogo da igual.
        if (prepared.plan.first_resized_offset < prepared.plan.moved_bytes
            && prepared.plan.first_resized_offset < prolog_size) {
            result = failure(HookError::rejected,
                where + ": una instrucción del prólogo cambiaría de tamaño al moverse",
                PatchReject::unsupported_relative);
            return false;
        }
        prepared.has_unwind = true;
    }
    return true;
}

HookResult HookManager::check(std::uint32_t rva)
{
    Prepared prepared;
    HookResult result;
    prepare(rva, prepared, result);
    return result;
}

// Huella de la función tal como era antes de que nadie reescribiera nada en ella.
bool HookManager::current_fingerprint(const titledb::FunctionRow& row, titledb::Fingerprint& out)
{
    const auto overlaps = [&](const ModifiedBytes& modified) {
        return modified.rva < row.end() && row.rva < modified.rva + modified.length;
    };
    if (std::none_of(module_.modified.begin(), module_.modified.end(), overlaps)) {
        return titledb::fingerprint_in_memory(*fingerprinter_, row, module_.base, out);
    }
    std::vector<std::uint8_t> bytes(module_.base + row.rva, module_.base + row.rva + row.size);
    for (const ModifiedBytes& modified : module_.modified) {
        if (!overlaps(modified)) {
            continue;
        }
        for (std::uint32_t index = 0; index < modified.length; ++index) {
            const std::uint32_t at = modified.rva + index;
            if (at >= row.rva && at < row.end()) {
                bytes[at - row.rva] = modified.original[index];
            }
        }
    }
    return fingerprinter_->compute(bytes, row.rva, out);
}

bool HookManager::add_unwind_entry(const std::uint8_t* begin, std::size_t size, const std::uint8_t* unwind_info)
{
    if (unwind_count_ >= options_.max_unwind_entries) {
        return false;
    }
    auto* table = static_cast<RUNTIME_FUNCTION*>(unwind_table_);
    const std::uint8_t* const base = zone_->base();
    RUNTIME_FUNCTION& entry = table[unwind_count_];
    entry.BeginAddress = static_cast<DWORD>(begin - base);
    entry.EndAddress = static_cast<DWORD>(begin + size - base);
    entry.UnwindData = static_cast<DWORD>(unwind_info - base);
    ++unwind_count_;

    if (unwind_handle_ == nullptr) {
        const auto range_begin = reinterpret_cast<ULONG_PTR>(zone_->code_begin());
        const auto range_end = reinterpret_cast<ULONG_PTR>(zone_->code_end());
        if (RtlAddGrowableFunctionTable(&unwind_handle_, table, unwind_count_, options_.max_unwind_entries, range_begin,
                range_end)
            != 0) {
            unwind_handle_ = nullptr;
            --unwind_count_;
            return false;
        }
    } else {
        RtlGrowFunctionTable(unwind_handle_, unwind_count_);
    }
    return true;
}

Hook* HookManager::finish(Prepared& prepared, void* replacement, bool probe, bool start_enabled, HookResult& result)
{
    const std::string where = prepared.name + " (+" + hex_text(prepared.rva) + ")";
    const PatchPlan& plan = prepared.plan;
    std::uint8_t* const function = prepared.function;
    const auto function_address = reinterpret_cast<std::uint64_t>(function);

    const std::uint32_t entries_needed = (prepared.has_unwind ? 1u : 0u) + (probe ? 1u : 0u);
    const auto zone_full = [&] {
        result = failure(HookError::zone_full, where + ": " + error_text(HookError::zone_full));
        return nullptr;
    };
    if (unwind_count_ + entries_needed > options_.max_unwind_entries) {
        return zone_full();
    }

    // El orden importa: la tabla de desenrollado de la zona va ordenada por dirección, y
    // las direcciones solo crecen.
    std::uint8_t* const trampoline = zone_->allocate_code(plan.trampoline_bytes, 16);
    std::uint8_t* const relay = zone_->allocate_code(6, 8);
    std::uint8_t* const thunk = probe ? zone_->allocate_code(probe_thunk_size, 16) : nullptr;
    std::uint8_t* const slot_memory = zone_->allocate_data(sizeof(void*), 8);
    std::uint8_t* const return_slot =
        plan.call_returns_to_function ? zone_->allocate_data(sizeof(void*), 8) : nullptr;
    std::uint8_t* const unwind_memory =
        prepared.has_unwind ? zone_->allocate_data(prepared.unwind_info.size(), 4) : nullptr;
    void** const context_slot = probe ? reinterpret_cast<void**>(zone_->allocate_data(sizeof(void*), 8)) : nullptr;
    void** const trampoline_slot = probe ? reinterpret_cast<void**>(zone_->allocate_data(sizeof(void*), 8)) : nullptr;
    if (trampoline == nullptr || relay == nullptr || slot_memory == nullptr || (probe && thunk == nullptr)
        || (probe && (context_slot == nullptr || trampoline_slot == nullptr))
        || (plan.call_returns_to_function && return_slot == nullptr)
        || (prepared.has_unwind && unwind_memory == nullptr)) {
        return zone_full();
    }

    if (return_slot != nullptr) {
        // Adonde vuelve quien es llamado desde el trampolín: la primera instrucción de la
        // función que no se movió.
        const std::uint64_t resume = function_address + plan.moved_bytes;
        std::memcpy(return_slot, &resume, sizeof(resume));
    }
    std::string detail;
    if (!emit_trampoline(function, function_address, plan, trampoline, reinterpret_cast<std::uint64_t>(trampoline),
            reinterpret_cast<std::uint64_t>(return_slot), detail)) {
        result = failure(HookError::rejected, where + ": " + detail, PatchReject::out_of_range);
        return nullptr;
    }
    const auto relay_address = reinterpret_cast<std::uint64_t>(relay);
    if (!fits_rel32(function_address + patch_size, relay_address)
        || !fits_rel32(relay_address + 6, reinterpret_cast<std::uint64_t>(slot_memory))) {
        result = failure(HookError::rejected, where + ": la zona de código queda fuera de alcance",
            PatchReject::out_of_range);
        return nullptr;
    }

    // Antes de tocar la función: una vez puesto el salto, registrar el gancho ya no
    // puede fallar por falta de memoria.
    hooks_.reserve(hooks_.size() + 1);
    std::unique_ptr<Hook> hook(new Hook());
    hook->rva_ = prepared.rva;
    hook->name_ = prepared.name;
    hook->plan_ = plan;
    hook->function_ = function;
    hook->trampoline_ = trampoline;
    std::memcpy(hook->saved_, function, plan.moved_bytes);

    void* target = replacement;
    if (probe) {
        hook->probe_ = std::make_unique<Hook::Probe>();
        if (options_.telemetry != nullptr) {
            hook->probe_->counter = options_.telemetry->counter("probe." + prepared.name);
        }
        *context_slot = hook->probe_.get();
        *trampoline_slot = trampoline;
        emit_probe_thunk(thunk, reinterpret_cast<std::uint64_t>(thunk), reinterpret_cast<std::uint64_t>(context_slot),
            reinterpret_cast<std::uint64_t>(probe_handler_slot_), reinterpret_cast<std::uint64_t>(trampoline_slot));
        target = thunk;
    }
    hook->target_.store(target, std::memory_order_release);
    hook->enabled_.store(start_enabled, std::memory_order_release);
    hook->slot_ = new (slot_memory) std::atomic<void*>(start_enabled ? target : static_cast<void*>(trampoline));

    // Relevo: un salto indirecto por la casilla. Está pegado a la función, que solo
    // alcanza 2 GiB; la casilla puede apuntar a cualquier parte.
    relay[0] = 0xFF;
    relay[1] = 0x25;
    const auto slot_delta = static_cast<std::int32_t>(
        static_cast<std::int64_t>(reinterpret_cast<std::uint64_t>(slot_memory) - (relay_address + 6)));
    std::memcpy(relay + 2, &slot_delta, 4);

    if (prepared.has_unwind) {
        std::memcpy(unwind_memory, prepared.unwind_info.data(), prepared.unwind_info.size());
        if (!add_unwind_entry(trampoline, plan.trampoline_bytes, unwind_memory)) {
            result = failure(HookError::unwind_failed, where + ": " + error_text(HookError::unwind_failed));
            return nullptr;
        }
    }
    if (probe && !add_unwind_entry(thunk, probe_thunk_size, probe_unwind_info_)) {
        result = failure(HookError::unwind_failed, where + ": " + error_text(HookError::unwind_failed));
        return nullptr;
    }
    FlushInstructionCache(GetCurrentProcess(), zone_->code_begin(), zone_->code_used());

    // Lo último, cuando todo lo demás ya está en su sitio: el salto en la función.
    DWORD previous = 0;
    if (!VirtualProtect(function, plan.moved_bytes, PAGE_EXECUTE_READWRITE, &previous)) {
        result = failure(HookError::protect_failed, where + ": " + error_text(HookError::protect_failed));
        return nullptr;
    }
    std::uint8_t patch[sizeof(hook->saved_)];
    std::memset(patch, 0xCC, sizeof(patch));
    patch[0] = 0xE9;
    const auto relay_delta =
        static_cast<std::int32_t>(static_cast<std::int64_t>(relay_address - (function_address + patch_size)));
    std::memcpy(patch + 1, &relay_delta, 4);
    std::memcpy(function, patch, plan.moved_bytes);
    DWORD ignored = 0;
    VirtualProtect(function, plan.moved_bytes, previous, &ignored);
    FlushInstructionCache(GetCurrentProcess(), function, plan.moved_bytes);

    hook->installed_ = true;
    hooks_.push_back(std::move(hook));
    result = HookResult{};
    return hooks_.back().get();
}

Hook* HookManager::install(std::uint32_t rva, void* replacement, HookResult& result, bool start_enabled)
{
    Prepared prepared;
    if (!prepare(rva, prepared, result)) {
        return nullptr;
    }
    if (replacement == nullptr) {
        result = failure(HookError::bad_address, prepared.name + ": falta la función que sustituye");
        return nullptr;
    }
    return finish(prepared, replacement, false, start_enabled, result);
}

Hook* HookManager::install_probe(std::uint32_t rva, HookResult& result, bool start_enabled)
{
    Prepared prepared;
    if (!prepare(rva, prepared, result)) {
        return nullptr;
    }
    return finish(prepared, nullptr, true, start_enabled, result);
}

bool HookManager::uninstall_all()
{
    bool all = true;
    for (const auto& hook : hooks_) {
        std::lock_guard lock(hook->switch_mutex_);
        if (!hook->installed_) {
            continue;
        }
        // Primero la casilla: quien entre mientras tanto ya va a la original.
        hook->slot_->store(hook->trampoline_, std::memory_order_release);
        DWORD previous = 0;
        if (!VirtualProtect(hook->function_, hook->plan_.moved_bytes, PAGE_EXECUTE_READWRITE, &previous)) {
            all = false;
            continue;
        }
        std::memcpy(hook->function_, hook->saved_, hook->plan_.moved_bytes);
        DWORD ignored = 0;
        VirtualProtect(hook->function_, hook->plan_.moved_bytes, previous, &ignored);
        FlushInstructionCache(GetCurrentProcess(), hook->function_, hook->plan_.moved_bytes);
        hook->installed_ = false;
        hook->enabled_.store(false, std::memory_order_release);
    }
    return all;
}

} // namespace lt::hook
