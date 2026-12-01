#pragma once

// La tarjeta de verdad debajo del dispositivo que recibe el juego.
//
// Mientras el juego graba una lista de órdenes, la lista apunta en un formato nuestro
// las órdenes que esta parte sabe ejecutar. Cuando el juego envía sus listas a una cola,
// se reproducen aquí, en el orden de envío, contra un dispositivo de Direct3D 12, y al
// presentar se copia la textura presentada a la ventana.
//
// Reglas de esta parte:
// - una textura del juego solo tiene su pareja en la tarjeta cuando la tarjeta la
//   escribe (se borra, se dibuja en ella o se presenta). Nada de la memoria del juego se
//   copia a la tarjeta «por si acaso», ni se vigila, ni se compara;
// - todas las órdenes a la tarjeta salen de un solo sitio, bajo un cerrojo: las listas
//   del juego son grabaciones baratas, no listas de la tarjeta.
//
// Por ahora sabe: borrar un destino de color, presentar y crear en la tarjeta las
// operaciones de dibujo que las listas ponen (con los sombreadores ya traducidos de la
// caché). Los dibujos todavía solo se cuentan.

#include <cstdint>
#include <string>
#include <vector>

#include "../object.h"

namespace lt::graphics::host {

struct Options {
    bool software = false; // el adaptador por software de Windows, para pruebas sin tarjeta
};

// Crea el dispositivo. Falso, con el motivo, si la máquina no puede.
bool start(const Options& options, std::string& error);
void stop();
bool active();

struct PipelineDescription;

enum class OpKind : std::uint32_t {
    clear_colour, // borrar un destino de color entero
    set_pipeline, // poner una operación de dibujo
};

// Una orden grabada por una lista del juego.
struct Op {
    OpKind kind = OpKind::clear_colour;
    This resource = nullptr;       // la textura del juego sobre la que actúa
    std::uint32_t view_format = 0; // formato de la vista con que la nombró (0 = el suyo)
    float colour[4] = {};
    const PipelineDescription* pipeline = nullptr; // la operación que se pone
};
using Recording = std::vector<Op>;

// Reproduce una grabación: sus órdenes pasan a la tarjeta detrás de las ya reproducidas.
void replay(const Recording& recording);
// Presenta: la textura del juego `source` va a la ventana.
void present(This source);
// El juego ha soltado una textura: su pareja en la tarjeta deja de hacer falta.
void forget(This resource);
// Lo mismo con una operación de dibujo.
void forget_pipeline(const PipelineDescription* description);
// Lee un píxel de la pareja en la tarjeta de `resource` (envía lo pendiente y espera).
bool read_pixel(This resource, std::uint32_t x, std::uint32_t y, std::uint8_t rgba[4]);

std::vector<std::string> summary();

} // namespace lt::graphics::host
