#include "lt/titledb/database.h"
#include "lt/titledb/files.h"
#include "lt/titledb/function_table.h"
#include "lt/titledb/hash.h"
#include "lt/titledb/names.h"
#include "lt/titledb/pe.h"
#include "lt/titledb/symbolize.h"

#include "check.h"
#include "pe_builder.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#include <windows.h>

using namespace lt::titledb;

// Funciones propias con dirección conocida: la prueba analiza su propio ejecutable y las
// busca. Exportada una, para que también aparezca en la tabla de exportaciones.
//
// Las dos llaman a otra función a propósito: una función hoja, que ni reserva pila ni
// llama a nadie, no necesita información de desenrollado y por eso no figura en la tabla
// de funciones del ejecutable.
extern "C" __declspec(dllexport) __declspec(noinline) int lt_test_marker(int value)
{
    volatile int scratch = value * 3;
    return scratch + static_cast<int>(GetCurrentProcessId() & 1);
}

namespace {

__declspec(noinline) int unnamed_helper(int value)
{
    volatile int scratch = value ^ 0x55;
    return scratch - static_cast<int>(GetCurrentThreadId() & 1);
}

// Con constructor: obliga al enlazador a emitir el directorio de variables por hilo.
struct ThreadTag {
    ThreadTag() : value(static_cast<int>(GetCurrentThreadId())) {}
    int value;
};
thread_local ThreadTag t_tag;

std::string lower(std::string text)
{
    for (char& c : text) {
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c - 'A' + 'a');
        }
    }
    return text;
}

std::uint32_t rva_of(const void* address)
{
    const auto base = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
    return static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(address) - base);
}

std::filesystem::path own_path()
{
    std::wstring buffer(32768, L'\0');
    const DWORD length = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
    buffer.resize(length);
    return std::filesystem::path(buffer);
}

// Generador determinista: las pruebas no dependen del reloj ni de la suerte.
struct Lcg {
    std::uint64_t state;
    std::uint32_t next()
    {
        state = state * 6364136223846793005ull + 1442695040888963407ull;
        return static_cast<std::uint32_t>(state >> 33);
    }
};

// ---------------------------------------------------------------------------------
// Utilidades sueltas
// ---------------------------------------------------------------------------------

void test_hash()
{
    Sha256 sha;
    LT_CHECK(sha.ok());
    Digest256 digest{};
    const std::string abc = "abc";
    LT_CHECK(sha.digest(std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(abc.data()), abc.size()),
        digest));
    LT_CHECK_EQ(to_hex(digest), std::string("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad")); // lt-guard: allow vector de prueba público de SHA-256

    // El objeto se reutiliza: el segundo cálculo no arrastra nada del primero.
    LT_CHECK(sha.digest({}, digest));
    LT_CHECK_EQ(to_hex(digest), std::string("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855")); // lt-guard: allow vector de prueba público de SHA-256

    std::array<std::uint8_t, 4> bytes{};
    LT_CHECK(from_hex("00ffA5b6", bytes));
    LT_CHECK_EQ(to_hex(bytes), std::string("00ffa5b6"));
    LT_CHECK(!from_hex("00ffA5", bytes));
    LT_CHECK(!from_hex("00ffA5g6", bytes));

    std::uint64_t value = 0;
    LT_CHECK(parse_hex_u64("0x180001000", value));
    LT_CHECK_EQ(value, std::uint64_t{0x180001000ull});
    LT_CHECK(parse_hex_u64("FFFFFFFFFFFFFFFF", value));
    LT_CHECK_EQ(value, ~std::uint64_t{0});
    LT_CHECK(!parse_hex_u64("", value));
    LT_CHECK(!parse_hex_u64("0x", value));
    LT_CHECK(!parse_hex_u64("12g4", value));
    LT_CHECK(!parse_hex_u64("10000000000000000", value));
}

// ---------------------------------------------------------------------------------
// Ejecutable sintético: cada rareza de la tabla de funciones, a propósito
// ---------------------------------------------------------------------------------

struct Synthetic {
    lt_test::PeBuilder builder;
    std::vector<std::uint8_t> file;
};

void runtime_function(std::vector<std::uint8_t>& out, std::uint32_t begin, std::uint32_t end, std::uint32_t unwind)
{
    lt_test::push(out, begin);
    lt_test::push(out, end);
    lt_test::push(out, unwind);
}

Synthetic make_synthetic()
{
    using lt_test::PeBuilder;
    using lt_test::put;
    Synthetic result;
    PeBuilder& pe = result.builder;

    std::vector<std::uint8_t> text(0x1000);
    for (std::size_t i = 0; i < text.size(); ++i) {
        text[i] = static_cast<std::uint8_t>((i * 37 + 11) ^ (i >> 4));
    }
    pe.add_section(".text", PeBuilder::code_flags, text); // 0x1000

    std::vector<std::uint8_t> xdata(0x100, 0);
    // 0x2000: sin encadenar, con manejador de excepciones.
    put<std::uint32_t>(xdata, 0x00, 0x00000009);
    // 0x2010: encadenada, dos códigos, padre = la función de 0x1000.
    put<std::uint32_t>(xdata, 0x10, 0x00020021);
    put<std::uint32_t>(xdata, 0x18, 0x1000);
    put<std::uint32_t>(xdata, 0x1C, 0x1040);
    put<std::uint32_t>(xdata, 0x20, 0x2000);
    // 0x2030: sin nada.
    put<std::uint32_t>(xdata, 0x30, 0x00000001);
    // 0x2040: encadenada con un número impar de códigos (se rellena a dos casillas) y un
    // padre que cae en la imagen pero no tiene fila.
    put<std::uint32_t>(xdata, 0x40, 0x00010021);
    put<std::uint32_t>(xdata, 0x48, 0x5000);
    put<std::uint32_t>(xdata, 0x4C, 0x5010);
    put<std::uint32_t>(xdata, 0x50, 0x2030);
    // 0x2060: encadenada a la de 0x1040, que a su vez lo está a la de 0x1000.
    put<std::uint32_t>(xdata, 0x60, 0x00000021);
    put<std::uint32_t>(xdata, 0x64, 0x1040);
    put<std::uint32_t>(xdata, 0x68, 0x1080);
    put<std::uint32_t>(xdata, 0x6C, 0x2010);
    // 0x2080: versión desconocida.
    put<std::uint32_t>(xdata, 0x80, 0x00000003);
    // 0x2090: encadenada a sí misma.
    put<std::uint32_t>(xdata, 0x90, 0x00000021);
    put<std::uint32_t>(xdata, 0x94, 0x1200);
    put<std::uint32_t>(xdata, 0x98, 0x1240);
    put<std::uint32_t>(xdata, 0x9C, 0x2090);
    pe.add_section(".rdata", PeBuilder::data_flags, xdata); // 0x2000

    std::vector<std::uint8_t> pdata;
    runtime_function(pdata, 0x1000, 0x1040, 0x2000);     // raíz
    runtime_function(pdata, 0x1040, 0x1080, 0x2010);     // fragmento de 0x1000
    runtime_function(pdata, 0x1080, 0x10C0, 0x3000 | 1); // forma indirecta: apunta a la primera entrada
    runtime_function(pdata, 0x10C0, 0x10C0, 0x2030);     // tamaño cero
    runtime_function(pdata, 0x10A0, 0x10E0, 0x2030);     // desordenada y solapada
    runtime_function(pdata, 0x1100, 0x10F0, 0x2030);     // final antes del principio
    runtime_function(pdata, 0x1000, 0x1040, 0x2030);     // repetida
    runtime_function(pdata, 0x2000, 0x2010, 0x2030);     // en una sección de datos
    runtime_function(pdata, 0x1140, 0x1180, 0x2040);     // fragmento huérfano
    runtime_function(pdata, 0x1180, 0x11C0, 0x2060);     // fragmento a dos saltos de 0x1000
    runtime_function(pdata, 0x11C0, 0x1200, 0x2080);     // desenrollado ilegible
    runtime_function(pdata, 0x1200, 0x1240, 0x2090);     // cadena sin fin
    runtime_function(pdata, 0x7000, 0x7010, 0x2030);     // fuera de la imagen
    runtime_function(pdata, 0x1240, 0x1280, 0x9000);     // desenrollado fuera de la imagen
    runtime_function(pdata, 0, 0, 0);
    runtime_function(pdata, 0, 0, 0);
    const std::uint32_t pdata_rva = pe.add_section(".pdata", PeBuilder::data_flags, pdata); // 0x3000
    pe.set_directory(3, pdata_rva, static_cast<std::uint32_t>(pdata.size()));

    std::vector<std::uint8_t> reloc;
    lt_test::push<std::uint32_t>(reloc, 0x1000);
    lt_test::push<std::uint32_t>(reloc, 16);
    lt_test::push<std::uint16_t>(reloc, (10 << 12) | 0x010); // 8 bytes dentro de la raíz
    lt_test::push<std::uint16_t>(reloc, (10 << 12) | 0x03C); // 8 bytes a caballo de dos filas
    lt_test::push<std::uint16_t>(reloc, (3 << 12) | 0x050);  // 4 bytes en la segunda
    lt_test::push<std::uint16_t>(reloc, 0);                  // relleno
    const std::uint32_t reloc_rva = pe.add_section(".reloc", PeBuilder::data_flags, reloc); // 0x4000
    pe.set_directory(5, reloc_rva, static_cast<std::uint32_t>(reloc.size()));

    pe.extra_image_size = 0x1000; // la imagen llega a 0x6000: 0x5000 existe pero está vacío
    result.file = pe.build();
    return result;
}

