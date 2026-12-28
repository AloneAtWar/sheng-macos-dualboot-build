/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host ASan/UBSan test for the opt-in floor on HCI_LE_Remote_Connection_Parameter_Request
 * (0x3E/0x06) intervals: pure clamping, Core Spec bounds, the supervision timeout invariant
 * and the qbt_receive() forward path. Controller and host are simulated on the build host;
 * nothing here observes target hardware and no frame carries a device identity. */
#include "qbt_internal.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_checks = 0;
#define CHECK(cond)                                                               \
  do {                                                                            \
    g_checks++;                                                                   \
    if (!(cond)) {                                                                \
      fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);             \
      exit(1);                                                                    \
    }                                                                             \
  } while (0)

struct MockUart {
  uint64_t time_ns;
  uint8_t tx_buf[4096];
  size_t tx_len;
  uint8_t rx_buf[4096];
  size_t rx_len;
};

static void *m_alloc(void *ctx, size_t n) { (void)ctx; return calloc(1, n); }
static void m_free(void *ctx, void *p, size_t n) { (void)ctx; (void)n; free(p); }
static uint64_t m_now(void *ctx) { return ((struct MockUart *)ctx)->time_ns; }
static size_t m_uart_write(void *ctx, const uint8_t *p, size_t n) {
  struct MockUart *u = (struct MockUart *)ctx;
  if (u->tx_len + n > sizeof(u->tx_buf)) return 0;
  memcpy(u->tx_buf + u->tx_len, p, n);
  u->tx_len += n;
  return n;
}
static bool m_uart_drained(void *ctx) { (void)ctx; return true; }
static int m_uart_speed(void *ctx, uint32_t b) { (void)ctx; (void)b; return 0; }
static int m_uart_flow(void *ctx, bool en) { (void)ctx; (void)en; return 0; }
static int m_clock(void *ctx, bool en) { (void)ctx; (void)en; return 0; }
static void m_pump(void *ctx) { (void)ctx; }
static void m_wait(void *ctx, uint64_t t) { ((struct MockUart *)ctx)->time_ns = t; }
static size_t m_receive(void *ctx, const uint8_t *p, size_t n) {
  struct MockUart *u = (struct MockUart *)ctx;
  if (u->rx_len + n > sizeof(u->rx_buf)) return 0;
  memcpy(u->rx_buf + u->rx_len, p, n);
  u->rx_len += n;
  return n;
}
static int m_fw_get(void *ctx, const char *name, const uint8_t **d, size_t *s) {
  (void)ctx; (void)name; (void)d; (void)s; return -ENOENT;
}
static void m_fw_put(void *ctx, const uint8_t *d, size_t s) { (void)ctx; (void)d; (void)s; }

static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | ((uint16_t)p[1] << 8)); }
static void wr16(uint8_t *p, unsigned v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }

/* H4-stripped HCI_LE_Remote_Connection_Parameter_Request:
 * [0x3E, 0x0B, 0x06, handle(2), Interval_Min(2), Interval_Max(2), Max_Latency(2), Timeout(2)].
 * The 13-byte buffer is exact so that ASan flags any read past the event. */
static void build_request(uint8_t *e, unsigned handle, unsigned ivl_min, unsigned ivl_max,
                          unsigned latency, unsigned timeout) {
  memset(e, 0, 13);
  e[0] = 0x3e; e[1] = 0x0b; e[2] = 0x06;
  wr16(e + 3, handle); wr16(e + 5, ivl_min); wr16(e + 7, ivl_max);
  wr16(e + 9, latency); wr16(e + 11, timeout);
}
/* Vol 4 Part E 7.8.31: 4 * Timeout > (1 + Max_Latency) * Interval_Max. Returns the margin, which
 * must stay positive for a rewritten request. */
static unsigned margin(const uint8_t *e) { return 4u * rd16(e + 11) - (1u + rd16(e + 9)) * rd16(e + 7); }
static struct qbt *ready_core(struct MockUart *u) {
  memset(u, 0, sizeof(*u));
  struct qbt_platform ops = {
    u, m_alloc, m_free, m_now, m_uart_write, m_uart_drained,
    m_uart_speed, m_uart_flow, m_clock, m_pump, m_wait, m_receive,
    m_fw_get, m_fw_put, NULL, NULL
  };
  struct qbt *q = qbt_create(&ops);
  CHECK(q != NULL);
  q->info.state = 2; /* ready */
  qbt_set_service(q, true);
  return q;
}

