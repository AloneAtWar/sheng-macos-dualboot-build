/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host ASan/UBSan test for opt-in, board-agnostic BLE Stylus ADV discoverability
 * fixup (LE Meta Subevents 0x02 Legacy & 0x0D Extended), default-OFF guarantee,
 * SCAN_RSP name-learning cache, and qbt_receive() split-chunk H4 integration. */
#include "qbt_internal.h"
#include "qbt_ble_adv_fixup.h"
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

static const uint8_t kPenMacLe[6] = { 0x01, 0x40, 0x03, 0x04, 0x05, 0x02 };
static const uint8_t kRadioMacLe[6] = { 0x01, 0x70, 0x03, 0x04, 0x05, 0x02 };
static const uint8_t kOtherMacLe[6] = { 0x11, 0x22, 0x33, 0x44, 0x55, 0x66 };

static const qbt_stylus_adv_profile kTestProfiles[1] = {
    {
        .name = "Xiaomi Focus Pen",
        .appearance = 0x03c2u,
        .service_uuid16 = 0x1812u,
        .flags = 0x06u,
        .addr_type = QBT_STYLUS_ADDR_TYPE_ANY,
        .match_oui = {0u, 0u, 0u},
        .match_name = "Xiaomi Focus Pen",
    },
};

static void test_legacy_02_adv_ind_and_scan_rsp(void) {
  uint8_t in[64];
  const uint8_t raw_ad[6] = { 0x05, 0xff, 0x8f, 0x03, 0x01, 0x02 };
  in[0] = 0x3e;
  in[1] = (uint8_t)(2 + 10 + sizeof(raw_ad));
  in[2] = 0x02;
  in[3] = 0x01;
  in[4] = 0x00;
  in[5] = 0x00;
  memcpy(in + 6, kPenMacLe, 6);
  in[12] = (uint8_t)sizeof(raw_ad);
  memcpy(in + 13, raw_ad, sizeof(raw_ad));
  in[13 + sizeof(raw_ad)] = (uint8_t)0xc4;
  const unsigned in_len = 2u + in[1];

  qbt_stylus_adv_target target = { .has_mac = true, .profile_idx = 0 };
  memcpy(target.mac_le, kPenMacLe, 6);

  uint8_t out[260];
  unsigned out_len = 0;

  /* NULL/0 profiles must never rewrite anything. */
  CHECK(!qbt_ble_adv_fixup_event(in, in_len, out, sizeof(out), NULL, 0, &target, NULL, &out_len));

  CHECK(qbt_ble_adv_fixup_event(in, in_len, out, sizeof(out), kTestProfiles, 1, &target, NULL, &out_len));
  CHECK(out[0] == 0x3e && out[2] == 0x02 && out[3] == 0x01);
  CHECK(out[1] + 2u == out_len);
  CHECK(out[4] == 0x00 && out[5] == 0x00);
  CHECK(memcmp(out + 6, kPenMacLe, 6) == 0);
  CHECK(out[12] == 29u);
  const uint8_t expected_ad[29] = {
      0x02, 0x01, 0x06,
      0x03, 0x03, 0x12, 0x18,
      0x03, 0x19, 0xc2, 0x03,
      0x11, 0x09, 'X','i','a','o','m','i',' ','F','o','c','u','s',' ','P','e','n'
  };
  CHECK(memcmp(out + 13, expected_ad, sizeof(expected_ad)) == 0);
  CHECK(out[13 + 29] == 0xc4u);

  /* SCAN_RSP (0x04) */
  in[4] = 0x04;
  CHECK(qbt_ble_adv_fixup_event(in, in_len, out, sizeof(out), kTestProfiles, 1, &target, NULL, &out_len));
  CHECK(out[4] == 0x04 && out[12] == 26u);
  CHECK(out[13] == 0x11 && out[14] == 0x09);
  CHECK(out[13 + 26] == 0xc4u);

  /* Non-connectable ADV_NONCONN_IND (0x03) ignored */
  in[4] = 0x03;
  CHECK(!qbt_ble_adv_fixup_event(in, in_len, out, sizeof(out), kTestProfiles, 1, &target, NULL, &out_len));

  /* Unrelated MAC ignored */
  in[4] = 0x00;
  memcpy(in + 6, kOtherMacLe, 6);
  CHECK(!qbt_ble_adv_fixup_event(in, in_len, out, sizeof(out), kTestProfiles, 1, &target, NULL, &out_len));
}

