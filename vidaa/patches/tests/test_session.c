// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
// Include private CTRL handlers so a test can inject events without network I/O.
#include "ctrl.c"
#include <chiaki/senkusha.h>
#include <pthread.h>

void test_media(void);

static pthread_barrier_t barrier;
static ChiakiSession session;
static ChiakiLog log_sink;
static ChiakiTakionCallback notify;
static void *listener;
static bool need_pin, opened, closed, monitoring;
static const uint8_t sample_pin[] = { 1, 2, 3, 4 };

static void meet(void)
{
    int result = pthread_barrier_wait(&barrier);
    assert(!result || result == PTHREAD_BARRIER_SERIAL_THREAD);
}

static void begin(void)
{
    alarm(4); // Fail a stuck test before the 5 s ACK or 30 s connect timeout.
    ChiakiConnectInfo config = { .host = "127.0.0.1", .ps5 = true };
    assert(chiaki_session_init(&session, &config, &log_sink) == CHIAKI_ERR_SUCCESS);
    session.connect_info.host_addrinfo_selected = session.connect_info.host_addrinfos;
    opened = closed = need_pin = monitoring = false;
}

static void end(void)
{
    assert(opened == closed);
    assert(!session.active_senkusha);
    chiaki_session_fini(&session);
    alarm(0);
}

static void display(void *user, bool unavailable)
{
    unsigned *count = user;
    assert(unavailable == (*count == 0));
    ++*count;
}

static void test_display(void)
{
    begin();
    unsigned count = 0;
    uint8_t on[] = { 1 }, off[] = { 0 };
    uint8_t blocked[] = { 0, 0 }, allowed[] = { 1, 0xff };
    for(unsigned registered = 0; registered < 2; ++registered)
    {
        session.display_sink = (ChiakiCtrlDisplaySink){ &count, registered ? display : NULL };
        ctrl_message_received_displaya(&session.ctrl, on, sizeof(on));
        ctrl_message_received_displayb(&session.ctrl, blocked, sizeof(blocked));
        ctrl_message_received_displayb(&session.ctrl, blocked, sizeof(blocked));
        ctrl_message_received_displayb(&session.ctrl, allowed, sizeof(allowed));
        ctrl_message_received_displaya(&session.ctrl, off, sizeof(off));
        assert(count == 2 * registered);
        count = 0;
        ctrl_message_received_displaya(&session.ctrl, on, sizeof(on));
        ctrl_message_received_displayb(&session.ctrl, blocked, sizeof(blocked));
        ctrl_message_received_displaya(&session.ctrl, off, sizeof(off));
        assert(count == registered);
        ctrl_message_received_displayb(&session.ctrl, allowed, sizeof(allowed));
        assert(count == 2 * registered);
        count = 0;
    }
    end();
}

ChiakiErrorCode __wrap_chiaki_ctrl_start(ChiakiCtrl *ctrl)
{
    ctrl->session->ctrl_login_pin_requested = need_pin;
    ctrl->session->ctrl_session_id_received = !need_pin;
    return CHIAKI_ERR_SUCCESS;
}

ChiakiErrorCode __wrap_chiaki_ctrl_join(ChiakiCtrl *ctrl)
{
    assert(ctrl->should_stop);
    return CHIAKI_ERR_SUCCESS;
}

void __real_chiaki_ctrl_set_login_pin(ChiakiCtrl *, const uint8_t *, size_t);
void __wrap_chiaki_ctrl_set_login_pin(ChiakiCtrl *ctrl, const uint8_t *pin, size_t size)
{
    meet();
    meet();
    assert(size == sizeof(sample_pin) && !memcmp(pin, sample_pin, size));
    __real_chiaki_ctrl_set_login_pin(ctrl, pin, size);
}

static void test_pin_disconnect(void)
{
    begin();
    need_pin = true;
    assert(chiaki_session_set_login_pin(&session, sample_pin, sizeof(sample_pin)) == CHIAKI_ERR_SUCCESS);
    assert(chiaki_mutex_lock(&session.ctrl.notif_mutex) == CHIAKI_ERR_SUCCESS);
    assert(chiaki_session_start(&session) == CHIAKI_ERR_SUCCESS);
    meet(); // Session is handing the PIN to CTRL. CTRL still holds notif_mutex.
    ctrl_failed(&session.ctrl, CHIAKI_QUIT_REASON_CTRL_CONNECTION_REFUSED);
    ctrl_failed(&session.ctrl, CHIAKI_QUIT_REASON_CTRL_CONNECT_FAILED);
    meet();
    assert(chiaki_mutex_unlock(&session.ctrl.notif_mutex) == CHIAKI_ERR_SUCCESS);
    assert(chiaki_session_join(&session) == CHIAKI_ERR_SUCCESS);
    assert(session.quit_reason == CHIAKI_QUIT_REASON_CTRL_CONNECTION_REFUSED);
    assert(!session.login_pin && !session.login_pin_entered && !opened);
    end();
}

