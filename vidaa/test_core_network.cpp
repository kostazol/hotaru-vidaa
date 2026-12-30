#include "core_network_health.hpp"
#include "rx_timing.hpp"
#include <array>
#include "src/core/play/adapters/links/session_diagnostics.hpp"
#include <libchiaking/detail/diagnostics/session_journal.hpp>
#include <libchiaking/platform/default.hpp>
#include <cassert>
#include <cstdio>

static hotaru_vidaa::RxMonitor monitor;
extern "C" bool vidaa_rx_open(int fd, const sockaddr_storage *src) {
    return monitor.attach(fd, src);
}
extern "C" void vidaa_rx_packet(const msghdr *msg, unsigned family, size_t size) {
    assert(size == 2);
    monitor.observe(*msg, family, size);
}

namespace {
using namespace libchiaking;
using hotaru_vidaa::MediaHealthPlatform;
using Route = MediaHealthPlatform::Route;
namespace rp = net::protocol::remote_play;

void check_datagrams(bool traffic_class, bool enabled) {
    platform::DefaultPlatform original;
    auto& sockets = original.network().sockets();
    const auto addr = platform::IpAddress::loopback_ipv4();
    auto rx = sockets.create_udp_socket(addr);
    auto tx = sockets.create_udp_socket(addr);
    assert(rx && tx);
    assert(rx.value()->bind({addr, 0}) && tx.value()->bind({addr, 9296}));
    auto target = rx.value()->local_endpoint();
    assert(target);
    if (traffic_class) assert(rx.value()->receive_traffic_class(true));
    monitor.reset(enabled ? "127.0.0.1" : nullptr);
    for (unsigned char kind : {0x01, 0xb2, 0x43}) {
        std::array<std::byte, 2> data{std::byte{kind}, std::byte{0}};
        assert(tx.value()->send_to(data, target.value()));
        std::array<std::byte, 8> got{};
        auto result = rx.value()->receive_from(got);
        assert(result && result.value().size == data.size() && got.front() == data.front());
        assert(result.value().source.port == 9296);
        if (!traffic_class) assert(!result.value().traffic_class);
    }
    // QEMU may not translate host socket timestamps. Counts still have to
    // include both media datagrams after the initial attach, exactly once.
    auto w = monitor.take();
    if (enabled) {
        assert((w.flags & RX_ATTACHED) && w.packets == 2 && w.stamped+w.invalid == 2);
        assert(w.video_packets == 1 && w.sound_packets == 1);
    } else assert(!w.flags && !w.packets);
}

struct TestClock final : platform::ClockProvider {
    uint64_t now{1};
    uint64_t now_microseconds() const noexcept override { return now; }
    void advance() { now += rp::health_log_interval_us; }
};

CoreStats read(MediaHealthPlatform& source) {
    CoreStats stats{};
    source.snapshot(stats);
    return stats;
}

void check_session(Route route, diagnostics::Component component) {
    platform::DefaultPlatform original;
    MediaHealthPlatform source(original.factory(), route);
    assert(source.info().capabilities == original.factory().info().capabilities);
    assert(&source.network() == &original.network() && &source.http() == &original.http());
    TestClock clock;
    diagnostics::SessionJournal journal(source.threading(), clock, original.log().attempt());
    auto& sink = source.diagnostics();
    play::SessionDiagnostics trace(&sink, clock, component);
    rp::StreamDiagnostics health{};
    trace.health(health);
    health.available = true;
    clock.advance();
    trace.health(health);
    assert(!journal.following() && !journal.read()); // Former polling source missed the report.
    assert(original.log().read());
    health.socket_receive_buffer = 262144;
    health.late_reads = 3;
    health.longest_read_gap_us = 27000;
    trace.health(health);
    clock.advance();
    trace.health(health);
    auto main = read(source);
    assert(main.socket_present && main.socket_buffer == 262144 && main.late_reads == 3 &&
           main.longest_read_gap_us == 27000);

    // A malformed or unrelated sample cannot clear the last good measurement.
    const auto info = platform::LogSeverity::info;
    sink.write({info, "local media_health socket_buffer=4 late_reads=0 longest_read_gap_us=?"});
    assert(read(source).socket_buffer == 262144);
    MediaHealthPlatform next(original.factory(), route);
    assert(!read(next).socket_present);
    health.late_reads = health.longest_read_gap_us = UINT64_MAX;
    clock.advance();
    trace.health(health);
    assert(read(source).late_reads == UINT32_MAX);
}
} // namespace

int main() {
    check_datagrams(false, false);
    check_datagrams(false, true);
    check_datagrams(true, true);
    std::puts("PASS: Core UDP receive paths with timing on/off and traffic class");
    check_session(Route::local, diagnostics::Component::local);
    check_session(Route::remote, diagnostics::Component::remote);
}
