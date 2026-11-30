#include "lt/core/config.h"

#include <charconv>
#include <cmath>
#include <limits>
#include <mutex>
#include <system_error>

#include <windows.h>

namespace lt {

namespace {

constexpr bool is_ascii_letter(char c) noexcept {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

constexpr bool is_ascii_digit(char c) noexcept {
    return c >= '0' && c <= '9';
}

constexpr char ascii_upper(char c) noexcept {
    return (c >= 'a' && c <= 'z') ? static_cast<char>(c - 'a' + 'A') : c;
}

constexpr char ascii_lower(char c) noexcept {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
}

bool is_valid_name(std::string_view name) noexcept {
    if (name.empty() || !is_ascii_letter(name.front())) {
        return false;
    }
    for (const char c : name) {
        if (!is_ascii_letter(c) && !is_ascii_digit(c) && c != '_' && c != '.') {
            return false;
        }
    }
    return true;
}

std::string_view trim(std::string_view text) noexcept {
    const auto is_space = [](char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; };
    while (!text.empty() && is_space(text.front())) {
        text.remove_prefix(1);
    }
    while (!text.empty() && is_space(text.back())) {
        text.remove_suffix(1);
    }
    return text;
}

bool equals_ignoring_case(std::string_view text, std::string_view lower_word) noexcept {
    if (text.size() != lower_word.size()) {
        return false;
    }
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (ascii_lower(text[i]) != lower_word[i]) {
            return false;
        }
    }
    return true;
}

std::optional<bool> parse_bool(std::string_view text) noexcept {
    for (const std::string_view word : {"true", "1", "on", "yes"}) {
        if (equals_ignoring_case(text, word)) {
            return true;
        }
    }
    for (const std::string_view word : {"false", "0", "off", "no"}) {
        if (equals_ignoring_case(text, word)) {
            return false;
        }
    }
    return std::nullopt;
}

// Decimal, o hexadecimal con prefijo 0x; signo opcional en ambos. Se lee la magnitud
// sin signo para poder aceptar el mínimo de int64 y rechazar todo lo que no quepa.
std::optional<std::int64_t> parse_int(std::string_view text) noexcept {
    bool negative = false;
    if (!text.empty() && (text.front() == '+' || text.front() == '-')) {
        negative = text.front() == '-';
        text.remove_prefix(1);
    }
    int base = 10;
    if (text.size() >= 2 && text[0] == '0' && (text[1] == 'x' || text[1] == 'X')) {
        base = 16;
        text.remove_prefix(2);
    }
    if (text.empty()) {
        return std::nullopt;
    }

    std::uint64_t magnitude = 0;
    const char* const end = text.data() + text.size();
    const auto result = std::from_chars(text.data(), end, magnitude, base);
    if (result.ec != std::errc{} || result.ptr != end) {
        return std::nullopt;
    }

    constexpr std::uint64_t max_positive =
        static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max());
    if (negative) {
        if (magnitude > max_positive + 1) {
            return std::nullopt;
        }
        // La resta sin signo da el patrón de bits correcto también para el mínimo.
        return static_cast<std::int64_t>(std::uint64_t{0} - magnitude);
    }
    if (magnitude > max_positive) {
        return std::nullopt;
    }
    return static_cast<std::int64_t>(magnitude);
}

std::optional<double> parse_double(std::string_view text) noexcept {
    if (!text.empty() && text.front() == '+') {
        text.remove_prefix(1);
        if (!text.empty() && (text.front() == '+' || text.front() == '-')) {
            return std::nullopt;
        }
    }
    if (text.empty()) {
        return std::nullopt;
    }
    double value = 0.0;
    const char* const end = text.data() + text.size();
    const auto result = std::from_chars(text.data(), end, value);
    if (result.ec != std::errc{} || result.ptr != end) {
        return std::nullopt;
    }
    // from_chars acepta "inf" y "nan"; como ajuste no tienen sentido.
    if (!std::isfinite(value)) {
        return std::nullopt;
    }
    return value;
}

std::string quoted(std::string_view text) {
    std::string result;
    result.reserve(text.size() + 2);
    result.push_back('\'');
    result.append(text);
    result.push_back('\'');
    return result;
}

ConfigResult make_error(ConfigError error, std::string message) {
    return ConfigResult{error, std::move(message)};
}

std::string to_utf8(std::wstring_view text) {
    if (text.empty()) {
        return {};
    }
    const int wide_length = static_cast<int>(text.size());
    const int length =
        WideCharToMultiByte(CP_UTF8, 0, text.data(), wide_length, nullptr, 0, nullptr, nullptr);
    if (length <= 0) {
        return {};
    }
    std::string result(static_cast<std::size_t>(length), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), wide_length, result.data(), length, nullptr,
                        nullptr);
    return result;
}