static void test_extended_0d_multi_report(void) {
  uint8_t in[128];
  memset(in, 0, sizeof(in));
  in[0] = 0x3e;
  in[2] = 0x0d;
  in[3] = 0x02;

  unsigned off = 4;
  in[off + 0] = 0x13; in[off + 1] = 0x00;
  in[off + 2] = 0x01;
  memcpy(in + off + 3, kOtherMacLe, 6);
  in[off + 13] = 0xd0;
  in[off + 23] = 4;
  in[off + 24] = 0x03; in[off + 25] = 0x09; in[off + 26] = 'O'; in[off + 27] = 'K';
  off += 28;

  in[off + 0] = 0x13; in[off + 1] = 0x00;
  in[off + 2] = 0x00;
  memcpy(in + off + 3, kPenMacLe, 6);
  in[off + 9] = 0x01;
  in[off + 13] = 0xba;
  in[off + 23] = 3;
  in[off + 24] = 0x02; in[off + 25] = 0xff; in[off + 26] = 0x99;
  off += 27;

  in[1] = (uint8_t)(off - 2u);

  qbt_stylus_adv_target target = { .has_mac = true, .profile_idx = 0 };
  memcpy(target.mac_le, kPenMacLe, 6);

  uint8_t out[260];
  unsigned out_len = 0;
  CHECK(qbt_ble_adv_fixup_event(in, off, out, sizeof(out), kTestProfiles, 1, &target, NULL, &out_len));
  CHECK(out[0] == 0x3e && out[2] == 0x0d && out[3] == 0x02);
  CHECK(out[1] + 2u == out_len);
  CHECK(memcmp(out + 4, in + 4, 28) == 0);
  const unsigned r1 = 4u + 28u;
  CHECK(memcmp(out + r1, in + r1, 23) == 0);
  CHECK(out[r1 + 23] == 29u);
  CHECK(out[r1 + 24] == 0x02 && out[r1 + 25] == 0x01 && out[r1 + 26] == 0x06);
  CHECK(out_len == r1 + 24u + 29u);
}

static void test_scan_rsp_learning_and_truncation(void) {
  const qbt_stylus_adv_profile custom_profiles[2] = {
      kTestProfiles[0],
      {
          .name = "Xiaomi Focus Pen Pro Gen 3 LongName",
          .appearance = 0x03c2u,
          .service_uuid16 = 0x1812u,
          .flags = 0x06u,
          .addr_type = 0x00u,
          .match_oui = { 0x02, 0x05, 0x04 },
          .match_name = "MI_PEN_V3",
      },
  };

  const uint8_t raw_ad[11] = { 0x0a, 0x09, 'M','I','_','P','E','N','_','V','3' };
  uint8_t in[64];
  in[0] = 0x3e;
  in[1] = (uint8_t)(2 + 10 + sizeof(raw_ad));
  in[2] = 0x02; in[3] = 0x01; in[4] = 0x00; in[5] = 0x00;
  memcpy(in + 6, kPenMacLe, 6);
  in[12] = (uint8_t)sizeof(raw_ad);
  memcpy(in + 13, raw_ad, sizeof(raw_ad));
  in[13 + sizeof(raw_ad)] = 0xc0;

  qbt_stylus_adv_target no_dock = { .has_mac = false };
  qbt_stylus_adv_cache cache;
  memset(&cache, 0, sizeof(cache));
  uint8_t out[260];
  unsigned out_len = 0;
  CHECK(qbt_ble_adv_fixup_event(in, 2u + in[1], out, sizeof(out),
                                custom_profiles, 2, &no_dock, &cache, &out_len));
  CHECK(out[12] == 31u);
  CHECK(out[13 + 11] == 19u && out[13 + 12] == 0x08u);
  CHECK(memcmp(out + 13 + 13, "Xiaomi Focus Pen P", 18) == 0);

  /* SCAN_RSP name match learns radio MAC, then subsequent nameless ADV_IND rewrites. */
  qbt_stylus_adv_cache pen_cache;
  memset(&pen_cache, 0, sizeof(pen_cache));
  const uint8_t scan_rsp_ad[18] = {
      0x11, 0x09, 'X','i','a','o','m','i',' ','F','o','c','u','s',' ','P','e','n'
  };
  uint8_t sr[64];
  sr[0] = 0x3e; sr[1] = (uint8_t)(2 + 10 + sizeof(scan_rsp_ad));
  sr[2] = 0x02; sr[3] = 0x01; sr[4] = 0x04; sr[5] = 0x00;
  memcpy(sr + 6, kRadioMacLe, 6);
  sr[12] = (uint8_t)sizeof(scan_rsp_ad);
  memcpy(sr + 13, scan_rsp_ad, sizeof(scan_rsp_ad));
  sr[13 + sizeof(scan_rsp_ad)] = 0xd6;
  CHECK(qbt_ble_adv_fixup_event(sr, 2u + sr[1], out, sizeof(out),
                                kTestProfiles, 1, &no_dock, &pen_cache, &out_len));
  CHECK(out[12] == 26u);

  uint8_t adv[32];
  adv[0] = 0x3e; adv[1] = 12; adv[2] = 0x02; adv[3] = 0x01;
  adv[4] = 0x00; adv[5] = 0x00;
  memcpy(adv + 6, kRadioMacLe, 6);
  adv[12] = 0; adv[13] = 0xd6;
  CHECK(qbt_ble_adv_fixup_event(adv, 14u, out, sizeof(out),
                                kTestProfiles, 1, &no_dock, &pen_cache, &out_len));
  CHECK(out[12] == 29u && out[13] == 0x02 && out[14] == 0x01 && out[15] == 0x06);

  /* A random address must not reuse a public-address cache entry. */
  adv[5] = 1u;
  CHECK(!qbt_ble_adv_fixup_event(adv, 14u, out, sizeof(out),
                                 kTestProfiles, 1, &no_dock, &pen_cache, &out_len));

  /* Malformed truncated event fails safely. */
  CHECK(!qbt_ble_adv_fixup_event(in, 8u, out, sizeof(out),
                                 custom_profiles, 2, &no_dock, &cache, &out_len));
}

