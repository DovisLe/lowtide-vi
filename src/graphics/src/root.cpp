// Firmas raíz, firmas de órdenes indirectas y montones de consultas: objetos que el
// juego crea, guarda y pasa después a otros métodos.
//
// Empaquetar una firma raíz se le pide a Windows: la descripción tiene la misma forma
// que en PC y el paquete que devuelve sirve tal cual; solo se quitan antes los
// indicadores propios de la consola. De `crates/victory-gpu/src/root.rs` de la capa de
// referencia.
#include "root.h"

#include <cstring>
#include <memory>
#include <vector>

#include <d3d12.h>
#include <wrl/client.h>

#include "host/title_root.h"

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
    std::unique_ptr<host::TitleRoot> root; // en las firmas de raíz, sus parámetros
};

// Lee con Windows el paquete de una firma de raíz (el paquete es el de Windows).
std::unique_ptr<host::TitleRoot> read_root(const void* blob, std::size_t size)
{
    Microsoft::WRL::ComPtr<ID3D12RootSignatureDeserializer> reader;
    if (FAILED(D3D12CreateRootSignatureDeserializer(blob, size, IID_PPV_ARGS(&reader)))) {
        return nullptr;
    }
    const D3D12_ROOT_SIGNATURE_DESC* description = reader->GetRootSignatureDesc();
    if (description == nullptr) {
        return nullptr;
    }
    auto out = std::make_unique<host::TitleRoot>();
    for (UINT index = 0; index < description->NumParameters; ++index) {
        const D3D12_ROOT_PARAMETER& from = description->pParameters[index];
        host::TitleRootParameter parameter;
        switch (from.ParameterType) {
        case D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE: {
            parameter.kind = host::RootKind::table;
            std::uint32_t next = 0; // donde seguiría un tramo «a continuación»
            for (UINT range = 0; range < from.DescriptorTable.NumDescriptorRanges; ++range) {
                const D3D12_DESCRIPTOR_RANGE& one = from.DescriptorTable.pDescriptorRanges[range];
                parameter.samplers = parameter.samplers || one.RangeType == D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER;
                const std::uint32_t start =
                    one.OffsetInDescriptorsFromTableStart == D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND
                        ? next
                        : one.OffsetInDescriptorsFromTableStart;
                if (one.NumDescriptors == ~0u) {
                    parameter.unbounded = true;
                    next = start;
                    continue;
                }
                next = start + one.NumDescriptors;
                parameter.descriptors = next > parameter.descriptors ? next : parameter.descriptors;
            }
            break;
        }
        case D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS:
            parameter.kind = host::RootKind::constants;
            parameter.dwords = from.Constants.Num32BitValues;
            break;
        case D3D12_ROOT_PARAMETER_TYPE_CBV:
            parameter.kind = host::RootKind::constants_view;
            break;
        case D3D12_ROOT_PARAMETER_TYPE_SRV:
            parameter.kind = host::RootKind::shader_view;
            break;
        default:
            parameter.kind = host::RootKind::unordered_view;
            break;
        }
        out->parameters.push_back(parameter);
    }
    return out;
}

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
    const HRESULT result = make_kept<Kind::root_signature>(blob, size, asked, out);
    if (SUCCEEDED(result) && out != nullptr && *out != nullptr) {
        reinterpret_cast<Kept<Kind::root_signature>*>(*out)->root = read_root(blob, size);
    }
    return result;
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
    // (bytes por orden, cuántos argumentos, su lista, nodos); de la lista se guarda el
    // primero (clase y hasta tres campos): las del juego llevan uno solo.
    struct Described {
        std::uint32_t stride;
        std::uint32_t count;
        const std::uint32_t* arguments;
        std::uint32_t nodes;
    };
    const Described& given = *static_cast<const Described*>(description);
    std::uint32_t kept[4] = {given.stride, given.count, ~0u, 0};
    if (given.count != 0 && given.arguments != nullptr) {
        kept[2] = given.arguments[0];
    }
    return make_kept<Kind::command_signature>(kept, sizeof(kept), asked, out);
}

} // namespace

bool command_signature_of(This signature, std::uint32_t& kind, std::uint32_t& stride)
{
    if (signature == nullptr ||
        reinterpret_cast<const Object*>(signature)->table != kept_table<Kind::command_signature>().data()) {
        return false;
    }
    const std::vector<std::uint8_t>& data = reinterpret_cast<const Kept<Kind::command_signature>*>(signature)->data;
    if (data.size() < 16) {
        return false;
    }
    std::uint32_t kept[4];
    std::memcpy(kept, data.data(), sizeof(kept));
    stride = kept[0];
    kind = kept[2];
    return kept[1] != 0;
}

const host::TitleRoot* title_root_of(This root)
{
    if (root == nullptr || reinterpret_cast<const Object*>(root)->table != kept_table<Kind::root_signature>().data()) {
        return nullptr;
    }
    return reinterpret_cast<const Kept<Kind::root_signature>*>(root)->root.get();
}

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
