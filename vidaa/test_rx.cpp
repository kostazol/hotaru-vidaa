#include "rx_timing.hpp"
#include <cassert>
#include <cstdio>
#include <initializer_list>
#include <unistd.h>

using namespace hotaru_vidaa;

static RxTime event(int64_t read, int64_t age = 100) {
    return {read, read + 1000000000, read + 1000000000 - age};
}

static void intervals() {
    RxIntervals data;
    data.enable(RX_ENABLED | RX_ATTACHED | RX_NANO | RX_OVERFLOW);
    data.packet(event(100000), 2);
    auto next = event(220000);
    next.overflow = true;
    next.dropped = 7;
    data.packet(next, 2);
    auto w = data.take();
    assert(w.ingress_us == 120000 && w.read_us == 120000 && w.pair_valid);
    assert(w.ingress100 == 1 && w.read100 == 1 && w.pair_gap_us == 120000);
    assert(w.drops == 7 && w.total_drops == 7 && w.ingress_batch == 0);
    data.packet(event(221000), 3);
    data.packet(event(224999), 2);
    data.packet(event(225000), 2);
    w = data.take();
    assert(w.ingress_batch == 3 && w.ingress_pause_us == 120000 && w.read_batch == 3);
    assert(w.drops == 0 && w.total_drops == 7 && w.read50 == 0);
    next = event(345000, 119100);
    next.overflow = true;
    next.dropped = 9;
    data.packet(next, 2);
    w = data.take();
    assert(w.pair_valid && w.pair_gap_us == 1000 && w.read_us == 120000);
    assert(w.before_us == 100 && w.after_us == 119100 && w.ingress50 == 0);
    assert(w.queued20 == 1 && w.drops == 2 && w.total_drops == 9);

    RxIntervals mixed;
    mixed.packet(event(100000), 2);
    for (int i = 1; i < 12; ++i) mixed.packet(event(100000+i*10000), 3);
    mixed.packet(event(220000), 2);
    w = mixed.take();
    assert(w.video_us == 120000 && w.sound_us == 10000 && w.ingress_us == 10000);
    assert(w.video_read100 == 1 && w.read100 == 0 && w.sound_packets == 11);
    auto step = event(330000);
    step.wall += 50000;
    step.stamp += 50000;
    mixed.packet(step, 2);
    mixed.packet(event(340000), 2);
    mixed.packet(event(350000, 25000), 2);
    mixed.packet({360000, 0, 0, 0, false, true}, 2);
    w = mixed.take();
    assert(w.invalid == 3 && w.truncated == 1 && !w.pair_valid && w.ingress_us == 0);
    assert(w.read_us == 110000 && w.video_us == 0);
    mixed.assembled(65535, 430000);
    mixed.assembled(0, 510000);
    mixed.delivered(65535, 530000);
    mixed.delivered(65535, 540000);
    mixed.assembled(128, 550000);
    mixed.delivered(0, 560000);
    w = mixed.take();
    assert(w.assembled == 3 && w.assembly_us == 80000 && w.matched == 1);
    assert(w.delivery_us == 100000 && w.delivery_at == 530);
    mixed.delivered(128, 580000);
    assert(mixed.take().delivery_us == 30000);
}

