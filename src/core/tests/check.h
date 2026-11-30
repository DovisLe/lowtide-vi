#pragma once

// Comprobaciones mínimas para las pruebas: sin marco, cada fallo se imprime con su
// sitio y el ejecutable devuelve distinto de cero si hubo alguno.

#include <cstdio>
#include <sstream>
#include <string>
#include <string_view>

namespace lt_test {

inline int g_checks = 0;
inline int g_failures = 0;

// Solo el nombre del fichero: la ruta completa depende de la máquina que compila.
inline std::string_view base_name(std::string_view path) {
    const std::size_t slash = path.find_last_of("/\\");
    return slash == std::string_view::npos ? path : path.substr(slash + 1);
}

inline void fail(const char* file, int line, const std::string& what) {
    ++g_failures;
    const std::string_view name = base_name(file);
    std::printf("FAIL %.*s:%d: %s\n", static_cast<int>(name.size()), name.data(), line,
                what.c_str());
}

template <class A, class B>
void check_equal(const char* file, int line, const char* a_text, const char* b_text, const A& a,
                 const B& b) {
    ++g_checks;
    if (a == b) {
        return;
    }
    std::ostringstream message;
    message << a_text << " == " << b_text << "  (left: " << a << ", right: " << b << ")";
    fail(file, line, message.str());
}

inline void check_true(const char* file, int line, const char* text, bool value) {
    ++g_checks;
    if (!value) {
        fail(file, line, text);
    }
}

inline bool contains(std::string_view haystack, std::string_view needle) {
    return haystack.find(needle) != std::string_view::npos;
}

inline int finish(const char* suite) {
    if (g_failures == 0) {
        std::printf("%s: OK (%d checks)\n", suite, g_checks);
        return 0;
    }
    std::printf("%s: FAILED (%d of %d checks)\n", suite, g_failures, g_checks);
    return 1;
}

}  // namespace lt_test

#define LT_CHECK(condition) \
    ::lt_test::check_true(__FILE__, __LINE__, #condition, static_cast<bool>(condition))

#define LT_CHECK_EQ(a, b) ::lt_test::check_equal(__FILE__, __LINE__, #a, #b, (a), (b))
