// Prueba de la etapa que completa los rectángulos de consola: su texto compila y sus
// entradas y salidas caen en los mismos registros que las salidas del sombreador de
// vértices, que es lo que la tarjeta exige para enlazarlas.
//
// Con una carpeta de caché de sombreadores traducidos como argumento, hace además la
// misma comprobación con todos los de vértices que tenga y dice cuántos enlazarían.
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#include <d3dcompiler.h>
#include <wrl/client.h>

#include "check.h"
#include "host/pipelines.h"
#include "host/shaders.h"

using namespace lt::graphics::host;

namespace {

struct Placed {
    std::string name; // en mayúsculas, con su índice
    std::uint32_t type = 0;
    std::uint32_t reg = 0;
    std::uint32_t mask = 0;

    bool operator==(const Placed&) const = default;
};

std::uint32_t word(const std::vector<std::uint8_t>& bytes, std::size_t at)
{
    std::uint32_t out = 0;
    if (at + 4 <= bytes.size()) {
        std::memcpy(&out, bytes.data() + at, 4);
    }
    return out;
}

std::vector<std::uint8_t> part(const std::uint8_t* data, std::size_t size, const char* name)
{
    const std::vector<std::uint8_t> all(data, data + size);
    const std::uint32_t count = word(all, 28);
    for (std::uint32_t index = 0; index < count; ++index) {
        const std::size_t at = word(all, 32 + 4 * index);
        if (at + 8 <= size && std::memcmp(data + at, name, 4) == 0) {
            return std::vector<std::uint8_t>(data + at + 8, data + at + 8 + word(all, at + 4));
        }
    }
    return {};
}

// Los elementos de una firma; `each` es lo que ocupa cada uno y `lead` lo que lleva
// delante del nombre (la corriente, en las firmas nuevas).
std::vector<Placed> placed(const std::vector<std::uint8_t>& bytes, std::size_t each, std::size_t lead)
{
    std::vector<Placed> out;
    const std::uint32_t count = word(bytes, 0);
    const std::size_t first = word(bytes, 4);
    for (std::uint32_t index = 0; index < count && first + (index + 1) * each <= bytes.size(); ++index) {
        const std::size_t at = first + index * each + lead;
        Placed one;
        one.name = reinterpret_cast<const char*>(bytes.data() + word(bytes, at));
        std::transform(one.name.begin(), one.name.end(), one.name.begin(), [](char c) { return static_cast<char>(std::toupper(c)); });
        one.name += std::to_string(word(bytes, at + 4));
        one.type = word(bytes, at + 12);
        one.reg = word(bytes, at + 16);
        one.mask = bytes[at + 20];
        out.push_back(std::move(one));
    }
    return out;
}

// Si la etapa escrita para `dxil` compila y enlaza con él.
bool links(const std::vector<std::uint8_t>& dxil, std::string& why)
{
    std::string source;
    if (!rectangle_stage_source(dxil, source)) {
        why = "su firma no se deja leer";
        return false;
    }
    Microsoft::WRL::ComPtr<ID3DBlob> code;
    Microsoft::WRL::ComPtr<ID3DBlob> problem;
    if (FAILED(D3DCompile(source.data(), source.size(), "rectangulos", nullptr, nullptr, "main", "gs_5_0",
            D3DCOMPILE_OPTIMIZATION_LEVEL1, 0, &code, &problem))) {
        why = "no compila: " + (problem != nullptr ? std::string(static_cast<const char*>(problem->GetBufferPointer())) : "");
        return false;
    }
    const auto* const made = static_cast<const std::uint8_t*>(code->GetBufferPointer());
    const std::vector<Placed> wanted = placed(part(dxil.data(), dxil.size(), "OSG1"), 32, 4);
    const std::vector<Placed> inputs = placed(part(made, code->GetBufferSize(), "ISGN"), 24, 0);
    const std::vector<Placed> outputs = placed(part(made, code->GetBufferSize(), "OSG5"), 28, 4);
    if (inputs != wanted) {
        why = "sus entradas caen en otros registros";
        return false;
    }
    if (outputs != wanted) {
        why = "sus salidas caen en otros registros";
        return false;
    }
    return true;
}

// Un contenedor con solo una firma de salida.
struct Wanted {
    const char* name;
    std::uint32_t index;
    std::uint32_t system;
    std::uint32_t type;
    std::uint32_t reg;
    std::uint8_t mask;
};

std::vector<std::uint8_t> container(const std::vector<Wanted>& elements)
{
    std::vector<std::uint8_t> signature(8 + 32 * elements.size());
    const auto put = [&](std::size_t at, std::uint32_t value) { std::memcpy(signature.data() + at, &value, 4); };
    put(0, static_cast<std::uint32_t>(elements.size()));
    put(4, 8);
    for (std::size_t index = 0; index < elements.size(); ++index) {
        const std::size_t at = 8 + 32 * index;
        put(at + 4, static_cast<std::uint32_t>(signature.size()));
        const std::size_t length = std::strlen(elements[index].name) + 1;
        signature.insert(signature.end(), elements[index].name, elements[index].name + length);
        put(at + 8, elements[index].index);
        put(at + 12, elements[index].system);
        put(at + 16, elements[index].type);
        put(at + 20, elements[index].reg);
        signature[at + 24] = elements[index].mask;
    }
    signature.resize((signature.size() + 3) & ~std::size_t{3});
    std::vector<std::uint8_t> out(36 + 8);
    std::memcpy(out.data(), "DXBC", 4);
    const std::uint32_t one = 1;
    const std::uint32_t at = 36;
    std::memcpy(out.data() + 28, &one, 4);
    std::memcpy(out.data() + 32, &at, 4);
    std::memcpy(out.data() + 36, "OSG1", 4);
    const std::uint32_t size = static_cast<std::uint32_t>(signature.size());
    std::memcpy(out.data() + 40, &size, 4);
    out.insert(out.end(), signature.begin(), signature.end());
    return out;
}

void test_made_up()
{
    // Posición, dos pares que comparten registro, un trío y un entero.
    const std::vector<std::uint8_t> shader = container({
        {"SV_Position", 0, 1, 3, 0, 0xf},
        {"TEXCOORD", 0, 0, 3, 1, 0x3},
        {"TEXCOORD", 1, 0, 3, 1, 0xc},
        {"TEXCOORD", 2, 0, 3, 2, 0x7},
        {"COLOR", 1, 0, 1, 3, 0x3},
    });
    std::string source;
    LT_CHECK(rectangle_stage_source(shader, source));
    LT_CHECK(source.find("    float4 e0 : SV_Position0;") != std::string::npos);
    // El trío deja un hueco: el siguiente registro de coma flotante toma otro modo.
    LT_CHECK(source.find("linear float2 e1 : TEXCOORD0;") != std::string::npos);
    LT_CHECK(source.find("linear float3 e3 : TEXCOORD2;") != std::string::npos);
    LT_CHECK(source.find("nointerpolation uint2 e4 : COLOR1;") != std::string::npos);
    // Los enteros no entran en la cuenta del cuarto vértice.
    LT_CHECK(source.find("f.e4 =") == std::string::npos);
    LT_CHECK(source.find("f.e3 = v[1].e3 + v[2].e3 - v[0].e3;") != std::string::npos);
    std::string why;
    LT_CHECK(links(shader, why));
    if (!why.empty()) {
        std::printf("  %s\n", why.c_str());
    }

    // Sin posición no hay rectángulo que completar.
    std::string none;
    LT_CHECK(!rectangle_stage_source(container({{"TEXCOORD", 0, 0, 3, 0, 0xf}}), none));
    LT_CHECK(!rectangle_stage_source(std::vector<std::uint8_t>(16), none));
}

void scan(const std::filesystem::path& folder)
{
    std::uint64_t total = 0;
    std::uint64_t linked = 0;
    std::vector<std::pair<std::string, std::uint64_t>> reasons;
    std::error_code failed;
    for (const auto& entry : std::filesystem::recursive_directory_iterator(folder, failed)) {
        if (!entry.is_regular_file()) {
            continue;
        }
        Translated shader;
        std::string reason;
        if (read_entry(entry.path(), shader, reason) != Found::translated || shader.stage != Stage::vs) {
            continue;
        }
        ++total;
        std::string why;
        if (links(shader.code, why)) {
            ++linked;
            continue;
        }
        why = why.substr(0, 60);
        const auto found = std::find_if(reasons.begin(), reasons.end(), [&](const auto& one) { return one.first == why; });
        if (found != reasons.end()) {
            ++found->second;
        } else {
            reasons.emplace_back(why, 1);
        }
    }
    std::printf("sombreadores de vértices: %llu; la etapa de rectángulos enlaza con %llu\n",
        static_cast<unsigned long long>(total), static_cast<unsigned long long>(linked));
    for (const auto& [why, count] : reasons) {
        std::printf("  %llu: %s\n", static_cast<unsigned long long>(count), why.c_str());
    }
}

} // namespace

int main(int argc, char** argv)
{
    test_made_up();
    if (argc > 1) {
        scan(argv[1]);
    }
    return lt_test::finish("rectangles");
}
