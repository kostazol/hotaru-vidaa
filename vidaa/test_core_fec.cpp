// Verify that the exact ARM32 core archive recovers lost source units.
#include "src/core/net/protocol/remote_play/stream/cauchy_fec8.hpp"
#include <galois.h>
#include <cassert>
#include <cstdio>

int main() {
    using namespace libchiaking::net::protocol::remote_play;
    using Unit = std::vector<std::byte>;
    constexpr std::size_t k = 3, m = 2, size = 64;
    assert(galois_init_default_field(8) == 0);
    std::vector<Unit> sources(k, Unit(size));
    for (std::size_t i = 0; i < k; ++i)
        for (std::size_t j = 0; j < size; ++j)
            sources[i][j] = static_cast<std::byte>((i * 97 + j * 13) & 255);
    std::vector<std::optional<Unit>> slots(sources.begin(), sources.end());
    for (std::size_t r = 0; r < m; ++r) {
        Unit parity(size);
        for (std::size_t i = 0; i < k; ++i) {
            const int coefficient = galois_inverse(static_cast<int>(r ^ (m + i)), 8);
            for (std::size_t j = 0; j < size; ++j)
                parity[j] ^= static_cast<std::byte>(galois_single_multiply(
                    coefficient, std::to_integer<int>(sources[i][j]), 8));
        }
        slots.emplace_back(std::move(parity));
    }
    slots[0].reset();
    slots[2].reset();
    CauchyFec8Decoder decoder;
    auto restored = decoder.recover(std::move(slots), k, m);
    assert(restored && *restored == sources);
    std::puts("PASS: new core ARM32 FEC recovers two missing source units");
}