struct MockCtx {
  uint64_t time_ns;
  uint8_t rx_buf[2048];
  size_t rx_len;
  bool pen_known;
};
static void *m_alloc(void *c, size_t n) { (void)c; return calloc(1, n); }
static void m_free(void *c, void *p, size_t n) { (void)c; (void)n; free(p); }
static uint64_t m_now(void *c) { return ((struct MockCtx *)c)->time_ns; }
static size_t m_uart_write(void *c, const uint8_t *p, size_t n) { (void)c; (void)p; return n; }
static bool m_uart_drained(void *c) { (void)c; return true; }
static int m_uart_speed(void *c, uint32_t b) { (void)c; (void)b; return 0; }
static int m_uart_flow(void *c, bool e) { (void)c; (void)e; return 0; }
static int m_clock(void *c, bool e) { (void)c; (void)e; return 0; }
static void m_pump(void *c) { (void)c; }
static void m_wait(void *c, uint64_t t) { ((struct MockCtx *)c)->time_ns = t; }
static size_t m_receive(void *c, const uint8_t *p, size_t n) {
  struct MockCtx *m = (struct MockCtx *)c;
  if (m->rx_len + n > sizeof(m->rx_buf)) return 0;
  memcpy(m->rx_buf + m->rx_len, p, n);
  m->rx_len += n;
  return n;
}
static int m_fw_get(void *c, const char *n, const uint8_t **d, size_t *s) {
  (void)c; (void)n; (void)d; (void)s; return -ENOENT;
}
static void m_fw_put(void *c, const uint8_t *d, size_t s) { (void)c; (void)d; (void)s; }

static int mock_stylus_target(void *ctx, uint8_t mac_le[6], uint32_t *profile_idx) {
  struct MockCtx *m = (struct MockCtx *)ctx;
  if (!m->pen_known) return 0;
  memcpy(mac_le, kPenMacLe, 6);
  *profile_idx = 0;
  return 1;
}

