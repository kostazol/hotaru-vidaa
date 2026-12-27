// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#include <chiaki/session.h>
#include <assert.h>
#include <pthread.h>
#include <string.h>

static void check_sequence(uint16_t base, uint16_t last, uint64_t expected)
{
    ChiakiPacketStats stats;
    assert(chiaki_packet_stats_init(&stats) == CHIAKI_ERR_SUCCESS);
    stats.seq_max = base;
    chiaki_packet_stats_reset(&stats);
    chiaki_packet_stats_push_seq(&stats, base + 1);
    chiaki_packet_stats_push_seq(&stats, base + 2);
    chiaki_packet_stats_push_seq(&stats, last);
    uint64_t received, lost;
    chiaki_packet_stats_get(&stats, true, &received, &lost);
    assert(received == 3 && lost == expected);
    chiaki_packet_stats_get(&stats, false, &received, &lost);
    assert(!received && !lost);
    chiaki_packet_stats_fini(&stats);
}

static void *send_packets(void *user)
{
    for(unsigned i = 1; i <= 100000; ++i)
        chiaki_packet_stats_push_seq(user, (uint16_t)i);
    return NULL;
}

static void check_concurrent_reset(void)
{
    ChiakiPacketStats stats;
    assert(chiaki_packet_stats_init(&stats) == CHIAKI_ERR_SUCCESS);
    pthread_t writer;
    assert(!pthread_create(&writer, NULL, send_packets, &stats));
    uint64_t count = 0, received, lost;
    for(unsigned i = 0; i < 2000; ++i)
    {
        chiaki_packet_stats_get(&stats, true, &received, &lost);
        assert(!lost);
        count += received;
    }
    assert(!pthread_join(writer, NULL));
    chiaki_packet_stats_get(&stats, true, &received, &lost);
    assert(!lost && count + received == 100000);
    chiaki_packet_stats_fini(&stats);
}

static bool damaged;
ChiakiFrameProcessorFlushResult __real_chiaki_frame_processor_flush(ChiakiFrameProcessor *, uint8_t **, size_t *);
ChiakiFrameProcessorFlushResult __wrap_chiaki_frame_processor_flush(ChiakiFrameProcessor *fp,
                                                                    uint8_t **data, size_t *size)
{
    return damaged ? CHIAKI_FRAME_PROCESSOR_FLUSH_RESULT_FEC_FAILED :
        __real_chiaki_frame_processor_flush(fp, data, size);
}

ChiakiErrorCode __wrap_stream_connection_send_corrupt_frame(ChiakiStreamConnection *stream,
                                                            ChiakiSeqNum16 start, ChiakiSeqNum16 end)
{
    (void)stream; (void)start; (void)end;
    return CHIAKI_ERR_SUCCESS;
}

static bool got_video(uint8_t *data, size_t size, int32_t lost, bool repaired, void *user)
{
    (void)repaired;
    int *report = user;
    assert(data && size && *report == -1);
    *report = lost;
    return true;
}

static void check_video(ChiakiSession *session, uint16_t base)
{
    int report = -1;
    chiaki_session_set_video_sample_cb(session, got_video, &report);
    ChiakiVideoReceiver video;
    chiaki_video_receiver_init(&video, session, NULL);
    video.profile_cur = 0;
    video.frame_index_prev_complete = video.frame_index_prev = video.frame_index_cur = base;
    uint8_t idr[] = { 0, 0, 0, 0, 0, 1, 0x65, 0x88, 0x84, 0x21, 0xa0, 0x80 };
    ChiakiTakionAVPacket packet = { .is_video = true, .units_in_frame_total = 1,
                                    .data = idr, .data_size = sizeof(idr) };
    for(int step = 1; step <= 3; ++step)
    {
        damaged = step != 3;
        packet.frame_index = (uint16_t)(base + step);
        chiaki_video_receiver_av_packet(&video, &packet);
        assert(chiaki_video_receiver_get_frames_lost_total(&video) == (step < 3 ? step : 2));
    }
    assert(report == 2);
    chiaki_video_receiver_fini(&video);
}

typedef struct { uint8_t output[16]; size_t count; } Samples;

static void got_audio(uint8_t *data, size_t size, void *user)
{
    Samples *samples = user;
    assert(samples->count < sizeof(samples->output));
    assert((data && size == 1) || (!data && !size));
    samples->output[samples->count++] = data ? *data : 0;
}

static void feed(ChiakiAudioReceiver *audio, uint16_t index, uint8_t source, uint8_t copy, bool haptics)
{
    uint8_t bytes[] = { source, copy };
    ChiakiTakionAVPacket packet = { .codec = 5, .frame_index = index, .is_haptics = haptics,
        .units_in_frame_total = copy ? 2 : 1, .units_in_frame_fec = copy ? 0x111 : 0x101,
        .data = bytes, .data_size = copy ? 2 : 1 };
    chiaki_audio_receiver_av_packet(audio, &packet);
}

static void check_audio(ChiakiSession *session, uint16_t base)
{
    Samples samples = { 0 };
    session->audio_sink.frame_cb = got_audio;
    session->audio_sink.user = &samples;
    ChiakiAudioReceiver audio;
    assert(chiaki_audio_receiver_init(&audio, session, NULL) == CHIAKI_ERR_SUCCESS);
    for(unsigned i = 1; i <= 3; ++i)
        feed(&audio, base + i, i, 0, false);
    feed(&audio, base + 5, 5, 4, false);
    feed(&audio, base + 5, 5, 4, false);
    feed(&audio, base + 7, 7, 0, false);
    const uint8_t expected[] = { 1, 2, 3, 4, 5, 0, 7 };
    assert(samples.count == sizeof(expected) && !memcmp(samples.output, expected, sizeof(expected)));
    chiaki_audio_receiver_fini(&audio);
}

void test_media(void)
{
    check_sequence(100, 103, 0);
    check_sequence(100, 102, 0);
    check_sequence(65534, 1, 0);
    check_sequence(65534, 2, 1);
    check_concurrent_reset();
    ChiakiSession session = { 0 };
    ChiakiLog sink;
    chiaki_log_init(&sink, 0, NULL, NULL);
    session.log = &sink;
    session.connect_info.video_profile.codec = CHIAKI_CODEC_H264;
    check_video(&session, 100);
    check_video(&session, 65534);
    check_audio(&session, 0);
    check_audio(&session, 65532);
    Samples samples = { 0 };
    session.haptics_sink.frame_cb = got_audio;
    session.haptics_sink.user = &samples;
    ChiakiAudioReceiver pad;
    assert(chiaki_audio_receiver_init(&pad, &session, NULL) == CHIAKI_ERR_SUCCESS);
    feed(&pad, 2, 2, 1, true);
    assert(samples.count == 1 && samples.output[0] == 2);
    chiaki_audio_receiver_fini(&pad);
}
