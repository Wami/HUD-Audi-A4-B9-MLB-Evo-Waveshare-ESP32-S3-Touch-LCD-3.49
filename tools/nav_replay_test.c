/*
  nav_replay_test.c — host test for the lane-run replay tool.

  Build from the repository root:
    gcc -O2 -std=c11 -Wall -Wextra -Werror -DNAV_REPLAY_NO_MAIN \
        -o /tmp/nav_replay_test tools/nav_replay_test.c tools/nav_replay.c \
        waveshare_hud_mockup/nav_proto.c waveshare_hud_mockup/nav_bridge.c \
        -Iwaveshare_hud_mockup -lm
    /tmp/nav_replay_test

  Covers six windows: a snapshot with lanes, a snapshot without the lane group,
  silence past the stale and clear deadlines, a fragmented snapshot assembled in
  full, a skipped chunk, and a late chunk whose index matches.
*/
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nav_bridge.h"
#include "nav_proto.h"
#include "nav_proto_vectors.h"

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

void nav_replay_reset(uint32_t now_ms);
bool nav_replay_feed_chunk(const uint8_t *data, size_t len, uint32_t now_ms);
void nav_replay_panel(nav_replay_panel_t *out, uint32_t now_ms);
uint32_t nav_replay_line(const char *line, uint32_t from_ms, uint32_t to_ms, bool verbose,
                         nav_replay_panel_t *out_panel);
uint32_t nav_replay_fragment_resets(void);
void nav_replay_stats(uint32_t *snapshots_ok, uint32_t *crc_errors, uint32_t *bad_versions,
                      uint32_t *bad_types);

static int failures;

#define CHECK(condition, message)                                      \
    do {                                                               \
        if (!(condition)) {                                            \
            printf("FAIL: %s\n", (message));                           \
            failures++;                                                \
        }                                                              \
    } while (0)

static const nav_golden_vector *golden(const char *id)
{
    for (size_t i = 0; i < NAV_GOLDEN_COUNT; i++)
        if (strcmp(nav_golden[i].id, id) == 0) return &nav_golden[i];
    return NULL;
}

/* Splits one message the way the phone does and returns the chunk count. */
static unsigned fragment(const uint8_t *msg, size_t len, int mtu,
                         uint8_t chunks[][64], unsigned *lengths, unsigned max_chunks)
{
    if (max_chunks == 0) return 0;
    if (len <= (size_t)mtu - 3) {
        chunks[0][0] = 0xFA;
        chunks[0][1] = 0;
        chunks[0][2] = 1;
        memcpy(chunks[0] + 3, msg, len);
        lengths[0] = (unsigned)(3 + len);
        return 1;
    }
    size_t per = (size_t)mtu - 6;
    unsigned total = (unsigned)((len + per - 1) / per);
    if (total > max_chunks) return 0;
    for (unsigned i = 0; i < total; i++) {
        size_t offset = i * per;
        size_t count = len - offset < per ? len - offset : per;
        chunks[i][0] = 0xFA;
        chunks[i][1] = (uint8_t)i;
        chunks[i][2] = (uint8_t)total;
        memcpy(chunks[i] + 3, msg + offset, count);
        lengths[i] = (unsigned)(3 + count);
    }
    return total;
}

/* Builds one JSONL line in the shape LaneRunProbe writes. */
static void build_line(char *out, size_t out_size, uint32_t t, long seq,
                       const uint8_t chunks[][64], const unsigned *lengths, unsigned count,
                       int omit)
{
    size_t used = (size_t)snprintf(out, out_size, "{\"t\":%u,\"seq\":%ld,\"chunks\":[", t, seq);
    bool first = true;
    for (unsigned i = 0; i < count; i++) {
        if ((int)i == omit) continue;
        used += (size_t)snprintf(out + used, out_size - used, "%s{\"i\":%u,\"at\":%u,\"hex\":\"",
                                 first ? "" : ",", i, i * 50u);
        for (unsigned b = 0; b < lengths[i]; b++)
            used += (size_t)snprintf(out + used, out_size - used, "%02X", chunks[i][b]);
        used += (size_t)snprintf(out + used, out_size - used, "\"}");
        first = false;
    }
    snprintf(out + used, out_size - used, "]}");
}

static uint32_t replay_vector(const char *id, uint32_t t, long seq, int mtu)
{
    const nav_golden_vector *vec = golden(id);
    if (vec == NULL) { printf("missing vector %s\n", id); failures++; return t; }
    static uint8_t chunks[64][64];
    unsigned lengths[64];
    unsigned count = fragment(vec->data, vec->len, mtu, chunks, lengths, 64);
    char line[8192];
    build_line(line, sizeof(line), t, seq, chunks, lengths, count, -1);
    nav_replay_panel_t panel;
    uint32_t now = nav_replay_line(line, 0, UINT32_MAX, false, &panel);
    return now == 0 ? t : now;
}

