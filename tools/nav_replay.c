/*
  nav_replay.c — replay a recorded lane run through the firmware decoder.

  The phone records one JSONL line per 250 ms (YandexHUD LaneRunProbe): the
  encoded frame and the exact fragmentation chunks the app would write to the
  characteristic, with the negotiated MTU and the gap of every chunk. This tool
  feeds each chunk, one by one, into nav_proto_on_write() using the record's
  monotonic clock as virtual time, then prints what the HUD would draw: the
  session flag, freshness, the lane group presence, count, masks and the result
  of nav_bridge_lanes() with the reason a panel is hidden.

  Nothing here talks to hardware; time is a parameter, so a run replays
  deterministically and instantly.

  Build from the repository root:
    gcc -O2 -std=c11 -Wall -Wextra -Werror -o /tmp/nav_replay \
        tools/nav_replay.c waveshare_hud_mockup/nav_proto.c \
        waveshare_hud_mockup/nav_bridge.c -Iwaveshare_hud_mockup -lm
*/
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nav_bridge.h"
#include "nav_proto.h"

#define NAV_REPLAY_HEX_MAX 1024
#define NAV_REPLAY_LINE_MAX (1 << 20)

static nav_state_t g_state;
static uint8_t g_chunk[NAV_REPLAY_HEX_MAX];
static char g_hex[2 * NAV_REPLAY_HEX_MAX + 1];
static bool g_connected = true;
static uint32_t g_now_ms;

/* The real GATT server owns the decoded state; here the replay does, so the
   bridge reads exactly the snapshot the replay just produced. */
bool nav_server_copy(nav_state_t *out)
{
    if (!g_connected) return false;
    *out = g_state;
    nav_proto_tick(out, g_now_ms);
    return true;
}

typedef struct {
    bool shown;
    bool session;
    bool fresh;
    bool has_lanes;
    uint8_t count;
    const char *reason;
    nav_lanes_v2_t lanes;
    uint32_t at_ms;
} nav_replay_panel_t;

void nav_replay_reset(uint32_t now_ms)
{
    nav_proto_init(&g_state);
    g_connected = true;
    g_now_ms = now_ms;
    nav_proto_tick(&g_state, now_ms);
}

bool nav_replay_feed_chunk(const uint8_t *data, size_t len, uint32_t now_ms)
{
    g_now_ms = now_ms;
    nav_proto_tick(&g_state, now_ms);
    return nav_proto_on_write(&g_state, data, len, now_ms);
}

/* Assembly resets the decoder counted: a skipped chunk and a late chunk with a
   matching index are different faults and must be visible separately. */
uint32_t nav_replay_fragment_resets(void) { return g_state.fragment_resets; }

void nav_replay_stats(uint32_t *snapshots_ok, uint32_t *crc_errors, uint32_t *bad_versions,
                      uint32_t *bad_types)
{
    if (snapshots_ok != NULL) *snapshots_ok = g_state.snapshots_ok;
    if (crc_errors != NULL) *crc_errors = g_state.crc_errors;
    if (bad_versions != NULL) *bad_versions = g_state.bad_versions;
    if (bad_types != NULL) *bad_types = g_state.bad_types;
}

/* Panel state exactly as the renderer asks for it. Reason order matches
   nav_bridge.c: a missing session, a stale snapshot, then the lane group. */
void nav_replay_panel(nav_replay_panel_t *out, uint32_t now_ms)
{
    memset(out, 0, sizeof(*out));
    out->at_ms = now_ms;
    g_now_ms = now_ms;
    nav_proto_tick(&g_state, now_ms);
    out->session = g_state.snapshot.session.present;
    out->fresh = nav_proto_state_fresh(&g_state, now_ms);
    out->has_lanes = g_state.snapshot.lanes_display.present;
    out->count = g_state.snapshot.lanes_display.count;
    out->shown = nav_bridge_lanes(&out->lanes, now_ms);
    if (out->shown) out->reason = "shown";
    else if (!out->session) out->reason = "no-session";
    else if (!out->fresh) out->reason = "stale";
    else if (!out->has_lanes) out->reason = "no-lanes";
    else if (out->count == 0) out->reason = "empty";
    else out->reason = "hidden";
}

