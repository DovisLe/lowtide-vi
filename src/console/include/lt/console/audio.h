#pragma once

#include <string>
#include <vector>

#include "lt/loader/import_policy.h"
#include "lt/loader/title_loader.h"

// Sonido: el hardware de audio de la consola, contestado en silencio.
//
// El juego no necesita oír nada para avanzar, pero sí que el hardware le responda como
// lo haría: la memoria de audio con sus direcciones de 32 bits, el coprocesador que
// acusa recibo de cada orden, las voces XMA que van llenando su anillo de salida y
// gastando su entrada, el descodificador Opus que devuelve un resultado por orden y el
// DSP que completa cada bloque. Todo eso está aquí; lo que no hay es sonido: las
// muestras que se escriben son ceros. Comportamiento leído de la capa de referencia
// (cool_fox, GPL-3.0-or-later): `crates/victory-hle/src/modules/audio.rs` (AcpHal.dll),
// `apu.rs` (xapu.dll), `dsp.rs` (chad.dll) y, para recorrer las tramas XMA sin
// descodificarlas, `crates/victory-formats/src/xma.rs`.
namespace lt::console {

std::vector<loader::OwnExport> audio_exports();

// XAudio2 (su ordinal 1 es XAudio2Create, igual en la consola y en Windows) va a la
// biblioteca de Windows, como hace la capa de referencia: es la misma interfaz.
std::vector<loader::ImportRule> audio_rules();

// Vuelve al estado de recién arrancado: sin memoria de audio, sin voces ni conexiones.
// Solo para las pruebas; los objetos que el juego tenga siguen siendo suyos.
void audio_reset();

// Qué ha hecho el juego con el audio, una línea por pieza, para el informe.
std::vector<std::string> audio_notes();

} // namespace lt::console