/* (a) 0 disables; floors 1..5 sanitize to 0x0006, which no valid request undercuts. */
static void test_disabled_and_sanitize_low(void) {
  uint8_t e[13], orig[13];
  build_request(e, 0x0001, 6, 8, 5, 500);
  memcpy(orig, e, sizeof(e));
  CHECK(!qbt_clamp_le_remote_conn_param_req(e, 13, 0));
  CHECK(!memcmp(e, orig, sizeof(e)));
  for (unsigned f = 1; f <= 5; f++) {
    CHECK(!qbt_clamp_le_remote_conn_param_req(e, 13, (uint16_t)f));
    CHECK(!memcmp(e, orig, sizeof(e)));
  }
  CHECK(!qbt_clamp_le_remote_conn_param_req(NULL, 13, 12));
  CHECK(!qbt_clamp_le_remote_conn_param_req(NULL, 13, 0));
}

/* (b) The 7.5-10 ms request of the deadlock: 6..8 becomes 12..12, latency and timeout stay. */
static void test_below_floor(void) {
  uint8_t e[13];
  build_request(e, 0x0abc, 6, 8, 5, 500);
  CHECK(qbt_clamp_le_remote_conn_param_req(e, 13, 12));
  CHECK(e[0] == 0x3e && e[1] == 0x0b && e[2] == 0x06);
  CHECK(rd16(e + 3) == 0x0abc); /* Connection_Handle untouched */
  CHECK(rd16(e + 5) == 12 && rd16(e + 7) == 12);
  CHECK(rd16(e + 9) == 5 && rd16(e + 11) == 500);
  CHECK(margin(e) == 2000u - 6u * 12u);
  /* Re-applying the floor changes nothing further. */
  CHECK(!qbt_clamp_le_remote_conn_param_req(e, 13, 12));
  CHECK(rd16(e + 5) == 12 && rd16(e + 7) == 12);
}

/* (c) Only the minimum moves when the maximum already reaches the floor. */
static void test_partially_below_floor(void) {
  uint8_t e[13];
  build_request(e, 1, 8, 16, 0, 100);
  CHECK(qbt_clamp_le_remote_conn_param_req(e, 13, 12));
  CHECK(rd16(e + 5) == 12 && rd16(e + 7) == 16);
  CHECK(rd16(e + 9) == 0 && rd16(e + 11) == 100);
  build_request(e, 1, 6, 12, 0, 100);
  CHECK(qbt_clamp_le_remote_conn_param_req(e, 13, 12));
  CHECK(rd16(e + 5) == 12 && rd16(e + 7) == 12);
}

/* (d) Requests at or above the floor are untouched, even when their timeout is not our business. */
static void test_at_or_above_floor(void) {
  const unsigned cases[][4] = { {12, 12, 0, 500}, {76, 84, 1, 500}, {13, 84, 499, 10}, {6, 8, 0, 10} };
  const uint16_t floors[] = { 12, 12, 12, 6 };
  for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
    uint8_t e[13], orig[13];
    build_request(e, 1, cases[i][0], cases[i][1], cases[i][2], cases[i][3]);
    memcpy(orig, e, sizeof(e));
    CHECK(!qbt_clamp_le_remote_conn_param_req(e, 13, floors[i]));
    CHECK(!memcmp(e, orig, sizeof(e)));
  }
}