const FunctionRow* row_at(const TitleDb& db, std::uint32_t rva)
{
    return db.find_start(rva);
}

void test_synthetic_table()
{
    const Synthetic synthetic = make_synthetic();
    TitleDb db;
    FunctionTableStats stats;
    std::string error;
    LT_CHECK(scan_file_bytes(synthetic.file, db, stats, error));
    if (!error.empty()) {
        std::printf("synthetic: %s\n", error.c_str());
    }

    LT_CHECK_EQ(db.image_base, std::uint64_t{0x180000000ull});
    LT_CHECK_EQ(db.image_size, std::uint32_t{0x6000});
    LT_CHECK_EQ(db.entry_rva, std::uint32_t{0x1000});
    LT_CHECK_EQ(db.build_id().size(), std::size_t{64});
    LT_CHECK_EQ(db.short_id(), db.build_id().substr(0, 16));

    LT_CHECK_EQ(stats.directory_entries, std::uint32_t{16});
    LT_CHECK_EQ(stats.empty_entries, std::uint32_t{2});
    LT_CHECK_EQ(stats.rows, std::uint32_t{12});
    LT_CHECK_EQ(stats.unsorted_entries, std::uint32_t{4});
    LT_CHECK_EQ(stats.duplicate_entries, std::uint32_t{1});
    LT_CHECK_EQ(stats.zero_size, std::uint32_t{1});
    LT_CHECK_EQ(stats.bad_range, std::uint32_t{2});
    LT_CHECK_EQ(stats.not_executable, std::uint32_t{1});
    LT_CHECK_EQ(stats.overlapping, std::uint32_t{2});
    LT_CHECK_EQ(stats.bad_unwind, std::uint32_t{3});
    LT_CHECK_EQ(stats.fragments, std::uint32_t{4});
    LT_CHECK_EQ(stats.orphan_fragments, std::uint32_t{1});
    LT_CHECK_EQ(stats.total_bytes, std::uint64_t{0x250});
    LT_CHECK_EQ(stats.anomalies(), std::uint32_t{15});
    LT_CHECK_EQ(db.total_bytes(), std::uint64_t{0x250});
    LT_CHECK_EQ(db.fragment_count(), std::size_t{4});

    LT_CHECK_EQ(db.functions.size(), std::size_t{12});
    LT_CHECK(std::is_sorted(db.functions.begin(), db.functions.end(),
        [](const FunctionRow& a, const FunctionRow& b) { return a.rva < b.rva; }));

    const FunctionRow* root = row_at(db, 0x1000);
    LT_CHECK(root != nullptr);
    if (root != nullptr) {
        // De las dos entradas repetidas gana la primera, que es la que tiene manejador.
        LT_CHECK_EQ(root->flags, std::uint32_t{fn_exception_handler});
        LT_CHECK_EQ(root->size, std::uint32_t{0x40});
        LT_CHECK_EQ(root->parent, std::uint32_t{0x1000});
        LT_CHECK(root->fingerprint != Fingerprint{});
    }
    for (const std::uint32_t rva : {0x1040u, 0x1080u, 0x1180u}) {
        const FunctionRow* fragment = row_at(db, rva);
        LT_CHECK(fragment != nullptr);
        if (fragment != nullptr) {
            LT_CHECK_EQ(fragment->flags, std::uint32_t{fn_fragment});
            LT_CHECK_EQ(fragment->parent, std::uint32_t{0x1000});
        }
    }
    if (const FunctionRow* row = row_at(db, 0x10A0)) {
        LT_CHECK_EQ(row->flags, std::uint32_t{fn_overlaps});
    }
    if (const FunctionRow* row = row_at(db, 0x10C0)) {
        LT_CHECK_EQ(row->flags, std::uint32_t{fn_zero_size | fn_overlaps});
        LT_CHECK_EQ(row->size, std::uint32_t{0});
        LT_CHECK(row->fingerprint == Fingerprint{});
    }
    if (const FunctionRow* row = row_at(db, 0x1100)) {
        LT_CHECK_EQ(row->flags, std::uint32_t{fn_bad_range});
        LT_CHECK_EQ(row->size, std::uint32_t{0});
    }
    if (const FunctionRow* row = row_at(db, 0x1140)) {
        LT_CHECK_EQ(row->flags, std::uint32_t{fn_fragment | fn_orphan_fragment});
        LT_CHECK_EQ(row->parent, std::uint32_t{0x5000});
    }
    for (const std::uint32_t rva : {0x11C0u, 0x1200u, 0x1240u}) {
        const FunctionRow* row = row_at(db, rva);
        LT_CHECK(row != nullptr);
        if (row != nullptr) {
            LT_CHECK_EQ(row->flags, std::uint32_t{fn_bad_unwind});
            LT_CHECK_EQ(row->parent, rva);
        }
    }
    if (const FunctionRow* row = row_at(db, 0x2000)) {
        LT_CHECK_EQ(row->flags, std::uint32_t{fn_not_executable});
        LT_CHECK(row->fingerprint == Fingerprint{});
    }
    LT_CHECK(row_at(db, 0x7000) == nullptr);

    // Búsquedas.
    LT_CHECK(db.find_start(0x1001) == nullptr);
    LT_CHECK(db.find_containing(0x0FFF) == nullptr);
    LT_CHECK(db.find_containing(0x1000) == row_at(db, 0x1000));
    LT_CHECK(db.find_containing(0x103F) == row_at(db, 0x1000));
    LT_CHECK(db.find_containing(0x1040) == row_at(db, 0x1040));
    // Zona solapada: gana la fila más cercana por detrás que la contenga.
    LT_CHECK(db.find_containing(0x10B0) == row_at(db, 0x10A0));
    LT_CHECK(db.find_containing(0x10D0) == row_at(db, 0x10A0));
    LT_CHECK(db.find_containing(0x10F0) == nullptr);
    LT_CHECK(db.find_containing(0x5FFF) == nullptr);

    // Reubicaciones que tocan código: las tres, sin repetir la que pisa dos filas.
    LT_CHECK_EQ(db.code_relocs.size(), std::size_t{3});
    if (db.code_relocs.size() == 3) {
        LT_CHECK(db.code_relocs[0] == (RelocSite{0x1010, 8, 10}));
        LT_CHECK(db.code_relocs[1] == (RelocSite{0x103C, 8, 10}));
        LT_CHECK(db.code_relocs[2] == (RelocSite{0x1050, 4, 3}));
    }
}

