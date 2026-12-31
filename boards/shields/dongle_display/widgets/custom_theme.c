/* SPDX-License-Identifier: MIT */
#include <stdio.h>
#include <string.h>
#include <zephyr/kernel.h>
#include <zmk/ble.h>
#include <zmk/endpoints.h>
#include <zmk/event_manager.h>
#include <zmk/events/battery_state_changed.h>
#include <zmk/events/ble_active_profile_changed.h>
#include <zmk/events/endpoint_changed.h>
#include <zmk/events/layer_state_changed.h>
#include <zmk/events/wpm_state_changed.h>
#include <zmk/keymap.h>
#include <zmk/wpm.h>
#include "custom_theme.h"
#include "offsetkey_link.h"

static struct ok_theme_data cached_theme;
static uint8_t frame_index;
static int8_t frame_dir = 1;
static bool theme_active;
static uint8_t left_bat = 255, right_bat = 255;

/* LV_COLOR_FORMAT_I1: 8-byte BGRA palette + 128*64/8 = 1024 bytes. */
static LV_ATTRIBUTE_MEM_ALIGN uint8_t img_buf[8 + OK_FRAME_BYTES];
static lv_image_dsc_t img_dsc = {
    .header = {
        .magic = LV_IMAGE_HEADER_MAGIC,
        .cf = LV_COLOR_FORMAT_I1,
        .flags = 0,
        .w = OK_THEME_W,
        .h = OK_THEME_H,
        .stride = OK_THEME_W / 8,
    },
    .data_size = sizeof(img_buf),
    .data = img_buf,
};

static struct zmk_widget_custom_theme *active_widget;

static void apply_palette(bool dark) {
    /* Index 0 = background, Index 1 = ink */
    static const uint8_t light_pal[8] = {0xff, 0xff, 0xff, 0xff, 0x00, 0x00, 0x00, 0xff};
    static const uint8_t dark_pal[8] = {0x00, 0x00, 0x00, 0xff, 0xff, 0xff, 0xff, 0xff};
    memcpy(img_buf, dark ? dark_pal : light_pal, 8);
}

static void render_frame(struct zmk_widget_custom_theme *w) {
    if (!w || !cached_theme.valid) return;
    bool dark = (cached_theme.header[2] & 1u) != 0;
    uint8_t n = cached_theme.header[3];
    if (n < 1u || n > OK_MAX_FRAMES) n = 1u;
    if (frame_index >= n) frame_index = 0;
    apply_palette(dark);
    memcpy(img_buf + 8, cached_theme.frames[frame_index], OK_FRAME_BYTES);
    lv_image_cache_drop(&img_dsc);
    lv_image_set_src(w->img, &img_dsc);
    lv_obj_invalidate(w->img);
}

