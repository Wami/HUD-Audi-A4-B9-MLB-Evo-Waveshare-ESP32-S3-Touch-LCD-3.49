/*
  nav_bridge.h — overlay the phone navigation groups onto HudData.

  The bridge uses the same fields as BAP/VZE so the renderer keeps one code path:
  G1 -> man_main/man_dir/man_dist, G5 -> sign/limit, G8 -> dest/tte,
  G9 -> gps_*. G6 is cached here and used by the camera block only when the
  menu source is phone or both; the local camera database remains the default.
*/
#ifndef NAV_BRIDGE_H
#define NAV_BRIDGE_H

#include <stdbool.h>
#include <stdint.h>

#include "hud_data.h"
#include "nav_proto.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Overlay fresh phone groups onto a HudData copy. Called from the LVGL timer
   after hud_data_snapshot(), so the phone wins over CAN/BAP. */
void nav_bridge_apply(HudData *data, uint32_t now_ms);

/* True while a fresh phone G5 speed limit is active. The sign block calls this
   before BAP/VZE/PSD so the phone limit has priority. */
bool nav_bridge_speed_limit(uint16_t *kph);

/* True while a fresh phone G6 camera is present; the camera block uses it when
   the menu source is phone or both. */
bool nav_bridge_camera(float *distance_m);

/* Distance (meters) at which the animated arrow starts, as a function of speed:
   60 km/h -> 150 m, 90 km/h -> 300 m (linear between), clamped outside the
   window. Speed 0 (no data) uses the low band. */
uint32_t nav_anim_threshold_m(uint16_t speed_kmh);

/* Lane panel for the renderer. Copies the snapshot's display lanes (G12 when
   fresh and valid, otherwise G2 already converted by the decoder) into *out and
   returns true while they are fresh and carry at least one lane. The bridge does
   not convert directions itself: nav_proto.c owns that table. */
bool nav_bridge_lanes(nav_lanes_v2_t *out, uint32_t now_ms);
/* Bit mask the panel draws for one cell. A cell with a known kind but no
   direction is drawn as "straight": the Navigator paints the same bus/tram/bike
   arrow without a turn, so an empty cell would be a regression on the HUD. */
uint16_t nav_bridge_lane_mask(uint16_t mask, uint8_t kind);

/* The maneuver after the current one (G14). False means "no next maneuver", so
   the renderer must hide the arrow it drew earlier. */
bool nav_bridge_next_maneuver(nav_maneuver_t *out, uint32_t now_ms);

/* The lane set for the next intersection (G15). Same freshness and session gate
   as nav_bridge_lanes(); v1 receives and stores it but does not draw a second
   panel, so the renderer may call this without changing the display. */
bool nav_bridge_lanes_next(nav_lanes_v2_t *out, uint32_t now_ms);

/* Arrival time from G16 as minutes since local midnight (0..1439). False means
   "no arrival time" — the HUD must not show 00:00 for a missing value. */
bool nav_bridge_eta_minutes(uint16_t *minutes, uint32_t now_ms);


#ifdef __cplusplus
}
#endif
#endif
