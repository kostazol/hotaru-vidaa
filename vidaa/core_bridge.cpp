#include "core_bridge.h"
#include <libchiaking/chiaki_ng.hpp>
#include <libchiaking/platform/default.hpp>
#include <libchiaking/testing/in_memory_console_store.hpp>
#include <libchiaking/testing/in_memory_credential_store.hpp>
#include <libchiaking/testing/in_memory_record_store.hpp>
#include <libchiaking/detail/controllers/motion.hpp>
#include <atomic>
#include <cstring>
#include <memory>
#include <thread>

#define CORE_EXPORT extern "C" __attribute__((visibility("default")))
namespace {
using namespace libchiaking;
using namespace libchiaking::consoles;
using namespace libchiaking::play;
using namespace libchiaking::media;

/* The TV's existing private profile is the single durable store. These are
 * ordinary memory stores for one real library instance. No network, session
 * or other protocol provider is simulated. */
class NoCloudStore final : public DatacenterStore {
public:
    auto load(catalog::ServiceGeneration) -> Expected<std::vector<DatacenterMeasurement>, Error> override { return std::vector<DatacenterMeasurement>{}; }
    auto save(catalog::ServiceGeneration, std::span<const DatacenterMeasurement>) -> Expected<void, Error> override { return {}; }
};

class Context {
public:
    platform::DefaultPlatform platform;
    libchiaking::testing::InMemoryCredentialStore credentials{platform.threading()};
    libchiaking::testing::InMemoryConsoleStore consoles{platform.threading()};
    libchiaking::testing::InMemoryRecordStore records{platform.threading()};
    NoCloudStore datacenters;
    std::optional<ChiakiNg> core;

    bool open() {
        auto bound = ChiakiNg::open(platform.factory(), {credentials, consoles, datacenters, nullptr, records});
        if (!bound) return false;
        core.emplace(std::move(*bound));
        return true;
    }
    std::shared_ptr<users::PsUser> player(const Pair& p) {
        auto account = AccountId::from_bytes(std::as_bytes(std::span(p.account)));
        auto result = core->users().add_home_user(account, "Local player");
        return result ? *result : nullptr;
    }
    std::shared_ptr<Console> restore(const Pair& p) {
        auto id = HardwareId::from_bytes(std::as_bytes(std::span(p.mac)));
        auto host = Host::create(p.ip, Generation::ps5);
        // The LAN wire uses the registration and Remote Play keys. The old
        // fixed-size TV profile does not have the internet pairing key type.
        auto keys = PairingKeys::create(std::as_bytes(std::span(p.registration)), std::as_bytes(std::span(p.key)), 0);
        if (!id || !host || !keys) return {};
        auto account = AccountId::from_bytes(std::as_bytes(std::span(p.account)));
        if (!consoles.save(SavedConsole{*id, Firmware::newest(Generation::ps5), ConsoleName::of(Generation::ps5), *host}) ||
            !consoles.save(SavedPairing{account, *id, std::move(*keys)})) return {};
        if (!core->consoles().remember_saved()) return {};
        return core->consoles().find(*id);
    }
};

class Attempt final : public MediaSink, public SessionEvents {
public:
    Context context;
    CoreCallbacks cb{};
    void *token{};
    std::shared_ptr<Session> session;
    platform::StopSource cancel;
    std::thread pairing;
    std::atomic<bool> connecting{true}, reset_motion{false};
    std::atomic<bool> tilt{true}, deadband{true};
    controllers::MotionTracker motion;
    controllers::ControllerInput input;
    bool had_motion{}, had_touch{}, raw_audio{};
    std::uint32_t motion_seq{};

    Attempt(const CoreCallbacks& callbacks, void *user) : cb(callbacks), token(user) {}
    ~Attempt() override { if (pairing.joinable()) { cancel.request_stop(); pairing.join(); } }

