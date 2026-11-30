#pragma once

#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <optional>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace lt {

enum class ConfigType : std::uint8_t { Bool, Int, Double, String };

// Startup: se puede fijar hasta freeze(); después, cualquier cambio se rechaza.
// Hot: se puede cambiar en cualquier momento.
enum class ConfigMode : std::uint8_t { Startup, Hot };

// El orden de las alternativas coincide con ConfigType.
using ConfigValue = std::variant<bool, std::int64_t, double, std::string>;

enum class ConfigError : std::uint8_t {
    None,
    Syntax,        // falta el '=' o el nombre está vacío
    UnknownName,   // no hay ninguna variable con ese nombre
    BadValue,      // el texto no se puede leer como el tipo de la variable
    TypeMismatch,  // valor tipado de un tipo distinto al de la variable
    Frozen,        // variable de arranque tras freeze()
    InvalidHandle,
};

struct ConfigResult {
    ConfigError error = ConfigError::None;
    std::string message;  // vacío si no hay error; si lo hay, nombra al culpable

    [[nodiscard]] bool ok() const noexcept { return error == ConfigError::None; }
    explicit operator bool() const noexcept { return ok(); }
};

struct ConfigVarInfo {
    std::string name;
    std::string env_name;
    std::string description;
    ConfigType type = ConfigType::Bool;
    ConfigMode mode = ConfigMode::Startup;
    ConfigValue current;
    ConfigValue default_value;
};

struct ConfigEnvReport {
    std::size_t applied = 0;
    std::vector<ConfigResult> errors;
};

class ConfigRegistry;

namespace detail {

struct ConfigSlot {
    ConfigSlot(ConfigRegistry& registry, std::string_view slot_name, ConfigType slot_type,
               ConfigMode slot_mode)
        : owner(&registry), name(slot_name), type(slot_type), mode(slot_mode) {}

    ConfigRegistry* owner;
    std::string name;
    std::string env_name;
    std::string description;
    ConfigType type;
    ConfigMode mode;
    ConfigValue default_value;
    // Bool, entero y doble viven aquí para que leerlos no necesite cerrojo.
    std::atomic<std::uint64_t> scalar{0};
    // Solo para cadenas; protegido por el cerrojo del registro.
    std::string text;
};

template <class T>
inline constexpr bool is_config_type =
    std::is_same_v<T, bool> || std::is_same_v<T, std::int64_t> || std::is_same_v<T, double> ||
    std::is_same_v<T, std::string>;

std::string read_config_string(const ConfigSlot& slot);
ConfigResult assign_config_value(ConfigSlot* slot, ConfigValue value);

}  // namespace detail

// Asa tipada de una variable. Leer un bool, entero o doble es una carga atómica; leer
// una cadena copia bajo cerrojo compartido. Un asa inválida devuelve el valor nulo.
template <class T>
class ConfigVar {
    static_assert(detail::is_config_type<T>);

public:
    constexpr ConfigVar() noexcept = default;

    [[nodiscard]] bool valid() const noexcept { return slot_ != nullptr; }

    [[nodiscard]] T get() const {
        if (slot_ == nullptr) {
            return T{};
        }
        if constexpr (std::is_same_v<T, std::string>) {
            return detail::read_config_string(*slot_);
        } else {
            const std::uint64_t bits = slot_->scalar.load(std::memory_order_relaxed);
            if constexpr (std::is_same_v<T, bool>) {
                return bits != 0;
            } else if constexpr (std::is_same_v<T, double>) {
                return std::bit_cast<double>(bits);
            } else {
                return static_cast<std::int64_t>(bits);
            }
        }
    }

    // Mismo control que por texto: una variable de arranque congelada lo rechaza.
    ConfigResult set(const T& value) const {
        return detail::assign_config_value(slot_, ConfigValue(std::in_place_type<T>, value));
    }

    friend bool operator==(const ConfigVar& a, const ConfigVar& b) noexcept {
        return a.slot_ == b.slot_;
    }

private:
    friend class ConfigRegistry;
    explicit constexpr ConfigVar(detail::ConfigSlot* slot) noexcept : slot_(slot) {}