/* (e) A timeout too short for the raised interval is raised just enough. */
static void test_tiny_timeout(void) {
  uint8_t e[13];
  build_request(e, 1, 6, 8, 10, 10);
  CHECK(qbt_clamp_le_remote_conn_param_req(e, 13, 12));
  CHECK(rd16(e + 5) == 12 && rd16(e + 7) == 12 && rd16(e + 9) == 10);
  CHECK(rd16(e + 11) == 34); /* (1 + 10) * 12 / 4 + 1 */
  CHECK(margin(e) == 4);
  /* A timeout that already satisfies the invariant is left alone, even at the 0x000A minimum. */
  build_request(e, 1, 6, 8, 0, 10);
  CHECK(qbt_clamp_le_remote_conn_param_req(e, 13, 12));
  CHECK(rd16(e + 9) == 0 && rd16(e + 11) == 0x000a);
  CHECK(margin(e) == 40u - 12u);
  build_request(e, 1, 6, 8, 3, 10);
  CHECK(qbt_clamp_le_remote_conn_param_req(e, 13, 12));
  CHECK(rd16(e + 11) == 13 && margin(e) == 4);
  /* Equality does not satisfy the strict invariant: 4 * 10 == (1 + 1) * 20 needs 11. */
  build_request(e, 1, 6, 20, 1, 10);
  CHECK(qbt_clamp_le_remote_conn_param_req(e, 13, 12));
  CHECK(rd16(e + 5) == 12 && rd16(e + 7) == 20 && rd16(e + 9) == 1 && rd16(e + 11) == 11);
  CHECK(margin(e) == 4);
}

/* (f) No valid timeout covers latency 0x01F3 at Interval_Max 0x0C80: keep 0x0C80 and the largest
 * latency it does cover. */
static void test_extreme_latency_high_floor(void) {
  uint8_t e[13];
  build_request(e, 1, 6, 8, 0x01f3, 500);
  CHECK(qbt_clamp_le_remote_conn_param_req(e, 13, 0x0c80));
  CHECK(rd16(e + 5) == 0x0c80 && rd16(e + 7) == 0x0c80 && rd16(e + 11) == 0x0c80);
  CHECK(rd16(e + 9) == 2); /* 3 * 0x0C80 < 4 * 0x0C80; 4 * 0x0C80 is not */
  CHECK(margin(e) == 0x0c80);
  CHECK(4u * 0x0c80u <= (2u + rd16(e + 9)) * rd16(e + 7)); /* one more latency would violate */
  /* An already maximal timeout still needs the latency reduced. */
  build_request(e, 1, 6, 8, 0x01f3, 0x0c80);
  CHECK(qbt_clamp_le_remote_conn_param_req(e, 13, 0x0c80));
  CHECK(rd16(e + 9) == 2 && rd16(e + 11) == 0x0c80);
  /* A smaller Interval_Max keeps more of the latency: 7 * 1600 < 12800; 8 * 1600 is not. */
  build_request(e, 1, 6, 1600, 0x01f3, 500);
  CHECK(qbt_clamp_le_remote_conn_param_req(e, 13, 1600));
  CHECK(rd16(e + 5) == 1600 && rd16(e + 7) == 1600);
  CHECK(rd16(e + 9) == 6 && rd16(e + 11) == 0x0c80);
  CHECK(margin(e) == 12800u - 7u * 1600u);
  /* The latency survives whenever a valid timeout can cover it. */
  build_request(e, 1, 6, 8, 0x01f3, 500);
  CHECK(qbt_clamp_le_remote_conn_param_req(e, 13, 12));
  CHECK(rd16(e + 5) == 12 && rd16(e + 7) == 12 && rd16(e + 9) == 0x01f3 && rd16(e + 11) == 1501);
  CHECK(margin(e) == 4);
}

