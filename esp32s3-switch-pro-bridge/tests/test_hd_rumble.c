/* The Switch Pro to Pro2 rumble translation, checked against the published
 * formulas of both formats, and the 5 ms playback queue. */
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "hd_rumble_core.h"

static double pro2_hz(unsigned code) { return 110.0 * pow(2.0, (code - 333.0) / 96.0); }

static hd_sample_t unpack(const uint8_t *data)
{
    uint64_t bits = 0;
    for (int i = 0; i < 5; i++) bits |= (uint64_t)data[i] << (8 * i);
    return (hd_sample_t) {bits & 0x3ff, (bits >> 10) & 0x3ff, (bits >> 20) & 0x3ff, (bits >> 30) & 0x3ff};
}

static void test_pitch_matches_in_hertz(void)
{
    for (unsigned step = 0; step < 128; step++) {
        uint8_t data[4] = {(uint8_t)(step << 2), (uint8_t)(step >> 6), (uint8_t)step, 0x40};
        hd_sample_t s = hd_rumble_decode(data, 100);
        double low = 10.0 * pow(2.0, (step + 0x40) / 32.0);
        double high = 10.0 * pow(2.0, (step + 0x60) / 32.0);
        assert(fabs(pro2_hz(s.low_freq) / low - 1) < 0.01);
        assert(fabs(pro2_hz(s.high_freq) / high - 1) < 0.01);
    }
    /* The default bands: 160 Hz and 320 Hz, the latter the Pro2's own idle code. */
    hd_sample_t s = hd_rumble_decode((uint8_t[]) {0x00, 0x01, 0x40, 0x40}, 100);
    assert(lround(pro2_hz(s.low_freq)) == 160 && s.high_freq == 0x1e1);
}

static void test_amplitudes(void)
{
    assert(hd_rumble_decode((uint8_t[]) {0, 1, 0x40, 0x40}, 100).low_amp == 0);
    assert(hd_rumble_decode((uint8_t[]) {0, 0, 0, 0}, 100).low_amp == 0);
    int previous_low = -1, previous_high = -1;
    for (int index = 0; index <= 100; index++) {
        uint8_t data[4] = {0, (uint8_t)(index * 2), (uint8_t)((index & 1) << 7), (uint8_t)(0x40 + index / 2)};
        hd_sample_t s = hd_rumble_decode(data, 100);
        assert(s.low_amp == s.high_amp); /* Same loudness scale in both bands. */
        assert(s.low_amp > previous_low && s.high_amp > previous_high);
        previous_low = s.low_amp;
        previous_high = s.high_amp;
        double expected = index >= 32 ? pow(2, index / 32.0) / 8.7 : pow(2, index / 16.0) / 17;
        if (index >= 16) assert(fabs(s.low_amp / 1023.0 - fmin(expected, 1)) < 0.001);
    }
    assert(previous_low == 1023);
    /* Values beyond the documented safe range stay at full scale. */
    hd_sample_t s = hd_rumble_decode((uint8_t[]) {0, 0xfe, 0x80, 0xff}, 100);
    assert(s.low_amp == 1023 && s.high_amp == 1023);
}

static void test_macos_low_band_is_deepened(void)
{
    /* The driver's bytes for intensity 1.0: dull, sharp, and its neutral frame. */
    hd_sample_t dull = hd_rumble_decode((uint8_t[]) {0x9c, 0x00, 0x44, 0x72}, 100);
    hd_sample_t sharp = hd_rumble_decode((uint8_t[]) {0x9c, 0xc8, 0x44, 0x40}, 100);
    assert(fabs(pro2_hz(dull.low_freq) - 60) < 1.5 && dull.high_amp == 0);
    assert(dull.low_amp == 1023 * HD_RUMBLE_MACOS_LOW_PERCENT / 100);
    assert(fabs(pro2_hz(sharp.high_freq) - 186) < 2 && sharp.high_amp == 1023 && sharp.low_amp == 0);
    /* A host that chooses another pitch keeps it, at full strength. */
    hd_sample_t other = hd_rumble_decode((uint8_t[]) {0x9c, 0x01, 0x44, 0x72}, 100);
    assert(fabs(pro2_hz(other.low_freq) - 174.5) < 2 && other.low_amp == 1023);
}

