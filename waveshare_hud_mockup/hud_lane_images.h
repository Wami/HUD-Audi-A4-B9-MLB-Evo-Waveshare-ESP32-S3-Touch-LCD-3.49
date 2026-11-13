/* Сгенерировано tools/gen_lane_images.py — не править вручную */
#ifndef HUD_LANE_IMAGES_H
#define HUD_LANE_IMAGES_H
#include "lvgl.h"

#define LANE_ARROW_IMG_H 48
#define LANE_KIND_IMG_W 18
#define LANE_KIND_IMG_H 14

#define LANE_ARROW_SET_COUNT 4

/* Набор знаков одной ширины: индекс = бит mask (spec §6.7).
   Все знаки растут от центра низа, поэтому два знака составной полосы
   рисуются поверх друг друга и дают одну стрелку с веткой. */
typedef struct { const lv_img_dsc_t *const *imgs; uint8_t w, h; } LaneArrowSet;

/* Наборы по убыванию ширины: прошивка берёт первый, влезающий в панель */
extern const LaneArrowSet lane_arrow_sets[LANE_ARROW_SET_COUNT];

/* 4 пиктограммы типа полосы: 1 автобус, 2 трамвай, 3 вело, 4 такси */
extern const lv_img_dsc_t *const lane_kind_imgs[4];

#endif
