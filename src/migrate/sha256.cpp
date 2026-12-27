#include "sha256.hpp"

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <format>
#include <string>
#include <string_view>

namespace atlas::migrate::detail {

namespace {

constexpr std::size_t block_size = 64;

// The first 32 bits of the fractional parts of the cube roots of the first 64 primes.
constexpr std::array<std::uint32_t, 64> round_constants{
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};

using digest = std::array<std::uint32_t, 8>;

void add_block(digest &state, std::string_view block) {
    std::array<std::uint32_t, 64> words{};
    for (std::size_t index = 0; index < block_size; ++index) {
        words[index / 4] = (words[index / 4] << 8U) | static_cast<std::uint8_t>(block[index]);
    }
    for (std::size_t index = 16; index < words.size(); ++index) {
        const auto first = words[index - 15];
        const auto second = words[index - 2];
        words[index] = words[index - 16] + words[index - 7] +
                       (std::rotr(first, 7) ^ std::rotr(first, 18) ^ (first >> 3U)) +
                       (std::rotr(second, 17) ^ std::rotr(second, 19) ^ (second >> 10U));
    }

    auto [a, b, c, d, e, f, g, h] = state;
    for (std::size_t index = 0; index < words.size(); ++index) {
        const auto first = h + (std::rotr(e, 6) ^ std::rotr(e, 11) ^ std::rotr(e, 25)) + ((e & f) ^ (~e & g)) +
                           round_constants[index] + words[index];
        const auto second = (std::rotr(a, 2) ^ std::rotr(a, 13) ^ std::rotr(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
        h = g;
        g = f;
        f = e;
        e = d + first;
        d = c;
        c = b;
        b = a;
        a = first + second;
    }
    const digest added{a, b, c, d, e, f, g, h};
    for (std::size_t index = 0; index < state.size(); ++index) {
        state[index] += added[index];
    }
}

} // namespace

auto sha256_hex(std::string_view text) -> std::string {
    // The first 32 bits of the fractional parts of the square roots of the first 8 primes.
    digest state{0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};

    auto rest = text;
    for (; rest.size() >= block_size; rest.remove_prefix(block_size)) {
        add_block(state, rest.substr(0, block_size));
    }

    // The end has a bit that is set, zeros, and the length in bits in the last 8 bytes.
    constexpr std::size_t length_size = 8;
    std::string end{rest};
    end.push_back('\x80');
    while (end.size() % block_size != block_size - length_size) {
        end.push_back('\0');
    }
    const std::uint64_t bytes = text.size();
    const auto bits = bytes * 8;
    for (std::size_t index = length_size; index > 0; --index) {
        end.push_back(static_cast<char>((bits >> ((index - 1) * 8)) & 0xFFU));
    }
    for (std::string_view blocks{end}; !blocks.empty(); blocks.remove_prefix(block_size)) {
        add_block(state, blocks.substr(0, block_size));
    }

    std::string hexadecimal;
    for (const auto word : state) {
        hexadecimal += std::format("{:08x}", word);
    }
    return hexadecimal;
}

} // namespace atlas::migrate::detail
