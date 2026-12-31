/* SPDX-License-Identifier: MIT */
#pragma once

#include <lvgl.h>

struct zmk_widget_custom_theme {
    lv_obj_t *obj;
    lv_obj_t *img;
    lv_obj_t *labels[4];
    lv_timer_t *timer;
};

int zmk_widget_custom_theme_init(struct zmk_widget_custom_theme *widget, lv_obj_t *parent);
lv_obj_t *zmk_widget_custom_theme_obj(struct zmk_widget_custom_theme *widget);
void zmk_widget_custom_theme_set_active(struct zmk_widget_custom_theme *widget, bool active);
void zmk_widget_custom_theme_reload(struct zmk_widget_custom_theme *widget);
