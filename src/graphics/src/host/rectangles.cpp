// La etapa que completa los rectángulos de la consola.
//
// La consola dibuja un rectángulo con tres vértices, tres de sus esquinas, y continúa
// cada salida del sombreador de vértices hasta la cuarta. PC no tiene esa forma: el
// dibujo sale como triángulos y, detrás del sombreador de vértices traducido, una etapa
// de geometría recibe cada rectángulo como un triángulo y emite los dos que lo llenan.
// Así las cuentas de vértices, los índices y los argumentos indirectos siguen siendo los
// del juego.
//
// Cuál de los tres vértices es la esquina que está entre los otros dos varía: es el que
// comparte x con uno e y con el otro. El cuarto vértice queda enfrente: para la posición
// y para toda salida de coma flotante, la suma de los otros dos menos la esquina. Los
// valores enteros son los del primer vértice. Tres vértices que no son esquinas así (o
// con w distintas) se quedan en el triángulo que forman.
//
// El método es el de la capa de referencia (`crates/victory-shader/src/emit/rect.rs`);
// allí se escribe el programa binario directamente y aquí su texto, que compila el
// compilador de Direct3D. Las entradas y salidas son las salidas del sombreador de
// vértices, en su orden y con sus tipos, para que enlace con él y con el de píxeles.
#include "pipelines.h"

#include <algorithm>
#include <bit>
#include <cstring>

namespace lt::graphics::host {

namespace {

struct Element {
    std::string semantic;
    std::uint32_t type = 0; // 1 entero sin signo, 2 entero, 3 coma flotante
    std::uint32_t columns = 0;
    std::uint32_t reg = 0;
    bool system = false; // un valor de sistema: va solo en su registro
    bool position = false;
};

std::uint32_t word(std::span<const std::uint8_t> bytes, std::size_t at)
{
    std::uint32_t out = 0;
    if (at + 4 <= bytes.size()) {
        std::memcpy(&out, bytes.data() + at, 4);
    }
    return out;
}

// La parte `name` de un contenedor de sombreador.
std::span<const std::uint8_t> part(std::span<const std::uint8_t> container, const char* name)
{
    constexpr std::size_t count_at = 28;
    constexpr std::size_t offsets_at = 32;
    if (container.size() < offsets_at || std::memcmp(container.data(), "DXBC", 4) != 0) {
        return {};
    }
    const std::uint32_t count = word(container, count_at);
    for (std::uint32_t index = 0; index < count && index < 64; ++index) {
        const std::size_t at = word(container, offsets_at + 4 * index);
        if (at + 8 > container.size()) {
            return {};
        }
        const std::size_t size = word(container, at + 4);
        if (std::memcmp(container.data() + at, name, 4) == 0 && at + 8 + size <= container.size()) {
            return container.subspan(at + 8, size);
        }
    }
    return {};
}

// Los elementos de una firma: cuenta, dónde empiezan y, por elemento (32 bytes),
// corriente, nombre, índice, valor de sistema, tipo, registro y máscara.
bool signature(std::span<const std::uint8_t> bytes, std::vector<Element>& out)
{
    constexpr std::size_t each = 32;
    const std::uint32_t count = word(bytes, 0);
    const std::size_t first = word(bytes, 4);
    if (count == 0 || count > 32 || first + count * each > bytes.size()) {
        return false;
    }
    for (std::uint32_t index = 0; index < count; ++index) {
        const std::size_t at = first + index * each;
        const std::size_t name_at = word(bytes, at + 4);
        const std::uint32_t mask = bytes[at + 24];
        Element element;
        element.type = word(bytes, at + 16);
        element.columns = static_cast<std::uint32_t>(std::popcount(mask));
        if (word(bytes, at) != 0 || name_at >= bytes.size() || element.type < 1 || element.type > 3 ||
            element.columns == 0 || word(bytes, at + 20) == ~0u) {
            return false;
        }
        const char* const name = reinterpret_cast<const char*>(bytes.data() + name_at);
        const std::size_t length = strnlen(name, bytes.size() - name_at);
        if (length == 0 || length == bytes.size() - name_at) {
            return false;
        }
        for (std::size_t letter = 0; letter < length; ++letter) {
            const char c = name[letter];
            if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')) {
                return false;
            }
        }
        element.semantic = std::string(name, length) + std::to_string(word(bytes, at + 8));
        constexpr std::uint32_t system_position = 1;
        element.reg = word(bytes, at + 20);
        element.system = word(bytes, at + 12) != 0;
        element.position = word(bytes, at + 12) == system_position && element.type == 3 && element.columns == 4;
        out.push_back(std::move(element));
    }
    return true;
}

} // namespace