/* (g) Floors above 0x0C80 sanitize to 0x0C80; the setter sanitizes the same way and tolerates NULL. */
static void test_sanitize_high_and_setter(void) {
  const uint16_t high[] = { 0x0c81, 0xffff };
  for (size_t i = 0; i < sizeof(high) / sizeof(high[0]); i++) {
    uint8_t e[13];
    build_request(e, 1, 76, 84, 1, 500);
    CHECK(qbt_clamp_le_remote_conn_param_req(e, 13, high[i]));
    CHECK(rd16(e + 5) == 0x0c80 && rd16(e + 7) == 0x0c80 && rd16(e + 9) == 1 && rd16(e + 11) == 1601);
    CHECK(margin(e) == 4);
  }
  struct MockUart u;
  struct qbt *q = ready_core(&u);
  CHECK(q->le_conn_param_min_interval == 0); /* default off */
  qbt_set_le_conn_param_min_interval(q, 3);
  CHECK(q->le_conn_param_min_interval == 6);
  qbt_set_le_conn_param_min_interval(q, 0xffff);
  CHECK(q->le_conn_param_min_interval == 0x0c80);
  qbt_set_le_conn_param_min_interval(q, 12);
  CHECK(q->le_conn_param_min_interval == 12);
  qbt_set_le_conn_param_min_interval(q, 0);
  CHECK(q->le_conn_param_min_interval == 0);
  CHECK(q->stats.le_conn_param_clamps == 0); /* configuring never counts as a clamp */
  qbt_set_le_conn_param_min_interval(NULL, 12); /* safe no-op */
  qbt_destroy(q);
}

/* (h) Anything that is not a well-formed request is left alone. */
static void test_malformed(void) {
  uint8_t base[13], e[13], orig[13];
  build_request(base, 1, 6, 8, 5, 500);

  const size_t lens[] = { 0, 1, 12, 14, 255 };
  for (size_t i = 0; i < sizeof(lens) / sizeof(lens[0]); i++) {
    memcpy(e, base, sizeof(e));
    CHECK(!qbt_clamp_le_remote_conn_param_req(e, lens[i], 12));
    CHECK(!memcmp(e, base, sizeof(e)));
  }

  /* Other event codes, a wrong Parameter_Total_Length and other LE subevents. */
  const struct { unsigned at, value; } header[] = {
    { 0, 0x0e }, { 0, 0x3f },
    { 1, 0x0a }, { 1, 0x0c },
    { 2, 0x03 }, { 2, 0x04 }, { 2, 0x0c }, { 2, 0x0d },
  };
  for (size_t i = 0; i < sizeof(header) / sizeof(header[0]); i++) {
    memcpy(e, base, sizeof(e)); e[header[i].at] = (uint8_t)header[i].value;
    memcpy(orig, e, sizeof(e));
    CHECK(!qbt_clamp_le_remote_conn_param_req(e, 13, 12));
    CHECK(!memcmp(e, orig, sizeof(e)));
  }

  /* Core Spec bounds on every field. */
  const struct { unsigned at, value; } bounds[] = {
    { 5, 0 }, { 5, 5 },             /* Interval_Min < 0x0006 */
    { 7, 0x0c81 }, { 7, 0xffff },   /* Interval_Max > 0x0C80 */
    { 9, 0x01f4 }, { 9, 0xffff },   /* Max_Latency > 0x01F3 */
    { 11, 0 }, { 11, 9 },           /* Timeout < 0x000A */
    { 11, 0x0c81 }, { 11, 0xffff }, /* Timeout > 0x0C80 */
  };
  for (size_t i = 0; i < sizeof(bounds) / sizeof(bounds[0]); i++) {
    memcpy(e, base, sizeof(e)); wr16(e + bounds[i].at, bounds[i].value);
    memcpy(orig, e, sizeof(e));
    CHECK(!qbt_clamp_le_remote_conn_param_req(e, 13, 12));
    CHECK(!memcmp(e, orig, sizeof(e)));
  }

  /* Interval_Min above Interval_Max: below the floor (8 over 6, 6 over 5) so the clamp itself
   * would fire, and above it. */
  const unsigned inverted[][2] = { {8, 6}, {6, 5}, {16, 8}, {76, 40} };
  for (size_t i = 0; i < sizeof(inverted) / sizeof(inverted[0]); i++) {
    build_request(e, 1, inverted[i][0], inverted[i][1], 5, 500);
    memcpy(orig, e, sizeof(e));
    CHECK(!qbt_clamp_le_remote_conn_param_req(e, 13, 12));
    CHECK(!memcmp(e, orig, sizeof(e)));
  }

  /* Interval_Max at its limit is valid and stays; latency and timeout follow instead. */
  build_request(e, 1, 6, 0x0c80, 5, 500);
  CHECK(qbt_clamp_le_remote_conn_param_req(e, 13, 12));
  CHECK(rd16(e + 5) == 12 && rd16(e + 7) == 0x0c80);
  CHECK(rd16(e + 9) == 2 && rd16(e + 11) == 0x0c80);
  CHECK(margin(e) == 0x0c80);
}

