/*
  nav_bridge.c — map phone navigation groups to the existing BAP/VZE fields.

  This is an additive overlay: hud_mockup.c calls nav_bridge_apply() on a local
  HudData copy after hud_data_snapshot(). The struct and the CAN decoder are not
  changed. Phone data wins over BAP/VZE/PSD while it is fresh; the camera group
  is intentionally left to the local camera subsystem (menu option).

  Distances are shown as the phone sends them, in Navigator-like steps. There is
  no interpolation between snapshots; the fast sender cycle (250 ms) makes the
  steps appear promptly without inventing intermediate values.

  The phone sends no progress field, so the bar toward the maneuver is derived
  here from the G1 distance (protocol/spec.md §10, item 6). It uses the BAP 0x12
  convention the renderer already expects: 100 = far, 0 = at the maneuver.
*/
#include "nav_bridge.h"

#include <math.h>

#include "ble_nav_server.h"
#include "nav_proto.h"
#include "hud_config.h"

static uint16_t s_phone_kph;
static float s_phone_cam_m;
static bool s_phone_cam_on;

/* BAP distance units: meters below 1 km, kilometres (x10) above. */
static void set_distance(uint32_t meters, uint32_t *x10, uint8_t *unit)
{
    if (meters >= 1000u) {
        *x10 = (meters + 50u) / 100u;
        *unit = 1;
    } else {
        *x10 = meters * 10u;
        *unit = 0;
    }
}

/* Progress bar toward the maneuver: 100 = far, 0 = at the maneuver, linear up
   to NAV_BRIDGE_BAR_FAR_M. Same convention as BAP 0x12 (HUD_ANIM_BAR_INVERT). */
#define NAV_BRIDGE_BAR_FAR_M 1000u

/* How long a drawn lane row survives a failed gate in nav_bridge_lanes(): the
   sender pushes a snapshot four times a second, so half a second of silence is
   a hiccup, not a junction. */
#define NAV_LANES_GRACE_MS 600u

static uint8_t bar_from_distance(uint32_t meters)
{
    if (meters >= NAV_BRIDGE_BAR_FAR_M) return 100;
    return (uint8_t)(meters * 100u / NAV_BRIDGE_BAR_FAR_M);
}

static bool maneuver_codes(uint8_t kind, uint8_t *main, uint8_t *dir)
{
    switch (kind) {
    case NAV_MANEUVER_KIND_LEFT:         *main = 0x0D; *dir = 0x40; return true; /* Turn left */
    case NAV_MANEUVER_KIND_RIGHT:        *main = 0x0D; *dir = 0xC0; return true; /* Turn right */
    case NAV_MANEUVER_KIND_LEFT_WIDE:    *main = 0x0D; *dir = 0x30; return true; /* keep left */
    case NAV_MANEUVER_KIND_RIGHT_WIDE:   *main = 0x0D; *dir = 0xB0; return true; /* keep right */
    case NAV_MANEUVER_KIND_LEFT_SHARP:   *main = 0x0D; *dir = 0x50; return true;
    case NAV_MANEUVER_KIND_RIGHT_SHARP:  *main = 0x0D; *dir = 0xD0; return true;
    case NAV_MANEUVER_KIND_U_TURN_LEFT:  *main = 0x19; *dir = 0x40; return true;
    case NAV_MANEUVER_KIND_U_TURN_RIGHT: *main = 0x19; *dir = 0xC0; return true;
    case NAV_MANEUVER_KIND_STRAIGHT:     *main = 0x0B; *dir = 0x00; return true; /* FollowStreet */
    case NAV_MANEUVER_KIND_FINISH:       *main = 0x03; *dir = 0x00; return true; /* Arrived */
    case NAV_MANEUVER_KIND_REROUTING:    *main = 0x09; *dir = 0x00; return true; /* "..." */
    /* No exit direction in v1: the phone uses a fixed upper-right exit
       (45°, sector 14) as the neutral roundabout symbol; the HUD keeps the
       exit number in the centre. */
    case NAV_MANEUVER_KIND_ROUNDABOUT:   *main = 0x15; *dir = 0xE0; return true; /* upper-right */
    default: return false;
    }
}

static void map_maneuver(HudData *data, const nav_maneuver_t *maneuver)
{
    if (!maneuver->present) return;

    uint8_t main = 0;
    uint8_t dir = 0;
    if (!maneuver_codes(maneuver->kind, &main, &dir)) return;

    data->rg_active = 1;
    data->man_main = main;
    data->man_dir = dir;
    data->man_z = 0;
    data->man2_main = 0;
    data->man2_dir = 0;
    set_distance(maneuver->distance_m, &data->man_dist_x10, &data->man_unit);
    data->man_dist_m = maneuver->distance_m;   /* сырые метры для порога анимации стрелки */
    /* Rerouting carries no distance ("route recalculation, no arrow or
       distance", spec §6.3): keep the bar hidden instead of showing it full. */
    data->bargraph = (maneuver->kind == NAV_MANEUVER_KIND_REROUTING)
                     ? 0xFF
                     : bar_from_distance(maneuver->distance_m);
    data->valid |= V_MAN | V_MDIST;
}

