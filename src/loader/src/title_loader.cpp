#include "lt/loader/title_loader.h"

#include <algorithm>
#include <chrono>

#include <windows.h>

#include "lt/loader/prepare.h"
#include "lt/titledb/files.h"

namespace fs = std::filesystem;

namespace lt::loader {

namespace {

using titledb::PeImage;
using titledb::PeImport;

char fold(char c)
{
    return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
}

bool same_name(std::string_view a, std::string_view b)
{
    return a.size() == b.size() &&
        std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) { return fold(x) == fold(y); });
}

std::wstring widen(const std::string& text)
{
    return std::wstring(text.begin(), text.end()); // nombres de biblioteca: solo ASCII
}

bool is_code(const void* address)
{
    MEMORY_BASIC_INFORMATION info{};
    if (VirtualQuery(address, &info, sizeof(info)) == 0 || info.State != MEM_COMMIT) {
        return false;
    }
    const DWORD access = info.Protect & 0xFF;
    return access == PAGE_EXECUTE || access == PAGE_EXECUTE_READ || access == PAGE_EXECUTE_READWRITE ||
        access == PAGE_EXECUTE_WRITECOPY;
}

std::string file_identity(const std::vector<std::uint8_t>& file)
{
    titledb::Sha256 sha;
    titledb::Digest256 digest{};
    sha.digest(file, digest);
    return titledb::to_hex(digest);
}

// Cierto si la copia preparada que hay en disco salió de este mismo fichero con estas
// mismas reglas.
bool copy_is_fresh(const fs::path& prepared, const fs::path& identity_file, const std::string& identity)
{
    std::error_code code;
    std::vector<std::uint8_t> bytes;
    std::string ignored;
    return fs::exists(prepared, code) && fs::exists(identity_file, code) &&
        titledb::read_file(identity_file, bytes, ignored) && std::string(bytes.begin(), bytes.end()) == identity;
}

} // namespace

std::size_t LoadedModule::count(ImportClass cls) const
{
    return static_cast<std::size_t>(std::count_if(imports.begin(), imports.end(),
        [&](const BoundImport& bound) { return bound.cls == cls; }));
}

std::size_t LoadedModule::count_data() const
{
    return static_cast<std::size_t>(
        std::count_if(imports.begin(), imports.end(), [](const BoundImport& bound) { return bound.is_data; }));
}

std::unique_ptr<LoadedTitle> LoadedTitle::load(const LoadOptions& options, std::string& error)
{
    std::unique_ptr<LoadedTitle> title(new LoadedTitle());
    title->options_ = options;
    title->game_folder_ = options.executable.parent_path();

    LoadedModule* module = title->load_module(options.executable, "title", true, error);
    if (module == nullptr) {
        return nullptr;
    }
    title->gateways_ = GatewayTable::create(*module->zone, *module->unwind, error);
    if (title->gateways_ == nullptr) {
        return nullptr;
    }
    title->gateways_->set_deny_action(options.deny_action);

    // Enlazar las importaciones de un módulo puede traer otros módulos del juego, que
    // se añaden al final de la lista y se enlazan en su turno.
    for (std::size_t index = 0; index < title->modules_.size(); ++index) {
        const std::vector<PeImport> imports = std::move(title->pending_imports_[index]);
        title->bind_imports(*title->modules_[index], imports);
    }
    title->pending_imports_.clear();

    hook::ModuleView view;
    view.base = module->base;
    view.size = module->size;
    view.db = &title->db_;
    view.names = &title->names_;
    view.modified = module->pass.rewritten;
    title->hooks_ = hook::HookManager::create(view, error);
    if (title->hooks_ == nullptr) {
        return nullptr;
    }
    const hook::CodeZone& hook_zone = title->hooks_->zone();
    title->plan_.record("ganchos de title", RangeClass::code_zone, RangeBacking::private_memory,
        reinterpret_cast<std::uint64_t>(hook_zone.base()), hook_zone.size());
    return title;
}

