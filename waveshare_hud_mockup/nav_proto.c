/*
  nav_proto.c — decoder for the YHUD Android -> ESP32 BLE navigation protocol v1.

  Pure C, no Arduino/ESP-IDF dependencies. See protocol/spec.md and nav_proto.h.
  The decoder is fail-closed: a malformed message never partially overwrites the
  current snapshot. A valid type=1 message replaces the whole snapshot (absence
  means "no data"); a valid type=2 message replaces only the position stream.
*/
#include "nav_proto.h"

#include <math.h>
#include <string.h>

typedef enum {
    GROUP_OK,
    GROUP_ABSENT,
    GROUP_BAD_LEN,
    GROUP_BAD_VALUE,
    GROUP_UNKNOWN
} group_result_t;

static uint16_t rd_u16(const uint8_t *p)
{
    return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t rd_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int64_t rd_i64(const uint8_t *p)
{
    uint64_t u = 0;
    for (int i = 7; i >= 0; i--) u = (u << 8) | p[i];
    int64_t v;
    memcpy(&v, &u, sizeof v);
    return v;
}

static float rd_f32(const uint8_t *p)
{
    float v;
    memcpy(&v, p, sizeof v);
    return v;
}

static double rd_f64(const uint8_t *p)
{
    double v;
    memcpy(&v, p, sizeof v);
    return v;
}

uint16_t nav_proto_crc16(const uint8_t *data, size_t len)
{
    uint16_t crc = 0xFFFF;
    for (size_t i = 0; i < len; i++) {
        crc ^= (uint16_t)((uint16_t)data[i] << 8);
        for (int bit = 0; bit < 8; bit++)
            crc = (crc & 0x8000) ? (uint16_t)((crc << 1) ^ 0x1021) : (uint16_t)(crc << 1);
    }
    return crc;
}

static uint8_t utf8_valid_prefix(const uint8_t *src, uint8_t len)
{
    uint8_t i = 0;
    while (i < len) {
        uint8_t c = src[i];
        uint8_t need;
        if (c < 0x80) need = 0;
        else if ((c & 0xE0) == 0xC0) need = 1;
        else if ((c & 0xF0) == 0xE0) need = 2;
        else if ((c & 0xF8) == 0xF0) need = 3;
        else break;
        if ((size_t)i + 1 + need > len) break;
        bool ok = true;
        for (uint8_t k = 1; k <= need; k++) {
            if ((src[i + k] & 0xC0) != 0x80) { ok = false; break; }
        }
        if (!ok) break;
        i = (uint8_t)(i + 1 + need);
    }
    return i;
}

static bool text_set(nav_text_t *dst, const uint8_t *src, uint8_t len)
{
    if (len == 0) return false;
    uint8_t n = utf8_valid_prefix(src, len);
    if (n == 0) return false;
    if (n > NAV_PROTO_MAX_TEXT_BYTES) {
        n = NAV_PROTO_MAX_TEXT_BYTES;
        while (n > 0 && (src[n] & 0xC0) == 0x80) n--;
    }
    memcpy(dst->text, src, n);
    dst->text[n] = '\0';
    dst->length = n;
    dst->present = true;
    return true;
}

static void snapshot_clear(nav_snapshot_t *snapshot)
{
    memset(snapshot, 0, sizeof *snapshot);
}

static group_result_t parse_g0(nav_snapshot_t *out, const uint8_t *v, uint8_t len, bool *has_session)
{
    if (len != 1) return GROUP_BAD_LEN;
    if (v[0] > NAV_MODE_FREE) return GROUP_BAD_VALUE;
    out->session.present = true;
    out->session.mode = v[0];
    *has_session = true;
    return GROUP_OK;
}

static group_result_t parse_g1(nav_snapshot_t *out, const uint8_t *v, uint8_t len)
{
    if (len != 5) return GROUP_BAD_LEN;
    uint8_t kind = v[0];
    if (kind == NAV_MANEUVER_KIND_RESERVED_NONE) return GROUP_ABSENT;
    if (kind > NAV_MANEUVER_KIND_ROUNDABOUT) return GROUP_ABSENT;
    uint32_t distance = rd_u32(v + 1);
    if (distance > 2000000u) return GROUP_ABSENT;
    out->maneuver.present = true;
    out->maneuver.kind = kind;
    out->maneuver.distance_m = distance;
    return GROUP_OK;
}

static group_result_t parse_g2(nav_snapshot_t *out, const uint8_t *v, uint8_t len)
{
    if (len < 2 || len > 9) return GROUP_BAD_LEN;
    uint8_t count = v[0];
    if (count == 0 || count > NAV_PROTO_LANE_COUNT || len != 1u + count) return GROUP_ABSENT;
    for (uint8_t i = 0; i < count; i++) {
        /* bits 4..6 are reserved; the direction nibble itself may be 0 or 6..15
           and then becomes mask 0 without dropping the lane (spec 5.3, 6.5). */
        if ((v[1 + i] & 0x70u) != 0) return GROUP_ABSENT;
    }
    out->lanes.present = true;
    out->lanes.count = count;
    memcpy(out->lanes.lanes, v + 1, count);
    return GROUP_OK;
}

/* spec 5.3 / 6.7: G2 direction -> one lane_maneuver_mask bit. Direction 0 and
   6..15 give mask 0, so the cell stays in place. */
static uint16_t lane_direction_mask(uint8_t direction)
{
    switch (direction) {
    case NAV_LANE_DIRECTION_STRAIGHT: return NAV_LANE_MANEUVER_MASK_STRAIGHT;
    case NAV_LANE_DIRECTION_LEFT: return NAV_LANE_MANEUVER_MASK_LEFT90;
    case NAV_LANE_DIRECTION_RIGHT: return NAV_LANE_MANEUVER_MASK_RIGHT90;
    case NAV_LANE_DIRECTION_SLIGHT_RIGHT: return NAV_LANE_MANEUVER_MASK_RIGHT45;
    case NAV_LANE_DIRECTION_U_TURN_LEFT: return NAV_LANE_MANEUVER_MASK_LEFT180;
    default: return 0;
    }
}

static group_result_t parse_g14(nav_snapshot_t *out, const uint8_t *v, uint8_t len)
{
    if (len != 5) return GROUP_BAD_LEN;
    uint8_t kind = v[0];
    if (kind == NAV_MANEUVER_KIND_RESERVED_NONE) return GROUP_ABSENT;
    if (kind > NAV_MANEUVER_KIND_ROUNDABOUT) return GROUP_ABSENT;
    uint32_t distance = rd_u32(v + 1);
    if (distance > 2000000u) return GROUP_ABSENT;
    out->next_maneuver.present = true;
    out->next_maneuver.kind = kind;
    out->next_maneuver.distance_m = distance;
    return GROUP_OK;
}

static group_result_t parse_g12(nav_lanes_v2_t *out, const uint8_t *v, uint8_t len)
{
    /* spec 5.12 / 13: a malformed G12 is absent, not an error — the rest of the
       snapshot still applies. Each occurrence replaces the previous one, so a
       broken duplicate must also clear what an earlier valid G12 left here. */
    memset(out, 0, sizeof *out);
    if (len == 0) return GROUP_ABSENT;
    uint8_t count = v[0];
    if (count < 1 || count > NAV_PROTO_LANE_COUNT) return GROUP_ABSENT;
    if (len != (uint8_t)(1u + 3u * count)) return GROUP_ABSENT;
    for (uint8_t i = 0; i < count; i++) {
        const uint8_t *lane = v + 1u + 3u * i;
        if ((rd_u16(lane) & 0xE000u) != 0) return GROUP_ABSENT;   /* mask bits 13..15 */
        if ((lane[2] & 0x70u) != 0) return GROUP_ABSENT;          /* flags bits 4..6 */
    }
    out->present = true;
    out->count = count;
    for (uint8_t i = 0; i < count; i++) {
        const uint8_t *lane = v + 1u + 3u * i;
        out->mask[i] = rd_u16(lane);
        out->kind[i] = (uint8_t)(lane[2] & 0x0Fu);
        out->recommended[i] = (lane[2] & NAV_LANE_V2_FLAGS_RECOMMENDED) != 0;
    }
    return GROUP_OK;
}

/* spec 5.15: G15 is the next lane set, byte-for-byte the G12 layout. It is
   stored and not drawn in this iteration, so the decoder only needs the same
   validation as G12. */
static group_result_t parse_g15(nav_lanes_v2_t *out, const uint8_t *v, uint8_t len)
{
    return parse_g12(out, v, len);
}

/* spec 5.17: G17 carries one dim_mask per lane of the G12 set in the same
   snapshot. Only the count and the masks matter here; the pairing rules are
   applied once the whole snapshot is parsed, because G17 may come first. */
static group_result_t parse_g17(nav_lanes_v2_t *out, const uint8_t *v, uint8_t len)
{
    memset(out, 0, sizeof *out);
    if (len == 0) return GROUP_ABSENT;
    uint8_t count = v[0];
    if (count < 1 || count > NAV_PROTO_LANE_COUNT) return GROUP_ABSENT;
    if (len != (uint8_t)(1u + 2u * count)) return GROUP_ABSENT;
    out->present = true;
    out->count = count;
    for (uint8_t i = 0; i < count; i++) out->dim_mask[i] = rd_u16(v + 1u + 2u * i);
    return GROUP_OK;
}

/* spec 5.16: G16 carries the arrival time as minutes from local midnight; 1440
   and above cannot be a clock reading, so the group is absent. */
static group_result_t parse_g16(nav_eta_t *out, const uint8_t *v, uint8_t len)
{
    out->present = false;
    if (len != 2) return GROUP_ABSENT;
    uint16_t minutes = rd_u16(v);
    if (minutes > 1439) return GROUP_ABSENT;
    out->present = true;
    out->minutes = minutes;
    return GROUP_OK;
}

/* spec 5.3 / 7.1 rule 13: G12 wins over G2 inside one snapshot, whichever TLV
   comes first. Without G12 the G2 bytes are converted to the mask form. */
static void lanes_apply_emphasis(nav_snapshot_t *parsed)
{
    /* spec 5.17: G17 qualifies only next to a G12 set of the same size, and
       every dim_mask must be a subset of the matching mask. Otherwise the whole
       group is absent and the panel is drawn from G12 alone. */
    if (!parsed->lanes_emphasis.present || !parsed->lanes_v2.present) return;
    if (parsed->lanes_emphasis.count != parsed->lanes_v2.count) return;
    for (uint8_t i = 0; i < parsed->lanes_v2.count; i++) {
        uint16_t dim = parsed->lanes_emphasis.dim_mask[i];
        if ((dim & (uint16_t)~parsed->lanes_v2.mask[i]) != 0) return;
    }
    for (uint8_t i = 0; i < parsed->lanes_v2.count; i++)
        parsed->lanes_v2.dim_mask[i] = parsed->lanes_emphasis.dim_mask[i];
}

static void lanes_merge(nav_snapshot_t *parsed)
{
    lanes_apply_emphasis(parsed);
    if (parsed->lanes_v2.present) {
        parsed->lanes_display = parsed->lanes_v2;
        return;
    }
    if (!parsed->lanes.present) return;

    nav_lanes_v2_t merged;
    memset(&merged, 0, sizeof merged);
    merged.present = true;
    merged.count = parsed->lanes.count;
    for (uint8_t i = 0; i < merged.count; i++) {
        uint8_t lane = parsed->lanes.lanes[i];
        merged.mask[i] = lane_direction_mask((uint8_t)(lane & 0x0Fu));
        merged.kind[i] = NAV_LANE_KIND_REGULAR;
        merged.recommended[i] = (lane & 0x80u) != 0;
    }
    parsed->lanes_display = merged;
}

static group_result_t parse_text(nav_text_t *out, const uint8_t *v, uint8_t len)
{
    if (len == 0) return GROUP_BAD_LEN;
    return text_set(out, v, len) ? GROUP_OK : GROUP_ABSENT;
}

static group_result_t parse_g5(nav_snapshot_t *out, const uint8_t *v, uint8_t len)
{
    if (len != 1) return GROUP_BAD_LEN;
    if (v[0] < 5 || v[0] > 200) return GROUP_ABSENT;
    out->speed_limit.present = true;
    out->speed_limit.kph = v[0];
    return GROUP_OK;
}

static group_result_t parse_g6(nav_snapshot_t *out, const uint8_t *v, uint8_t len)
{
    if (len != 2) return GROUP_BAD_LEN;
    uint16_t distance = rd_u16(v);
    if (distance == 0 || distance > 5000) return GROUP_ABSENT;
    out->camera.present = true;
    out->camera.distance_m = distance;
    return GROUP_OK;
}

static group_result_t parse_g7(nav_snapshot_t *out, const uint8_t *v, uint8_t len)
{
    if (len != 3) return GROUP_BAD_LEN;
    uint8_t kind = v[0];
    uint16_t distance = rd_u16(v + 1);
    if (kind < NAV_ROAD_EVENT_KIND_ACCIDENT || kind > NAV_ROAD_EVENT_KIND_SPEED_BUMP)
        return GROUP_ABSENT;
    if (distance > 5000) return GROUP_ABSENT;
    out->road_event.present = true;
    out->road_event.kind = kind;
    out->road_event.distance_m = distance;
    return GROUP_OK;
}

static group_result_t parse_g8(nav_snapshot_t *out, const uint8_t *v, uint8_t len)
{
    if (len != 8) return GROUP_BAD_LEN;
    uint32_t distance = rd_u32(v);
    uint32_t time_s = rd_u32(v + 4);
    if (distance > 50000000u || time_s > 3000000u) return GROUP_ABSENT;
    if (distance == 0 && time_s == 0) return GROUP_ABSENT;
    out->remaining.present = true;
    out->remaining.distance_m = distance;
    out->remaining.time_s = time_s;
    return GROUP_OK;
}

static group_result_t parse_g10(nav_snapshot_t *out, const uint8_t *v, uint8_t len)
{
    if (len != 10) return GROUP_BAD_LEN;
    if (v[0] > NAV_G10_SOURCE_SCREEN) return GROUP_ABSENT;
    out->meta.present = true;
    out->meta.source = v[0];
    out->meta.flags = v[1];
    out->meta.observed_at_ms = rd_i64(v + 2);
    return GROUP_OK;
}

static group_result_t parse_g11(nav_snapshot_t *out, const uint8_t *v, uint8_t len)
{
    if (len != 1) return GROUP_BAD_LEN;
    if (v[0] < 1 || v[0] > 99) return GROUP_ABSENT;
    out->roundabout_exit.present = true;
    out->roundabout_exit.exit_no = v[0];
    return GROUP_OK;
}

static void count_group(nav_state_t *state, uint8_t group, group_result_t result)
{
    switch (result) {
    case GROUP_OK:
        if (group < NAV_PROTO_GROUP_COUNT) state->groups_rx[group]++;
        break;
    case GROUP_BAD_LEN:
        state->bad_lengths++;
        break;
    case GROUP_BAD_VALUE:
        state->bad_values++;
        break;
    case GROUP_UNKNOWN:
        state->unknown_tlvs++;
        break;
    case GROUP_ABSENT:
        break;
    }
}

static bool parse_state(nav_state_t *state, const uint8_t *msg, size_t len, uint32_t now_ms)
{
    nav_snapshot_t parsed;
    snapshot_clear(&parsed);
    bool has_session = false;
    size_t i = 8;
    size_t end = len - 2;

    while (i + 2 <= end) {
        uint8_t group = msg[i];
        uint8_t glen = msg[i + 1];
        if (i + 2 + glen > end) { state->bad_lengths++; return false; }
        const uint8_t *v = msg + i + 2;
        group_result_t result;
        switch (group) {
        case NAV_GROUP_G0_SESSION: result = parse_g0(&parsed, v, glen, &has_session); break;
        case NAV_GROUP_G1_MANEUVER: result = parse_g1(&parsed, v, glen); break;
        case NAV_GROUP_G2_LANES: result = parse_g2(&parsed, v, glen); break;
        case NAV_GROUP_G3_NEXT_STREET: result = parse_text(&parsed.next_street, v, glen); break;
        case NAV_GROUP_G4_CURRENT_STREET: result = parse_text(&parsed.current_street, v, glen); break;
        case NAV_GROUP_G5_SPEED_LIMIT: result = parse_g5(&parsed, v, glen); break;
        case NAV_GROUP_G6_CAMERA: result = parse_g6(&parsed, v, glen); break;
        case NAV_GROUP_G7_ROAD_EVENT: result = parse_g7(&parsed, v, glen); break;
        case NAV_GROUP_G8_REMAINING: result = parse_g8(&parsed, v, glen); break;
        case NAV_GROUP_G9_POSITION: result = GROUP_BAD_VALUE; break; /* forbidden in type 1 */
        case NAV_GROUP_G10_META: result = parse_g10(&parsed, v, glen); break;
        case NAV_GROUP_G11_ROUNDABOUT_EXIT: result = parse_g11(&parsed, v, glen); break;
        case NAV_GROUP_G12_LANES_V2: result = parse_g12(&parsed.lanes_v2, v, glen); break;
        case NAV_GROUP_G14_NEXT_MANEUVER: result = parse_g14(&parsed, v, glen); break;
        case NAV_GROUP_G15_LANES_NEXT: result = parse_g15(&parsed.lanes_next, v, glen); break;
        case NAV_GROUP_G16_ETA_LOCAL: result = parse_g16(&parsed.eta, v, glen); break;
        case NAV_GROUP_G17_LANES_EMPHASIS: result = parse_g17(&parsed.lanes_emphasis, v, glen); break;
        default: result = GROUP_UNKNOWN; break;
        }
        count_group(state, group, result);
        i += 2u + glen;
    }
    if (i != end) { state->bad_lengths++; return false; }
    if (!has_session) { state->bad_snapshots++; return false; }

    lanes_merge(&parsed);

    state->snapshot = parsed;
    state->state_sequence = rd_u32(msg + 2);
    state->state_received_ms = now_ms ? now_ms : 1;
    state->snapshots_ok++;
    state->stale = false;
    return true;
}

static bool position_value_valid(nav_position_t *position, const uint8_t *v)
{
    double lat = rd_f64(v);
    double lon = rd_f64(v + 8);
    float speed = rd_f32(v + 16);
    float bearing = rd_f32(v + 20);
    float accuracy = rd_f32(v + 24);
    int64_t timestamp = rd_i64(v + 28);

    if (!isfinite(lat) || lat < -90.0 || lat > 90.0) return false;
    if (!isfinite(lon) || lon < -180.0 || lon > 180.0) return false;
    if (!isnan(accuracy)) {
        if (!isfinite(accuracy) || accuracy <= 0.0f || accuracy > 100.0f) return false;
    }
    if (!isnan(speed) && (!isfinite(speed) || speed < 0.0f)) speed = NAN;
    if (!isnan(bearing) && !isfinite(bearing)) bearing = NAN;

    position->valid = true;
    position->lat = lat;
    position->lon = lon;
    position->speed = speed;
    position->bearing = bearing;
    position->accuracy = accuracy;
    position->timestamp = timestamp;
    return true;
}



static bool parse_position(nav_state_t *state, const uint8_t *msg, size_t len, uint32_t now_ms)
{
    nav_position_t parsed;
    memset(&parsed, 0, sizeof parsed);
    bool has_position = false;
    bool extra_group = false;
    size_t i = 8;
    size_t end = len - 2;

    while (i + 2 <= end) {
        uint8_t group = msg[i];
        uint8_t glen = msg[i + 1];
        if (i + 2 + glen > end) { state->bad_lengths++; return false; }
        const uint8_t *v = msg + i + 2;
        if (group == NAV_GROUP_G9_POSITION) {
            if (glen != 36) {
                state->bad_lengths++;
            } else if (has_position) {
                state->bad_values++;
                extra_group = true;
            } else if (position_value_valid(&parsed, v)) {
                has_position = true;
                state->groups_rx[NAV_GROUP_G9_POSITION]++;
            } else {
                state->bad_values++;
            }
        } else {
            extra_group = true;
            state->bad_values++;
        }
        i += 2u + glen;
    }
    if (i != end) { state->bad_lengths++; return false; }
    if (!has_position || extra_group) return false;

    state->position = parsed;
    state->position_sequence = rd_u32(msg + 2);
    state->position_received_ms = now_ms ? now_ms : 1;
    state->positions_ok++;
    return true;
}

void nav_proto_init(nav_state_t *state)
{
    memset(state, 0, sizeof *state);
    state->stale = true;
}

/* Link dropped: keep the last snapshot so a short reconnect
   does not blank the screen, but end the session so the overlay ages out via
   the usual stale paths (mode=idle on the next snapshot of CAN sources). */
void nav_proto_on_disconnect(nav_state_t *state, uint32_t now_ms)
{
    if (state == NULL) return;
    /* End the session but keep every last value, the lanes bitmap included:
       the picture retires via its own TTL instead of blanking on a short
       reconnect. */
    state->snapshot.session.present = false;
    state->stale = true;
    (void)now_ms;
}

bool nav_proto_on_write(nav_state_t *state, const uint8_t *data, size_t len, uint32_t now_ms)
{
    if (state == NULL || data == NULL || len == 0) return false;

    const uint8_t *msg = data;
    size_t msg_len = len;

    if (data[0] == NAV_PROTO_FRAGMENT_MAGIC) {
        if (len < 3) { state->fragment_resets++; return false; }
        uint8_t index = data[1];
        uint8_t total = data[2];
        if (total == 0 || index >= total) {
            state->fragment_resets++;
            state->frag_active = false;
            return false;
        }
        if (index == 0) {
            state->frag_len = 0;
            state->frag_total = total;
            state->frag_index = 0;
            state->frag_active = true;
        } else if (!state->frag_active || total != state->frag_total ||
                   index != state->frag_index ||
                   (uint32_t)(now_ms - state->frag_last_ms) > NAV_PROTO_ASSEMBLY_TIMEOUT_MS) {
            state->fragment_resets++;
            state->frag_active = false;
            return false;
        }
        size_t chunk = len - 3;
        if ((size_t)state->frag_len + chunk > NAV_PROTO_MAX_MESSAGE_BYTES) {
            state->fragment_resets++;
            state->frag_active = false;
            return false;
        }
        memcpy(state->frag_buf + state->frag_len, data + 3, chunk);
        state->frag_len = (uint16_t)(state->frag_len + chunk);
        state->frag_index++;
        state->frag_last_ms = now_ms;
        if ((uint8_t)(index + 1) < total) return false;
        msg = state->frag_buf;
        msg_len = state->frag_len;
        state->frag_active = false;
        state->frag_len = 0;
        state->frag_index = 0;
        state->frag_total = 0;
    }

    if (msg_len < 13) return false;
    if (msg[0] != NAV_PROTO_VERSION) { state->bad_versions++; return false; }
    uint8_t type = msg[1];
    if (type != 1 && type != 2) { state->bad_types++; return false; }
    if (rd_u16(msg + msg_len - 2) != nav_proto_crc16(msg, msg_len - 2)) {
        state->crc_errors++;
        return false;
    }
    return type == 1 ? parse_state(state, msg, msg_len, now_ms)
                     : parse_position(state, msg, msg_len, now_ms);
}

void nav_proto_tick(nav_state_t *state, uint32_t now_ms)
{
    if (state == NULL) return;

    if (state->state_received_ms == 0) {
        state->stale = true;
    } else {
        uint32_t age = now_ms - state->state_received_ms;
        if (age > NAV_PROTO_CLEAR_MS) {
            state->stale = true;
            state->snapshot.maneuver.present = false;
            state->snapshot.roundabout_exit.present = false;
            state->snapshot.lanes.present = false;
            state->snapshot.lanes_v2.present = false;
            state->snapshot.lanes_display.present = false;
            state->snapshot.next_street.present = false;
            state->snapshot.current_street.present = false;
            state->snapshot.speed_limit.present = false;
            state->snapshot.camera.present = false;
            state->snapshot.road_event.present = false;
            state->snapshot.remaining.present = false;
            state->snapshot.lanes_next.present = false;
            state->snapshot.eta.present = false;
        } else {
            state->stale = age > NAV_PROTO_STALE_MS;
        }
    }

    if (state->position.valid &&
        (state->position_received_ms == 0 ||
         (uint32_t)(now_ms - state->position_received_ms) > NAV_PROTO_POSITION_TTL_MS))
        state->position.valid = false;

}

bool nav_proto_state_fresh(const nav_state_t *state, uint32_t now_ms)
{
    if (state == NULL || state->state_received_ms == 0) return false;
    return (uint32_t)(now_ms - state->state_received_ms) <= NAV_PROTO_STALE_MS;
}

bool nav_proto_position_fresh(const nav_state_t *state, uint32_t now_ms)
{
    if (state == NULL || !state->position.valid || state->position_received_ms == 0) return false;
    return (uint32_t)(now_ms - state->position_received_ms) <= NAV_PROTO_POSITION_TTL_MS;
}
