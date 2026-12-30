// Exercise the real patched ARM pipeline without a console or a decoder.
// The missing frame and missing-reference cases follow Core's
// active_media_fec_failure_tests and active_media_reference_repair_tests.
#include "recovery.h"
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

int main() {
    Sink sink;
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
    while (media.take()) {}
    loss(2, 100000);
    assert(counts[TRACE_FEC] == 1 && counts[TRACE_IDR_QUEUED] == 1 && media.waiting_for_idr());
    for (uint16_t i = 3; i < 38; ++i) frame(i, false, 100000 + (i-2)*16667);
    assert(waiting == 35 && diagnostics.dependency_rejections == 35);
    assert(!media.take() && sink.requests == 1);
    frame(38, false, 1100000);
    assert(counts[TRACE_IDR_RETRY] == 1 && counts[TRACE_IDR_QUEUED] == 2);
    frame(39, true, 1120000);
    assert(resumed == 39 && !media.waiting_for_idr() && media.take());
    sink.accept = false;
    loss(40, 1200000);
    assert(counts[TRACE_IDR_FAILED] == 1 && !media.waiting_for_idr());
    std::puts("PASS: real Core FEC, 35 refusals, IDR retry, first intra and failed request");
}