static void sender_clock() {
    RxIntervals data;
    char reused[8]{}, other[8]{};
    auto packet = [&](int64_t read, uint32_t us, uint32_t id) {
        data.packet(event(read), 2, reused, sizeof reused);
        data.parsed(reused, sizeof reused, us, id);
        data.parsed(reused, sizeof reused, 0, 0); // already consumed
    };
    packet(100000, UINT32_MAX-999, UINT32_MAX);
    packet(180000, 250, 0);
    auto w = data.take();
    assert(w.headers == 2 && !w.clock_count);
    packet(181000, 45000, 1);
    packet(184999, 79500, 2);
    packet(185000, 80000, 3);
    w = data.take();
    const auto& g = w.clocks[0];
    assert(w.clock_count == 1 && w.headers == 3 && g.at == 179 && g.gap_us == 80000);
    assert(g.flags == 7 && g.step == 1 && g.delta_us == 1250);
    assert(g.packets == 3 && g.span_us == 79250);
    packet(265000, 160000, 4); // sender also paused
    packet(266000, 160100, 6); // missing packet inside burst
    packet(271000, 161000, 7);
    packet(351000, 241000, 9); // missing packet across gap
    packet(357000, 242000, 10);
    packet(437000, 150000, 11); // backwards sender clock
    packet(442000, 151000, 12);
    w = data.take();
    assert(w.clock_count == 3 && w.clocks[0].flags == 3 && w.clocks[0].delta_us == 80000);
    assert(!w.clocks[0].span_us && w.clocks[1].flags == 5 && w.clocks[1].step == 2);
    assert(!w.clocks[1].delta_us && w.clocks[2].flags == 5 && !w.clocks[2].delta_us);
    data.packet(event(443000), 3, reused, 8);
    data.parsed(other, 8, 151500, 13);
    data.parsed(reused, 8, 151500, 13);
    packet(523000, 152500, 14);
    data.packet(event(524000), 3, reused, 8);
    data.parsed(reused, 7, 152600, 15);
    packet(529000, 155000, 16);
    data.packet({530000,0,0}, 3, reused, 8);
    data.parsed(reused, 8, 155500, 17);
    packet(609000, 156000, 18);
    w = data.take();
    assert(w.headers == 3 && w.clock_count == 1 && !w.clocks[0].flags && !w.clocks[0].span_us);
    for (unsigned i = 0; i < RX_CLOCK_CAP + 3; ++i)
        packet(690000 + i*80000, 157000 + i*1000, 19+i);
    w = data.take();
    assert(w.clock_count == RX_CLOCK_CAP && w.omitted == 2);
}

static void timestamps() {
    alignas(cmsghdr) unsigned char cbuf[CMSG_SPACE(16)]{};
    msghdr m{};
    m.msg_control = cbuf;
    m.msg_controllen = sizeof cbuf;
    auto& c = *CMSG_FIRSTHDR(&m);
    int32_t small[] = {7, 987654321};
    c.cmsg_level = SOL_SOCKET;
    c.cmsg_type = SO_TIMESTAMPNS;
    c.cmsg_len = CMSG_LEN(sizeof small);
    std::memcpy(CMSG_DATA(&c), small, sizeof small);
    assert(rx_message(m).stamp == 7987654);
    int64_t large[] = {8000000000, 987654};
    c.cmsg_type = SO_TIMESTAMP;
    c.cmsg_len = CMSG_LEN(sizeof large);
    std::memcpy(CMSG_DATA(&c), large, sizeof large);
    assert(rx_message(m).stamp == 8000000000987654);
    m.msg_flags = MSG_CTRUNC;
    assert(rx_message(m).stamp == 0);
    m.msg_flags = 0;
    c.cmsg_type = SO_RXQ_OVFL;
    c.cmsg_len = CMSG_LEN(sizeof(uint32_t));
    uint32_t count = 123;
    std::memcpy(CMSG_DATA(&c), &count, sizeof count);
    assert(rx_message(m).overflow && rx_message(m).dropped == count);
}

