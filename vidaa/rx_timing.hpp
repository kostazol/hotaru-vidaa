/* Local Remote Play only. No extra reads, sleeps, address logging or payload
 * storage. Core owns the socket. Linux timestamps arrive on the same recvmsg
 * as the TOS ancillary data used for the console's video metrics. */
#pragma once
#include "rx_metrics.h"
#include "recovery.h"
#include <arpa/inet.h>
#include <sys/socket.h>
#include <time.h>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <atomic>

namespace hotaru_vidaa {

struct RxTime {
    int64_t mono{}, wall{}, stamp{};
    uint32_t dropped{};
    bool overflow{}, truncated{};
};

inline int64_t rx_clock(clockid_t clock) {
    timespec ts{};
    if (clock_gettime(clock, &ts) != 0) return 0;
    return int64_t(ts.tv_sec)*1000000 + ts.tv_nsec/1000;
}

/* Linux ARM32 can use either a pair of 32-bit longs or time64. Decode
 * according to the actual control message length, without unaligned loads. */
inline int64_t rx_timestamp(const cmsghdr& c, bool nanos) {
    int64_t parts[2]{};
    if (c.cmsg_len == CMSG_LEN(sizeof parts)) {
        std::memcpy(parts, CMSG_DATA(&c), sizeof parts);
    } else if (c.cmsg_len == CMSG_LEN(2*sizeof(int32_t))) {
        int32_t small[2];
        std::memcpy(small, CMSG_DATA(&c), sizeof small);
        parts[0] = small[0];
        parts[1] = small[1];
    } else return 0;
    if (parts[0] <= 0 || parts[0] > INT64_MAX/1000000 - 1 ||
        parts[1] < 0 || parts[1] >= (nanos ? 1000000000 : 1000000)) return 0;
    return parts[0]*1000000 + parts[1]/(nanos ? 1000 : 1);
}

inline RxTime rx_message(const msghdr& message) {
    RxTime t;
    t.mono = rx_clock(CLOCK_MONOTONIC);
    t.wall = rx_clock(CLOCK_REALTIME);
    /* A preemption between clock samples makes the conversion uncertain. */
    if (rx_clock(CLOCK_MONOTONIC) - t.mono > 2000) t.wall = 0;
    t.truncated = (message.msg_flags & MSG_CTRUNC) != 0;
    if (t.truncated) return t;
    msghdr copy = message;
    for (auto *c = CMSG_FIRSTHDR(&copy); c; c = CMSG_NXTHDR(&copy, c)) {
        if (c->cmsg_level != SOL_SOCKET) continue;
        if (c->cmsg_type == SO_TIMESTAMPNS || c->cmsg_type == SO_TIMESTAMP)
            t.stamp = rx_timestamp(*c, c->cmsg_type == SO_TIMESTAMPNS);
        if (c->cmsg_type == SO_RXQ_OVFL && c->cmsg_len == CMSG_LEN(sizeof t.dropped)) {
            std::memcpy(&t.dropped, CMSG_DATA(c), sizeof t.dropped);
            t.overflow = true;
        }
    }
    return t;
}

/* The transport passes one borrowed datagram directly to Core. Match the
 * parsed header at most once before the next socket read. Never dereference
 * the identity or save packet contents. A missing header breaks adjacency. */
class SenderClock {
    struct Header { uint32_t us{}, counter{}; bool seen{}; } prev_, current_;
    const void *pending_{};
    size_t size_{};
    int64_t first_{};
    uint32_t start_{};
    RxClockGap batch_{};

    void finish(RxMetrics& out) {
        if (out.clock_count < RX_CLOCK_CAP) out.clocks[out.clock_count++] = batch_;
        else ++out.omitted;
        first_ = 0;
        batch_ = {};
    }
public:
    void receive(RxMetrics& out, int64_t stamp, uint32_t at, uint32_t wire,
                 const void *buffer, size_t size) {
        if (first_) {
            if (!stamp || !current_.seen) {
                batch_.flags &= ~RX_BURST;
                batch_.span_us = 0;
            }
            if (!stamp || stamp - first_ >= 5000) finish(out);
        }
        prev_ = current_;
        current_ = {};
        pending_ = stamp && size ? buffer : nullptr;
        size_ = size;
        if (wire >= 50000) {
            first_ = stamp;
            batch_.at = at;
            batch_.gap_us = wire;
        }
        if (first_) ++batch_.packets;
    }

