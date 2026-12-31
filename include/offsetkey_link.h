/* SPDX-License-Identifier: MIT */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define OK_THEME_W 128u
#define OK_THEME_H 64u
#define OK_FRAME_BYTES 1024u /* 128 * 64 / 8 */
#define OK_HEADER_BYTES 16u
#define OK_MAX_FRAMES 4u
#define OK_THEME_MAX_BYTES (OK_HEADER_BYTES + OK_MAX_FRAMES * OK_FRAME_BYTES)
#define OK_THEME_MAGIC 0x4F4B5432u /* "OKT2" */

#define OK_KEYS 85u
#define OK_DAYS 14u
#define OK_STATS_HEADER_BYTES 60u
#define OK_STATS_ROW_BYTES (12u + OK_KEYS * 4u) /* 352 bytes */
#define OK_STATS_MAX_BYTES 360u

#define OK_VT_HEADER 11u
#define OK_VT_CHUNK 40u
#define OK_VLINK_SIZE 20u

enum ok_vt_op {
    OK_VT_INFO = 0,
    OK_VT_BEGIN = 1,
    OK_VT_DATA = 2,
    OK_VT_CHECK = 3,
    OK_VT_COMMIT = 4,
    OK_VT_APPLY = 5,
    OK_VT_PICK = 6,
};

enum ok_vt_err {
    OK_VT_OK = 0,
    OK_VT_INVALID = 1,
    OK_VT_SEQ = 2,
    OK_VT_CRC = 3,
    OK_VT_STORAGE = 4,
    OK_VT_SETTING = 7,
    OK_VT_MISSING = 9,
};

struct ok_vlink_rx {
    uint8_t next, size, buf[OK_VT_HEADER + OK_VT_CHUNK];
};

static inline uint32_t ok_crc32(const uint8_t *data, size_t len) {
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; i++) {
        crc ^= data[i];
        for (int b = 0; b < 8; b++) {
            crc = (crc >> 1) ^ ((crc & 1u) ? 0xEDB88320u : 0u);
        }
    }
    return ~crc;
}

static inline int ok_vlink_feed(struct ok_vlink_rx *rx, const void *src, size_t len) {
    const uint8_t *p = (const uint8_t *)src;
    if (len < 2u || len > OK_VLINK_SIZE) return -1;
    uint8_t hdr = p[0], seq = hdr & 0x3Fu;
    bool first = (hdr & 0x80u) != 0, last = (hdr & 0x40u) != 0;
    size_t pay = len - 1u;
    if (first) {
        if (seq != 0) return -1;
        rx->size = 0;
        rx->next = 0;
    } else if (!rx->size || seq != rx->next) {
        rx->size = 0;
        return -1;
    }
    if (rx->size + pay > sizeof(rx->buf)) {
        rx->size = 0;
        return -1;
    }
    memcpy(rx->buf + rx->size, p + 1, pay);
    rx->size += (uint8_t)pay;
    rx->next = seq + 1u;
    if (!last) return 0;
    int n = rx->size;
    rx->size = 0;
    if (n < (int)OK_VT_HEADER || rx->buf[0] != 'V' || rx->buf[1] != 'T' || rx->buf[2] != 1u ||
        rx->buf[3] > OK_VT_PICK) {
        return -1;
    }
    return n;
}

static inline bool ok_clock_ok(uint16_t day, uint32_t seconds) {
    return day >= 19000u && day < 47000u && seconds < 86400u;
}

struct ok_theme_data {
    bool valid;
    uint32_t crc;
    uint8_t header[OK_HEADER_BYTES];
    uint8_t frames[OK_MAX_FRAMES][OK_FRAME_BYTES];
};

void offsetkey_phone_open(uint32_t held_ms);
void offsetkey_theme_call(const uint8_t *req, size_t len, uint8_t out[OK_VLINK_SIZE]);
unsigned offsetkey_usage_call(const uint8_t *req, uint8_t *out);
bool offsetkey_theme_ready(void);
bool offsetkey_theme_copy(struct ok_theme_data *dst);
void offsetkey_display_refresh(void);
