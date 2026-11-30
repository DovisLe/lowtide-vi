#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "lt/loader/title_loader.h"

// Mando y teclado: los dispositivos de entrada de la consola, sacados de este equipo.
//
// El juego pide un objeto de entrada, se apunta a los avisos de dispositivo y luego
// pregunta en cada fotograma por la última lectura. Aquí hay un mando que siempre está
// conectado, alimentado a la vez por el teclado (tabla `fallback_buttons` de input.cpp)
// y por todos los mandos XInput de este equipo, y el teclado como dispositivo propio. Un
// hilo lee el estado cada 8 ms y hace una lectura nueva cada vez que cambia. Orden de
// las funciones y comportamiento de la capa de referencia (cool_fox, GPL-3.0-or-later,
// `crates/victory-hle/src/modules/gameinput.rs`).
//
// Teclas del mando de teclado: Intro = A, Retroceso = B, X = X, Y = Y, Esc = Menú,
// Tab = Vista, flechas = cruceta, Q/E = botones superiores, F/H = pulsar los sticks,
// W/A/S/D = stick izquierdo, I/J/K/L = stick derecho, Z/C = gatillos izquierdo y derecho.
// El teclado solo cuenta mientras la ventana de delante es de este proceso.
namespace lt::console {

// Una lectura de mando: gatillos de 0 a 1, sticks de -1 a 1 (arriba positivo).
struct PadState {
    std::uint32_t buttons = 0;
    float left_trigger = 0;
    float right_trigger = 0;
    float left_x = 0;
    float left_y = 0;
    float right_x = 0;
    float right_y = 0;

    bool operator==(const PadState&) const = default;
};
static_assert(sizeof(PadState) == 28);

// Una tecla pulsada: código de exploración (0xE0xx si es extendida), carácter, tecla.
struct KeyState {
    std::uint32_t scan_code = 0;
    std::uint32_t code_point = 0;
    std::uint8_t virtual_key = 0;
    bool dead_key = false;

    bool operator==(const KeyState&) const = default;
};
static_assert(sizeof(KeyState) == 12);

// Botones del mando de la consola.
namespace pad_button {
constexpr std::uint32_t menu = 0x1;
constexpr std::uint32_t view = 0x2;
constexpr std::uint32_t a = 0x4;
constexpr std::uint32_t b = 0x8;
constexpr std::uint32_t x = 0x10;
constexpr std::uint32_t y = 0x20;
constexpr std::uint32_t up = 0x40;
constexpr std::uint32_t down = 0x80;
constexpr std::uint32_t left = 0x100;
constexpr std::uint32_t right = 0x200;
constexpr std::uint32_t left_shoulder = 0x400;
constexpr std::uint32_t right_shoulder = 0x800;
constexpr std::uint32_t left_stick = 0x1000;
constexpr std::uint32_t right_stick = 0x2000;
} // namespace pad_button

// De dónde sale la entrada: este equipo, o uno de mentira en las pruebas.
class InputSource {
public:
    virtual ~InputSource() = default;
    // El mando del hueco `slot` (0 a 3), vacío si no hay.
    virtual std::optional<PadState> pad(int slot) = 0;
    // Las teclas pulsadas.
    virtual std::vector<KeyState> keys() = 0;
    // Velocidad de los motores: el de baja frecuencia (izquierdo) y el de alta.
    virtual void rumble(int slot, std::uint16_t low, std::uint16_t high) = 0;
};

std::vector<loader::OwnExport> input_exports();

// Teclas guionizadas para pruebas sin nadie delante: "<segundos>:<tecla>,..." pulsa la
// tecla 0,2 s a esa hora, "<desde>-<hasta>:<tecla>" la mantiene. Las horas cuentan desde
// esta llamada. Una tecla es una letra, un dígito, o Enter, Esc, Tab, Back, Up, Down,
// Left, Right. Valen con o sin la ventana delante. Falso si el guion no se entiende.
bool input_script(const std::string& script);

// Solo para las pruebas: cambia el origen de la entrada por `source` y empieza de cero
// (sin lecturas ni avisos). Sin hilo, la entrada se lee solo con `input_poll`.
void input_reset(std::unique_ptr<InputSource> source, bool poll_thread);
// Lee la entrada una vez, en este hilo (los avisos de dispositivo corren en él).
void input_poll();

// Cuántas veces ha preguntado el juego por una lectura.
unsigned long long input_reading_requests();

// Qué ha pedido el juego a la entrada, para el informe.
std::vector<std::string> input_notes();

} // namespace lt::console
