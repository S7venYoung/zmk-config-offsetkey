/* SPDX-License-Identifier: MIT */
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <zephyr/kernel.h>
#include <zephyr/settings/settings.h>
#include <zephyr/sys/byteorder.h>
#if IS_ENABLED(CONFIG_HWINFO)
#include <zephyr/drivers/hwinfo.h>
#endif
#include <zmk/behavior.h>
#include <zmk/event_manager.h>
#include <zmk/events/battery_state_changed.h>
#include <zmk/events/position_state_changed.h>
#include <zmk/keymap.h>
#include "offsetkey_link.h"

#ifndef OFFSETKEY_FW_REV
#define OFFSETKEY_FW_REV "offsetky"
#endif

struct ok_day_bucket {
    uint16_t day;
    uint16_t estimated;
    uint32_t count[OK_KEYS];
};

struct ok_power_track {
    bool seen;
    uint8_t level;
    uint8_t start_level;
    uint32_t first_ms;
};

static K_MUTEX_DEFINE(usage_mutex);
static struct ok_day_bucket days[OK_DAYS];
static uint32_t pending_counts[OK_KEYS];
static uint16_t synced_day;
static uint32_t synced_sec;
static uint32_t synced_uptime_ms;
static bool clock_synced;
static uint32_t dirty_mask;
static uint32_t unsaved_presses;
static struct ok_power_track power[2];

static uint32_t source_id(void) {
    static uint32_t cached;
    if (cached) return cached;
#if IS_ENABLED(CONFIG_HWINFO)
    uint8_t raw[8] = {0};
    ssize_t n = hwinfo_get_device_id(raw, sizeof(raw));
    if (n > 0) {
        cached = ok_crc32(raw, (size_t)n);
    }
#endif
    if (!cached) cached = 0x4F4B0001u;
    return cached;
}

static uint16_t current_day_locked(void) {
    if (!clock_synced) return 0;
    uint32_t elapsed_s = (k_uptime_get_32() - synced_uptime_ms) / 1000u;
    uint32_t total_s = synced_sec + elapsed_s;
    return (uint16_t)(synced_day + total_s / 86400u);
}

static struct ok_day_bucket *bucket_locked(uint16_t day) {
    struct ok_day_bucket *b = &days[day % OK_DAYS];
    if (b->day != day) {
        memset(b, 0, sizeof(*b));
        b->day = day;
    }
    return b;
}

static void merge_pending_locked(uint16_t day, bool estimated) {
    struct ok_day_bucket *b = NULL;
    for (unsigned k = 0; k < OK_KEYS; k++) {
        if (!pending_counts[k]) continue;
        if (!b) b = bucket_locked(day);
        uint32_t add = pending_counts[k];
        b->count[k] = add > UINT32_MAX - b->count[k] ? UINT32_MAX : b->count[k] + add;
        if (estimated) b->estimated = 1;
        pending_counts[k] = 0;
        dirty_mask |= 1u << (day % OK_DAYS);
    }
}

static void save_work_handler(struct k_work *work) {
    ARG_UNUSED(work);
    for (unsigned i = 0; i < OK_DAYS; i++) {
        struct ok_day_bucket copy;
        k_mutex_lock(&usage_mutex, K_FOREVER);
        bool save = (dirty_mask & (1u << i)) != 0;
        if (save) {
            copy = days[i];
            dirty_mask &= ~(1u << i);
        }
        k_mutex_unlock(&usage_mutex);
        if (!save || !copy.day) continue;
        char key[16];
        snprintf(key, sizeof(key), "ok_usage/d%u", i);
        (void)settings_save_one(key, &copy, sizeof(copy));
    }
}
static K_WORK_DELAYABLE_DEFINE(save_work, save_work_handler);

static int usage_settings_set(const char *name, size_t len, settings_read_cb read_cb,
                              void *cb_arg) {
    if (name[0] != 'd') return 0;
    unsigned idx = 0;
    for (const char *p = name + 1; *p; p++) {
        if (*p < '0' || *p > '9') return 0;
        idx = idx * 10u + (unsigned)(*p - '0');
    }
    if (idx >= OK_DAYS || len != sizeof(struct ok_day_bucket)) return 0;
    struct ok_day_bucket tmp;
    int rc = read_cb(cb_arg, &tmp, sizeof(tmp));
    if (rc != (int)sizeof(tmp)) return -EIO;
    k_mutex_lock(&usage_mutex, K_FOREVER);
    days[idx] = tmp;
    k_mutex_unlock(&usage_mutex);
    return 0;
}

