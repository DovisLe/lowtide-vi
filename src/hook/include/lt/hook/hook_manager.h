#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <vector>

#include "lt/hook/code_zone.h"
#include "lt/hook/patch_plan.h"
#include "lt/titledb/database.h"
#include "lt/titledb/hash.h"
#include "lt/titledb/names.h"

namespace lt {
class Telemetry;
}

namespace lt::hook {

enum class HookError : std::uint8_t {
    none,
    sealed,               // la zona está sellada: ya no se instalan ganchos
    bad_address,          // fuera del módulo
    not_code,             // la dirección no es memoria ejecutable
    not_function_start,   // cae dentro de una función, no en su inicio
    fragment,             // es un trozo de otra función
    fingerprint_mismatch, // el código en memoria no es el que describe la base
    already_hooked,
    rejected,             // el inicio no se puede mover; ver `reject`
    zone_full,
    protect_failed,       // Windows no deja escribir en el código de la función
    unwind_failed,        // no se pudo preparar el desenrollado del trampolín
};

const char* error_text(HookError error);

struct HookResult {
    HookError error = HookError::none;
    PatchReject reject = PatchReject::none;
    std::string message; // para una persona; vacío si no hay error

    bool ok() const { return error == HookError::none; }
};

struct CallerCount {
    std::uint64_t address = 0; // dirección de retorno: la instrucción siguiente a la llamada
    std::uint64_t calls = 0;
};

// Un gancho instalado. El objeto vive mientras viva su gestor.
//
// Hay dos clases. La sustitución desvía la función a otra con la misma firma, que puede
// llamar a la original a través de original(). La sonda no cambia nada: cuenta las
// llamadas, apunta quién llama y deja seguir a la original.
class Hook {
public:
    std::uint32_t rva() const { return rva_; }
    const std::string& name() const { return name_; }
    bool is_probe() const { return probe_ != nullptr; }
    const PatchPlan& plan() const { return plan_; }

    // La función original, con su misma firma. Válida esté el gancho activo o no.
    void* original() const noexcept { return trampoline_; }

    // Interruptor: con el gancho apagado la función se comporta como la original.
    // Cambiarlo es una sola escritura de 8 bytes: se puede hacer con hilos dentro.
    bool enabled() const noexcept { return enabled_.load(std::memory_order_acquire); }
    void set_enabled(bool enabled) noexcept;

    // Cambia la función que sustituye (solo en sustituciones). Mismo coste que el
    // interruptor.
    void* target() const noexcept { return target_.load(std::memory_order_acquire); }
    void set_target(void* replacement) noexcept;

    // Solo sondas.
    std::uint64_t calls() const noexcept;
    std::vector<CallerCount> callers() const; // de más a menos llamadas
    std::uint64_t callers_dropped() const noexcept;

    struct Probe;

private:
    friend class HookManager;
    Hook() = default;

    std::uint32_t rva_ = 0;
    std::string name_;
    PatchPlan plan_;
    std::uint8_t* function_ = nullptr;
    std::uint8_t saved_[32] = {};
    void* trampoline_ = nullptr;
    std::atomic<void*>* slot_ = nullptr; // casilla de 8 bytes por la que salta la función
    std::atomic<void*> target_{nullptr};
    std::atomic<bool> enabled_{false};
    bool installed_ = false;
    std::mutex switch_mutex_; // serializa a quien conmuta, no a quien ejecuta
    std::unique_ptr<Probe> probe_;

public:
    ~Hook();
    Hook(const Hook&) = delete;
    Hook& operator=(const Hook&) = delete;
};

// Un trozo del código del módulo que otra pieza reescribió después de cargarlo, con los
// bytes que había antes.
struct ModifiedBytes {
    std::uint32_t rva = 0;
    std::uint8_t length = 0;
    std::uint8_t original[16] = {};
};

// El módulo sobre el que se instalan ganchos, ya cargado en este proceso.
struct ModuleView {
    std::uint8_t* base = nullptr;
    std::uint32_t size = 0;
    // Código reescrito antes de instalar ganchos, ordenado por rva. La huella de una
    // función se calcula con sus bytes originales, y un gancho cuyo inicio pise uno de
    // estos trozos se rechaza. Debe seguir vivo mientras viva el gestor.
    std::span<const ModifiedBytes> modified;
    // Opcionales. Con base de funciones se comprueba la huella antes de tocar nada y se
    // conoce el tamaño de cada función; con nombres, los ganchos se llaman como ellas.
    const titledb::TitleDb* db = nullptr;
    const titledb::NameTable* names = nullptr;
};

// Instala y gobierna los ganchos de un módulo.
//
// Los ganchos se instalan antes de que el módulo empiece a ejecutarse (o, en una prueba,
// cuando ningún hilo está dentro de la función): instalar reescribe código. Después solo
// se conmutan con el interruptor de cada uno, que sí es seguro en marcha.
class HookManager {
public:
    struct Options {
        CodeZone::Sizes zone;
        std::uint32_t max_unwind_entries = 4096;
        Telemetry* telemetry = nullptr; // si se da, cada sonda registra un contador
    };

    static std::unique_ptr<HookManager> create(const ModuleView& module, std::string& error);
    static std::unique_ptr<HookManager> create(const ModuleView& module, const Options& options, std::string& error);
    // Restaura el código original y suelta la zona. Ningún hilo puede estar dentro de
    // una función enganchada ni de su trampolín.
    ~HookManager();

    HookManager(const HookManager&) = delete;
    HookManager& operator=(const HookManager&) = delete;

    // Sustitución. `replacement` debe tener la firma de la función original.
    Hook* install(std::uint32_t rva, void* replacement, HookResult& result, bool start_enabled = true);
    // Sonda.
    Hook* install_probe(std::uint32_t rva, HookResult& result, bool start_enabled = true);

    // Mismo análisis que install(), sin tocar nada.
    HookResult check(std::uint32_t rva);

    Hook* find(std::uint32_t rva) const;
    std::size_t count() const { return hooks_.size(); }
    const std::vector<std::unique_ptr<Hook>>& hooks() const { return hooks_; }

    // Deja el código puente sin permiso de escritura. Después no se instala nada más.
    bool seal();
    bool sealed() const { return zone_->sealed(); }

    // Devuelve a cada función sus bytes originales. Los objetos Hook siguen existiendo
    // pero ya no hacen nada.
    bool uninstall_all();

    const CodeZone& zone() const { return *zone_; }
    const ModuleView& module() const { return module_; }

private:
    struct Prepared;

    HookManager() = default;
    bool prepare(std::uint32_t rva, Prepared& prepared, HookResult& result);
    Hook* finish(Prepared& prepared, void* replacement, bool probe, bool start_enabled, HookResult& result);
    bool add_unwind_entry(const std::uint8_t* begin, std::size_t size, const std::uint8_t* unwind_info);
    bool current_fingerprint(const titledb::FunctionRow& row, titledb::Fingerprint& out);

    ModuleView module_;
    Options options_;
    std::unique_ptr<CodeZone> zone_;
    std::unique_ptr<titledb::Fingerprinter> fingerprinter_;
    std::vector<std::unique_ptr<Hook>> hooks_;

    void* unwind_table_ = nullptr; // RUNTIME_FUNCTION[max_unwind_entries], en la zona
    void* unwind_handle_ = nullptr;
    std::uint32_t unwind_count_ = 0;
    std::uint8_t* probe_unwind_info_ = nullptr;
    void** probe_handler_slot_ = nullptr;
};

} // namespace lt::hook
