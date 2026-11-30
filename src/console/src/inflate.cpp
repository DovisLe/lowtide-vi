#include "lt/console/inflate.h"

#include <cstring>

namespace lt::console {

namespace {

constexpr int max_bits = 15;
constexpr int fast_bits = 10;

// Lector de bits, del menos significativo al más, como manda deflate.
class Bits {
public:
    explicit Bits(std::span<const std::uint8_t> source) : data_(source.data()), size_(source.size()) {}

    // Deja al menos `count` bits disponibles si la entrada los tiene.
    void fill(int count)
    {
        while (available_ < count && at_ < size_) {
            buffer_ |= std::uint64_t{data_[at_++]} << available_;
            available_ += 8;
        }
    }

    std::uint32_t peek(int count)
    {
        fill(count);
        return static_cast<std::uint32_t>(buffer_ & ((std::uint64_t{1} << count) - 1));
    }

    bool drop(int count)
    {
        if (available_ < count) {
            return false;
        }
        buffer_ >>= count;
        available_ -= count;
        return true;
    }

    bool take(int count, std::uint32_t& value)
    {
        value = peek(count);
        return drop(count);
    }

    // Tira los bits sueltos hasta el siguiente byte entero.
    void align() { drop(available_ & 7); }

    // Bytes enteros, tal cual: para los bloques sin comprimir.
    bool bytes(std::uint8_t* out, std::size_t count)
    {
        while (count != 0 && available_ >= 8) {
            *out++ = static_cast<std::uint8_t>(buffer_);
            buffer_ >>= 8;
            available_ -= 8;
            --count;
        }
        if (count > size_ - at_) {
            return false;
        }
        std::memcpy(out, data_ + at_, count);
        at_ += count;
        return true;
    }

private:
    const std::uint8_t* data_;
    std::size_t size_;
    std::size_t at_ = 0;
    std::uint64_t buffer_ = 0;
    int available_ = 0;
};

// Un código de Huffman canónico, descrito por la longitud de cada símbolo.
class Huffman {
public:
    bool build(const std::uint8_t* lengths, int symbols)
    {
        std::memset(count_, 0, sizeof(count_));
        std::memset(fast_, 0, sizeof(fast_));
        for (int symbol = 0; symbol < symbols; ++symbol) {
            ++count_[lengths[symbol]];
        }
        count_[0] = 0;
        // Un código no puede tener más palabras de las que caben en su longitud.
        int left = 1;
        for (int length = 1; length <= max_bits; ++length) {
            left = (left << 1) - count_[length];
            if (left < 0) {
                return false;
            }
        }
        int offsets[max_bits + 2] = {};
        for (int length = 1; length <= max_bits; ++length) {
            offsets[length + 1] = offsets[length] + count_[length];
        }
        for (int symbol = 0; symbol < symbols; ++symbol) {
            if (lengths[symbol] != 0) {
                symbol_[offsets[lengths[symbol]]++] = static_cast<std::uint16_t>(symbol);
            }
        }
        // Tabla directa para los códigos cortos: se indexa con los próximos bits de la
        // entrada y da el símbolo y cuántos bits ocupa.
        int code = 0;
        int index = 0;
        for (int length = 1; length <= fast_bits; ++length) {
            for (int n = 0; n < count_[length]; ++n, ++code, ++index) {
                std::uint32_t reversed = 0;
                for (int bit = 0; bit < length; ++bit) {
                    reversed |= ((static_cast<std::uint32_t>(code) >> bit) & 1u) << (length - 1 - bit);
                }
                const auto entry = static_cast<std::uint16_t>((symbol_[index] << 4) | length);
                for (std::uint32_t slot = reversed; slot < (1u << fast_bits); slot += 1u << length) {
                    fast_[slot] = entry;
                }
            }
            code <<= 1;
        }
        return true;
    }

