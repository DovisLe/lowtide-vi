// Marcadores en C++: cada función existe para dejar en el ejecutable una forma de
// código concreta que las herramientas posteriores tienen que saber reconocer.
#include "fixture.h"

#include <bit>

namespace lt::fixture {

namespace {

struct Fault {
    std::uint32_t code;
};

// Su destructor es lo que hace observable el desenrollado del marco intermedio.
class UnwindProbe {
public:
    explicit UnwindProbe(std::uint32_t* counter) : counter_(counter) {}
    ~UnwindProbe() { ++*counter_; }
    UnwindProbe(const UnwindProbe&) = delete;
    UnwindProbe& operator=(const UnwindProbe&) = delete;

private:
    std::uint32_t* counter_;
};

}  // namespace

struct Shape {
    virtual ~Shape() = default;
    virtual std::uint64_t area() const = 0;
    virtual std::uint64_t grow(std::uint64_t by) = 0;
};

namespace {

class Rect final : public Shape {
public:
    void reset()
    {
        width_ = 3;
        height_ = 4;
    }
    std::uint64_t area() const override { return width_ * height_; }
    std::uint64_t grow(std::uint64_t by) override
    {
        width_ += by;
        height_ += by;
        return width_ + height_;
    }

private:
    std::uint64_t width_ = 3;
    std::uint64_t height_ = 4;
};

class Triangle final : public Shape {
public:
    void reset()
    {
        base_ = 6;
        height_ = 5;
    }
    std::uint64_t area() const override { return base_ * height_ / 2; }
    std::uint64_t grow(std::uint64_t by) override
    {
        base_ += 2 * by;
        return base_;
    }

private:
    std::uint64_t base_ = 6;
    std::uint64_t height_ = 5;
};

Rect g_rect;
Triangle g_triangle;

}  // namespace

extern "C" {

std::uint64_t fx_riprel_cell = 41;

// Tabla modificable a propósito: es el objetivo del intercambio de punteros.
BinaryOp fx_op_table[kOpCount] = {fx_op_add, fx_op_sub, fx_op_xor, fx_op_rol};

// Sin argumentos ni variables locales para que la primera instrucción sea ya el
// acceso a la variable global, también sin optimizar.
LT_FX_NOINLINE std::uint64_t fx_riprel_global()
{
    return ++fx_riprel_cell;
}

LT_FX_NOINLINE void fx_cxx_throw(std::uint32_t code)
{
    throw Fault{code};
}

LT_FX_NOINLINE std::uint32_t fx_cxx_middle(std::uint32_t code, std::uint32_t* unwound)
{
    UnwindProbe probe(unwound);
    if (code != 0) {
        fx_cxx_throw(code);
    }
    return code;
}

LT_FX_NOINLINE std::uint32_t fx_cxx_catch(std::uint32_t code, std::uint32_t* unwound)
{
    try {
        return fx_cxx_middle(code, unwound);
    } catch (const Fault& fault) {
        return fault.code + kCaughtBias;
    }
}

LT_FX_NOINLINE Shape* fx_virtual_make(std::uint32_t kind)
{
    switch (kind) {
    case 0:
        g_rect.reset();
        return &g_rect;
    case 1:
        g_triangle.reset();
        return &g_triangle;
    default:
        return nullptr;
    }
}

LT_FX_NOINLINE std::uint64_t fx_virtual_call(Shape* shape, std::uint64_t by)
{
    const std::uint64_t grown = shape->grow(by);
    return shape->area() + grown;
}

LT_FX_NOINLINE std::uint64_t fx_op_add(std::uint64_t a, std::uint64_t b)
{
    return a + b;
}

LT_FX_NOINLINE std::uint64_t fx_op_sub(std::uint64_t a, std::uint64_t b)
{
    return a - b;
}

LT_FX_NOINLINE std::uint64_t fx_op_xor(std::uint64_t a, std::uint64_t b)
{
    return a ^ b;
}

LT_FX_NOINLINE std::uint64_t fx_op_rol(std::uint64_t a, std::uint64_t b)
{
    return std::rotl(a, static_cast<int>(b & 63));
}

LT_FX_NOINLINE std::uint64_t fx_table_call(std::uint32_t index, std::uint64_t a, std::uint64_t b)
{
    // Sumar el índice después impide que la llamada indirecta se convierta en un salto.
    const std::uint32_t slot = index % kOpCount;
    return fx_op_table[slot](a, b) + slot;
}

// Dieciséis casos consecutivos con cuerpos distintos: el compilador no puede
// reducirlos a una tabla de valores y emite una tabla de saltos. Los casos 7 y 10
// usan el resultado de una llamada para que la función necesite marco de pila y, con
// él, datos de desenrollado que delimiten su extensión.
LT_FX_NOINLINE std::uint64_t fx_switch_dense(std::uint32_t selector, std::uint64_t value)
{
    switch (selector) {
    case 0:
        return value + 11;
    case 1:
        return value * 3;
    case 2:
        return value ^ 0x5A5A;
    case 3:
        return value >> 3;
    case 4:
        return value << 5;
    case 5:
        return ~value;
    case 6:
        return value - 77;
    case 7:
        return fx_op_rol(value, 9) ^ 1;
    case 8:
        return value / 7;
    case 9:
        return value % 1000;
    case 10:
        return fx_op_add(value, value) + 1;
    case 11:
        return value | 0xF0F0;
    case 12:
        return value & 0x0FF0;
    case 13:
        return value * value;
    case 14:
        return fx_riprel_cell + value;
    case 15:
        return value + selector;
    default:
        return 0;
    }
}

}  // extern "C"

}  // namespace lt::fixture
