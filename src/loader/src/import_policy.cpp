#include "lt/loader/import_policy.h"

#include <algorithm>

#include "lt/titledb/files.h"

namespace lt::loader {

namespace {

std::string lower(std::string_view text)
{
    std::string out(text);
    std::transform(out.begin(), out.end(), out.begin(), [](char c) {
        return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
    });
    return out;
}

// Comparación con comodín '*', que vale por cualquier tramo.
bool matches(std::string_view pattern, std::string_view text)
{
    std::size_t p = 0;
    std::size_t t = 0;
    std::size_t star = std::string_view::npos;
    std::size_t mark = 0;
    while (t < text.size()) {
        if (p < pattern.size() && pattern[p] == '*') {
            star = p++;
            mark = t;
        } else if (p < pattern.size() && pattern[p] == text[t]) {
            ++p;
            ++t;
        } else if (star != std::string_view::npos) {
            p = star + 1;
            t = ++mark;
        } else {
            return false;
        }
    }
    while (p < pattern.size() && pattern[p] == '*') {
        ++p;
    }
    return p == pattern.size();
}

std::string_view trim(std::string_view text)
{
    while (!text.empty() && (text.front() == ' ' || text.front() == '\r')) {
        text.remove_prefix(1);
    }
    while (!text.empty() && (text.back() == ' ' || text.back() == '\r')) {
        text.remove_suffix(1);
    }
    return text;
}

} // namespace

const char* class_name(ImportClass cls)
{
    switch (cls) {
    case ImportClass::own:
        return "propia";
    case ImportClass::windows:
        return "windows";
    case ImportClass::title:
        return "juego";
    case ImportClass::denied:
        break;
    }
    return "denegada";
}

bool parse_class(std::string_view text, ImportClass& out)
{
    for (const ImportClass cls : {ImportClass::own, ImportClass::windows, ImportClass::title, ImportClass::denied}) {
        if (text == class_name(cls)) {
            out = cls;
            return true;
        }
    }
    return false;
}

std::string import_symbol(const titledb::PeImport& import)
{
    return import.by_ordinal ? "#" + std::to_string(import.ordinal) : import.name;
}

ImportPolicy ImportPolicy::defaults()
{
    ImportPolicy policy;
    const auto family = [&](const char* library, ImportClass cls) { policy.add(ImportRule{library, "", cls}); };
    // Biblioteca de C y de C++.
    family("api-ms-win-crt-*.dll", ImportClass::windows);
    family("ucrtbase.dll", ImportClass::windows);
    family("vcruntime140*.dll", ImportClass::windows);
    family("msvcp140*.dll", ImportClass::windows);
    // Núcleo de Windows y sus conjuntos de funciones.
    family("api-ms-win-*.dll", ImportClass::windows);
    family("ext-ms-win-*.dll", ImportClass::windows);
    family("kernel32.dll", ImportClass::windows);
    family("kernelbase.dll", ImportClass::windows);
    family("ntdll.dll", ImportClass::windows);
    // Escritorio.
    family("user32.dll", ImportClass::windows);
    family("advapi32.dll", ImportClass::windows);
    family("bcrypt.dll", ImportClass::windows);
    family("ole32.dll", ImportClass::windows);
    family("oleaut32.dll", ImportClass::windows);
    family("mfplat.dll", ImportClass::windows);
    family("mfreadwrite.dll", ImportClass::windows);
    // Red: fuera hasta que la capa decida qué hace con ella.
    family("ws2_32.dll", ImportClass::denied);
    family("winhttp.dll", ImportClass::denied);
    return policy;
}

void ImportPolicy::add(ImportRule rule)
{
    rule.library = lower(rule.library);
    if (rule.symbol == "*") {
        rule.symbol.clear();
    }
    rules_.push_back(std::move(rule));
}

bool ImportPolicy::load_file(const std::filesystem::path& path, std::string& error)
{
    std::error_code code;
    if (!std::filesystem::exists(path, code)) {
        return true;
    }
    std::vector<std::uint8_t> bytes;
    if (!titledb::read_file(path, bytes, error)) {
        return false;
    }
    const std::string_view text(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    std::size_t line_number = 0;
    std::size_t begin = 0;
    while (begin < text.size()) {
        std::size_t end = text.find('\n', begin);
        if (end == std::string_view::npos) {
            end = text.size();
        }
        const std::string_view line = trim(text.substr(begin, end - begin));
        begin = end + 1;
        ++line_number;
        if (line.empty() || line.front() == '#') {
            continue;
        }
        const std::size_t first = line.find('\t');
        const std::size_t second = first == std::string_view::npos ? first : line.find('\t', first + 1);
        ImportRule rule;
        if (second == std::string_view::npos || !parse_class(trim(line.substr(second + 1)), rule.cls)) {
            error = titledb::path_text(path) + ", línea " + std::to_string(line_number) +
                ": se esperaba biblioteca, símbolo y clase (propia, windows, juego o denegada)";
            return false;
        }
        rule.library = std::string(trim(line.substr(0, first)));
        rule.symbol = std::string(trim(line.substr(first + 1, second - first - 1)));
        add(std::move(rule));
    }
    return true;
}

bool ImportPolicy::classify(std::string_view library, std::string_view symbol, ImportClass& out) const
{
    const std::string name = lower(library);
    for (auto rule = rules_.rbegin(); rule != rules_.rend(); ++rule) {
        if ((rule->symbol.empty() || rule->symbol == symbol) && matches(rule->library, name)) {
            out = rule->cls;
            return true;
        }
    }
    return false;
}

} // namespace lt::loader
