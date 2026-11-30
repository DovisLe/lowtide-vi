#include "lt/loader/address_plan.h"

#include <algorithm>

#include <windows.h>

namespace lt::loader {

const char* class_name(RangeClass cls)
{
    switch (cls) {
    case RangeClass::image:
        return "imagen";
    case RangeClass::code_zone:
        return "zona de código";
    case RangeClass::reserved:
        break;
    }
    return "reservada";
}

const char* backing_name(RangeBacking backing)
{
    switch (backing) {
    case RangeBacking::windows_image:
        return "fichero mapeado por Windows";
    case RangeBacking::private_memory:
        return "memoria de la capa";
    case RangeBacking::none:
        break;
    }
    return "sin memoria";
}

AddressPlan::~AddressPlan()
{
    for (const AddressRange& range : ranges_) {
        if (range.backing == RangeBacking::none) {
            VirtualFree(reinterpret_cast<void*>(range.begin), 0, MEM_RELEASE);
        }
    }
}

bool AddressPlan::reserve(std::string owner, RangeClass cls, std::uint64_t begin, std::uint64_t size, std::string& error)
{
    if (VirtualAlloc(reinterpret_cast<void*>(begin), static_cast<SIZE_T>(size), MEM_RESERVE, PAGE_NOACCESS) == nullptr) {
        error = "la zona que necesita '" + owner + "' ya está ocupada";
        return false;
    }
    insert(AddressRange{begin, size, std::move(owner), cls, RangeBacking::none});
    return true;
}

bool AddressPlan::release(std::uint64_t begin)
{
    const auto found = std::find_if(ranges_.begin(), ranges_.end(), [&](const AddressRange& range) {
        return range.begin == begin && range.backing == RangeBacking::none;
    });
    if (found == ranges_.end()) {
        return false;
    }
    VirtualFree(reinterpret_cast<void*>(begin), 0, MEM_RELEASE);
    ranges_.erase(found);
    return true;
}

void AddressPlan::record(std::string owner, RangeClass cls, RangeBacking backing, std::uint64_t begin, std::uint64_t size)
{
    insert(AddressRange{begin, size, std::move(owner), cls, backing});
}

void AddressPlan::forget(std::uint64_t begin)
{
    std::erase_if(ranges_, [&](const AddressRange& range) {
        return range.begin == begin && range.backing != RangeBacking::none;
    });
}

const AddressRange* AddressPlan::find(std::uint64_t address) const
{
    for (const AddressRange& range : ranges_) {
        if (address >= range.begin && address < range.end()) {
            return &range;
        }
    }
    return nullptr;
}

void AddressPlan::insert(AddressRange range)
{
    const auto at = std::upper_bound(ranges_.begin(), ranges_.end(), range.begin,
        [](std::uint64_t begin, const AddressRange& other) { return begin < other.begin; });
    ranges_.insert(at, std::move(range));
}

} // namespace lt::loader
