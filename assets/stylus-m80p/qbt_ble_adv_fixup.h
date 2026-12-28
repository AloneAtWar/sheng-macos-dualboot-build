/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Pure-C, board-agnostic BLE Advertising Report (LE Meta Subevents 0x02 & 0x0D)
 * discoverability fixup engine for styluses whose raw advertising packets omit
 * standard AD fields (Flags 0x01, HID UUID 0x1812, Appearance, Local Name 0x09)
 * required by macOS System Settings -> Bluetooth.
 *
 * Default OFF: does nothing unless a board explicitly registers a profile table
 * via qbt_set_stylus_adv_config(). Zero board-specific identifiers live here.
 *
 * Supports two complementary matching paths when enabled:
 *   1. Exact 6-byte MAC from an optional board dock callback.
 *   2. Profile-driven raw AD local-name prefix match (and optional OUI filter)
 *      with automatic 4-slot MAC learning so a match on SCAN_RSP immediately
 *      enables rewriting of subsequent nameless ADV_IND packets from that pen.
 *
 * Zero OS/XNU dependencies: shared between qbt_core.c and host ASan tests. */
#ifndef QBT_BLE_ADV_FIXUP_H
#define QBT_BLE_ADV_FIXUP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define QBT_STYLUS_ADDR_TYPE_ANY 0xffu
#define QBT_STYLUS_CACHE_SLOTS 4u

/*
 * Board-supplied BLE Stylus Advertising Profile.
 *
 * Board drivers define a static const array of qbt_stylus_adv_profile entries
 * and register it with qbt_set_stylus_adv_config().
 */
typedef struct {
    const char *name;        /* Local Name exposed to host Bluetooth UI */
    uint16_t appearance;     /* AD Type 0x19 Appearance (e.g. 0x03C2 HID Pointing/Mouse) */
    uint16_t service_uuid16; /* AD Type 0x03 Complete 16-bit Service UUID (e.g. 0x1812 HID) */
    uint8_t flags;           /* AD Type 0x01 Flags (0x06 = LE General Discoverable | BR/EDR Not Supported) */
    uint8_t addr_type;       /* Expected HCI Address_Type, or QBT_STYLUS_ADDR_TYPE_ANY (0xFF) */
    uint8_t match_oui[3];    /* Optional 3-byte display-order OUI filter; {0,0,0} = disabled */
    const char *match_name;  /* Optional raw AD local name prefix filter (works without dock MAC) */
} qbt_stylus_adv_profile;

typedef struct {
    bool has_mac;
    uint8_t mac_le[6];    /* 6-byte BD_ADDR in HCI little-endian wire order */
    uint32_t profile_idx; /* Index into profiles[] when has_mac is true */
} qbt_stylus_adv_target;

typedef struct {
    bool valid;
    uint8_t addr_type;
    uint8_t mac_le[6];
    uint32_t profile_idx;
} qbt_stylus_adv_cache_entry;

typedef struct {
    qbt_stylus_adv_cache_entry entries[QBT_STYLUS_CACHE_SLOTS];
    unsigned next_slot;
} qbt_stylus_adv_cache;

static inline unsigned qbt_adv_cstrlen(const char *s) {
    unsigned n = 0;
    if (!s) return 0;
    while (s[n] != '\0') ++n;
    return n;
}

static inline bool qbt_adv_eq(const uint8_t *a, const uint8_t *b, unsigned n) {
    for (unsigned i = 0; i < n; ++i) {
        if (a[i] != b[i]) return false;
    }
    return true;
}

static inline void qbt_adv_copy(uint8_t *dst, const uint8_t *src, unsigned n) {
    for (unsigned i = 0; i < n; ++i) dst[i] = src[i];
}

static inline bool qbt_adv_oui_enabled(const uint8_t oui[3]) {
    return (oui[0] | oui[1] | oui[2]) != 0u;
}

static inline bool qbt_adv_oui_matches_le(const uint8_t addr_le[6], const uint8_t oui[3]) {
    /* Display order OUI[0..2] lives at addr_le[5], addr_le[4], addr_le[3]. */
    return addr_le[5] == oui[0] && addr_le[4] == oui[1] && addr_le[3] == oui[2];
}

