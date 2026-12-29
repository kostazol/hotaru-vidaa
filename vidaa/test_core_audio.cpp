#include "core_audio_health.hpp"
#include "src/core/play/adapters/links/session_diagnostics.hpp"
#include <libchiaking/detail/diagnostics/session_journal.hpp>
#include <libchiaking/platform/default.hpp>
#include <cassert>
#include <cstdio>

namespace {
using namespace libchiaking;
using hotaru_vidaa::MediaHealthPlatform;
using Route = MediaHealthPlatform::Route;
namespace rp = net::protocol::remote_play;

struct TestClock final : platform::ClockProvider {
    uint64_t now{1};
    uint64_t now_microseconds() const noexcept override { return now; }
    void advance() { now += rp::health_log_interval_us; }
};

CoreStats read(MediaHealthPlatform& source, uint32_t callbacks = 0) {
    CoreStats stats{};
    source.snapshot(stats, callbacks);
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
    auto first = read(source);
    assert(!first.audio_lanes_present && !first.audio_lane_mask && !first.speaker_lane_units);
    auto direct = read(source, 4);
    assert(!direct.audio_lanes_present && direct.speaker_callback_units == 4 &&
           direct.speaker_lane_units == 4 && !direct.speaker_tag_units);

    health.available = true;
    clock.advance();
    trace.health(health);
    auto empty = read(source);
    assert(empty.audio_lanes_present && !empty.audio_lane_mask && !empty.main_lane_units);
    assert(!journal.following() && !journal.read()); // Former polling source missed the report.
    auto record = original.log().read();
    assert(record && record->message().ends_with(" audio_lanes=none"));

    health.audio_lane_units[0] = 900;
    health.socket_receive_buffer = 262144;
    health.late_reads = 3;
    health.longest_read_gap_us = 27000;
    trace.health(health);
    assert(!read(source).main_lane_units); // The core throttles health reports.
    clock.advance();
    trace.health(health);
    auto main = read(source);
    assert(main.audio_lanes_present && main.audio_lane_mask == 1 && main.main_lane_units == 900);
    assert(!main.speaker_tag_units && !main.speaker_callback_units && !main.speaker_lane_units);
    assert(main.socket_present && main.socket_buffer == 262144 && main.late_reads == 3 &&
           main.longest_read_gap_us == 27000);

    // Queue pressure and unrelated records must not hide a later health report.
    for (size_t i = 0; i < diagnostics::LogQueue::capacity; ++i)
        sink.write({platform::LogSeverity::info, "other log audio_lanes=6:500"});
    health.audio_lane_units[5] = 200;
    health.audio_lane_units[6] = 1;
    health.audio_lane_units[7] = 2;
    health.audio_lane_units[8] = 3;
    health.audio_lane_units[9] = 4;
    health.audio_lane_units[10] = 300;
    clock.advance();
    trace.health(health);
    auto tags = read(source, 8);
    assert(tags.audio_lane_mask == 0x7e1 && tags.speaker_tag_units == 10);
    assert(tags.speaker_callback_units == 8 && tags.speaker_lane_units == 10);
    assert(read(source, 15).speaker_lane_units == 15);
    bool overflow = false;
    while (auto row = original.log().read()) overflow |= row->dropped() != 0;
    assert(overflow);

    // The full line is clipped in LogQueue. Even the last lane must reach
    // diagnostics, and 64-bit counters must saturate at the C ABI.
    health.video_units = health.assembled_video = health.rejected_packets = UINT64_MAX;
    health.late_reads = health.longest_read_gap_us = UINT64_MAX;
    health.audio_lane_units.fill(UINT64_MAX);
    clock.advance();
    trace.health(health);
    auto clipped = original.log().read();
    assert(clipped && clipped->message().size() == diagnostics::LogQueue::message_limit);
    assert(!clipped->message().ends_with("15:18446744073709551615"));
    auto full = read(source);
    assert(full.audio_lane_mask == 0xffff && full.main_lane_units == UINT32_MAX);
    assert(full.speaker_tag_units == UINT32_MAX && full.speaker_lane_units == UINT32_MAX);
    assert(full.late_reads == UINT32_MAX && full.longest_read_gap_us == UINT32_MAX);
}

void check_isolation() {
    platform::DefaultPlatform original;
    MediaHealthPlatform old(original.factory(), Route::local);
    MediaHealthPlatform next(original.factory(), Route::local);
    auto& previous = old.diagnostics();
    auto& sink = next.diagnostics();
    constexpr auto info = platform::LogSeverity::info;
    TestClock clock;
    play::SessionDiagnostics earlier(&previous, clock, diagnostics::Component::local);
    play::SessionDiagnostics current(&sink, clock, diagnostics::Component::local);
    rp::StreamDiagnostics health{};
    health.available = true;
    health.audio_lane_units[0] = 500;
    health.audio_lane_units[9] = 1;
    earlier.health(health);
    assert(read(old).main_lane_units == 500);
    sink.write({info, "remote media_health video_units=4 audio_lanes=6:700"});
    sink.write({info, "detail=local media_health video_units=4 audio_lanes=8:4"});
    sink.write({info, "local media_health video_units=4 audio_lanes="});
    sink.write({info, "local media_health video_units=4 audio_lanes=0:7,9:"});
    sink.write({info, "local media_health video_units=4 audio_lanes=0:7,6:1,6:1"});
    sink.write({info, "local media_health video_units=4 audio_lanes=6:18446744073709551616"});
    sink.write({info, "local media_health video_units=4 audio_lanes=0:7,16:1"});
    sink.write({info, "local media_health video_units=4 audio_lanes=none,"});
    auto missing = read(next);
    assert(!missing.audio_lanes_present && !missing.audio_lane_mask && !missing.main_lane_units);
    assert(!missing.speaker_lane_units && !missing.speaker_callback_units);
    health.audio_lane_units[0] = 9;
    health.audio_lane_units[9] = 0;
    current.health(health);
    clock.advance();
    health.audio_lane_units[0] = 900;
    health.audio_lane_units[7] = 4;
    earlier.health(health);
    sink.write({info, "local media_health video_units=9 audio_lanes=0:12,6:1,"});
    auto latest = read(next);
    assert(latest.audio_lanes_present && latest.audio_lane_mask == 1 && latest.main_lane_units == 9);
    assert(!latest.speaker_lane_units);
}
} // namespace

int main() {
    check_session(Route::local, diagnostics::Component::local);
    check_session(Route::remote, diagnostics::Component::remote);
    check_isolation();
    std::puts("PASS: core audio health, LAN/WAN, session isolation and bounded logs");
}
