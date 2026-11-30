// Solo en la variante lt_fixture_title_noload: dos importaciones de una biblioteca
// que no existe, para probar un cargador frente a importaciones sin resolver.
#include "fixture.h"

extern "C" {

__declspec(dllimport) std::uint32_t fx_absent_query(std::uint32_t selector);
__declspec(dllimport) void fx_absent_notify(const char* message);

// Exportada para que el enlazador conserve la función y, con ella, las importaciones.
__declspec(dllexport) LT_FX_NOINLINE std::uint32_t fx_absent_probe(std::uint32_t selector)
{
    fx_absent_notify("lt-fixture");
    return fx_absent_query(selector);
}

}  // extern "C"
