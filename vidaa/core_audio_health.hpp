#pragma once
#include "core_bridge.h"
#include <libchiaking/platform/factory.hpp>
#include <charconv>
#include <mutex>
#include <string_view>

namespace hotaru_vidaa {
namespace platform = libchiaking::platform;

/* Each playing Attempt owns one factory. Observe the link's complete record
 * here, before LogQueue can drop or truncate it. The session journal is not
 * attached to this platform. All other providers and logging stay unchanged. */
class MediaHealthPlatform final : public platform::PlatformFactory, private platform::DiagnosticsProvider {
public:
    enum class Route { local, remote };

    MediaHealthPlatform(platform::PlatformFactory& source, Route route) noexcept
        : source_(source), prefix_(route == Route::local ? "local media_health " : "remote media_health ") {}

    platform::PlatformInfo info() const noexcept override { return source_.info(); }
    platform::ThreadingProvider& threading() noexcept override { return source_.threading(); }
    platform::ClockProvider& clock() noexcept override { return source_.clock(); }
    platform::ClockProvider& wall_clock() noexcept override { return source_.wall_clock(); }
    platform::SecureRandomProvider& random() noexcept override { return source_.random(); }
    platform::NetworkProvider& network() noexcept override { return source_.network(); }
    platform::CryptoProvider& crypto() noexcept override { return source_.crypto(); }
    platform::HttpProvider& http() noexcept override { return source_.http(); }
    platform::WebSocketProvider& websocket() noexcept override { return source_.websocket(); }
    platform::GatewayProvider& gateway() noexcept override { return source_.gateway(); }
    platform::SecureDatagramProvider& secure_datagram() noexcept override { return source_.secure_datagram(); }
    platform::PeerConnectionProvider& peer_connection() noexcept override { return source_.peer_connection(); }
    platform::DiagnosticsProvider& diagnostics() noexcept override { return *this; }

    void snapshot(CoreStats& stats, uint32_t callbacks) {
        std::lock_guard lock(mutex_);
        stats.socket_present = socket_.present;
        stats.socket_buffer = socket_.buffer;
        stats.late_reads = socket_.late;
        stats.longest_read_gap_us = socket_.gap;
        stats.audio_lanes_present = lanes_.present;
        stats.audio_lane_mask = lanes_.mask;
        stats.main_lane_units = lanes_.main;
        stats.speaker_tag_units = lanes_.speaker;
        stats.speaker_callback_units = callbacks;
        stats.speaker_lane_units = lanes_.speaker > callbacks ? lanes_.speaker : callbacks;
    }

private:
    struct Lanes {
        bool present{};
        uint32_t mask{}, main{}, speaker{};
    };
    struct Socket {
        bool present{};
        uint32_t buffer{}, late{}, gap{};
    };
    platform::PlatformFactory& source_;
    const std::string_view prefix_;
    std::mutex mutex_;
    Lanes lanes_;
    Socket socket_;

    static bool number(std::string_view text, uint32_t& result) noexcept {
        if (text.empty()) return false;
        uint64_t value{};
        auto end = text.data() + text.size();
        auto parsed = std::from_chars(text.data(), end, value);
        if (parsed.ec != std::errc{} || parsed.ptr != end) return false;
        result = value > UINT32_MAX ? UINT32_MAX : static_cast<uint32_t>(value);
        return true;
    }

    static bool field(std::string_view line, std::string_view key, uint32_t& result) noexcept {
        auto pos = line.find(key);
        if (pos == line.npos) return false;
        line.remove_prefix(pos + key.size());
        return number(line.substr(0, line.find(' ')), result);
    }

    static bool audio(std::string_view line, Lanes& lanes) noexcept {
        constexpr std::string_view key = " audio_lanes=";
        auto pos = line.find(key);
        if (pos == line.npos) return false;
        line.remove_prefix(pos + key.size());
        if (line == "none") return true;
        // The core writes one pair per nonempty bucket, as the final field.
        // Publish only a complete list, never a successful prefix.
        while (!line.empty()) {
            auto comma = line.find(',');
            auto pair = line.substr(0, comma);
            auto colon = pair.find(':');
            uint32_t tag{}, units{};
            if (colon == pair.npos || !number(pair.substr(0, colon), tag) || tag >= 16 ||
                !number(pair.substr(colon + 1), units) || !units || (lanes.mask & (1u << tag)))
                return false;
            lanes.mask |= 1u << tag;
            if (tag == 0) lanes.main = units;
            if (tag >= 6 && tag <= 9)
                lanes.speaker = lanes.speaker > UINT32_MAX - units ? UINT32_MAX : lanes.speaker + units;
            if (comma == line.npos) return true;
            line.remove_prefix(comma + 1);
        }
        return false;
    }

    void write(platform::LogRecord record) noexcept override {
        auto line = record.message;
        if (record.severity == platform::LogSeverity::info && line.starts_with(prefix_)) {
            Lanes lanes;
            Socket socket;
            lanes.present = audio(line, lanes);
            socket.present = field(line, " socket_buffer=", socket.buffer) &&
                             field(line, " late_reads=", socket.late) &&
                             field(line, " longest_read_gap_us=", socket.gap);
            std::lock_guard lock(mutex_);
            if (lanes.present) lanes_ = lanes;
            if (socket.present) socket_ = socket;
        }
        source_.diagnostics().write(record);
    }
};
} // namespace hotaru_vidaa
