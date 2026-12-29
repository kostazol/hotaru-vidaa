#include "core_bridge.h"
#include "core_stores.hpp"
#include <libchiaking/chiaki_ng.hpp>
#include <libchiaking/platform/default.hpp>
#include <libchiaking/platform/storage/default.hpp>
#include <libchiaking/testing/in_memory_console_store.hpp>
#include <libchiaking/testing/in_memory_credential_store.hpp>
#include <libchiaking/testing/in_memory_record_store.hpp>
#include <libchiaking/detail/controllers/motion.hpp>
#include <atomic>
#include <cstddef>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#define CORE_EXPORT extern "C" __attribute__((visibility("default")))
namespace {
using namespace libchiaking;
using namespace libchiaking::consoles;
using namespace libchiaking::play;
using namespace libchiaking::media;

/* Cloud datacenters are not used by console Remote Play. */
class NoCloudStore final : public DatacenterStore {
public:
    auto load(catalog::ServiceGeneration) -> Expected<std::vector<DatacenterMeasurement>, Error> override { return std::vector<DatacenterMeasurement>{}; }
    auto save(catalog::ServiceGeneration, std::span<const DatacenterMeasurement>) -> Expected<void, Error> override { return {}; }
};

std::mutex data_dir_lock;
std::string configured_data_dir;
std::atomic<bool> configured_ps4{false};

std::string current_data_dir() {
    std::lock_guard<std::mutex> lock(data_dir_lock);
    return configured_data_dir;
}

Generation current_generation() noexcept {
    return configured_ps4.load(std::memory_order_relaxed) ? Generation::ps4 : Generation::ps5;
}

class Context {
public:
    platform::DefaultPlatform platform;
    std::string data_dir;
    std::unique_ptr<users::CredentialStore> credentials;
    std::unique_ptr<consoles::ConsoleStore> consoles;
    std::unique_ptr<platform::RecordStore> records;
    NoCloudStore datacenters;
    std::optional<ChiakiNg> core;

    explicit Context(std::string dir = current_data_dir(), bool pairing = false) : data_dir(std::move(dir)) {
        /* add_home_user saves immediately. A candidate account becomes a local
         * user only after the console has accepted the PIN. */
        if (pairing || data_dir.empty())
            credentials = std::make_unique<libchiaking::testing::InMemoryCredentialStore>(platform.threading());
        else
            credentials = std::make_unique<hotaru_vidaa::stores::FileCredentialStore>(data_dir);
        if (!data_dir.empty()) {
            consoles = std::make_unique<hotaru_vidaa::stores::FileConsoleStore>(data_dir);
            records = std::make_unique<platform::DefaultStorageProvider>(data_dir + "/core");
        } else {
            consoles = std::make_unique<libchiaking::testing::InMemoryConsoleStore>(platform.threading());
            records = std::make_unique<libchiaking::testing::InMemoryRecordStore>(platform.threading());
        }
    }

    bool open() {
        auto bound = ChiakiNg::open(platform.factory(), {*credentials, *consoles, datacenters, nullptr, *records});
        if (!bound) return false;
        core.emplace(std::move(*bound));
        return true;
    }
    std::shared_ptr<users::PsUser> player(const Pair& p) {
        auto account = AccountId::from_bytes(std::as_bytes(std::span(p.account)));
        /* Pairing has a temporary credential store. A later LAN start should
         * keep the saved display name rather than replacing it with a default. */
        auto home = credentials->load_home_users();
        if (home) for (const auto& saved : *home) {
            if (saved.account != account) continue;
            auto result = core->users().add_home_user(account, saved.name);
            return result ? *result : nullptr;
        }
        auto result = core->users().add_home_user(account, "Local player");
        return result ? *result : nullptr;
    }
    std::shared_ptr<Console> restore(const Pair& p, Generation gen = current_generation()) {
        auto id = HardwareId::from_bytes(std::as_bytes(std::span(p.mac)));
        auto host = Host::create(p.ip, gen);
        if (!id || !host) return {};
        auto account = AccountId::from_bytes(std::as_bytes(std::span(p.account)));
        auto saved = consoles->load_saved_consoles();
        if (!saved) return {};
        Firmware fw = Firmware::newest(gen);
        ConsoleName name = ConsoleName::of(gen);
        bool console_present = false;
        bool addr_changed = true;
        for (const auto& c : saved->consoles) {
            if (c.hardware_id == *id) {
                fw = c.firmware;
                name = c.name;
                console_present = true;
                addr_changed = !c.last_address || c.last_address->text() != host->text();
                break;
            }
        }
        uint32_t key_type = 0;
        std::optional<DeviceUid> uid;
        bool pairing_present = false;
        bool keys_changed = true;
        for (const auto& sp : saved->pairings) {
            if (sp.account == account && sp.console == *id) {
                key_type = sp.keys.key_type();
                uid = sp.device_uid;
                pairing_present = true;
                keys_changed = std::memcmp(sp.keys.registration_key().data(), p.registration, sizeof p.registration) != 0 ||
                               std::memcmp(sp.keys.remote_play_key().data(), p.key, sizeof p.key) != 0;
                break;
            }
        }
        if (!console_present || addr_changed) {
            if (!consoles->save(SavedConsole{*id, fw, std::move(name), *host})) return {};
        }
        if (!pairing_present || keys_changed) {
            auto keys = PairingKeys::create(std::as_bytes(std::span(p.registration)),
                                            std::as_bytes(std::span(p.key)), key_type);
            if (!keys || !consoles->save(SavedPairing{account, *id, std::move(*keys), uid})) return {};
        }
        if (!core->consoles().remember_saved()) return {};
        return core->consoles().find(*id);
    }
};

class Attempt final : public MediaSink, public SessionEvents {
public:
    Context context;
    CoreCallbacks cb{};
    void *token{};
    std::mutex session_lock;
    std::shared_ptr<Session> session;
    std::shared_ptr<Session> session_handle() {
        std::lock_guard<std::mutex> lock(session_lock);
        return session;
    }
    platform::StopSource cancel;
    std::thread pairing;
    std::atomic<bool> connecting{true}, rest_requested{false};
    bool headless_rest{}, socket_present{};
    uint32_t socket_buffer{}, late_reads{}, longest_read_gap_us{};
    std::atomic<uint32_t> audio_lane_mask{0}, speaker_lane_units{0}, speaker_callback_units{0};
    struct SeatSlot {
        std::atomic<bool> reset_motion{false}, tilt{true}, deadband{true};
        controllers::MotionTracker motion;
        controllers::ControllerInput input;
        bool had_motion{}, had_touch{};
        std::uint32_t motion_seq{};
        /* The console's own strength settings. Factors match chiaki-ng-core's
         * ControllerMap::scaled (off 0, strong 1, medium 0.5, weak 0.33). */
        controllers::FeedbackIntensity haptic_level{controllers::FeedbackIntensity::strong};
        controllers::FeedbackIntensity trigger_level{controllers::FeedbackIntensity::strong};
    };
    SeatSlot seats[controllers::SeatNumber::count];
    bool raw_audio{};
    static int gain_q8(controllers::FeedbackIntensity level) noexcept {
        switch (level) {
            case controllers::FeedbackIntensity::off: return 0;
            case controllers::FeedbackIntensity::medium: return 128;
            case controllers::FeedbackIntensity::weak: return 84;
            case controllers::FeedbackIntensity::strong: break;
        }
        return 256;
    }

