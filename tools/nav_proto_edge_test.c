/*
  nav_proto_edge_test.c — edge cases for the pure-C navigation decoder.

  Build from the repository root:
    gcc -O2 -std=c11 -Wall -Wextra -Werror -o /tmp/nav_proto_edge_test \
        tools/nav_proto_edge_test.c waveshare_hud_mockup/nav_proto.c \
        -Iwaveshare_hud_mockup -lm
    /tmp/nav_proto_edge_test
*/
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "nav_proto.h"
#include "nav_proto_vectors.h"

static int failures;

#define CHECK(condition, message)                                      \
    do {                                                               \
        if (!(condition)) {                                            \
            printf("FAIL: %s\n", (message));                           \
            failures++;                                                \
        }                                                              \
    } while (0)

static size_t add_tlv(uint8_t *buf, size_t n, uint8_t group, const void *value, uint8_t len)
{
    buf[n++] = group;
    buf[n++] = len;
    if (len) memcpy(buf + n, value, len);
    return n + len;
}

static size_t build(uint8_t *out, uint8_t type, uint32_t seq, const uint8_t *tlvs, size_t tlen)
{
    size_t n = 0;
    out[n++] = 1;
    out[n++] = type;
    out[n++] = (uint8_t)seq;
    out[n++] = (uint8_t)(seq >> 8);
    out[n++] = (uint8_t)(seq >> 16);
    out[n++] = (uint8_t)(seq >> 24);
    out[n++] = 0;
    out[n++] = 0;
    memcpy(out + n, tlvs, tlen);
    n += tlen;
    uint16_t crc = nav_proto_crc16(out, n);
    out[n++] = (uint8_t)crc;
    out[n++] = (uint8_t)(crc >> 8);
    return n;
}

static void put_u16(uint8_t *p, uint16_t value)
{
    p[0] = (uint8_t)value;
    p[1] = (uint8_t)(value >> 8);
}

/* G12 value for 1..8 lanes: count + (mask u16 LE, flags u8) per lane. */
static size_t add_g12(uint8_t *buf, size_t n, uint8_t count, const uint16_t *masks,
                      const uint8_t *flags)
{
    uint8_t value[1 + 3 * 8];
    value[0] = count;
    for (uint8_t i = 0; i < count && i < 8; i++) {
        put_u16(value + 1 + 3 * i, masks[i]);
        value[3 + 3 * i] = flags[i];
    }
    return add_tlv(buf, n, NAV_GROUP_G12_LANES_V2, value, (uint8_t)(1 + 3 * count));
}

static void put_g9(uint8_t *v, double lat, double lon, float speed, float bearing,
                   float accuracy, int64_t timestamp)
{
    memcpy(v, &lat, 8);
    memcpy(v + 8, &lon, 8);
    memcpy(v + 16, &speed, 4);
    memcpy(v + 20, &bearing, 4);
    memcpy(v + 24, &accuracy, 4);
    memcpy(v + 28, &timestamp, 8);
}

static uint8_t tlvs[512];
static uint8_t msg[512];
static nav_state_t state;

static size_t state_with(uint8_t *out, uint32_t seq, size_t tlen)
{
    return build(out, 1, seq, tlvs, tlen);
}