static int hex_digit(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static size_t decode_hex(const char *hex, uint8_t *out, size_t out_max)
{
    size_t n = 0;
    for (size_t i = 0; hex[i] != '\0' && hex[i + 1] != '\0'; i += 2) {
        int hi = hex_digit(hex[i]);
        int lo = hex_digit(hex[i + 1]);
        if (hi < 0 || lo < 0) break;
        if (n >= out_max) break;
        out[n++] = (uint8_t)((hi << 4) | lo);
    }
    return n;
}

static const char *find_field(const char *from, const char *end, const char *name)
{
    char pattern[32];
    snprintf(pattern, sizeof(pattern), "\"%s\"", name);
    for (const char *p = from; p + strlen(pattern) <= end; p++) {
        if (strncmp(p, pattern, strlen(pattern)) != 0) continue;
        const char *at = p + strlen(pattern);
        while (at < end && (*at == ' ' || *at == ':')) at++;
        return at;
    }
    return NULL;
}

static bool read_number(const char *line, const char *name, long *out)
{
    const char *end = line + strlen(line);
    const char *at = find_field(line, end, name);
    if (at == NULL) return false;
    char *parse_end = NULL;
    long value = strtol(at, &parse_end, 10);
    if (parse_end == at) return false;
    *out = value;
    return true;
}

/* Last "at" value appearing between the chunk array start and this chunk's hex:
   the phone writes {"i":N,"at":DELTA,"hex":"..."}, so the closest preceding
   field belongs to the current chunk. */
static long chunk_offset(const char *chunks, const char *limit)
{
    long offset = 0;
    const char *scan = chunks;
    while (scan < limit) {
        const char *found = find_field(scan, limit, "at");
        if (found == NULL) break;
        char *end = NULL;
        long value = strtol(found, &end, 10);
        if (end != found) offset = value;
        scan = found;
    }
    return offset < 0 ? 0 : offset;
}

/* Feeds one recorded line. Returns the timestamp the last chunk was applied at,
   or 0 when the line carries nothing to replay. */
uint32_t nav_replay_line(const char *line, uint32_t from_ms, uint32_t to_ms, bool verbose,
                         nav_replay_panel_t *out_panel)
{
    long line_t = 0;
    if (!read_number(line, "t", &line_t) || line_t < 0) return 0;
    uint32_t t0 = (uint32_t)line_t;
    if (t0 < from_ms || t0 > to_ms) return 0;

    const char *chunks = strstr(line, "\"chunks\"");
    if (chunks == NULL) return 0;

    uint32_t last_now = 0;
    unsigned fed = 0;
    const char *cursor = chunks;

    while ((cursor = strstr(cursor, "\"hex\"")) != NULL) {
        const char *quote = cursor + 5;
        while (*quote == ' ' || *quote == ':') quote++;
        if (*quote != '"') break;
        const char *start = quote + 1;
        const char *stop = strchr(start, '"');
        if (stop == NULL) break;

        size_t n = (size_t)(stop - start);
        if (n >= sizeof(g_hex)) n = sizeof(g_hex) - 1;
        memcpy(g_hex, start, n);
        g_hex[n] = '\0';

        long delta = chunk_offset(chunks, start);
        size_t len = decode_hex(g_hex, g_chunk, sizeof(g_chunk));
        uint32_t now = t0 + (uint32_t)delta;
        nav_replay_feed_chunk(g_chunk, len, now);
        last_now = now;
        fed++;
        cursor = stop;
    }

    if (fed == 0) return 0;

    nav_replay_panel_t panel;
    nav_replay_panel(&panel, last_now);
    if (verbose) {
        long seq = 0;
        read_number(line, "seq", &seq);
        printf("seq=%-5ld t=%-8u %-9s session=%d fresh=%d lanes=%d count=%u masks=",
               seq, last_now, panel.reason, panel.session ? 1 : 0, panel.fresh ? 1 : 0,
               panel.has_lanes ? 1 : 0, panel.count);
        for (unsigned i = 0; i < panel.lanes.count && i < NAV_PROTO_LANE_COUNT; i++)
            printf("%s%04x", i == 0 ? "" : ",", panel.lanes.mask[i]);
        printf("\n");
    }
    if (out_panel != NULL) *out_panel = panel;
    return last_now;
}

#ifndef NAV_REPLAY_NO_MAIN
static void usage(const char *argv0)
{
    printf("Usage: %s <lane-run.jsonl> [--from MS] [--to MS] [--step N] [--summary]\n"
           "  --from MS   first line timestamp to replay (monotonic ms)\n"
           "  --to MS     last line timestamp to replay\n"
           "  --step N    print every Nth line in detail (default 1)\n"
           "  --summary   print only panel transitions\n", argv0);
}

int main(int argc, char **argv)
{
    if (argc < 2) { usage(argv[0]); return 2; }
    const char *path = argv[1];
    uint32_t from_ms = 0;
    uint32_t to_ms = UINT32_MAX;
    long step = 1;
    bool summary = false;

    for (int i = 2; i < argc; i++) {
        if (strcmp(argv[i], "--from") == 0 && i + 1 < argc) from_ms = (uint32_t)strtoul(argv[++i], NULL, 10);
        else if (strcmp(argv[i], "--to") == 0 && i + 1 < argc) to_ms = (uint32_t)strtoul(argv[++i], NULL, 10);
        else if (strcmp(argv[i], "--step") == 0 && i + 1 < argc) step = strtol(argv[++i], NULL, 10);
        else if (strcmp(argv[i], "--summary") == 0) summary = true;
        else { usage(argv[0]); return 2; }
    }
    if (step < 1) step = 1;

    FILE *file = fopen(path, "r");
    if (file == NULL) { fprintf(stderr, "cannot open %s\n", path); return 1; }

    static char line[NAV_REPLAY_LINE_MAX];
    long index = 0;
    long replayed = 0;
    bool have_last = false;
    nav_replay_panel_t previous;

    nav_replay_reset(from_ms);
    while (fgets(line, sizeof(line), file) != NULL) {
        index++;
        nav_replay_panel_t panel;
        uint32_t now = nav_replay_line(line, from_ms, to_ms,
                                       summary ? false : (index % step == 0), &panel);
        if (now == 0) continue;
        replayed++;
        if (!summary) continue;
        if (!have_last || panel.shown != previous.shown || strcmp(panel.reason, previous.reason) != 0) {
            printf("t=%-8u %-9s count=%u\n", panel.at_ms, panel.reason, panel.count);
            previous = panel;
            have_last = true;
        }
    }
    fclose(file);
    printf("replayed %ld line(s)\n", replayed);
    return 0;
}
#endif
