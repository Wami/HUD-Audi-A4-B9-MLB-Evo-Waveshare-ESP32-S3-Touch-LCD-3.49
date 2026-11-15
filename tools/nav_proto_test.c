/*
  nav_proto_test.c — host test for the pure-C navigation decoder.

  Build from the repository root:
    gcc -O2 -std=c11 -Wall -Wextra -o /tmp/nav_proto_test \
        tools/nav_proto_test.c waveshare_hud_mockup/nav_proto.c \
        -Iwaveshare_hud_mockup -lm
    /tmp/nav_proto_test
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

static const nav_golden_vector *find_vector(const nav_golden_vector *list, size_t count,
                                            const char *id)
{
    for (size_t i = 0; i < count; i++)
        if (strcmp(list[i].id, id) == 0) return &list[i];
    return NULL;
}

static const nav_golden_vector *golden(const char *id)
{
    return find_vector(nav_golden, NAV_GOLDEN_COUNT, id);
}

static const nav_golden_vector *negative(const char *id)
{
    return find_vector(nav_negative, NAV_NEGATIVE_COUNT, id);
}

static bool feed(nav_state_t *state, const nav_golden_vector *vector, uint32_t now_ms)
{
    return nav_proto_on_write(state, vector->data, vector->len, now_ms);
}

int main(void)
{
    CHECK(nav_proto_crc16((const uint8_t *)"123456789", 9) == 0x29B1,
          "CRC-16/CCITT-FALSE check vector");

    /* idle */
    {
        nav_state_t state;
        nav_proto_init(&state);
        CHECK(feed(&state, golden("idle"), 1000), "idle: accepted");
        CHECK(state.snapshot.session.present && state.snapshot.session.mode == NAV_MODE_IDLE,
              "idle: session mode");
        CHECK(!state.snapshot.maneuver.present, "idle: no maneuver");
        CHECK(state.snapshot.meta.present, "idle: meta present");
        CHECK(state.snapshot.meta.source == NAV_G10_SOURCE_NOTIFICATION, "idle: source notification");
    }

    /* route_right_300m */
    {
        nav_state_t state;
        nav_proto_init(&state);
        CHECK(feed(&state, golden("route_right_300m"), 1000), "route: accepted");
        CHECK(state.snapshot.session.mode == NAV_MODE_ROUTE, "route: session mode");
        CHECK(state.snapshot.maneuver.present && state.snapshot.maneuver.kind == NAV_MANEUVER_KIND_RIGHT &&
              state.snapshot.maneuver.distance_m == 300, "route: maneuver");
        CHECK(state.snapshot.lanes.present && state.snapshot.lanes.count == 3,
              "route: lane count");
        CHECK(state.snapshot.lanes.lanes[0] == 0x83 && state.snapshot.lanes.lanes[1] == 0x01 &&
              state.snapshot.lanes.lanes[2] == 0x02, "route: lane directions and recommendation");
        CHECK(!state.snapshot.lanes_v2.present, "route: no G12 in the snapshot");
        CHECK(state.snapshot.lanes_display.present && state.snapshot.lanes_display.count == 3,
              "route: display panel built from G2");
        CHECK(state.snapshot.lanes_display.mask[0] == NAV_LANE_MANEUVER_MASK_RIGHT90 &&
              state.snapshot.lanes_display.recommended[0],
              "route: G2 direction 3 -> bit 6 + recommended");
        CHECK(state.snapshot.lanes_display.mask[1] == NAV_LANE_MANEUVER_MASK_STRAIGHT &&
              state.snapshot.lanes_display.mask[2] == NAV_LANE_MANEUVER_MASK_LEFT90,
              "route: G2 directions 1/2 -> bit 0/bit 2");
        CHECK(state.snapshot.lanes_display.kind[0] == NAV_LANE_KIND_REGULAR,
              "route: G2 lanes have no lane kind");
        CHECK(strcmp(state.snapshot.next_street.text, "Тверская") == 0, "route: next street UTF-8");
        CHECK(state.snapshot.next_street.length == 16, "route: next street byte length");
        CHECK(strcmp(state.snapshot.current_street.text, "Ленина") == 0, "route: current street UTF-8");
        CHECK(state.snapshot.speed_limit.present && state.snapshot.speed_limit.kph == 60,
              "route: speed limit");
        CHECK(state.snapshot.remaining.present && state.snapshot.remaining.distance_m == 12500 &&
              state.snapshot.remaining.time_s == 3690, "route: remaining");
        CHECK(state.snapshot.meta.present && state.snapshot.meta.source == NAV_G10_SOURCE_SCREEN &&
              state.snapshot.meta.flags == 1, "route: meta screen + reader");
        CHECK(state.state_sequence == 101, "route: sequence");
        CHECK(state.groups_rx[NAV_GROUP_G0_SESSION] == 1 &&
              state.groups_rx[NAV_GROUP_G1_MANEUVER] == 1 &&
              state.groups_rx[NAV_GROUP_G2_LANES] == 1 &&
              state.groups_rx[NAV_GROUP_G3_NEXT_STREET] == 1 &&
              state.groups_rx[NAV_GROUP_G4_CURRENT_STREET] == 1 &&
              state.groups_rx[NAV_GROUP_G5_SPEED_LIMIT] == 1 &&
              state.groups_rx[NAV_GROUP_G8_REMAINING] == 1 &&
              state.groups_rx[NAV_GROUP_G10_META] == 1,
              "route: per-group counters");
        CHECK(state.groups_rx[NAV_GROUP_G6_CAMERA] == 0 &&
              state.groups_rx[NAV_GROUP_G7_ROAD_EVENT] == 0,
              "route: absent groups not counted");
        feed(&state, golden("route_right_300m"), 1000);
        CHECK(state.groups_rx[NAV_GROUP_G1_MANEUVER] == 2, "route: counters accumulate");
    }

    /* camera_1000m */
    {
        nav_state_t state;
        nav_proto_init(&state);
        CHECK(feed(&state, golden("camera_1000m"), 1000), "camera: accepted");
        CHECK(!state.snapshot.maneuver.present, "camera: no maneuver");
        CHECK(state.snapshot.camera.present && state.snapshot.camera.distance_m == 1000,
              "camera: distance");
        CHECK(state.snapshot.road_event.present &&
              state.snapshot.road_event.kind == NAV_ROAD_EVENT_KIND_ACCIDENT &&
              state.snapshot.road_event.distance_m == 800, "camera: road event");
        CHECK(state.snapshot.remaining.present, "camera: remaining preserved");
    }

    /* free */
    {
        nav_state_t state;
        nav_proto_init(&state);
        CHECK(feed(&state, golden("free"), 1000), "free: accepted");
        CHECK(state.snapshot.session.mode == NAV_MODE_FREE, "free: session mode");
        CHECK(!state.snapshot.maneuver.present && !state.snapshot.remaining.present,
              "free: no maneuver and no remaining");
        CHECK(strcmp(state.snapshot.current_street.text, "Ленина") == 0, "free: current street");
        CHECK(state.snapshot.speed_limit.kph == 60, "free: speed limit");
    }

    /* far_maneuver_70000m: no meta group */
    {
        nav_state_t state;
        nav_proto_init(&state);
        CHECK(feed(&state, golden("far_maneuver_70000m"), 1000), "far: accepted");
        CHECK(state.snapshot.maneuver.present && state.snapshot.maneuver.distance_m == 70000,
              "far: distance above 65535");
        CHECK(strcmp(state.snapshot.next_street.text, "М-7") == 0, "far: next street");
        CHECK(state.snapshot.speed_limit.kph == 90, "far: speed limit");
        CHECK(!state.snapshot.meta.present, "far: meta absent");
    }

    /* rerouting */
    {
        nav_state_t state;
        nav_proto_init(&state);
        CHECK(feed(&state, golden("rerouting"), 1000), "rerouting: accepted");
        CHECK(state.snapshot.maneuver.present &&
              state.snapshot.maneuver.kind == NAV_MANEUVER_KIND_REROUTING &&
              state.snapshot.maneuver.distance_m == 0, "rerouting: kind and distance");
        CHECK(!state.snapshot.lanes.present && !state.snapshot.lanes_display.present &&
              !state.snapshot.camera.present,
              "rerouting: no lanes or camera");
        CHECK(state.snapshot.remaining.present, "rerouting: remaining preserved");
        CHECK(!state.snapshot.meta.present, "rerouting: meta absent");
    }

    /* roundabout: kind 12 is accepted and mapped, not dropped as unknown */
    {
        nav_state_t state;
        nav_proto_init(&state);
        CHECK(feed(&state, golden("roundabout"), 1000), "roundabout: accepted");
        CHECK(state.snapshot.maneuver.present &&
              state.snapshot.maneuver.kind == NAV_MANEUVER_KIND_ROUNDABOUT &&
              state.snapshot.maneuver.distance_m == 350, "roundabout: kind and distance");
        CHECK(state.snapshot.remaining.present && state.snapshot.remaining.distance_m == 4000 &&
              state.snapshot.remaining.time_s == 240, "roundabout: remaining");
        CHECK(state.snapshot.meta.present &&
              state.snapshot.meta.source == NAV_G10_SOURCE_NOTIFICATION, "roundabout: meta");
        CHECK(state.groups_rx[NAV_GROUP_G1_MANEUVER] == 1, "roundabout: G1 counted");
        CHECK(!state.snapshot.roundabout_exit.present, "roundabout: no exit number");
    }

    /* roundabout_exit: G11 is stored only alongside the roundabout maneuver */
    {
        nav_state_t state;
        nav_proto_init(&state);
        CHECK(feed(&state, golden("roundabout_exit"), 1000), "roundabout_exit: accepted");
        CHECK(state.snapshot.maneuver.present &&
              state.snapshot.maneuver.kind == NAV_MANEUVER_KIND_ROUNDABOUT,
              "roundabout_exit: maneuver");
        CHECK(state.snapshot.roundabout_exit.present &&
              state.snapshot.roundabout_exit.exit_no == 2, "roundabout_exit: exit number");
        CHECK(state.groups_rx[NAV_GROUP_G11_ROUNDABOUT_EXIT] == 1,
              "roundabout_exit: G11 counted");
    }

    /* lanes_v2_compound: G12 carries a set of directions plus the recommended flag. */
    {
        nav_state_t state;
        nav_proto_init(&state);
        CHECK(feed(&state, golden("lanes_v2_compound"), 1000), "lanes_v2_compound: accepted");
        CHECK(!state.snapshot.lanes.present, "lanes_v2_compound: G2 slot empty");
        CHECK(state.snapshot.lanes_v2.present && state.snapshot.lanes_v2.count == 2,
              "lanes_v2_compound: two lanes");
        CHECK(state.snapshot.lanes_v2.mask[0] ==
              (NAV_LANE_MANEUVER_MASK_STRAIGHT | NAV_LANE_MANEUVER_MASK_RIGHT90),
              "lanes_v2_compound: straight + right90 in one cell");
        CHECK(state.snapshot.lanes_v2.mask[1] == NAV_LANE_MANEUVER_MASK_STRAIGHT,
              "lanes_v2_compound: second lane straight");
        CHECK(state.snapshot.lanes_v2.recommended[0] && !state.snapshot.lanes_v2.recommended[1],
              "lanes_v2_compound: recommendation per lane");
        CHECK(state.snapshot.lanes_v2.kind[0] == NAV_LANE_KIND_REGULAR,
              "lanes_v2_compound: regular lane kind");
        CHECK(state.snapshot.lanes_display.count == 2 &&
              state.snapshot.lanes_display.mask[0] == state.snapshot.lanes_v2.mask[0] &&
              state.snapshot.lanes_display.recommended[0],
              "lanes_v2_compound: display panel mirrors G12");
        CHECK(state.groups_rx[NAV_GROUP_G12_LANES_V2] == 1,
              "lanes_v2_compound: G12 counted");
    }

    /* lanes_emphasis_v2: G17 dims the second arrow of a compound cell, so one
       cell carries a highlighted direction and a dimmed alternative. */
    {
        nav_state_t state;
        nav_proto_init(&state);
        CHECK(feed(&state, golden("lanes_emphasis_v2"), 1000), "lanes_emphasis_v2: accepted");
        CHECK(state.snapshot.lanes_v2.present && state.snapshot.lanes_v2.count == 2,
              "lanes_emphasis_v2: two lanes");
        CHECK(state.snapshot.lanes_v2.dim_mask[0] == NAV_LANE_MANEUVER_MASK_RIGHT45,
              "lanes_emphasis_v2: the right arrow of the first cell is dimmed");
        CHECK(state.snapshot.lanes_v2.dim_mask[1] == 0,
              "lanes_emphasis_v2: the second cell stays fully highlighted");
        CHECK(state.snapshot.lanes_display.dim_mask[0] == NAV_LANE_MANEUVER_MASK_RIGHT45,
              "lanes_emphasis_v2: display panel keeps the emphasis");
        CHECK(state.groups_rx[NAV_GROUP_G17_LANES_EMPHASIS] == 1,
              "lanes_emphasis_v2: G17 counted");
    }

    /* lanes_emphasis_not_subset: a dim_mask outside the G12 mask drops the whole
       group, so the panel falls back to the plain G12 drawing. */
    {
        nav_state_t state;
        nav_proto_init(&state);
        CHECK(feed(&state, negative("lanes_emphasis_not_subset"), 1000),
              "lanes_emphasis_not_subset: snapshot still accepted");
        CHECK(state.snapshot.lanes_v2.present && state.snapshot.lanes_v2.count == 2,
              "lanes_emphasis_not_subset: G12 still applies");
        CHECK(state.snapshot.lanes_v2.dim_mask[0] == 0 &&
              state.snapshot.lanes_v2.dim_mask[1] == 0,
              "lanes_emphasis_not_subset: G17 ignored when not a subset");
    }

    /* lanes_v2_special_bus: a bus lane also leads straight (kind is orthogonal). */
    {
        nav_state_t state;
        nav_proto_init(&state);
        CHECK(feed(&state, golden("lanes_v2_special_bus"), 1000), "lanes_v2_special_bus: accepted");
        CHECK(state.snapshot.lanes_v2.present && state.snapshot.lanes_v2.count == 3,
              "lanes_v2_special_bus: three lanes");
        CHECK(state.snapshot.lanes_v2.mask[0] == NAV_LANE_MANEUVER_MASK_LEFT90 &&
              state.snapshot.lanes_v2.recommended[0], "lanes_v2_special_bus: left lane recommended");
        CHECK(state.snapshot.lanes_v2.mask[1] == NAV_LANE_MANEUVER_MASK_STRAIGHT &&
              state.snapshot.lanes_v2.kind[1] == NAV_LANE_KIND_BUS,
              "lanes_v2_special_bus: bus lane going straight");
        CHECK(state.snapshot.lanes_v2.kind[2] == NAV_LANE_KIND_BUS &&
              !state.snapshot.lanes_v2.recommended[2],
              "lanes_v2_special_bus: third lane bus, not recommended");
    }

    /* lanes_v2_kind5: an unknown lane kind is accepted and drawn as a regular lane. */
    {
        nav_state_t state;
        nav_proto_init(&state);
        CHECK(feed(&state, golden("lanes_v2_kind5"), 1000), "lanes_v2_kind5: accepted");
        CHECK(state.snapshot.lanes_v2.present && state.snapshot.lanes_v2.count == 1,
              "lanes_v2_kind5: one lane");
        CHECK(state.snapshot.lanes_v2.kind[0] == 5, "lanes_v2_kind5: kind 5 kept as received");
        CHECK(state.snapshot.lanes_v2.mask[0] == NAV_LANE_MANEUVER_MASK_STRAIGHT,
              "lanes_v2_kind5: mask unaffected by the kind");
        CHECK(state.snapshot.lanes_display.present && state.snapshot.lanes_display.count == 1,
              "lanes_v2_kind5: lane drawn");
    }

    /* max_snapshot: the 196-byte budget vector decodes a full 8-lane G12. */
    {
        nav_state_t state;
        nav_proto_init(&state);
        const nav_golden_vector *vector = golden("max_snapshot");
        CHECK(vector != NULL && vector->len <= NAV_PROTO_MAX_MESSAGE_BYTES,
              "max_snapshot: at most 197 bytes");
        CHECK(feed(&state, vector, 1000), "max_snapshot: accepted");
        CHECK(state.snapshot.maneuver.present &&
              state.snapshot.maneuver.kind == NAV_MANEUVER_KIND_ROUNDABOUT &&
              state.snapshot.maneuver.distance_m == 250, "max_snapshot: maneuver");
        CHECK(state.snapshot.roundabout_exit.present && state.snapshot.roundabout_exit.exit_no == 2,
              "max_snapshot: roundabout exit number");
        CHECK(state.snapshot.lanes_v2.present && state.snapshot.lanes_v2.count == NAV_PROTO_LANE_COUNT,
              "max_snapshot: eight lanes");
        CHECK(state.snapshot.lanes_v2.mask[0] ==
              (NAV_LANE_MANEUVER_MASK_STRAIGHT | NAV_LANE_MANEUVER_MASK_RIGHT90) &&
              state.snapshot.lanes_v2.recommended[0], "max_snapshot: first lane compound + recommended");
        CHECK(state.snapshot.lanes_v2.kind[1] == NAV_LANE_KIND_BUS &&
              state.snapshot.lanes_v2.mask[1] == NAV_LANE_MANEUVER_MASK_STRAIGHT,
              "max_snapshot: second lane is a bus lane going straight");
        CHECK(state.snapshot.lanes_v2.kind[7] == NAV_LANE_KIND_REGULAR &&
              state.snapshot.lanes_v2.mask[7] == NAV_LANE_MANEUVER_MASK_STRAIGHT,
              "max_snapshot: last lane");
        CHECK(state.snapshot.next_street.length == 64 && state.snapshot.current_street.length == 64,
              "max_snapshot: 64-byte streets");
        CHECK(!state.snapshot.speed_limit.present && state.snapshot.remaining.present,
              "max_snapshot: limit dropped by the budget, remaining kept");
        CHECK(!state.snapshot.camera.present && !state.snapshot.road_event.present &&
              !state.snapshot.meta.present && !state.snapshot.lanes_next.present,
              "max_snapshot: budget-dropped groups absent");
        CHECK(state.snapshot.eta.present && state.snapshot.eta.minutes == 545,
              "max_snapshot: G16 survives the budget drops");

        /* G12 lives in the snapshot, so the common watchdog clears it at 15 s. */
        nav_proto_tick(&state, 3000);
        CHECK(!state.stale && state.snapshot.lanes_display.present,
              "max_snapshot: lanes kept before STALE");
        nav_proto_tick(&state, 4001);
        CHECK(state.stale && state.snapshot.lanes_v2.present && state.snapshot.lanes_display.present,
              "max_snapshot: lanes kept while STALE");
        nav_proto_tick(&state, 16001);
        CHECK(!state.snapshot.lanes_v2.present && !state.snapshot.lanes_display.present,
              "max_snapshot: lanes cleared after 15 s");
    }

    /* G15 + G16: the next lane set and the arrival time (spec 5.15 / 5.16) */
    {
        nav_state_t state;
        nav_proto_init(&state);
        const nav_golden_vector *vector = golden("lanes_next_v2");
        CHECK(vector != NULL && vector->len <= NAV_PROTO_MAX_MESSAGE_BYTES,
              "lanes_next_v2: vector present and within the budget");
        CHECK(feed(&state, vector, 1000), "lanes_next_v2: accepted");
        CHECK(state.snapshot.lanes_v2.present && state.snapshot.lanes_v2.count == 2,
              "lanes_next_v2: main set is G12");
        CHECK(state.snapshot.lanes_next.present && state.snapshot.lanes_next.count == 2,
              "lanes_next_v2: G15 stored");
        CHECK(state.snapshot.lanes_next.mask[0] == NAV_LANE_MANEUVER_MASK_LEFT90 &&
              state.snapshot.lanes_next.recommended[0],
              "lanes_next_v2: first next lane is a recommended left");
        CHECK(state.snapshot.lanes_next.mask[1] == NAV_LANE_MANEUVER_MASK_STRAIGHT,
              "lanes_next_v2: second next lane goes straight");
        /* The next set is stored but must not replace what is drawn. */
        CHECK(state.snapshot.lanes_display.count == state.snapshot.lanes_v2.count &&
              state.snapshot.lanes_display.mask[0] == state.snapshot.lanes_v2.mask[0],
              "lanes_next_v2: G15 does not change the drawn panel");
        CHECK(state.snapshot.eta.present && state.snapshot.eta.minutes == 545,
              "lanes_next_v2: ETA is 09:05 as minutes from local midnight");

        /* A snapshot without G15/G16 clears both, like every other group. */
        const nav_golden_vector *plain = golden("route_right_300m");
        CHECK(feed(&state, plain, 2000), "lanes_next_v2: following snapshot accepted");
        CHECK(!state.snapshot.lanes_next.present && !state.snapshot.eta.present,
              "lanes_next_v2: G15 and G16 cleared by the next snapshot");

        /* A malformed G15 is dropped alone: G0 and G16 of the same message apply. */
        nav_proto_init(&state);
        CHECK(feed(&state, negative("lanes_next_bad_length"), 3000),
              "lanes_next_bad_length: snapshot still accepted");
        CHECK(!state.snapshot.lanes_next.present && state.snapshot.session.mode == NAV_MODE_ROUTE &&
              state.snapshot.eta.minutes == 545,
              "lanes_next_bad_length: only G15 dropped");

        nav_proto_init(&state);
        CHECK(feed(&state, negative("lanes_next_reserved_bits"), 3100),
              "lanes_next_reserved_bits: snapshot still accepted");
        CHECK(!state.snapshot.lanes_next.present && state.snapshot.eta.minutes == 545,
              "lanes_next_reserved_bits: only G15 dropped");

        nav_proto_init(&state);
        CHECK(feed(&state, negative("eta_out_of_range"), 3200),
              "eta_out_of_range: snapshot still accepted");
        CHECK(!state.snapshot.eta.present && state.snapshot.session.present,
              "eta_out_of_range: only G16 dropped");

        /* 15 s of silence clears the stored ETA as well. */
        nav_proto_init(&state);
        CHECK(feed(&state, vector, 1000), "lanes_next_v2: reaccepted");
        nav_proto_tick(&state, 17000);
        CHECK(!state.snapshot.eta.present && !state.snapshot.lanes_next.present,
              "lanes_next_v2: cleared after 15 s of silence");
    }

    /* position */
    {
        nav_state_t state;
        nav_proto_init(&state);
        CHECK(feed(&state, golden("position"), 1000), "position: accepted");
        CHECK(state.position.valid, "position: valid");
        CHECK(fabs(state.position.lat - 55.7558) < 1e-9 && fabs(state.position.lon - 37.6173) < 1e-9,
              "position: coordinates");
        CHECK(fabs(state.position.speed - 12.5f) < 1e-6f, "position: speed");
        CHECK(fabs(state.position.bearing - 45.0f) < 1e-6f, "position: bearing");
        CHECK(fabs(state.position.accuracy - 3.5f) < 1e-6f, "position: accuracy");
        CHECK(state.position_sequence == 900, "position: sequence");
        CHECK(nav_proto_position_fresh(&state, 1000), "position: fresh at receive time");
    }

    /* free_camera */
    {
        nav_state_t state;
        nav_proto_init(&state);
        CHECK(feed(&state, golden("free_camera"), 1000), "free_camera: accepted");
        CHECK(state.snapshot.session.mode == NAV_MODE_FREE, "free_camera: session mode");
        CHECK(state.snapshot.camera.present && state.snapshot.camera.distance_m == 1000,
              "free_camera: camera without maneuver");
        CHECK(strcmp(state.snapshot.current_street.text, "Ленина") == 0,
              "free_camera: current street preserved");
        CHECK(state.snapshot.speed_limit.kph == 60, "free_camera: speed limit preserved");
    }

    /* position_nan */
    {
        nav_state_t state;
        nav_proto_init(&state);
        CHECK(feed(&state, golden("position_nan"), 1000), "position_nan: accepted");
        CHECK(state.position.valid, "position_nan: valid");
        CHECK(isnan(state.position.speed) && isnan(state.position.bearing),
              "position_nan: speed and bearing are NaN");
        CHECK(fabs(state.position.accuracy - 3.5f) < 1e-6f, "position_nan: accuracy preserved");
    }

    /* fragmentation: five chunks must equal the complete route message */
    {
        nav_state_t complete, assembled;
        nav_proto_init(&complete);
        nav_proto_init(&assembled);
        CHECK(feed(&complete, golden("route_right_300m"), 1000), "fragments: complete message accepted");
        bool accepted = false;
        for (unsigned i = 0; i < NAV_FRAGMENT_COUNT; i++) {
            const nav_golden_fragment *fragment = &nav_fragments[i];
            accepted = nav_proto_on_write(&assembled, fragment->data, fragment->len,
                                          1000u + i * 50u);
        }
        CHECK(accepted, "fragments: last chunk applied");
        CHECK(assembled.snapshots_ok == 1, "fragments: one snapshot");
        CHECK(memcmp(&assembled.snapshot, &complete.snapshot, sizeof(nav_snapshot_t)) == 0,
              "fragments: reassembled snapshot equals complete message");
        CHECK(assembled.state_sequence == complete.state_sequence, "fragments: sequence preserved");
    }

    /* fragment timeout: 1 s from the last chunk (sliding) */
    {
        nav_state_t state;
        nav_proto_init(&state);
        CHECK(!nav_proto_on_write(&state, nav_fragments[0].data, nav_fragments[0].len, 1000),
              "timeout: first chunk is incomplete");
        CHECK(!nav_proto_on_write(&state, nav_fragments[1].data, nav_fragments[1].len, 2500),
              "timeout: late chunk is rejected");
        CHECK(state.fragment_resets == 1, "timeout: fragment buffer reset");
        CHECK(state.snapshots_ok == 0, "timeout: no snapshot applied");
    }

    /* negative vectors */
    {
        nav_state_t state;
        nav_proto_init(&state);
        CHECK(!feed(&state, negative("bad_crc"), 1000), "bad_crc: rejected");
        CHECK(state.crc_errors == 1 && state.snapshots_ok == 0, "bad_crc: counter");

        nav_proto_init(&state);
        CHECK(!feed(&state, negative("unknown_version"), 1000), "unknown_version: rejected");
        CHECK(state.bad_versions == 1, "unknown_version: counter");

        nav_proto_init(&state);
        CHECK(!feed(&state, negative("unknown_type"), 1000), "unknown_type: rejected");
        CHECK(state.bad_types == 1, "unknown_type: counter");

        nav_proto_init(&state);
        CHECK(feed(&state, negative("unknown_tlv"), 1000), "unknown_tlv: known groups applied");
        CHECK(state.unknown_tlvs == 1, "unknown_tlv: counter");
        CHECK(state.snapshot.session.mode == NAV_MODE_IDLE, "unknown_tlv: session");
        CHECK(state.snapshot.meta.present, "unknown_tlv: meta");

        nav_proto_init(&state);
        CHECK(feed(&state, negative("wrong_group_length"), 1000),
              "wrong_group_length: message applied");
        CHECK(state.bad_lengths == 1, "wrong_group_length: counter");
        CHECK(state.snapshot.session.mode == NAV_MODE_ROUTE, "wrong_group_length: session");
        CHECK(!state.snapshot.speed_limit.present, "wrong_group_length: malformed group dropped");

        nav_proto_init(&state);
        CHECK(feed(&state, negative("duplicate_group"), 1000), "duplicate_group: message applied");
        CHECK(state.snapshot.speed_limit.present && state.snapshot.speed_limit.kph == 80,
              "duplicate_group: last occurrence wins");
    }

    /* G12 negatives: only G12 is dropped, G0 and G5 from the same message apply. */
    {
        static const char *const ids[] = { "lanes_v2_bad_length", "lanes_v2_count9",
                                           "lanes_v2_reserved_bits" };
        nav_state_t state;
        for (size_t k = 0; k < sizeof ids / sizeof ids[0]; k++) {
            char label[80];
            nav_proto_init(&state);
            snprintf(label, sizeof label, "%s: message applied", ids[k]);
            CHECK(feed(&state, negative(ids[k]), 1000), label);
            snprintf(label, sizeof label, "%s: G12 slot absent", ids[k]);
            CHECK(!state.snapshot.lanes_v2.present, label);
            snprintf(label, sizeof label, "%s: no display panel", ids[k]);
            CHECK(!state.snapshot.lanes_display.present, label);
            snprintf(label, sizeof label, "%s: session kept", ids[k]);
            CHECK(state.snapshot.session.mode == NAV_MODE_ROUTE, label);
            snprintf(label, sizeof label, "%s: speed limit kept", ids[k]);
            CHECK(state.snapshot.speed_limit.present && state.snapshot.speed_limit.kph == 60, label);
        }
    }

    /* G15/G16 negatives: the malformed group is dropped, everything else applies. */
    {
        static const char *const ids[] = { "lanes_next_bad_length", "lanes_next_reserved_bits",
                                           "eta_out_of_range" };
        nav_state_t state;
        for (size_t k = 0; k < sizeof ids / sizeof ids[0]; k++) {
            char label[96];
            bool only_lanes = strcmp(ids[k], "eta_out_of_range") != 0;
            nav_proto_init(&state);
            snprintf(label, sizeof label, "%s: message applied", ids[k]);
            CHECK(feed(&state, negative(ids[k]), 1000), label);
            snprintf(label, sizeof label, "%s: G15 absent", ids[k]);
            CHECK(!state.snapshot.lanes_next.present, label);
            snprintf(label, sizeof label, "%s: session kept", ids[k]);
            CHECK(state.snapshot.session.mode == NAV_MODE_ROUTE, label);
            snprintf(label, sizeof label, "%s: G16 %s", ids[k], only_lanes ? "kept" : "absent");
            CHECK(only_lanes ? (state.snapshot.eta.present && state.snapshot.eta.minutes == 545)
                             : !state.snapshot.eta.present, label);
            snprintf(label, sizeof label, "%s: no arrival time leaks from G15", ids[k]);
            CHECK(state.snapshot.eta.present == only_lanes, label);
        }
    }

    /* watchdog: STALE at 3 s, zones cleared at 15 s */
    {
        nav_state_t state;
        nav_proto_init(&state);
        CHECK(feed(&state, golden("route_right_300m"), 1000), "watchdog: snapshot accepted");
        nav_proto_tick(&state, 4001);
        CHECK(state.stale, "watchdog: STALE after 3 s");
        CHECK(!nav_proto_state_fresh(&state, 4001), "watchdog: state not fresh");
        CHECK(state.snapshot.maneuver.present, "watchdog: last snapshot kept while STALE");
        nav_proto_tick(&state, 16001);
        CHECK(!state.snapshot.maneuver.present && !state.snapshot.lanes.present &&
              !state.snapshot.lanes_display.present &&
              !state.snapshot.next_street.present && !state.snapshot.current_street.present &&
              !state.snapshot.speed_limit.present && !state.snapshot.remaining.present,
              "watchdog: G1..G8 cleared after 15 s");
        CHECK(state.snapshot.session.present, "watchdog: G0 kept");
    }

    /* G15/G16 expire with the same 15 s gap as the drawn groups (spec 9.2) */
    {
        nav_state_t state;
        nav_proto_init(&state);
        CHECK(feed(&state, golden("lanes_next_v2"), 1000), "g15 ttl: snapshot accepted");
        CHECK(state.snapshot.lanes_next.present && state.snapshot.eta.present, "g15 ttl: both stored");
        nav_proto_tick(&state, 16001);
        CHECK(!state.snapshot.lanes_next.present, "g15 ttl: next lanes cleared after 15 s");
        CHECK(!state.snapshot.eta.present, "g15 ttl: arrival time cleared after 15 s");
    }

    /* position TTL: 5 s by receive time */
    {
        nav_state_t state;
        nav_proto_init(&state);
        CHECK(feed(&state, golden("position"), 1000), "position TTL: accepted");
        CHECK(nav_proto_position_fresh(&state, 1000), "position TTL: fresh");
        nav_proto_tick(&state, 6001);
        CHECK(!state.position.valid, "position TTL: hidden after 5 s");
        CHECK(!nav_proto_position_fresh(&state, 6001), "position TTL: not fresh");
    }

    if (failures == 0) {
        printf("PASS: nav_proto decoder host test\n");
        return 0;
    }
    printf("FAIL: %d check(s)\n", failures);
    return 1;
}
