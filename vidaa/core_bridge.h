/* C boundary shared by the TV runtime and the newer C++23 protocol library. */
#pragma once
#ifdef __cplusplus
extern "C" {
#endif
#include "remote.h"

typedef struct {
    uint32_t channels, rate, frames;
    bool raw_pcm;
} CoreAudioFormat;

typedef struct {
    void (*paired)(const Pair *, void *);
    void (*event)(Result, int, void *);
    bool (*video)(const uint8_t *, size_t, int32_t, bool, uint16_t frame, void *);
    void (*gap)(void *);
    void (*format)(CoreAudioFormat, void *);
    bool (*audio)(const uint8_t *, size_t, void *);
    void (*haptics)(const uint8_t *, size_t, void *);
    void (*rumble)(uint8_t, uint8_t, void *);
    void (*triggers)(const TriggerEffects *, void *);
    void (*lightbar)(uint8_t, uint8_t, uint8_t, void *);
    void (*player_leds)(uint8_t, void *);
    void (*blocked)(bool, void *);
    void (*seat_event)(unsigned seat, bool joined, int refusal, void *);
    void (*seat_haptics)(unsigned seat, const uint8_t *, size_t, void *);
    void (*seat_rumble)(unsigned seat, uint8_t, uint8_t, void *);
    void (*seat_triggers)(unsigned seat, const TriggerEffects *, void *);
    void (*seat_lightbar)(unsigned seat, uint8_t, uint8_t, uint8_t, void *);
    void (*seat_player_leds)(unsigned seat, uint8_t, void *);
} CoreCallbacks;

typedef struct {
    uint64_t video_units, keyframes;
    uint64_t assembled_video, fec_repaired, dropped_posts, reorder_skipped, reorder_dropped;
    uint64_t loop_errors, audio_failures;
    uint32_t controller_pending;
    bool available, connecting;
    bool rtt_present;
    uint32_t rtt_us, rtt_var_us, rtt_recent_max_us;
    bool rx_present;
    uint32_t rx_jitter_us, rx_received, rx_lost;
    bool vm_present;
    uint32_t vm_throughput_bps, vm_send_interval_us, vm_recv_interval_us, vm_transfer_time_us;
    bool socket_present;
    uint32_t socket_buffer, late_reads, longest_read_gap_us;
    uint32_t audio_lane_mask, speaker_lane_units;
    bool audio_lanes_present; /* A complete report was seen, including audio_lanes=none. */
    uint32_t main_lane_units, speaker_tag_units, speaker_callback_units;
} CoreStats;

typedef struct {
    bool available, corrupt;
    uint32_t users, consoles, pairings;
} CoreStoreInfo;

typedef struct {
    Pair pair;
    bool ps4;
    char name[32];
    char user[32];
} CoreConsoleEntry;

typedef struct {
    uint8_t account[8];
    bool signed_in;
    char name[64];
} CoreUserEntry;

typedef enum {
    CORE_QR_IDLE = 0,
    CORE_QR_PREPARING = 1,
    CORE_QR_AWAITING = 2,
    CORE_QR_SIGNING_IN = 3,
    CORE_QR_SIGNED_IN = 4,
    CORE_QR_FAILED = 5
} CoreQrStep;

typedef struct {
    CoreQrStep step;
    char url[768];
    char user_code[16];
    uint8_t account[8];
    char online_id[64];
} CoreQrStatus;

bool core_init(void);
void core_set_data_dir(const char *dir);
void core_set_ps4(bool ps4);
CoreStoreInfo core_store_info(const char *dir);
bool core_migrate_pair(const char *dir, const Pair *pair);
size_t core_list_consoles(const char *dir, CoreConsoleEntry *out, size_t max);
bool core_save_console(const char *dir, const CoreConsoleEntry *entry);
bool core_update_console_address(const Pair *pair, bool ps4);
bool core_remove_console(const char *dir, const uint8_t account[8], const uint8_t mac[6]);
size_t core_list_users(const char *dir, CoreUserEntry *out, size_t max);
bool core_save_home_user(const char *dir, const uint8_t account[8], const char *name);
bool core_sign_out_all(const char *dir);
bool core_has_psn_session(const char *dir);
bool core_psn_qr_start(void);
CoreQrStep core_psn_qr_poll(CoreQrStatus *out);
void core_psn_qr_cancel(void);
bool core_pair_start(const Pair *, uint32_t, const CoreCallbacks *, void *);
bool core_wake(const Pair *);
Result core_start(const Pair *, unsigned height, unsigned fps, unsigned mbps,
                  unsigned codec, const CoreCallbacks *, void *);
Result core_start_wan(const Pair *, unsigned height, unsigned fps, unsigned mbps,
                      unsigned codec, const CoreCallbacks *, void *);
bool core_wan_ready(const char *dir, const uint8_t account[8], const uint8_t mac[6]);
int core_nat_type(void);
Result core_rest_start(const Pair *, const CoreCallbacks *, void *);
void core_input(const VidaaPad *);
void core_input_seat(unsigned seat, const VidaaPad *);
bool core_seat_add(unsigned seat, bool dualsense, const uint8_t *account);
bool core_seat_remove(unsigned seat);
void core_seat_pin(unsigned seat, const char *pin);
unsigned core_seat_count(void);
void core_pin(const char *);
bool core_request_idr(void);
void core_video_presented(void);
void core_video_rejected(uint16_t frame, int cause);
bool core_rest(void);
bool core_connecting(void);
CoreStats core_stats(void);
void core_stop(void);
#ifdef __cplusplus
}
#endif