struct EnvironmentEntry {
    std::string name;  // en mayúsculas ASCII
    std::string value;
};

// Windows no distingue mayúsculas en los nombres de entorno, así que el prefijo se
// compara ya en mayúsculas.
std::vector<EnvironmentEntry> read_prefixed_environment(std::string_view prefix) {
    std::vector<EnvironmentEntry> entries;
    const LPWCH block = GetEnvironmentStringsW();
    if (block == nullptr) {
        return entries;
    }
    try {
        for (const wchar_t* cursor = block; *cursor != L'\0';) {
            const std::wstring_view item(cursor);
            cursor += item.size() + 1;
            // Las entradas internas de directorio por unidad empiezan por '='.
            const std::size_t separator = item.find(L'=', 1);
            if (item.front() == L'=' || separator == std::wstring_view::npos) {
                continue;
            }
            std::string name = to_utf8(item.substr(0, separator));
            for (char& c : name) {
                c = ascii_upper(c);
            }
            if (name.size() < prefix.size() || name.compare(0, prefix.size(), prefix) != 0) {
                continue;
            }
            entries.push_back(EnvironmentEntry{std::move(name), to_utf8(item.substr(separator + 1))});
        }
    } catch (...) {
        FreeEnvironmentStringsW(block);
        throw;
    }
    FreeEnvironmentStringsW(block);
    return entries;
}

// Lee `text` como un valor del tipo pedido. Vacío si no se puede.
std::optional<ConfigValue> parse_value(ConfigType type, std::string_view text) {
    switch (type) {
    case ConfigType::Bool:
        if (const auto value = parse_bool(trim(text))) {
            return ConfigValue(std::in_place_type<bool>, *value);
        }
        return std::nullopt;
    case ConfigType::Int:
        if (const auto value = parse_int(trim(text))) {
            return ConfigValue(std::in_place_type<std::int64_t>, *value);
        }
        return std::nullopt;
    case ConfigType::Double:
        if (const auto value = parse_double(trim(text))) {
            return ConfigValue(std::in_place_type<double>, *value);
        }
        return std::nullopt;
    case ConfigType::String:
        return ConfigValue(std::in_place_type<std::string>, text);
    }
    return std::nullopt;
}

}  // namespace

std::string_view config_type_name(ConfigType type) noexcept {
    switch (type) {
    case ConfigType::Bool:
        return "bool";
    case ConfigType::Int:
        return "int";
    case ConfigType::Double:
        return "double";
    case ConfigType::String:
        return "string";
    }
    return "unknown";
}

std::string format_config_value(const ConfigValue& value) {
    struct Formatter {
        std::string operator()(bool v) const { return v ? "true" : "false"; }
        std::string operator()(std::int64_t v) const {
            char buffer[24];
            const auto result = std::to_chars(buffer, buffer + sizeof(buffer), v);
            return std::string(buffer, result.ptr);
        }
        // Forma más corta que vuelve a leerse como el mismo doble.
        std::string operator()(double v) const {
            char buffer[32];
            const auto result = std::to_chars(buffer, buffer + sizeof(buffer), v);
            return std::string(buffer, result.ptr);
        }
        std::string operator()(const std::string& v) const { return v; }
    };
    return std::visit(Formatter{}, value);
}

ConfigRegistry::ConfigRegistry() = default;
ConfigRegistry::~ConfigRegistry() = default;

std::string ConfigRegistry::env_name(std::string_view name) {
    std::string result(env_prefix);
    result.reserve(result.size() + name.size());
    for (const char c : name) {
        result.push_back(c == '.' ? '_' : ascii_upper(c));
    }
    return result;
}