// La huella no puede depender de dónde se cargue la imagen ni de nada más que el código.
void test_synthetic_fingerprints()
{
    const Synthetic synthetic = make_synthetic();
    TitleDb original;
    FunctionTableStats stats;
    std::string error;
    LT_CHECK(scan_file_bytes(synthetic.file, original, stats, error));
    const Fingerprint root = row_at(original, 0x1000)->fingerprint;
    const Fingerprint second = row_at(original, 0x1040)->fingerprint;
    const Fingerprint third = row_at(original, 0x1080)->fingerprint;
    LT_CHECK(root != second);
    LT_CHECK(second != third);

    // Cambiar los bytes reubicables no cambia ninguna huella.
    {
        std::vector<std::uint8_t> moved = synthetic.file;
        for (const std::uint32_t rva : {0x1010u, 0x1017u, 0x103Cu, 0x1043u, 0x1050u, 0x1053u}) {
            moved[synthetic.builder.file_offset(rva)] ^= 0xFF;
        }
        TitleDb db;
        LT_CHECK(scan_file_bytes(moved, db, stats, error));
        LT_CHECK(row_at(db, 0x1000)->fingerprint == root);
        LT_CHECK(row_at(db, 0x1040)->fingerprint == second);
        LT_CHECK(row_at(db, 0x1080)->fingerprint == third);
        // Pero el fichero es otro, y la identidad de la compilación también.
        LT_CHECK(db.build_hash != original.build_hash);
    }

    // Cambiar un byte que no es reubicable cambia la huella de su fila y solo esa.
    {
        std::vector<std::uint8_t> patched = synthetic.file;
        patched[synthetic.builder.file_offset(0x1020)] ^= 0x01;
        TitleDb db;
        LT_CHECK(scan_file_bytes(patched, db, stats, error));
        LT_CHECK(row_at(db, 0x1000)->fingerprint != root);
        LT_CHECK(row_at(db, 0x1040)->fingerprint == second);
    }
    // El byte justo después de un punto reubicable ya cuenta.
    for (const std::uint32_t rva : {0x1018u, 0x1044u, 0x1054u, 0x104Fu}) {
        std::vector<std::uint8_t> patched = synthetic.file;
        patched[synthetic.builder.file_offset(rva)] ^= 0x01;
        TitleDb db;
        LT_CHECK(scan_file_bytes(patched, db, stats, error));
        const FunctionRow* owner = db.find_containing(rva);
        LT_CHECK(owner != nullptr);
        if (owner != nullptr) {
            LT_CHECK(owner->fingerprint != row_at(original, owner->rva)->fingerprint);
        }
    }

    // Imagen "cargada" en otra base: se aplican las reubicaciones a una copia en memoria
    // y la huella calculada sobre ella sale igual que la del fichero.
    {
        PeImage image;
        LT_CHECK(PeImage::parse(synthetic.file, image, error));
        std::vector<std::uint8_t> memory(image.headers.image_size);
        LT_CHECK(image.read(0, memory));
        const std::uint64_t delta = 0x7FF612340000ull - image.headers.image_base;
        for (const RelocSite& site : image.relocations) {
            if (site.width == 8) {
                std::uint64_t value = 0;
                std::memcpy(&value, memory.data() + site.rva, 8);
                value += delta;
                std::memcpy(memory.data() + site.rva, &value, 8);
            } else {
                std::uint32_t value = 0;
                std::memcpy(&value, memory.data() + site.rva, 4);
                value += static_cast<std::uint32_t>(delta);
                std::memcpy(memory.data() + site.rva, &value, 4);
            }
        }
        Fingerprinter fingerprinter(original.code_relocs);
        LT_CHECK(fingerprinter.ok());
        for (const FunctionRow& row : original.functions) {
            if (row.size == 0 || (row.flags & (fn_not_executable | fn_bad_range)) != 0) {
                continue;
            }
            Fingerprint computed{};
            LT_CHECK(fingerprint_in_memory(fingerprinter, row, memory.data(), computed));
            LT_CHECK(computed == row.fingerprint);
        }
    }
}

// ---------------------------------------------------------------------------------
// Ficheros hostiles
// ---------------------------------------------------------------------------------

