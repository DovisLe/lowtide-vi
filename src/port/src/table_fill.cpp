#include "table_fill.h"

#include <cstring>

namespace lt::port {

namespace {

template <typename T>
T read(const std::uint8_t* at)
{
    T value;
    std::memcpy(&value, at, sizeof(T));
    return value;
}

} // namespace

bool read_table_fill(const Layout& layout, TableFill& fill, TableFillPlaces& places, std::string& error)
{
    Reader take(layout, error);
    take("ctx.list_block", fill.list_block)("table.entries", fill.entries)("entry.slot_mask", fill.slot_mask)(
        "entry.shape_shift", fill.shape_shift)("entry.shape_mask", fill.shape_mask)("entry.shape_flag",
        fill.shape_flag)("entry.position_shift", fill.position_shift)("entry.position_mask", fill.position_mask);
    static const char* const group_names[3] = {"a", "b", "c"};
    for (int index = 0; take.ok() && index < 3; ++index) {
        const std::string name = group_names[index];
        FillGroup& group = fill.groups[index];
        take("table.count_" + name, group.count)("ctx.slots_" + name, group.slots)("object_" + name + ".view",
            group.view)("image.null_" + name, places.null_at[index])("image.nulls_" + name, group.nulls);
        // Las marcas de pendiente y su función son opcionales: el grupo segundo no las tiene.
        if (take.ok() && take.has("ctx.slots_" + name + "_pending") && take.has("image.slot_resolve_" + name)) {
            take("ctx.slots_" + name + "_pending", group.pending)("image.slot_resolve_" + name,
                places.resolve_at[index]);
        }
    }
    return take.ok();
}

std::uint64_t compose(const TableFill& fill, std::uint8_t* block, const std::uint8_t* table,
    std::uint8_t* destination, bool resolve, std::uint64_t* entries_out)
{
    std::uint8_t* context = block - fill.list_block;
    const std::uint8_t* entry = table + fill.entries;
    std::uint64_t unresolved = 0;
    std::uint64_t entries = 0;
    for (const FillGroup& group : fill.groups) {
        const std::uint8_t count = table[group.count];
        for (std::uint8_t index = 0; index < count; ++index, entry += 4, ++entries) {
            std::uint32_t word = read<std::uint32_t>(entry);
            const std::uint64_t slot = word & fill.slot_mask;
            std::uint8_t* held_at = context + group.slots + slot * 8;
            std::uint8_t* object = read<std::uint8_t*>(held_at);
            if (group.pending != 0) {
                std::uint8_t* pending_at = context + group.pending + slot * 2;
                if (read<std::uint16_t>(pending_at) != 0) {
                    if (!resolve) {
                        ++unresolved;
                        continue;
                    }
                    const std::uint16_t clear = 0;
                    std::memcpy(pending_at, &clear, sizeof(clear));
                    object = group.resolve(context, slot, object);
                    std::memcpy(held_at, &object, sizeof(object));
                    word = read<std::uint32_t>(entry);
                }
            }
            const std::uint8_t* descriptor = nullptr;
            if (object != nullptr) {
                descriptor = read<const std::uint8_t*>(object + group.view);
            } else {
                std::uint64_t shape = 0;
                if (group.nulls > 1) {
                    shape = (word & fill.shape_flag) != 0 ? group.nulls - 1
                                                          : (word >> fill.shape_shift) & fill.shape_mask;
                }
                descriptor = read<const std::uint8_t*>(group.null + shape * 8);
            }
            const std::uint64_t position = (word >> fill.position_shift) & fill.position_mask;
            std::memcpy(destination + position * descriptor_bytes, descriptor, descriptor_bytes);
        }
    }
    if (entries_out != nullptr) {
        *entries_out = entries;
    }
    return unresolved;
}

void compare_fill(const TableFill& fill, std::uint8_t* block, const std::uint8_t* table,
    const std::uint8_t* destination, FillCounts& counts)
{
    thread_local std::uint8_t scratch[(1 << 10) * descriptor_bytes];
    if (fill.position_mask >= (1 << 10)) {
        return;
    }
    std::uint64_t entries = 0;
    const std::uint64_t unresolved = compose(fill, block, table, scratch, false, &entries);
    counts.still_pending.fetch_add(unresolved, std::memory_order_relaxed);
    counts.entries.fetch_add(entries, std::memory_order_relaxed);
    const std::uint8_t* context = block - fill.list_block;
    const std::uint8_t* entry = table + fill.entries;
    for (std::size_t group_index = 0; group_index < 3; ++group_index) {
        const FillGroup& group = fill.groups[group_index];
        const std::uint8_t count = table[group.count];
        for (std::uint8_t index = 0; index < count; ++index, entry += 4) {
            const std::uint32_t word = read<std::uint32_t>(entry);
            const std::uint64_t slot = word & fill.slot_mask;
            if (group.pending != 0 && read<std::uint16_t>(context + group.pending + slot * 2) != 0) {
                continue; // no se pudo componer: ya está contada
            }
            const std::uint64_t at = ((word >> fill.position_shift) & fill.position_mask) * descriptor_bytes;
            if (std::memcmp(destination + at, scratch + at, descriptor_bytes) == 0) {
                counts.same.fetch_add(1, std::memory_order_relaxed);
            } else {
                counts.different.fetch_add(1, std::memory_order_relaxed);
                std::uint64_t none = ~0ull;
                counts.first_difference.compare_exchange_strong(none,
                    static_cast<std::uint64_t>(group_index) << 32 | slot);
            }
        }
    }
}

} // namespace lt::port