detail::ConfigSlot* ConfigRegistry::define(std::string_view name, ConfigType type,
                                           ConfigValue default_value,
                                           std::string_view description, ConfigMode mode) {
    std::unique_lock lock(mutex_);

    if (!is_valid_name(name)) {
        definition_errors_.push_back("invalid variable name " + quoted(name) +
                                     ": use ASCII letters, digits, '_' and '.', starting with a letter");
        return nullptr;
    }
    if (const auto found = by_name_.find(name); found != by_name_.end()) {
        detail::ConfigSlot* const existing = found->second;
        if (existing->type != type) {
            definition_errors_.push_back("variable " + quoted(name) + " is already defined as " +
                                         std::string(config_type_name(existing->type)) +
                                         " and cannot be redefined as " +
                                         std::string(config_type_name(type)));
            return nullptr;
        }
        return existing;
    }

    std::string environment_name = env_name(name);
    if (const auto clash = by_env_name_.find(environment_name); clash != by_env_name_.end()) {
        definition_errors_.push_back("variable " + quoted(name) + ": environment name " +
                                     environment_name + " already belongs to variable " +
                                     quoted(clash->second->name));
        return nullptr;
    }

    detail::ConfigSlot& slot = slots_.emplace_back(*this, name, type, mode);
    slot.env_name = std::move(environment_name);
    slot.description = description;
    slot.default_value = default_value;
    store_locked(slot, std::move(default_value));
    by_name_.emplace(slot.name, &slot);
    by_env_name_.emplace(slot.env_name, &slot);
    return &slot;
}

ConfigBool ConfigRegistry::define_bool(std::string_view name, bool default_value,
                                       std::string_view description, ConfigMode mode) {
    return ConfigBool(define(name, ConfigType::Bool,
                             ConfigValue(std::in_place_type<bool>, default_value), description,
                             mode));
}

ConfigInt ConfigRegistry::define_int(std::string_view name, std::int64_t default_value,
                                     std::string_view description, ConfigMode mode) {
    return ConfigInt(define(name, ConfigType::Int,
                            ConfigValue(std::in_place_type<std::int64_t>, default_value),
                            description, mode));
}

ConfigDouble ConfigRegistry::define_double(std::string_view name, double default_value,
                                           std::string_view description, ConfigMode mode) {
    return ConfigDouble(define(name, ConfigType::Double,
                               ConfigValue(std::in_place_type<double>, default_value),
                               description, mode));
}

ConfigString ConfigRegistry::define_string(std::string_view name, std::string_view default_value,
                                           std::string_view description, ConfigMode mode) {
    return ConfigString(define(name, ConfigType::String,
                               ConfigValue(std::in_place_type<std::string>, default_value),
                               description, mode));
}

detail::ConfigSlot* ConfigRegistry::find_locked(std::string_view name) const {
    const auto found = by_name_.find(name);
    return found != by_name_.end() ? found->second : nullptr;
}

void ConfigRegistry::store_locked(detail::ConfigSlot& slot, ConfigValue value) {
    switch (slot.type) {
    case ConfigType::Bool:
        slot.scalar.store(std::get<bool>(value) ? 1u : 0u, std::memory_order_relaxed);
        break;
    case ConfigType::Int:
        slot.scalar.store(static_cast<std::uint64_t>(std::get<std::int64_t>(value)),
                          std::memory_order_relaxed);
        break;
    case ConfigType::Double:
        slot.scalar.store(std::bit_cast<std::uint64_t>(std::get<double>(value)),
                          std::memory_order_relaxed);
        break;
    case ConfigType::String:
        slot.text = std::move(std::get<std::string>(value));
        break;
    }
}

ConfigValue ConfigRegistry::load_locked(const detail::ConfigSlot& slot) {
    const std::uint64_t bits = slot.scalar.load(std::memory_order_relaxed);
    switch (slot.type) {
    case ConfigType::Bool:
        return ConfigValue(std::in_place_type<bool>, bits != 0);
    case ConfigType::Int:
        return ConfigValue(std::in_place_type<std::int64_t>, static_cast<std::int64_t>(bits));
    case ConfigType::Double:
        return ConfigValue(std::in_place_type<double>, std::bit_cast<double>(bits));
    case ConfigType::String:
        break;
    }
    return ConfigValue(std::in_place_type<std::string>, slot.text);
}

ConfigResult ConfigRegistry::assign_locked(detail::ConfigSlot& slot, ConfigValue value) {
    if (value.index() != static_cast<std::size_t>(slot.type)) {
        return make_error(ConfigError::TypeMismatch,
                          "variable " + quoted(slot.name) + " is " +
                              std::string(config_type_name(slot.type)) + ", not " +
                              std::string(config_type_name(static_cast<ConfigType>(value.index()))));
    }
    if (frozen_ && slot.mode == ConfigMode::Startup) {
        return make_error(ConfigError::Frozen,
                          "variable " + quoted(slot.name) +
                              " can only be set at startup and is now frozen");
    }
    store_locked(slot, std::move(value));
    return {};
}