#if !defined(__arm__) // QEMU user-mode does not consistently translate ancillary data.
static void loopback() {
    int tx = socket(AF_INET, SOCK_DGRAM, 0), rx = socket(AF_INET, SOCK_DGRAM, 0);
    assert(tx >= 0 && rx >= 0);
    sockaddr_in local{};
    local.sin_family = AF_INET;
    local.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    assert(bind(rx, reinterpret_cast<sockaddr*>(&local), sizeof local) == 0);
    socklen_t len = sizeof local;
    assert(getsockname(rx, reinterpret_cast<sockaddr*>(&local), &len) == 0);
    sockaddr_in src = local;
    src.sin_port = htons(9296);
    assert(bind(tx, reinterpret_cast<sockaddr*>(&src), sizeof src) == 0);
    sockaddr_storage from{};
    std::memcpy(&from, &src, sizeof src);
    RxMonitor m;
    m.reset(nullptr);
    assert(!m.attach(rx, &from));
    m.reset("127.0.0.2");
    assert(!m.attach(rx, &from));
    m.reset("127.0.0.1");
    assert(m.attach(rx, &from) && !m.attach(rx, &from));
    timeval timeout{1, 0};
    assert(setsockopt(rx, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof timeout) == 0);
    int one = 1;
    assert(setsockopt(rx, IPPROTO_IP, IP_RECVTOS, &one, sizeof one) == 0);
    auto send = [&] {
        assert(sendto(tx, "x", 1, 0, reinterpret_cast<sockaddr*>(&local), sizeof local) == 1);
    };
    auto read = [&] {
        alignas(cmsghdr) unsigned char ctrl[256]{};
        char ch;
        iovec vec{&ch, 1};
        msghdr msg{};
        msg.msg_name = &from;
        msg.msg_namelen = sizeof from;
        msg.msg_control = ctrl;
        msg.msg_controllen = sizeof ctrl;
        msg.msg_iov = &vec;
        msg.msg_iovlen = 1;
        assert(recvmsg(rx, &msg, 0) == 1 && ch == 'x');
        m.observe(msg, 2, 1);
        bool tos = false;
        for (auto c = CMSG_FIRSTHDR(&msg); c; c = CMSG_NXTHDR(&msg, c))
            if (c->cmsg_level == IPPROTO_IP && c->cmsg_type == IP_TOS) tos = true;
        assert(tos);
    };
    send(); read();
    usleep(115000);
    send(); read();
    auto idle = m.take();
    send();
    usleep(115000);
    read();
    auto queued = m.take();
    for (auto& sample : {idle, queued}) {
        assert(sample.read_us >= 100000 && sample.pair_valid && !sample.invalid);
        std::printf("UDP loopback read=%u ingress=%u age=%u us\n",
                    sample.read_us, sample.pair_gap_us, sample.after_us);
    }
    assert(idle.pair_gap_us >= 100000 && queued.after_us >= 100000);
    assert(queued.read_us >= queued.pair_gap_us + 80000);
    m.disable();
    send(); read();
    auto stopped = m.take();
    assert(!stopped.flags && !stopped.packets);
    close(rx);
    close(tx);
}
#endif

static unsigned events[TRACE_END+1];
static void collect(uint32_t, unsigned event, uint16_t index, uint32_t) {
    assert(index==65535 && event<=TRACE_END);
    ++events[event];
}

int main() {
    RxMonitor m;
    m.reset(nullptr, collect);
    m.frame(65535, true);
    m.recovery(TRACE_DEPENDENCY, 65535, 1);
    assert(!events[TRACE_DELIVERED] && !events[TRACE_DEPENDENCY]);
    m.reset("127.0.0.1", collect);
    m.frame(65535, false);
    m.recovery(TRACE_DEPENDENCY, 65535, 1);
    m.frame(65535, true);
    assert(events[TRACE_ASSEMBLED]==1 && events[TRACE_DELIVERED]==1 && events[TRACE_DEPENDENCY]==1);
    m.disable();
    m.disable();
    m.frame(65535, false);
    m.recovery(TRACE_DEPENDENCY, 65535, 1);
    m.frame(65535, true);
    assert(events[TRACE_ASSEMBLED]==1 && events[TRACE_DELIVERED]==1 && events[TRACE_DEPENDENCY]==1);
    m.reset("127.0.0.1", collect);
    m.frame(65535, true);
    assert(events[TRACE_DELIVERED]==2 && m.take().flags == RX_ENABLED);
    intervals();
    sender_clock();
    timestamps();
#if !defined(__arm__)
    loopback();
#endif
    std::puts("PASS: packet gaps, queues, bursts, loss counters, clocks and frame delivery");
}
