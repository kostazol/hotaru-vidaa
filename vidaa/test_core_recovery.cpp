// Exercise the real patched ARM pipeline without a console or a decoder.
// The missing frame and missing-reference cases follow Core's
// active_media_fec_failure_tests and active_media_reference_repair_tests.
#include "recovery.h"
#include "delivered_frames.hpp"
#include "src/core/net/protocol/remote_play/stream/active_session.hpp"
#include <cassert>
#include <cstdio>

namespace rp = libchiaking::net::protocol::remote_play;
namespace tk = libchiaking::net::protocol::takion;
using Bytes = std::vector<std::byte>;

static unsigned counts[TRACE_END + 1], waiting, resumed;
extern "C" void vidaa_recovery(unsigned event, uint16_t frame, uint32_t value) {
    assert(event >= TRACE_LOST && event <= TRACE_REPAIRED);
    ++counts[event];
    if (event == TRACE_DEPENDENCY && value) ++waiting;
    if (event == TRACE_RESUMED) resumed = frame;
}

struct Sink : rp::ActiveMediaSink {
    bool accept = true;
    unsigned requests = 0;
    auto post_corrupt_frame(uint16_t, uint16_t)
        -> libchiaking::Expected<void, rp::ActiveSessionError> override { return {}; }
    auto post_idr_after_loss() -> libchiaking::Expected<bool, rp::ActiveSessionError> override {
        ++requests;
        return accept;
    }
    void on_video_fec_failure(uint16_t, bool sent) override { assert(sent == accept); }
};

static Bytes nal(std::initializer_list<unsigned> bytes) {
    Bytes data(3);
    data.push_back(std::byte{1});
    for (auto v : bytes) data.push_back(static_cast<std::byte>(v));
    data.resize(data.size()+32);
    return data;
}

static void check_picture(rp::ActiveMediaPipeline& media, hotaru_vidaa::DeliveredFrames& delivered,
                          uint16_t index, int reported, int lost, bool repaired = false) {
    while (auto event = media.take()) {
        const auto& frame = std::get<tk::client_event::EncodedVideo>(*event);
        const auto count = delivered.observe(frame.frame_index, frame.frames_lost, frame.profile_header);
        if (frame.profile_header) {
            assert(count == 0);
            continue;
        }
        assert(frame.frame_index == index && frame.frames_lost == reported);
        assert(frame.frame_recovered == repaired && count == lost);
        return;
    }
    assert(false && "missing picture");
}

static void reference_repair() {
    Sink sink;
    rp::StreamDiagnostics diagnostics{};
    rp::ActiveMediaPipeline media(sink, {rp::AudioAssemblyPolicy::console_units, false, true, true}, diagnostics);
    hotaru_vidaa::DeliveredFrames delivered;
    // Synthetic H.265 SPS, intra and predicted slices from ActiveMediaRig's
    // bit layout, referencing the immediately preceding picture.
    rp::ValidatedStreamInfo info;
    info.resolutions.push_back({1920,1080,nal({
        0x42,0x01,0x01,0,0,3,0,0,3,0,0,3,0,0,3,0,0,3,0,0,
        0xa0,0x03,0xc0,0x80,0x10,0xe4,0xd9,0x60})});
    media.on_stream_info(info);
    auto send = [&](uint16_t index, bool intra = false) {
        auto data = intra ? nal({0x28,0x01,0xae})
                          : nal({0x02,0x01,0xd0,0x18,0x23,0xea,0xaa,0xaa,0xaa,0x80});
        data.insert(data.begin(), 2, std::byte{});
        assert(media.consume({tk::PacketType{2}, false, 0, index, 0, 1, 0, 0, 0, 0, std::move(data)}, 0));
    };
    send(47396, true);
    check_picture(media, delivered, 47396, 0, 0);
    send(47397);
    check_picture(media, delivered, 47397, 0, 0);
    send(47401);
    check_picture(media, delivered, 47401, 0, 3, true);
    assert(diagnostics.repaired_frames == 1 && sink.requests == 0);
    send(47399);
    assert(!media.take() && diagnostics.video_stale == 1);
    send(47402);
    check_picture(media, delivered, 47402, 0, 0);
}

static void serial_arithmetic() {
    hotaru_vidaa::DeliveredFrames delivered;
    assert(delivered.observe(15, 2, true) == 0);
    assert(delivered.observe(65534, 2, false) == 2);
    assert(delivered.observe(1, 0, true) == 0);
    assert(delivered.observe(1, 2, false) == 2); // 65535 and 0, already reported
    assert(delivered.observe(1, 2, false) == 0); // duplicate
    assert(delivered.observe(65535, 1, false) == 0); // stale
    assert(delivered.observe(32769, 0, false) == 0); // unordered
    assert(delivered.observe(3, 0, false) == 1);
    assert(delivered.observe(6, 4, false) == 2); // overlapping reports
    delivered.reset();
    assert(delivered.observe(42, 0, false) == 0);
}

int main() {
    serial_arithmetic();
    Sink sink;
    hotaru_vidaa::DeliveredFrames delivered;
    rp::StreamDiagnostics diagnostics{};
    rp::ActiveMediaPipeline media(sink, {rp::AudioAssemblyPolicy::console_units, false, false, true}, diagnostics);
    rp::ValidatedStreamInfo info;
    info.resolutions.push_back({1920,1080,nal({0x67,0x64,0,0x28,0xac,0x2c})});
    media.on_stream_info(info);
    auto frame = [&](uint16_t index, bool intra, uint64_t now) {
        Bytes data(2);
        auto slice = intra ? nal({0x65,0xb8}) : nal({0x61,0xe0,0x6e,0x48});
        data.insert(data.end(), slice.begin(), slice.end());
        assert(media.consume({tk::PacketType{2}, false, 0, index, 0, 1, 0, 0, 0, 0, std::move(data)}, now));
    };
    auto loss = [&](uint16_t index, uint64_t now) {
        assert(media.consume({tk::PacketType{2}, false, 0, index, 2, 3, 1, 0, 0, 0,
            {std::byte{0},std::byte{0},std::byte{0x8e},std::byte{0}}}, now));
    };
    frame(1, true, 0);
    check_picture(media, delivered, 1, 0, 0);
    loss(2, 100000);
    assert(counts[TRACE_FEC] == 1 && counts[TRACE_IDR_QUEUED] == 1 && media.waiting_for_idr());
    for (uint16_t i = 3; i < 38; ++i) frame(i, false, 100000 + (i-2)*16667);
    assert(waiting == 35 && diagnostics.dependency_rejections == 35);
    assert(!media.take() && sink.requests == 1);
    frame(38, false, 1100000);
    assert(counts[TRACE_IDR_RETRY] == 1 && counts[TRACE_IDR_QUEUED] == 2);
    frame(39, true, 1120000);
    assert(resumed == 39 && !media.waiting_for_idr());
    check_picture(media, delivered, 39, 1, 37); // 1 FEC failure and 36 refusals
    sink.accept = false;
    loss(40, 1200000);
    assert(counts[TRACE_IDR_FAILED] == 1 && !media.waiting_for_idr());
    frame(41, true, 1220000);
    check_picture(media, delivered, 41, 1, 1);
    frame(43, false, 1250000);
    frame(44, false, 1266667);
    assert(!media.take() && diagnostics.dependency_rejections == 38);
    frame(45, true, 1283334);
    check_picture(media, delivered, 45, 2, 3);
    reference_repair();
    std::puts("PASS: Core FEC, refusals, IDR retry and failure, HEVC repair, stale frame and VIDAA delivery gaps");
}