static void test_high_band_trim(void)
{
    const uint8_t game[4] = {0x00, 0xc9, 0x40, 0x72}, mac[4] = {0x9c, 0xc8, 0x44, 0x40};
    hd_sample_t s = hd_rumble_decode(game, 60);
    assert(s.high_amp == 613 && s.low_amp == 1023 && s.high_freq == 0x1e1);
    assert(hd_rumble_decode(game, 200).high_amp == 1023);
    assert(hd_rumble_decode(mac, 60).high_amp == 1023);
}

static void test_strength_and_limit(void)
{
    hd_sample_t s = {385, 100, 481, 50};
    hd_sample_t half = hd_rumble_scale(s, 50);
    assert(half.low_amp == 50 && half.high_amp == 25 && half.low_freq == 385);
    for (unsigned percent = 10; percent <= 200; percent += 10) {
        hd_sample_t loud = hd_rumble_scale((hd_sample_t) {385, 1023, 481, 511}, percent);
        assert(loud.low_amp + loud.high_amp <= HD_RUMBLE_MAX_TOTAL);
        assert(abs(loud.low_amp - 2 * loud.high_amp) <= 4); /* Balance is kept. */
    }
}

static hd_frame_t level(uint16_t amp)
{
    hd_sample_t s = {385, amp, 481, 0};
    return (hd_frame_t) {s, s};
}

static void test_playback(void)
{
    hd_player_t player;
    uint8_t packet[HD_RUMBLE_PACKET_SIZE];
    hd_player_init(&player);
    hd_frame_t off = level(0), a = level(100), b = level(200), c = level(300);

    /* A silent host causes no traffic at all. */
    for (int i = 0; i < 100; i++) hd_player_push(&player, &off, 1000);
    assert(hd_player_idle(&player) && !hd_player_next_packet(&player, 0, packet));

    /* Each change gets its own 5 ms slot, in order; repeats take none. */
    hd_player_push(&player, &a, 1000);
    hd_player_push(&player, &a, 1000);
    hd_player_push(&player, &b, 1000);
    assert(hd_player_next_packet(&player, 0, packet));
    assert(packet[0] == 0 && packet[1] == 0x70 && packet[17] == 0x70);
    assert(unpack(packet + 2).low_amp == 100 && unpack(packet + 7).low_amp == 200);
    assert(unpack(packet + 12).low_amp == 200 && unpack(packet + 18).low_amp == 100);
    assert(unpack(packet + 2).low_freq == 385 && unpack(packet + 2).high_freq == 481);

    /* A tap shorter than a packet stays one slot long, then stops are sent. */
    hd_player_push(&player, &c, 1000);
    hd_player_push(&player, &off, 1000);
    assert(hd_player_next_packet(&player, 0, packet) && packet[1] == 0x71);
    assert(unpack(packet + 2).low_amp == 300 && unpack(packet + 7).low_amp == 0);
    hd_player_packet_sent(&player);
    assert(!hd_player_idle(&player));
    int stops = 0;
    for (int i = 0; i < 20 && hd_player_next_packet(&player, 0, packet); i++) {
        assert(unpack(packet + 2).low_amp == 0);
        if (i >= 5) { hd_player_packet_sent(&player); stops++; } /* First writes fail. */
    }
    assert(stops == HD_RUMBLE_STOP_PACKETS - 1 && hd_player_idle(&player));

    /* A host that floods changes costs old steps, never latency. */
    for (uint16_t i = 1; i <= 50; i++) { hd_frame_t f = level(i); hd_player_push(&player, &f, 1000); }
    assert(player.count == HD_RUMBLE_QUEUE);
    assert(hd_player_next_packet(&player, 0, packet) && unpack(packet + 2).low_amp == 47);

    /* A host that vanishes does not leave the motors running. */
    assert(hd_player_next_packet(&player, 1000, packet) && unpack(packet + 12).low_amp == 50);
    assert(hd_player_next_packet(&player, 1001, packet) && unpack(packet + 2).low_amp == 0);
}

int main(void)
{
    test_pitch_matches_in_hertz();
    test_amplitudes();
    test_macos_low_band_is_deepened();
    test_high_band_trim();
    test_strength_and_limit();
    test_playback();
    puts("HD rumble tests passed");
    return 0;
}