SETTINGS_STATIC_HANDLER_DEFINE(ok_usage, "ok_usage", NULL, usage_settings_set, NULL, NULL);

static int on_position(const zmk_event_t *eh) {
    const struct zmk_position_state_changed *ev = as_zmk_position_state_changed(eh);
    if (!ev || !ev->state || ev->position >= OK_KEYS) return ZMK_EV_EVENT_BUBBLE;
    k_mutex_lock(&usage_mutex, K_FOREVER);
    if (clock_synced) {
        uint16_t d = current_day_locked();
        struct ok_day_bucket *b = bucket_locked(d);
        if (b->count[ev->position] < UINT32_MAX) b->count[ev->position]++;
        dirty_mask |= 1u << (d % OK_DAYS);
        if (++unsaved_presses >= 80u) {
            unsaved_presses = 0;
            k_work_reschedule(&save_work, K_NO_WAIT);
        } else {
            k_work_reschedule(&save_work, K_SECONDS(60));
        }
    } else if (pending_counts[ev->position] < UINT32_MAX) {
        pending_counts[ev->position]++;
    }
    k_mutex_unlock(&usage_mutex);
    return ZMK_EV_EVENT_BUBBLE;
}
ZMK_LISTENER(offsetkey_usage_keys, on_position);
ZMK_SUBSCRIPTION(offsetkey_usage_keys, zmk_position_state_changed);

static int on_peripheral_battery(const zmk_event_t *eh) {
    const struct zmk_peripheral_battery_state_changed *ev =
        as_zmk_peripheral_battery_state_changed(eh);
    if (!ev || ev->source >= 2u) return ZMK_EV_EVENT_BUBBLE;
    k_mutex_lock(&usage_mutex, K_FOREVER);
    struct ok_power_track *p = &power[ev->source];
    if (!p->seen || ev->state_of_charge > p->start_level) {
        p->start_level = ev->state_of_charge;
        p->first_ms = k_uptime_get_32();
        p->seen = true;
    }
    p->level = ev->state_of_charge;
    k_mutex_unlock(&usage_mutex);
    return ZMK_EV_EVENT_BUBBLE;
}
ZMK_LISTENER(offsetkey_usage_batt, on_peripheral_battery);
ZMK_SUBSCRIPTION(offsetkey_usage_batt, zmk_peripheral_battery_state_changed);

static void ok_encode_binding(uint32_t pos, uint8_t dst[4]) {
    memset(dst, 0, 4);
    const struct zmk_behavior_binding *b = zmk_keymap_get_layer_binding_at_idx(0, pos);
    if (!b || !b->behavior_dev) return;
    const char *n = b->behavior_dev;
    uint8_t kind = 0, mods = 0;
    uint16_t usage = 0;
    if (!strcmp(n, "KEY_PRESS") || !strcmp(n, "kp")) {
        uint8_t page = (uint8_t)((b->param1 >> 16) & 0xFFu);
        kind = (page == 0x0Cu) ? 9u : 1u;
        mods = (uint8_t)((b->param1 >> 24) & 0xFFu);
        usage = (uint16_t)(b->param1 & 0xFFFFu);
    } else if (!strcmp(n, "MOD_TAP") || !strcmp(n, "mt")) {
        kind = 1u;
        mods = (uint8_t)((b->param2 >> 24) & 0xFFu);
        usage = (uint16_t)(b->param2 & 0xFFFFu);
    } else if (!strcmp(n, "LAYER_TAP") || !strcmp(n, "lt")) {
        if (b->param2) {
            kind = 1u;
            mods = (uint8_t)((b->param2 >> 24) & 0xFFu);
            usage = (uint16_t)(b->param2 & 0xFFFFu);
        } else {
            kind = 2u;
            usage = (uint16_t)(b->param1 & 0xFFFFu);
        }
    } else if (!strcmp(n, "MO") || !strcmp(n, "TO") || !strcmp(n, "TOG") || !strcmp(n, "SL") ||
               strstr(n, "LAYER") || strstr(n, "mo") == n) {
        kind = 2u;
        usage = (uint16_t)(b->param1 & 0xFFFFu);
    } else if (!strcmp(n, "BT") || !strcmp(n, "BLUETOOTH")) {
        kind = 3u;
        mods = (uint8_t)(b->param1 & 0xFFu);
        usage = (uint16_t)(b->param2 & 0xFFFFu);
    } else if (!strcmp(n, "TRANS") || !strcmp(n, "TRANSPARENT")) {
        kind = 4u;
    } else if (!strcmp(n, "NONE")) {
        kind = 5u;
    } else if (strstr(n, "RGB") || strstr(n, "BL")) {
        kind = 6u;
    } else if (strstr(n, "MKP") || strstr(n, "MMV") || strstr(n, "MSC") || strstr(n, "MOUSE")) {
        kind = 7u;
        usage = (uint16_t)(b->param1 & 0xFFFFu);
    } else if (strstr(n, "SOFT_OFF") || strstr(n, "RESET") || strstr(n, "BOOT")) {
        kind = 8u;
    }
    dst[0] = kind;
    dst[1] = mods;
    sys_put_le16(usage, dst + 2);
}