    void parsed(RxMetrics& out, const void *buffer, size_t size, uint32_t us, uint32_t counter) {
        if (!pending_) return;
        bool match = pending_ == buffer && size == size_;
        pending_ = nullptr;
        if (!match) return;
        current_ = {us, counter, true};
        ++out.headers;
        if (!first_) return;
        // Both sender fields wrap modulo 2^32. Do not equate their epoch
        // with Linux time or treat reordering/loss as a sender pause.
        uint32_t step = counter - prev_.counter, delta = us - prev_.us;
        bool adjacent = prev_.seen && step == 1 && delta <= 10000000;
        if (batch_.packets == 1) {
            start_ = us;
            batch_.flags = RX_BURST;
            if (prev_.seen) {
                batch_.flags |= RX_PAIR;
                batch_.step = step;
                if (adjacent) {
                    batch_.flags |= RX_ADJACENT;
                    batch_.delta_us = delta;
                }
            }
        } else if (batch_.flags & RX_BURST) {
            if (adjacent && us - start_ <= 10000000) batch_.span_us = us - start_;
            else {
                batch_.flags &= ~RX_BURST;
                batch_.span_us = 0;
            }
        }
    }
};

class RxIntervals {
    struct Batch {
        int64_t first{};
        uint32_t count{}, gap{};

        /* Count packets in [resume, resume+5ms) only after >=50 ms silence.
         * Complete on the next arrival, carrying the run across W boundaries. */
        void observe(int64_t at, uint32_t pause, uint32_t& peak, uint32_t& preceding) {
            if (first && at-first >= 5000) {
                if (count > peak) { peak = count; preceding = gap; }
                first = 0;
            }
            if (pause >= 50000) { first = at; gap = pause; count = 0; }
            if (first) ++count;
        }
    } wire_batch_, read_batch_;
    struct Frame { int64_t when{}; uint16_t index{}; } frames_[128]{};
    uint32_t flags_{}, drops_{}, last_age_{};
    int64_t last_wire_{}, last_read_{}, last_video_{}, last_sound_{}, video_read_{};
    int64_t last_offset_{}, last_frame_{};
    RxMetrics w_{};
    SenderClock clock_{};

    static uint32_t gap(int64_t now, int64_t& prev) {
        auto us = prev && now >= prev ? now-prev : 0;
        prev = now;
        return us > UINT32_MAX ? UINT32_MAX : uint32_t(us);
    }
    static void peak(uint32_t value, uint32_t& high, uint32_t& when, int64_t now) {
        if (value > high) { high = value; when = uint32_t(now/1000); }
    }
    void break_series() {
        last_wire_ = last_video_ = last_sound_ = last_offset_ = 0;
        wire_batch_ = {};
    }

public:
    void enable(uint32_t flags) { flags_ = flags; }

    uint32_t packet(const RxTime& p, unsigned family, const void *buffer = nullptr, size_t size = 0) {
        ++w_.packets;
        if (p.overflow) {
            w_.drops += p.dropped - drops_;
            drops_ = p.dropped;
        }
        if (p.truncated) ++w_.truncated;
        uint32_t read = gap(p.mono, last_read_);
        read_batch_.observe(p.mono, read, w_.read_batch, w_.read_pause_us);
        w_.read50 += read >= 50000;
        w_.read100 += read >= 100000;
        if (family == 2) {
            ++w_.video_packets;
            auto delta = gap(p.mono, video_read_);
            if (delta > w_.video_read_us) w_.video_read_us = delta;
            w_.video_read50 += delta >= 50000;
            w_.video_read100 += delta >= 100000;
        } else if (family == 3) ++w_.sound_packets;

        /* Never infer packet spacing from userspace reads. Reject missing
         * stamps, backwards time and discontinuities of the realtime clock. */
        auto offset = p.wall-p.mono;
        bool valid = p.mono > 0 && p.wall > 0 && p.stamp > 0 && p.wall >= p.stamp &&
                     p.wall-p.stamp <= 10000000 && p.stamp >= last_wire_ &&
                     (!last_offset_ || (offset >= last_offset_-2000 && offset <= last_offset_+2000));
        bool pair = valid && last_wire_;
        uint32_t age = valid ? uint32_t(p.wall-p.stamp) : 0;
        uint32_t wire = 0;
        if (!valid) {
            ++w_.invalid;
            break_series();
        } else {
            ++w_.stamped;
            last_offset_ = offset;
            wire = gap(p.stamp, last_wire_);
            wire_batch_.observe(p.stamp, wire, w_.ingress_batch, w_.ingress_pause_us);
            w_.ingress50 += wire >= 50000;
            w_.ingress100 += wire >= 100000;
            w_.queued20 += age >= 20000;
            if (age > w_.oldest_us) w_.oldest_us = age;
            int64_t at = p.mono-age;
            peak(wire, w_.ingress_us, w_.ingress_at, at);
            if (family == 2) peak(gap(p.stamp, last_video_), w_.video_us, w_.video_at, at);
            if (family == 3) peak(gap(p.stamp, last_sound_), w_.sound_us, w_.sound_at, at);
        }
        if (read > w_.read_us) {
            w_.read_us = read;
            w_.read_at = uint32_t(p.mono/1000);
            w_.pair_valid = pair;
            w_.pair_gap_us = pair ? wire : 0;
            w_.before_us = pair ? last_age_ : 0;
            w_.after_us = pair ? age : 0;
        }
        clock_.receive(w_, valid ? p.stamp : 0, uint32_t((p.mono-age)/1000), wire, buffer, size);
        last_age_ = age;
        return wire;
    }

