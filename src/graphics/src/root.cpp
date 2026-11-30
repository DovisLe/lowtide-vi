// Firmas raíz, firmas de órdenes indirectas y montones de consultas: objetos que el
// juego crea, guarda y pasa después a otros métodos.
//
// Empaquetar una firma raíz se le pide a Windows: la descripción tiene la misma forma
// que en PC y el paquete que devuelve sirve tal cual; solo se quitan antes los
// indicadores propios de la consola. De `crates/victory-gpu/src/root.rs` de la capa de
// referencia.
#include "root.h"

#include <cstring>
#include <vector>

namespace lt::graphics {

namespace {

constexpr std::uint32_t console_flags = 0xff000000;

struct RootDescription {
    std::uint32_t parameter_count;
    const void* parameters;
    std::uint32_t sampler_count;
    const void* samplers;
    std::uint32_t flags;
};

// La descripción de cualquier versión empieza por los campos de la simple.
struct VersionedRootDescription {
    std::uint32_t version;
    RootDescription description;
};

void* windows_export(const char* name)
{
    static const HMODULE module = LoadLibraryExW(L"d3d12.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    return module == nullptr ? nullptr : reinterpret_cast<void*>(GetProcAddress(module, name));
}

std::atomic<std::uint64_t> g_serialized{0};

HRESULT WINAPI serialize(const RootDescription* description, std::uint32_t version, void** blob, void** error)
{
    using Routine = HRESULT(WINAPI*)(const RootDescription*, std::uint32_t, void**, void**);
    if (description == nullptr) {
        return E_INVALIDARG;
    }
    static const Routine routine = reinterpret_cast<Routine>(windows_export("D3D12SerializeRootSignature"));
    if (routine == nullptr) {
        return E_NOTIMPL;
    }
    RootDescription plain = *description;
    plain.flags &= ~console_flags;
    g_serialized.fetch_add(1, std::memory_order_relaxed);
    return routine(&plain, version, blob, error);
}

HRESULT WINAPI serialize_versioned(const VersionedRootDescription* description, void** blob, void** error)
{
    using Routine = HRESULT(WINAPI*)(const VersionedRootDescription*, void**, void**);
    if (description == nullptr) {
        return E_INVALIDARG;
    }
    static const Routine routine = reinterpret_cast<Routine>(windows_export("D3D12SerializeVersionedRootSignature"));
    if (routine == nullptr) {
        return E_NOTIMPL;
    }
    VersionedRootDescription plain = *description;
    plain.description.flags &= ~console_flags;
    g_serialized.fetch_add(1, std::memory_order_relaxed);
    return routine(&plain, blob, error);
}

// Nuestros paquetes son los de Windows, así que su lector los entiende.
HRESULT WINAPI create_deserializer(const void* blob, std::size_t size, const Guid* asked, void** out)
{
    using Routine = HRESULT(WINAPI*)(const void*, std::size_t, const Guid*, void**);
    if (blob == nullptr || size == 0 || asked == nullptr || out == nullptr) {
        return E_INVALIDARG;
    }
    static const Routine routine = reinterpret_cast<Routine>(windows_export("D3D12CreateRootSignatureDeserializer"));
    return routine == nullptr ? E_NOTIMPL : routine(blob, size, asked, out);
}

// Un objeto que solo se crea, se guarda y se suelta.
template <Kind kind>
struct Kept {
    Object object;
    std::vector<std::uint8_t> data; // lo que describía al objeto, para más adelante
};

template <Kind kind>
const Table& kept_table()
{
    static const Table built = [] {
        Table made = missing_table<kind>();
        fill_object_methods(made);
        made[0] = slot(&query_created<kind>);
        made[2] = slot(&release_owned<Kept<kind>>);
        made[7] = slot(&parent_device);
        return made;
    }();
    return built;
}

template <Kind kind>
HRESULT make_kept(const void* data, std::size_t size, const Guid* asked, This* out)
{
    Kept<kind>* object = new Kept<kind>;
    object->object.table = kept_table<kind>().data();
    if (data != nullptr && size != 0) {
        const std::uint8_t* bytes = static_cast<const std::uint8_t*>(data);
        object->data.assign(bytes, bytes + size);
    }
    return hand_out(kind, object, asked, out);
}

HRESULT WINAPI root_create(This, std::uint32_t, const void* blob, std::size_t size, const Guid* asked, This* out)
{
    tally(Kind::device, 16);
    if (blob == nullptr || size == 0) {
        return E_INVALIDARG;
    }
    return make_kept<Kind::root_signature>(blob, size, asked, out);
}

// (tipo, cuántas, nodos)
HRESULT WINAPI query_heap_create(This, const void* description, const Guid* asked, This* out)
{
    tally(Kind::device, 39);
    if (description == nullptr) {
        return E_INVALIDARG;
    }
    return make_kept<Kind::query_heap>(description, 12, asked, out);
}

// (descripción, firma raíz, interfaz, salida). La descripción son el paso en bytes, el
// número de argumentos, su lista y los nodos; se guarda la cabecera.
HRESULT WINAPI command_signature_create(This, const void* description, This, const Guid* asked, This* out)
{
    tally(Kind::device, 41);
    if (description == nullptr) {
        return E_INVALIDARG;
    }
    return make_kept<Kind::command_signature>(description, 24, asked, out);
}

} // namespace

void fill_root_methods(Table& device)
{
    device[16] = slot(&root_create);
    device[39] = slot(&query_heap_create);
    device[41] = slot(&command_signature_create);
}

std::vector<loader::OwnExport> root_exports()
{
    return {
        loader::OwnExport{"d3d12_xs.dll", "D3D12SerializeRootSignature", reinterpret_cast<void*>(&serialize)},
        loader::OwnExport{"d3d12_xs.dll", "D3D12SerializeVersionedRootSignature",
            reinterpret_cast<void*>(&serialize_versioned)},
        loader::OwnExport{"d3d12_xs.dll", "D3D12CreateRootSignatureDeserializer",
            reinterpret_cast<void*>(&create_deserializer)},
    };
}

std::vector<std::string> root_summary()
{
    std::vector<std::string> out;
    const std::uint64_t serialized = g_serialized.load(std::memory_order_relaxed);
    if (serialized != 0) {
        out.push_back("firmas raíz empaquetadas por Windows: " + std::to_string(serialized));
    }
    return out;
}

} // namespace lt::graphics