static void test_qbt_default_off_and_opt_in(void) {
  struct MockCtx ctx;
  memset(&ctx, 0, sizeof(ctx));
  ctx.pen_known = true;

  struct qbt_platform plat = {
      .context = &ctx,
      .allocate = m_alloc, .release = m_free, .now_ns = m_now,
      .uart_write = m_uart_write, .uart_drained = m_uart_drained,
      .uart_speed = m_uart_speed, .uart_flow = m_uart_flow,
      .clock = m_clock, .pump = m_pump, .wait_until = m_wait,
      .receive = m_receive, .firmware_get = m_fw_get, .firmware_put = m_fw_put,
  };
  struct qbt *q = qbt_create(&plat);
  CHECK(q != NULL);
  q->info.state = 2;
  qbt_set_service(q, true);

  uint8_t h4[40];
  memset(h4, 0, sizeof(h4));
  h4[0] = 0x04; h4[1] = 0x3e; h4[2] = 2u + 24u + 2u;
  h4[3] = 0x0d; h4[4] = 0x01;
  h4[5] = 0x13; h4[6] = 0x00; h4[7] = 0x00;
  memcpy(h4 + 8, kPenMacLe, 6);
  h4[28] = 2u; h4[29] = 0x01; h4[30] = 0xff;
  const size_t total = 31u;

  /* 1. Default OFF: without qbt_set_stylus_adv_config(), packet passes verbatim. */
  CHECK(qbt_receive(q, h4, total) == total);
  CHECK(ctx.rx_len == total && memcmp(ctx.rx_buf, h4, total) == 0);
  struct qbt_stats st;
  qbt_get_stats(q, &st);
  CHECK(st.stylus_adv_rewrites == 0u);

  /* 2. Opt-in enabled: split-chunk H4 stream rewrites matching report. */
  ctx.rx_len = 0;
  qbt_set_stylus_adv_config(q, kTestProfiles, 1u, mock_stylus_target, &ctx);
  for (size_t off = 0; off < total; off += 3u) {
    size_t chunk = total - off < 3u ? total - off : 3u;
    CHECK(qbt_receive(q, h4 + off, chunk) == chunk);
  }
  CHECK(ctx.rx_len == 1u + 2u + 2u + 24u + 29u);
  CHECK(ctx.rx_buf[0] == 0x04 && ctx.rx_buf[1] == 0x3e);
  CHECK(ctx.rx_buf[2] == 2u + 24u + 29u);
  CHECK(ctx.rx_buf[28] == 29u);
  CHECK(ctx.rx_buf[29] == 0x02 && ctx.rx_buf[30] == 0x01 && ctx.rx_buf[31] == 0x06);

  qbt_get_stats(q, &st);
  CHECK(st.stylus_adv_rewrites == 1u);
  CHECK(st.discovery.le_extended_reports == 2u);

  /* 3. ACL packet (0x02) passes through untouched. */
  ctx.rx_len = 0;
  const uint8_t acl[8] = { 0x02, 0x40, 0x20, 0x03, 0x00, 0xaa, 0xbb, 0xcc };
  CHECK(qbt_receive(q, acl, sizeof(acl)) == sizeof(acl));
  CHECK(ctx.rx_len == sizeof(acl) && memcmp(ctx.rx_buf, acl, sizeof(acl)) == 0);

  qbt_destroy(q);
}

static void test_name_length_and_anonymous_addresses(void) {
  char name[256];
  uint8_t out[300];
  memset(name, 'p', sizeof(name));
  name[255] = 0;
  qbt_stylus_adv_profile p = {.name = name, .addr_type = QBT_STYLUS_ADDR_TYPE_ANY};
  CHECK(qbt_adv_build_payload(&p, true, out, sizeof(out)) == 256u);
  CHECK(out[0] == 255u && out[1] == 0x08u && !memcmp(out + 2, name, 254));
  name[254] = 0;
  CHECK(qbt_adv_build_payload(&p, true, out, sizeof(out)) == 256u);
  CHECK(out[0] == 255u && out[1] == 0x09u);

  qbt_stylus_adv_cache cache = {0};
  qbt_stylus_adv_target target = {.has_mac = true};
  memcpy(target.mac_le, kPenMacLe, 6);
  CHECK(!qbt_adv_match_profile(&p, 1, &target, &cache, 0xffu, kPenMacLe, NULL, 0));
  CHECK(qbt_adv_match_profile(&p, 1, &target, &cache, 0, kPenMacLe, NULL, 0) == &p);
  p.match_oui[0] = 2; p.match_oui[1] = 5; p.match_oui[2] = 4;
  CHECK(!qbt_adv_match_profile(&p, 1, NULL, &cache, 0xffu, kPenMacLe, NULL, 0));
  CHECK(qbt_adv_match_profile(&p, 1, NULL, &cache, 1, kPenMacLe, NULL, 0) == &p);
  const uint8_t ad[] = {2, 0x09, 'P'};
  p.match_name = "P";
  CHECK(!qbt_adv_match_profile(&p, 1, NULL, &cache, 0xffu, kPenMacLe, ad, sizeof(ad)));
  memset(p.match_oui, 0, sizeof(p.match_oui));
  CHECK(qbt_adv_match_profile(&p, 1, NULL, &cache, 0xffu, kPenMacLe, ad, sizeof(ad)) == &p);
  CHECK(!qbt_adv_match_profile(&p, 1, NULL, &cache, 0xffu, kPenMacLe, NULL, 0));
}

int main(void) {
  test_name_length_and_anonymous_addresses();
  test_legacy_02_adv_ind_and_scan_rsp();
  test_extended_0d_multi_report();
  test_scan_rsp_learning_and_truncation();
  test_qbt_default_off_and_opt_in();
  printf("PASS ble_adv_fixup_test (%d checks)\n", g_checks);
  return 0;
}