void test_rejections()
{
    const Synthetic synthetic = make_synthetic();
    PeImage image;
    std::string error;

    LT_CHECK(!PeImage::parse({}, image, error));
    LT_CHECK(!error.empty());

    std::vector<std::uint8_t> bad = synthetic.file;
    bad[0] = 'X';
    LT_CHECK(!PeImage::parse(bad, image, error));
    LT_CHECK(lt_test::contains(error, "MZ"));

    bad = synthetic.file;
    lt_test::put<std::uint32_t>(bad, 60, 0xFFFFFFF0u);
    LT_CHECK(!PeImage::parse(bad, image, error));

    bad = synthetic.file;
    lt_test::put<std::uint32_t>(bad, 0x80, 0x00004550u + 1);
    LT_CHECK(!PeImage::parse(bad, image, error));

    {
        lt_test::PeBuilder other = synthetic.builder;
        other.machine = 0x014C;
        const std::vector<std::uint8_t> file = other.build();
        LT_CHECK(!PeImage::parse(file, image, error));
        LT_CHECK(lt_test::contains(error, "AMD64"));
    }
    {
        lt_test::PeBuilder other = synthetic.builder;
        other.magic = 0x10B;
        const std::vector<std::uint8_t> file = other.build();
        LT_CHECK(!PeImage::parse(file, image, error));
        LT_CHECK(lt_test::contains(error, "PE32+"));
    }
    {
        lt_test::PeBuilder other = synthetic.builder;
        other.entry_rva = 0x00100000;
        const std::vector<std::uint8_t> file = other.build();
        LT_CHECK(!PeImage::parse(file, image, error));
    }
    {
        // Directorio de excepciones que se sale de la imagen.
        lt_test::PeBuilder other = synthetic.builder;
        other.set_directory(3, 0x5F00, 0x1000);
        const std::vector<std::uint8_t> file = other.build();
        LT_CHECK(!PeImage::parse(file, image, error));
    }
    {
        // Bloque de reubicaciones más largo que su directorio.
        lt_test::PeBuilder other = synthetic.builder;
        lt_test::put<std::uint32_t>(other.sections[3].data, 4, 64);
        const std::vector<std::uint8_t> file = other.build();
        LT_CHECK(!PeImage::parse(file, image, error));
    }
    {
        // Tabla de importaciones sin terminador: llega al final de la imagen y falla.
        lt_test::PeBuilder other = synthetic.builder;
        other.set_directory(1, 0x1000, 0x100);
        const std::vector<std::uint8_t> file = other.build();
        LT_CHECK(!PeImage::parse(file, image, error));
    }

    // Cualquier recorte del fichero se rechaza o se lee, pero nunca se sale de sus bytes.
    for (std::size_t size = 0; size < synthetic.file.size(); size += 7) {
        std::vector<std::uint8_t> cut(synthetic.file.begin(), synthetic.file.begin() + static_cast<std::ptrdiff_t>(size));
        TitleDb db;
        FunctionTableStats stats;
        (void)scan_file_bytes(cut, db, stats, error);
    }
    LT_CHECK(true);
}

// Bytes al azar sobre un fichero válido: el lector puede aceptarlo o rechazarlo, pero no
// puede colgarse ni leer fuera. Si lo hace, la prueba muere y eso es el fallo.
void fuzz(const std::vector<std::uint8_t>& original, std::size_t region, int rounds, std::uint64_t seed)
{
    Lcg random{seed};
    int accepted = 0;
    for (int round = 0; round < rounds; ++round) {
        std::vector<std::uint8_t> mutated = original;
        const int edits = 1 + static_cast<int>(random.next() % 4);
        for (int i = 0; i < edits; ++i) {
            const std::size_t at = random.next() % region;
            switch (random.next() % 3) {
            case 0:
                mutated[at] = static_cast<std::uint8_t>(random.next());
                break;
            case 1:
                mutated[at] = 0xFF;
                break;
            default:
                mutated[at] ^= static_cast<std::uint8_t>(1u << (random.next() % 8));
                break;
            }
        }
        TitleDb db;
        FunctionTableStats stats;
        std::string error;
        if (scan_file_bytes(mutated, db, stats, error)) {
            ++accepted;
            // Lo aceptado tiene que poder guardarse y volver a leerse igual.
            std::vector<std::uint8_t> bytes;
            TitleDb again;
            LT_CHECK(serialize_db(db, bytes, error));
            LT_CHECK(parse_db(bytes, again, error));
            LT_CHECK(again.functions == db.functions);
        } else {
            LT_CHECK(!error.empty());
        }
    }
    std::printf("fuzz: %d de %d variantes aceptadas\n", accepted, rounds);
}

void test_fuzz_synthetic()
{
    const Synthetic synthetic = make_synthetic();
    // Todo el fichero: cabeceras, código, desenrollado, tabla de funciones y reubicaciones.
    fuzz(synthetic.file, synthetic.file.size(), 4000, 0x1234);
    // Solo las cabeceras, que es donde un byte cambia más cosas.
    fuzz(synthetic.file, 0x400, 4000, 0x9876);
}

// ---------------------------------------------------------------------------------
// El propio ejecutable de la prueba
// ---------------------------------------------------------------------------------

struct Own {
    std::vector<std::uint8_t> file;
    PeImage image;
    TitleDb db;
    FunctionTableStats stats;
    bool ok = false;
};

Own& own()
{
    static Own instance;
    static bool loaded = false;
    if (!loaded) {
        loaded = true;
        std::string error;
        instance.ok = read_file(own_path(), instance.file, error)
            && PeImage::parse(instance.file, instance.image, error)
            && scan_image(instance.image, instance.db, instance.stats, error);
        if (!instance.ok) {
            std::printf("propio ejecutable: %s\n", error.c_str());
        }
    }
    return instance;
}

void test_own_headers()
{
    Own& self = own();
    LT_CHECK(self.ok);
    if (!self.ok) {
        return;
    }
    const auto* base = reinterpret_cast<const std::uint8_t*>(GetModuleHandleW(nullptr));
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);

    LT_CHECK_EQ(self.image.headers.image_size, std::uint32_t{nt->OptionalHeader.SizeOfImage});
    LT_CHECK_EQ(self.image.headers.entry_rva, std::uint32_t{nt->OptionalHeader.AddressOfEntryPoint});
    LT_CHECK_EQ(self.image.headers.timestamp, std::uint32_t{nt->FileHeader.TimeDateStamp});
    LT_CHECK_EQ(self.image.sections.size(), std::size_t{nt->FileHeader.NumberOfSections});
    LT_CHECK_EQ(self.db.image_size, self.image.headers.image_size);

    const PeSection* text = self.image.section_containing(rva_of(&lt_test_marker));
    LT_CHECK(text != nullptr);
    if (text != nullptr) {
        LT_CHECK(text->executable());
    }

    // Leer la imagen desde el fichero da lo mismo que hay en memoria, donde no lo toca
    // el cargador: las cabeceras de sección, por ejemplo.
    std::uint8_t from_file[64];
    LT_CHECK(self.image.read(static_cast<std::uint32_t>(dos->e_lfanew), from_file));
    LT_CHECK(std::memcmp(from_file, base + dos->e_lfanew, 24) == 0);

    // Lectura que se sale de la imagen.
    std::uint8_t tail[16];
    LT_CHECK(!self.image.read(self.image.headers.image_size - 8, tail));
    LT_CHECK(self.image.read(self.image.headers.image_size - 16, tail));
}

void test_own_functions()
{
    Own& self = own();
    if (!self.ok) {
        return;
    }
    const TitleDb& db = self.db;
    std::printf("propio ejecutable: %u filas, %u fragmentos, %u anomalías, %zu reubicaciones en código\n",
        self.stats.rows, self.stats.fragments, self.stats.anomalies(), db.code_relocs.size());

    LT_CHECK(self.stats.rows > 100);
    LT_CHECK_EQ(self.stats.anomalies(), std::uint32_t{0});
    LT_CHECK_EQ(self.stats.rows + self.stats.empty_entries, self.stats.directory_entries);

    const std::uint32_t marker = rva_of(&lt_test_marker);
    const FunctionRow* row = db.find_start(marker);
    LT_CHECK(row != nullptr);
    if (row != nullptr) {
        LT_CHECK(!row->is_fragment());
        LT_CHECK(row->size > 0);
        LT_CHECK(db.find_containing(marker + row->size - 1) == row);
        LT_CHECK(db.find_containing(marker + row->size) != row);
    }
    const FunctionRow* helper = db.find_start(rva_of(&unnamed_helper));
    LT_CHECK(helper != nullptr);
    LT_CHECK(db.find_containing(db.entry_rva) != nullptr);

    // Todo fragmento apunta a una fila que existe y que no es otro fragmento.
    for (const FunctionRow& fragment : db.functions) {
        if (!fragment.is_fragment()) {
            continue;
        }
        const FunctionRow* parent = db.find_start(fragment.parent);
        LT_CHECK(parent != nullptr && !parent->is_fragment());
    }
}

