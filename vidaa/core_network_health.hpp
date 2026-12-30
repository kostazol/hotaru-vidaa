/* Session socket telemetry from Core's media health record. */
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

    void snapshot(CoreStats& stats) {
        std::lock_guard lock(mutex_);
        stats.socket_present = socket_.present;
        stats.socket_buffer = socket_.buffer;
        stats.late_reads = socket_.late;
        stats.longest_read_gap_us = socket_.gap;
    }

private:
    struct Socket {
        bool present{};
        uint32_t buffer{}, late{}, gap{};
    };
    platform::PlatformFactory& source_;
    const std::string_view prefix_;
    std::mutex mutex_;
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


    void write(platform::LogRecord record) noexcept override {
        auto line = record.message;
        if (record.severity == platform::LogSeverity::info && line.starts_with(prefix_)) {
            Socket socket;
            socket.present = field(line, " socket_buffer=", socket.buffer) &&
                             field(line, " late_reads=", socket.late) &&
                             field(line, " longest_read_gap_us=", socket.gap);
            std::lock_guard lock(mutex_);
            if (socket.present) socket_ = socket;
        }
        source_.diagnostics().write(record);
    }
};
} // namespace hotaru_vidaa