LoadedTitle::~LoadedTitle()
{
    hooks_.reset();
    gateways_.reset();
    for (auto module = modules_.rbegin(); module != modules_.rend(); ++module) {
        (*module)->unwind.reset();
        (*module)->zone.reset();
        if ((*module)->handle != nullptr) {
            FreeLibrary(static_cast<HMODULE>((*module)->handle));
        }
    }
}

const LoadedModule* LoadedTitle::find_module(std::string_view name) const
{
    for (const auto& module : modules_) {
        if (same_name(module->name, name)) {
            return module.get();
        }
    }
    return nullptr;
}

void* LoadedTitle::entry_point() const
{
    return title().entry_rva != 0 ? title().base + title().entry_rva : nullptr;
}

bool LoadedTitle::seal(std::string& error)
{
    if (sealed_) {
        return true;
    }
    for (const auto& module : modules_) {
        if (!module->unwind->publish() || !module->zone->seal()) {
            error = "no se puede cerrar la zona de código de " + module->name;
            return false;
        }
    }
    if (!hooks_->seal()) {
        error = "no se puede cerrar la zona de los ganchos";
        return false;
    }
    sealed_ = true;
    return true;
}

LoadedModule* LoadedTitle::load_module(const fs::path& source, const std::string& name, bool is_title, std::string& error)
{
    std::vector<std::uint8_t> file;
    PeImage image;
    if (!titledb::read_file(source, file, error) || !PeImage::parse(file, image, error)) {
        return nullptr;
    }
    auto module = std::make_unique<LoadedModule>();
    module->name = name;
    module->source = source;
    module->size = image.headers.image_size;
    module->preferred_base = image.headers.image_base;
    module->entry_rva = image.headers.entry_rva;
    module->tls_callbacks = image.tls.callbacks;
    module->has_tls = image.tls.present;
    module->tls_template_rva = image.tls.template_rva;
    module->tls_template_size = image.tls.template_size;
    module->tls_zero_fill = image.tls.zero_fill;
    module->tls_index_rva = image.tls.index_rva;

    // El anfitrión aparta la dirección preferida del juego en cuanto la conoce, antes de
    // hacer nada más, y la suelta justo antes de que Windows la ocupe.
    std::string ignored;
    const bool reserved =
        is_title && plan_.reserve(name, RangeClass::image, image.headers.image_base, image.headers.image_size, ignored);

    std::string identity;
    if (is_title) {
        titledb::FunctionTableStats stats;
        if (!titledb::scan_image(image, db_, stats, error)) {
            return nullptr;
        }
        folder_ = options_.local / db_.short_id();
        std::error_code code;
        fs::create_directories(folder_ / prepared_folder_name, code);
        if (fs::exists(folder_ / titledb::names_file_name, code) &&
            !titledb::load_names(folder_ / titledb::names_file_name, names_, error)) {
            return nullptr;
        }
        if (!options_.policy.load_file(folder_ / import_rules_file_name, error)) {
            return nullptr;
        }
        identity = db_.build_id();
    } else {
        identity = file_identity(file);
    }
    identity = "v" + std::to_string(prepare_version) + " " + identity + " " + std::to_string(file.size()) + "\n";

    // La copia preparada. Contiene bytes del juego: vive en la carpeta local.
    module->prepared = folder_ / prepared_folder_name / (is_title ? fs::path("title.dll") : source.filename());
    const fs::path identity_file = fs::path(module->prepared).concat(".id");
    if (!copy_is_fresh(module->prepared, identity_file, identity)) {
        std::vector<std::uint8_t> prepared;
        PrepareReport report;
        PrepareOptions prepare_options;
        prepare_options.mode = PrepareMode::library;
        const std::vector<std::uint8_t> identity_bytes(identity.begin(), identity.end());
        if (!prepare_image(file, image, prepare_options, prepared, report, error) ||
            !titledb::write_file(module->prepared, prepared, error) ||
            !titledb::write_file(identity_file, identity_bytes, error)) {
            return nullptr;
        }
        module->prepared_now = true;
    }

    if (reserved) {
        plan_.release(image.headers.image_base);
    }
    const auto started = std::chrono::steady_clock::now();
    const HMODULE handle = LoadLibraryExW(module->prepared.c_str(), nullptr, 0);
    module->load_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
    if (handle == nullptr) {
        error = "Windows no carga la copia preparada de " + name + " (error " + std::to_string(GetLastError()) + ")";
        return nullptr;
    }
    module->handle = handle;
    module->base = reinterpret_cast<std::uint8_t*>(handle);
    plan_.record(name, RangeClass::image, RangeBacking::windows_image, reinterpret_cast<std::uint64_t>(module->base),
        module->size);
    if (image.tls.present && is_title) {
        // La copia preparada no anuncia su directorio TLS, para que Windows no lo
        // gestione. Ya cargada, se le devuelve la entrada: el juego puede leer sus
        // propias cabeceras y tiene que encontrar lo que traía.
        const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(module->base);
        auto* nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(module->base + dos->e_lfanew);
        IMAGE_DATA_DIRECTORY& entry = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_TLS];
        DWORD previous = 0;
        if (VirtualProtect(&entry, sizeof(entry), PAGE_READWRITE, &previous)) {
            entry.VirtualAddress = image.directories[IMAGE_DIRECTORY_ENTRY_TLS].rva;
            entry.Size = image.directories[IMAGE_DIRECTORY_ENTRY_TLS].size;
            DWORD ignored_protect = 0;
            VirtualProtect(&entry, sizeof(entry), previous, &ignored_protect);
        }
    }
    if (image.tls.present && !is_title) {
        module->tls_index = *reinterpret_cast<const std::uint32_t*>(module->base + image.tls.index_rva);
    }

    hook::CodeZone::Sizes sizes;
    if (!is_title) {
        sizes.code_bytes = std::size_t{128} << 10;
        sizes.data_bytes = std::size_t{128} << 10;
    }
    module->zone = hook::CodeZone::create_near(module->base, module->size, sizes, error);
    if (module->zone == nullptr) {
        FreeLibrary(handle);
        return nullptr;
    }
    module->unwind = std::make_unique<ZoneUnwind>(*module->zone);
    plan_.record("capa de " + name, RangeClass::code_zone, RangeBacking::private_memory,
        reinterpret_cast<std::uint64_t>(module->zone->base()), module->zone->size());

    // Pase de instrucciones, sobre el código ya en memoria.
    std::vector<CodeRange> code;
    for (const titledb::PeSection& section : image.sections) {
        if (section.executable() && section.virtual_size != 0 && section.rva < module->size &&
            section.virtual_size <= module->size - section.rva) {
            code.push_back(CodeRange{section.rva, std::span<const std::uint8_t>(module->base + section.rva, section.virtual_size)});
        }
    }
    std::vector<FunctionRange> functions;
    if (is_title) {
        functions.reserve(db_.functions.size());
        for (const titledb::FunctionRow& row : db_.functions) {
            functions.push_back(FunctionRange{row.rva, row.size});
        }
    } else {
        for (const titledb::PeRuntimeFunction& entry : image.runtime_functions) {
            if (entry.end > entry.begin) {
                functions.push_back(FunctionRange{entry.begin, entry.end - entry.begin});
            }
        }
        std::sort(functions.begin(), functions.end(),
            [](const FunctionRange& a, const FunctionRange& b) { return a.rva < b.rva; });
    }
    scan_console_instructions(code, functions, module->console_instructions, module->scan);
    if (options_.rewrite_instructions &&
        !apply_instruction_pass(module->base, module->size, module->console_instructions, options_.host, *module->zone,
            *module->unwind, module->pass, error)) {
        FreeLibrary(handle);
        return nullptr;
    }

    pending_imports_.push_back(image.imports);
    modules_.push_back(std::move(module));
    return modules_.back().get();
}