    // Devuelve el símbolo siguiente, o -1 si los bits no forman ninguno.
    int decode(Bits& bits) const
    {
        const std::uint16_t entry = fast_[bits.peek(fast_bits)];
        if (entry != 0) {
            return bits.drop(entry & 15) ? entry >> 4 : -1;
        }
        // Códigos largos: bit a bit, comparando con el primer código de cada longitud.
        int code = 0;
        int first = 0;
        int index = 0;
        for (int length = 1; length <= max_bits; ++length) {
            std::uint32_t bit = 0;
            if (!bits.take(1, bit)) {
                return -1;
            }
            code |= static_cast<int>(bit);
            const int count = count_[length];
            if (code - count < first) {
                return symbol_[index + (code - first)];
            }
            index += count;
            first = (first + count) << 1;
            code <<= 1;
        }
        return -1;
    }

private:
    int count_[max_bits + 1] = {};
    std::uint16_t symbol_[288] = {};
    std::uint16_t fast_[1 << fast_bits] = {};
};

constexpr std::uint16_t length_base[29] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
    35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
constexpr std::uint8_t length_extra[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
constexpr std::uint16_t distance_base[30] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193,
    257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
constexpr std::uint8_t distance_extra[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10,
    11, 11, 12, 12, 13, 13};

// Un bloque comprimido: literales y copias de lo ya escrito.
bool codes(Bits& bits, const Huffman& literals, const Huffman& distances, std::span<std::uint8_t> out, std::size_t& written)
{
    for (;;) {
        bits.fill(48);
        const int symbol = literals.decode(bits);
        if (symbol < 0) {
            return false;
        }
        if (symbol < 256) {
            if (written == out.size()) {
                return false;
            }
            out[written++] = static_cast<std::uint8_t>(symbol);
            continue;
        }
        if (symbol == 256) {
            return true;
        }
        if (symbol > 285) {
            return false;
        }
        std::uint32_t extra = 0;
        if (!bits.take(length_extra[symbol - 257], extra)) {
            return false;
        }
        std::size_t length = length_base[symbol - 257] + extra;
        const int distance_symbol = distances.decode(bits);
        if (distance_symbol < 0 || distance_symbol > 29 || !bits.take(distance_extra[distance_symbol], extra)) {
            return false;
        }
        const std::size_t distance = distance_base[distance_symbol] + extra;
        if (distance > written || length > out.size() - written) {
            return false;
        }
        // Byte a byte: el origen y el destino pueden solaparse, y eso repite el patrón.
        const std::uint8_t* from = out.data() + written - distance;
        std::uint8_t* to = out.data() + written;
        for (std::size_t index = 0; index < length; ++index) {
            to[index] = from[index];
        }
        written += length;
    }
}

bool dynamic_tables(Bits& bits, Huffman& literals, Huffman& distances)
{
    static constexpr std::uint8_t order[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
    std::uint32_t literal_count = 0;
    std::uint32_t distance_count = 0;
    std::uint32_t length_count = 0;
    if (!bits.take(5, literal_count) || !bits.take(5, distance_count) || !bits.take(4, length_count)) {
        return false;
    }
    literal_count += 257;
    distance_count += 1;
    length_count += 4;
    if (literal_count > 286 || distance_count > 30) {
        return false;
    }
    std::uint8_t lengths[320] = {};
    for (std::uint32_t index = 0; index < length_count; ++index) {
        std::uint32_t value = 0;
        if (!bits.take(3, value)) {
            return false;
        }
        lengths[order[index]] = static_cast<std::uint8_t>(value);
    }
    Huffman length_code;
    if (!length_code.build(lengths, 19)) {
        return false;
    }
    std::memset(lengths, 0, sizeof(lengths));
    std::uint32_t index = 0;
    while (index < literal_count + distance_count) {
        const int symbol = length_code.decode(bits);
        if (symbol < 0) {
            return false;
        }
        if (symbol < 16) {
            lengths[index++] = static_cast<std::uint8_t>(symbol);
            continue;
        }
        std::uint8_t repeated = 0;
        std::uint32_t times = 0;
        if (symbol == 16) {
            if (index == 0 || !bits.take(2, times)) {
                return false;
            }
            repeated = lengths[index - 1];
            times += 3;
        } else if (symbol == 17) {
            if (!bits.take(3, times)) {
                return false;
            }
            times += 3;
        } else {
            if (!bits.take(7, times)) {
                return false;
            }
            times += 11;
        }
        if (index + times > literal_count + distance_count) {
            return false;
        }
        while (times-- != 0) {
            lengths[index++] = repeated;
        }
    }
    // Sin símbolo de fin de bloque no se podría terminar nunca.
    return lengths[256] != 0 && literals.build(lengths, static_cast<int>(literal_count)) &&
        distances.build(lengths + literal_count, static_cast<int>(distance_count));
}

void fixed_tables(Huffman& literals, Huffman& distances)
{
    std::uint8_t lengths[288];
    for (int symbol = 0; symbol < 288; ++symbol) {
        lengths[symbol] = symbol < 144 ? 8 : symbol < 256 ? 9 : symbol < 280 ? 7 : 8;
    }
    literals.build(lengths, 288);
    std::memset(lengths, 5, 30);
    distances.build(lengths, 30);
}

} // namespace

std::ptrdiff_t inflate_zlib(std::span<const std::uint8_t> source, std::span<std::uint8_t> out)
{
    // Cabecera zlib: método 8 (deflate), ventana de hasta 32 KiB, sin diccionario.
    if (source.size() < 2 || (source[0] & 0x0F) != 8 || (source[0] >> 4) > 7 ||
        ((std::uint32_t{source[0]} << 8) | source[1]) % 31 != 0 || (source[1] & 0x20) != 0) {
        return -1;
    }
    Bits bits(source.subspan(2));
    std::size_t written = 0;
    Huffman literals;
    Huffman distances;
    for (;;) {
        std::uint32_t last = 0;
        std::uint32_t kind = 0;
        if (!bits.take(1, last) || !bits.take(2, kind)) {
            return -1;
        }
        if (kind == 0) {
            bits.align();
            std::uint8_t header[4];
            if (!bits.bytes(header, 4)) {
                return -1;
            }
            const std::uint32_t length = header[0] | (std::uint32_t{header[1]} << 8);
            const std::uint32_t check = header[2] | (std::uint32_t{header[3]} << 8);
            if ((length ^ check) != 0xFFFF || length > out.size() - written || !bits.bytes(out.data() + written, length)) {
                return -1;
            }
            written += length;
        } else if (kind == 1) {
            fixed_tables(literals, distances);
            if (!codes(bits, literals, distances, out, written)) {
                return -1;
            }
        } else if (kind == 2) {
            if (!dynamic_tables(bits, literals, distances) || !codes(bits, literals, distances, out, written)) {
                return -1;
            }
        } else {
            return -1;
        }
        if (last != 0) {
            break;
        }
    }
    // Suma de comprobación del final (Adler-32), si viene.
    bits.align();
    std::uint8_t tail[4];
    if (bits.bytes(tail, 4)) {
        std::uint32_t a = 1;
        std::uint32_t b = 0;
        std::size_t index = 0;
        while (index < written) {
            const std::size_t end = index + 5552 < written ? index + 5552 : written;
            for (; index < end; ++index) {
                a += out[index];
                b += a;
            }
            a %= 65521;
            b %= 65521;
        }
        const std::uint32_t stored =
            (std::uint32_t{tail[0]} << 24) | (std::uint32_t{tail[1]} << 16) | (std::uint32_t{tail[2]} << 8) | tail[3];
        if (stored != ((b << 16) | a)) {
            return -1;
        }
    }
    return static_cast<std::ptrdiff_t>(written);
}

} // namespace lt::console
