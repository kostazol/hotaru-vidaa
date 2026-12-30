/* Operations shared by the Core frontends. No display, platform paths or C ABI. */
#pragma once
#include <libchiaking/detail/consoles/console_store.hpp>
#include <libchiaking/detail/users/device_id.hpp>
#include <libchiaking/platform/runtime/random_provider.hpp>
#include <algorithm>
#include <array>
#include <optional>
#include <string>
#include <utility>

namespace hotaru {
struct QrIdentity {
    libchiaking::users::DeviceId device;
    std::string uuid;

    static auto generate(libchiaking::platform::SecureRandomProvider& rng) -> std::optional<QrIdentity> {
        auto device = libchiaking::users::DeviceId::generate(rng);
        std::array<std::byte, 16> bytes{};
        if (!device || !rng.fill_bytes(bytes)) return {};
        bytes[6] = (bytes[6] & std::byte{0x0f}) | std::byte{0x40};
        bytes[8] = (bytes[8] & std::byte{0x3f}) | std::byte{0x80};
        static constexpr char hex[] = "0123456789abcdef";
        std::string uuid;
        uuid.reserve(36);
        for (size_t i = 0; i < bytes.size(); ++i) {
            if (i == 4 || i == 6 || i == 8 || i == 10) uuid += '-';
            unsigned b = std::to_integer<unsigned>(bytes[i]);
            uuid += hex[b >> 4];
            uuid += hex[b & 15];
        }
        return QrIdentity{std::move(*device), std::move(uuid)};
    }
};

enum class AddProfile { accepted, wrong_console, not_saved };

/* Core's pair_at_home saves before returning the hardware ID. For an existing
 * console it runs against a private, in-memory store. Promote ONLY the new
 * account's key row, with the original console metadata and siblings intact. */
inline AddProfile add_profile(libchiaking::consoles::ConsoleStore* destination,
                              libchiaking::consoles::HardwareId expected,
                              libchiaking::consoles::Generation generation,
                              const libchiaking::consoles::SavedPairing& candidate) {
    if (candidate.console != expected) return AddProfile::wrong_console;
    if (!destination) return AddProfile::accepted; // Existing temporary mode without app storage.
    auto saved = destination->load_saved_consoles();
    if (!saved) return AddProfile::not_saved;
    if (std::none_of(saved->consoles.begin(), saved->consoles.end(), [&](const auto& console) {
        return console.hardware_id == expected && console.firmware.generation() == generation;
    })) return AddProfile::not_saved;
    for (const auto& old : saved->pairings)
        if (old.console == expected && old.account == candidate.account) return AddProfile::not_saved;
    return destination->save(candidate) ? AddProfile::accepted : AddProfile::not_saved;
}
} // namespace hotaru