unsigned offsetkey_usage_call(const uint8_t *req, uint8_t *out) {
    uint16_t index = sys_get_le16(req + 1);
    uint16_t today = sys_get_le16(req + 3);
    uint32_t seconds = sys_get_le32(req + 5);
    uint32_t now_ms = k_uptime_get_32();

    if (index == 65534u) {
        out[0] = 1u;
        sys_put_le16(index, out + 1);
        out[3] = 0u;
        sys_put_le32(source_id(), out + 4);
        sys_put_le16(0u, out + 8);
        sys_put_le16((uint16_t)OK_KEYS, out + 10);
        for (unsigned k = 0; k < OK_KEYS; k++) {
            ok_encode_binding(k, out + 12u + k * 4u);
        }
        return OK_STATS_ROW_BYTES;
    }

    k_mutex_lock(&usage_mutex, K_FOREVER);
    bool was_synced = clock_synced;
    synced_day = today;
    synced_sec = seconds;
    synced_uptime_ms = now_ms;
    clock_synced = true;
    merge_pending_locked(today, !was_synced);
    if (dirty_mask) k_work_reschedule(&save_work, K_SECONDS(5));

    uint16_t valid_days[OK_DAYS];
    uint16_t est_mask = 0;
    unsigned count = 0;
    for (unsigned i = 0; i < OK_DAYS; i++) {
        uint16_t d = (uint16_t)(today - i);
        const struct ok_day_bucket *b = &days[d % OK_DAYS];
        if (b->day != d) continue;
        bool non_zero = false;
        for (unsigned k = 0; k < OK_KEYS; k++) {
            if (b->count[k]) {
                non_zero = true;
                break;
            }
        }
        if (!non_zero) continue;
        valid_days[count++] = d;
        if (b->estimated) est_mask |= (uint16_t)(1u << i);
    }

    uint32_t sid = source_id();
    out[0] = 1u;
    sys_put_le16(index, out + 1);
    out[3] = 0u;
    sys_put_le32(sid, out + 4);

    if (index == 65535u) {
        sys_put_le16((uint16_t)count, out + 8);
        sys_put_le16((uint16_t)OK_KEYS, out + 10);
        for (unsigned side = 0; side < 2u; side++) {
            uint8_t *blk = out + 12u + side * 12u;
            const struct ok_power_track *p = &power[side];
            if (p->seen) {
                uint32_t elapsed = (now_ms - p->first_ms) / 1000u;
                uint8_t drop = p->start_level > p->level ? (uint8_t)(p->start_level - p->level) : 0;
                blk[0] = 1u | 4u; /* valid + elapsed valid */
                blk[1] = p->level;
                blk[2] = drop;
                blk[3] = side == 0 ? (uint8_t)(est_mask & 0xFFu) : (uint8_t)((est_mask >> 8) & 0xFFu);
                sys_put_le32(now_ms / 1000u, blk + 4);
                sys_put_le32(elapsed, blk + 8);
            } else {
                blk[3] = side == 0 ? (uint8_t)(est_mask & 0xFFu) : (uint8_t)((est_mask >> 8) & 0xFFu);
            }
        }
        /* Dongle firmware revision at slot 2 (offset 52..59). */
        const char *rev = OFFSETKEY_FW_REV;
        size_t rlen = strlen(rev);
        if (rlen > 8u) rlen = 8u;
        memcpy(out + 52, rev, rlen);
        k_mutex_unlock(&usage_mutex);
        return OK_STATS_HEADER_BYTES;
    }

    if (index >= count) {
        out[3] = 2u;
        k_mutex_unlock(&usage_mutex);
        return 12u;
    }

    uint16_t d = valid_days[index];
    const struct ok_day_bucket *b = &days[d % OK_DAYS];
    sys_put_le16(d, out + 8);
    sys_put_le16((uint16_t)OK_KEYS, out + 10);
    for (unsigned k = 0; k < OK_KEYS; k++) {
        sys_put_le32(b->count[k], out + 12u + k * 4u);
    }
    k_mutex_unlock(&usage_mutex);
    return OK_STATS_ROW_BYTES;
}
