#include "update_archive.h"

#include "win32_support.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <stdexcept>
#include <span>
#include <vector>

namespace pr {
namespace {

constexpr size_t executable_limit = 64 * 1024 * 1024;

[[noreturn]] void invalid_zip() { throw std::invalid_argument("Invalid update ZIP"); }

uint16_t u16(std::string_view bytes, size_t at) {
    if (at > bytes.size() || bytes.size() - at < 2) invalid_zip();
    return static_cast<uint16_t>(static_cast<uint8_t>(bytes[at]) |
                                 (static_cast<unsigned>(static_cast<uint8_t>(bytes[at + 1])) << 8));
}

uint32_t u32(std::string_view bytes, size_t at) {
    return u16(bytes, at) | (static_cast<uint32_t>(u16(bytes, at + 2)) << 16);
}

class Bits {
public:
    explicit Bits(std::string_view bytes) : bytes_(bytes) {}
    unsigned take(unsigned count) {
        while (count > available_) {
            if (bytes_.empty()) invalid_zip();
            buffer_ |= static_cast<unsigned>(static_cast<uint8_t>(bytes_.front())) << available_;
            bytes_.remove_prefix(1);
            available_ += 8;
        }
        const unsigned result = buffer_ & ((1u << count) - 1);
        buffer_ >>= count;
        available_ -= count;
        return result;
    }
    void align() { take(available_ % 8); }
    bool consumed() const { return bytes_.empty() && available_ < 8; }
private:
    std::string_view bytes_;
    unsigned buffer_{};
    unsigned available_{};
};

class Huffman {
public:
    explicit Huffman(std::span<const unsigned> lengths) {
        std::array<int, 16> count{};
        for (const auto length : lengths) {
            if (length > 15) invalid_zip();
            if (length) ++count[length];
        }
        std::array<int, 16> next{};
        for (size_t len = 1; len < count.size(); ++len) {
            next[len] = (next[len - 1] + count[len - 1]) * 2;
            if (next[len] + count[len] > (1 << len)) invalid_zip();
        }
        for (size_t symbol = 0; symbol < lengths.size(); ++symbol) {
            const auto len = lengths[symbol];
            if (!len) continue;
            const auto code = next[len]++;
            int node = 0;
            for (unsigned pos = len; pos > 0; --pos) {
                const int bit = (code >> (pos - 1)) & 1;
                auto child = nodes_[node].child[bit];
                if (child == -1) {
                    child = static_cast<int>(nodes_.size());
                    nodes_[node].child[bit] = child;
                    nodes_.push_back({});
                }
                node = child;
            }
            nodes_[node].symbol = static_cast<int>(symbol);
        }
    }