void* LoadedTitle::resolve(const PeImport& import, BoundImport& bound)
{
    for (const OwnExport& own : options_.own) {
        if (own.symbol == bound.symbol && (own.library == "*" || same_name(own.library, bound.library))) {
            bound.cls = ImportClass::own;
            return own.function;
        }
    }
    if (!options_.policy.classify(bound.library, bound.symbol, bound.cls)) {
        std::error_code code;
        if (fs::exists(game_folder_ / bound.library, code)) {
            bound.cls = ImportClass::title;
        } else {
            bound.cls = ImportClass::denied;
            bound.note = "ninguna regla la permite";
        }
    }
    const char* lookup = import.by_ordinal ? MAKEINTRESOURCEA(import.ordinal) : import.name.c_str();
    switch (bound.cls) {
    case ImportClass::own:
        bound.note = "la capa todavía no la implementa";
        return nullptr;
    case ImportClass::windows: {
        const HMODULE library = LoadLibraryExW(widen(bound.library).c_str(), nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (library == nullptr) {
            bound.cls = ImportClass::denied;
            bound.note = "este Windows no tiene esa biblioteca";
            return nullptr;
        }
        void* target = reinterpret_cast<void*>(GetProcAddress(library, lookup));
        if (target == nullptr) {
            bound.cls = ImportClass::denied;
            bound.note = "la biblioteca de Windows no la exporta";
        }
        return target;
    }
    case ImportClass::title: {
        const LoadedModule* module = find_module(bound.library);
        if (module == nullptr) {
            std::string load_error;
            module = load_module(game_folder_ / bound.library, bound.library, false, load_error);
            if (module == nullptr) {
                bound.cls = ImportClass::denied;
                bound.note = "la biblioteca del juego no se puede cargar: " + load_error;
                return nullptr;
            }
        }
        void* target = reinterpret_cast<void*>(GetProcAddress(static_cast<HMODULE>(module->handle), lookup));
        if (target == nullptr) {
            bound.cls = ImportClass::denied;
            bound.note = "la biblioteca del juego no la exporta";
        }
        return target;
    }
    case ImportClass::denied:
        break;
    }
    return nullptr;
}

void LoadedTitle::bind_imports(LoadedModule& module, const std::vector<PeImport>& imports)
{
    if (imports.empty()) {
        return;
    }
    std::uint32_t low = imports.front().slot_rva;
    std::uint32_t high = low;
    for (const PeImport& import : imports) {
        low = std::min(low, import.slot_rva);
        high = std::max(high, import.slot_rva);
    }
    DWORD previous = 0;
    const bool writable = VirtualProtect(module.base + low, std::size_t{high} - low + 8, PAGE_READWRITE, &previous) != 0;

    module.imports.reserve(imports.size());
    for (const PeImport& import : imports) {
        BoundImport bound;
        bound.library = import.dll;
        bound.symbol = import_symbol(import);
        bound.slot_rva = import.slot_rva;
        void* target = resolve(import, bound);
        void* slot_value = nullptr;
        if (target != nullptr && !is_code(target)) {
            // Un dato exportado: el juego lee o escribe ahí, no salta. Va directo.
            bound.is_data = true;
            slot_value = target;
        } else {
            Gate* gate = gateways_->find(bound.library, bound.symbol);
            if (gate == nullptr) {
                gate = gateways_->add(bound.library, bound.symbol, bound.cls, target);
            }
            bound.gate = gate;
            slot_value = gate != nullptr ? gate->address() : nullptr;
            if (gate == nullptr) {
                bound.note = "no queda sitio para su pasarela";
            }
        }
        if (writable) {
            *reinterpret_cast<void**>(module.base + import.slot_rva) = slot_value;
        } else {
            bound.note = "Windows no deja escribir su casilla";
        }
        module.imports.push_back(std::move(bound));
    }
    if (writable) {
        DWORD ignored = 0;
        VirtualProtect(module.base + low, std::size_t{high} - low + 8, previous, &ignored);
    }
}

} // namespace lt::loader