static inline bool qbt_adv_data_has_name_prefix(const uint8_t *ad, unsigned ad_len, const char *prefix) {
    const unsigned prefix_len = qbt_adv_cstrlen(prefix);
    if (!prefix_len || !ad) return false;
    unsigned off = 0;
    while (off < ad_len) {
        const uint8_t field_len = ad[off++];
        if (field_len == 0u) break;
        if (off + field_len > ad_len) break;
        const uint8_t ad_type = ad[off];
        if ((ad_type == 0x08u || ad_type == 0x09u) && (unsigned)(field_len - 1u) >= prefix_len) {
            if (qbt_adv_eq(ad + off + 1u, (const uint8_t *)prefix, prefix_len)) return true;
        }
        off += field_len;
    }
    return false;
}

static inline void qbt_adv_cache_learn(qbt_stylus_adv_cache *cache, uint8_t addr_type,
                                       const uint8_t addr_le[6],
                                       uint32_t profile_idx) {
    if (!cache) return;
    for (unsigned i = 0; i < QBT_STYLUS_CACHE_SLOTS; ++i) {
        if (cache->entries[i].valid && cache->entries[i].addr_type == addr_type &&
            qbt_adv_eq(cache->entries[i].mac_le, addr_le, 6u)) {
            cache->entries[i].profile_idx = profile_idx;
            return;
        }
    }
    const unsigned slot = cache->next_slot % QBT_STYLUS_CACHE_SLOTS;
    cache->entries[slot].valid = true;
    cache->entries[slot].addr_type = addr_type;
    qbt_adv_copy(cache->entries[slot].mac_le, addr_le, 6u);
    cache->entries[slot].profile_idx = profile_idx;
    cache->next_slot = (slot + 1u) % QBT_STYLUS_CACHE_SLOTS;
}

static inline const qbt_stylus_adv_profile *qbt_adv_match_profile(
    const qbt_stylus_adv_profile *profiles, unsigned profile_count,
    const qbt_stylus_adv_target *target,
    qbt_stylus_adv_cache *cache,
    uint8_t addr_type, const uint8_t addr_le[6],
    const uint8_t *ad, unsigned ad_len) {
    if (!profiles || !profile_count) return NULL;

    /* 1. Exact MAC match from board dock / latched state (highest priority). */
    if (addr_type != 0xffu && target && target->has_mac && target->profile_idx < profile_count) {
        const qbt_stylus_adv_profile *p = &profiles[target->profile_idx];
        if ((p->addr_type == QBT_STYLUS_ADDR_TYPE_ANY || p->addr_type == addr_type) &&
            qbt_adv_eq(addr_le, target->mac_le, 6u)) {
            return p;
        }
    }

    /* 2. Profile-driven name-prefix / OUI matching; learns MAC for subsequent nameless ADV_INDs. */
    for (unsigned i = 0; i < profile_count; ++i) {
        const qbt_stylus_adv_profile *p = &profiles[i];
        const bool has_name = p->match_name && p->match_name[0] != '\0';
        const bool has_oui = qbt_adv_oui_enabled(p->match_oui);
        if (!has_name && !has_oui) continue;
        if (p->addr_type != QBT_STYLUS_ADDR_TYPE_ANY && p->addr_type != addr_type) continue;
        if (has_oui && (addr_type == 0xffu || !qbt_adv_oui_matches_le(addr_le, p->match_oui))) continue;
        if (has_name && !qbt_adv_data_has_name_prefix(ad, ad_len, p->match_name)) continue;
        if (addr_type != 0xffu) qbt_adv_cache_learn(cache, addr_type, addr_le, i);
        return p;
    }

    /* 3. Learned MAC cache (populated when SCAN_RSP or an earlier ADV_IND matched step 2). */
    if (cache) {
        for (unsigned i = 0; i < QBT_STYLUS_CACHE_SLOTS; ++i) {
            if (!cache->entries[i].valid || cache->entries[i].addr_type != addr_type) continue;
            if (cache->entries[i].profile_idx >= profile_count) continue;
            if (!qbt_adv_eq(cache->entries[i].mac_le, addr_le, 6u)) continue;
            const qbt_stylus_adv_profile *p = &profiles[cache->entries[i].profile_idx];
            if (p->addr_type == QBT_STYLUS_ADDR_TYPE_ANY || p->addr_type == addr_type)
                return p;
        }
    }
    return NULL;
}