    detail::ConfigSlot* slot_ = nullptr;
};

using ConfigBool = ConfigVar<bool>;
using ConfigInt = ConfigVar<std::int64_t>;
using ConfigDouble = ConfigVar<double>;
using ConfigString = ConfigVar<std::string>;

// Registro único de variables de configuración con tipo.
//
// Nombres: letras ASCII, dígitos, '_' y '.', empezando por letra. La variable de
// entorno de "gfx.vram_budget" es LOWTIDE_GFX_VRAM_BUDGET.
class ConfigRegistry {
public:
    static constexpr std::string_view env_prefix = "LOWTIDE_";

    ConfigRegistry();
    ~ConfigRegistry();

    ConfigRegistry(const ConfigRegistry&) = delete;
    ConfigRegistry& operator=(const ConfigRegistry&) = delete;

    // Definir dos veces el mismo nombre con el mismo tipo devuelve la misma asa (manda
    // la primera definición). Un nombre inválido, un tipo distinto para un nombre ya
    // definido o un choque de variable de entorno con otra variable devuelven un asa
    // inválida y dejan constancia en definition_errors().
    ConfigBool define_bool(std::string_view name, bool default_value,
                           std::string_view description, ConfigMode mode = ConfigMode::Startup);
    ConfigInt define_int(std::string_view name, std::int64_t default_value,
                         std::string_view description, ConfigMode mode = ConfigMode::Startup);
    ConfigDouble define_double(std::string_view name, double default_value,
                               std::string_view description,
                               ConfigMode mode = ConfigMode::Startup);
    ConfigString define_string(std::string_view name, std::string_view default_value,
                               std::string_view description,
                               ConfigMode mode = ConfigMode::Startup);

    // "nombre=valor". Se parte por el primer '='. Los espacios alrededor del nombre se
    // ignoran; los del valor también, salvo en las cadenas, que se toman tal cual.
    ConfigResult set_from_text(std::string_view assignment);
    ConfigResult set_text(std::string_view name, std::string_view value_text);
    ConfigResult set_value(std::string_view name, const ConfigValue& value);

    // Aplica toda variable de entorno que empiece por LOWTIDE_. Las que no correspondan
    // a ninguna variable registrada son errores: suelen ser erratas.
    ConfigEnvReport load_from_environment();

    // A partir de aquí las variables de arranque no admiten ningún cambio.
    void freeze();
    [[nodiscard]] bool frozen() const;

    [[nodiscard]] std::optional<ConfigValue> get(std::string_view name) const;
    // Todas las variables, ordenadas por nombre.
    [[nodiscard]] std::vector<ConfigVarInfo> list() const;
    [[nodiscard]] std::vector<std::string> definition_errors() const;

    // Nombre de la variable de entorno de `name`: prefijo, mayúsculas y '.' como '_'.
    [[nodiscard]] static std::string env_name(std::string_view name);

private:
    friend std::string detail::read_config_string(const detail::ConfigSlot& slot);
    friend ConfigResult detail::assign_config_value(detail::ConfigSlot* slot, ConfigValue value);

    detail::ConfigSlot* define(std::string_view name, ConfigType type, ConfigValue default_value,
                               std::string_view description, ConfigMode mode);
    detail::ConfigSlot* find_locked(std::string_view name) const;
    ConfigResult assign_locked(detail::ConfigSlot& slot, ConfigValue value);
    static void store_locked(detail::ConfigSlot& slot, ConfigValue value);
    static ConfigValue load_locked(const detail::ConfigSlot& slot);

    mutable std::shared_mutex mutex_;
    std::deque<detail::ConfigSlot> slots_;
    std::map<std::string, detail::ConfigSlot*, std::less<>> by_name_;
    std::map<std::string, detail::ConfigSlot*, std::less<>> by_env_name_;
    std::vector<std::string> definition_errors_;
    bool frozen_ = false;
};

// Texto de un valor tal y como lo aceptaría set_text().
std::string format_config_value(const ConfigValue& value);
std::string_view config_type_name(ConfigType type) noexcept;

// Registro de proceso, creado en el primer uso.
ConfigRegistry& config();

}  // namespace lt
