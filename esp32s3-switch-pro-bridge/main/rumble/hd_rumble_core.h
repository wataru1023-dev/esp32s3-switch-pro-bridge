#pragma once

#include <stdbool.h>
#include <stdint.h>

/* Translation and playback of HD rumble, free of RTOS and radio code. */

#define HD_RUMBLE_PACKET_SIZE 33
#define HD_RUMBLE_SLOTS 3
#define HD_RUMBLE_SLOT_MS 5
#define HD_RUMBLE_PACKET_MS (HD_RUMBLE_SLOTS * HD_RUMBLE_SLOT_MS)
#define HD_RUMBLE_QUEUE 4
#define HD_RUMBLE_STOP_PACKETS 3
/* Both bands of one motor together. The console itself allows 1002 of 1023. */
#define HD_RUMBLE_MAX_TOTAL 800u
/* Dull effects from macOS: 60 Hz, chosen by feel against a Switch 2. That pitch
 * is much more forceful than 175 Hz, so it plays at reduced strength. */
#define HD_RUMBLE_MACOS_LOW_FREQ 250
#define HD_RUMBLE_MACOS_LOW_PERCENT 49

/* One motor for one 5 ms slot, in Pro2 units: 96 pitch steps per octave with 333
 * at 110 Hz, and linear amplitudes 0..1023. */
typedef struct {
    uint16_t low_freq;
    uint16_t low_amp;
    uint16_t high_freq;
    uint16_t high_amp;
} hd_sample_t;

typedef struct {
    hd_sample_t left;
    hd_sample_t right;
} hd_frame_t;

/* Queues host changes so that each one plays for at least one slot. */
typedef struct {
    hd_frame_t queue[HD_RUMBLE_QUEUE];
    uint8_t count;
    uint8_t stops_left;
    uint8_t sequence;
    hd_frame_t now;
    int64_t hold_until_us;
} hd_player_t;

/* Decode one motor (4 bytes) of a Switch Pro rumble frame. high_percent trims the
 * high band of hosts that choose their own pitches; macOS effects are pretuned. */
hd_sample_t hd_rumble_decode(const uint8_t data[4], unsigned high_percent);
/* Apply the user's strength setting and the safety limit. */
hd_sample_t hd_rumble_scale(hd_sample_t sample, unsigned percent);

void hd_player_init(hd_player_t *player);
void hd_player_push(hd_player_t *player, const hd_frame_t *frame, int64_t hold_until_us);
bool hd_player_idle(const hd_player_t *player);
/* Build the next 15 ms packet. False when there is nothing left to send. */
bool hd_player_next_packet(hd_player_t *player, int64_t now_us, uint8_t packet[HD_RUMBLE_PACKET_SIZE]);
/* Report success, so that a failed stop packet is sent again. */
void hd_player_packet_sent(hd_player_t *player);
