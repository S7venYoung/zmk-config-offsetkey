/* SPDX-License-Identifier: MIT */
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <zephyr/kernel.h>
#include <zephyr/settings/settings.h>
#include <zephyr/sys/byteorder.h>
#include <zmk/display_settings.h>
#include "offsetkey_link.h"

struct ok_theme_meta {
    uint32_t magic;
    uint32_t crc;
    uint16_t size;
    uint16_t reserved;
    uint8_t header[OK_HEADER_BYTES];
};

static K_MUTEX_DEFINE(theme_mutex);
static struct ok_theme_data active_theme;
static struct ok_theme_meta loaded_meta;
static bool loaded_frames[OK_MAX_FRAMES];

static struct {
    bool active;
    uint32_t expected_crc;
    uint16_t expected_size;
    uint16_t received;
    uint8_t buf[OK_THEME_MAX_BYTES];
} stage;

static bool validate_theme_body(const uint8_t *body, size_t size, uint32_t expected_crc) {
    if (size < OK_HEADER_BYTES + OK_FRAME_BYTES || size > OK_THEME_MAX_BYTES) return false;
    if (body[0] != 2u || body[1] != 0u) return false;
    uint8_t frames = body[3];
    if (frames < 1u || frames > OK_MAX_FRAMES) return false;
    if (size != OK_HEADER_BYTES + (size_t)frames * OK_FRAME_BYTES) return false;
    if (body[6] < 1u || body[6] > OK_THEME_W || body[7] < 1u || body[7] > OK_THEME_H) return false;
    return ok_crc32(body, size) == expected_crc;
}

static void try_activate_loaded(void) {
    if (loaded_meta.magic != OK_THEME_MAGIC) return;
    uint8_t frames = loaded_meta.header[3];
    if (frames < 1u || frames > OK_MAX_FRAMES) return;
    if (loaded_meta.size != OK_HEADER_BYTES + (size_t)frames * OK_FRAME_BYTES) return;
    for (uint8_t i = 0; i < frames; i++) {
        if (!loaded_frames[i]) return;
    }
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < OK_HEADER_BYTES; i++) {
        crc ^= loaded_meta.header[i];
        for (int b = 0; b < 8; b++) crc = (crc >> 1) ^ ((crc & 1u) ? 0xEDB88320u : 0u);
    }
    for (uint8_t f = 0; f < frames; f++) {
        for (size_t i = 0; i < OK_FRAME_BYTES; i++) {
            crc ^= active_theme.frames[f][i];
            for (int b = 0; b < 8; b++) crc = (crc >> 1) ^ ((crc & 1u) ? 0xEDB88320u : 0u);
        }
    }
    if (~crc != loaded_meta.crc) return;
    memcpy(active_theme.header, loaded_meta.header, OK_HEADER_BYTES);
    active_theme.crc = loaded_meta.crc;
    active_theme.valid = true;
}

static int theme_settings_set(const char *name, size_t len, settings_read_cb read_cb,
                              void *cb_arg) {
    k_mutex_lock(&theme_mutex, K_FOREVER);
    int rc = 0;
    if (strcmp(name, "hdr") == 0) {
        if (len == sizeof(loaded_meta)) {
            rc = read_cb(cb_arg, &loaded_meta, sizeof(loaded_meta));
            rc = rc == (int)sizeof(loaded_meta) ? 0 : -EIO;
        }
    } else if (name[0] == 'f' && name[1] >= '0' && name[1] < (char)('0' + OK_MAX_FRAMES) &&
               name[2] == '\0') {
        uint8_t idx = (uint8_t)(name[1] - '0');
        if (len == OK_FRAME_BYTES) {
            rc = read_cb(cb_arg, active_theme.frames[idx], OK_FRAME_BYTES);
            if (rc == (int)OK_FRAME_BYTES) {
                loaded_frames[idx] = true;
                rc = 0;
            } else {
                rc = -EIO;
            }
        }
    }
    k_mutex_unlock(&theme_mutex);
    return rc;
}

static int theme_settings_commit(void) {
    k_mutex_lock(&theme_mutex, K_FOREVER);
    try_activate_loaded();
    bool ready = active_theme.valid;
    k_mutex_unlock(&theme_mutex);
    if (ready) {
        offsetkey_display_refresh();
    }
    return 0;
}

SETTINGS_STATIC_HANDLER_DEFINE(ok_theme, "ok_theme", NULL, theme_settings_set,
                               theme_settings_commit, NULL);

bool offsetkey_theme_ready(void) {
    k_mutex_lock(&theme_mutex, K_FOREVER);
    bool ok = active_theme.valid;
    k_mutex_unlock(&theme_mutex);
    return ok;
}

bool offsetkey_theme_copy(struct ok_theme_data *dst) {
    if (!dst) return false;
    k_mutex_lock(&theme_mutex, K_FOREVER);
    bool ok = active_theme.valid;
    if (ok) *dst = active_theme;
    k_mutex_unlock(&theme_mutex);
    return ok;
}