ChiakiErrorCode __wrap_chiaki_takion_connect(ChiakiTakion *t, ChiakiTakionConnectInfo *info,
                                             chiaki_socket_t *socket)
{
    (void)socket;
    assert(!opened);
    t->log = info->log;
    notify = info->cb;
    listener = info->cb_user;
    opened = true;
    meet();
    return CHIAKI_ERR_SUCCESS;
}

ChiakiErrorCode __wrap_chiaki_takion_send_message_data(ChiakiTakion *t, uint8_t flags, uint16_t channel,
                                                       uint8_t *data, size_t size, ChiakiSeqNum32 *seq)
{
    (void)t; (void)flags; (void)seq;
    assert(channel == 1 && data && size);
    meet(); // Sent the version request. Intentionally omit the ACK.
    return CHIAKI_ERR_SUCCESS;
}

ChiakiErrorCode __wrap_chiaki_takion_send_congestion(ChiakiTakion *t, ChiakiTakionCongestionPacket *p)
{
    (void)t; (void)p;
    return CHIAKI_ERR_SUCCESS;
}

ChiakiErrorCode __real_chiaki_congestion_control_start(ChiakiCongestionControl *, ChiakiTakion *,
                                                       ChiakiPacketStats *, double);
ChiakiErrorCode __wrap_chiaki_congestion_control_start(ChiakiCongestionControl *c, ChiakiTakion *t,
                                                       ChiakiPacketStats *stats, double limit)
{
    ChiakiErrorCode result = __real_chiaki_congestion_control_start(c, t, stats, limit);
    monitoring = result == CHIAKI_ERR_SUCCESS;
    return result;
}

void __wrap_chiaki_takion_close(ChiakiTakion *t)
{
    assert(opened && !closed);
    if(t == &session.stream_connection.takion)
        assert(monitoring && !session.stream_connection.congestion_control.thread.thread);
    closed = true;
}

static void connect_probe(void)
{
    meet();
    ChiakiTakionEvent event = { .type = CHIAKI_TAKION_EVENT_TYPE_CONNECTED };
    notify(&event, listener);
    meet();
}

static void test_cancel(bool after_connect)
{
    begin();
    assert(chiaki_session_start(&session) == CHIAKI_ERR_SUCCESS);
    if(after_connect)
        connect_probe();
    else
        meet();
    assert(chiaki_session_stop(&session) == CHIAKI_ERR_SUCCESS);
    assert(chiaki_session_join(&session) == CHIAKI_ERR_SUCCESS);
    assert(session.quit_reason == CHIAKI_QUIT_REASON_STOPPED && closed);
    end();
}

static void *run_probe(void *user)
{
    ChiakiErrorCode *result = user;
    ChiakiSenkusha probe;
    assert(chiaki_senkusha_init(&probe, &session) == CHIAKI_ERR_SUCCESS);
    *result = chiaki_senkusha_run(&probe, &session.mtu_in, &session.mtu_out, &session.rtt_us, NULL);
    chiaki_senkusha_fini(&probe);
    return NULL;
}

static void test_probe_disconnect(void)
{
    begin();
    ChiakiErrorCode result = CHIAKI_ERR_SUCCESS;
    pthread_t thread;
    assert(!pthread_create(&thread, NULL, run_probe, &result));
    connect_probe();
    ChiakiTakionEvent event = { .type = CHIAKI_TAKION_EVENT_TYPE_DISCONNECT };
    notify(&event, listener);
    assert(!pthread_join(thread, NULL));
    assert(result == CHIAKI_ERR_DISCONNECTED && closed);
    end();
}

static void *run_stream(void *user)
{
    chiaki_stream_connection_run(user, NULL);
    return NULL;
}

static void test_cancel_stream(void)
{
    begin();
    pthread_t thread;
    assert(!pthread_create(&thread, NULL, run_stream, &session.stream_connection));
    meet();
    // The stream lock is released in the first wait after congestion control starts.
    assert(chiaki_stream_connection_stop(&session.stream_connection) == CHIAKI_ERR_SUCCESS);
    assert(!pthread_join(thread, NULL));
    assert(monitoring && closed);
    end();
}

int main(void)
{
    assert(chiaki_lib_init() == CHIAKI_ERR_SUCCESS);
    chiaki_log_init(&log_sink, 0, NULL, NULL);
    assert(!pthread_barrier_init(&barrier, NULL, 2));
    test_display();
    test_pin_disconnect();
    test_cancel(false);
    test_cancel(true);
    test_probe_disconnect();
    test_cancel_stream();
    assert(!pthread_barrier_destroy(&barrier));
    test_media();
    puts("PASS: chiaki CTRL, PIN, cancellation, packet stats, video and audio recovery");
    return 0;
}