// La propiedad de la que depende todo lo demás: la huella guardada, calculada sobre el
// fichero, coincide con la calculada sobre el código tal y como está cargado.
void test_own_fingerprints_in_memory()
{
    Own& self = own();
    if (!self.ok) {
        return;
    }
    const TitleDb& db = self.db;
    const HMODULE module = GetModuleHandleW(nullptr);
    const bool relocated = reinterpret_cast<std::uint64_t>(module) != db.image_base;
    std::printf("propio ejecutable: base preferida 0x%llx, cargado en 0x%llx%s\n",
        static_cast<unsigned long long>(db.image_base),
        static_cast<unsigned long long>(reinterpret_cast<std::uint64_t>(module)),
        relocated ? " (reubicado)" : "");

    Fingerprinter fingerprinter(db.code_relocs);
    LT_CHECK(fingerprinter.ok());
    std::size_t compared = 0;
    std::size_t different = 0;
    for (const FunctionRow& row : db.functions) {
        if (row.size == 0 || (row.flags & (fn_not_executable | fn_bad_range)) != 0) {
            continue;
        }
        Fingerprint computed{};
        if (!fingerprint_in_memory(fingerprinter, row, module, computed) || computed != row.fingerprint) {
            if (different < 5) {
                std::printf("  huella distinta en +0x%08x (%u bytes)\n", row.rva, row.size);
            }
            ++different;
        }
        ++compared;
    }
    LT_CHECK(compared > 100);
    LT_CHECK_EQ(different, std::size_t{0});

    // Y deja de coincidir en cuanto el código es otro.
    const FunctionRow* marker = db.find_start(rva_of(&lt_test_marker));
    const FunctionRow* helper = db.find_start(rva_of(&unnamed_helper));
    if (marker != nullptr && helper != nullptr) {
        LT_CHECK(marker->fingerprint != helper->fingerprint);
        std::vector<std::uint8_t> copy(marker->size);
        std::memcpy(copy.data(), reinterpret_cast<const std::uint8_t*>(module) + marker->rva, marker->size);
        copy[0] ^= 0x01;
        Fingerprint tampered{};
        LT_CHECK(fingerprinter.compute(copy, marker->rva, tampered));
        LT_CHECK(tampered != marker->fingerprint);
    }
}

void test_own_imports_exports()
{
    Own& self = own();
    if (!self.ok) {
        return;
    }
    const TitleDb& db = self.db;
    const auto* base = reinterpret_cast<const std::uint8_t*>(GetModuleHandleW(nullptr));

    // La carga diferida solo aparece si de verdad se usa la función.
    const DWORD version_size = GetFileVersionInfoSizeW(own_path().c_str(), nullptr);
    (void)version_size;

    const PeImport* normal = nullptr;
    const PeImport* delayed = nullptr;
    for (const PeImport& item : db.imports) {
        if (lower(item.dll) == "kernel32.dll" && item.name == "GetModuleFileNameW" && !item.delay_load) {
            normal = &item;
        }
        if (lower(item.dll) == "version.dll" && item.name == "GetFileVersionInfoSizeW") {
            delayed = &item;
        }
    }
    LT_CHECK(normal != nullptr);
    if (normal != nullptr) {
        LT_CHECK(!normal->by_ordinal);
        // La casilla es la que rellena el cargador: en memoria ya no apunta a la imagen.
        std::uint64_t slot = 0;
        std::memcpy(&slot, base + normal->slot_rva, 8);
        const auto image_begin = reinterpret_cast<std::uint64_t>(base);
        LT_CHECK(slot != 0);
        LT_CHECK(slot < image_begin || slot >= image_begin + db.image_size);
    }
    LT_CHECK(delayed != nullptr);
    if (delayed != nullptr) {
        LT_CHECK(delayed->delay_load);
    }

    const PeExport* exported = nullptr;
    for (const PeExport& item : db.exports) {
        if (item.name == "lt_test_marker") {
            exported = &item;
        }
    }
    LT_CHECK(exported != nullptr);
    if (exported != nullptr) {
        LT_CHECK_EQ(exported->rva, rva_of(&lt_test_marker));
        LT_CHECK(exported->forwarder.empty());
    }

    LT_CHECK(self.image.tls.present);
    LT_CHECK(self.image.tls.index_rva != 0);
    LT_CHECK(t_tag.value != 0);
    LT_CHECK(!self.image.relocations.empty());
}

// ---------------------------------------------------------------------------------
// Fichero de base
// ---------------------------------------------------------------------------------

void test_database_round_trip()
{
    Own& self = own();
    if (!self.ok) {
        return;
    }
    std::string error;
    std::vector<std::uint8_t> bytes;
    LT_CHECK(serialize_db(self.db, bytes, error));
    LT_CHECK(validate_db(bytes, error));

    TitleDb again;
    LT_CHECK(parse_db(bytes, again, error));
    LT_CHECK(again.build_hash == self.db.build_hash);
    LT_CHECK_EQ(again.image_base, self.db.image_base);
    LT_CHECK_EQ(again.image_size, self.db.image_size);
    LT_CHECK_EQ(again.entry_rva, self.db.entry_rva);
    LT_CHECK(again.functions == self.db.functions);
    LT_CHECK(again.imports == self.db.imports);
    LT_CHECK(again.exports == self.db.exports);
    LT_CHECK(again.code_relocs == self.db.code_relocs);

    // Guardar dos veces da exactamente los mismos bytes.
    std::vector<std::uint8_t> second;
    LT_CHECK(serialize_db(again, second, error));
    LT_CHECK(second == bytes);

    // Un solo bit cambiado en cualquier parte y la base se rechaza.
    Lcg random{0xBEEF};
    for (int round = 0; round < 300; ++round) {
        std::vector<std::uint8_t> damaged = bytes;
        damaged[random.next() % damaged.size()] ^= static_cast<std::uint8_t>(1u << (random.next() % 8));
        LT_CHECK(!validate_db(damaged, error));
    }
    // Recortada o con bytes de más, también.
    for (const std::size_t size : {std::size_t{0}, std::size_t{4}, std::size_t{127}, std::size_t{128},
             bytes.size() / 2, bytes.size() - 1}) {
        const std::vector<std::uint8_t> cut(bytes.begin(), bytes.begin() + static_cast<std::ptrdiff_t>(size));
        LT_CHECK(!validate_db(cut, error));
    }
    std::vector<std::uint8_t> longer = bytes;
    longer.push_back(0);
    LT_CHECK(!validate_db(longer, error));

    // En disco.
    const std::filesystem::path folder = std::filesystem::temp_directory_path() / "lt_titledb_tests";
    const std::filesystem::path path = folder / "sub" / database_file_name;
    std::error_code code;
    std::filesystem::remove_all(folder, code);
    LT_CHECK(save_db(path, self.db, error));
    TitleDb loaded;
    LT_CHECK(load_db(path, loaded, error));
    LT_CHECK(loaded.functions == self.db.functions);
    LT_CHECK(!std::filesystem::exists(folder / "sub" / (std::string(database_file_name) + ".tmp")));
    LT_CHECK(!load_db(folder / "no-existe.ltdb", loaded, error));
    LT_CHECK(lt_test::contains(error, "no-existe.ltdb"));
    std::filesystem::remove_all(folder, code);
}

