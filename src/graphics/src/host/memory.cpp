#include "memory.h"

#include <atomic>
#include <cstdio>
#include <cstring>

#include <windows.h>

namespace lt::graphics::host {

namespace {

using Microsoft::WRL::ComPtr;

std::atomic<Locator> g_locator{nullptr};

constexpr std::uint64_t block_size = 4ull << 20;
constexpr std::uint64_t align = 512; // lo que piden las copias a texturas; a las constantes les basta 256

D3D12_RESOURCE_DESC buffer_description(std::uint64_t size, D3D12_RESOURCE_FLAGS flags)
{
    D3D12_RESOURCE_DESC description{};
    description.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    description.Width = size;
    description.Height = 1;
    description.DepthOrArraySize = 1;
    description.MipLevels = 1;
    description.SampleDesc.Count = 1;
    description.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    description.Flags = flags;
    return description;
}

// Copia memoria del juego que puede no estar: falso si al leerla salta una excepción.
bool copy_guarded(void* to, const void* from, std::size_t size)
{
    __try {
        std::memcpy(to, from, size);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

double now_ms()
{
    LARGE_INTEGER count;
    LARGE_INTEGER rate;
    QueryPerformanceCounter(&count);
    QueryPerformanceFrequency(&rate);
    return 1000.0 * static_cast<double>(count.QuadPart) / static_cast<double>(rate.QuadPart);
}

} // namespace

void set_locator(Locator locator)
{
    g_locator.store(locator, std::memory_order_release);
}

void CardMemory::start(ID3D12Device* device)
{
    device_ = device;
    device_.As(&device3_);
}

void CardMemory::stop()
{
    lots_.clear();
    blocks_.clear();
    block_ = 0;
    block_used_ = 0;
    device3_.Reset();
    device_.Reset();
}

CardMemory::Lot* CardMemory::lot_for(const Located& where)
{
    const auto found = lots_.find(where.lot);
    if (found != lots_.end()) {
        return found->second.failed ? nullptr : &found->second;
    }
    Lot& lot = lots_[where.lot];
    lot.failed = true;
    if (device3_ == nullptr || !where.openable || where.section == nullptr) {
        ++lots_failed_;
        return nullptr;
    }
    const double before = now_ms();
    if (FAILED(device3_->OpenExistingHeapFromFileMapping(static_cast<HANDLE>(where.section), IID_PPV_ARGS(&lot.heap)))) {
        ++lots_failed_;
        return nullptr;
    }
    // Un solo búfer sobre el lote entero: cualquier dirección del juego dentro del lote
    // es la del búfer más su posición. Entre adaptadores (lo exige este tipo de montón)
    // y con escritura desde sombreadores.
    const D3D12_RESOURCE_DESC description = buffer_description(lot.heap->GetDesc().SizeInBytes,
        D3D12_RESOURCE_FLAG_ALLOW_CROSS_ADAPTER | D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    if (FAILED(device_->CreatePlacedResource(lot.heap.Get(), 0, &description, D3D12_RESOURCE_STATE_COMMON, nullptr,
            IID_PPV_ARGS(&lot.buffer)))) {
        lot.heap.Reset();
        ++lots_failed_;
        return nullptr;
    }
    lot.address = lot.buffer->GetGPUVirtualAddress();
    lot.failed = false;
    ++lots_opened_;
    lot_bytes_ += description.Width;
    lot_ms_ += now_ms() - before;
    return &lot;
}

bool CardMemory::take(std::uint64_t size, Place& out, void*& mapped)
{
    const std::uint64_t rounded = (size + align - 1) & ~(align - 1);
    while (true) {
        if (block_ < blocks_.size() && block_used_ + rounded <= blocks_[block_].size) {
            Block& block = blocks_[block_];
            out.buffer = block.buffer.Get();
            out.offset = block_used_;
            out.address = block.address + block_used_;
            out.in_place = false;
            mapped = block.mapped + block_used_;
            block_used_ += rounded;
            return true;
        }
        if (block_ + 1 < blocks_.size() && rounded <= blocks_[block_ + 1].size) {
            ++block_;
            block_used_ = 0;
            continue;
        }
        Block block;
        block.size = rounded > block_size ? rounded : block_size;
        D3D12_HEAP_PROPERTIES heap{};
        heap.Type = D3D12_HEAP_TYPE_UPLOAD;
        const D3D12_RESOURCE_DESC description = buffer_description(block.size, D3D12_RESOURCE_FLAG_NONE);
        void* at = nullptr;
        if (device_ == nullptr ||
            FAILED(device_->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &description, D3D12_RESOURCE_STATE_GENERIC_READ,
                nullptr, IID_PPV_ARGS(&block.buffer))) ||
            FAILED(block.buffer->Map(0, nullptr, &at))) {
            return false;
        }
        block.mapped = static_cast<std::uint8_t*>(at);
        block.address = block.buffer->GetGPUVirtualAddress();
        block_bytes_ += block.size;
        // El bloque nuevo va justo detrás del actual, para seguir repartiendo de él.
        const std::size_t position = blocks_.empty() ? 0 : block_ + 1;
        blocks_.insert(blocks_.begin() + static_cast<std::ptrdiff_t>(position), std::move(block));
        block_ = position;
        block_used_ = 0;
    }
}

bool CardMemory::view(std::uint64_t address, std::uint64_t size, Place& out)
{
    if (address == 0 || size == 0) {
        return false;
    }
    const Locator locator = g_locator.load(std::memory_order_acquire);
    Located where;
    const bool located = locator != nullptr && locator(address, where);
    if (located && where.run >= size) {
        if (Lot* lot = lot_for(where)) {
            out.buffer = lot->buffer.Get();
            out.offset = where.offset;
            out.address = lot->address + where.offset;
            out.in_place = true;
            ++views_in_place_;
            bytes_in_place_ += size;
            return true;
        }
        ++copied_not_openable_;
    } else if (located) {
        ++copied_split_;
    } else {
        ++copied_no_lot_;
    }
    void* mapped = nullptr;
    if (!take(size, out, mapped) || !copy_guarded(mapped, reinterpret_cast<const void*>(address), static_cast<std::size_t>(size))) {
        ++views_unreadable_;
        return false;
    }
    ++views_copied_;
    bytes_copied_ += size;
    return true;
}

bool CardMemory::copy(std::uint64_t address, std::uint64_t size, Place& out, std::uint64_t multiple)
{
    void* mapped = nullptr;
    if (address == 0 || size == 0 || multiple == 0 || !take(size + multiple, out, mapped)) {
        ++views_unreadable_;
        return false;
    }
    const std::uint64_t skip = (multiple - out.offset % multiple) % multiple;
    out.offset += skip;
    out.address += skip;
    if (!copy_guarded(static_cast<std::uint8_t*>(mapped) + skip, reinterpret_cast<const void*>(address),
            static_cast<std::size_t>(size))) {
        ++views_unreadable_;
        return false;
    }
    ++views_copied_;
    ++copied_unaligned_;
    bytes_copied_ += size;
    return true;
}

bool CardMemory::scratch(std::uint64_t size, Place& out, void*& mapped)
{
    return size != 0 && take(size, out, mapped);
}

void CardMemory::finished()
{
    block_ = 0;
    block_used_ = 0;
}

std::vector<std::string> CardMemory::summary() const
{
    std::vector<std::string> out;
    if (views_in_place_ + views_copied_ + views_unreadable_ == 0) {
        return out;
    }
    char text[400];
    std::snprintf(text, sizeof(text),
        "tarjeta, memoria del juego leída en su sitio: %llu veces (%llu MiB nombrados); %llu lotes abiertos (%llu MiB, %.0f ms), %llu "
        "que no se pudieron abrir",
        static_cast<unsigned long long>(views_in_place_), static_cast<unsigned long long>(bytes_in_place_ >> 20),
        static_cast<unsigned long long>(lots_opened_), static_cast<unsigned long long>(lot_bytes_ >> 20), lot_ms_,
        static_cast<unsigned long long>(lots_failed_));
    out.emplace_back(text);
    std::snprintf(text, sizeof(text),
        "tarjeta, memoria del juego copiada de paso: %llu veces (%llu KiB): %llu constantes mal alineadas para PC, %llu por no "
        "estar en un lote, %llu por no ir seguida en el lote, %llu por lote sin abrir; ilegible %llu veces; búferes de paso, %llu MiB",
        static_cast<unsigned long long>(views_copied_), static_cast<unsigned long long>(bytes_copied_ >> 10),
        static_cast<unsigned long long>(copied_unaligned_), static_cast<unsigned long long>(copied_no_lot_),
        static_cast<unsigned long long>(copied_split_),
        static_cast<unsigned long long>(copied_not_openable_), static_cast<unsigned long long>(views_unreadable_),
        static_cast<unsigned long long>(block_bytes_ >> 20));
    out.emplace_back(text);
    return out;
}

} // namespace lt::graphics::host