bool rectangle_stage_source(std::span<const std::uint8_t> dxil, std::string& source)
{
    std::vector<Element> elements;
    if (!signature(part(dxil, "OSG1"), elements)) {
        return false;
    }
    int position = -1;
    for (std::size_t index = 0; index < elements.size(); ++index) {
        if (elements[index].position && position < 0) {
            position = static_cast<int>(index);
        }
    }
    if (position < 0) {
        return false;
    }
    const auto field = [](std::size_t index) { return "e" + std::to_string(index); };

    // El compilador de PC mete un elemento pequeño en el hueco que haya dejado un
    // registro anterior, y el de la consola no: los registros no coincidirían. Solo
    // junta elementos con el mismo modo de interpolación, y ese modo no forma parte de
    // la firma (el sombreador de píxeles interpola con el suyo): a cada registro se le
    // da un modo que ningún registro anterior con hueco tenga.
    constexpr const char* modes[] = {"linear", "centroid", "noperspective", "noperspective centroid", "sample",
        "noperspective sample"};
    constexpr std::size_t mode_count = sizeof(modes) / sizeof(modes[0]);
    std::vector<std::size_t> mode_of(elements.size(), 0);
    std::uint32_t largest_gap[mode_count] = {};
    for (std::size_t index = 0; index < elements.size();) {
        std::size_t next = index;
        std::uint32_t used = 0;
        std::uint32_t smallest = 4;
        while (next < elements.size() && elements[next].reg == elements[index].reg) {
            used += elements[next].columns;
            smallest = std::min(smallest, elements[next].columns);
            ++next;
        }
        if (elements[index].type == 3 && !elements[index].system) {
            std::size_t mode = 0;
            while (mode + 1 < mode_count && largest_gap[mode] >= smallest) {
                ++mode;
            }
            std::fill(mode_of.begin() + static_cast<std::ptrdiff_t>(index), mode_of.begin() + static_cast<std::ptrdiff_t>(next),
                mode);
            largest_gap[mode] = std::max(largest_gap[mode], used < 4 ? 4 - used : 0);
        }
        index = next;
    }

    std::string text = "struct V {\n";
    for (std::size_t index = 0; index < elements.size(); ++index) {
        const Element& element = elements[index];
        const char* const base = element.type == 3 ? "float" : element.type == 1 ? "uint" : "int";
        text += element.type != 3 ? "    nointerpolation "
                : element.system  ? "    "
                                  : "    " + std::string(modes[mode_of[index]]) + " ";
        text += base;
        if (element.columns > 1) {
            text += std::to_string(element.columns);
        }
        text += " " + field(index) + " : " + element.semantic + ";\n";
    }
    text += "};\n"
            "[maxvertexcount(6)]\n"
            "void main(triangle V v[3], inout TriangleStream<V> o)\n"
            "{\n";
    const std::string p = field(static_cast<std::size_t>(position));
    text += "    float4 a = v[0]." + p + ";\n    float4 b = v[1]." + p + ";\n    float4 c = v[2]." + p + ";\n";
    text += "    bool plain = a.w > 0 && b.w == a.w && c.w == a.w && !(a.x == b.x && a.y == b.y) &&\n"
            "        !(a.x == c.x && a.y == c.y) && !(b.x == c.x && b.y == c.y);\n"
            "    bool c0 = plain && ((a.x == b.x && a.y == c.y) || (a.x == c.x && a.y == b.y));\n"
            "    bool c1 = plain && !c0 && ((b.x == c.x && b.y == a.y) || (b.x == a.x && b.y == c.y));\n"
            "    bool c2 = plain && !c0 && !c1 && ((c.x == a.x && c.y == b.y) || (c.x == b.x && c.y == a.y));\n"
            "    V f = v[0];\n";
    // El cuarto vértice, según cuál sea la esquina: (suma de estos dos) menos (este).
    const int corners[3][3] = {{1, 2, 0}, {2, 0, 1}, {0, 1, 2}};
    for (int corner = 0; corner < 3; ++corner) {
        text += std::string(corner == 0 ? "    if" : "    else if") + " (c" + std::to_string(corner) + ") {\n";
        for (std::size_t index = 0; index < elements.size(); ++index) {
            if (elements[index].type != 3) {
                continue;
            }
            const std::string name = field(index);
            text += "        f." + name + " = v[" + std::to_string(corners[corner][0]) + "]." + name + " + v[" +
                    std::to_string(corners[corner][1]) + "]." + name + " - v[" + std::to_string(corners[corner][2]) + "]." +
                    name + ";\n";
        }
        text += "    }\n";
    }
    // Los dos triángulos empiezan por el primer vértice. Esquina el primero: (0, 1, 4º)
    // y (0, 4º, 2). El segundo: (0, 1, 2) y (0, 2, 4º). El tercero: (0, 1, 2) y (0, 4º, 1).
    text += "    V third = v[2];\n"
            "    if (c0) { third = f; }\n"
            "    V fifth = f;\n"
            "    if (c1) { fifth = v[2]; }\n"
            "    V sixth = v[1];\n"
            "    if (c0) { sixth = v[2]; }\n"
            "    if (c1) { sixth = f; }\n"
            "    o.Append(v[0]);\n"
            "    o.Append(v[1]);\n"
            "    o.Append(third);\n"
            "    o.RestartStrip();\n"
            "    o.Append(v[0]);\n"
            "    o.Append(fifth);\n"
            "    o.Append(sixth);\n"
            "    o.RestartStrip();\n"
            "}\n";
    source = std::move(text);
    return true;
}

} // namespace lt::graphics::host