/* (i) The full H4 receive path: the host receives the rewritten request, the counter follows the
 * floor, and unrelated traffic stays byte-for-byte identical. */
static void test_receive_forward_path(void) {
  struct MockUart u;
  struct qbt *q = ready_core(&u);
  struct qbt_stats stats;
  /* The controller asks for 7.5-10 ms, latency 5, 5 s supervision timeout on handle 1. */
  const uint8_t h4_request[14] = { 0x04, 0x3e, 0x0b, 0x06, 0x01, 0x00, 6, 0, 8, 0, 5, 0, 0xf4, 0x01 };
  const uint8_t h4_clamped[14] = { 0x04, 0x3e, 0x0b, 0x06, 0x01, 0x00, 12, 0, 12, 0, 5, 0, 0xf4, 0x01 };

  /* Default: off. The request reaches the host exactly as sent and nothing is counted. */
  CHECK(qbt_receive(q, h4_request, sizeof(h4_request)) == sizeof(h4_request));
  CHECK(u.rx_len == sizeof(h4_request) && !memcmp(u.rx_buf, h4_request, sizeof(h4_request)));
  qbt_get_stats(q, &stats);
  CHECK(stats.le_conn_param_clamps == 0);

  qbt_set_le_conn_param_min_interval(q, 12);
  u.rx_len = 0;
  CHECK(qbt_receive(q, h4_request, sizeof(h4_request)) == sizeof(h4_request));
  CHECK(u.rx_len == sizeof(h4_clamped) && !memcmp(u.rx_buf, h4_clamped, sizeof(h4_clamped)));
  qbt_get_stats(q, &stats);
  CHECK(stats.le_conn_param_clamps == 1 && q->stats.le_conn_param_clamps == 1);
  /* The parser's own copy keeps the controller's bytes for tracing. */
  CHECK(q->event_length == 13 && !memcmp(q->event, h4_request + 1, 13));
  CHECK(rd16(q->event + 5) == 6 && rd16(q->event + 7) == 8);

  /* H4 delivery split one byte per call. */
  u.rx_len = 0;
  for (size_t i = 0; i < sizeof(h4_request); i++) CHECK(qbt_receive(q, h4_request + i, 1) == 1);
  CHECK(u.rx_len == sizeof(h4_clamped) && !memcmp(u.rx_buf, h4_clamped, sizeof(h4_clamped)));
  CHECK(q->stats.le_conn_param_clamps == 2);

  /* Two requests in one read. */
  uint8_t pair[2 * sizeof(h4_request)], expected[2 * sizeof(h4_clamped)];
  memcpy(pair, h4_request, sizeof(h4_request));
  memcpy(pair + sizeof(h4_request), h4_request, sizeof(h4_request));
  memcpy(expected, h4_clamped, sizeof(h4_clamped));
  memcpy(expected + sizeof(h4_clamped), h4_clamped, sizeof(h4_clamped));
  u.rx_len = 0;
  CHECK(qbt_receive(q, pair, sizeof(pair)) == sizeof(pair));
  CHECK(u.rx_len == sizeof(expected) && !memcmp(u.rx_buf, expected, sizeof(expected)));
  CHECK(q->stats.le_conn_param_clamps == 4);

  /* Unrelated traffic while the floor is on: Command Complete for the host's 0x2020 reply, an LE
   * Advertising Report (zero address), LE Connection Update Complete, a 13-byte LE event with the
   * same Parameter_Total_Length but another subevent, and an ACL packet. */
  const uint8_t command_complete[7] = { 0x04, 0x0e, 0x04, 0x01, 0x20, 0x20, 0x00 };
  const uint8_t advertising_report[15] = { 0x04, 0x3e, 0x0c, 0x02, 0x01, 0x00, 0x00, 0x00,
                                           0, 0, 0, 0, 0, 0, 0 };
  const uint8_t connection_update[13] = { 0x04, 0x3e, 0x0a, 0x03, 0x00, 0x01, 0x00, 12, 0, 0, 0, 0xf4, 0x01 };
  const uint8_t other_subevent[14] = { 0x04, 0x3e, 0x0b, 0x04, 0x01, 0x00, 0x00, 0, 0, 0, 0, 0, 0, 0 };
  const uint8_t acl[9] = { 0x02, 0x01, 0x00, 0x04, 0x00, 0x01, 0x02, 0x03, 0x04 };
  const uint8_t *const untouched[] = { command_complete, advertising_report, connection_update,
                                       other_subevent, acl };
  const size_t lengths[] = { sizeof(command_complete), sizeof(advertising_report),
                             sizeof(connection_update), sizeof(other_subevent), sizeof(acl) };
  for (size_t i = 0; i < sizeof(untouched) / sizeof(untouched[0]); i++) {
    u.rx_len = 0;
    CHECK(qbt_receive(q, untouched[i], lengths[i]) == lengths[i]);
    CHECK(u.rx_len == lengths[i] && !memcmp(u.rx_buf, untouched[i], lengths[i]));
  }
  CHECK(q->stats.le_conn_param_clamps == 4);

  /* Disabled through the service: nothing is forwarded, so nothing is rewritten or counted. */
  qbt_set_service(q, false);
  u.rx_len = 0;
  CHECK(qbt_receive(q, h4_request, sizeof(h4_request)) == sizeof(h4_request));
  CHECK(u.rx_len == 0 && q->stats.le_conn_param_clamps == 4);
  qbt_set_service(q, true);

  /* Disabling the floor stops the rewrites; a floor sanitized to 0x0006 never clamps. */
  qbt_set_le_conn_param_min_interval(q, 0);
  u.rx_len = 0;
  CHECK(qbt_receive(q, h4_request, sizeof(h4_request)) == sizeof(h4_request));
  CHECK(u.rx_len == sizeof(h4_request) && !memcmp(u.rx_buf, h4_request, sizeof(h4_request)));
  CHECK(q->stats.le_conn_param_clamps == 4);
  qbt_set_le_conn_param_min_interval(q, 4);
  CHECK(q->le_conn_param_min_interval == 6);
  u.rx_len = 0;
  CHECK(qbt_receive(q, h4_request, sizeof(h4_request)) == sizeof(h4_request));
  CHECK(u.rx_len == sizeof(h4_request) && !memcmp(u.rx_buf, h4_request, sizeof(h4_request)));
  CHECK(q->stats.le_conn_param_clamps == 4);

  /* A floor above 0x0C80 is sanitized to 0x0C80 and lifts a 95-105 ms request all the way. */
  const uint8_t h4_slow[14] = { 0x04, 0x3e, 0x0b, 0x06, 0x01, 0x00, 76, 0, 84, 0, 1, 0, 0xf4, 0x01 };
  const uint8_t h4_slow_clamped[14] = { 0x04, 0x3e, 0x0b, 0x06, 0x01, 0x00, 0x80, 0x0c, 0x80, 0x0c, 1, 0, 0x41, 0x06 };
  qbt_set_le_conn_param_min_interval(q, 0xffff);
  CHECK(q->le_conn_param_min_interval == 0x0c80);
  u.rx_len = 0;
  CHECK(qbt_receive(q, h4_slow, sizeof(h4_slow)) == sizeof(h4_slow));
  CHECK(u.rx_len == sizeof(h4_slow_clamped) && !memcmp(u.rx_buf, h4_slow_clamped, sizeof(h4_slow_clamped)));
  qbt_get_stats(q, &stats);
  CHECK(stats.le_conn_param_clamps == 5 && q->stats.le_conn_param_clamps == 5);

  qbt_destroy(q);
}

int main(void) {
  test_disabled_and_sanitize_low();
  test_below_floor();
  test_partially_below_floor();
  test_at_or_above_floor();
  test_tiny_timeout();
  test_extreme_latency_high_floor();
  test_sanitize_high_and_setter();
  test_malformed();
  test_receive_forward_path();
  printf("PASS: qbt le_conn_param_test (%d checks)\n", g_checks);
  return 0;
}