// ---------------------------------------------------------------------------------
// Nombres
// ---------------------------------------------------------------------------------

void test_name_rules()
{
    for (const char* good : {"Main", "rage::grcDevice::EndFrame", "sub_140001000", "a", "_x", "operator<<", "$tmp",
             "ns.Type@2", "~Dtor", "fn_123", "fn_1234567g"}) {
        LT_CHECK(is_valid_name(good));
    }
    for (const char* bad : {"", "1abc", "con espacio", "tab\tulador", "a/b", "a\\b", "a(b)", "fn_00001000",
             "fn_ABCDEF12", "a,b", "\xC3\xB1"}) {
        LT_CHECK(!is_valid_name(bad));
    }
    LT_CHECK(is_valid_name(std::string(200, 'a')));
    LT_CHECK(!is_valid_name(std::string(201, 'a')));

    Evidence evidence = Evidence::deduced;
    LT_CHECK(parse_evidence("leido", evidence) && evidence == Evidence::read);
    LT_CHECK(parse_evidence("le\xC3\xAD" "do", evidence) && evidence == Evidence::read);
    LT_CHECK(parse_evidence("medido", evidence) && evidence == Evidence::measured);
    LT_CHECK(parse_evidence("deducido", evidence) && evidence == Evidence::deduced);
    LT_CHECK(!parse_evidence("seguro", evidence));
    LT_CHECK(!parse_evidence("", evidence));
    LT_CHECK_EQ(evidence_text(Evidence::read), std::string_view("leido"));
}

void test_name_table()
{
    NameTable table;
    std::string error;
    LT_CHECK(table.add(NameEntry{0x3000, "Third", Evidence::read, false, {}, ""}, false, error));
    LT_CHECK(table.add(NameEntry{0x1000, "First", Evidence::measured, false, {}, "nota"}, false, error));
    LT_CHECK(table.add(NameEntry{0x2000, "Second", Evidence::deduced, false, {}, ""}, false, error));
    LT_CHECK_EQ(table.size(), std::size_t{3});
    LT_CHECK_EQ(table.entries()[0].name, std::string("First"));
    LT_CHECK_EQ(table.entries()[2].name, std::string("Third"));
    LT_CHECK(table.find_rva(0x2000) != nullptr);
    LT_CHECK(table.find_rva(0x2001) == nullptr);
    LT_CHECK(table.find_name("Second") != nullptr && table.find_name("Second")->rva == 0x2000);
    LT_CHECK(table.find_name("Nope") == nullptr);

    // Un nombre, una dirección.
    LT_CHECK(!table.add(NameEntry{0x4000, "First", Evidence::read, false, {}, ""}, false, error));
    LT_CHECK(lt_test::contains(error, "First"));
    LT_CHECK(!table.add(NameEntry{0x4000, "First", Evidence::read, false, {}, ""}, true, error));
    // Una dirección, un nombre: cambiarlo exige pedirlo.
    LT_CHECK(!table.add(NameEntry{0x1000, "Renamed", Evidence::read, false, {}, ""}, false, error));
    LT_CHECK(lt_test::contains(error, "First"));
    LT_CHECK(table.add(NameEntry{0x1000, "Renamed", Evidence::read, false, {}, ""}, true, error));
    LT_CHECK(table.find_name("First") == nullptr);
    LT_CHECK(table.find_name("Renamed") != nullptr);
    // El nombre liberado vuelve a estar disponible.
    LT_CHECK(table.add(NameEntry{0x4000, "First", Evidence::read, false, {}, ""}, false, error));
    // Mismo nombre en la misma dirección: actualiza sin pedir nada.
    LT_CHECK(table.add(NameEntry{0x2000, "Second", Evidence::measured, false, {}, "ahora medido"}, false, error));
    LT_CHECK(table.find_rva(0x2000)->evidence == Evidence::measured);

    LT_CHECK(!table.add(NameEntry{0x5000, "mal nombre", Evidence::read, false, {}, ""}, false, error));
    LT_CHECK(!table.add(NameEntry{0x5000, "Ok", Evidence::read, false, {}, "nota\ncon salto"}, false, error));
    LT_CHECK_EQ(table.size(), std::size_t{4});

    LT_CHECK(table.remove(0x4000));
    LT_CHECK(!table.remove(0x4000));
    LT_CHECK(table.find_name("First") == nullptr);

    // Ida y vuelta por el fichero de texto.
    NameEntry stamped{0x6000, "Stamped", Evidence::read, true, {}, "con huella y tilde: se\xC3\xB1" "al"};
    for (std::size_t i = 0; i < stamped.fingerprint.size(); ++i) {
        stamped.fingerprint[i] = static_cast<std::uint8_t>(i * 17 + 3);
    }
    LT_CHECK(table.add(stamped, false, error));
    const std::string text = serialize_names(table, "0123456789abcdef");
    LT_CHECK(lt_test::contains(text, "0123456789abcdef"));
    NameTable parsed;
    std::vector<NameIssue> issues;
    LT_CHECK(parse_names(text, parsed, issues));
    LT_CHECK(issues.empty());
    LT_CHECK(parsed.entries() == table.entries());
    LT_CHECK_EQ(serialize_names(parsed, "0123456789abcdef"), text);

    // Con finales de línea de Windows y marca de orden de bytes.
    std::string windows = "\xEF\xBB\xBF";
    for (const char c : text) {
        if (c == '\n') {
            windows += '\r';
        }
        windows += c;
    }
    LT_CHECK(parse_names(windows, parsed, issues));
    LT_CHECK(parsed.entries() == table.entries());
}

