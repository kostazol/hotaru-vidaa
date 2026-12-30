/* No network. Exercise the real Core values and file format on ARM. */
#include "core_identity.hpp"
#include "core_stores.hpp"
#include <cassert>
#include <cstdio>
#include <cstdlib>

using namespace libchiaking;
using namespace libchiaking::consoles;
using hotaru::AddProfile;
using hotaru::stores::FileConsoleStore;

struct Random final : platform::SecureRandomProvider {
    unsigned fail_on = 0, calls = 0;
    auto fill_bytes(std::span<std::byte> bytes) -> Expected<void, platform::PlatformError> override {
        if (++calls == fail_on) return unexpected(platform::PlatformError::io_failure);
        std::fill(bytes.begin(), bytes.end(), std::byte{0xab});
        return {};
    }
};

static void qr_test() {
    for (unsigned fail_on : {1u, 2u, 0u}) {
        Random random;
        random.fail_on = fail_on;
        auto id = hotaru::QrIdentity::generate(random);
        if (fail_on) {
            assert(!id && random.calls == fail_on);
        } else {
            assert(id && random.calls == 2);
            assert(id->uuid == "abababab-abab-4bab-abab-abababababab");
            assert(id->device.view().starts_with(users::DeviceId::prefix));
        }
    }
}

static SavedPairing row(HardwareId id, unsigned user, std::byte value) {
    std::array<std::byte, PairingKeys::registration_key_size> registration{};
    std::array<std::byte, PairingKeys::remote_play_key_size> key{};
    registration.fill(std::byte{'R'});
    key.fill(value);
    auto keys = PairingKeys::create(registration, key, 0);
    assert(keys);
    return {AccountId{user}, id, std::move(*keys)};
}

static void pair_test() {
    char dir[] = "/tmp/hotaru-id-XXXXXX";
    assert(mkdtemp(dir) && !chmod(dir, 0700));
    const auto gen = Generation::ps5;
    std::array<std::byte, HardwareId::size> mac{std::byte{2}};
    auto expected = *HardwareId::from_bytes(mac);
    mac.back() = std::byte{5};
    auto other = *HardwareId::from_bytes(mac);
    assert(hotaru::add_profile(nullptr, expected, gen, row(other, 2, std::byte{1})) == AddProfile::wrong_console);
    assert(hotaru::add_profile(nullptr, expected, gen, row(expected, 2, std::byte{1})) == AddProfile::accepted);
    {
        FileConsoleStore store(dir);
        for (auto id : {expected, other})
            assert(store.save(SavedConsole{id, Firmware::newest(gen), ConsoleName::of(gen)}));
        assert(store.save(row(expected, 1, std::byte{1})));
        assert(store.save(row(other, 2, std::byte{2})));

        /* DHCP changed after discovery. A valid PIN for a different console
         * must neither overwrite its existing account nor add a third row. */
        assert(hotaru::add_profile(&store, expected, gen, row(other, 2, std::byte{9})) == AddProfile::wrong_console);
        assert(hotaru::add_profile(&store, expected, gen, row(other, 3, std::byte{9})) == AddProfile::wrong_console);
        assert(hotaru::add_profile(&store, expected, gen, row(expected, 1, std::byte{9})) == AddProfile::not_saved);
        assert(hotaru::add_profile(&store, expected, Generation::ps4, row(expected, 2, std::byte{9})) == AddProfile::not_saved);
    }
    {
        FileConsoleStore store(dir);
        auto saved = store.load_saved_consoles();
        assert(saved && saved->consoles.size() == 2 && saved->pairings.size() == 2);
        assert(saved->pairings[0].keys.remote_play_key()[0] == std::byte{1});
        assert(saved->pairings[1].keys.remote_play_key()[0] == std::byte{2});
        assert(hotaru::add_profile(&store, expected, gen, row(expected, 2, std::byte{3})) == AddProfile::accepted);
    }
    auto saved = FileConsoleStore(dir).load_saved_consoles();
    assert(saved && saved->pairings.size() == 3 && saved->pairings[2].console == expected);
    for (unsigned i = 0; i < 3; ++i)
        assert(std::to_integer<unsigned>(saved->pairings[i].keys.remote_play_key()[0]) == i + 1);
    std::string path = std::string(dir) + "/core";
    assert(!unlink((path + "/consoles.bin").c_str()) && !rmdir(path.c_str()) && !rmdir(dir));
}

int main() {
    qr_test();
    pair_test();
    puts("PASS: QR identity failures and per-console profile isolation across reopen");
}