    Attempt(const CoreCallbacks& callbacks, void *user, bool registering = false)
        : context(current_data_dir(), registering), cb(callbacks), token(user) {}
    ~Attempt() override { if (pairing.joinable()) { cancel.request_stop(); pairing.join(); } }

    void on_state(SessionState state) override {
        connecting = state == SessionState::connecting;
        if (state == SessionState::playing && cb.event) cb.event(LIVE, 0, token);
    }
    void on_ended(const Outcome& outcome) override {
        Result result = DISCONNECTED;
        int detail = 0;
        if (outcome.rest() == RestOutcome::sent) {
            result = STANDBY;
        } else if (outcome.media_fault()) {
            result = VIDEO_FAIL;
        } else if (headless_rest || rest_requested.load()) {
            result = REQUEST_FAILED;
        }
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
    void on_picture_blocked(bool blocked) override { if (!headless_rest && cb.blocked) cb.blocked(blocked, token); }
    void audio_format(const AudioFormat& format, bool raw) {
        raw_audio = raw;
        if (cb.format) cb.format({format.channels, format.rate, format.frame_size, raw}, token);
    }
    void on_stream_description(const StreamDescription& description) override {
        if (!headless_rest) audio_format(description.audio, false);
    }
    auto on_video(const VideoUnit& unit) -> VideoResult override {
        if (headless_rest) return {VideoVerdict::accepted, 0};
        if (!cb.video) return {VideoVerdict::dropped, 0};
        const auto& frame = unit.frame();
        auto header = unit.profile_header();
        if (!frame.profile_header() && !header.empty() &&
            !cb.video(reinterpret_cast<const uint8_t *>(header.data()), header.size(), 0, false, frame.frame_index(), token))
            return {VideoVerdict::recover, 0};
        auto bytes = frame.bytes();
        return {cb.video(reinterpret_cast<const uint8_t *>(bytes.data()), bytes.size(), frame.frames_lost(), frame.recovered(), frame.frame_index(), token)
            ? VideoVerdict::accepted : VideoVerdict::recover, 0};
    }
    void on_video_gap() override { if (!headless_rest && cb.gap) cb.gap(token); }
    auto on_audio(const AudioUnit& unit) -> AudioResult override {
        if (unit.controller_speaker) {
            speaker_callback_units.fetch_add(1, std::memory_order_relaxed);
            return {};
        }
        if (headless_rest || unit.voice) return {};
        if (unit.kind == AudioUnit::Kind::format || unit.raw_pcm != raw_audio) audio_format(unit.format, unit.raw_pcm);
        if (unit.kind == AudioUnit::Kind::format) return {};
        if (!cb.audio || !cb.audio(reinterpret_cast<const uint8_t *>(unit.bytes.data()), unit.bytes.size(), token))
            return {AudioVerdict::failed, 0};
        return {};
    }
    void on_seat_joined(controllers::SeatNumber seat, controllers::SeatLight light) override {
        if (cb.seat_lightbar)
            cb.seat_lightbar(seat.index(), light.red, light.green, light.blue, token);
        if (cb.seat_event)
            cb.seat_event(seat.index(), true, 0, token);
    }
    void on_seat_refused(const SeatRefusal& refusal) override {
        if (auto seat = refusal.seat(); seat && cb.seat_event)
            cb.seat_event(seat->index(), false, static_cast<int>(refusal.kind()) + 1, token);
    }
    void on_seat_passcode_needed(controllers::SeatNumber seat, bool rejected) override {
        if (cb.seat_event)
            cb.seat_event(seat.index(), false, rejected ? -2 : -1, token);
    }
    void on_seat_left(controllers::SeatNumber seat) override {
        if (cb.seat_event)
            cb.seat_event(seat.index(), false, 0, token);
    }
    void on_feedback(const controllers::ControllerFeedback& feedback) override {
        const unsigned idx = feedback.seat.index();
        if (headless_rest || idx >= controllers::SeatNumber::count) return;
        SeatSlot& slot = seats[idx];
        if (const auto *hi = std::get_if<controllers::HapticIntensity>(&feedback.fact)) {
            slot.haptic_level = hi->level;
            if (slot.haptic_level == controllers::FeedbackIntensity::off) {
                if (cb.seat_rumble) cb.seat_rumble(idx, 0, 0, token);
                else if (idx == 0 && cb.rumble) cb.rumble(0, 0, token);
            }
        }
        if (const auto *ti = std::get_if<controllers::TriggerIntensity>(&feedback.fact)) {
            slot.trigger_level = ti->level;
            if (slot.trigger_level == controllers::FeedbackIntensity::off) {
                ::TriggerEffects off{};
                off.left[0] = off.right[0] = 5;
                if (cb.seat_triggers) cb.seat_triggers(idx, &off, token);
                else if (idx == 0 && cb.triggers) cb.triggers(&off, token);
            }
        }
        const int gain = gain_q8(slot.haptic_level);
        if (const auto *h = std::get_if<controllers::HapticAudio>(&feedback.fact); h && gain && (cb.seat_haptics || (idx == 0 && cb.haptics))) {
            auto pcm = h->pcm;
            const uint8_t *data = reinterpret_cast<const uint8_t *>(pcm.data());
            uint8_t scaled[controllers::HapticAudio::max_bytes];
            if (gain != 256 && pcm.size() <= controllers::HapticAudio::max_bytes && pcm.size() % 2 == 0) {
                for (std::size_t i = 0; i + 1 < pcm.size(); i += 2) {
                    auto v = static_cast<int16_t>(static_cast<uint16_t>(std::to_integer<uint8_t>(pcm[i])) |
                                                  static_cast<uint16_t>(std::to_integer<uint8_t>(pcm[i + 1])) << 8);
                    auto s = static_cast<uint16_t>(static_cast<int16_t>(v * gain / 256));
                    scaled[i] = static_cast<uint8_t>(s);
                    scaled[i + 1] = static_cast<uint8_t>(s >> 8);
                }
                data = scaled;
            }
            if (cb.seat_haptics) cb.seat_haptics(idx, data, pcm.size(), token);
            else if (idx == 0 && cb.haptics) cb.haptics(data, pcm.size(), token);
        }
        if (const auto *r = std::get_if<controllers::Rumble>(&feedback.fact); r) {
            const auto l = static_cast<uint8_t>(r->left * gain / 256);
            const auto rr = static_cast<uint8_t>(r->right * gain / 256);
            if (cb.seat_rumble) cb.seat_rumble(idx, l, rr, token);
            else if (idx == 0 && cb.rumble) cb.rumble(l, rr, token);
        }
        if (const auto *t = std::get_if<controllers::TriggerEffects>(&feedback.fact); t &&
            slot.trigger_level != controllers::FeedbackIntensity::off) {
            auto packed = t->packed();
            ::TriggerEffects out{};
            std::memcpy(out.left, packed.data(), 11);
            std::memcpy(out.right, packed.data() + 11, 11);
            if (cb.seat_triggers) cb.seat_triggers(idx, &out, token);
            else if (idx == 0 && cb.triggers) cb.triggers(&out, token);
        }
        if (const auto *lb = std::get_if<controllers::Lightbar>(&feedback.fact); lb) {
            if (cb.seat_lightbar) cb.seat_lightbar(idx, lb->colour.red, lb->colour.green, lb->colour.blue, token);
            else if (idx == 0 && cb.lightbar) cb.lightbar(lb->colour.red, lb->colour.green, lb->colour.blue, token);
        }
        if (const auto *sc = std::get_if<controllers::SeatConfirmed>(&feedback.fact); sc) {
            if (cb.seat_lightbar) cb.seat_lightbar(idx, sc->colour.red, sc->colour.green, sc->colour.blue, token);
            else if (idx == 0 && cb.lightbar) cb.lightbar(sc->colour.red, sc->colour.green, sc->colour.blue, token);
        }
        if (const auto *pl = std::get_if<controllers::PlayerLeds>(&feedback.fact); pl) {
            if (cb.seat_player_leds) cb.seat_player_leds(idx, pl->player, token);
            else if (idx == 0 && cb.player_leds) cb.player_leds(pl->player, token);
        }
        if (std::holds_alternative<controllers::MotionReset>(feedback.fact)) slot.reset_motion = true;
        if (const auto *m = std::get_if<controllers::MotionSettings>(&feedback.fact)) {
            slot.tilt = m->tilt_correction != 0;
            slot.deadband = m->angular_velocity_deadband != 0;
        }
    }
    void pad(unsigned idx, const VidaaPad& p) {
        if (idx >= controllers::SeatNumber::count) return;
        auto seat = controllers::SeatNumber::create(idx);
        auto s = session_handle();
        if (!seat || !s) return;
        SeatSlot& slot = seats[idx];
        auto& state = slot.input.state();
        state.buttons = p.buttons & controllers::ControllerState::button_mask;
        state.left_x = p.lx; state.left_y = p.ly; state.right_x = p.rx; state.right_y = p.ry;
        state.l2 = p.l2; state.r2 = p.r2;
        if (p.touch_down && !slot.had_touch) state.touches[0].id = 0;
        if (!p.touch_down) state.touches[0].id = -1;
        state.touches[0].x = p.touch_x; state.touches[0].y = p.touch_y;
        slot.had_touch = p.touch_down;
        if (p.motion) {
            if (!slot.had_motion || slot.reset_motion.exchange(false)) slot.motion = controllers::MotionTracker{};
            slot.motion.set_tilt_correction(slot.tilt);
            slot.motion.set_angular_velocity_deadband(slot.deadband);
            if (!slot.had_motion || slot.motion_seq != p.motion_seq) {
                const auto stamp = std::chrono::microseconds(p.motion_ts);
                slot.motion.accelerometer({p.accel_x, p.accel_y, p.accel_z}, stamp);
                slot.motion.gyroscope({p.gyro_x, p.gyro_y, p.gyro_z}, stamp);
                slot.motion_seq = p.motion_seq;
            }
            slot.motion.apply(state);
        } else {
            controllers::ControllerState idle;
            state.gyro_x = idle.gyro_x; state.gyro_y = idle.gyro_y; state.gyro_z = idle.gyro_z;
            state.accel_x = idle.accel_x; state.accel_y = idle.accel_y; state.accel_z = idle.accel_z;
            state.orient_x = idle.orient_x; state.orient_y = idle.orient_y;
            state.orient_z = idle.orient_z; state.orient_w = idle.orient_w;
        }
        slot.had_motion = p.motion;
        static_cast<void>(s->controllers().send(*seat, state));
    }
};

/* UI serializes starts and cleanup joins before another start is allowed. */
std::unique_ptr<Attempt> active;
}

CORE_EXPORT bool core_init(void) {
    try { Context context; return context.open(); } catch (...) { return false; }
}

CORE_EXPORT void core_set_data_dir(const char *dir) {
    try {
        std::lock_guard<std::mutex> lock(data_dir_lock);
        configured_data_dir = dir && *dir ? dir : "";
    } catch (...) {}
}

CORE_EXPORT void core_set_ps4(bool ps4) {
    configured_ps4.store(ps4, std::memory_order_relaxed);
}

CORE_EXPORT size_t core_list_consoles(const char *dir, CoreConsoleEntry *out, size_t max) {
    if (!out || !max) return 0;
    std::string target = dir && *dir ? dir : current_data_dir();
    if (target.empty()) return 0;
    try {
        hotaru_vidaa::stores::FileConsoleStore consoles(target);
        auto saved = consoles.load_saved_consoles();
        if (!saved) return 0;
        hotaru_vidaa::stores::FileCredentialStore creds(target);
        auto users = creds.load_saved_users();
        auto home = creds.load_home_users();
        size_t count = 0;
        for (const auto& p : saved->pairings) {
            if (count >= max) break;
            const SavedConsole *meta = nullptr;
            for (const auto& c : saved->consoles)
                if (c.hardware_id == p.console) { meta = &c; break; }
            if (!meta) continue;
            CoreConsoleEntry entry{};
            entry.ps4 = meta->firmware.generation() == Generation::ps4;
            if (meta->last_address) {
                std::string ip = meta->last_address->text();
                std::snprintf(entry.pair.ip, sizeof entry.pair.ip, "%s", ip.c_str());
            }
            std::memcpy(entry.pair.account, p.account.bytes().data(), sizeof entry.pair.account);
            std::memcpy(entry.pair.mac, p.console.bytes().data(), sizeof entry.pair.mac);
            std::memcpy(entry.pair.registration, p.keys.registration_key().data(), sizeof entry.pair.registration);
            std::memcpy(entry.pair.key, p.keys.remote_play_key().data(), sizeof entry.pair.key);
            std::snprintf(entry.name, sizeof entry.name, "%s", meta->name.text().c_str());
            if (users) for (const auto& u : *users) {
                if (u.account != p.account) continue;
                std::snprintf(entry.user, sizeof entry.user, "%s", u.online_id.c_str());
                break;
            }
            if (!entry.user[0] && home) for (const auto& u : *home) {
                if (u.account != p.account || u.name == "Local player") continue;
                std::snprintf(entry.user, sizeof entry.user, "%s", u.name.c_str());
                break;
            }
            out[count++] = entry;
        }
        return count;
    } catch (...) { return 0; }
}

CORE_EXPORT bool core_update_console_address(const Pair *pair, bool ps4) {
    if (!pair) return false;
    try {
        auto dir = current_data_dir();
        if (dir.empty()) return false;
        auto id = HardwareId::from_bytes(std::as_bytes(std::span(pair->mac)));
        const auto gen = ps4 ? Generation::ps4 : Generation::ps5;
        auto host = Host::create(pair->ip, gen);
        if (!id || !host) return false;
        auto account = AccountId::from_bytes(std::as_bytes(std::span(pair->account)));
        hotaru_vidaa::stores::FileConsoleStore consoles(dir);
        auto saved = consoles.load_saved_consoles();
        if (!saved || std::none_of(saved->pairings.begin(), saved->pairings.end(),
            [&](const SavedPairing& sp) { return sp.account == account && sp.console == *id; })) return false;
        for (auto& c : saved->consoles) {
            if (c.hardware_id != *id || c.firmware.generation() != gen) continue;
            c.last_address = *host;
            return static_cast<bool>(consoles.save(c));
        }
    } catch (...) {}
    return false;
}

CORE_EXPORT bool core_save_console(const char *dir, const CoreConsoleEntry *entry) {
    if (!entry) return false;
    std::string target = dir && *dir ? dir : current_data_dir();
    if (target.empty()) return false;
    try {
        hotaru_vidaa::stores::FileCredentialStore creds(target);
        hotaru_vidaa::stores::FileConsoleStore consoles(target);
        auto home = creds.load_home_users();
        auto saved = consoles.load_saved_consoles();
        if (!home || !saved) return false;
        auto gen = entry->ps4 ? Generation::ps4 : Generation::ps5;
        auto id = HardwareId::from_bytes(std::as_bytes(std::span(entry->pair.mac)));
        auto host = Host::create(entry->pair.ip, gen);
        if (!id || !host) return false;
        auto account = AccountId::from_bytes(std::as_bytes(std::span(entry->pair.account)));
        bool has_user = false;
        for (const auto& u : *home) if (u.account == account) { has_user = true; break; }
        if (!has_user && !creds.save(users::SavedHomeUser{account, "Local player"})) return false;
        Firmware fw = Firmware::newest(gen);
        std::optional<ConsoleName> name;
        for (const auto& c : saved->consoles) {
            if (c.hardware_id == *id) {
                if (c.firmware.generation() == gen) fw = c.firmware;
                name = c.name;
                break;
            }
        }
        if (entry->name[0]) {
            if (auto renamed = ConsoleName::create(entry->name, ConsoleName::Source::renamed))
                name = std::move(*renamed);
        }
        if (!name) name = ConsoleName::of(gen);
        uint32_t key_type = 0;
        std::optional<DeviceUid> uid;
        for (const auto& sp : saved->pairings) {
            if (sp.account == account && sp.console == *id) {
                key_type = sp.keys.key_type();
                uid = sp.device_uid;
                break;
            }
        }
        auto keys = PairingKeys::create(std::as_bytes(std::span(entry->pair.registration)),
                                        std::as_bytes(std::span(entry->pair.key)), key_type);
        if (!keys) return false;
        return static_cast<bool>(consoles.save(SavedConsole{*id, fw, std::move(*name), *host})) &&
               static_cast<bool>(consoles.save(SavedPairing{account, *id, std::move(*keys), uid}));
    } catch (...) { return false; }
}

CORE_EXPORT size_t core_list_users(const char *dir, CoreUserEntry *out, size_t max) {
    if (!out || !max) return 0;
    std::string target = dir && *dir ? dir : current_data_dir();
    if (target.empty()) return 0;
    try {
        hotaru_vidaa::stores::FileCredentialStore creds(target);
        auto signed_in = creds.load_saved_users();
        auto home = creds.load_home_users();
        if (!signed_in || !home) return 0;
        size_t count = 0;
        for (const auto& u : *signed_in) {
            if (count >= max) break;
            CoreUserEntry e{};
            std::memcpy(e.account, u.account.bytes().data(), sizeof e.account);
            e.signed_in = true;
            std::snprintf(e.name, sizeof e.name, "%s", u.online_id.c_str());
            out[count++] = e;
        }
        for (const auto& u : *home) {
            if (count >= max) break;
            bool dup = false;
            for (size_t i = 0; i < count; ++i)
                if (!std::memcmp(out[i].account, u.account.bytes().data(), sizeof out[i].account)) { dup = true; break; }
            if (dup) continue;
            CoreUserEntry e{};
            std::memcpy(e.account, u.account.bytes().data(), sizeof e.account);
            e.signed_in = false;
            std::snprintf(e.name, sizeof e.name, "%s", u.name.c_str());
            out[count++] = e;
        }
        return count;
    } catch (...) { return 0; }
}

CORE_EXPORT bool core_sign_out_all(const char *dir) {
    try {
        std::string target = dir && *dir ? dir : current_data_dir();
        if (target.empty()) return false;
        core_psn_qr_cancel();
        hotaru_vidaa::stores::FileCredentialStore creds(target);
        return static_cast<bool>(creds.sign_out_all());
    } catch (...) { return false; }
}

CORE_EXPORT bool core_has_psn_session(const char *dir) {
    try {
        std::string target = dir && *dir ? dir : current_data_dir();
        if (target.empty()) return false;
        hotaru_vidaa::stores::FileCredentialStore creds(target);
        auto users = creds.load_saved_users();
        return users && !users->empty();
    } catch (...) { return false; }
}

CORE_EXPORT bool core_save_home_user(const char *dir, const uint8_t account[8], const char *name) {
    if (!account) return false;
    std::string target = dir && *dir ? dir : current_data_dir();
    if (target.empty()) return false;
    try {
        hotaru_vidaa::stores::FileCredentialStore creds(target);
        std::array<std::byte, 8> acc_arr{};
        std::memcpy(acc_arr.data(), account, 8);
        return static_cast<bool>(creds.save(users::SavedHomeUser{
            AccountId::from_bytes(acc_arr), name && *name ? name : "Local player"}));
    } catch (...) { return false; }
}

namespace {
struct QrJob {
    Context context;
    platform::StopSource cancel;
    std::mutex lock;
    CoreQrStatus status{};
    std::thread worker;
    ~QrJob() {
        cancel.request_stop();
        if (worker.joinable()) worker.join();
    }
};
std::unique_ptr<QrJob> qr_job;

std::string random_uuid(platform::SecureRandomProvider& rng) {
    std::array<std::byte, 16> raw{};
    if (!rng.fill_bytes(raw)) return "00000000-0000-4000-8000-000000000001";
    raw[6] = (raw[6] & std::byte{0x0f}) | std::byte{0x40};
    raw[8] = (raw[8] & std::byte{0x3f}) | std::byte{0x80};
    char out[40];
    std::snprintf(out, sizeof out,
                  "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
                  std::to_integer<unsigned>(raw[0]), std::to_integer<unsigned>(raw[1]),
                  std::to_integer<unsigned>(raw[2]), std::to_integer<unsigned>(raw[3]),
                  std::to_integer<unsigned>(raw[4]), std::to_integer<unsigned>(raw[5]),
                  std::to_integer<unsigned>(raw[6]), std::to_integer<unsigned>(raw[7]),
                  std::to_integer<unsigned>(raw[8]), std::to_integer<unsigned>(raw[9]),
                  std::to_integer<unsigned>(raw[10]), std::to_integer<unsigned>(raw[11]),
                  std::to_integer<unsigned>(raw[12]), std::to_integer<unsigned>(raw[13]),
                  std::to_integer<unsigned>(raw[14]), std::to_integer<unsigned>(raw[15]));
    return out;
}
}

CORE_EXPORT bool core_psn_qr_start(void) {
    core_psn_qr_cancel();
    try {
        auto job = std::make_unique<QrJob>();
        if (!job->context.open()) return false;
        job->status.step = CORE_QR_PREPARING;
        auto *j = job.get();
        j->worker = std::thread([j]() {
            try {
                static_cast<void>(j->context.core->users().welcome_back());
                static_cast<void>(j->context.core->consoles().remember_saved());
                platform::SystemSecureRandom rng;
                auto dev = users::DeviceId::generate(rng);
                if (!dev) {
                    std::lock_guard<std::mutex> g(j->lock);
                    j->status.step = CORE_QR_FAILED;
                    return;
                }
                auto uuid = random_uuid(rng);
                auto opts = users::QrSignInOptions{}.device_name("VIDAA TV");
                auto res = j->context.core->users().sign_in_with_qr(
                    *dev, uuid, j->cancel.token(),
                    [j](const users::QrSignInState& st) {
                        std::lock_guard<std::mutex> g(j->lock);
                        switch (st.step()) {
                            case users::QrSignInStep::preparing:
                                j->status.step = CORE_QR_PREPARING;
                                break;
                            case users::QrSignInStep::awaiting_approval:
                                j->status.step = CORE_QR_AWAITING;
                                std::snprintf(j->status.url, sizeof j->status.url, "%.*s",
                                              static_cast<int>(st.approval_url().size()), st.approval_url().data());
                                std::snprintf(j->status.user_code, sizeof j->status.user_code, "%.*s",
                                              static_cast<int>(st.user_code().size()), st.user_code().data());
                                break;
                            case users::QrSignInStep::signing_in:
                                j->status.step = CORE_QR_SIGNING_IN;
                                break;
                            default:
                                break;
                        }
                    }, opts);
                if (res && *res) {
                    /* Match any already-paired PS5 on this account to record its DeviceUid for WAN. */
                    static_cast<void>(j->context.core->consoles().consoles_on_account(
                        **res, Generation::ps5, j->cancel.token()));
                    std::lock_guard<std::mutex> g(j->lock);
                    std::memcpy(j->status.account, (*res)->account_id().bytes().data(), sizeof j->status.account);
                    std::snprintf(j->status.online_id, sizeof j->status.online_id, "%s", (*res)->online_id().c_str());
                    j->status.step = CORE_QR_SIGNED_IN;
                    return;
                }
            } catch (...) {}
            std::lock_guard<std::mutex> g(j->lock);
            if (j->status.step != CORE_QR_SIGNED_IN) j->status.step = CORE_QR_FAILED;
        });
        qr_job = std::move(job);
        return true;
    } catch (...) { return false; }
}

CORE_EXPORT CoreQrStep core_psn_qr_poll(CoreQrStatus *out) {
    if (!qr_job) {
        if (out) std::memset(out, 0, sizeof *out);
        return CORE_QR_IDLE;
    }
    std::lock_guard<std::mutex> g(qr_job->lock);
    if (out) *out = qr_job->status;
    return qr_job->status.step;
}

CORE_EXPORT void core_psn_qr_cancel(void) {
    qr_job.reset();
}

CORE_EXPORT bool core_remove_console(const char *dir, const uint8_t account[8], const uint8_t mac[6]) {
    if (!account || !mac) return false;
    std::string target = dir && *dir ? dir : current_data_dir();
    if (target.empty()) return false;
    try {
        hotaru_vidaa::stores::FileConsoleStore consoles(target);
        std::array<std::byte, 8> acc_arr{};
        std::array<std::byte, HardwareId::size> mac_arr{};
        std::memcpy(acc_arr.data(), account, 8);
        std::memcpy(mac_arr.data(), mac, HardwareId::size);
        auto id = HardwareId::from_bytes(mac_arr);
        if (!id) return false;
        return static_cast<bool>(consoles.remove_pairing(AccountId::from_bytes(acc_arr), *id));
    } catch (...) { return false; }
}

CORE_EXPORT CoreStoreInfo core_store_info(const char *dir) {
    CoreStoreInfo info{};
    std::string target = dir && *dir ? dir : current_data_dir();
    if (target.empty()) return info;
    try {
        hotaru_vidaa::stores::FileCredentialStore creds(target);
        hotaru_vidaa::stores::FileConsoleStore consoles(target);
        auto signed_in = creds.load_saved_users();
        auto home = creds.load_home_users();
        auto saved_consoles = consoles.load_saved_consoles();
        if (!signed_in || !home || !saved_consoles) {
            info.corrupt = true;
            return info;
        }
        info.available = true;
        info.users = static_cast<uint32_t>(signed_in->size() + home->size());
        info.consoles = static_cast<uint32_t>(saved_consoles->consoles.size());
        info.pairings = static_cast<uint32_t>(saved_consoles->pairings.size());
    } catch (...) {
        info.corrupt = true;
    }
    return info;
}

CORE_EXPORT bool core_migrate_pair(const char *dir, const Pair *pair) {
    if (!pair) return false;
    std::string target = dir && *dir ? dir : current_data_dir();
    if (target.empty()) return false;
    try {
        hotaru_vidaa::stores::FileCredentialStore creds(target);
        hotaru_vidaa::stores::FileConsoleStore consoles(target);
        auto home = creds.load_home_users();
        auto saved = consoles.load_saved_consoles();
        if (!home || !saved) return false;
        auto id = HardwareId::from_bytes(std::as_bytes(std::span(pair->mac)));
        auto host = Host::create(pair->ip, Generation::ps5);
        auto keys = PairingKeys::create(std::as_bytes(std::span(pair->registration)),
                                        std::as_bytes(std::span(pair->key)), 0);
        if (!id || !host || !keys) return false;
        auto account = AccountId::from_bytes(std::as_bytes(std::span(pair->account)));
        bool has_user = false;
        for (const auto& u : *home) if (u.account == account) { has_user = true; break; }
        if (!has_user && !creds.save(users::SavedHomeUser{account, "Local player"})) return false;
        bool has_console = false;
        for (const auto& c : saved->consoles) if (c.hardware_id == *id) { has_console = true; break; }
        if (!has_console && !consoles.save(SavedConsole{*id, Firmware::newest(Generation::ps5),
                                                        ConsoleName::of(Generation::ps5), *host})) return false;
        bool has_pairing = false;
        for (const auto& p : saved->pairings)
            if (p.account == account && p.console == *id) { has_pairing = true; break; }
        if (!has_pairing && !consoles.save(SavedPairing{account, *id, std::move(*keys)})) return false;
        return true;
    } catch (...) { return false; }
}

CORE_EXPORT bool core_pair_start(const Pair *pair, uint32_t pin, const CoreCallbacks *cb, void *token) {
    if (active || !pair || !cb) return false;
    try {
        auto attempt = std::make_unique<Attempt>(*cb, token, true);
        if (!attempt->context.open()) return false;
        auto *a = attempt.get();
        Pair target = *pair;
        a->pairing = std::thread([a, target, pin]() mutable {
            bool ok = false;
            try {
                auto player = a->context.player(target);
                auto gen = current_generation();
                auto host = Host::create(target.ip, gen);
                auto code = PairingPin::create(pin);
                if (player && host && code) {
                    auto result = a->context.core->consoles().pair_at_home(*player, *host, gen, std::move(*code), a->cancel.token());
                    if (result) {
                        auto id = (*result)->hardware_id();
                        auto acc = AccountId::from_bytes(std::as_bytes(std::span(target.account)));
                        auto loaded = a->context.consoles->load_saved_consoles();
                        if (loaded) {
                            for (const auto& sp : loaded->pairings) {
                                if (sp.account == acc && sp.console == id) {
                                    std::memcpy(target.mac, id.bytes().data(), sizeof target.mac);
                                    std::memcpy(target.registration, sp.keys.registration_key().data(), sizeof target.registration);
                                    std::memcpy(target.key, sp.keys.remote_play_key().data(), sizeof target.key);
                                    ok = true;
                                    break;
                                }
                            }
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

CORE_EXPORT Result core_start_wan(const Pair *pair, unsigned height, unsigned fps, unsigned mbps,
                                  unsigned codec, const CoreCallbacks *cb, void *token) {
    if (active || !pair || !cb || codec > 2) return IO_ERROR;
    std::string dir = current_data_dir();
    if (dir.empty()) return REQUEST_FAILED;
    try {
        auto attempt = std::make_unique<Attempt>(*cb, token);
        if (!attempt->context.open()) return IO_ERROR;
        if (!attempt->context.core->users().welcome_back() ||
            !attempt->context.core->consoles().remember_saved())
            return REQUEST_FAILED;
        auto account = AccountId::from_bytes(std::as_bytes(std::span(pair->account)));
        auto id = HardwareId::from_bytes(std::as_bytes(std::span(pair->mac)));
        if (!id) return REQUEST_FAILED;
        std::shared_ptr<users::PsUser> player = attempt->context.core->users().find(account);
        std::shared_ptr<Console> console = attempt->context.core->consoles().find(*id);
        if (!player || !player->is_signed_in() || !console) return REQUEST_FAILED;
        auto picture = PictureRequest::create(height, fps, mbps * 1000, static_cast<VideoCodec>(codec));
        if (!picture) return IO_ERROR;
        Preferences preferences;
        preferences.picture = *picture;
        preferences.sound = SoundRequest::create(2)->with_audio_profiles(false);
        preferences.output = *OutputRequest::create(1920, false);
        preferences.reconnect_after_drop = true;
        auto *a = attempt.get();
        a->pairing = std::thread([a, player = std::move(player), console = std::move(console), preferences]() mutable {
            Result failure = REQUEST_FAILED;
            try {
                auto started = a->context.core->play().start_over_internet(
                    std::move(player), std::move(console), preferences, *a, *a, a->cancel.token());
                if (started) {
                    std::lock_guard<std::mutex> lock(a->session_lock);
                    a->session = *started;
                    return;
                }
                switch (started.error().kind()) {
                    case StartRefusal::Kind::busy: failure = RP_IN_USE; break;
                    case StartRefusal::Kind::remote_play_disabled: failure = RP_REFUSED; break;
                    case StartRefusal::Kind::console_unreachable: failure = RP_TIMEOUT; break;
                    default: failure = REQUEST_FAILED; break;
                }
            } catch (...) { failure = IO_ERROR; }
            a->connecting = false;
            if (a->cb.event && !a->cancel.token().stop_requested())
                a->cb.event(failure, 0, a->token);
        });
        active = std::move(attempt);
        return WAIT;
    } catch (...) { return IO_ERROR; }
}

CORE_EXPORT bool core_wan_ready(const char *dir, const uint8_t account[8], const uint8_t mac[6]) {
    if (!account || !mac) return false;
    std::string target = dir && *dir ? dir : current_data_dir();
    if (target.empty()) return false;
    try {
        hotaru_vidaa::stores::FileCredentialStore creds(target);
        hotaru_vidaa::stores::FileConsoleStore consoles(target);
        auto signed_in = creds.load_saved_users();
        auto saved = consoles.load_saved_consoles();
        if (!signed_in || !saved) return false;
        std::array<std::byte, 8> acc_arr{};
        std::array<std::byte, HardwareId::size> mac_arr{};
        std::memcpy(acc_arr.data(), account, 8);
        std::memcpy(mac_arr.data(), mac, HardwareId::size);
        auto acc = AccountId::from_bytes(acc_arr);
        auto id = HardwareId::from_bytes(mac_arr);
        if (!id) return false;
        bool has_user = false;
        for (const auto& u : *signed_in) if (u.account == acc) { has_user = true; break; }
        if (!has_user) return false;
        /* The first QR sign-in precedes the PIN. PairedPlay::found_on_account
         * resolves a missing PS5 UID at start and uses the main PS4 for PS4. */
        for (const auto& p : saved->pairings)
            if (p.account == acc && p.console == *id) return true;
        return false;
    } catch (...) { return false; }
}

CORE_EXPORT int core_nat_type(void) {
    try {
        Context context;
        if (!context.open()) return 0;
        platform::StopSource stop;
        auto res = context.core->play().nat_type(stop.token());
        if (!res) return 0;
        return static_cast<int>(*res);
    } catch (...) { return 0; }
}

CORE_EXPORT Result core_rest_start(const Pair *pair, const CoreCallbacks *cb, void *token) {
    if (active || !pair || !cb) return IO_ERROR;
    try {
        auto attempt = std::make_unique<Attempt>(*cb, token);
        attempt->headless_rest = true;
        if (!attempt->context.open()) return IO_ERROR;
        auto player = attempt->context.player(*pair);
        auto console = attempt->context.restore(*pair);
        if (!player || !console) return REQUEST_FAILED;
        auto picture = PictureRequest::create(360, 30, 2000, VideoCodec::h264);
        if (!picture) return IO_ERROR;
        Preferences preferences;
        preferences.picture = *picture;
        preferences.sound = SoundRequest::create(2)->with_audio_profiles(false);
        preferences.output = *OutputRequest::create(640, false);
        preferences.reconnect_after_drop = false;
        auto started = attempt->context.core->play().start_on_console(player, console, preferences, *attempt, *attempt);
        if (!started) return started.error().kind() == StartRefusal::Kind::busy ? RP_IN_USE : REQUEST_FAILED;
        attempt->session = *started;
        active = std::move(attempt);
        return WAIT;
    } catch (...) { return IO_ERROR; }
}

CORE_EXPORT void core_input(const VidaaPad *pad) { core_input_seat(0, pad); }
CORE_EXPORT void core_input_seat(unsigned seat, const VidaaPad *pad) {
    if (active && pad) try { active->pad(seat, *pad); } catch (...) {}
}
CORE_EXPORT bool core_seat_add(unsigned seat, bool dualsense, const uint8_t *account) {
    if (!active || seat == 0 || seat >= controllers::SeatNumber::count) return false;
    auto target = controllers::SeatNumber::create(seat);
    auto s = active->session_handle();
    if (!target || !s) return false;
    try {
        std::optional<AccountId> as;
        if (account) {
            std::array<std::byte, 8> bytes{};
            std::memcpy(bytes.data(), account, 8);
            as = AccountId::from_bytes(bytes);
        }
        const auto kind = dualsense ? controllers::ControllerKind::dualsense : controllers::ControllerKind::dualshock4;
        return static_cast<bool>(s->seats().add_player(*target, kind, as));
    } catch (...) { return false; }
}
CORE_EXPORT bool core_seat_remove(unsigned seat) {
    if (!active || seat == 0 || seat >= controllers::SeatNumber::count) return false;
    auto target = controllers::SeatNumber::create(seat);
    auto s = active->session_handle();
    if (!target || !s) return false;
    try { return static_cast<bool>(s->seats().remove_player(*target)); } catch (...) { return false; }
}
CORE_EXPORT void core_seat_pin(unsigned seat, const char *pin) {
    if (!active || !pin || seat == 0 || seat >= controllers::SeatNumber::count) return;
    auto target = controllers::SeatNumber::create(seat);
    auto s = active->session_handle();
    if (!target || !s) return;
    try {
        if (auto code = AccessCode::parse(pin))
            static_cast<void>(s->seats().enter_passcode(*target, std::move(*code)));
    } catch (...) {}
}
CORE_EXPORT unsigned core_seat_count(void) {
    if (!active) return 0;
    auto s = active->session_handle();
    if (!s) return 0;
    try {
        unsigned n = 0;
        for (const auto& seat : s->seats().all()) if (!seat.is_empty()) ++n;
        return n;
    } catch (...) { return 0; }
}
CORE_EXPORT void core_pin(const char *pin) {
    if (!active || !pin) return;
    if (auto s = active->session_handle()) try {
        if (auto code = AccessCode::parse(pin)) static_cast<void>(s->login_pin().submit(std::move(*code)));
    } catch (...) {}
}
CORE_EXPORT bool core_request_idr(void) {
    try {
        if (!active) return false;
        auto s = active->session_handle();
        return s && s->request_keyframe();
    } catch (...) { return false; }
}
CORE_EXPORT void core_video_presented(void) {
    if (!active || active->headless_rest) return;
    if (auto s = active->session_handle())
        static_cast<void>(s->video_presented());
}
CORE_EXPORT void core_video_rejected(uint16_t frame, int cause) {
    if (!active || active->headless_rest) return;
    if (auto s = active->session_handle()) try {
        s->video_rejected(frame, cause);
    } catch (...) {}
}
CORE_EXPORT bool core_rest(void) {
    try {
        if (!active) return false;
        auto s = active->session_handle();
        if (!s) return false;
        active->rest_requested = true;
        return s->leave(Leave::rest_console);
    } catch (...) { return false; }
}
CORE_EXPORT bool core_connecting(void) { return active && active->connecting.load(); }
CORE_EXPORT CoreStats core_stats(void) {
    CoreStats result{};
    if (!active) return result;
    if (auto s = active->session_handle()) try {
        const auto& journal = s->journal();
        auto clamp32 = [](std::uint64_t v) -> uint32_t {
            return v > UINT32_MAX ? UINT32_MAX : static_cast<uint32_t>(v);
        };
        auto parse_u32 = [&clamp32](std::string_view msg, std::string_view key, uint32_t& out) -> bool {
            auto pos = msg.find(key);
            if (pos == std::string_view::npos) return false;
            pos += key.size();
            if (pos >= msg.size() || msg[pos] < '0' || msg[pos] > '9') return false;
            std::uint64_t v = 0;
            while (pos < msg.size() && msg[pos] >= '0' && msg[pos] <= '9') {
                unsigned d = static_cast<unsigned>(msg[pos++] - '0');
                if (v > (UINT64_MAX - d) / 10u) v = UINT64_MAX;
                else v = v * 10u + d;
            }
            out = clamp32(v);
            return true;
        };
        if (journal) {
            for (int i = 0; i < 256; ++i) {
                auto entry = journal->read();
                if (!entry) break;
                auto msg = entry->message();
                if (msg.find(" media_health ") == std::string_view::npos) continue;
                uint32_t buf = 0, late = 0, gap = 0;
                bool ok = parse_u32(msg, "socket_buffer=", buf);
                ok = parse_u32(msg, "late_reads=", late) && ok;
                ok = parse_u32(msg, "longest_read_gap_us=", gap) && ok;
                if (ok) {
                    active->socket_present = true;
                    active->socket_buffer = buf;
                    active->late_reads = late;
                    active->longest_read_gap_us = gap;
                }
                auto lanes_pos = msg.find("audio_lanes=");
                if (lanes_pos != std::string_view::npos) {
                    lanes_pos += 12;
                    uint32_t mask = 0, speaker_units = 0;
                    if (msg.substr(lanes_pos, 4) != "none") {
                        while (lanes_pos < msg.size() && msg[lanes_pos] >= '0' && msg[lanes_pos] <= '9') {
                            unsigned tag = 0;
                            while (lanes_pos < msg.size() && msg[lanes_pos] >= '0' && msg[lanes_pos] <= '9')
                                tag = tag * 10u + static_cast<unsigned>(msg[lanes_pos++] - '0');
                            if (lanes_pos >= msg.size() || msg[lanes_pos] != ':') break;
                            ++lanes_pos;
                            std::uint64_t units = 0;
                            while (lanes_pos < msg.size() && msg[lanes_pos] >= '0' && msg[lanes_pos] <= '9') {
                                unsigned d = static_cast<unsigned>(msg[lanes_pos++] - '0');
                                units = units > (UINT64_MAX - d) / 10u ? UINT64_MAX : units * 10u + d;
                            }
                            if (units > 0 && tag < 32) {
                                mask |= (1u << tag);
                                if (tag >= 6 && tag < 10) {
                                    uint32_t add = clamp32(units);
                                    speaker_units = speaker_units > UINT32_MAX - add ? UINT32_MAX : speaker_units + add;
                                }
                            }
                            if (lanes_pos < msg.size() && msg[lanes_pos] == ',') ++lanes_pos;
                            else break;
                        }
                    }
                    active->audio_lane_mask.store(mask, std::memory_order_relaxed);
                    active->speaker_lane_units.store(speaker_units, std::memory_order_relaxed);
                }
            }
        }
        auto stats = s->statistics();
        result.video_units = stats.link.video_units;
        result.keyframes = stats.video.keyframe_requests;
        result.assembled_video = stats.link.assembled_video;
        result.fec_repaired = stats.link.fec_repaired_frames;
        result.dropped_posts = stats.link.dropped_posts;
        result.reorder_skipped = stats.link.reorder_skipped;
        result.reorder_dropped = stats.link.reorder_dropped;
        result.loop_errors = stats.loop_errors;
        result.audio_failures = stats.audio_failures;
        result.controller_pending = clamp32(stats.controller_pending);
        result.available = stats.link.available;
        result.connecting = active->connecting.load();
        if (stats.link.round_trip.present) {
            result.rtt_present = true;
            result.rtt_us = clamp32(stats.link.round_trip.smoothed_us);
            result.rtt_var_us = clamp32(stats.link.round_trip.variation_us);
            result.rtt_recent_max_us = clamp32(stats.link.round_trip.recent_max_us);
        }
        if (stats.link.reception.present) {
            result.rx_present = true;
            result.rx_jitter_us = clamp32(stats.link.reception.jitter_us);
            result.rx_received = clamp32(stats.link.reception.received);
            result.rx_lost = clamp32(stats.link.reception.lost);
        }
        if (stats.link.video_metrics.present) {
            auto clamp_pos = [&clamp32](std::int32_t v) -> uint32_t {
                return v > 0 ? clamp32(static_cast<std::uint64_t>(v)) : 0u;
            };
            result.vm_present = true;
            result.vm_throughput_bps = clamp32(stats.link.video_metrics.throughput_bps);
            result.vm_send_interval_us = clamp_pos(stats.link.video_metrics.send_interval_us);
            result.vm_recv_interval_us = clamp_pos(stats.link.video_metrics.receive_interval_us);
            result.vm_transfer_time_us = clamp_pos(stats.link.video_metrics.transfer_time_us);
        }
        if (active->socket_present) {
            result.socket_present = true;
            result.socket_buffer = active->socket_buffer;
            result.late_reads = active->late_reads;
            result.longest_read_gap_us = active->longest_read_gap_us;
        }
        result.audio_lane_mask = active->audio_lane_mask.load(std::memory_order_relaxed);
        uint32_t spk = active->speaker_lane_units.load(std::memory_order_relaxed);
        uint32_t spk_cb = active->speaker_callback_units.load(std::memory_order_relaxed);
        result.speaker_lane_units = spk > spk_cb ? spk : spk_cb;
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
