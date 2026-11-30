#include "lt/core/config.h"

#include "check.h"

#include <cstdint>
#include <limits>
#include <string>
#include <vector>

#include <windows.h>

namespace {

// Fija una variable de entorno mientras viva y la borra al salir.
class ScopedEnv {
public:
    ScopedEnv(const wchar_t* name, const wchar_t* value) : name_(name) {
        SetEnvironmentVariableW(name_, value);
    }
    ~ScopedEnv() { SetEnvironmentVariableW(name_, nullptr); }

    ScopedEnv(const ScopedEnv&) = delete;
    ScopedEnv& operator=(const ScopedEnv&) = delete;

private:
    const wchar_t* name_;
};

void test_definition() {
    lt::ConfigRegistry registry;

    const lt::ConfigBool vsync = registry.define_bool("gfx.vsync", true, "Sincronía vertical");
    const lt::ConfigInt budget =
        registry.define_int("gfx.vram_budget", 6144, "Presupuesto en MiB", lt::ConfigMode::Hot);
    const lt::ConfigDouble scale = registry.define_double("gfx.scale", 0.5, "Escala interna");
    const lt::ConfigString backend = registry.define_string("gfx.backend", "null", "Motor");

    LT_CHECK(vsync.valid());
    LT_CHECK(budget.valid());
    LT_CHECK(scale.valid());
    LT_CHECK(backend.valid());

    LT_CHECK_EQ(vsync.get(), true);
    LT_CHECK_EQ(budget.get(), std::int64_t{6144});
    LT_CHECK_EQ(scale.get(), 0.5);
    LT_CHECK_EQ(backend.get(), std::string("null"));

    // Misma definición otra vez: la misma asa, y manda el primer valor por defecto.
    const lt::ConfigInt again = registry.define_int("gfx.vram_budget", 1, "Otro texto");
    LT_CHECK(again == budget);
    LT_CHECK_EQ(again.get(), std::int64_t{6144});
    LT_CHECK(registry.definition_errors().empty());

    LT_CHECK_EQ(lt::ConfigRegistry::env_name("gfx.vram_budget"),
                std::string("LOWTIDE_GFX_VRAM_BUDGET"));

    const std::vector<lt::ConfigVarInfo> all = registry.list();
    LT_CHECK_EQ(all.size(), std::size_t{4});
    if (all.size() == 4) {
        // Ordenadas por nombre.
        LT_CHECK_EQ(all[0].name, std::string("gfx.backend"));
        LT_CHECK_EQ(all[1].name, std::string("gfx.scale"));
        LT_CHECK_EQ(all[2].name, std::string("gfx.vram_budget"));
        LT_CHECK_EQ(all[3].name, std::string("gfx.vsync"));
        LT_CHECK(all[2].type == lt::ConfigType::Int);
        LT_CHECK(all[2].mode == lt::ConfigMode::Hot);
        LT_CHECK_EQ(all[2].env_name, std::string("LOWTIDE_GFX_VRAM_BUDGET"));
        LT_CHECK_EQ(lt::format_config_value(all[2].default_value), std::string("6144"));
    }
}

void test_definition_errors() {
    lt::ConfigRegistry registry;

    LT_CHECK(!registry.define_bool("", false, "").valid());
    LT_CHECK(!registry.define_bool("1abc", false, "").valid());
    LT_CHECK(!registry.define_bool("con espacio", false, "").valid());
    LT_CHECK(!registry.define_bool("gfx-vsync", false, "").valid());
    LT_CHECK_EQ(registry.definition_errors().size(), std::size_t{4});

    LT_CHECK(registry.define_int("a.b", 1, "").valid());
    // Mismo nombre con otro tipo.
    LT_CHECK(!registry.define_bool("a.b", false, "").valid());
    // Nombre distinto que cae en la misma variable de entorno (LOWTIDE_A_B).
    LT_CHECK(!registry.define_int("a_b", 2, "").valid());
    LT_CHECK(!registry.define_int("A.B", 3, "").valid());

    const std::vector<std::string> errors = registry.definition_errors();
    LT_CHECK_EQ(errors.size(), std::size_t{7});
    if (errors.size() == 7) {
        LT_CHECK(lt_test::contains(errors[4], "'a.b'"));
        LT_CHECK(lt_test::contains(errors[5], "LOWTIDE_A_B"));
    }
    LT_CHECK_EQ(registry.list().size(), std::size_t{1});

    // Un asa inválida no rompe: devuelve el valor nulo y rechaza la escritura.
    const lt::ConfigInt invalid;
    LT_CHECK_EQ(invalid.get(), std::int64_t{0});
    LT_CHECK(invalid.set(5).error == lt::ConfigError::InvalidHandle);
    const lt::ConfigString invalid_text;
    LT_CHECK_EQ(invalid_text.get(), std::string());
}

void test_text_parsing() {
    lt::ConfigRegistry registry;
    const lt::ConfigBool flag = registry.define_bool("flag", false, "");
    const lt::ConfigInt number = registry.define_int("number", 0, "");
    const lt::ConfigDouble real = registry.define_double("real", 0.0, "");
    const lt::ConfigString text = registry.define_string("text", "", "");

    for (const char* yes : {"true", "TRUE", "1", "on", "Yes", "  true  "}) {
        LT_CHECK(registry.set_text("flag", "false").ok());
        LT_CHECK(registry.set_text("flag", yes).ok());
        LT_CHECK_EQ(flag.get(), true);
    }
    for (const char* no : {"false", "0", "OFF", "no"}) {
        LT_CHECK(registry.set_text("flag", "true").ok());
        LT_CHECK(registry.set_text("flag", no).ok());
        LT_CHECK_EQ(flag.get(), false);
    }
    for (const char* bad : {"", "2", "si", "truee", "t"}) {
        LT_CHECK(registry.set_text("flag", bad).error == lt::ConfigError::BadValue);
    }

    LT_CHECK(registry.set_text("number", "42").ok());
    LT_CHECK_EQ(number.get(), std::int64_t{42});
    LT_CHECK(registry.set_text("number", " -17 ").ok());
    LT_CHECK_EQ(number.get(), std::int64_t{-17});
    LT_CHECK(registry.set_text("number", "+0x1F").ok());
    LT_CHECK_EQ(number.get(), std::int64_t{31});
    LT_CHECK(registry.set_text("number", "-0x10").ok());
    LT_CHECK_EQ(number.get(), std::int64_t{-16});
    LT_CHECK(registry.set_text("number", "9223372036854775807").ok());
    LT_CHECK_EQ(number.get(), std::numeric_limits<std::int64_t>::max());
    LT_CHECK(registry.set_text("number", "-9223372036854775808").ok());
    LT_CHECK_EQ(number.get(), std::numeric_limits<std::int64_t>::min());

    // Un valor rechazado deja la variable como estaba.
    for (const char* bad : {"", "-", "0x", "12a", "1.5", "9223372036854775808",
                            "-9223372036854775809", "1 2", "--1", "0x-1"}) {
        LT_CHECK(registry.set_text("number", bad).error == lt::ConfigError::BadValue);
    }
    LT_CHECK_EQ(number.get(), std::numeric_limits<std::int64_t>::min());

    LT_CHECK(registry.set_text("real", "0.25").ok());
    LT_CHECK_EQ(real.get(), 0.25);
    LT_CHECK(registry.set_text("real", "+1e3").ok());
    LT_CHECK_EQ(real.get(), 1000.0);
    LT_CHECK(registry.set_text("real", " -2.5 ").ok());
    LT_CHECK_EQ(real.get(), -2.5);
    for (const char* bad : {"", "inf", "nan", "-inf", "1,5", "abc", "+-1", "1.0x"}) {
        LT_CHECK(registry.set_text("real", bad).error == lt::ConfigError::BadValue);
    }
    LT_CHECK_EQ(real.get(), -2.5);

    // Las cadenas se toman tal cual, con sus espacios.
    LT_CHECK(registry.set_text("text", "  hola mundo ").ok());
    LT_CHECK_EQ(text.get(), std::string("  hola mundo "));
    LT_CHECK(registry.set_text("text", "").ok());
    LT_CHECK_EQ(text.get(), std::string());
}

void test_assignments() {
    lt::ConfigRegistry registry;
    const lt::ConfigInt number = registry.define_int("number", 0, "");
    const lt::ConfigString text = registry.define_string("text", "", "");

    LT_CHECK(registry.set_from_text("number=5").ok());
    LT_CHECK_EQ(number.get(), std::int64_t{5});
    LT_CHECK(registry.set_from_text("  number  =  6 ").ok());
    LT_CHECK_EQ(number.get(), std::int64_t{6});
    // Se parte por el primer '='; el resto pertenece al valor.
    LT_CHECK(registry.set_from_text("text=a=b").ok());
    LT_CHECK_EQ(text.get(), std::string("a=b"));

    LT_CHECK(registry.set_from_text("number").error == lt::ConfigError::Syntax);
    LT_CHECK(registry.set_from_text("=5").error == lt::ConfigError::Syntax);
    LT_CHECK(registry.set_from_text("   =5").error == lt::ConfigError::Syntax);

    const lt::ConfigResult unknown = registry.set_from_text("nmber=5");
    LT_CHECK(unknown.error == lt::ConfigError::UnknownName);
    LT_CHECK(lt_test::contains(unknown.message, "'nmber'"));
    LT_CHECK(!unknown);

    const lt::ConfigResult bad = registry.set_from_text("number=cinco");
    LT_CHECK(bad.error == lt::ConfigError::BadValue);
    LT_CHECK(lt_test::contains(bad.message, "'number'"));
    LT_CHECK(lt_test::contains(bad.message, "'cinco'"));

    // Valores tipados.
    LT_CHECK(registry.set_value("number", lt::ConfigValue(std::int64_t{9})).ok());
    LT_CHECK_EQ(number.get(), std::int64_t{9});
    LT_CHECK(registry.set_value("number", lt::ConfigValue(true)).error ==
             lt::ConfigError::TypeMismatch);
    LT_CHECK(registry.set_value("number", lt::ConfigValue(1.0)).error ==
             lt::ConfigError::TypeMismatch);
    LT_CHECK(registry.set_value("nope", lt::ConfigValue(true)).error ==
             lt::ConfigError::UnknownName);
    LT_CHECK_EQ(number.get(), std::int64_t{9});

    LT_CHECK(number.set(11).ok());
    LT_CHECK_EQ(number.get(), std::int64_t{11});
    LT_CHECK(text.set("x").ok());
    LT_CHECK_EQ(text.get(), std::string("x"));

    const auto value = registry.get("number");
    LT_CHECK(value.has_value());
    if (value) {
        LT_CHECK_EQ(lt::format_config_value(*value), std::string("11"));
    }
    LT_CHECK(!registry.get("nope").has_value());
}

void test_freeze() {
    lt::ConfigRegistry registry;
    const lt::ConfigInt startup = registry.define_int("startup", 1, "");
    const lt::ConfigInt hot = registry.define_int("hot", 1, "", lt::ConfigMode::Hot);

    LT_CHECK(!registry.frozen());
    LT_CHECK(startup.set(2).ok());
    registry.freeze();
    LT_CHECK(registry.frozen());

    const lt::ConfigResult by_handle = startup.set(3);
    LT_CHECK(by_handle.error == lt::ConfigError::Frozen);
    LT_CHECK(lt_test::contains(by_handle.message, "'startup'"));
    LT_CHECK(registry.set_text("startup", "3").error == lt::ConfigError::Frozen);
    LT_CHECK(registry.set_from_text("startup=3").error == lt::ConfigError::Frozen);
    LT_CHECK(registry.set_value("startup", lt::ConfigValue(std::int64_t{3})).error ==
             lt::ConfigError::Frozen);
    LT_CHECK_EQ(startup.get(), std::int64_t{2});

    LT_CHECK(hot.set(5).ok());
    LT_CHECK(registry.set_text("hot", "6").ok());
    LT_CHECK_EQ(hot.get(), std::int64_t{6});

    // Un valor ilegible sigue siendo "valor ilegible" aunque la variable esté congelada.
    LT_CHECK(registry.set_text("startup", "x").error == lt::ConfigError::BadValue);

    // Definir después de congelar funciona, pero la variable nace congelada si es de arranque.
    const lt::ConfigInt late = registry.define_int("late", 7, "");
    LT_CHECK(late.valid());
    LT_CHECK_EQ(late.get(), std::int64_t{7});
    LT_CHECK(late.set(8).error == lt::ConfigError::Frozen);
}

void test_environment() {
    lt::ConfigRegistry registry;
    const lt::ConfigInt budget = registry.define_int("gfx.vram_budget", 1, "");
    const lt::ConfigBool flag = registry.define_bool("flag", false, "");
    const lt::ConfigString text = registry.define_string("text", "", "");
    const lt::ConfigInt untouched = registry.define_int("untouched", 4, "");

    {
        const ScopedEnv a(L"LOWTIDE_GFX_VRAM_BUDGET", L"0x1000");
        // Windows no distingue mayúsculas en los nombres de entorno.
        const ScopedEnv b(L"lowtide_flag", L"on");
        const ScopedEnv c(L"LOWTIDE_TEXT", L" año ");
        const ScopedEnv d(L"LOWTIDE_NO_EXISTE", L"1");
        const ScopedEnv e(L"LOWTIDEX", L"1");  // no lleva el prefijo completo
        const ScopedEnv f(L"OTRA_LOWTIDE_FLAG", L"off");

        const lt::ConfigEnvReport report = registry.load_from_environment();
        LT_CHECK_EQ(report.applied, std::size_t{3});
        LT_CHECK_EQ(report.errors.size(), std::size_t{1});
        if (report.errors.size() == 1) {
            LT_CHECK(report.errors[0].error == lt::ConfigError::UnknownName);
            LT_CHECK(lt_test::contains(report.errors[0].message, "LOWTIDE_NO_EXISTE"));
        }
    }
    LT_CHECK_EQ(budget.get(), std::int64_t{4096});
    LT_CHECK_EQ(flag.get(), true);
    LT_CHECK_EQ(text.get(), std::string(" a\xC3\xB1o "));
    LT_CHECK_EQ(untouched.get(), std::int64_t{4});

    {
        const ScopedEnv bad(L"LOWTIDE_GFX_VRAM_BUDGET", L"mucho");
        const lt::ConfigEnvReport report = registry.load_from_environment();
        LT_CHECK_EQ(report.applied, std::size_t{0});
        LT_CHECK_EQ(report.errors.size(), std::size_t{1});
        if (report.errors.size() == 1) {
            LT_CHECK(report.errors[0].error == lt::ConfigError::BadValue);
            LT_CHECK(lt_test::contains(report.errors[0].message, "LOWTIDE_GFX_VRAM_BUDGET"));
            LT_CHECK(lt_test::contains(report.errors[0].message, "'mucho'"));
        }
        LT_CHECK_EQ(budget.get(), std::int64_t{4096});
    }

    registry.freeze();
    {
        const ScopedEnv late(L"LOWTIDE_FLAG", L"off");
        const lt::ConfigEnvReport report = registry.load_from_environment();
        LT_CHECK_EQ(report.applied, std::size_t{0});
        LT_CHECK_EQ(report.errors.size(), std::size_t{1});
        if (report.errors.size() == 1) {
            LT_CHECK(report.errors[0].error == lt::ConfigError::Frozen);
        }
        LT_CHECK_EQ(flag.get(), true);
    }
}

void test_formatting() {
    LT_CHECK_EQ(lt::format_config_value(lt::ConfigValue(true)), std::string("true"));
    LT_CHECK_EQ(lt::format_config_value(lt::ConfigValue(false)), std::string("false"));
    LT_CHECK_EQ(lt::format_config_value(lt::ConfigValue(std::int64_t{-12})), std::string("-12"));
    LT_CHECK_EQ(lt::format_config_value(lt::ConfigValue(0.1)), std::string("0.1"));
    LT_CHECK_EQ(lt::format_config_value(lt::ConfigValue(std::string("a b"))), std::string("a b"));

    // Lo que se formatea se vuelve a leer como el mismo valor.
    lt::ConfigRegistry registry;
    const lt::ConfigDouble real = registry.define_double("real", 0.0, "");
    const double awkward = 1.0 / 3.0;
    LT_CHECK(registry.set_text("real", lt::format_config_value(lt::ConfigValue(awkward))).ok());
    LT_CHECK_EQ(real.get(), awkward);

    LT_CHECK_EQ(lt::config_type_name(lt::ConfigType::Bool), std::string_view("bool"));
    LT_CHECK_EQ(lt::config_type_name(lt::ConfigType::String), std::string_view("string"));

    // El registro de proceso es siempre el mismo.
    LT_CHECK(&lt::config() == &lt::config());
}

}  // namespace

int main() {
    test_definition();
    test_definition_errors();
    test_text_parsing();
    test_assignments();
    test_freeze();
    test_environment();
    test_formatting();
    return lt_test::finish("lt_core.config");
}