    void parsed(const void *buffer, size_t size, uint32_t us, uint32_t counter) {
        clock_.parsed(w_, buffer, size, us, counter);
    }

    void assembled(uint16_t index, int64_t now) {
        ++w_.assembled;
        peak(gap(now, last_frame_), w_.assembly_us, w_.assembly_at, now);
        frames_[index%128] = {now, index};
    }
    void delivered(uint16_t index, int64_t now) {
        auto& f = frames_[index%128];
        if (!f.when || f.index != index || now < f.when || now-f.when > 10000000) return;
        ++w_.matched;
        peak(uint32_t(now-f.when), w_.delivery_us, w_.delivery_at, now);
        f.when = 0;
    }
    RxMetrics take() {
        w_.flags = flags_;
        w_.total_drops = drops_;
        auto result = w_;
        w_ = {};
        return result;
    }
};

/* Exactly one Attempt may own the playback session. Reset before start and
 * only after leave/join. No socket descriptor survives an attempt. */
class RxMonitor {
    std::mutex lock_;
    RxIntervals data_;
    uint32_t peer_{};
    bool attached_{};
    std::atomic<bool> enabled_{false};
    VideoTrace trace_{};
    bool accepts(const void *src) const {
        if (!src) return false;
        sockaddr_in from{};
        std::memcpy(&from, src, sizeof from);
        return from.sin_family == AF_INET && from.sin_port == htons(9296) &&
               from.sin_addr.s_addr == peer_;
    }
public:
    // Callbacks already in flight may finish. Leave peer, trace and socket
    // state intact until the workers have joined and reset() is safe.
    void disable() noexcept { enabled_ = false; }

    void reset(const char *ip, VideoTrace trace = nullptr) {
        enabled_ = false;
        std::lock_guard<std::mutex> guard(lock_);
        data_ = {};
        trace_ = trace;
        attached_ = false;
        peer_ = 0;
        if (ip && inet_pton(AF_INET, ip, &peer_) == 1) {
            data_.enable(RX_ENABLED);
            enabled_ = true;
        }
    }

    bool attach(int fd, const sockaddr_storage *src) {
        if (!enabled_) return false;
        std::lock_guard<std::mutex> guard(lock_);
        if (!enabled_ || attached_ || !accepts(src)) return false;
        unsigned flags = RX_ENABLED | RX_ATTACHED;
        int one = 1;
        if (setsockopt(fd, SOL_SOCKET, SO_TIMESTAMPNS, &one, sizeof one) == 0) flags |= RX_NANO;
        else if (setsockopt(fd, SOL_SOCKET, SO_TIMESTAMP, &one, sizeof one) == 0) flags |= RX_MICRO;
        if (setsockopt(fd, SOL_SOCKET, SO_RXQ_OVFL, &one, sizeof one) == 0) flags |= RX_OVERFLOW;
        data_.enable(flags);
        attached_ = true;
        return true;
    }

    void observe(const msghdr& msg, unsigned family, size_t size) {
        if (!enabled_) return;
        if (msg.msg_namelen < sizeof(sockaddr_in) || !accepts(msg.msg_name)) {
            std::lock_guard<std::mutex> guard(lock_);
            data_.parsed(nullptr, 0, 0, 0); // invalidate an unconsumed match
            return;
        }
        const void *buffer = msg.msg_iovlen == 1 && msg.msg_iov &&
            !(msg.msg_flags & MSG_TRUNC) && size <= msg.msg_iov[0].iov_len
            ? msg.msg_iov[0].iov_base : nullptr;
        auto sample = rx_message(msg);
        uint32_t wire;
        {
            std::lock_guard<std::mutex> guard(lock_);
            wire = data_.packet(sample, family, buffer, size);
        }
        if (trace_ && wire >= 50000)
            trace_(uint32_t((sample.mono - (sample.wall - sample.stamp))/1000), TRACE_UDP, 0, wire);
    }

    void parsed(const void *buffer, size_t size, uint32_t us, uint32_t counter) {
        if (!enabled_) return;
        std::lock_guard<std::mutex> guard(lock_);
        data_.parsed(buffer, size, us, counter);
    }

    void frame(uint16_t index, bool delivery) {
        if (!enabled_) return;
        auto now = rx_clock(CLOCK_MONOTONIC);
        {
            std::lock_guard<std::mutex> guard(lock_);
            if (delivery) data_.delivered(index, now);
            else data_.assembled(index, now);
        }
        if (trace_) trace_(uint32_t(now/1000), delivery ? TRACE_DELIVERED : TRACE_ASSEMBLED, index, 0);
    }

    void recovery(unsigned event, uint16_t frame, uint32_t detail) {
        if (enabled_ && trace_)
            trace_(uint32_t(rx_clock(CLOCK_MONOTONIC)/1000), event, frame, detail);
    }

    RxMetrics take() {
        if (!enabled_) return {};
        std::lock_guard<std::mutex> guard(lock_);
        return data_.take();
    }
};
} // namespace hotaru_vidaa