void test_name_file_errors()
{
    NameTable table;
    std::vector<NameIssue> issues;
    const std::string text =
        "# comentario\n"
        "\n"
        "0x00001000\tGood\tleido\t-\tnota\n"
        "0x00002000\tSinNota\tmedido\t-\n"
        "0x00003000 Espacios leido -\n"
        "zzzz\tBadAddress\tleido\t-\t\n"
        "0x100000000\tTooBig\tleido\t-\t\n"
        "0x00004000\tBadEvidence\tseguro\t-\t\n"
        "0x00005000\tBadPrint\tleido\tabcd\t\n"
        "0x00006000\tGood\tleido\t-\t\n"
        "0x00001000\tOther\tleido\t-\t\n"
        "0x00007000\tbad name\tleido\t-\t\n"
        "0x00008000\tOk\tleido\t00112233445566778899aabbccddeeff\t\n";
    LT_CHECK(!parse_names(text, table, issues));
    LT_CHECK_EQ(issues.size(), std::size_t{8});
    if (issues.size() == 8) {
        LT_CHECK_EQ(issues[0].line, std::size_t{5});
        LT_CHECK_EQ(issues[1].line, std::size_t{6});
        LT_CHECK_EQ(issues[7].line, std::size_t{12});
        for (const NameIssue& issue : issues) {
            LT_CHECK(!issue.message.empty());
        }
    }
    // Lo que sí se entiende queda en la tabla.
    LT_CHECK_EQ(table.size(), std::size_t{3});
    LT_CHECK(table.find_name("Ok") != nullptr && table.find_name("Ok")->has_fingerprint);
    LT_CHECK(table.find_name("SinNota") != nullptr);

    const std::filesystem::path folder = std::filesystem::temp_directory_path() / "lt_titledb_names";
    std::error_code code;
    std::filesystem::remove_all(folder, code);
    std::string error;
    NameTable loaded;
    // Sin fichero: tabla vacía y ningún error.
    LT_CHECK(load_names(folder / names_file_name, loaded, error));
    LT_CHECK(loaded.empty());
    LT_CHECK(save_names(folder / names_file_name, table, "feedfacefeedface", error));
    LT_CHECK(load_names(folder / names_file_name, loaded, error));
    LT_CHECK(loaded.entries() == table.entries());
    std::filesystem::remove_all(folder, code);
}

void test_import_and_check()
{
    Own& self = own();
    if (!self.ok) {
        return;
    }
    const TitleDb& db = self.db;
    const std::uint32_t marker = rva_of(&lt_test_marker);
    const std::uint32_t helper = rva_of(&unnamed_helper);
    const FunctionRow* marker_row = db.find_start(marker);
    LT_CHECK(marker_row != nullptr);
    if (marker_row == nullptr) {
        return;
    }

    char line[256];
    std::string text = "# lista de prueba\n";
    // Dirección absoluta respecto a la base preferida, con nota.
    std::snprintf(line, sizeof(line), "0x%llx\tMarker\tmedido\tvista en ejecución\n",
        static_cast<unsigned long long>(db.image_base + marker));
    text += line;
    // Relativa, separada por espacios y sin evidencia.
    std::snprintf(line, sizeof(line), "%x Helper\n", helper);
    text += line;
    // Dentro de una función, no al principio.
    std::snprintf(line, sizeof(line), "%x\tInside\tleido\n", marker + 1);
    text += line;
    text += "0xFFFFFFFFFFFF\tFar\tleido\n";
    text += "nada\tNoAddress\n";
    std::snprintf(line, sizeof(line), "%x\tbad name\n", helper);
    text += line;
    std::snprintf(line, sizeof(line), "%x\tHelper2\tseguro\n", helper);
    text += line;
    text += "solo_una_columna\n";
    // Nombre ya usado por otra dirección.
    std::snprintf(line, sizeof(line), "%x\tMarker\n", helper);
    text += line;

    NameTable table;
    ImportReport report;
    LT_CHECK(!import_names(db, text, table, ImportOptions{}, report));
    LT_CHECK_EQ(report.added, std::size_t{2});
    LT_CHECK_EQ(report.updated, std::size_t{0});
    LT_CHECK_EQ(report.issues.size(), std::size_t{7});
    if (report.issues.size() == 7) {
        LT_CHECK_EQ(report.issues[0].line, std::size_t{4});
        LT_CHECK(lt_test::contains(report.issues[0].message, "dentro"));
        LT_CHECK_EQ(report.issues[6].line, std::size_t{10});
    }

    const NameEntry* entry = table.find_name("Marker");
    LT_CHECK(entry != nullptr);
    if (entry != nullptr) {
        LT_CHECK_EQ(entry->rva, marker);
        LT_CHECK(entry->evidence == Evidence::measured);
        LT_CHECK(entry->has_fingerprint);
        LT_CHECK(entry->fingerprint == marker_row->fingerprint);
        LT_CHECK_EQ(entry->note, std::string("vista en ejecuci\xC3\xB3n"));
    }
    entry = table.find_name("Helper");
    LT_CHECK(entry != nullptr && entry->rva == helper && entry->evidence == Evidence::deduced);

    // Repetir la misma lista no cambia nada.
    ImportReport second;
    std::snprintf(line, sizeof(line), "%x\tMarker\tmedido\tvista en ejecuci\xC3\xB3n\n", marker);
    LT_CHECK(import_names(db, line, table, ImportOptions{}, second));
    LT_CHECK_EQ(second.unchanged, std::size_t{1});
    LT_CHECK_EQ(second.added + second.updated, std::size_t{0});

    // Cambiar el nombre exige pedirlo.
    ImportReport third;
    std::snprintf(line, sizeof(line), "%x\tHelperRenamed\tleido\n", helper);
    LT_CHECK(!import_names(db, line, table, ImportOptions{}, third));
    LT_CHECK(table.find_name("Helper") != nullptr);
    ImportOptions replace;
    replace.replace = true;
    ImportReport fourth;
    LT_CHECK(import_names(db, line, table, replace, fourth));
    LT_CHECK_EQ(fourth.updated, std::size_t{1});
    LT_CHECK(table.find_name("Helper") == nullptr);
    LT_CHECK(table.find_name("HelperRenamed") != nullptr);

    // Comprobación contra la base: todo en orden.
    std::vector<NameCheck> checks = check_names(db, table);
    LT_CHECK_EQ(checks.size(), table.size());
    for (const NameCheck& check : checks) {
        LT_CHECK(check.status == NameStatus::ok);
    }

    // Una huella que ya no coincide, una dirección que no es función y una sin huella.
    NameTable stale;
    std::string error;
    NameEntry changed = *table.find_name("Marker");
    changed.fingerprint[0] ^= 0xFF;
    LT_CHECK(stale.add(changed, false, error));
    LT_CHECK(stale.add(NameEntry{marker + 1, "NotAFunction", Evidence::read, false, {}, ""}, false, error));
    LT_CHECK(stale.add(NameEntry{helper, "NoPrint", Evidence::read, false, {}, ""}, false, error));
    checks = check_names(db, stale);
    LT_CHECK_EQ(checks.size(), std::size_t{3});
    for (const NameCheck& check : checks) {
        if (check.entry->name == "Marker") {
            LT_CHECK(check.status == NameStatus::fingerprint_mismatch);
        } else if (check.entry->name == "NotAFunction") {
            LT_CHECK(check.status == NameStatus::not_a_function);
        } else {
            LT_CHECK(check.status == NameStatus::no_fingerprint);
        }
    }

    // Los fragmentos no se nombran: el nombre va en su función.
    const Synthetic synthetic = make_synthetic();
    TitleDb synthetic_db;
    FunctionTableStats stats;
    LT_CHECK(scan_file_bytes(synthetic.file, synthetic_db, stats, error));
    NameTable synthetic_names;
    ImportReport fragment_report;
    LT_CHECK(!import_names(synthetic_db, "0x1040\tFragment\n0x180001000\tRoot\tleido\n", synthetic_names,
        ImportOptions{}, fragment_report));
    LT_CHECK_EQ(fragment_report.added, std::size_t{1});
    LT_CHECK_EQ(fragment_report.issues.size(), std::size_t{1});
    if (!fragment_report.issues.empty()) {
        LT_CHECK(lt_test::contains(fragment_report.issues[0].message, "fragmento"));
    }
}