static void refresh_overlays(struct zmk_widget_custom_theme *w) {
    if (!w || !cached_theme.valid) return;
    bool dark = (cached_theme.header[2] & 1u) != 0;
    lv_color_t fg = dark ? lv_color_white() : lv_color_black();
    lv_color_t bg = dark ? lv_color_black() : lv_color_white();

    char texts[4][24];
    /* 0: Battery */
    if (left_bat <= 100 && right_bat <= 100) {
        snprintf(texts[0], sizeof(texts[0]), "L%u R%u", left_bat, right_bat);
    } else if (left_bat <= 100) {
        snprintf(texts[0], sizeof(texts[0]), "L%u --", left_bat);
    } else if (right_bat <= 100) {
        snprintf(texts[0], sizeof(texts[0]), "-- R%u", right_bat);
    } else {
        snprintf(texts[0], sizeof(texts[0]), "-- --");
    }

    /* 1: Output */
    struct zmk_endpoint_instance ep = zmk_endpoint_get_selected();
    if (ep.transport == ZMK_TRANSPORT_USB) {
        snprintf(texts[1], sizeof(texts[1]), "USB");
    } else {
        snprintf(texts[1], sizeof(texts[1]), "B%d", zmk_ble_active_profile_index() + 1);
    }

    /* 2: Layer */
    uint8_t layer = zmk_keymap_highest_layer_active();
    const char *lname = zmk_keymap_layer_name(layer);
    if (lname && lname[0]) {
        snprintf(texts[2], sizeof(texts[2]), "%.10s", lname);
    } else {
        snprintf(texts[2], sizeof(texts[2]), "L%u", layer);
    }

    /* 3: WPM */
    snprintf(texts[3], sizeof(texts[3]), "%uW", (unsigned)zmk_wpm_get_state());

    for (int i = 0; i < 4; i++) {
        uint8_t x = cached_theme.header[8 + i * 2];
        uint8_t y = cached_theme.header[9 + i * 2];
        if (x == 255u || x >= OK_THEME_W || y >= OK_THEME_H) {
            lv_obj_add_flag(w->labels[i], LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_set_pos(w->labels[i], x, y);
            lv_obj_set_style_text_color(w->labels[i], fg, 0);
            lv_obj_set_style_bg_color(w->labels[i], bg, 0);
            lv_obj_set_style_bg_opa(w->labels[i], LV_OPA_COVER, 0);
            lv_label_set_text(w->labels[i], texts[i]);
            lv_obj_clear_flag(w->labels[i], LV_OBJ_FLAG_HIDDEN);
        }
    }
}

static void anim_tick(lv_timer_t *timer) {
    struct zmk_widget_custom_theme *w = lv_timer_get_user_data(timer);
    if (!theme_active || !cached_theme.valid) return;
    uint8_t n = cached_theme.header[3];
    if (n > 1u) {
        bool bounce = (cached_theme.header[2] & 2u) != 0;
        if (bounce) {
            int next = (int)frame_index + frame_dir;
            if (next >= (int)n) {
                frame_dir = -1;
                next = (int)n - 2;
            } else if (next < 0) {
                frame_dir = 1;
                next = 1;
            }
            frame_index = (uint8_t)(next < 0 ? 0 : next);
        } else {
            frame_index = (uint8_t)((frame_index + 1u) % n);
        }
        render_frame(w);
    }
    refresh_overlays(w);
}

static int on_bat_ev(const zmk_event_t *eh) {
    const struct zmk_peripheral_battery_state_changed *ev =
        as_zmk_peripheral_battery_state_changed(eh);
    if (ev) {
        if (ev->source == 0) left_bat = ev->state_of_charge;
        else if (ev->source == 1) right_bat = ev->state_of_charge;
    }
    return ZMK_EV_EVENT_BUBBLE;
}
ZMK_LISTENER(custom_theme_bat, on_bat_ev);
ZMK_SUBSCRIPTION(custom_theme_bat, zmk_peripheral_battery_state_changed);

int zmk_widget_custom_theme_init(struct zmk_widget_custom_theme *widget, lv_obj_t *parent) {
    widget->obj = lv_obj_create(parent);
    lv_obj_remove_style_all(widget->obj);
    lv_obj_set_size(widget->obj, OK_THEME_W, OK_THEME_H);
    lv_obj_set_pos(widget->obj, 0, 0);

    widget->img = lv_image_create(widget->obj);
    lv_obj_remove_style_all(widget->img);
    lv_obj_set_pos(widget->img, 0, 0);
    lv_obj_set_size(widget->img, OK_THEME_W, OK_THEME_H);

    for (int i = 0; i < 4; i++) {
        widget->labels[i] = lv_label_create(widget->obj);
        lv_obj_remove_style_all(widget->labels[i]);
        lv_obj_set_style_text_font(widget->labels[i], &lv_font_unscii_8, 0);
        lv_obj_set_style_pad_hor(widget->labels[i], 1, 0);
        lv_obj_add_flag(widget->labels[i], LV_OBJ_FLAG_HIDDEN);
    }

    widget->timer = lv_timer_create(anim_tick, 280, widget);
    lv_timer_pause(widget->timer);
    lv_obj_add_flag(widget->obj, LV_OBJ_FLAG_HIDDEN);
    active_widget = widget;
    zmk_widget_custom_theme_reload(widget);
    return 0;
}

lv_obj_t *zmk_widget_custom_theme_obj(struct zmk_widget_custom_theme *widget) {
    return widget->obj;
}

void zmk_widget_custom_theme_reload(struct zmk_widget_custom_theme *widget) {
    if (!widget) return;
    offsetkey_theme_copy(&cached_theme);
    frame_index = 0;
    frame_dir = 1;
    if (theme_active && cached_theme.valid) {
        render_frame(widget);
        refresh_overlays(widget);
    }
}

void zmk_widget_custom_theme_set_active(struct zmk_widget_custom_theme *widget, bool active) {
    if (!widget) return;
    theme_active = active && offsetkey_theme_copy(&cached_theme);
    if (theme_active) {
        frame_index = 0;
        frame_dir = 1;
        render_frame(widget);
        refresh_overlays(widget);
        lv_obj_clear_flag(widget->obj, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(widget->obj);
        lv_timer_resume(widget->timer);
    } else {
        lv_timer_pause(widget->timer);
        lv_obj_add_flag(widget->obj, LV_OBJ_FLAG_HIDDEN);
    }
}