/* G14: the maneuver after the current one. It fills the same CAN fields as
   Maneuver_2, so the existing small grey arrow in the top right corner shows the
   phone's next maneuver with no new widgets. */
static void map_next_maneuver(HudData *data, const nav_maneuver_t *next)
{
    if (!next->present) return;
    uint8_t main = 0;
    uint8_t dir = 0;
    if (!maneuver_codes(next->kind, &main, &dir)) return;
    data->man2_main = main;
    data->man2_dir = dir;
}

static void map_remaining(HudData *data, const nav_remaining_t *remaining)
{
    if (!remaining->present) return;

    uint32_t hours = remaining->time_s / 3600u;
    if (hours > 255u) hours = 255u;

    set_distance(remaining->distance_m, &data->dest_dist_x10, &data->dest_unit);
    data->tte_type = 0;             /* remaining time, not arrival time */
    data->tte_h = (uint8_t)hours;
    data->tte_min = (uint8_t)((remaining->time_s % 3600u) / 60u);
    data->valid |= V_DEST | V_TTE;
}

static void map_speed_limit(HudData *data, const nav_speed_limit_t *limit)
{
    if (!limit->present) return;

    s_phone_kph = limit->kph;
    data->sign_suppress = 0;
    data->sign_mph = 0;
    data->tsr_hint = 0;
    data->sign_warn = 0;
    /* The phone is the only sign source while G5 is fresh: do not mix stale
       BAP additional signs (no-overtake etc.) into the same row. */
    data->sign_raw2 = 0;
    data->sign_raw3 = 0;
    data->sign_sup2 = 0;
    data->sign_sup3 = 0;
    data->valid |= V_SIGN;

    /* Keep the VZE field coherent for code that reads it directly. The main
       sign block uses nav_bridge_speed_limit() so values above 150 km/h still
       work even though the VZE linear formula stops at 150. */
    if (limit->kph <= 150) {
        uint8_t code = (uint8_t)((limit->kph + 2u) / 5u);
        if (code >= 1 && code <= 30) data->sign_raw = code;
    }
}

static void map_position(HudData *data, const nav_position_t *position)
{
    data->gps_lat_e6 = (int32_t)llround(position->lat * 1e6);
    data->gps_lon_e6 = (int32_t)llround(position->lon * 1e6);
    data->gps_fix = 3;
    data->gps_sat = 8;          /* the phone position is trusted; keep the local camera gate open */
    data->gps_hdop_x10 = 10;
    data->valid |= V_GPS;
    /* A NaN phone bearing must not clobber a valid car course: keep V_HDG and
       the previous gps_hdg_x10, which the camera query can still use. */
    if (!isnan(position->bearing)) {
        data->gps_hdg_x10 = (uint16_t)lroundf(position->bearing * 10.0f);
        data->valid |= V_HDG;
    }
    /* The phone speed is informational: the HUD speed (and everything that
       depends on it, such as the camera gate) uses CAN only. */
}

void nav_bridge_apply(HudData *data, uint32_t now_ms)
{
    s_phone_kph = 0;
    s_phone_cam_on = false;
    if (data == NULL) return;

    nav_state_t state;
    if (!nav_server_copy(&state)) return;

    if (nav_proto_state_fresh(&state, now_ms) &&
        state.snapshot.session.present &&
        state.snapshot.session.mode != NAV_MODE_IDLE) {
        map_maneuver(data, &state.snapshot.maneuver);
        map_next_maneuver(data, &state.snapshot.next_maneuver);
        if (state.snapshot.maneuver.present &&
            state.snapshot.maneuver.kind == NAV_MANEUVER_KIND_ROUNDABOUT &&
            state.snapshot.roundabout_exit.present) {
            data->roundabout_exit = state.snapshot.roundabout_exit.exit_no;
            data->valid |= V_RABOUT_EXIT;
        }
        map_remaining(data, &state.snapshot.remaining);
        map_speed_limit(data, &state.snapshot.speed_limit);
        if (state.snapshot.camera.present) {
            s_phone_cam_m = (float)state.snapshot.camera.distance_m;
            s_phone_cam_on = true;
        }
    }

    /* Position is an independent stream with its own 5 s TTL. */
    if (nav_proto_position_fresh(&state, now_ms))
        map_position(data, &state.position);
}

bool nav_bridge_camera(float *distance_m)
{
    if (!s_phone_cam_on) return false;
    if (distance_m != NULL) *distance_m = s_phone_cam_m;
    return true;
}

bool nav_bridge_speed_limit(uint16_t *kph)
{
    if (s_phone_kph == 0) return false;
    if (kph != NULL) *kph = s_phone_kph;
    return true;
}

/* Distance (meters) at which the animated arrow starts, linear in speed:
   60 km/h -> HUD_ANIM_DIST_NEAR_M, 90 km/h -> HUD_ANIM_DIST_FAR_M, clamped
   outside the window. No speed (0) falls into the low band (150 m). */