    void on_state(SessionState state) override {
        connecting = state == SessionState::connecting;
        if (state == SessionState::playing && cb.event) cb.event(LIVE, 0, token);
    }
    void on_ended(const Outcome& outcome) override {
        Result result = DISCONNECTED;
        int detail = 0;
        if (outcome.media_fault()) result = VIDEO_FAIL;
        if (auto reason = outcome.cause()) {
            detail = static_cast<int>(*reason) + 1;
            switch (*reason) {
                case EndReason::Cause::session_request_in_use: result = RP_IN_USE; break;
                case EndReason::Cause::session_request_connection_refused:
                case EndReason::Cause::control_connection_refused:
                case EndReason::Cause::control_refused: result = RP_REFUSED; break;
                case EndReason::Cause::session_request_version_mismatch: result = RP_VERSION; break;
                case EndReason::Cause::session_request_timeout:
                case EndReason::Cause::control_timeout: result = RP_TIMEOUT; break;
                case EndReason::Cause::session_request_refused:
                case EndReason::Cause::pairing_rejected: result = REQUEST_FAILED; break;
                default: break;
            }
        }
        if (cb.event) cb.event(result, detail, token);
    }
    void on_login_pin_needed(bool rejected) override {
        if (cb.event) cb.event(rejected ? BAD_LOGIN_PIN : LOGIN_PIN, 0, token);
    }
    void on_picture_blocked(bool blocked) override { if (cb.blocked) cb.blocked(blocked, token); }
    void audio_format(const AudioFormat& format, bool raw) {
        raw_audio = raw;
        if (cb.format) cb.format({format.channels, format.rate, format.frame_size, raw}, token);
    }
    void on_stream_description(const StreamDescription& description) override { audio_format(description.audio, false); }
    auto on_video(const VideoUnit& unit) -> VideoResult override {
        if (!cb.video) return {VideoVerdict::dropped, 0};
        const auto& frame = unit.frame();
        auto header = unit.profile_header();
        if (!frame.profile_header() && !header.empty() &&
            !cb.video(reinterpret_cast<const uint8_t *>(header.data()), header.size(), 0, false, token))
            return {VideoVerdict::recover, 0};
        auto bytes = frame.bytes();
        return {cb.video(reinterpret_cast<const uint8_t *>(bytes.data()), bytes.size(), frame.frames_lost(), frame.recovered(), token)
            ? VideoVerdict::accepted : VideoVerdict::recover, 0};
    }
    void on_video_gap() override { if (cb.gap) cb.gap(token); }
    auto on_audio(const AudioUnit& unit) -> AudioResult override {
        if (unit.voice || unit.controller_speaker) return {};
        if (unit.kind == AudioUnit::Kind::format || unit.raw_pcm != raw_audio) audio_format(unit.format, unit.raw_pcm);
        if (unit.kind == AudioUnit::Kind::format) return {};
        if (!cb.audio || !cb.audio(reinterpret_cast<const uint8_t *>(unit.bytes.data()), unit.bytes.size(), token))
            return {AudioVerdict::failed, 0};
        return {};
    }
    void on_feedback(const controllers::ControllerFeedback& feedback) override {
        if (feedback.seat.index() != 0) return;
        if (const auto *h = std::get_if<controllers::HapticAudio>(&feedback.fact); h && cb.haptics)
            cb.haptics(reinterpret_cast<const uint8_t *>(h->pcm.data()), h->pcm.size(), token);
        if (const auto *r = std::get_if<controllers::Rumble>(&feedback.fact); r && cb.rumble) cb.rumble(r->left, r->right, token);
        if (const auto *t = std::get_if<controllers::TriggerEffects>(&feedback.fact); t && cb.triggers) {
            auto packed = t->packed();
            ::TriggerEffects out{};
            std::memcpy(out.left, packed.data(), 11);
            std::memcpy(out.right, packed.data() + 11, 11);
            cb.triggers(&out, token);
        }
        if (std::holds_alternative<controllers::MotionReset>(feedback.fact)) reset_motion = true;
        if (const auto *m = std::get_if<controllers::MotionSettings>(&feedback.fact)) {
            tilt = m->tilt_correction != 0;
            deadband = m->angular_velocity_deadband != 0;
        }
    }
    void pad(const VidaaPad& p) {
        if (!session) return;
        auto& state = input.state();
        state.buttons = p.buttons & controllers::ControllerState::button_mask;
        state.left_x = p.lx; state.left_y = p.ly; state.right_x = p.rx; state.right_y = p.ry;
        state.l2 = p.l2; state.r2 = p.r2;
        if (p.touch_down && !had_touch) state.touches[0].id = 0;
        if (!p.touch_down) state.touches[0].id = -1;
        state.touches[0].x = p.touch_x; state.touches[0].y = p.touch_y;
        had_touch = p.touch_down;
        if (p.motion) {
            if (!had_motion || reset_motion.exchange(false)) motion = controllers::MotionTracker{};
            motion.set_tilt_correction(tilt);
            motion.set_angular_velocity_deadband(deadband);
            if (!had_motion || motion_seq != p.motion_seq) {
                const auto stamp = std::chrono::microseconds(p.motion_ts);
                motion.accelerometer({p.accel_x, p.accel_y, p.accel_z}, stamp);
                motion.gyroscope({p.gyro_x, p.gyro_y, p.gyro_z}, stamp);
                motion_seq = p.motion_seq;
            }
            motion.apply(state);
        } else {
            controllers::ControllerState idle;
            state.gyro_x = idle.gyro_x; state.gyro_y = idle.gyro_y; state.gyro_z = idle.gyro_z;
            state.accel_x = idle.accel_x; state.accel_y = idle.accel_y; state.accel_z = idle.accel_z;
            state.orient_x = idle.orient_x; state.orient_y = idle.orient_y;
            state.orient_z = idle.orient_z; state.orient_w = idle.orient_w;
        }
        had_motion = p.motion;
        static_cast<void>(session->controllers().send(controllers::SeatNumber::first(), state));
    }
};

/* UI serializes starts and cleanup joins before another start is allowed. */
std::unique_ptr<Attempt> active;
}