int main(void)
{
    /* type=1 without the mandatory G0 is rejected and does not commit groups. */
    {
        nav_proto_init(&state);
        size_t t = 0;
        uint8_t g5 = 60;
        t = add_tlv(tlvs, t, NAV_GROUP_G5_SPEED_LIMIT, &g5, 1);
        size_t n = state_with(msg, 1, t);
        CHECK(!nav_proto_on_write(&state, msg, n, 1000), "no G0: message rejected");
        CHECK(state.bad_snapshots == 1, "no G0: counter");
        CHECK(!state.snapshot.speed_limit.present, "no G0: groups not committed");
    }

    /* G0 with an unknown mode is treated as absent, so the snapshot is rejected. */
    {
        nav_proto_init(&state);
        size_t t = 0;
        uint8_t g0 = 3, g5 = 60;
        t = add_tlv(tlvs, t, NAV_GROUP_G0_SESSION, &g0, 1);
        t = add_tlv(tlvs, t, NAV_GROUP_G5_SPEED_LIMIT, &g5, 1);
        size_t n = state_with(msg, 2, t);
        CHECK(!nav_proto_on_write(&state, msg, n, 1000), "bad mode: rejected");
        CHECK(state.bad_values >= 1 && state.bad_snapshots == 1, "bad mode: counters");
    }

    /* G9 is forbidden in type=1: ignore it, apply the other groups. */
    {
        nav_proto_init(&state);
        size_t t = 0;
        uint8_t g0 = 1, g5 = 60, g9[36];
        put_g9(g9, 55.0, 37.0, 10.0f, 90.0f, 5.0f, 0);
        t = add_tlv(tlvs, t, NAV_GROUP_G0_SESSION, &g0, 1);
        t = add_tlv(tlvs, t, NAV_GROUP_G5_SPEED_LIMIT, &g5, 1);
        t = add_tlv(tlvs, t, NAV_GROUP_G9_POSITION, g9, 36);
        size_t n = state_with(msg, 3, t);
        CHECK(nav_proto_on_write(&state, msg, n, 1000), "G9 in type1: message applied");
        CHECK(state.snapshot.speed_limit.present, "G9 in type1: other groups applied");
        CHECK(!state.position.valid, "G9 in type1: position not applied");
        CHECK(state.bad_values == 1, "G9 in type1: counter");
    }

    /* type=2: exactly one G9 and no other groups. */
    {
        nav_proto_init(&state);
        size_t t = 0, n;
        uint8_t g9[36], g5 = 60;
        put_g9(g9, 55.75, 37.62, 12.5f, 45.0f, 3.5f, 0);
        t = add_tlv(tlvs, t, NAV_GROUP_G9_POSITION, g9, 36);
        t = add_tlv(tlvs, t, NAV_GROUP_G5_SPEED_LIMIT, &g5, 1);
        n = build(msg, 2, 10, tlvs, t);
        CHECK(!nav_proto_on_write(&state, msg, n, 1000), "position+extra: rejected");
        CHECK(state.positions_ok == 0 && state.bad_values >= 1, "position+extra: counters");

        nav_proto_init(&state);
        t = 0;
        t = add_tlv(tlvs, t, NAV_GROUP_G9_POSITION, g9, 36);
        n = build(msg, 2, 11, tlvs, t);
        CHECK(nav_proto_on_write(&state, msg, n, 1000), "position only: accepted");
        CHECK(state.positions_ok == 1 && state.position.valid, "position only: applied");
    }

    /* Duplicate G9 in type=2 is rejected. */
    {
        nav_proto_init(&state);
        size_t t = 0;
        uint8_t g9[36];
        put_g9(g9, 55.75, 37.62, 12.5f, 45.0f, 3.5f, 0);
        t = add_tlv(tlvs, t, NAV_GROUP_G9_POSITION, g9, 36);
        t = add_tlv(tlvs, t, NAV_GROUP_G9_POSITION, g9, 36);
        size_t n = build(msg, 2, 12, tlvs, t);
        CHECK(!nav_proto_on_write(&state, msg, n, 1000), "duplicate G9: rejected");
        CHECK(state.positions_ok == 0 && state.bad_values >= 1, "duplicate G9: counters");
    }

    /* Position validation: accuracy > 100 and lat out of range reject the stream. */
    {
        nav_proto_init(&state);
        size_t t = 0;
        uint8_t g9[36];
        put_g9(g9, 55.75, 37.62, 12.5f, 45.0f, 101.0f, 0);
        t = add_tlv(tlvs, t, NAV_GROUP_G9_POSITION, g9, 36);
        size_t n = build(msg, 2, 13, tlvs, t);
        CHECK(!nav_proto_on_write(&state, msg, n, 1000), "accuracy 101: rejected");
        CHECK(!state.position.valid, "accuracy 101: no position");

        nav_proto_init(&state);
        t = 0;
        put_g9(g9, 91.0, 37.62, 12.5f, 45.0f, 3.5f, 0);
        t = add_tlv(tlvs, t, NAV_GROUP_G9_POSITION, g9, 36);
        n = build(msg, 2, 14, tlvs, t);
        CHECK(!nav_proto_on_write(&state, msg, n, 1000), "lat 91: rejected");
    }

    /* NaN accuracy is valid; NaN speed/bearing are accepted. */
    {
        nav_proto_init(&state);
        size_t t = 0;
        uint8_t g9[36];
        put_g9(g9, 55.75, 37.62, NAN, NAN, NAN, 0);
        t = add_tlv(tlvs, t, NAV_GROUP_G9_POSITION, g9, 36);
        size_t n = build(msg, 2, 15, tlvs, t);
        CHECK(nav_proto_on_write(&state, msg, n, 1000), "NaN position: accepted");
        CHECK(state.position.valid && isnan(state.position.accuracy), "NaN position: applied");
    }

    /* G5 outside 5..200 means "no group", but the snapshot is still valid. */
    {
        nav_proto_init(&state);
        size_t t = 0;
        uint8_t g0 = 1, g5 = 4;
        t = add_tlv(tlvs, t, NAV_GROUP_G0_SESSION, &g0, 1);
        t = add_tlv(tlvs, t, NAV_GROUP_G5_SPEED_LIMIT, &g5, 1);
        size_t n = state_with(msg, 20, t);
        CHECK(nav_proto_on_write(&state, msg, n, 1000), "G5=4: snapshot accepted");
        CHECK(!state.snapshot.speed_limit.present, "G5=4: group absent");

        nav_proto_init(&state);
        t = 0; g5 = 201;
        t = add_tlv(tlvs, t, NAV_GROUP_G0_SESSION, &g0, 1);
        t = add_tlv(tlvs, t, NAV_GROUP_G5_SPEED_LIMIT, &g5, 1);
        n = state_with(msg, 21, t);
        CHECK(nav_proto_on_write(&state, msg, n, 1000), "G5=201: snapshot accepted");
        CHECK(!state.snapshot.speed_limit.present, "G5=201: group absent");
    }

    /* G6 0 / >5000 means "no camera". */
    {
        nav_proto_init(&state);
        size_t t = 0;
        uint8_t g0 = 1, g6[2];
        put_u16(g6, 0);
        t = add_tlv(tlvs, t, NAV_GROUP_G0_SESSION, &g0, 1);
        t = add_tlv(tlvs, t, NAV_GROUP_G6_CAMERA, g6, 2);
        size_t n = state_with(msg, 22, t);
        CHECK(nav_proto_on_write(&state, msg, n, 1000), "G6=0: snapshot accepted");
        CHECK(!state.snapshot.camera.present, "G6=0: group absent");

        nav_proto_init(&state);
        t = 0; put_u16(g6, 5001);
        t = add_tlv(tlvs, t, NAV_GROUP_G0_SESSION, &g0, 1);
        t = add_tlv(tlvs, t, NAV_GROUP_G6_CAMERA, g6, 2);
        n = state_with(msg, 23, t);
        CHECK(nav_proto_on_write(&state, msg, n, 1000), "G6=5001: snapshot accepted");
        CHECK(!state.snapshot.camera.present, "G6=5001: group absent");
    }

    /* G7 unknown kind means "no group". */
    {
        nav_proto_init(&state);
        size_t t = 0;
        uint8_t g0 = 1, g7[3] = { 6, 0, 0 };
        t = add_tlv(tlvs, t, NAV_GROUP_G0_SESSION, &g0, 1);
        t = add_tlv(tlvs, t, NAV_GROUP_G7_ROAD_EVENT, g7, 3);
        size_t n = state_with(msg, 24, t);
        CHECK(nav_proto_on_write(&state, msg, n, 1000), "G7 kind 6: snapshot accepted");
        CHECK(!state.snapshot.road_event.present, "G7 kind 6: group absent");
    }

    /* G8 with both zero means "no remaining". */
    {
        nav_proto_init(&state);
        size_t t = 0;
        uint8_t g0 = 1, g8[8] = { 0 };
        t = add_tlv(tlvs, t, NAV_GROUP_G0_SESSION, &g0, 1);
        t = add_tlv(tlvs, t, NAV_GROUP_G8_REMAINING, g8, 8);
        size_t n = state_with(msg, 25, t);
        CHECK(nav_proto_on_write(&state, msg, n, 1000), "G8 zero: snapshot accepted");
        CHECK(!state.snapshot.remaining.present, "G8 zero: group absent");
    }

    /* G2: reserved bits and a broken length drop the group; direction 0 and
       6..15 keep the lane with mask 0 (spec 5.3, 6.5). */
    {
        nav_proto_init(&state);
        size_t t = 0;
        uint8_t g0 = 1, g2[2] = { 1, 0x11 };     /* reserved bit 0x10 */
        t = add_tlv(tlvs, t, NAV_GROUP_G0_SESSION, &g0, 1);
        t = add_tlv(tlvs, t, NAV_GROUP_G2_LANES, g2, 2);
        size_t n = state_with(msg, 26, t);
        CHECK(nav_proto_on_write(&state, msg, n, 1000), "G2 reserved: snapshot accepted");
        CHECK(!state.snapshot.lanes.present, "G2 reserved: group absent");

        nav_proto_init(&state);
        t = 0; g2[1] = 0x06;                      /* direction 6 */
        t = add_tlv(tlvs, t, NAV_GROUP_G0_SESSION, &g0, 1);
        t = add_tlv(tlvs, t, NAV_GROUP_G2_LANES, g2, 2);
        n = state_with(msg, 27, t);
        CHECK(nav_proto_on_write(&state, msg, n, 1000), "G2 dir 6: snapshot accepted");
        CHECK(state.snapshot.lanes.present && state.snapshot.lanes.count == 1,
              "G2 dir 6: lane kept");
        CHECK(state.snapshot.lanes_display.present && state.snapshot.lanes_display.mask[0] == 0,
              "G2 dir 6: mask 0");

        nav_proto_init(&state);
        t = 0;
        uint8_t g2bad[3] = { 3, 0x01, 0x02 };     /* count 3, only two lanes */
        t = add_tlv(tlvs, t, NAV_GROUP_G0_SESSION, &g0, 1);
        t = add_tlv(tlvs, t, NAV_GROUP_G2_LANES, g2bad, 3);
        n = state_with(msg, 28, t);
        CHECK(nav_proto_on_write(&state, msg, n, 1000), "G2 mismatch: snapshot accepted");
        CHECK(!state.snapshot.lanes.present, "G2 mismatch: group absent");
    }

    /* G2: directions 0 and 6..15 give mask 0 and do not shift the neighbours. */
    {
        static const uint8_t directions[6] = { 0, 6, 9, 15, 1, 3 };
        uint8_t g0 = 1, g2[1 + sizeof directions];
        g2[0] = (uint8_t)sizeof directions;
        memcpy(g2 + 1, directions, sizeof directions);

        nav_proto_init(&state);
        size_t t = 0;
        t = add_tlv(tlvs, t, NAV_GROUP_G0_SESSION, &g0, 1);
        t = add_tlv(tlvs, t, NAV_GROUP_G2_LANES, g2, (uint8_t)sizeof g2);
        size_t n = state_with(msg, 29, t);
        CHECK(nav_proto_on_write(&state, msg, n, 1000), "G2 unknown dirs: snapshot accepted");
        CHECK(state.snapshot.lanes.present && state.snapshot.lanes.count == 6,
              "G2 unknown dirs: all six lanes kept");
        CHECK(state.snapshot.lanes_display.present && state.snapshot.lanes_display.count == 6,
              "G2 unknown dirs: display keeps six cells");
        CHECK(state.snapshot.lanes_display.mask[0] == 0 && state.snapshot.lanes_display.mask[1] == 0 &&
              state.snapshot.lanes_display.mask[2] == 0 && state.snapshot.lanes_display.mask[3] == 0,
              "G2 dirs 0/6/9/15: mask 0");
        CHECK(state.snapshot.lanes_display.mask[4] == NAV_LANE_MANEUVER_MASK_STRAIGHT &&
              state.snapshot.lanes_display.mask[5] == NAV_LANE_MANEUVER_MASK_RIGHT90,
              "G2 dirs 1/3: bit 0 and bit 6, no shift");
        CHECK(!state.snapshot.lanes_display.recommended[0] &&
              state.snapshot.lanes_display.kind[0] == NAV_LANE_KIND_REGULAR,
              "G2 fallback: not recommended, kind regular");
    }

    /* Text: invalid UTF-8 drops the group; 65 bytes trim to a code-point boundary. */
    {
        nav_proto_init(&state);
        size_t t = 0;
        uint8_t g0 = 1, bad = 0xD0;
        t = add_tlv(tlvs, t, NAV_GROUP_G0_SESSION, &g0, 1);
        t = add_tlv(tlvs, t, NAV_GROUP_G3_NEXT_STREET, &bad, 1);
        size_t n = state_with(msg, 30, t);
        CHECK(nav_proto_on_write(&state, msg, n, 1000), "bad UTF-8: snapshot accepted");
        CHECK(!state.snapshot.next_street.present, "bad UTF-8: group absent");

        uint8_t text65[65];
        for (int i = 0; i < 32; i++) { text65[2 * i] = 0xD1; text65[2 * i + 1] = 0x8F; } /* 32 x 'я' */
        text65[64] = 0xD1;                                                               /* incomplete */
        nav_proto_init(&state);
        t = 0;
        t = add_tlv(tlvs, t, NAV_GROUP_G0_SESSION, &g0, 1);
        t = add_tlv(tlvs, t, NAV_GROUP_G3_NEXT_STREET, text65, 65);
        n = state_with(msg, 31, t);
        CHECK(nav_proto_on_write(&state, msg, n, 1000), "text 65: snapshot accepted");
        CHECK(state.snapshot.next_street.present, "text 65: group present");
        CHECK(state.snapshot.next_street.length == 64, "text 65: trimmed to 64 bytes");
        CHECK(memcmp(state.snapshot.next_street.text, text65, 64) == 0, "text 65: code-point boundary");
    }

    /* G11: 1..99 accepted; 0/100 absent; wrong length drops only G11. */
    {
        uint8_t g0 = 1, g1[5] = { NAV_MANEUVER_KIND_ROUNDABOUT, 0x5E, 0x01, 0, 0 };
        uint8_t g11 = 2;

        nav_proto_init(&state);
        size_t t = 0;
        t = add_tlv(tlvs, t, NAV_GROUP_G0_SESSION, &g0, 1);
        t = add_tlv(tlvs, t, NAV_GROUP_G1_MANEUVER, g1, 5);
        t = add_tlv(tlvs, t, NAV_GROUP_G11_ROUNDABOUT_EXIT, &g11, 1);
        size_t n = state_with(msg, 32, t);
        CHECK(nav_proto_on_write(&state, msg, n, 1000), "G11=2: snapshot accepted");
        CHECK(state.snapshot.roundabout_exit.present &&
              state.snapshot.roundabout_exit.exit_no == 2, "G11=2: stored");

        nav_proto_init(&state);
        t = 0; g11 = 0;
        t = add_tlv(tlvs, t, NAV_GROUP_G0_SESSION, &g0, 1);
        t = add_tlv(tlvs, t, NAV_GROUP_G1_MANEUVER, g1, 5);
        t = add_tlv(tlvs, t, NAV_GROUP_G11_ROUNDABOUT_EXIT, &g11, 1);
        n = state_with(msg, 33, t);
        CHECK(nav_proto_on_write(&state, msg, n, 1000), "G11=0: snapshot accepted");
        CHECK(!state.snapshot.roundabout_exit.present, "G11=0: group absent");

        nav_proto_init(&state);
        t = 0; g11 = 100;
        t = add_tlv(tlvs, t, NAV_GROUP_G0_SESSION, &g0, 1);
        t = add_tlv(tlvs, t, NAV_GROUP_G1_MANEUVER, g1, 5);
        t = add_tlv(tlvs, t, NAV_GROUP_G11_ROUNDABOUT_EXIT, &g11, 1);
        n = state_with(msg, 34, t);
        CHECK(nav_proto_on_write(&state, msg, n, 1000), "G11=100: snapshot accepted");
        CHECK(!state.snapshot.roundabout_exit.present, "G11=100: group absent");

        nav_proto_init(&state);
        t = 0;
        uint8_t bad[2] = { 2, 0 };
        t = add_tlv(tlvs, t, NAV_GROUP_G0_SESSION, &g0, 1);
        t = add_tlv(tlvs, t, NAV_GROUP_G1_MANEUVER, g1, 5);
        t = add_tlv(tlvs, t, NAV_GROUP_G11_ROUNDABOUT_EXIT, bad, 2);
        n = state_with(msg, 35, t);
        CHECK(nav_proto_on_write(&state, msg, n, 1000), "G11 len 2: snapshot accepted");
        CHECK(!state.snapshot.roundabout_exit.present, "G11 len 2: group absent");
        CHECK(state.bad_lengths == 1, "G11 len 2: bad length counted");
    }

    /* G12: mask 0 keeps the cell, kind 5..15 travels as is and is drawn regular. */
    {
        static const uint16_t masks[3] = { NAV_LANE_MANEUVER_MASK_STRAIGHT, 0,
                                           NAV_LANE_MANEUVER_MASK_LEFT90 };
        static const uint8_t flags[3] = { NAV_LANE_V2_FLAGS_RECOMMENDED, 5, 0 };
        uint8_t g0 = 1;

        nav_proto_init(&state);
        size_t t = 0;
        t = add_tlv(tlvs, t, NAV_GROUP_G0_SESSION, &g0, 1);
        t = add_g12(tlvs, t, 3, masks, flags);
        size_t n = state_with(msg, 36, t);
        CHECK(nav_proto_on_write(&state, msg, n, 1000), "G12 mask 0: snapshot accepted");
        CHECK(state.snapshot.lanes_v2.present && state.snapshot.lanes_v2.count == 3,
              "G12 mask 0: three cells");
        CHECK(state.snapshot.lanes_display.mask[1] == 0, "G12 mask 0: middle cell has no arrow");
        CHECK(state.snapshot.lanes_display.mask[2] == NAV_LANE_MANEUVER_MASK_LEFT90,
              "G12 mask 0: right neighbour not shifted");
        CHECK(state.snapshot.lanes_display.kind[1] == 5, "G12 kind 5: kept as received");
        CHECK(state.snapshot.lanes_display.recommended[0] &&
              !state.snapshot.lanes_display.recommended[1], "G12: recommended flag per cell");
        CHECK(!state.snapshot.lanes.present, "G12: G2 slot empty");
        CHECK(state.groups_rx[NAV_GROUP_G12_LANES_V2] == 1, "G12: counted in group counters");
    }

    /* G2 and G12 in one snapshot: TLV order is arbitrary, G12 wins. */
    {
        static const uint8_t g2[4] = { 3, 0x81, 0x01, 0x02 };
        static const uint16_t masks[1] = { NAV_LANE_MANEUVER_MASK_RIGHT90 };
        static const uint8_t flags[1] = { NAV_LANE_V2_FLAGS_RECOMMENDED };
        uint8_t g0 = 1;

        for (int g2_first = 0; g2_first < 2; g2_first++) {
            nav_proto_init(&state);
            size_t t = 0;
            t = add_tlv(tlvs, t, NAV_GROUP_G0_SESSION, &g0, 1);
            if (g2_first) {
                t = add_tlv(tlvs, t, NAV_GROUP_G2_LANES, g2, (uint8_t)sizeof g2);
                t = add_g12(tlvs, t, 1, masks, flags);
            } else {
                t = add_g12(tlvs, t, 1, masks, flags);
                t = add_tlv(tlvs, t, NAV_GROUP_G2_LANES, g2, (uint8_t)sizeof g2);
            }
            size_t n = state_with(msg, (uint32_t)(37 + g2_first), t);
            CHECK(nav_proto_on_write(&state, msg, n, 1000), "G2+G12: snapshot accepted");
            CHECK(state.snapshot.lanes.present && state.snapshot.lanes_v2.present,
                  "G2+G12: both slots parsed");
            CHECK(state.snapshot.lanes_display.count == 1 &&
                  state.snapshot.lanes_display.mask[0] == NAV_LANE_MANEUVER_MASK_RIGHT90,
                  "G2+G12: G12 wins in either TLV order");
        }
    }

    /* Duplicate G12 inside one snapshot: the last occurrence wins, so a broken
       duplicate must clear the valid one and fall back to G2 (spec 4, 5.12). */
    {
        static const uint8_t g2[4] = { 3, 0x83, 0x01, 0x02 };
        static const uint8_t good[7] = { 2, 0x01, 0x00, 0x80, 0x04, 0x00, 0x00 };
        static const uint8_t bad[3] = { 2, 0x01, 0x00 };                  /* len 3 != 1+3*2 */
        uint8_t g0 = 1;

        nav_proto_init(&state);
        size_t t = 0;
        t = add_tlv(tlvs, t, NAV_GROUP_G0_SESSION, &g0, 1);
        t = add_tlv(tlvs, t, NAV_GROUP_G12_LANES_V2, good, (uint8_t)sizeof good);
        t = add_tlv(tlvs, t, NAV_GROUP_G2_LANES, g2, (uint8_t)sizeof g2);
        size_t n = state_with(msg, 60, t);
        CHECK(nav_proto_on_write(&state, msg, n, 1000), "dup G12: snapshot accepted");
        CHECK(state.snapshot.lanes_v2.present && state.snapshot.lanes_display.mask[0] == 1,
              "dup G12: valid group used");

        nav_proto_init(&state);
        t = 0;
        t = add_tlv(tlvs, t, NAV_GROUP_G0_SESSION, &g0, 1);
        t = add_tlv(tlvs, t, NAV_GROUP_G12_LANES_V2, good, (uint8_t)sizeof good);
        t = add_tlv(tlvs, t, NAV_GROUP_G12_LANES_V2, bad, (uint8_t)sizeof bad);
        t = add_tlv(tlvs, t, NAV_GROUP_G2_LANES, g2, (uint8_t)sizeof g2);
        n = state_with(msg, 61, t);
        CHECK(nav_proto_on_write(&state, msg, n, 1000), "dup G12 broken: snapshot accepted");
        CHECK(!state.snapshot.lanes_v2.present, "dup G12 broken: earlier G12 cleared");
        CHECK(state.snapshot.lanes_display.count == 3 &&
              state.snapshot.lanes_display.mask[0] == NAV_LANE_MANEUVER_MASK_RIGHT90,
              "dup G12 broken: falls back to G2");
    }

    /* Malformed G12 is absent; G2 from the same snapshot is used instead. */
    {
        static const uint8_t g2[4] = { 3, 0x83, 0x01, 0x02 };
        static const uint8_t g12_bad_len[3] = { 2, 0x01, 0x00 };          /* len 3 != 1+3*2 */
        static const uint8_t g12_mask_bits[4] = { 1, 0x01, 0x20, 0x00 };  /* mask bit 13 */
        static const uint8_t g12_flag_bits[4] = { 1, 0x01, 0x00, 0x10 };  /* flags bit 4 */
        static const uint8_t g12_count9[1 + 3 * 9] = { 9 };               /* count 9, zero lanes */
        const struct {
            const uint8_t *value;
            uint8_t len;
            const char *label;
        } bad[] = {
            { g12_bad_len, (uint8_t)sizeof g12_bad_len, "G12 len != 1+3*count: group absent" },
            { g12_mask_bits, (uint8_t)sizeof g12_mask_bits, "G12 mask bit 13: group absent" },
            { g12_flag_bits, (uint8_t)sizeof g12_flag_bits, "G12 flags bit 4: group absent" },
            { g12_count9, (uint8_t)sizeof g12_count9, "G12 count 9: group absent" },
        };
        uint8_t g0 = 1;

        for (size_t k = 0; k < sizeof bad / sizeof bad[0]; k++) {
            nav_proto_init(&state);
            size_t t = 0;
            t = add_tlv(tlvs, t, NAV_GROUP_G0_SESSION, &g0, 1);
            t = add_tlv(tlvs, t, NAV_GROUP_G12_LANES_V2, bad[k].value, bad[k].len);
            t = add_tlv(tlvs, t, NAV_GROUP_G2_LANES, g2, (uint8_t)sizeof g2);
            size_t n = state_with(msg, (uint32_t)(40 + k), t);
            CHECK(nav_proto_on_write(&state, msg, n, 1000), "bad G12: snapshot accepted");
            CHECK(!state.snapshot.lanes_v2.present, bad[k].label);
            CHECK(state.snapshot.lanes.present, "bad G12: G2 slot present");
            CHECK(state.snapshot.lanes_display.count == 3 &&
                  state.snapshot.lanes_display.mask[0] == NAV_LANE_MANEUVER_MASK_RIGHT90,
                  "bad G12: display uses G2");
        }
    }

    /* Fragment gap resets the partial buffer; a complete sequence still assembles. */
    {
        nav_proto_init(&state);
        CHECK(!nav_proto_on_write(&state, nav_fragments[0].data, nav_fragments[0].len, 1000),
              "gap: first chunk incomplete");
        CHECK(!nav_proto_on_write(&state, nav_fragments[2].data, nav_fragments[2].len, 1050),
              "gap: skipped chunk rejected");
        CHECK(state.fragment_resets == 1 && state.snapshots_ok == 0, "gap: counter and no snapshot");

        nav_proto_init(&state);
        bool accepted = false;
        for (unsigned i = 0; i < NAV_FRAGMENT_COUNT; i++)
            accepted = nav_proto_on_write(&state, nav_fragments[i].data, nav_fragments[i].len,
                                          1000u + i * 50u);
        CHECK(accepted && state.snapshots_ok == 1, "gap: complete sequence still assembles");
    }

    if (failures == 0) {
        printf("PASS: nav_proto edge-case host test\n");
        return 0;
    }
    printf("FAIL: %d check(s)\n", failures);
    return 1;
}
