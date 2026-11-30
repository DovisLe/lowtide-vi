// Excepciones estructuradas. Van en su propio archivo porque una función con __try
// no puede contener objetos de C++ que necesiten desenrollado.
#include "fixture.h"

#include <windows.h>

namespace lt::fixture {

extern "C" {

LT_FX_NOINLINE std::uint32_t fx_seh_fault(std::uint32_t mode)
{
    if (mode == kSehModeAccessViolation) {
        // Lectura por un puntero nulo que el compilador no puede dar por conocida.
        volatile std::uint32_t* const absent = nullptr;
        return *absent;
    }
    if (mode == kSehModeRaise) {
        RaiseException(kSehCustomCode, 0, 0, nullptr);
    }
    return 7;
}

LT_FX_NOINLINE int fx_seh_filter(std::uint32_t code, std::uint32_t* seen_code)
{
    *seen_code = code;
    const bool ours = code == static_cast<std::uint32_t>(EXCEPTION_ACCESS_VIOLATION)
        || code == kSehCustomCode;
    return ours ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH;
}

LT_FX_NOINLINE std::uint32_t fx_seh_guard(std::uint32_t mode, std::uint32_t* seen_code)
{
    std::uint32_t result = 0;
    __try {
        result = fx_seh_fault(mode);
    } __except (fx_seh_filter(GetExceptionCode(), seen_code)) {
        result = kSehHandled;
    }
    return result;
}

}  // extern "C"

}  // namespace lt::fixture