static int persist_staged_theme(void) {
    uint8_t frames = stage.buf[3];
    struct ok_theme_meta meta = {
        .magic = OK_THEME_MAGIC,
        .crc = stage.expected_crc,
        .size = stage.expected_size,
        .reserved = 0,
    };
    memcpy(meta.header, stage.buf, OK_HEADER_BYTES);
    for (uint8_t i = 0; i < frames; i++) {
        char key[16];
        snprintf(key, sizeof(key), "ok_theme/f%u", i);
        int rc = settings_save_one(key, stage.buf + OK_HEADER_BYTES + (size_t)i * OK_FRAME_BYTES,
                                   OK_FRAME_BYTES);
        if (rc) return rc;
    }
    int rc = settings_save_one("ok_theme/hdr", &meta, sizeof(meta));
    if (rc) return rc;

    k_mutex_lock(&theme_mutex, K_FOREVER);
    memcpy(active_theme.header, stage.buf, OK_HEADER_BYTES);
    for (uint8_t i = 0; i < frames; i++) {
        memcpy(active_theme.frames[i], stage.buf + OK_HEADER_BYTES + (size_t)i * OK_FRAME_BYTES,
               OK_FRAME_BYTES);
    }
    active_theme.crc = stage.expected_crc;
    active_theme.valid = true;
    k_mutex_unlock(&theme_mutex);
    offsetkey_display_refresh();
    return 0;
}

void offsetkey_theme_call(const uint8_t *req, size_t len, uint8_t out[OK_VLINK_SIZE]) {
    memset(out, 0, OK_VLINK_SIZE);
    if (len < OK_VT_HEADER) {
        out[11] = OK_VT_INVALID;
        return;
    }
    memcpy(out, req, OK_VT_HEADER);
    /* Capabilities: format v2 (128x64 single-screen), chunk 40, host 2 (Offsetkey), flags 3. */
    out[16] = 2u;
    out[17] = OK_VT_CHUNK;
    out[18] = 2u;
    out[19] = 3u;

    uint8_t op = req[3];
    uint8_t side = req[4];
    uint32_t crc = sys_get_le32(req + 5);
    uint16_t pos = sys_get_le16(req + 9);
    const uint8_t *data = req + OK_VT_HEADER;
    size_t dlen = len - OK_VT_HEADER;

    if (op == OK_VT_INFO) {
        out[11] = OK_VT_OK;
        return;
    }
    if (op == OK_VT_PICK) {
        if (pos > 2u) {
            out[11] = OK_VT_INVALID;
            return;
        }
        if (pos == 2u && !offsetkey_theme_ready()) {
            out[11] = OK_VT_MISSING;
            return;
        }
        int rc = zmk_display_settings_set_theme((int32_t)pos);
        out[11] = rc == 0 ? OK_VT_OK : OK_VT_SETTING;
        if (rc == 0) zmk_display_settings_runtime_changed();
        return;
    }
    if (side != 0u) {
        out[11] = OK_VT_INVALID;
        return;
    }
    if (op == OK_VT_BEGIN) {
        if (pos < OK_HEADER_BYTES + OK_FRAME_BYTES || pos > OK_THEME_MAX_BYTES) {
            out[11] = OK_VT_INVALID;
            return;
        }
        stage.active = true;
        stage.expected_crc = crc;
        stage.expected_size = pos;
        stage.received = 0;
        out[11] = OK_VT_OK;
        return;
    }
    if (op == OK_VT_DATA) {
        if (!stage.active || pos != stage.received || dlen == 0 || dlen > OK_VT_CHUNK ||
            (size_t)pos + dlen > stage.expected_size) {
            out[11] = OK_VT_SEQ;
            return;
        }
        memcpy(stage.buf + pos, data, dlen);
        stage.received += (uint16_t)dlen;
        out[11] = OK_VT_OK;
        return;
    }
    if (op == OK_VT_CHECK) {
        if (!stage.active || stage.received != stage.expected_size || pos != stage.expected_size ||
            !validate_theme_body(stage.buf, stage.expected_size, crc)) {
            out[11] = OK_VT_CRC;
            return;
        }
        out[11] = OK_VT_OK;
        return;
    }
    if (op == OK_VT_COMMIT) {
        if (!stage.active || stage.received != stage.expected_size ||
            !validate_theme_body(stage.buf, stage.expected_size, crc)) {
            out[11] = OK_VT_CRC;
            return;
        }
        int rc = persist_staged_theme();
        if (rc) {
            out[11] = OK_VT_STORAGE;
            return;
        }
        sys_put_le32(stage.expected_crc, out + 12);
        out[11] = OK_VT_OK;
        return;
    }
    if (op == OK_VT_APPLY) {
        if (!offsetkey_theme_ready()) {
            out[11] = OK_VT_MISSING;
            return;
        }
        int rc = zmk_display_settings_set_theme(2);
        if (rc) {
            out[11] = OK_VT_SETTING;
            return;
        }
        k_mutex_lock(&theme_mutex, K_FOREVER);
        sys_put_le32(active_theme.crc, out + 12);
        k_mutex_unlock(&theme_mutex);
        zmk_display_settings_runtime_changed();
        out[11] = OK_VT_OK;
        return;
    }
    out[11] = OK_VT_INVALID;
}
