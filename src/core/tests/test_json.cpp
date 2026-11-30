#include "lt/core/json.h"
#include "lt/core/telemetry.h"

#include "check.h"
#include "mini_json.h"

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <string>
#include <system_error>
#include <vector>

#include <windows.h>

namespace {

using lt_test::json::Value;

std::string bytes(std::initializer_list<int> values) {
    std::string result;
    for (const int value : values) {
        result.push_back(static_cast<char>(static_cast<unsigned char>(value)));
    }
    return result;
}

std::string escaped(std::string_view text) {
    std::string out;
    lt::append_json_string(out, text);
    return out;
}

bool parses(std::string_view text) {
    Value value;
    std::string error;
    return lt_test::json::parse(text, value, error);
}

// Escapa, vuelve a leer con el comprobador y compara con el original.
bool round_trips(std::string_view text) {
    Value value;
    std::string error;
    const std::string json = escaped(text);
    if (!lt_test::json::parse(json, value, error)) {
        std::printf("  does not parse: %s (%s)\n", json.c_str(), error.c_str());
        return false;
    }
    return value.kind == Value::Kind::String && value.text == text;
}

// El comprobador tiene que rechazar lo que no es JSON; si lo aceptara todo, el resto
// de estas pruebas no demostraría nada.
void test_checker_is_strict() {
    LT_CHECK(parses("{}"));
    LT_CHECK(parses("[]"));
    LT_CHECK(parses(" {\"a\":[1,2,{\"b\":null}],\"c\":true,\"d\":-1.5e3} "));
    LT_CHECK(parses("\"\\u00e9\\ud83d\\ude00\""));

    LT_CHECK(!parses(""));
    LT_CHECK(!parses("{"));
    LT_CHECK(!parses("{\"a\":1,}"));
    LT_CHECK(!parses("{\"a\" 1}"));
    LT_CHECK(!parses("{a:1}"));
    LT_CHECK(!parses("[1,]"));
    LT_CHECK(!parses("[1 2]"));
    LT_CHECK(!parses("01"));
    LT_CHECK(!parses("1."));
    LT_CHECK(!parses("+1"));
    LT_CHECK(!parses("tru"));
    LT_CHECK(!parses("{} {}"));
    LT_CHECK(!parses("\"abc"));
    LT_CHECK(!parses("\"a\\qb\""));
    LT_CHECK(!parses("\"\\u12g4\""));
    LT_CHECK(!parses("\"\\ud83d\""));
    LT_CHECK(!parses("\"\\ude00\""));
    LT_CHECK(!parses(std::string("\"a\nb\"")));
    LT_CHECK(!parses(std::string("\"a\tb\"")));
    LT_CHECK(!parses("\"" + bytes({0xFF}) + "\""));
    LT_CHECK(!parses("\"" + bytes({0xC3}) + "\""));
    LT_CHECK(!parses("\"" + bytes({0xC0, 0x80}) + "\""));
    LT_CHECK(!parses("\"" + bytes({0xED, 0xA0, 0x80}) + "\""));

    Value value;
    std::string error;
    LT_CHECK(lt_test::json::parse("\"a\\\"b\\\\c\\/d\\n\\u0041\"", value, error));
    LT_CHECK_EQ(value.text, std::string("a\"b\\c/d\nA"));
}

void test_escaping() {
    LT_CHECK_EQ(escaped(""), std::string("\"\""));
    LT_CHECK_EQ(escaped("plain.name_1"), std::string("\"plain.name_1\""));
    LT_CHECK_EQ(escaped("say \"hi\""), std::string("\"say \\\"hi\\\"\""));
    LT_CHECK_EQ(escaped("a\\b"), std::string("\"a\\\\b\""));
    LT_CHECK_EQ(escaped("a/b"), std::string("\"a/b\""));
    LT_CHECK_EQ(escaped("line\nbreak"), std::string("\"line\\nbreak\""));
    LT_CHECK_EQ(escaped("tab\there"), std::string("\"tab\\there\""));
    LT_CHECK_EQ(escaped("cr\rhere"), std::string("\"cr\\rhere\""));
    LT_CHECK_EQ(escaped("\b\f"), std::string("\"\\b\\f\""));
    LT_CHECK_EQ(escaped(bytes({0x01})), std::string("\"\\u0001\""));
    LT_CHECK_EQ(escaped(bytes({0x1F})), std::string("\"\\u001f\""));
    LT_CHECK_EQ(escaped(bytes({0x7F})), std::string("\"\\u007f\""));
    LT_CHECK_EQ(escaped(std::string_view("a\0b", 3)), std::string("\"a\\u0000b\""));

    // UTF-8 bien formado pasa tal cual: dos, tres y cuatro bytes.
    const std::string two = bytes({0xC3, 0xB1});
    const std::string three = bytes({0xE2, 0x82, 0xAC});
    const std::string four = bytes({0xF0, 0x9F, 0x98, 0x80});
    LT_CHECK_EQ(escaped(two), "\"" + two + "\"");
    LT_CHECK_EQ(escaped(three), "\"" + three + "\"");
    LT_CHECK_EQ(escaped(four), "\"" + four + "\"");

    // Lo que no es UTF-8 se sustituye byte a byte y el resultado sigue siendo JSON.
    LT_CHECK_EQ(escaped(bytes({0xFF})), std::string("\"\\ufffd\""));
    LT_CHECK_EQ(escaped("a" + bytes({0xC3}) + "b"), std::string("\"a\\ufffdb\""));
    LT_CHECK_EQ(escaped(bytes({0xC3})), std::string("\"\\ufffd\""));
    LT_CHECK_EQ(escaped(bytes({0xC0, 0x80})), std::string("\"\\ufffd\\ufffd\""));
    LT_CHECK_EQ(escaped(bytes({0xED, 0xA0, 0x80})), std::string("\"\\ufffd\\ufffd\\ufffd\""));
    LT_CHECK_EQ(escaped(bytes({0xF4, 0x90, 0x80, 0x80})),
                std::string("\"\\ufffd\\ufffd\\ufffd\\ufffd\""));
    LT_CHECK_EQ(escaped(bytes({0xE2, 0x82})), std::string("\"\\ufffd\\ufffd\""));
    LT_CHECK_EQ(escaped(bytes({0x80})), std::string("\"\\ufffd\""));
    LT_CHECK(parses(escaped(bytes({0xFF, 0xFE, 0x00, 0xC3, 0x28, 0xF0, 0x9F}))));

    // Todos los caracteres ASCII, de uno en uno y todos juntos.
    std::string all_ascii;
    bool each_ok = true;
    for (int c = 0; c < 128; ++c) {
        const std::string one(1, static_cast<char>(c));
        if (!round_trips(one)) {
            each_ok = false;
            std::printf("  ASCII %d does not round-trip\n", c);
        }
        all_ascii.push_back(static_cast<char>(c));
    }
    LT_CHECK(each_ok);
    LT_CHECK(round_trips(all_ascii));
    LT_CHECK(round_trips(two + three + four + "\"\\" + two));

    std::string numbers;
    lt::append_json_uint(numbers, 0);
    numbers.push_back(',');
    lt::append_json_uint(numbers, UINT64_MAX);
    numbers.push_back(',');
    lt::append_json_int(numbers, INT64_MIN);
    LT_CHECK_EQ(numbers, std::string("0,18446744073709551615,-9223372036854775808"));
}

std::vector<std::string> nasty_names() {
    return {
        "plain",
        "with \"quotes\"",
        "back\\slash",
        "trailing backslash\\",
        "new\nline",
        "tab\tand\rreturn",
        std::string("nul\0inside", 10),
        bytes({0x01, 0x02, 0x1F}),
        "{\"looks\":\"like json\"}",
        "comma,colon:brace}",
        bytes({0xC3, 0xB1}) + " accent",
        bytes({0xF0, 0x9F, 0x98, 0x80}),
        "",
    };
}

// La línea de un fotograma con nombres difíciles se lee de vuelta con los mismos
// nombres, en el orden de registro, y con sus valores.
void test_frame_line() {
    lt::Telemetry telemetry(64);
    std::vector<std::string> lines;
    telemetry.set_sink_callback([&](std::string_view line) { lines.emplace_back(line); });

    const std::vector<std::string> names = nasty_names();
    std::vector<std::uint32_t> event_ids;
    for (std::size_t i = 0; i < names.size(); ++i) {
        telemetry.counter(names[i]).add(i * 10 + 1);
        event_ids.push_back(telemetry.event_id(names[i]));
    }
    for (std::size_t i = 0; i < names.size(); ++i) {
        telemetry.event(event_ids[i], i, UINT64_MAX - i);
    }

    LT_CHECK_EQ(telemetry.frames_emitted(), std::uint64_t{0});
    LT_CHECK_EQ(telemetry.end_frame(), std::uint64_t{0});
    telemetry.counter(names[0]).add(1000);
    LT_CHECK_EQ(telemetry.end_frame(), std::uint64_t{1});
    LT_CHECK_EQ(telemetry.end_frame(), std::uint64_t{2});
    LT_CHECK_EQ(telemetry.frames_emitted(), std::uint64_t{3});

    LT_CHECK_EQ(lines.size(), std::size_t{3});
    if (lines.size() != 3) {
        return;
    }

    for (std::size_t frame = 0; frame < lines.size(); ++frame) {
        const std::string& line = lines[frame];
        // Una línea es una línea: ni saltos dentro ni caracteres de control sueltos.
        bool has_control = false;
        for (const char c : line) {
            if (static_cast<unsigned char>(c) < 0x20) {
                has_control = true;
            }
        }
        LT_CHECK(!has_control);

        Value root;
        std::string error;
        const bool parsed = lt_test::json::parse(line, root, error);
        LT_CHECK(parsed);
        if (!parsed) {
            std::printf("  %s\n  %s\n", error.c_str(), line.c_str());
            continue;
        }
        LT_CHECK(root.kind == Value::Kind::Object);

        bool ok = true;
        const Value* frame_value = root.find("frame");
        const Value* qpc = root.find("qpc");
        const Value* qpc_hz = root.find("qpc_hz");
        const Value* counters = root.find("counters");
        const Value* threads = root.find("threads");
        const Value* event_names = root.find("event_names");
        LT_CHECK(frame_value != nullptr && qpc != nullptr && qpc_hz != nullptr);
        LT_CHECK(counters != nullptr && threads != nullptr && event_names != nullptr);
        if (frame_value == nullptr || qpc == nullptr || qpc_hz == nullptr ||
            counters == nullptr || threads == nullptr || event_names == nullptr) {
            continue;
        }
        LT_CHECK_EQ(frame_value->as_uint(ok), std::uint64_t{frame});
        LT_CHECK(qpc->as_uint(ok) > 0);
        LT_CHECK(qpc_hz->as_uint(ok) > 0);

        LT_CHECK(counters->kind == Value::Kind::Object);
        LT_CHECK_EQ(counters->keys.size(), names.size());
        if (counters->keys.size() == names.size()) {
            bool names_match = true;
            bool values_match = true;
            for (std::size_t i = 0; i < names.size(); ++i) {
                if (counters->keys[i] != names[i]) {
                    names_match = false;
                }
                std::uint64_t expected = i * 10 + 1;
                if (i == 0 && frame >= 1) {
                    expected += 1000;
                }
                if (counters->items[i].as_uint(ok) != expected) {
                    values_match = false;
                }
            }
            LT_CHECK(names_match);
            LT_CHECK(values_match);
        }

        LT_CHECK(threads->kind == Value::Kind::Array);
        if (frame == 0) {
            LT_CHECK_EQ(threads->items.size(), std::size_t{1});
            LT_CHECK_EQ(event_names->keys.size(), names.size());
            bool event_names_match = true;
            for (std::size_t i = 0; i < names.size(); ++i) {
                const Value* name = event_names->find(std::to_string(event_ids[i]));
                if (name == nullptr || name->text != names[i]) {
                    event_names_match = false;
                }
            }
            LT_CHECK(event_names_match);

            if (threads->items.size() == 1) {
                const Value* events = threads->items[0].find("events");
                LT_CHECK(events != nullptr);
                if (events != nullptr) {
                    LT_CHECK_EQ(events->items.size(), names.size());
                    bool payloads_match = events->items.size() == names.size();
                    for (std::size_t i = 0; payloads_match && i < names.size(); ++i) {
                        const Value& item = events->items[i];
                        if (item.items.size() != 4 ||
                            item.items[1].as_uint(ok) != event_ids[i] ||
                            item.items[2].as_uint(ok) != i ||
                            item.items[3].as_uint(ok) != UINT64_MAX - i) {
                            payloads_match = false;
                        }
                    }
                    // Los 64 bits de cada carga llegan enteros, también el valor máximo.
                    LT_CHECK(payloads_match);
                }
            }
        } else {
            LT_CHECK(threads->items.empty());
            LT_CHECK(event_names->keys.empty());
        }
        LT_CHECK(ok);
    }
}

std::vector<std::string> read_lines(const std::filesystem::path& path) {
    std::vector<std::string> lines;
    std::ifstream file(path, std::ios::binary);
    std::string line;
    while (std::getline(file, line)) {
        lines.push_back(line);
    }
    return lines;
}

bool line_has_frame(const std::string& line, std::uint64_t frame) {
    Value root;
    std::string error;
    if (!lt_test::json::parse(line, root, error)) {
        return false;
    }
    bool ok = true;
    const Value* value = root.find("frame");
    return value != nullptr && value->as_uint(ok) == frame && ok;
}

void test_file_sink() {
    std::error_code ignored;
    const std::filesystem::path path =
        std::filesystem::temp_directory_path() /
        ("lt_core_test_json_" + std::to_string(GetCurrentProcessId()) + ".jsonl");
    std::filesystem::remove(path, ignored);

    {
        lt::Telemetry telemetry;
        telemetry.counter("file \"sink\"").add(3);
        LT_CHECK(telemetry.set_sink_file(path));
        telemetry.end_frame();
        telemetry.end_frame();
        telemetry.end_frame();
        // El fichero se puede leer mientras la telemetría lo tiene abierto.
        LT_CHECK_EQ(read_lines(path).size(), std::size_t{3});
    }

    std::vector<std::string> lines = read_lines(path);
    LT_CHECK_EQ(lines.size(), std::size_t{3});
    for (std::size_t i = 0; i < lines.size(); ++i) {
        LT_CHECK(line_has_frame(lines[i], i));
    }

    {
        // Añadir conserva lo anterior; cada instancia numera desde cero.
        lt::Telemetry telemetry;
        LT_CHECK(telemetry.set_sink_file(path, true));
        telemetry.end_frame();
    }
    lines = read_lines(path);
    LT_CHECK_EQ(lines.size(), std::size_t{4});
    if (lines.size() == 4) {
        LT_CHECK(line_has_frame(lines[2], 2));
        LT_CHECK(line_has_frame(lines[3], 0));
    }

    {
        // Sin añadir, el fichero empieza vacío.
        lt::Telemetry telemetry;
        LT_CHECK(telemetry.set_sink_file(path));
        telemetry.end_frame();

        // Cambiar a retrollamada cierra el fichero: lo siguiente ya no llega a él.
        std::vector<std::string> callback_lines;
        telemetry.set_sink_callback(
            [&](std::string_view line) { callback_lines.emplace_back(line); });
        telemetry.end_frame();
        LT_CHECK_EQ(callback_lines.size(), std::size_t{1});

        // Sin destino, el fotograma se cuenta pero no se escribe en ningún sitio.
        telemetry.clear_sink();
        LT_CHECK_EQ(telemetry.end_frame(), std::uint64_t{2});
        LT_CHECK_EQ(callback_lines.size(), std::size_t{1});
    }
    lines = read_lines(path);
    LT_CHECK_EQ(lines.size(), std::size_t{1});

    {
        // Un destino que no se puede abrir no sustituye al que ya había.
        lt::Telemetry telemetry;
        std::vector<std::string> callback_lines;
        telemetry.set_sink_callback(
            [&](std::string_view line) { callback_lines.emplace_back(line); });
        const std::filesystem::path missing =
            std::filesystem::temp_directory_path() / "lt_core_no_such_directory" / "out.jsonl";
        LT_CHECK(!telemetry.set_sink_file(missing));
        telemetry.end_frame();
        LT_CHECK_EQ(callback_lines.size(), std::size_t{1});
    }

    std::filesystem::remove(path, ignored);
    LT_CHECK(!std::filesystem::exists(path, ignored));
}

}  // namespace

int main() {
    test_checker_is_strict();
    test_escaping();
    test_frame_line();
    test_file_sink();
    return lt_test::finish("lt_core.json");
}