    unsigned decode(Bits& bits) const {
        int node = 0;
        while (nodes_[node].symbol < 0) {
            node = nodes_[node].child[bits.take(1)];
            if (node < 0) invalid_zip();
        }
        return static_cast<unsigned>(nodes_[node].symbol);
    }

private:
    struct Node { int child[2]{-1, -1}; int symbol{-1}; };
    std::vector<Node> nodes_{Node{}};
};

std::pair<Huffman, Huffman> trees(Bits& bits, unsigned type) {
    if (type == 1) {
        std::array<unsigned, 288> literal{};
        std::fill_n(literal.begin(), 144, 8);
        std::fill_n(literal.begin() + 144, 112, 9);
        std::fill_n(literal.begin() + 256, 24, 7);
        std::fill_n(literal.begin() + 280, 8, 8);
        std::array<unsigned, 32> distance{};
        distance.fill(5);
        return {Huffman(literal), Huffman(distance)};
    }
    if (type != 2) invalid_zip();
    const auto literals = bits.take(5) + 257;
    const auto distances = bits.take(5) + 1;
    const auto codes = bits.take(4) + 4;
    if (literals > 286) invalid_zip();
    constexpr unsigned order[]{16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
    std::array<unsigned, 19> lengths{};
    for (unsigned i = 0; i < codes; ++i) lengths[order[i]] = bits.take(3);
    const Huffman alphabet(lengths);
    std::vector<unsigned> sequence;
    const auto total = literals + distances;
    while (sequence.size() < total) {
        const auto symbol = alphabet.decode(bits);
        if (symbol < 16) {
            sequence.push_back(symbol);
            continue;
        }
        if (symbol == 16 && sequence.empty()) invalid_zip();
        const auto count = symbol == 16 ? bits.take(2) + 3 : symbol == 17 ? bits.take(3) + 3 : bits.take(7) + 11;
        if (count > total - sequence.size()) invalid_zip();
        sequence.insert(sequence.end(), count, symbol == 16 ? sequence.back() : 0);
    }
    if (!sequence[256]) invalid_zip();
    const std::span<const unsigned> all(sequence);
    return {Huffman(all.first(literals)), Huffman(all.subspan(literals))};
}

std::string inflate(std::string_view bytes, size_t expected, HANDLE stop) {
    constexpr unsigned lengths[]{3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,35,43,51,59,67,83,99,115,131,163,195,227,258};
    constexpr unsigned length_bits[]{0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5,0};
    constexpr unsigned distances[]{1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,257,385,513,769,1025,1537,2049,3073,
                                    4097,6145,8193,12289,16385,24577};
    std::string result;
    result.reserve(expected);
    Bits bits(bytes);
    unsigned last;
    size_t check_at = 0;
    do {
        if (signaled(stop)) invalid_zip();
        last = bits.take(1);
        const auto type = bits.take(2);
        if (!type) {
            bits.align();
            const auto size = bits.take(16);
            if ((size ^ bits.take(16)) != 0xffff || size > expected - result.size()) invalid_zip();
            for (unsigned i = 0; i < size; ++i) result += static_cast<char>(bits.take(8));
            continue;
        }
        const auto [literal, distance] = trees(bits, type);
        for (;;) {
            if (result.size() >= check_at) {
                if (signaled(stop)) invalid_zip();
                check_at = result.size() + 65536;
            }
            const auto value = literal.decode(bits);
            if (value == 256) break;
            if (value < 256) {
                if (result.size() == expected) invalid_zip();
                result += static_cast<char>(value);
                continue;
            }
            const auto length_index = value - 257;
            if (length_index >= std::size(lengths)) invalid_zip();
            const auto count = lengths[length_index] + bits.take(length_bits[length_index]);
            const auto dist_index = distance.decode(bits);
            if (dist_index >= std::size(distances)) invalid_zip();
            const auto back = distances[dist_index] + bits.take(dist_index < 4 ? 0 : dist_index / 2 - 1);
            if (back > result.size() || count > expected - result.size()) invalid_zip();
            for (unsigned i = 0; i < count; ++i) result += result[result.size() - back];
        }
    } while (!last);
    if (result.size() != expected || !bits.consumed()) invalid_zip();
    return result;
}

} // namespace

std::optional<std::string> extract_update_executable(std::string_view zip, HANDLE stop) {
    constexpr size_t end_size = 22;
    constexpr std::string_view target = "PeriRing.exe";
    if (zip.size() < end_size) return std::nullopt;
    try {
        size_t end = zip.size() - end_size;
        while (u32(zip, end) != 0x06054b50 || end + end_size + u16(zip, end + 20) != zip.size()) {
            if (!end || zip.size() - end > end_size + UINT16_MAX) invalid_zip();
            --end;
        }
        if (u32(zip, end + 4) != 0 || u16(zip, end + 8) != u16(zip, end + 10)) invalid_zip();
        const auto count = u16(zip, end + 10);
        const size_t directory = u32(zip, end + 16);
        if (directory > end || u32(zip, end + 12) != end - directory || count > 4096) invalid_zip();
        size_t offset = directory;
        std::optional<std::string> result;
        for (unsigned i = 0; i < count; ++i) {
            if (signaled(stop) || end - offset < 46 || u32(zip, offset) != 0x02014b50) invalid_zip();
            const size_t name_len = u16(zip, offset + 28);
            const size_t length = 46 + name_len + u16(zip, offset + 30) + u16(zip, offset + 32);
            if (length > end - offset) invalid_zip();
            const auto filename = zip.substr(offset + 46, name_len);
            if (filename == target) {
                const size_t local = u32(zip, offset + 42);
                const size_t packed = u32(zip, offset + 20);
                const size_t unpacked = u32(zip, offset + 24);
                const auto flags = u16(zip, offset + 8), method = u16(zip, offset + 10);
                if (result || (flags & ~0x080eu) || !packed || !unpacked || unpacked > executable_limit ||
                    local > directory || directory - local < 30 || u32(zip, local) != 0x04034b50 ||
                    u16(zip, local + 6) != flags || u16(zip, local + 8) != method || u16(zip, local + 26) != name_len)
                    invalid_zip();
                const auto payload = local + 30 + name_len + u16(zip, local + 28);
                if (payload > directory || packed > directory - payload ||
                    zip.substr(local + 30, name_len) != target) invalid_zip();
                const auto bytes = zip.substr(payload, packed);
                if (method == 8) result = inflate(bytes, unpacked, stop);
                else if (!method && packed == unpacked) result = std::string(bytes);
                else invalid_zip();
            }
            offset += length;
        }
        if (offset != end || !result || !result->starts_with("MZ")) return std::nullopt;
        return result;
    } catch (const std::invalid_argument&) { return std::nullopt; }
}

} // namespace pr