// ---------------------------------------------------------------------------------
// Direcciones y nombres
// ---------------------------------------------------------------------------------

void test_symbolizer()
{
    const Synthetic synthetic = make_synthetic();
    TitleDb db;
    FunctionTableStats stats;
    std::string error;
    LT_CHECK(scan_file_bytes(synthetic.file, db, stats, error));

    NameTable names;
    ImportReport report;
    LT_CHECK(import_names(db, "0x1000\tRoot\tleido\n0x11C0\tBroken\tdeducido\n", names, ImportOptions{}, report));

    const Symbolizer plain(db);
    const Symbolizer named(db, &names);

    LT_CHECK_EQ(plain.describe(0x1000), std::string("fn_00001000"));
    LT_CHECK_EQ(plain.describe(0x1004), std::string("fn_00001000+0x4"));
    LT_CHECK_EQ(named.describe(0x1000), std::string("Root"));
    LT_CHECK_EQ(named.describe(0x103F), std::string("Root+0x3f"));
    // Los fragmentos llevan el nombre de su función y dicen que lo son.
    LT_CHECK_EQ(named.describe(0x1040), std::string("Root[frag 0x00001040]"));
    LT_CHECK_EQ(named.describe(0x1048), std::string("Root[frag 0x00001040]+0x8"));
    LT_CHECK_EQ(named.describe(0x1188), std::string("Root[frag 0x00001180]+0x8"));
    LT_CHECK_EQ(plain.describe(0x1150), std::string("fn_00005000[frag 0x00001140, sin padre]+0x10"));
    LT_CHECK_EQ(named.describe(0x11C4), std::string("Broken+0x4"));
    // Fila de tamaño cero: su inicio es suyo.
    LT_CHECK_EQ(plain.describe(0x1100), std::string("fn_00001100"));
    LT_CHECK_EQ(plain.describe(0x10F8), std::string("imagen+0x10f8"));
    LT_CHECK_EQ(plain.describe(0x5000), std::string("imagen+0x5000"));
    LT_CHECK_EQ(plain.describe(0x6000), std::string("fuera de la imagen"));
    LT_CHECK_EQ(named.describe_address(0x180001004ull), std::string("Root+0x4"));
    LT_CHECK_EQ(named.describe_address(0x1004), std::string("Root+0x4"));
    LT_CHECK_EQ(named.describe_address(0x150000000ull), std::string("fuera de la imagen"));

    const Resolved resolved = named.resolve(0x1048);
    LT_CHECK(resolved.in_image);
    LT_CHECK(resolved.row != nullptr && resolved.row->rva == 0x1040);
    LT_CHECK(resolved.function != nullptr && resolved.function->rva == 0x1000);
    LT_CHECK_EQ(resolved.offset, std::uint32_t{8});
    LT_CHECK(resolved.name != nullptr && resolved.name->name == "Root");

    std::uint32_t rva = 0;
    LT_CHECK(named.address_of("Root", rva) && rva == 0x1000);
    LT_CHECK(named.address_of("fn_00001240", rva) && rva == 0x1240);
    LT_CHECK(plain.address_of("fn_00001000", rva) && rva == 0x1000);
    // Con nombre puesto, el genérico deja de valer: cada función tiene un solo nombre.
    LT_CHECK(!named.address_of("fn_00001000", rva));
    LT_CHECK(!named.address_of("fn_00001001", rva));
    LT_CHECK(!named.address_of("Nope", rva));
    LT_CHECK(!plain.address_of("Root", rva));

    std::uint32_t converted = 0;
    LT_CHECK(address_to_rva(db, 0x180001234ull, converted) && converted == 0x1234);
    LT_CHECK(address_to_rva(db, 0x1234, converted) && converted == 0x1234);
    LT_CHECK(!address_to_rva(db, 0x6000, converted));
    LT_CHECK(!address_to_rva(db, 0x180006000ull, converted));

    // Con el propio ejecutable: exportaciones e importaciones.
    Own& self = own();
    if (!self.ok) {
        return;
    }
    const std::uint32_t marker = rva_of(&lt_test_marker);
    const std::uint32_t helper = rva_of(&unnamed_helper);
    const Symbolizer own_plain(self.db);
    LT_CHECK_EQ(own_plain.describe(marker), std::string("lt_test_marker"));
    LT_CHECK_EQ(own_plain.describe(marker + 2), std::string("lt_test_marker+0x2"));
    LT_CHECK(own_plain.address_of("lt_test_marker", rva) && rva == marker);
    LT_CHECK(lt_test::contains(own_plain.describe(helper), "fn_"));
    LT_CHECK(own_plain.address_of(own_plain.describe(helper), rva) && rva == helper);

    NameTable own_names;
    char line[128];
    std::snprintf(line, sizeof(line), "%x\tMarker\tleido\n", marker);
    LT_CHECK(import_names(self.db, line, own_names, ImportOptions{}, report));
    const Symbolizer own_named(self.db, &own_names);
    LT_CHECK_EQ(own_named.describe(marker + 2), std::string("Marker+0x2"));
    // El nombre puesto a mano tapa al exportado.
    LT_CHECK(!own_named.address_of("lt_test_marker", rva));
    LT_CHECK(own_named.address_of("Marker", rva) && rva == marker);

    for (const PeImport& item : self.db.imports) {
        if (item.name == "GetModuleFileNameW" && !item.delay_load) {
            LT_CHECK_EQ(lower(own_plain.describe(item.slot_rva)), std::string("imp:kernel32.dll!getmodulefilenamew"));
            LT_CHECK(lt_test::contains(own_plain.describe(item.slot_rva + 4), "+0x4"));
            LT_CHECK(own_plain.resolve(item.slot_rva).import_slot == &item);
        }
    }
}

void test_fuzz_own()
{
    Own& self = own();
    if (!self.ok) {
        return;
    }
    // Las cabeceras del ejecutable real, que tiene importaciones, exportaciones y TLS.
    fuzz(self.file, std::min<std::size_t>(self.file.size(), 0x400), 300, 0x5150);
}

} // namespace

int main()
{
    // Sin esto la consola de Windows muestra mal las tildes de los mensajes.
    SetConsoleOutputCP(CP_UTF8);

    (void)unnamed_helper(lt_test_marker(1));

    test_hash();
    test_synthetic_table();
    test_synthetic_fingerprints();
    test_rejections();
    test_fuzz_synthetic();
    test_own_headers();
    test_own_functions();
    test_own_fingerprints_in_memory();
    test_own_imports_exports();
    test_database_round_trip();
    test_name_rules();
    test_name_table();
    test_name_file_errors();
    test_import_and_check();
    test_symbolizer();
    test_fuzz_own();
    return lt_test::finish("lt_titledb");
}
