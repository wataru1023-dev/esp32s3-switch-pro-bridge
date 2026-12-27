#include "hd_rumble_core.h"

#include <string.h>

/* Loudness of the Switch Pro amplitude index 0..100, scaled to the Pro2's linear
 * 0..1023. The old index is logarithmic: 2^(i/32)/8.7 above 32, 2^(i/16)/17 from
 * 16, and quarter-octave steps below. */
static const uint16_t s_amplitude[101] = {
    0, 8, 12, 14, 17, 20, 24, 29, 34, 41, 48, 58,
    68, 81, 97, 115, 120, 126, 131, 137, 143, 149, 156, 163,
    170, 178, 186, 194, 202, 211, 221, 231, 235, 240, 246, 251,
    256, 262, 268, 274, 280, 286, 292, 298, 305, 312, 318, 325,
    333, 340, 347, 355, 363, 371, 379, 387, 396, 404, 413, 422,
    431, 441, 450, 460, 470, 481, 491, 502, 513, 524, 536, 547,
    559, 572, 584, 597, 610, 623, 637, 651, 665, 680, 695, 710,
    725, 741, 757, 774, 791, 808, 826, 844, 863, 882, 901, 921,
    941, 961, 982, 1004, 1023,
};

static const hd_sample_t s_silence = {
    .low_freq = 0x0e1, .low_amp = 0, .high_freq = 0x1e1, .high_amp = 0,
};

/* Pitch codes are logarithmic on both controllers. The Switch Pro uses 32 steps
 * per octave above 10 Hz; the Pro2 uses 96, with code 333 at 110 Hz. */
static uint16_t pitch_code(unsigned switch_pro_code)
{
    return (uint16_t)(switch_pro_code * 3 + 1);
}

static uint16_t amplitude(int index)
{
    return s_amplitude[index < 0 ? 0 : index > 100 ? 100 : index];
}

/* The macOS driver plays every effect at one of two fixed pitches, 175 Hz for
 * dull and 186 Hz for sharp, which feel the same. Other hosts choose their own. */
static bool is_macos_pitch(const uint8_t data[4])
{
    return data[0] == 0x9c && (data[1] & 1) == 0 && data[2] == 0x44;
}

hd_sample_t hd_rumble_decode(const uint8_t data[4], unsigned high_percent)
{
    unsigned high_step = (data[0] | ((data[1] & 1u) << 8)) >> 2;
    hd_sample_t sample = {
        .low_freq = pitch_code(0x40 + (data[2] & 0x7fu)),
        /* The low band counts from 0x40, with its lowest bit stored in byte 2. */
        .low_amp = data[3] < 0x40 ? 0 : amplitude((data[3] - 0x40) * 2 + (data[2] >> 7)),
        .high_freq = pitch_code(0x60 + high_step),
        .high_amp = amplitude(data[1] >> 1),
    };
    if (is_macos_pitch(data)) {
        sample.low_freq = HD_RUMBLE_MACOS_LOW_FREQ;
        sample.low_amp = (uint16_t)(sample.low_amp * HD_RUMBLE_MACOS_LOW_PERCENT / 100);
    } else {
        uint32_t high = sample.high_amp * high_percent / 100;
        sample.high_amp = (uint16_t)(high > 1023 ? 1023 : high);
    }
    return sample;
}

hd_sample_t hd_rumble_scale(hd_sample_t sample, unsigned percent)
{
    uint32_t low = sample.low_amp * percent / 100;
    uint32_t high = sample.high_amp * percent / 100;
    uint32_t sum = low + high;
    if (sum > HD_RUMBLE_MAX_TOTAL) {
        /* Turn both bands down together, so the character of the effect stays. */
        low = low * HD_RUMBLE_MAX_TOTAL / sum;
        high = high * HD_RUMBLE_MAX_TOTAL / sum;
    }
    sample.low_amp = (uint16_t)low;
    sample.high_amp = (uint16_t)high;
    return sample;
}

static bool sample_silent(const hd_sample_t *sample)
{
    return sample->low_amp == 0 && sample->high_amp == 0;
}

static bool frame_silent(const hd_frame_t *frame)
{
    return sample_silent(&frame->left) && sample_silent(&frame->right);
}

static bool sample_equal(const hd_sample_t *a, const hd_sample_t *b)
{
    return a->low_freq == b->low_freq && a->low_amp == b->low_amp &&
           a->high_freq == b->high_freq && a->high_amp == b->high_amp;
}

static void silence(hd_player_t *player)
{
    player->count = 0;
    player->now = (hd_frame_t) {s_silence, s_silence};
}

void hd_player_init(hd_player_t *player)
{
    memset(player, 0, sizeof(*player));
    silence(player);
}

static bool player_silent(const hd_player_t *player)
{
    return player->count == 0 && frame_silent(&player->now);
}

bool hd_player_idle(const hd_player_t *player)
{
    return player_silent(player) && player->stops_left == 0;
}

void hd_player_push(hd_player_t *player, const hd_frame_t *frame, int64_t hold_until_us)
{
    player->hold_until_us = hold_until_us;
    const hd_frame_t *last = player->count ? &player->queue[player->count - 1] : &player->now;
    if ((frame_silent(frame) && frame_silent(last)) ||
        (sample_equal(&frame->left, &last->left) && sample_equal(&frame->right, &last->right))) {
        return;
    }
    if (player->count == HD_RUMBLE_QUEUE) {
        /* The host outruns playback: give up the oldest step, not the latency. */
        memmove(player->queue, player->queue + 1, sizeof(player->queue) - sizeof(player->queue[0]));
        player->count--;
    }
    player->queue[player->count++] = *frame;
}

static void pack_sample(const hd_sample_t *sample, uint8_t out[5])
{
    uint64_t bits = (uint64_t)(sample->low_freq & 0x3ff) |
                    (uint64_t)(sample->low_amp & 0x3ff) << 10 |
                    (uint64_t)(sample->high_freq & 0x3ff) << 20 |
                    (uint64_t)(sample->high_amp & 0x3ff) << 30;
    for (int i = 0; i < 5; i++) {
        out[i] = (uint8_t)(bits >> (8 * i));
    }
}

bool hd_player_next_packet(hd_player_t *player, int64_t now_us, uint8_t packet[HD_RUMBLE_PACKET_SIZE])
{
    if (now_us > player->hold_until_us) {
        silence(player); /* The host went away without stopping the motors. */
    }
    if (!player_silent(player)) {
        player->stops_left = HD_RUMBLE_STOP_PACKETS;
    } else if (player->stops_left == 0) {
        return false;
    }

    uint8_t header = (uint8_t)(0x40 | (HD_RUMBLE_SLOTS << 4) | (player->sequence++ & 0x0f));
    packet[0] = 0;
    packet[1] = packet[17] = header;
    for (int slot = 0; slot < HD_RUMBLE_SLOTS; slot++) {
        if (player->count) {
            player->now = player->queue[0];
            player->count--;
            memmove(player->queue, player->queue + 1, player->count * sizeof(player->queue[0]));
        }
        pack_sample(&player->now.left, packet + 2 + slot * 5);
        pack_sample(&player->now.right, packet + 18 + slot * 5);
    }
    return true;
}

void hd_player_packet_sent(hd_player_t *player)
{
    if (player_silent(player) && player->stops_left > 0) {
        player->stops_left--;
    }
}
