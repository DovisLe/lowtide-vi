#include "lt/titledb/symbolize.h"

#include <algorithm>

#include "bytes.h"

namespace lt::titledb {

namespace {

using detail::hex;

constexpr std::string_view unnamed_prefix = "fn_";

} // namespace

Symbolizer::Symbolizer(const TitleDb& db, const NameTable* names)
    : db_(db)
    , names_(names)
{
    exports_by_rva_.reserve(db.exports.size());
    for (const PeExport& item : db.exports) {
        // Un reenvío no es código de esta imagen, y una exportación sin nombre no ayuda.
        if (item.forwarder.empty() && !item.name.empty()) {
            exports_by_rva_.push_back(&item);
        }
    }
    // Estable: de dos exportaciones de la misma dirección gana la de ordinal más bajo.
    std::stable_sort(exports_by_rva_.begin(), exports_by_rva_.end(),
        [](const PeExport* a, const PeExport* b) { return a->rva < b->rva; });

    imports_by_slot_.reserve(db.imports.size());
    for (const PeImport& item : db.imports) {
        imports_by_slot_.push_back(&item);
    }
    std::stable_sort(imports_by_slot_.begin(), imports_by_slot_.end(),
        [](const PeImport* a, const PeImport* b) { return a->slot_rva < b->slot_rva; });
}

const PeExport* Symbolizer::export_at(std::uint32_t rva) const
{
    const auto it = std::lower_bound(exports_by_rva_.begin(), exports_by_rva_.end(), rva,
        [](const PeExport* item, std::uint32_t value) { return item->rva < value; });
    return it != exports_by_rva_.end() && (*it)->rva == rva ? *it : nullptr;
}

Resolved Symbolizer::resolve(std::uint32_t rva) const
{
    Resolved result;
    result.rva = rva;
    result.in_image = rva < db_.image_size;
    if (!result.in_image) {
        return result;
    }

    // Casilla de importación: la última que empieza en `rva` o antes, si la contiene.
    auto slot = std::upper_bound(imports_by_slot_.begin(), imports_by_slot_.end(), rva,
        [](std::uint32_t value, const PeImport* item) { return value < item->slot_rva; });
    if (slot != imports_by_slot_.begin()) {
        --slot;
        if (rva - (*slot)->slot_rva < 8) {
            result.import_slot = *slot;
        }
    }

    result.row = db_.find_containing(rva);
    if (result.row == nullptr) {
        // Una fila de tamaño cero no contiene nada, pero su inicio sigue siendo suyo.
        result.row = db_.find_start(rva);
    }
    if (result.row == nullptr) {
        // Una función hoja no figura en la tabla, pero puede estar exportada.
        result.exported = export_at(rva);
        return result;
    }
    result.offset = rva - result.row->rva;
    result.function = result.row->is_fragment() ? db_.find_start(result.row->parent) : result.row;
    if (result.function != nullptr) {
        result.name = names_ != nullptr ? names_->find_rva(result.function->rva) : nullptr;
        result.exported = export_at(result.function->rva);
    }
    return result;
}

std::string Symbolizer::function_name(std::uint32_t function_rva) const
{
    if (names_ != nullptr) {
        if (const NameEntry* entry = names_->find_rva(function_rva)) {
            return entry->name;
        }
    }
    if (const PeExport* item = export_at(function_rva)) {
        return item->name;
    }
    // Ocho dígitos sin el "0x" de hex().
    return std::string(unnamed_prefix) + hex(function_rva, 8).substr(2);
}

std::string Symbolizer::describe(std::uint32_t rva) const
{
    const Resolved found = resolve(rva);
    if (!found.in_image) {
        return "fuera de la imagen";
    }
    if (found.row == nullptr) {
        if (found.import_slot != nullptr) {
            const PeImport& item = *found.import_slot;
            std::string text = "imp:" + item.dll + "!";
            text += item.by_ordinal ? "#" + std::to_string(item.ordinal) : item.name;
            if (rva != item.slot_rva) {
                text += "+" + hex(rva - item.slot_rva);
            }
            return text;
        }
        if (found.exported != nullptr) {
            return found.exported->name;
        }
        return "imagen+" + hex(rva);
    }

    std::string text;
    if (found.function == nullptr) {
        // Fragmento cuyo padre no tiene fila: solo se puede decir de quién dice ser.
        text = function_name(found.row->parent) + "[frag " + hex(found.row->rva, 8) + ", sin padre]";
    } else if (found.function != found.row) {
        text = function_name(found.function->rva) + "[frag " + hex(found.row->rva, 8) + "]";
    } else {
        text = function_name(found.function->rva);
    }
    if (found.offset != 0) {
        text += "+" + hex(found.offset);
    }
    return text;
}

std::string Symbolizer::describe_address(std::uint64_t address) const
{
    std::uint32_t rva = 0;
    if (!address_to_rva(db_, address, rva)) {
        return "fuera de la imagen";
    }
    return describe(rva);
}

bool Symbolizer::address_of(std::string_view name, std::uint32_t& rva) const
{
    if (names_ != nullptr) {
        if (const NameEntry* entry = names_->find_name(name)) {
            rva = entry->rva;
            return true;
        }
    }
    for (const PeExport* item : exports_by_rva_) {
        // Un nombre puesto a mano en esa dirección tapa al exportado.
        if (item->name == name && (names_ == nullptr || names_->find_rva(item->rva) == nullptr)) {
            rva = item->rva;
            return true;
        }
    }
    if (name.size() == unnamed_prefix.size() + 8 && name.substr(0, unnamed_prefix.size()) == unnamed_prefix) {
        std::uint64_t value = 0;
        if (parse_hex_u64(name.substr(unnamed_prefix.size()), value)) {
            const FunctionRow* row = db_.find_start(static_cast<std::uint32_t>(value));
            if (row != nullptr && function_name(row->rva) == name) {
                rva = row->rva;
                return true;
            }
        }
    }
    return false;
}

} // namespace lt::titledb
