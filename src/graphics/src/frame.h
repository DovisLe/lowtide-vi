#pragma once

#include "object.h"

namespace lt::graphics {

// Métodos del dispositivo para el ritmo de fotogramas.
HRESULT WINAPI frame_set_interval(This device, This output, std::uint32_t length_us, std::uint32_t period,
    std::uint32_t flags);
HRESULT WINAPI frame_schedule(This device, std::uint32_t kind, std::uint32_t offset, const void* list,
    std::uint32_t flags);
HRESULT WINAPI frame_wait(This device, std::uint32_t kind, std::uint32_t timeout_ms, const void* list,
    std::uint32_t flags, std::uint64_t* token);
HRESULT WINAPI frame_statistics(This device, std::uint64_t token, std::uint32_t kinds, std::uint32_t* count,
    void* out);

// Fotogramas empezados hasta ahora.
std::uint64_t frames_begun();

} // namespace lt::graphics