CORE_EXPORT bool core_init(void) {
    try { Context context; return context.open(); } catch (...) { return false; }
}

CORE_EXPORT bool core_pair_start(const Pair *pair, uint32_t pin, const CoreCallbacks *cb, void *token) {
    if (active || !pair || !cb) return false;
    try {
        auto attempt = std::make_unique<Attempt>(*cb, token);
        if (!attempt->context.open()) return false;
        auto *a = attempt.get();
        Pair target = *pair;
        a->pairing = std::thread([a, target, pin]() mutable {
            bool ok = false;
            try {
                auto player = a->context.player(target);
                auto host = Host::create(target.ip, Generation::ps5);
                auto code = PairingPin::create(pin);
                if (player && host && code) {
                    auto result = a->context.core->consoles().pair_at_home(*player, *host, Generation::ps5, std::move(*code), a->cancel.token());
                    if (result) {
                        auto id = (*result)->hardware_id();
                        auto saved = a->context.consoles.pairing(AccountId::from_bytes(std::as_bytes(std::span(target.account))), id);
                        if (saved) {
                            std::memcpy(target.mac, id.bytes().data(), sizeof target.mac);
                            std::memcpy(target.registration, saved->keys.registration_key().data(), sizeof target.registration);
                            std::memcpy(target.key, saved->keys.remote_play_key().data(), sizeof target.key);
                            ok = true;
                        }
                    }
                }
            } catch (...) { ok = false; }
            if (a->cb.paired) a->cb.paired(ok ? &target : nullptr, a->token);
            std::memset(&target, 0, sizeof target);
        });
        active = std::move(attempt);
        return true;
    } catch (...) { return false; }
}

CORE_EXPORT bool core_wake(const Pair *pair) {
    if (active || !pair) return false;
    try {
        Context context;
        if (!context.open()) return false;
        auto player = context.player(*pair);
        auto console = context.restore(*pair);
        return player && console && static_cast<bool>(console->wake(*player));
    } catch (...) { return false; }
}

CORE_EXPORT Result core_start(const Pair *pair, unsigned height, unsigned fps, unsigned mbps,
                              unsigned codec, const CoreCallbacks *cb, void *token) {
    if (active || !pair || !cb || codec > 2) return IO_ERROR;
    try {
        auto attempt = std::make_unique<Attempt>(*cb, token);
        if (!attempt->context.open()) return IO_ERROR;
        auto player = attempt->context.player(*pair);
        auto console = attempt->context.restore(*pair);
        if (!player || !console) return REQUEST_FAILED;
        auto picture = PictureRequest::create(height, fps, mbps * 1000, static_cast<VideoCodec>(codec));
        if (!picture) return IO_ERROR;
        Preferences preferences;
        preferences.picture = *picture;
        preferences.sound = SoundRequest::create(2)->with_audio_profiles(false);
        preferences.output = *OutputRequest::create(1920, false);
        preferences.reconnect_after_drop = true;
        auto started = attempt->context.core->play().start_on_console(player, console, preferences, *attempt, *attempt);
        if (!started) return started.error().kind() == StartRefusal::Kind::busy ? RP_IN_USE : REQUEST_FAILED;
        attempt->session = *started;
        active = std::move(attempt);
        return WAIT;
    } catch (...) { return IO_ERROR; }
}

CORE_EXPORT void core_input(const VidaaPad *pad) { if (active && pad) try { active->pad(*pad); } catch (...) {} }
CORE_EXPORT void core_pin(const char *pin) {
    if (active && active->session && pin) try {
        if (auto code = AccessCode::parse(pin)) static_cast<void>(active->session->login_pin().submit(std::move(*code)));
    } catch (...) {}
}
CORE_EXPORT bool core_request_idr(void) {
    try { return active && active->session && active->session->request_keyframe(); } catch (...) { return false; }
}
CORE_EXPORT bool core_rest(void) {
    try { return active && active->session && active->session->leave(Leave::rest_console); } catch (...) { return false; }
}
CORE_EXPORT bool core_connecting(void) { return active && active->connecting.load(); }
CORE_EXPORT CoreStats core_stats(void) {
    CoreStats result{};
    if (active && active->session) try {
        auto stats = active->session->statistics();
        result = {stats.link.video_units, stats.video.keyframe_requests, stats.link.available, active->connecting.load()};
    } catch (...) {}
    return result;
}
CORE_EXPORT void core_stop(void) {
    if (!active) return;
    active->cancel.request_stop();
    if (active->pairing.joinable()) active->pairing.join();
    if (active->session) {
        static_cast<void>(active->session->leave());
        active->session->wait_until_ended();
        active->session.reset();
    }
    active.reset();
}
