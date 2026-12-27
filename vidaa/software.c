/* vidaa/software.c - libavcodec H.264 fallback. DirectFB stays on the UI thread. */
#include "software.h"
#include <libavcodec/avcodec.h>
#include <pthread.h>
#include <stdatomic.h>
#include <string.h>

static AVCodecContext *decoder;
static AVPacket *packet;
static AVFrame *incoming, *latest, *displayed;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static atomic_bool pending;

void software_close(void) {
    atomic_store(&pending, false);
    av_frame_free(&displayed);
    av_frame_free(&latest);
    av_frame_free(&incoming);
    av_packet_free(&packet);
    avcodec_free_context(&decoder);
}

bool software_open(void) {
    if (decoder) return false;
    const AVCodec *codec = avcodec_find_decoder(AV_CODEC_ID_H264);
    if (!codec) return false;
    decoder = avcodec_alloc_context3(codec);
    if (!decoder) return false;
    /* libchiaki sends parameter sets separately. Do not accumulate a queue of
     * reference frames just to parallelise decoding across multiple pictures. */
    decoder->flags |= AV_CODEC_FLAG_LOW_DELAY;
    decoder->flags2 |= AV_CODEC_FLAG2_CHUNKS;
    decoder->thread_type = FF_THREAD_SLICE;
    decoder->thread_count = 2;
    decoder->max_pixels = 1280 * 736;
    packet = av_packet_alloc();
    incoming = av_frame_alloc();
    latest = av_frame_alloc();
    displayed = av_frame_alloc();
    if (!packet || !incoming || !latest || !displayed || avcodec_open2(decoder, codec, NULL) < 0) {
        software_close();
        return false;
    }
    return true;
}

int software_decode(const uint8_t *bytes, size_t length) {
    if (!decoder || !bytes || length < 4 || length > 4 * 1024 * 1024 || bytes[0] || bytes[1] ||
        (bytes[2] != 1 && (bytes[2] || bytes[3] != 1 || length < 5))) return -1;
    /* Feeder allocations have no AV_INPUT_BUFFER_PADDING_SIZE guarantee. */
    if (av_new_packet(packet, (int)length) < 0) return -1;
    memcpy(packet->data, bytes, length);
    int rc = avcodec_send_packet(decoder, packet);
    av_packet_unref(packet);
    if (rc < 0) return -1;
    int produced = 0;
    while ((rc = avcodec_receive_frame(decoder, incoming)) == 0) {
        const AVFrame *f = incoming;
        if ((f->format != AV_PIX_FMT_YUV420P && f->format != AV_PIX_FMT_YUVJ420P) ||
            f->width < 2 || f->height < 2 || f->width > 1280 || f->height > 720 ||
            f->width * 9 != f->height * 16 || ((f->width | f->height) & 1)) {
            av_frame_unref(incoming);
            return -1;
        }
        pthread_mutex_lock(&lock);
        AVFrame *old = latest;
        latest = incoming;
        incoming = old;
        atomic_store(&pending, true);
        pthread_mutex_unlock(&lock);
        av_frame_unref(incoming);
        produced = 1;
    }
    return rc == AVERROR(EAGAIN) ? produced : -1;
}

bool software_pending(void) { return atomic_load(&pending); }

static inline uint32_t clamp8(int fixed) {
    return fixed < 0 ? 0u : fixed >= 65536 ? 255u : (unsigned)fixed >> 8;
}

bool software_draw(void *argb, int pitch, int width, int height) {
    if (!argb || (width != 1280 && width != 1920) || height != width * 9 / 16 ||
        pitch < width * 4 || pitch > 65536 || !software_pending()) return false;
    av_frame_unref(displayed);
    pthread_mutex_lock(&lock);
    AVFrame *old = displayed;
    displayed = latest;
    latest = old;
    atomic_store(&pending, false);
    pthread_mutex_unlock(&lock);
    const AVFrame *f = displayed;
    const bool full = f->color_range == AVCOL_RANGE_JPEG || f->format == AV_PIX_FMT_YUVJ420P;
    const bool sd = f->colorspace == AVCOL_SPC_SMPTE170M || f->colorspace == AVCOL_SPC_BT470BG;
    const int ym = full ? 256 : 298, offset = full ? 0 : 16;
    const int rv = sd ? (full ? 359 : 409) : (full ? 403 : 459);
    const int gu = sd ? (full ? 88 : 100) : (full ? 48 : 55);
    const int gv = sd ? (full ? 183 : 208) : (full ? 120 : 136);
    const int bu = sd ? (full ? 454 : 516) : (full ? 475 : 541);
    /* Convert each source pixel once. Repeat in cached RAM and stream whole
     * rows to the mapped surface without reading back from video memory. */
    uint32_t line[1920];
    int row = 0;
    for (int y = 0; y < f->height; ++y) {
        const uint8_t *luma = f->data[0] + y * f->linesize[0];
        const uint8_t *cb = f->data[1] + (y / 2) * f->linesize[1];
        const uint8_t *cr = f->data[2] + (y / 2) * f->linesize[2];
        int col = 0;
        for (int x = 0; x < f->width; x += 2) {
            int u = cb[x / 2] - 128, v = cr[x / 2] - 128;
            int red = rv * v, green = -gu * u - gv * v, blue = bu * u;
            for (int k = 0; k < 2; ++k) {
                int light = (luma[x+k] - offset) * ym + 128;
                uint32_t pixel = 0xff000000u | clamp8(light + red) << 16 |
                                 clamp8(light + green) << 8 | clamp8(light + blue);
                do { line[col++] = pixel; } while (col * f->width < (x+k+1) * width);
            }
        }
        do {
            memcpy((uint8_t *)argb + row * pitch, line, (size_t)width * 4);
            ++row;
        } while (row * f->height < (y+1) * height);
    }
    return true;
}