static inline unsigned qbt_adv_build_payload(const qbt_stylus_adv_profile *p,
                                             bool is_scan_rsp,
                                             uint8_t *out, unsigned max_len) {
    unsigned used = 0;
    if (!p || !out || max_len == 0u) return 0;

    if (!is_scan_rsp) {
        if (p->flags && used + 3u <= max_len) {
            out[used++] = 2u;
            out[used++] = 0x01u; /* Flags */
            out[used++] = p->flags;
        }
        if (p->service_uuid16 && used + 4u <= max_len) {
            out[used++] = 3u;
            out[used++] = 0x03u; /* Complete List of 16-bit Service Class UUIDs */
            out[used++] = (uint8_t)(p->service_uuid16 & 0xffu);
            out[used++] = (uint8_t)(p->service_uuid16 >> 8);
        }
        if (p->appearance && used + 4u <= max_len) {
            out[used++] = 3u;
            out[used++] = 0x19u; /* Appearance */
            out[used++] = (uint8_t)(p->appearance & 0xffu);
            out[used++] = (uint8_t)(p->appearance >> 8);
        }
    }

    const unsigned full_name_len = qbt_adv_cstrlen(p->name);
    if (full_name_len > 0u && used + 3u <= max_len) {
        const unsigned remaining = max_len - used - 2u;
        const unsigned avail = remaining < 254u ? remaining : 254u;
        const unsigned copy_len = full_name_len <= avail ? full_name_len : avail;
        const uint8_t ad_type = (copy_len == full_name_len) ? 0x09u : 0x08u;
        out[used++] = (uint8_t)(copy_len + 1u);
        out[used++] = ad_type;
        qbt_adv_copy(out + used, (const uint8_t *)p->name, copy_len);
        used += copy_len;
    }

    if (is_scan_rsp) {
        if (p->service_uuid16 && used + 4u <= max_len) {
            out[used++] = 3u;
            out[used++] = 0x03u;
            out[used++] = (uint8_t)(p->service_uuid16 & 0xffu);
            out[used++] = (uint8_t)(p->service_uuid16 >> 8);
        }
        if (p->appearance && used + 4u <= max_len) {
            out[used++] = 3u;
            out[used++] = 0x19u;
            out[used++] = (uint8_t)(p->appearance & 0xffu);
            out[used++] = (uint8_t)(p->appearance >> 8);
        }
    }
    return used;
}

/*
 * Inspects a complete HCI Event packet (without H4 type byte 0x04) in in_evt[0..in_len-1].
 * Supports:
 *   - LE Meta Event (0x3E), Subevent 0x02 (LE Advertising Report)
 *   - LE Meta Event (0x3E), Subevent 0x0D (LE Extended Advertising Report)
 *
 * Returns true if at least one report was matched and rewritten into out_evt[0..*out_len-1].
 * Returns false (leaving original event to be forwarded verbatim) if profiles is NULL/empty,
 * no report matched, the input event is malformed, or the rewritten event exceeds 257 bytes.
 */
