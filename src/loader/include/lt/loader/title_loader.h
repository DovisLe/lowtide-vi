#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "lt/hook/code_zone.h"
#include "lt/hook/hook_manager.h"
#include "lt/loader/address_plan.h"
#include "lt/loader/gateway.h"
#include "lt/loader/import_policy.h"
#include "lt/loader/instruction_pass.h"
#include "lt/loader/instruction_scan.h"
#include "lt/loader/zone_unwind.h"
#include "lt/titledb/database.h"
#include "lt/titledb/names.h"

namespace lt::loader {

// Una función que la capa pone en el lugar de una importación.
struct OwnExport {
    std::string library; // "*" vale para cualquier biblioteca
    std::string symbol; // nombre, o "#ordinal"
    void* function = nullptr;
};

struct LoadOptions {
    std::filesystem::path executable; // el ejecutable original del juego
    // Carpeta local raíz. Dentro se usa la subcarpeta con la huella del ejecutable.
    std::filesystem::path local;
    ImportPolicy policy = ImportPolicy::defaults();
    std::vector<OwnExport> own;
    HostFeatures host = HostFeatures::detect();
    bool rewrite_instructions = true;
    DenyAction deny_action = DenyAction::stop;
};

struct BoundImport {
    std::string library;
    std::string symbol;
    std::uint32_t slot_rva = 0;
    ImportClass cls = ImportClass::denied;
    bool is_data = false; // la importación es un dato y no una función: va sin pasarela
    Gate* gate = nullptr;
    std::string note; // por qué quedó denegada, si no lo pedía ninguna regla
};

// Un ejecutable o biblioteca del juego ya en memoria. Nada suyo se ha ejecutado.
struct LoadedModule {
    std::string name;
    std::filesystem::path source;
    std::filesystem::path prepared;
    bool prepared_now = false; // la copia se ha escrito en esta carga
    std::uint8_t* base = nullptr;
    std::uint32_t size = 0;
    std::uint64_t preferred_base = 0;
    double load_ms = 0.0;

    // Lo que Windows ya no hace por la copia preparada y queda a cargo de la capa.
    std::uint32_t entry_rva = 0;
    std::vector<std::uint32_t> tls_callbacks;
    bool has_tls = false;
    // El puesto que le dio Windows. Solo vale para las bibliotecas del juego: el
    // ejecutable no recibe ninguno de Windows, lo instala la capa (title_tls.h).
    std::uint32_t tls_index = 0;
    std::uint32_t tls_template_rva = 0;
    std::uint32_t tls_template_size = 0;
    std::uint32_t tls_zero_fill = 0;
    std::uint32_t tls_index_rva = 0;

    std::vector<BoundImport> imports;
    std::vector<ConsoleInstruction> console_instructions;
    ScanStats scan;
    PassReport pass;

    bool at_preferred_base() const { return reinterpret_cast<std::uint64_t>(base) == preferred_base; }
    std::size_t count(ImportClass cls) const;
    std::size_t count_data() const;

    // Uso interno del cargador.
    void* handle = nullptr;
    std::unique_ptr<hook::CodeZone> zone;
    std::unique_ptr<ZoneUnwind> unwind;
};

// El juego cargado y enlazado, parado antes de ejecutar.
//
// Cargar es: preparar una copia del ejecutable en la carpeta local, dejar que Windows la
// mapee en su dirección, reescribir las instrucciones de consola, y enlazar cada
// importación a su pasarela. Lo mismo, una por una, con las bibliotecas del juego de las
// que importa. El punto de entrada no se llama: eso es trabajo de quien use esta clase.
class LoadedTitle {
public:
    static std::unique_ptr<LoadedTitle> load(const LoadOptions& options, std::string& error);
    ~LoadedTitle();

    LoadedTitle(const LoadedTitle&) = delete;
    LoadedTitle& operator=(const LoadedTitle&) = delete;

    const LoadedModule& title() const { return *modules_.front(); }
    const std::vector<std::unique_ptr<LoadedModule>>& modules() const { return modules_; }
    const LoadedModule* find_module(std::string_view name) const;

    const titledb::TitleDb& db() const { return db_; }
    const titledb::NameTable& names() const { return names_; }
    const std::filesystem::path& folder() const { return folder_; }

    GatewayTable& gateways() { return *gateways_; }
    hook::HookManager& hooks() { return *hooks_; }
    const AddressPlan& plan() const { return plan_; }

    // Dirección del punto de entrada del juego. Cargar no lo llama.
    void* entry_point() const;

    // Deja el código de la capa sin permiso de escritura y entrega a Windows sus
    // descripciones de pila. Hay que llamarlo antes de ejecutar nada del juego; después
    // ya no se instalan ganchos.
    bool seal(std::string& error);
    bool sealed() const { return sealed_; }

private:
    LoadedTitle() = default;
    LoadedModule* load_module(const std::filesystem::path& source, const std::string& name, bool is_title,
        std::string& error);
    void bind_imports(LoadedModule& module, const std::vector<titledb::PeImport>& imports);
    void* resolve(const titledb::PeImport& import, BoundImport& bound);

    LoadOptions options_;
    std::filesystem::path folder_;
    std::filesystem::path game_folder_;
    titledb::TitleDb db_;
    titledb::NameTable names_;
    AddressPlan plan_;
    std::vector<std::unique_ptr<LoadedModule>> modules_;
    std::vector<std::vector<titledb::PeImport>> pending_imports_; // por módulo, hasta enlazarlas
    std::unique_ptr<GatewayTable> gateways_;
    std::unique_ptr<hook::HookManager> hooks_;
    bool sealed_ = false;
};

inline constexpr char prepared_folder_name[] = "prepared";

} // namespace lt::loader