ConfigResult ConfigRegistry::set_from_text(std::string_view assignment) {
    const std::size_t separator = assignment.find('=');
    if (separator == std::string_view::npos) {
        return make_error(ConfigError::Syntax,
                          "expected name=value, got " + quoted(assignment));
    }
    const std::string_view name = trim(assignment.substr(0, separator));
    if (name.empty()) {
        return make_error(ConfigError::Syntax,
                          "missing variable name in " + quoted(assignment));
    }
    return set_text(name, assignment.substr(separator + 1));
}

ConfigResult ConfigRegistry::set_text(std::string_view name, std::string_view value_text) {
    std::unique_lock lock(mutex_);
    detail::ConfigSlot* const slot = find_locked(name);
    if (slot == nullptr) {
        return make_error(ConfigError::UnknownName, "unknown variable " + quoted(name));
    }
    std::optional<ConfigValue> value = parse_value(slot->type, value_text);
    if (!value) {
        return make_error(ConfigError::BadValue,
                          "variable " + quoted(slot->name) + ": cannot read " +
                              quoted(value_text) + " as " +
                              std::string(config_type_name(slot->type)));
    }
    return assign_locked(*slot, std::move(*value));
}

ConfigResult ConfigRegistry::set_value(std::string_view name, const ConfigValue& value) {
    std::unique_lock lock(mutex_);
    detail::ConfigSlot* const slot = find_locked(name);
    if (slot == nullptr) {
        return make_error(ConfigError::UnknownName, "unknown variable " + quoted(name));
    }
    return assign_locked(*slot, value);
}

ConfigEnvReport ConfigRegistry::load_from_environment() {
    // El entorno se lee antes de tomar el cerrojo: no hace falta tenerlo en la llamada
    // al sistema.
    const std::vector<EnvironmentEntry> entries = read_prefixed_environment(env_prefix);

    ConfigEnvReport report;
    std::unique_lock lock(mutex_);
    for (const EnvironmentEntry& entry : entries) {
        const auto found = by_env_name_.find(entry.name);
        if (found == by_env_name_.end()) {
            report.errors.push_back(
                make_error(ConfigError::UnknownName,
                           "environment variable " + entry.name +
                               " does not match any registered variable"));
            continue;
        }
        detail::ConfigSlot& slot = *found->second;
        std::optional<ConfigValue> value = parse_value(slot.type, entry.value);
        ConfigResult result;
        if (!value) {
            result = make_error(ConfigError::BadValue,
                                "variable " + quoted(slot.name) + ": cannot read " +
                                    quoted(entry.value) + " as " +
                                    std::string(config_type_name(slot.type)));
        } else {
            result = assign_locked(slot, std::move(*value));
        }
        if (result.ok()) {
            ++report.applied;
        } else {
            result.message = "environment variable " + entry.name + ": " + result.message;
            report.errors.push_back(std::move(result));
        }
    }
    return report;
}

void ConfigRegistry::freeze() {
    std::unique_lock lock(mutex_);
    frozen_ = true;
}

bool ConfigRegistry::frozen() const {
    std::shared_lock lock(mutex_);
    return frozen_;
}

std::optional<ConfigValue> ConfigRegistry::get(std::string_view name) const {
    std::shared_lock lock(mutex_);
    const detail::ConfigSlot* const slot = find_locked(name);
    if (slot == nullptr) {
        return std::nullopt;
    }
    return load_locked(*slot);
}

std::vector<ConfigVarInfo> ConfigRegistry::list() const {
    std::vector<ConfigVarInfo> result;
    std::shared_lock lock(mutex_);
    result.reserve(by_name_.size());
    for (const auto& [name, slot] : by_name_) {
        ConfigVarInfo info;
        info.name = name;
        info.env_name = slot->env_name;
        info.description = slot->description;
        info.type = slot->type;
        info.mode = slot->mode;
        info.current = load_locked(*slot);
        info.default_value = slot->default_value;
        result.push_back(std::move(info));
    }
    return result;
}

std::vector<std::string> ConfigRegistry::definition_errors() const {
    std::shared_lock lock(mutex_);
    return definition_errors_;
}

namespace detail {

std::string read_config_string(const ConfigSlot& slot) {
    std::shared_lock lock(slot.owner->mutex_);
    return slot.text;
}

ConfigResult assign_config_value(ConfigSlot* slot, ConfigValue value) {
    if (slot == nullptr) {
        return ConfigResult{ConfigError::InvalidHandle, "invalid configuration handle"};
    }
    std::unique_lock lock(slot->owner->mutex_);
    return slot->owner->assign_locked(*slot, std::move(value));
}

}  // namespace detail

ConfigRegistry& config() {
    static ConfigRegistry instance;
    return instance;
}

}  // namespace lt