static void test_snapshot_with_lanes(void)
{
    nav_replay_reset(1000);
    uint32_t now = replay_vector("lanes_v2_compound", 1000, 1, 23);
    nav_replay_panel_t panel;
    nav_replay_panel(&panel, now);
    CHECK(panel.shown, "a snapshot carrying G12 shows the panel");
    CHECK(panel.session, "session present after a valid snapshot");
    CHECK(panel.count >= 2, "the compound vector carries several lanes");
    CHECK(panel.lanes.recommended[0] || panel.lanes.recommended[1],
          "the compound vector marks a recommended lane");
}

static void test_snapshot_without_lanes(void)
{
    nav_replay_reset(2000);
    uint32_t bearing = replay_vector("lanes_v2_compound", 2000, 1, 23);
    nav_replay_panel_t panel;
    nav_replay_panel(&panel, bearing);
    CHECK(panel.shown, "panel shown before the lane-free snapshot");

    uint32_t now = replay_vector("free", 2250, 2, 23);
    nav_replay_panel(&panel, now);
    CHECK(!panel.shown, "a fresh snapshot without lanes hides the panel at once");
    CHECK(strcmp(panel.reason, "no-lanes") == 0, "reason is no-lanes");
    CHECK(panel.session && panel.fresh, "the snapshot itself is fresh and connected");
}

static void test_silence(void)
{
    nav_replay_reset(3000);
    uint32_t now = replay_vector("lanes_v2_compound", 3000, 1, 23);
    nav_replay_panel_t panel;

    nav_replay_panel(&panel, now + 1000);
    CHECK(panel.shown, "the row survives a short silence");

    nav_replay_panel(&panel, now + NAV_PROTO_STALE_MS + 1);
    CHECK(!panel.shown, "silence past the stale deadline hides the panel");
    CHECK(strcmp(panel.reason, "stale") == 0, "reason is stale");

    nav_replay_panel(&panel, now + NAV_PROTO_CLEAR_MS + 1);
    CHECK(!panel.shown, "silence past the clear deadline keeps the panel hidden");
    CHECK(!panel.has_lanes, "the clear deadline wipes the lane group");
}

static void test_fragmented_snapshot(void)
{
    nav_replay_reset(4000);
    const nav_golden_vector *vec = golden("max_snapshot");
    CHECK(vec != NULL, "max_snapshot vector exists");
    if (vec == NULL) return;
    static uint8_t chunks[64][64];
    unsigned lengths[64];
    unsigned count = fragment(vec->data, vec->len, 23, chunks, lengths, 64);
    CHECK(count > 1, "max_snapshot splits into several chunks at MTU 23");

    uint32_t now = 4000;
    for (unsigned i = 0; i < count; i++) {
        now = 4000 + i * 50u;
        nav_replay_feed_chunk(chunks[i], lengths[i], now);
    }
    nav_replay_panel_t panel;
    nav_replay_panel(&panel, now);
    CHECK(panel.session, "all chunks together produce a valid snapshot");
}

static void test_skipped_chunk(void)
{
    nav_replay_reset(5000);
    const nav_golden_vector *vec = golden("max_snapshot");
    if (vec == NULL) return;
    static uint8_t chunks[64][64];
    unsigned lengths[64];
    unsigned count = fragment(vec->data, vec->len, 23, chunks, lengths, 64);
    if (count < 3) { printf("SKIP: vector too small for a skipped chunk\n"); return; }

    uint32_t before = nav_replay_fragment_resets();
    for (unsigned i = 0; i < count; i++) {
        if (i == 1) continue;
        nav_replay_feed_chunk(chunks[i], lengths[i], 5000 + i * 50u);
    }
    uint32_t after = nav_replay_fragment_resets();
    CHECK(after > before, "a skipped chunk resets the assembly");
}

static void test_late_chunk(void)
{
    nav_replay_reset(6000);
    const nav_golden_vector *vec = golden("max_snapshot");
    if (vec == NULL) return;
    static uint8_t chunks[64][64];
    unsigned lengths[64];
    unsigned count = fragment(vec->data, vec->len, 23, chunks, lengths, 64);
    if (count < 2) { printf("SKIP: vector too small for a late chunk\n"); return; }

    nav_replay_feed_chunk(chunks[0], lengths[0], 6000);
    uint32_t before = nav_replay_fragment_resets();
    nav_replay_feed_chunk(chunks[1], lengths[1], 6000 + NAV_PROTO_ASSEMBLY_TIMEOUT_MS + 1);
    uint32_t after = nav_replay_fragment_resets();
    CHECK(after > before, "a late chunk with a matching index resets the assembly");

    uint32_t restarted = nav_replay_fragment_resets();
    nav_replay_feed_chunk(chunks[0], lengths[0], 7000);
    CHECK(nav_replay_fragment_resets() == restarted,
          "chunk index 0 restarts the assembly without counting a reset");
}

int main(void)
{
    test_snapshot_with_lanes();
    test_snapshot_without_lanes();
    test_silence();
    test_fragmented_snapshot();
    test_skipped_chunk();
    test_late_chunk();

    if (failures == 0) { printf("PASS: nav replay windows\n"); return 0; }
    printf("FAIL: %d check(s)\n", failures);
    return 1;
}