uint32_t nav_anim_threshold_m(uint16_t speed_kmh)
{
    if (speed_kmh <= HUD_ANIM_SPD_LO_KMH) return HUD_ANIM_DIST_NEAR_M;
    if (speed_kmh >= HUD_ANIM_SPD_HI_KMH) return HUD_ANIM_DIST_FAR_M;
    return (uint32_t)HUD_ANIM_DIST_NEAR_M +
           (uint32_t)(speed_kmh - HUD_ANIM_SPD_LO_KMH) *
               (uint32_t)(HUD_ANIM_DIST_FAR_M - HUD_ANIM_DIST_NEAR_M) /
               (uint32_t)(HUD_ANIM_SPD_HI_KMH - HUD_ANIM_SPD_LO_KMH);
}


/* Lane panel for the renderer: nav_proto already merged G12 over G2 into
   snapshot.lanes_display, so the bridge only applies the same session gate as
   nav_bridge_apply() and checks freshness. Idle carries no lanes; the sender
   must not send them while rerouting (spec 7.1 rules 7-8). */
uint16_t nav_bridge_lane_mask(uint16_t mask, uint8_t kind)
{
    if (mask != 0) return mask;
    if (kind >= NAV_LANE_KIND_BUS && kind <= NAV_LANE_KIND_TAXI)
        return NAV_LANE_MANEUVER_MASK_STRAIGHT;
    return 0;
}

bool nav_bridge_lanes(nav_lanes_v2_t *out, uint32_t now_ms)
{
    /* The panel is the only widget that disappears the moment the gate below
       fails: the maneuver, the ETA and the speed limit keep their last values,
       lanes do not. A single failed copy — the GATT link reports a momentary
       disconnect, or one snapshot is missed — therefore showed up as a blink of
       the panel while everything else stayed. Hold the last drawn row for a
       short grace, so only a real absence (route over, junction passed) hides
       it. */
    static nav_lanes_v2_t held;
    static uint32_t held_ms;
    static bool held_valid;

    nav_state_t state;
    bool copied = nav_server_copy(&state);
    if (copied && nav_proto_state_fresh(&state, now_ms))
    {
        const nav_session_t *session = &state.snapshot.session;
        const nav_lanes_v2_t *lanes = &state.snapshot.lanes_display;
        if (session->present && session->mode != NAV_MODE_IDLE &&
            lanes->present && lanes->count > 0)
        {
            held = *lanes;
            held_ms = now_ms;
            held_valid = true;
            if (out != NULL) *out = held;
            return true;
        }
        /* A fresh snapshot that says "no lanes" or "idle" is an answer, not a
           hiccup: hide at once. */
        held_valid = false;
        return false;
    }

    if (held_valid && (uint32_t)(now_ms - held_ms) <= NAV_LANES_GRACE_MS)
    {
        if (out != NULL) *out = held;
        return true;
    }
    held_valid = false;
    return false;
}

/* The maneuver after the current one (G14). Freshness and the session gate are
   the same as for G1: while the group is in the last snapshot it is drawn, and
   a snapshot without it means the Navigator has no next maneuver. */
bool nav_bridge_next_maneuver(nav_maneuver_t *out, uint32_t now_ms)
{
    nav_state_t state;
    if (!nav_server_copy(&state)) return false;
    if (!nav_proto_state_fresh(&state, now_ms)) return false;
    const nav_session_t *session = &state.snapshot.session;
    if (!session->present) return false;
    if (session->mode != NAV_MODE_ROUTE) return false;
    const nav_maneuver_t *next = &state.snapshot.next_maneuver;
    if (!next->present || next->kind == 0) return false;
    if (out != NULL) *out = *next;
    return true;
}

bool nav_bridge_lanes_next(nav_lanes_v2_t *out, uint32_t now_ms)
{
    nav_state_t state;
    if (!nav_server_copy(&state)) return false;
    if (!nav_proto_state_fresh(&state, now_ms)) return false;
    const nav_session_t *session = &state.snapshot.session;
    if (!session->present) return false;
    if (session->mode == NAV_MODE_IDLE) return false;
    const nav_lanes_v2_t *lanes = &state.snapshot.lanes_next;
    if (!lanes->present || lanes->count == 0) return false;
    if (out != NULL) *out = *lanes;
    return true;
}

bool nav_bridge_eta_minutes(uint16_t *minutes, uint32_t now_ms)
{
    nav_state_t state;
    if (!nav_server_copy(&state)) return false;
    if (!nav_proto_state_fresh(&state, now_ms)) return false;
    const nav_session_t *session = &state.snapshot.session;
    if (!session->present) return false;
    if (session->mode != NAV_MODE_ROUTE) return false;
    const nav_eta_t *eta = &state.snapshot.eta;
    if (!eta->present) return false;
    if (minutes != NULL) *minutes = eta->minutes;
    return true;
}