static inline bool qbt_ble_adv_fixup_event(
    const uint8_t *in_evt, unsigned in_len,
    uint8_t *out_evt, unsigned out_cap,
    const qbt_stylus_adv_profile *profiles, unsigned profile_count,
    const qbt_stylus_adv_target *target,
    qbt_stylus_adv_cache *cache,
    unsigned *out_len) {
    if (!in_evt || !out_evt || !out_len || !profiles || !profile_count ||
        in_len < 4u || out_cap < 4u) {
        return false;
    }
    if (in_evt[0] != 0x3eu) return false;
    if ((unsigned)in_evt[1] + 2u != in_len) return false;

    const uint8_t subevent = in_evt[2];
    const uint8_t num_reports = in_evt[3];
    if ((subevent != 0x02u && subevent != 0x0du) || num_reports == 0u) return false;

    const unsigned max_evt = out_cap < 257u ? out_cap : 257u;
    out_evt[0] = 0x3eu;
    out_evt[1] = 0u; /* filled at end */
    out_evt[2] = subevent;
    out_evt[3] = num_reports;

    unsigned in_off = 4u;
    unsigned out_off = 4u;
    bool rewrote_any = false;

    for (unsigned r = 0; r < num_reports; ++r) {
        if (subevent == 0x02u) {
            /* Legacy LE Advertising Report:
             * Event_Type(1), Addr_Type(1), Addr(6), Data_Len(1), Data(Data_Len), RSSI(1) */
            if (in_off + 10u > in_len) return false;
            const uint8_t ev_type = in_evt[in_off];
            const uint8_t addr_type = in_evt[in_off + 1u];
            const uint8_t *addr = in_evt + in_off + 2u;
            const uint8_t data_len = in_evt[in_off + 8u];
            if (in_off + 10u + data_len > in_len) return false;
            const uint8_t *ad = in_evt + in_off + 9u;
            const uint8_t rssi = in_evt[in_off + 9u + data_len];

            const bool is_adv_ind = (ev_type == 0x00u);
            const bool is_scan_rsp = (ev_type == 0x04u);
            const qbt_stylus_adv_profile *prof =
                (is_adv_ind || is_scan_rsp)
                    ? qbt_adv_match_profile(profiles, profile_count, target, cache,
                                            addr_type, addr, ad, data_len)
                    : NULL;

            if (prof) {
                uint8_t rebuilt[31];
                const unsigned new_len = qbt_adv_build_payload(prof, is_scan_rsp, rebuilt, 31u);
                if (new_len > 0u && out_off + 10u + new_len <= max_evt) {
                    qbt_adv_copy(out_evt + out_off, in_evt + in_off, 8u);
                    out_evt[out_off + 8u] = (uint8_t)new_len;
                    qbt_adv_copy(out_evt + out_off + 9u, rebuilt, new_len);
                    out_evt[out_off + 9u + new_len] = rssi;
                    out_off += 10u + new_len;
                    in_off += 10u + data_len;
                    rewrote_any = true;
                    continue;
                }
            }

            const unsigned raw_sz = 10u + (unsigned)data_len;
            if (out_off + raw_sz > max_evt) return false;
            qbt_adv_copy(out_evt + out_off, in_evt + in_off, raw_sz);
            out_off += raw_sz;
            in_off += raw_sz;
        } else {
            /* Extended LE Advertising Report (0x0D):
             * Fixed 24-byte header + Data(Data_Len)
             * [0..1] Event_Type, [2] Addr_Type, [3..8] Addr, [23] Data_Len */
            if (in_off + 24u > in_len) return false;
            const uint16_t ev_type = (uint16_t)(in_evt[in_off] | ((uint16_t)in_evt[in_off + 1u] << 8));
            const uint8_t addr_type = in_evt[in_off + 2u];
            const uint8_t *addr = in_evt + in_off + 3u;
            const uint8_t data_len = in_evt[in_off + 23u];
            if (in_off + 24u + data_len > in_len) return false;
            const uint8_t *ad = in_evt + in_off + 24u;

            const bool data_complete = ((ev_type & 0x0060u) == 0u);
            const bool is_scan_rsp = data_complete && ((ev_type & 0x0008u) != 0u);
            const bool is_conn_undir = data_complete && ((ev_type & 0x0001u) != 0u) &&
                                       ((ev_type & 0x0004u) == 0u) && !is_scan_rsp;
            const bool is_legacy_pdu = ((ev_type & 0x0010u) != 0u);

            const qbt_stylus_adv_profile *prof =
                (is_conn_undir || is_scan_rsp)
                    ? qbt_adv_match_profile(profiles, profile_count, target, cache,
                                            addr_type, addr, ad, data_len)
                    : NULL;

            if (prof) {
                uint8_t rebuilt[64];
                const unsigned cap = is_legacy_pdu ? 31u : (unsigned)sizeof(rebuilt);
                const unsigned new_len = qbt_adv_build_payload(prof, is_scan_rsp, rebuilt, cap);
                if (new_len > 0u && out_off + 24u + new_len <= max_evt) {
                    qbt_adv_copy(out_evt + out_off, in_evt + in_off, 23u);
                    out_evt[out_off + 23u] = (uint8_t)new_len;
                    qbt_adv_copy(out_evt + out_off + 24u, rebuilt, new_len);
                    out_off += 24u + new_len;
                    in_off += 24u + data_len;
                    rewrote_any = true;
                    continue;
                }
            }

            const unsigned raw_sz = 24u + (unsigned)data_len;
            if (out_off + raw_sz > max_evt) return false;
            qbt_adv_copy(out_evt + out_off, in_evt + in_off, raw_sz);
            out_off += raw_sz;
            in_off += raw_sz;
        }
    }

    if (in_off != in_len || !rewrote_any || out_off > 257u) return false;
    out_evt[1] = (uint8_t)(out_off - 2u);
    *out_len = out_off;
    return true;
}

#ifdef __cplusplus
}
#endif

#endif
