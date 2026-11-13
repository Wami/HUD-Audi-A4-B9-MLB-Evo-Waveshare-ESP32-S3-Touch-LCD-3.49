/*
  hud_mockup.c — экран HUD на живых данных (v7)
  ------------------------------------------------------------------------------
  v7:
    - Раскладка без изменений (v6), но все элементы получили хэндлы и
      обновляются из HudData (CAN через BLE-сниффер).
    - Обновление перенесено в lv_timer (50 мс): он выполняется внутри
      lv_timer_handler() под мьютексом LVGL. Прежний update_turn_signals()
      из loop() трогал LVGL с другого ядра без мьютекса — убран.
    - Мигалки: зелёные для поворотников, КРАСНЫЕ при аварийке (BM_Warnblinken).
    - Поле без свежих данных (бит valid) скрывается.
    - Знак: vze_table.h -> ACC_Tempolimit -> сырой код мелким серым.
      Превышение (VZE_Warnung) — фон знака мигает красным.
    - LKA (LDW_02 0x397): зелёный активен, жёлтый включён/не держит,
      оранжевый предупреждение о выходе за линию.
    - Стрелка: пока текстом (MainElement / направление / дистанция).
*/

#include "lvgl.h"
#include "esp_system.h"
#include <stdio.h>
#include <math.h>
#include <stdint.h>
#include <string.h>
#include <stdbool.h>
#include "hud_config.h"
#include "hud_mockup.h"
#include "hud_data.h"
#include "vze_table.h"
#include "hud_images.h"
#include "hud_nav_images.h"
#include "hud_lane_images.h"
#include "hud_sound.h"
#include "hud_light.h"
#include "hud_ota.h"
#include "hud_source.h"
#include "hud_sounds.h"
#include "psd_speedlimit.h"
#include "hud_log.h"
#include "cam_alert.h"
#include "hud_diag.h"
#include "hud_cams.h"
#include "hud_anim.h"
#include "nav_bridge.h"
#include "src/lcd_bl_bsp/lcd_bl_pwm_bsp.h"

/* Шрифты: Montserrat Bold (SIL OFL 1.1) с табличными цифрами — см. tools/fonts/ */
LV_FONT_DECLARE(hud_font_speed);  /* скорость, цифры ~84 px                          */
LV_FONT_DECLARE(hud_font_gear);   /* режим КП, ~15 px: P R N D S M E Offroad 1-9     */
LV_FONT_DECLARE(hud_font_route);  /* дистанция камеры и манёвра, ~19 px: 0-9 : . km h mi ft км м ч */
LV_FONT_DECLARE(hud_font_nav);    /* дистанция манёвра, крупнее route, ~26 px        */
LV_FONT_DECLARE(hud_font_small);  /* скорость ACC / лимитера, знак 2 цифры, ~18 px   */
LV_FONT_DECLARE(hud_font_sign2);  /* знак 2 цифры, Roboto Condensed Bold, ~28 px     */
LV_FONT_DECLARE(hud_font_sign3);  /* знак 3 цифры, Roboto Condensed Bold, ~25 px     */
LV_FONT_DECLARE(hud_font_menu);   /* меню настроек: латиница + кириллица, 20 px      */
LV_FONT_DECLARE(hud_font_fuel);   /* заправка и маршрут, 22 px: 0-9 . L л g a l : к м f t i m h ч */

#ifdef __cplusplus
extern "C" {
#endif
    void arduino_printf(const char *format, ...);
#ifdef __cplusplus
}
#endif

/* ---------- цвета ---------- */
#define C_GREEN      0x4ad94a
#define C_BLINK_GRN  0x00cc00
#define C_BLINK_RED  0xe00000
#define C_GRAY       0x888888
#define C_HOOD       0x9a9a9a   /* капот своей машины: нейтральный серый */
#define C_LABEL_GRAY 0x8c8c8c
#define C_CAR_BODY   0xe6e6e6
#define C_CAR_OPEN   0xeb1c1c
#define C_ORANGE     0xffa500
#define C_YELLOW     0xffcc00
#define C_OBJ_WARN   0xe01414   /* машина впереди при опасной дистанции */
#define C_ACC_GO     0x2ee62e   /* бар: разгон      */
#define C_ACC_BRAKE  0xe01414   /* бар: торможение  */
#define C_FUEL       0x505050   /* полоска расхода  */
#define C_OVERSPEED  HUD_OVERSPEED_COLOR   /* обводка скорости при превышении */
#define C_SWA        0xff2020   /* Side Assist                     */
#define C_SIGN_RED   0xcc0000
#define SIGN_D       64    /* диаметр знака         */
#define SIGN_RING    2     /* толщина белого кольца (тонкое) */
/* Островки внимания: ACC слева, скорость в центре, навигация справа.
   ACC/LKA: видимый значок 96x65 внизу контейнера 96x125; сверху запас 60 px
   под ход машинки впереди по дистанции (MQB, ACC_Abstandsindex).
   ACC_PAD должен совпадать с TRAVEL в tools/gen_hud_images.py. */
#define ACC_PAD      60
/* Ближнее положение машины впереди поднято на ACC_LEAD_LIFT, чтобы крупная
   машина не наезжала на дуги радара: видимый ход по вертикали — 30 px. */
#define ACC_LEAD_LIFT 30
/* MQB: положение машинки впереди по ACC_Abstandsindex — условные единицы
   (не метры!): меньше = ближе. Шкала выпуклая (степенная), откалибрована
   по точкам: 20 -> 0 px, 500 -> 15 px, 1021 -> ACC_PAD px. */
#define ACC_LEAD_MIN_IDX  20      /* нижняя граница шкалы (условные ед.)   */
#define ACC_LEAD_MAX_IDX  1021    /* верхняя граница шкалы                 */
#define ACC_LEAD_CURVE_P  1.8862f /* степень: 20->0, 500->15, 1021->60      */
#define ACC_LEAD_SLEW_PX  4       /* плавно: до 4 px за тик 50 мс          */
#define ACC_LEAD_JUMP_IDX 50      /* скачок > 50 ед. за тик — новая цель   */
#define SPEED_X      182   /* зона блока скорости: заправка, передача, связь, бар */
#define SPEED_W      256
/* Надпись скорости: правый край 438, ширина трёх цифр = 3×81 px = 243,
   +1 px запас. Раньше бокс был 256 и держал 13 px пустого места слева. */
#define SPEED_TXT_X  194
#define SPEED_TXT_W  244
/* Маршрут: две строки (длина + остаток времени) под цифрами скорости.
   Блок прижат вправо и вниз (низ второй строки = 172, край экрана);
   текст по левому краю. */
#define ROUTE_Y      129   /* вторая строка: 129+22 = 151, низ 151+21 = 172 */
#define ROUTE_LH      22   /* межстрочный интервал (hud_font_fuel) */
#define ROUTE_W      120   /* ширина блока маршрута */
#define ROUTE_X      (SPEED_TXT_X + SPEED_TXT_W)   /* левый край = 438, у правого края цифр скорости */
/* Знак ограничения скорости: заезжает на блок скорости на 15 px,
   по вертикали — по центру цифр скорости (центр 70). */
#define SIGN_OVERLAP  15
#define SIGN_Y        38
/* Камера: знак ограничения остаётся сверху (как обычный знак),
   значок камеры и дистанция — отдельной строкой под цифрами скорости, левее. */
#define CAM_X        (SPEED_TXT_X - 40)   /* левый край знака камеры (154) */
#define CAM_Y        38                    /* по центру цифр скорости (центр 70) */
#define CAM_EYE_W     38   /* img_cam_icon */
#define CAM_EYE_H     29
#define CAM_EYE_X    (CAM_X + (SIGN_D - CAM_EYE_W) / 2)   /* по центру cm_lim (167, центр 186) */
#define CAM_EYE_Y    118
#define CAM_DIST_X   (CAM_EYE_X + CAM_EYE_W + 4)   /* справа от значка камеры (209) */
#define CAM_DIST_Y   121
#define NAV_X        448   /* левый край области навигации 192 px            */
#define NAV_TOP_Y    1     /* верх строки дистанции/следующего манёвра       */
#define C_SIGN_WARN  0xff8080
#define C_NAV_ARROW  0x30b0f0   /* маршрут — голубой, как у Audi */
#define C_NAV_ROAD   0xffffff   /* слой дороги: серая заливка + белая кайма заложены в маске яркостью */
#define C_NAV_NEXT   0xa8a8a8
#define C_NAV_EXIT   0xffffff   /* номер съезда в центре кольца */

/* Панель полос навигации (G12/G2): под цифрами скорости. Правый край
   исключающий: 210 + 228 = 438 — ровно там, где начинается маршрут
   (route_lbl / route_time_lbl), поэтому панель его не задевает.
   Высота — от нижнего края экрана вверх до обводки цифр скорости (низ 115). */
#define LANES_X        210
#define LANES_Y        120
#define LANES_W        228      /* 210..437 */
#define LANES_H        52       /* 120..172 */
#define LANES_MAX_CELL 8        /* больше 8 полос протокол не присылает */
#define LANES_GAP      3        /* просвет между знаками соседних полос */
/* Знаки — высокие маски из tools/gen_lane_images.py: низ по нижнему краю экрана,
   верх — почти до верха панели. Ширина набора выбирается по числу полос. */
#define LANES_ARROW_Y  (LANES_H - LANE_ARROW_IMG_H)      /* 4 — верх знака */
#define LANES_KIND_Y   (LANES_H - LANE_KIND_IMG_H)       /* 38 — пиктограмма вплотную к низу,
                                                            иначе под ней виден хвост стрелки */
#define LANES_TWO_DY   10       /* вторая стрелка составной полосы — ниже на 10 px,
                                   иначе две маски сливаются и не читаются */
#define C_LANES_BG     0x0d1117
#define C_LANES_ACCENT C_NAV_ARROW   /* рекомендованная полоса — акцент навигации */
#define C_LANES_DIM    0x9a9a9a      /* остальные полосы — приглушённый серый */
#define C_LANES_KIND   0x8a8a8a

#define TOP_BAR_W    8           /* HUD_NAV_BAR_TOP: вертикальная полоска у правого края */
#define TOP_BAR_H    172         /* на всю высоту экрана, от y=0 до нижнего края */
#if HUD_NAV_BAR_TOP
#define NAV_DY       36          /* статичные стрелки: ниже строки дистанции, смещены вниз к центру зоны */
#define ANIM_DY      22          /* кадр анимации 192x130: подтянут к строке дистанции + вниз 7 px */
#else
#define NAV_DY       0
#define ANIM_DY      0
#endif
#define ANIM_DX      (-5)        /* анимированная стрелка: влево на 5 px */
#define C_BAR_ON     0x4a90d9
#define C_BAR_OFF    0x333333

/* ---------- хэндлы ---------- */
static lv_obj_t *sign_obj, *sign_lbl, *sign_end_line, *sign_car_l, *sign_car_r;
static lv_obj_t *spd_outline[8];          /* красная обводка цифр скорости при превышении */
static lv_obj_t *assist_box, *as_own, *as_front, *as_arcs, *as_line_l, *as_line_r;
/* Передняя машина в ACC: 5 масштабов под перспективу. 0 — ближняя (крупная),
   4 — дальняя (мелкая). Выбор по lead_travel (ACC_Abstandsindex). */
static lv_obj_t *jam_icon, *lim_icon;
static lv_obj_t *ps_box, *ps_tri;           /* предупреждение pre sense */

/* бар ускорения: ACC_SEG квадратов в каждую сторону от центра области стрелки */
#define ACC_SEG      8
#define ACC_SQ       8
#define ACC_PITCH    11
#define ACC_GAP_MID  3
#define ACC_Y        (172 - ACC_SQ)   /* самый низ экрана, подальше от дистанции до манёвра */
static lv_obj_t *acc_sq[2][ACC_SEG];
static lv_obj_t *fuel_bar;               /* расход топлива, правый край */
static lv_obj_t *arrow_ph, *arrow_road, *arrow_img, *arrow_lbl, *nav_dist_lbl, *next_img, *exit_lbl;
static lv_obj_t *anim_img;                 /* анимированная стрелка из /arrows.bin (кадр на чёрном фоне) */
static lv_obj_t *bar_seg[16];
static lv_obj_t *top_bar, *top_fill;      /* HUD_NAV_BAR_TOP: вертикальная шкала прогресса справа */
static lv_obj_t *route_lbl;              /* маршрут: строка 1 (длина) под цифрами скорости */
static lv_obj_t *route_time_lbl;         /* маршрут: строка 2 (остаток времени) */
static lv_obj_t *speed_lbl;
static lv_obj_t *acc_dot, *acc_speed_lbl;   /* acc_dot — значок установки скорости ACC */

/* Фоновое свечение поворотников: градиентная полоса 1/4 экрана от края */
#define GLOW_W        160    /* ¼ экрана — мигающее свечение поворотника */
#define GLOW_OPA      140    /* яркость большого свечения                 */
#define GLOW_SWA_W    220    /* Side Assist: warn — шире, ~⅓ экрана       */
#define GLOW_SWA_OPA  200    /* Side Assist: warn — ярче поворотника      */
#define GLOW_HINT_W   120    /* Side Assist: info — ровная подсказка      */
#define GLOW_HINT_OPA 160    /* ярче прежней, но без мигания             */
static lv_obj_t *glow_left, *glow_right;                     /* большие, мигают    */
static lv_obj_t *glow_left_small, *glow_right_small;         /* маленькие, ровные  */

static lv_obj_t *gear_lbl, *tank_icon, *tank_lbl;
static lv_obj_t *car_box, *car_part[6], *car_under[6];   /* FL FR RL RR HOOD TRUNK — как биты DOOR_* */
static lv_obj_t *link_lbl;
static bool link_pf;                    /* сопряжение не принято — значка источника нет */
static bool tsr_shown;                  /* кружок TSR показан — значок источника на его месте не рисуем */

/* ---------- мелкие помощники ---------- */
static void vis(lv_obj_t *o, bool v)
{
    bool hidden = lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN);
    if (v && hidden)        lv_obj_clear_flag(o, LV_OBJ_FLAG_HIDDEN);
    else if (!v && !hidden) lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
}

static void set_text(lv_obj_t *l, const char *s)
{
    const char *cur = lv_label_get_text(l);
    if (!cur || strcmp(cur, s) != 0) lv_label_set_text(l, s);
}

static void set_text_color(lv_obj_t *o, uint32_t hex)
{
    lv_color_t c = lv_color_hex(hex);
    if (lv_obj_get_style_text_color(o, LV_PART_MAIN).full != c.full)
        lv_obj_set_style_text_color(o, c, 0);
}

static void set_bg_color(lv_obj_t *o, uint32_t hex)
{
    lv_color_t c = lv_color_hex(hex);
    if (lv_obj_get_style_bg_color(o, LV_PART_MAIN).full != c.full)
        lv_obj_set_style_bg_color(o, c, 0);
}

static void set_border_color(lv_obj_t *o, uint32_t hex)
{
    lv_color_t c = lv_color_hex(hex);
    if (lv_obj_get_style_border_color(o, LV_PART_MAIN).full != c.full)
        lv_obj_set_style_border_color(o, c, 0);
}

static void set_font(lv_obj_t *o, const lv_font_t *f)
{
    if (lv_obj_get_style_text_font(o, LV_PART_MAIN) != f)
        lv_obj_set_style_text_font(o, f, 0);
}

static void set_img_color(lv_obj_t *o, uint32_t hex)
{
    /* Для масок ALPHA_8BIT цвет картинки = img_recolor, НО LVGL 8 берёт его,
       только если img_recolor_opa > 0 (иначе маска рисуется чёрной).
       Поэтому у всех таких картинок recolor_opa = COVER. */
    lv_color_t c = lv_color_hex(hex);
    if (lv_obj_get_style_img_recolor(o, LV_PART_MAIN).full != c.full)
        lv_obj_set_style_img_recolor(o, c, 0);
}

/* Плавное смешение цвета a -> b (t в 0..1) — для заливки знака при превышении. */
static uint32_t lerp_color(uint32_t a, uint32_t b, float t)
{
    int ar = (int)((a >> 16) & 0xFF), ag = (int)((a >> 8) & 0xFF), ab = (int)(a & 0xFF);
    int br = (int)((b >> 16) & 0xFF), bg = (int)((b >> 8) & 0xFF), bb = (int)(b & 0xFF);
    int r = ar + (int)((br - ar) * t + 0.5f);
    int g = ag + (int)((bg - ag) * t + 0.5f);
    int bl = ab + (int)((bb - ab) * t + 0.5f);
    return ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)bl;
}

/* Доля допуска превышения (0 = начало проявления на HUD_OVERSPEED_START %,
   1 = полный допуск 100 %; < 0 — ниже порога). Совпадает с обводкой скорости. */
static float overspeed_k(float speed_kmh, float lim_kmh, float tol)
{
    if (lim_kmh <= 0.0f) return -1.0f;
    float t = tol > 0.0f ? tol : 0.001f;   /* допуск 0 — красный при любом превышении */
    float st = HUD_OVERSPEED_START / 100.0f;
    return ((speed_kmh - lim_kmh) / t - st) / (1.0f - st);
}

static const char *gear_text(uint8_t g)
{
    switch (g) {
    case 1: return "P"; case 2: return "R"; case 3: return "N"; case 4: return "D";
    case 5: return "S"; case 6: return "M"; case 8: return "E"; case 12: return "Offroad";
    default: return NULL;
    }
}

enum { SIGN_HIDE, SIGN_LIMIT, SIGN_END, SIGN_RAW, SIGN_NOOVT };

typedef struct { uint8_t mode; uint16_t val; uint8_t src; } SignItem;   /* src: 0 —, 1 VZE, 2 PSD */

/* Код VZE -> знак. allow_fallback: для основного знака можно взять ACC_Tempolimit
   и показать сырой код; для дополнительных знаков 2/3 — только то, что точно известно. */
static SignItem vze_eval(uint8_t code, bool suppress, uint8_t tl, bool allow_fallback)
{
    SignItem it = { SIGN_HIDE, 0, 1 };
    if (!code || suppress) return it;
    const VzeEntry *e = &vze_table[code];
    if (e->type == VZE_LIMIT)               { it.mode = SIGN_LIMIT; it.val = e->value; }
    else if (e->type == VZE_END_LIMIT)      { it.mode = SIGN_END; }
    else if (e->type == VZE_NO_OVERTAKE)    { it.mode = SIGN_NOOVT; }
    else if (e->type != VZE_UNKNOWN)        { it.mode = SIGN_HIDE; }
    else if (vze_linear_kmh(code))          { it.mode = SIGN_LIMIT; it.val = vze_linear_kmh(code); }
    else if (!allow_fallback)               { it.mode = SIGN_HIDE; }
    else if (tl == ACC_TEMPOLIMIT_END)      { it.mode = SIGN_END; }
    else if (acc_tempolimit_kmh(tl))        { it.mode = SIGN_LIMIT; it.val = acc_tempolimit_kmh(tl); }
    else                                    { it.mode = SIGN_RAW; it.val = code; }
    return it;
}

/* ---------- камеры фиксации скорости (HUD_CAMS), на месте диагностики под знаком ---------- */
static bool g_cam_active;                 /* камера сейчас показана: диагностика уступает место */
static volatile uint8_t g_units, g_tol;   /* определены ниже (tentative definition) */
static volatile bool g_cams_on, g_cam_beep;
static volatile uint8_t g_cam_src;
#define PHONE_CAM_ID 0xFFFFFFFEu   /* synthetic id for the phone G6 camera stream */
#if HUD_CAMS
static lv_obj_t *car_img(lv_obj_t *parent, const lv_img_dsc_t *src, int x, int y, uint32_t col);
static volatile uint8_t g_lang;   /* определён ниже */
static lv_obj_t *cm_sq, *cm_disc, *cm_lim, *cm_dist, *cm_eye;

/* Знак камеры — на месте обычного знака, того же размера (64 px), самый приоритетный:
   круглый знак ограничения (Ø52, кольцо 6) на жёлтом квадрате, под ним значок камеры со вспышкой и расстояние. */
static void cams_build(lv_obj_t *scr)
{
    cm_sq = lv_obj_create(scr);
    lv_obj_set_size(cm_sq, SIGN_D, SIGN_D); lv_obj_set_pos(cm_sq, CAM_X, CAM_Y);
    lv_obj_set_style_radius(cm_sq, 6, 0);
    lv_obj_set_style_bg_color(cm_sq, lv_color_hex(C_YELLOW), 0);
    lv_obj_set_style_border_width(cm_sq, 0, 0);
    lv_obj_set_style_pad_all(cm_sq, 0, 0);
    lv_obj_clear_flag(cm_sq, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);

    cm_disc = lv_obj_create(cm_sq);                     /* круглый знак ограничения камеры */
    lv_obj_set_size(cm_disc, 52, 52); lv_obj_set_pos(cm_disc, 6, 6);
    lv_obj_set_style_radius(cm_disc, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(cm_disc, lv_color_black(), 0);
    lv_obj_set_style_border_color(cm_disc, lv_color_hex(C_LABEL_GRAY), 0);
    lv_obj_set_style_border_width(cm_disc, 2, 0);
    lv_obj_set_style_pad_all(cm_disc, 0, 0);
    lv_obj_clear_flag(cm_disc, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    cm_lim = lv_label_create(cm_disc);  lv_label_set_text(cm_lim, "");
    lv_obj_set_style_text_font(cm_lim, &hud_font_sign2, 0);
    lv_obj_set_style_text_color(cm_lim, lv_color_white(), 0);
    lv_obj_center(cm_lim);

    /* значок камеры со вспышкой — под цифрами скорости, слева; дистанция справа от него */
    cm_eye = car_img(scr, &img_cam_icon, CAM_EYE_X, CAM_EYE_Y, C_YELLOW);

    cm_dist = lv_label_create(scr);  lv_label_set_text(cm_dist, "");
    lv_obj_set_style_text_font(cm_dist, &hud_font_route, 0);
    lv_obj_set_style_text_color(cm_dist, lv_color_hex(C_YELLOW), 0);
    lv_label_set_long_mode(cm_dist, LV_LABEL_LONG_CLIP);
    lv_obj_set_style_text_align(cm_dist, LV_TEXT_ALIGN_LEFT, 0);
    lv_obj_set_width(cm_dist, 90); lv_obj_set_pos(cm_dist, CAM_DIST_X, CAM_DIST_Y);   /* справа от значка камеры */

    lv_obj_add_flag(cm_sq, LV_OBJ_FLAG_HIDDEN); lv_obj_add_flag(cm_dist, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(cm_eye, LV_OBJ_FLAG_HIDDEN);
}

/* true — камера впереди показана. *lim_for_speed уменьшается до лимита камеры вблизи неё. */
static bool cams_update(uint32_t now, const HudData *d, uint16_t *lim_for_speed)
{
    static uint32_t beeped = 0xFFFFFFFFu;
    cam_hit_t h = {0}; bool hit = false;
    g_diag.ticks++;
    if (d->valid & V_SPEED) { if (d->speed_kmh > g_diag.max_spd) g_diag.max_spd = d->speed_kmh; }

    bool local_enabled = g_cams_on && (g_cam_src == 0 || g_cam_src == 2);
    bool gate = false;
    if (!g_cams_on) g_diag.no_cams_on++;
    else if (local_enabled) {
        if (!hud_cams_ready())              g_diag.no_db++;
        else if (!(d->valid & V_GPS))       g_diag.no_gps++;
        else if (!(d->valid & V_HDG))       g_diag.no_hdg++;
        else if (!(d->valid & V_SPEED))     g_diag.no_spd++;
        else if (d->gps_fix != 3)           g_diag.no_fix++;
        else if (d->gps_sat < 4)            g_diag.no_sat++;
        else if (d->gps_hdop_x10 > HUD_CAM_MAX_HDOP_X10) g_diag.no_hdop++;
        else if (d->gps_hdg_x10 == 0xFFFF)  g_diag.no_hdg_val++;
        else if (d->speed_kmh < HUD_CAM_MIN_SPEED_KMH)   g_diag.too_slow++;
        else gate = true;
    }

    cam_hit_t local_h = {0}; bool local_hit = false;
    if (gate) {
        g_diag.q_run++; g_diag.lat_e6 = d->gps_lat_e6; g_diag.lon_e6 = d->gps_lon_e6;
        local_hit = cam_query(now, d->gps_lat_e6 / 1e6, d->gps_lon_e6 / 1e6, d->gps_hdg_x10 / 10.0f, (float)d->speed_kmh, &local_h);
        if (local_hit) g_diag.q_hit++;
    }

    /* Диагностика гейта локальной базы: раз в 2 с видно, чего не хватает. */
    static uint32_t s_gate_log_ms = 0;
    if (local_enabled && (now - s_gate_log_ms) >= 2000u) {
        s_gate_log_ms = now;
        arduino_printf("[cam] src=%u db=%d gps=%d hdg=%d spd=%d fix=%u sat=%u hdop=%u hv=%u v=%u gate=%d run=%lu hit=%lu\n",
                       (unsigned)g_cam_src, (int)hud_cams_ready(),
                       (d->valid & V_GPS) ? 1 : 0, (d->valid & V_HDG) ? 1 : 0,
                       (d->valid & V_SPEED) ? 1 : 0, (unsigned)d->gps_fix, (unsigned)d->gps_sat,
                       (unsigned)d->gps_hdop_x10, (unsigned)d->gps_hdg_x10,
                       (unsigned)d->speed_kmh, gate ? 1 : 0,
                       (unsigned long)g_diag.q_run, (unsigned long)g_diag.q_hit);
    }
    /* Условия допуска на миг не выполнились (курс/HDOP/скорость/GNSS мигнули) — камеру не гасим сразу,
       иначе на её месте на мгновение вспыхивает обычный знак (VZE/PSD). Если запрос шёл и камеры нет — это настоящий конец. */
    static cam_hit_t s_h_last; static uint32_t s_t_last = 0; static bool s_was = false;
    if (local_enabled) {
        if (local_hit) { s_h_last = local_h; s_t_last = now; s_was = true; }
        else if (!gate && g_cams_on && s_was && (now - s_t_last) <= 1500) {
            float left = s_h_last.dist_m - d->speed_kmh / 3.6f * (now - s_t_last) / 1000.0f;   /* расстояние продолжает уменьшаться */
            if (left > 0) { local_h = s_h_last; local_h.dist_m = left; local_hit = true; } else s_was = false;
        }
        else s_was = false;
    } else s_was = false;

    /* Телефонная камера G6: только расстояние, без лимита и направления. */
    cam_hit_t phone_h = {0}; bool phone_hit = false;
    float phone_dist = 0;
    if (g_cams_on && (g_cam_src == 1 || g_cam_src == 2) &&
        nav_bridge_camera(&phone_dist) && phone_dist > 0) {
        phone_h.dist_m = phone_dist;
        phone_h.idx = PHONE_CAM_ID;
        phone_h.dir_deg = 0xFFFF;
        phone_hit = true;
    }

    if (g_cams_on) {
        if (g_cam_src == 1) { hit = phone_hit; h = phone_h; }
        else if (g_cam_src == 2) {
            if (phone_hit && (!local_hit || phone_h.dist_m < local_h.dist_m)) { hit = true; h = phone_h; }
            else { hit = local_hit; h = local_h; }
        } else { hit = local_hit; h = local_h; }
    }

    g_cam_active = hit;
    vis(cm_sq, hit); vis(cm_dist, hit); vis(cm_eye, hit);
    if (hit) vis(sign_obj, false);                      /* знак камеры приоритетнее обычного знака */
    if (!hit) { beeped = 0xFFFFFFFFu; return false; }

    char b[16];
    if (g_units == HUD_UNITS_MI) snprintf(b, sizeof b, "%dft", (int)(h.dist_m * 3.281f / 50) * 50);
    else                         snprintf(b, sizeof b, "%d%s",  (int)(h.dist_m / 10) * 10, g_lang == HUD_LANG_EN ? "m" : "м");   /* без пробела: 330м / 330m */
    set_text(cm_dist, b);
    if (h.limit) snprintf(b, sizeof b, "%u", h.limit); else snprintf(b, sizeof b, "?");
    set_font(cm_lim, h.limit >= 100 ? &hud_font_sign3 : &hud_font_sign2);
    set_text(cm_lim, b); lv_obj_center(cm_lim);

    bool over = h.limit && d->speed_kmh > h.limit + g_tol;
    uint32_t cf = 0x000000;
    if (h.limit && (d->valid & V_SPEED)) {
        float k = overspeed_k((float)d->speed_kmh, (float)h.limit, (float)g_tol);
        if (k >= 1.0f)          cf = ((now % 500) < 250) ? HUD_OVERSPEED_COLOR : 0x000000;
        else if (k > 0.0f)      cf = lerp_color(0x000000, HUD_OVERSPEED_COLOR, k);
    }
    set_bg_color(cm_disc, cf);
    lv_obj_set_style_img_recolor(cm_eye, lv_color_hex(over ? 0xff3030 : C_YELLOW), 0);

    if (h.idx != beeped) {                              /* новая камера */
        beeped = h.idx;
        g_diag.shown++; g_diag.last_idx = h.idx; g_diag.last_lim = h.limit; g_diag.last_dist_m = (uint16_t)h.dist_m; g_diag.last_spd = d->speed_kmh;
        arduino_printf("[cam] #%lu лимит %u с %.0f м, v=%u, курс %u/кам %d\n", (unsigned long)h.idx, h.limit,
                       h.dist_m, d->speed_kmh, d->gps_hdg_x10 / 10, (int)h.dir_deg);
        if (g_cam_beep && h.limit && d->speed_kmh > h.limit) hud_sound_play(hud_snd_swa_beep, hud_snd_swa_beep_len);
    }
    if (h.limit && h.dist_m <= HUD_CAM_OVERSPEED_M && (*lim_for_speed == 0 || h.limit < *lim_for_speed))
        *lim_for_speed = h.limit;
    return true;
}
#endif

/* ---------- панель полос навигации (G12 / G2) ----------
   Данные — nav_bridge_lanes(): декодер уже выбрал G12 над G2 и пересчитал G2
   в маску. Знаки и пиктограммы — растровые маски из tools/gen_lane_images.py
   (LV_IMG_CF_ALPHA_4BIT), цвет задаётся перекраской. Пропорции повторяют схему
   protocol/tools/lane_glyphs.py: у поворота «из противоположного ряда» хвост
   начинается со смещением в другую сторону, поэтому leftfromright / rightfromleft
   не равны left90 / right90. */
#if HUD_LANES_PANEL

static lv_obj_t *lanes_panel;
static nav_lanes_v2_t lane_now;      /* состав, который рисуем */
static bool lane_have;               /* есть что рисовать */
static uint32_t lane_sig;            /* состав последней отрисовки — не перерисовывать зря */
/* Растровая панель (type=3 G13): буфер принадлежит nav_proto.c и живёт до
   следующей картинки, поэтому здесь храним только указатель и размеры. */
static const uint8_t *lane_raster;
static uint8_t lane_raster_w, lane_raster_h;
static uint32_t lane_raster_sig;

/* Уровни 0..3 из G13: 0 — фон, 1 — приглушённая полоса, 2 — обычная,
   3 — рекомендованная. Рисуем серым по тёмному фону, как просили. */
static lv_color_t lane_level_color(uint8_t level)
{
    switch (level) {
    case 1: return lv_color_hex(0x4A4A4A);
    case 2: return lv_color_hex(0x9E9E9E);
    default: return lv_color_hex(0xFFFFFF);
    }
}

/* Растр рисуется 1:1 и центрируется в панели: телефон присылает картинку с
   сохранением пропорций (высота ≤ 32), растягивать её нельзя — стрелки
   потеряют форму. */
static void lanes_draw_raster(lv_draw_ctx_t *ctx, const lv_area_t *box)
{
    if (lane_raster == NULL || lane_raster_w == 0 || lane_raster_h == 0) return;
    int ox = box->x1 + (LANES_W - lane_raster_w) / 2;
    int oy = box->y1 + (LANES_H - lane_raster_h) / 2;
    if (ox < box->x1) ox = box->x1;
    if (oy < box->y1) oy = box->y1;

    lv_draw_rect_dsc_t dsc;
    lv_draw_rect_dsc_init(&dsc);
    dsc.bg_opa = LV_OPA_COVER;
    dsc.radius = 0;

    for (int y = 0; y < lane_raster_h; y++) {
        const uint8_t *row = lane_raster + (size_t)y * lane_raster_w;
        int x = 0;
        while (x < lane_raster_w) {
            uint8_t level = row[x];
            int run = 1;
            while (x + run < lane_raster_w && row[x + run] == level) run++;
            if (level != 0) {
                lv_area_t r;
                r.x1 = (lv_coord_t)(ox + x);
                r.y1 = (lv_coord_t)(oy + y);
                r.x2 = (lv_coord_t)(ox + x + run - 1);
                r.y2 = (lv_coord_t)(oy + y);
                dsc.bg_color = lane_level_color(level);
                lv_draw_rect(ctx, &dsc, &r);
            }
            x += run;
        }
    }
}

/* Панель — один объект LVGL: знаки и пиктограммы рисуются в обработчике
   DRAW_POST. Отдельные объекты на каждую полосу съедали пул LVGL
   (lv_mem_realloc: out of memory → assert в шрифте → паника), поэтому здесь
   только lv_draw_img по готовым маскам, без дочерних объектов.
   Знаки стоят плотной группой по центру панели: берётся самый крупный набор
   (32 / 30 / 25 px), при котором группа ещё влезает в ширину панели. */
static void lanes_draw_cb(lv_event_t *e)
{
    lv_obj_t *obj = lv_event_get_target(e);
    lv_draw_ctx_t *ctx = lv_event_get_draw_ctx(e);
    lv_area_t box;
    lv_obj_get_coords(obj, &box);

    if (lane_raster != NULL) { lanes_draw_raster(ctx, &box); return; }
    if (!lane_have) return;

    int count = lane_now.count;
    if (count < 1) return;
    if (count > LANES_MAX_CELL) count = LANES_MAX_CELL;

    int bits[LANES_MAX_CELL][2];
    int nbits[LANES_MAX_CELL];
    for (int i = 0; i < count; i++) {
        nbits[i] = 0;
        for (int b = 0; b < 13 && nbits[i] < 2; b++)
            if (lane_now.mask[i] & (1u << b)) bits[i][nbits[i]++] = b;
    }

    /* Самый широкий набор, при котором все знаки влезают в панель. */
    const LaneArrowSet *set = &lane_arrow_sets[LANE_ARROW_SET_COUNT - 1];
    int aw = set->w, total = 0;
    for (int s = 0; s < LANE_ARROW_SET_COUNT; s++) {
        aw = lane_arrow_sets[s].w;
        total = count * aw + LANES_GAP * (count - 1);
        if (total <= LANES_W || s == LANE_ARROW_SET_COUNT - 1) { set = &lane_arrow_sets[s]; break; }
    }

    int x  = box.x1 + (LANES_W - total) / 2;
    int y0 = box.y1 + LANES_ARROW_Y;                     /* знак растёт от нижнего края */

    lv_draw_img_dsc_t dsc;
    lv_draw_img_dsc_init(&dsc);
    dsc.recolor_opa = LV_OPA_COVER;

    for (int i = 0; i < count; i++) {
        dsc.recolor = lv_color_hex(lane_now.recommended[i] ? C_LANES_ACCENT : C_LANES_DIM);
        /* Знаки растут от центра низа, поэтому составная полоса (2 бита) —
           это две маски друг на друге: одна стрелка с веткой. Вторую опускаем
           на LANES_TWO_DY, иначе при близких направлениях знаки сливаются. */
        for (int s = 0; s < nbits[i]; s++) {
            int dy = (s == 1) ? LANES_TWO_DY : 0;
            lv_area_t r;
            r.x1 = (lv_coord_t)x;
            r.y1 = (lv_coord_t)(y0 + dy);
            r.x2 = (lv_coord_t)(x + aw - 1);
            r.y2 = (lv_coord_t)(y0 + dy + set->h - 1);
            lv_draw_img(ctx, &dsc, &r, set->imgs[bits[i][s]]);
        }

        int kind = lane_now.kind[i];                     /* 1..4 — тип полосы */
        if (kind >= 1 && kind <= 4) {
            /* Пиктограмма лежит на стрелке: под ней тёмная подложка, чтобы знак
               оставался читаемым поверх хвоста. */
            int kx = x + (aw - LANE_KIND_IMG_W) / 2;
            int ky = box.y1 + LANES_KIND_Y;
            lv_draw_rect_dsc_t bg;
            lv_draw_rect_dsc_init(&bg);
            bg.bg_color = lv_color_hex(C_LANES_BG);
            bg.bg_opa = LV_OPA_COVER;
            bg.radius = 2;
            lv_area_t br;
            br.x1 = (lv_coord_t)(kx - 1);
            br.y1 = (lv_coord_t)(ky - 1);
            br.x2 = (lv_coord_t)(kx + LANE_KIND_IMG_W);
            br.y2 = (lv_coord_t)(ky + LANE_KIND_IMG_H);
            lv_draw_rect(ctx, &bg, &br);

            dsc.recolor = lv_color_hex(C_LANES_KIND);
            lv_area_t r;
            r.x1 = (lv_coord_t)kx;
            r.y1 = (lv_coord_t)ky;
            r.x2 = (lv_coord_t)(kx + LANE_KIND_IMG_W - 1);
            r.y2 = (lv_coord_t)(ky + LANE_KIND_IMG_H - 1);
            lv_draw_img(ctx, &dsc, &r, lane_kind_imgs[kind - 1]);
        }
        x += aw + LANES_GAP;
    }
}

static void lanes_build(lv_obj_t *scr)
{
    lanes_panel = lv_obj_create(scr);
    lv_obj_set_size(lanes_panel, LANES_W, LANES_H);
    lv_obj_set_pos(lanes_panel, LANES_X, LANES_Y);
    lv_obj_set_style_radius(lanes_panel, 10, 0);
    lv_obj_set_style_bg_color(lanes_panel, lv_color_hex(C_LANES_BG), 0);
    lv_obj_set_style_bg_opa(lanes_panel, 210, 0);          /* полупрозрачный тёмный фон */
    lv_obj_set_style_border_width(lanes_panel, 0, 0);      /* без обводки */
    lv_obj_set_style_pad_all(lanes_panel, 0, 0);
    lv_obj_clear_flag(lanes_panel, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(lanes_panel, lanes_draw_cb, LV_EVENT_DRAW_POST, NULL);
    lv_obj_add_flag(lanes_panel, LV_OBJ_FLAG_HIDDEN);
}

/* Демонстрационные наборы полос для HUD_SRC_FAKE: без телефона панель иначе
   всегда скрыта. Набор меняется каждые 6 с и покрывает всё, что умеет G12:
   составные полосы, типы ОТ, неизвестный знак, разворот, перестроение и
   перекрёстный поворот. В сборках с реальным источником кода нет. */
#if HUD_DATA_SOURCE == HUD_SRC_FAKE
static bool lanes_demo(nav_lanes_v2_t *out, uint32_t now)
{
    /* mask: 0 straight, 1 left45, 2 left90, 3 left135, 4 left180,
       5 right45, 6 right90, 7 right135, 8 right180, 9 leftshift,
       10 rightshift, 11 leftfromright, 12 rightfromleft */
    static const uint16_t masks[][8] = {
        { 0x0041u, 0x0001u, 0x0001u, 0x0001u },             /* прямо|направо + три прямо */
        { 0x0004u, 0x0001u },                                /* налево + прямо */
        { 0x0001u, 0x0001u, 0x0001u },                       /* две полосы ОТ */
        { 0x000Au, 0x0001u, 0x0001u, 0x0001u, 0x0020u },      /* плавно влево/резко влево */
        { 0x0000u },                                         /* знак не распознан */
        { 0x0001u, 0x0001u, 0x0001u, 0x0001u, 0x0001u, 0x0001u, 0x0001u, 0x0001u },
        { 0x0100u, 0x0040u },                                /* разворот вправо + направо */
        { 0x0800u, 0x0001u, 0x1000u },                       /* налево из правого / направо из левого */
    };
    static const uint8_t kinds[][8] = {
        { 0, 0, 0, 0 },
        { 0, 0 },
        { 0, 1, 1 },                                         /* автобус */
        { 0, 0, 0, 0, 0 },
        { 2 },                                               /* трамвай при неизвестном знаке */
        { 0, 0, 0, 3, 0, 0, 0, 0 },                          /* вело */
        { 0, 0 },
        { 0, 4, 0 },                                         /* такси */
    };
    static const uint8_t counts[] = { 4, 2, 3, 5, 1, 8, 2, 3 };
    static const uint8_t rec[] = { 0x01u, 0x01u, 0x01u, 0x00u, 0x00u, 0x10u, 0x01u, 0x01u };

    const size_t sets = sizeof(counts) / sizeof(counts[0]);
    size_t idx = (size_t)((now / 6000u) % sets);
    memset(out, 0, sizeof *out);
    out->present = true;
    out->count = counts[idx];
    for (uint8_t i = 0; i < out->count; i++) {
        out->mask[i] = masks[idx][i];
        out->kind[i] = kinds[idx][i];
        out->recommended[i] = (rec[idx] >> i) & 1u;
    }
    return true;
}
#endif

/* Панель — последней в тике отрисовки: пока она видима, cm_dist и квадраты бара
   ускорения скрыты. Когда полосы пропали, этот же тик их уже показал выше, и
   здесь мы их не трогаем — возвращаются без мерцания. */
static void lanes_update(uint32_t now)
{
    nav_lanes_v2_t lanes;
    const uint8_t *raster = nav_bridge_lanes_bitmap(&lane_raster_w, &lane_raster_h, now);
    if (raster != NULL) {
        /* Растр приоритетнее структурной панели: он приходит с экрана и
           повторяет Навигатор один в один, включая типы полос. */
        uint32_t sig = (uint32_t)lane_raster_w * 131u + (uint32_t)lane_raster_h * 7u;
        for (int i = 0; i < 16; i++) sig = sig * 33u + raster[i * 97u % (lane_raster_w * lane_raster_h)];
        lane_raster = raster;
        vis(lanes_panel, true);
        if (sig != lane_raster_sig) {
            lane_raster_sig = sig;
            lv_obj_invalidate(lanes_panel);
        }
#if HUD_CAMS
        vis(cm_dist, false);
#endif
        for (int sd = 0; sd < 2; sd++)
            for (int i = 0; i < ACC_SEG; i++) vis(acc_sq[sd][i], false);
        return;
    }
    lane_raster = NULL;
    bool show = nav_bridge_lanes(&lanes, now) && lanes.count >= 1;
#if HUD_DATA_SOURCE == HUD_SRC_FAKE
    if (!show) show = lanes_demo(&lanes, now);
#endif
    vis(lanes_panel, show);
    if (!show) {
        lane_have = false;
        return;
    }

    uint32_t sig = (uint32_t)lanes.count * 2654435761u;
    for (int i = 0; i < lanes.count && i < LANES_MAX_CELL; i++)
        sig = sig * 33u + (uint32_t)(lanes.mask[i] & 0x1FFFu) +
              ((uint32_t)lanes.kind[i] << 13) + ((uint32_t)lanes.recommended[i] << 17);
    if (sig != lane_sig || !lane_have) {
        lane_sig = sig;
        lane_now = lanes;
        lane_have = true;
        lv_obj_invalidate(lanes_panel);        /* перерисовать одним объектом */
    }

#if HUD_CAMS
    vis(cm_dist, false);                       /* дистанция камеры — в этой же полосе */
#endif
    for (int sd = 0; sd < 2; sd++)
        for (int i = 0; i < ACC_SEG; i++) vis(acc_sq[sd][i], false);
}
#endif /* HUD_LANES_PANEL */

static int tsr_text_w(lv_obj_t *l, const lv_font_t *f)
{
    lv_point_t p = {0, 0};
    lv_txt_get_size(&p, lv_label_get_text(l), f, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    return p.x;
}

/* середина свободного места верхней строки между «сколько заправить» и передачей
   (зона скорости 182..438) */
static int top_gap_cx(void)
{
    int left = SPEED_X, right = SPEED_X + SPEED_W;
    if (!lv_obj_has_flag(tank_lbl, LV_OBJ_FLAG_HIDDEN)) left = SPEED_X + 20 + tsr_text_w(tank_lbl, &hud_font_fuel);
    if (!lv_obj_has_flag(gear_lbl, LV_OBJ_FLAG_HIDDEN)) right = SPEED_X + SPEED_W - tsr_text_w(gear_lbl, &hud_font_gear);
    return (left + right) / 2;
}

#if HUD_TSR_STATE
#define C_TSR_YELLOW 0xffcc00
#define C_TSR_GREEN  0x00c800
#define C_TSR_RED    0xe60000
#define TSR_D        10                  /* диаметр кружка, px */
static lv_obj_t *tsr_dot;               /* заполненный кружок в верхней строке: между «сколько заправить» и передачей */

static void tsr_build(lv_obj_t *scr)
{
    tsr_dot = lv_obj_create(scr);
    lv_obj_remove_style_all(tsr_dot);
    lv_obj_set_size(tsr_dot, TSR_D, TSR_D);
    lv_obj_set_pos(tsr_dot, 520 - TSR_D / 2, 11 - TSR_D / 2);
    lv_obj_set_style_radius(tsr_dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(tsr_dot, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(tsr_dot, lv_color_hex(C_TSR_YELLOW), 0);
    lv_obj_clear_flag(tsr_dot, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(tsr_dot, LV_OBJ_FLAG_HIDDEN);
}

static void tsr_update(const HudData *d, bool vze_on)
{
    bool show = vze_on && (d->valid & V_SIGN) && (d->tsr_hint == 0 || d->tsr_hint == 3 || d->tsr_hint == 5);
    if (show) {
        uint32_t col = d->tsr_hint == 3 ? C_TSR_GREEN : d->tsr_hint == 5 ? C_TSR_RED : C_TSR_YELLOW;
        set_bg_color(tsr_dot, col);
        /* по центру между правым краем «сколько заправить» и левым краем передачи (если их нет — края зоны 182..438) */
        int cx = top_gap_cx();
        if (lv_obj_get_x(tsr_dot) != cx - TSR_D / 2) lv_obj_set_x(tsr_dot, cx - TSR_D / 2);
    }
    tsr_shown = show;
    vis(tsr_dot, show);
}
#endif

#if HUD_PSD_DIAG
/* ---------- диагностика привязки к карте (HUD_PSD_DIAG), под знаком ---------- */
#define DG_OFF 0x444444
static lv_obj_t *dg_dot, *dg_cc, *dg_src, *dg_bar[3], *dg_home, *dg_gps;


static void diag_build(lv_obj_t *scr)
{
    dg_dot = lv_obj_create(scr);
    lv_obj_set_size(dg_dot, 12, 12); lv_obj_set_pos(dg_dot, 3, 72);
    lv_obj_set_style_radius(dg_dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_border_width(dg_dot, 0, 0);
    lv_obj_set_style_bg_color(dg_dot, lv_color_hex(C_GRAY), 0);
    lv_obj_clear_flag(dg_dot, LV_OBJ_FLAG_SCROLLABLE);

    dg_cc = lv_label_create(scr);  lv_label_set_text(dg_cc, "");
    lv_obj_set_style_text_font(dg_cc, LV_FONT_DEFAULT, 0); lv_obj_set_pos(dg_cc, 20, 70);
    dg_src = lv_label_create(scr); lv_label_set_text(dg_src, "");
    lv_obj_set_style_text_font(dg_src, LV_FONT_DEFAULT, 0); lv_obj_set_pos(dg_src, 46, 70);

    for (int i = 0; i < 3; i++) {                      /* полоски 5/9/13 px, общий низ y=106 */
        int h = 5 + 4 * i;
        dg_bar[i] = lv_obj_create(scr);
        lv_obj_set_size(dg_bar[i], 5, h); lv_obj_set_pos(dg_bar[i], 3 + 7 * i, 106 - h);
        lv_obj_set_style_radius(dg_bar[i], 0, 0);
        lv_obj_set_style_border_width(dg_bar[i], 0, 0);
        lv_obj_set_style_bg_color(dg_bar[i], lv_color_hex(DG_OFF), 0);
        lv_obj_clear_flag(dg_bar[i], LV_OBJ_FLAG_SCROLLABLE);
    }
    dg_home = lv_label_create(scr); lv_label_set_text(dg_home, LV_SYMBOL_HOME);
    lv_obj_set_style_text_font(dg_home, LV_FONT_DEFAULT, 0); lv_obj_set_pos(dg_home, 28, 92);
    dg_gps = lv_label_create(scr);  lv_label_set_text(dg_gps, LV_SYMBOL_GPS);
    lv_obj_set_style_text_font(dg_gps, LV_FONT_DEFAULT, 0); lv_obj_set_pos(dg_gps, 46, 92);
}

static void diag_update(uint32_t now, uint8_t src)
{
    psd_diag_t g; psd_get_diag(now, &g);
    char b[96];
    {   /* камера впереди — место занято ею */
        bool show = !g_cam_active;
        vis(dg_dot, show); vis(dg_cc, show); vis(dg_src, show); vis(dg_home, show); vis(dg_gps, show);
        for (int i = 0; i < 3; i++) vis(dg_bar[i], show);
    }

    /* точка: серая — PSD_05 молчит; зелёная — не Off-Road, категория сегмента != 7 (Init)
       и ADAS-качество сегмента 1 */
    if (!g.pos_fresh) set_bg_color(dg_dot, C_GRAY);
    else set_bg_color(dg_dot, (g.pos_err != 7 && g.cat_cur != 7 && g.adas_q) ? C_GREEN : 0xff3030);

    if (!g.m0_fresh) set_text(dg_cc, "--");
    else if (g.country == 178) set_text(dg_cc, "RU");
    else if (g.country == 20)  set_text(dg_cc, "BY");
    else { snprintf(b, sizeof b, "%u", g.country); set_text(dg_cc, b); }

    /* V — знак от VZE_01; для PSD вторая буква — источник знака в карте:
       A — VZA (ассистент), O — VZO (онлайн), B — оба */
    if (src == 2) {
        char t[3] = { 'P', g.sign_src_ok ? (g.sign_src == 2 ? 'O' : g.sign_src == 3 ? 'B' : 'A') : 0, 0 };
        set_text(dg_src, t);
    } else set_text(dg_src, src == 1 ? "V" : "");
    set_text_color(dg_src, src == 1 ? C_YELLOW : C_GREEN);

    int lvl = g.m0_fresh && g.qual_avail ? (g.qual_tempo + 1) / 2 : 0;
    for (int i = 0; i < 3; i++) set_bg_color(dg_bar[i], i < lvl ? C_GREEN : DG_OFF);

    set_text_color(dg_home, g.pos_fresh && g.urban_cur ? C_YELLOW : DG_OFF);
    set_text_color(dg_gps,  g.m0_fresh && g.guidance ? C_GREEN : DG_OFF);

    static uint32_t log_t = 0;
    if (now - log_t >= 10000u) {
        log_t = now;
        snprintf(b, sizeof b, "PSD diag n04=%lu q1=%lu c7=%lu n05=%lu off=%lu",
                 (unsigned long)g.n04, (unsigned long)g.n04_q1, (unsigned long)g.n04_cat7,
                 (unsigned long)g.n05, (unsigned long)g.n05_off);
        char l[256];
        snprintf(l, sizeof l, "%s | seg cat=%u adas=%u urb=%u pos=%u err=%u | mm=%u geo=%u cc=%u g=%u qa=%u qt=%u src=%u\n", b,
                 g.cat_cur, g.adas_q, g.urban_cur, g.pos_fresh, g.pos_err, g.mm_qual, g.geom_qual,
                 g.country, g.guidance, g.qual_avail, g.qual_tempo, g.sign_src);
        hud_log_write(l);
    }
}
#endif

/* Дистанция BAP (×10 + единица) -> текст. Шрифт hud_font_route содержит
   только символы 0x20..0x6D, поэтому из единиц доступны "m", "km", "mi". */
/* ---------- язык и единицы ---------- */
static volatile uint8_t g_lang  = HUD_LANG;
static volatile uint8_t g_units = HUD_UNITS;

void    hud_set_lang(uint8_t lang)   { g_lang  = lang  == HUD_LANG_EN  ? HUD_LANG_EN  : HUD_LANG_RU;  }
void    hud_set_units(uint8_t units) { g_units = units == HUD_UNITS_MI ? HUD_UNITS_MI : HUD_UNITS_KM; }
uint8_t hud_get_lang(void)           { return g_lang;  }
uint8_t hud_get_units(void)          { return g_units; }
static volatile bool    g_psd   = HUD_PSD_LIMITS;
static volatile bool    g_accel = HUD_ACCEL_BAR;
static volatile bool    g_vze   = HUD_VZE_SIGNS;
static volatile uint8_t g_fmode = HUD_FUEL_AVG ? 1 : 0;   /* полоска расхода: 0 мгновенный, 1 средний, 2 выкл */
static volatile bool    g_gal   = HUD_VOLUME_GAL;
void    hud_set_gallons(bool on)     { g_gal = on; }
bool    hud_get_gallons(void)        { return g_gal; }
void    hud_set_vze(bool on)         { g_vze = on; }
bool    hud_get_vze(void)            { return g_vze; }
void    hud_set_fuel_avg(bool on)    { g_fmode = on ? 1 : 0; }
bool    hud_get_fuel_avg(void)       { return g_fmode == 1; }
void    hud_set_fuel_mode(uint8_t m) { g_fmode = m > 2 ? 2 : m; }
uint8_t hud_get_fuel_mode(void)      { return g_fmode; }
static volatile uint8_t g_tank  = HUD_TANK_L;             /* объём бака, л (меню 30..90) */
void    hud_set_tank(uint8_t l)      { g_tank = l < 30 ? 30 : l > 90 ? 90 : l; }
uint8_t hud_get_tank(void)           { return g_tank; }
static volatile bool    g_cams_on  = HUD_CAMS_ON;         /* камеры: показ */
static volatile bool    g_cam_beep = HUD_CAM_BEEP;        /* камеры: сигнал */
static volatile uint8_t g_cam_src  = HUD_CAM_SRC;         /* камеры: 0 база, 1 телефон, 2 оба */
void    hud_set_cams(bool on)        { g_cams_on = on; }
bool    hud_get_cams(void)           { return g_cams_on; }
void    hud_set_cam_beep(bool on)    { g_cam_beep = on; }
bool    hud_get_cam_beep(void)       { return g_cam_beep; }
void    hud_set_cam_src(uint8_t src) { g_cam_src = src > 2 ? 0 : src; }
uint8_t hud_get_cam_src(void)        { return g_cam_src; }
static volatile bool    g_anim_on = HUD_ANIM_ON;          /* анимированные стрелки: показ (нужен /arrows.bin) */
void    hud_set_anim(bool on)        { g_anim_on = on; }
bool    hud_get_anim(void)           { return g_anim_on; }
void    hud_set_psd(bool on)         { g_psd = on; }
bool    hud_get_psd(void)            { return g_psd; }
void    hud_set_accel_bar(bool on)   { g_accel = on; }
bool    hud_get_accel_bar(void)      { return g_accel; }
static volatile uint8_t g_tol   = HUD_OVERSPEED_TOL_KMH;   /* допуск превышения, км/ч (меню 0..30) */
void    hud_set_overspeed_tol(uint8_t kmh) { g_tol = kmh > 30 ? 30 : kmh; }
uint8_t hud_get_overspeed_tol(void)  { return g_tol; }

typedef struct { const char *kmh, *m, *km, *h; } HudTxt;
static const HudTxt TXT_RU = { "км/ч", "м", "км", "ч" };
static const HudTxt TXT_EN = { "km/h", "m", "km", "h" };
static inline const HudTxt *txt(void) { return g_lang == HUD_LANG_EN ? &TXT_EN : &TXT_RU; }

/* скорость для показа: км/ч -> mph в режиме миль. Знаки не пересчитываются:
   на знаке — то, что написано на дорожном знаке */
static inline unsigned spd(unsigned kmh)
{
    return g_units == HUD_UNITS_MI ? (kmh * 1000u + 804u) / 1609u : kmh;
}

/* Дистанция BAP (x10 + единица MIB: 0 м, 1 км, 2 ярд, 3 фут, 4 миля, 5 1/4 мили) -> текст.
   В режиме миль метрика переводится: до 0.1 мили — футы (шаг 10), дальше — мили.
   Имперские единицы (если так настроен MMI) показываются как есть, ярды — в футах.
   Для имперских единиц сокращения латиницей на обоих языках (mi, ft). */
static void fmt_dist(char *b, size_t n, uint32_t x10, uint8_t unit)
{
    const HudTxt *t = txt();
    if (g_units == HUD_UNITS_MI && (unit == 0 || unit == 1)) {
        uint32_t m = (unit == 0) ? x10 / 10 : x10 * 100;            /* метры */
        if (m < 161) {
            uint32_t ft = ((m * 3281u + 500u) / 1000u + 5u) / 10u * 10u;
            snprintf(b, n, "%luft", (unsigned long)ft);
            return;
        }
        x10 = (m * 10u + 804u) / 1609u;                               /* мили x10 */
        unit = 4;
    }
    if (unit == 5) { x10 = x10 / 4; unit = 4; }                       /* 1/4 мили -> мили */
    if (unit == 2) { x10 = x10 * 3; unit = 3; }                       /* ярды -> футы (в шрифте нет 'y') */
    const char *u = (unit == 0) ? t->m : (unit == 1) ? t->km : (unit == 2) ? "" :
                    (unit == 3) ? "ft" : (unit == 4) ? "mi" : "";
    if (unit == 0 || unit == 2 || unit == 3 || x10 >= 100)
        snprintf(b, n, "%lu%s", (unsigned long)(x10 / 10), u);
    else
        snprintf(b, n, "%lu.%lu%s", (unsigned long)(x10 / 10), (unsigned long)(x10 % 10), u);
}

/* ---------- выбор стрелки по BAP ManeuverDescriptor ----------
   Direction: 0x00 прямо, 0x40 налево, 0x80 назад, 0xC0 направо.
   Коды MainElement — из handoff; неизвестные рисуются поворотом по Direction
   и один раз печатаются в Serial, чтобы дописать таблицу. */
static const NavImg *nav_pick(const NavSet *set, uint8_t main, uint8_t dir)
{
    uint8_t sec   = (uint8_t)(((dir + 8) >> 4) & 15);
    bool    right = dir > 0x80;
    switch (main) {
    case 0x00: case 0x01: return NULL;                  /* нет символа / нет данных — ничего не рисуем */
    case 0x03: return &set->arrived[0];                 /* Arrived               */
    case 0x09: case 0x0A: return NULL;                  /* расчёт маршрута ("...") */
    case 0x0B: return &set->turn[0];                     /* FollowStreet          */
    case 0x0F: return &set->exit[1];                     /* ExitRight             */
    case 0x10: return &set->exit[0];                     /* ExitLeft              */
    case 0x13: case 0x14:                               /* «съезд»: штатная навигация шлёт съезд с дороги кодом 0x13/0x14,
                                                           приборка рисует его как съезд (прямая дорога + ответвление), а не
                                                           как раздвоение. Сторона по Direction, при 0 — по коду */
        if (dir == 0) right = (main == 0x13);
        return &set->exit[right ? 1 : 0];
    case 0x15: case 0x16: return &set->round[sec];       /* Roundabout            */
    case 0x19: return &set->uturn[right ? 1 : 0];        /* U-turn                */
    case 0x0D: case 0x1C: return &set->turn[sec];       /* Turn / PrepareTurn    */
    default: {
#if HUD_LOG_BAP
        static uint8_t reported[32];                    /* битовая карта 0..255  */
        if (!(reported[main >> 3] & (1u << (main & 7)))) {
            reported[main >> 3] |= 1u << (main & 7);
            arduino_printf("[nav] неизвестный MainElement 0x%02X (dir 0x%02X) — рисую поворотом\n", main, dir);
        }
#endif
        return &set->turn[sec];
    }
    }
}

/* Имя анимации в arrows.bin (tools/gen_arrow_anim.py) по коду манёвра и направлению.
   false — для этого манёвра анимации нет (рисуем обычную стрелку). */
static bool anim_name(char *out, size_t n, uint8_t main, uint8_t dir)
{
    bool right = dir > 0x80;
    int  deg   = (int)(((unsigned)dir * 360u + 128u) / 256u);         /* против часовой от «прямо», 0..360 */
    switch (main) {
    case 0x00: case 0x01: case 0x09: case 0x0A: return false;
    case 0x0B: snprintf(out, n, "approach"); return true;                           /* FollowStreet */
    case 0x03: snprintf(out, n, dir == 0 ? "arrived_c" : right ? "arrived_r" : "arrived_l"); return true;
    case 0x0F: snprintf(out, n, "exit_r"); return true;
    case 0x10: snprintf(out, n, "exit_l"); return true;
    case 0x13: case 0x14:
        if (dir == 0) right = (main == 0x13);
        snprintf(out, n, right ? "exit_r" : "exit_l");
        return true;
    case 0x19: snprintf(out, n, right ? "uturn_lht" : "uturn_rht"); return true;
    case 0x15: case 0x16: {                                                        /* кольцо: угол съезда по часовой, шаг 45° */
        int cw = (360 - deg) % 360;
        int e  = ((cw + 22) / 45) * 45;
        if (e == 0 || e >= 360) e = HUD_LEFT_HAND_TRAFFIC ? 45 : 315;              /* «прямо» — ближайший к нему съезд */
        snprintf(out, n, "roundabout_%s_e%03d", HUD_LEFT_HAND_TRAFFIC ? "lht" : "rht", e);
        return true;
    }
    default: {                                                                     /* поворот (и неизвестные коды, как у обычных стрелок) */
        int mag = right ? 360 - deg : deg;                                         /* 0..180 */
        if (mag >= 172) { snprintf(out, n, right ? "uturn_lht" : "uturn_rht"); return true; }
        int st = ((mag + 7) / 15) * 15;
        if (st == 0) snprintf(out, n, "approach");                                 /* «прямо» — как FollowStreet */
        else         snprintf(out, n, right ? "turn_r%03d" : "turn_l%03d", st);
        return true;
    }
    }
}

/* ---------- автояркость по Dimmung_01 ---------- */
/* освещённость, лк: LS_Helligkeit_FW x6 (до 6126); когда датчик в потолке —
   верхняя граница диапазона по RLS_Vorfeldhelligkeit_Boost (0 — ярче 24413) */
static int light_lux(const HudData *d)
{
    static const uint16_t boost_lux[16] = { 30000, 24413, 22193, 20176, 18342, 16647, 15158, 13780,
                                            12527, 11388, 10353, 9412, 8556, 7778, 7071, 6428 };
    if ((d->valid & V_RLS) && d->rls_fw <= 1021) {
        if (d->rls_fw >= 1020 && d->rls_boost <= 15) return boost_lux[d->rls_boost];
        return d->rls_fw * 6;
    }
    /* нет RLS_01 — свой фоторезистор (GPIO5), если включён и откалиброван */
    { int l = hud_light_lux(); if (l >= 0) return l; }
    /* иначе — оценка по авто-яркости дисплеев (0 лк -> ~99, 6000 лк -> 253) */
    if ((d->valid & V_DIM) && d->dim_raw <= 253)
        return d->dim_raw <= 99 ? 0 : (d->dim_raw - 99) * 6000 / 154;
    return -1;
}

static void update_brightness(const HudData *d, uint32_t now)
{
    static int   cur   = -1;          /* реально выставлено в ШИМ        */
    static float cur_f = -1.0f;       /* сглаженная (EMA) подсветка      */
    hud_light_poll();
    int lux = light_lux(d);

    /* колёсико 0..1: BCM1_04; нет — DI_KL_58xd в темноте; нет — по умолчанию */
    float w;
    if (d->valid & V_WHEEL)                                       w = (d->wheel_pct - 1) / 99.0f;
    else if ((d->valid & V_DIM) && d->dim_raw <= 100 && lux <= 0) w = (d->dim_raw - 10) / 90.0f;
    else                                                          w = (HUD_WHEEL_DEFAULT - 1) / 99.0f;
    if (w < 0) w = 0;
    if (w > 1) w = 1;

    int target = HUD_BRIGHT_NO_DATA;
    float t = 0;                                  /* объявлено здесь — нужно ниже в логе */
    if (lux >= 0) {
        /* освещённость 0..1, логарифмически между DARK и BRIGHT */
        float lo = log10f(HUD_LIGHT_LUX_DARK + 10.0f), hi = log10f(HUD_LIGHT_LUX_BRIGHT + 10.0f);
        t = (log10f(lux + 10.0f) - lo) / (hi - lo);
        if (t < 0) t = 0;
        if (t > 1) t = 1;
        float dark   = HUD_BR_DARK_WHEEL_MIN   + (HUD_BR_DARK_WHEEL_MAX   - HUD_BR_DARK_WHEEL_MIN)   * w;
        float bright = HUD_BR_BRIGHT_WHEEL_MIN + (HUD_BR_BRIGHT_WHEEL_MAX - HUD_BR_BRIGHT_WHEEL_MIN) * w;
        target = (int)(dark + (bright - dark) * t + 0.5f);
    }
    if (now < 1500) return;                    /* подсветка ещё не инициализирована в setup() */

        /* ---- EMA: постоянная времени HUD_BRIGHT_SMOOTH_MS ----
         *      expf, чтобы время реакции не зависело от частоты вызова lv_timer (50 мс). */
        if (cur < 0) {
            cur_f = target;                        /* первый вызов — без сглаживания */
        } else {
            #if HUD_BRIGHT_SMOOTH_MS > 0
            const float dt = 0.050f;               /* шаг lv_timer, с */
            const float k  = 1.0f - expf(-dt * 1000.0f / HUD_BRIGHT_SMOOTH_MS);
            cur_f += (target - cur_f) * k;
            #else
            /* выключено — прежний «жёсткий шаг» */
            if      (target - cur_f >  HUD_BRIGHT_STEP) cur_f += HUD_BRIGHT_STEP;
            else if (target - cur_f < -HUD_BRIGHT_STEP) cur_f -= HUD_BRIGHT_STEP;
            else                                        cur_f  = target;
            #endif
        }
        int next = (int)(cur_f + 0.5f);
        if (next != cur) {
            cur = next;
            setUpduty((uint16_t)(255 - cur));     /* ШИМ инвертирован: 0 = максимум */
        }

        /* диагностика: раз в 10 с */
        static uint32_t last_log;
        if (HUD_LOG_DIM && now - last_log > 10000) {
            last_log = now;
            arduino_printf("[dim] свет %d лк (FW %s%u, Boost %u; фоторез. %d мВ) -> %.0f%%, колёсико %s%u%% -> подсветка %d/255 (цель %d)\n",
                           lux, (d->valid & V_RLS) ? "" : "нет ", d->rls_fw * 6u, d->rls_boost, hud_light_mv(),
                           t * 100.0f,
                           (d->valid & V_WHEEL) ? "" : "нет ", d->wheel_pct, cur, target);
        }
}

/* ============================================================================
   Обновление экрана — lv_timer, 50 мс, внутри задачи LVGL (под мьютексом)
   ========================================================================== */
/* Анимация стрелки. Пока манёвр дальше порога — показываем последний кадр неподвижно (покой);
   когда дистанция вошла в порог (150..300 м по скорости) — все кадры манёвра идут по кругу за
   HUD_ANIM_PERIOD_MS до конца манёвра. Кадр выбирается по времени; зовётся и из hud_update_cb
   (50 мс), и из быстрого таймера anim_timer_cb (16 мс) — иначе кадры привязаны к сетке 50 мс. */
static int      g_anim_run = -1;                 /* индекс играющей анимации или -1 (пишет hud_update_cb) */
static int      an_play = -1;                    /* анимация, которая сейчас играет (старт цикла с кадра 0); -1 — покой */
static int      an_disp = -1, an_disp_fr = -1;   /* что сейчас стоит в anim_img (кэш, чтобы не дёргать LVGL) */
static uint32_t an_t0;

/* показать конкретный кадр; true — кадр уже/теперь на экране */
static bool anim_show(int aidx, int fr)
{
    if (aidx == an_disp && fr == an_disp_fr) return true;
    const lv_img_dsc_t *fd = hud_anim_frame(aidx, fr);
    if (!fd) { an_disp = -1; an_disp_fr = -1; return false; }
    lv_img_set_src(anim_img, fd);
    an_disp = aidx; an_disp_fr = fr;
    return true;
}

/* игра: цикл всех кадров; на смене манёвра/входе в игру — с первого кадра */
static bool anim_step(int aidx, uint32_t tnow)
{
    int nf = hud_anim_frames(aidx);
    if (nf <= 0) return false;
    if (aidx != an_play) { an_t0 = tnow; an_play = aidx; }
    int fr = (int)((((tnow - an_t0) % HUD_ANIM_PERIOD_MS) * (uint32_t)nf) / HUD_ANIM_PERIOD_MS);
    return anim_show(aidx, fr);
}

/* покой: неподвижный кадр HUD_ANIM_REST_FRAME (отрицательный — от конца: -1 = последний) */
static bool anim_rest(int aidx)
{
    int nf = hud_anim_frames(aidx);
    if (nf <= 0) return false;
    int fr = HUD_ANIM_REST_FRAME < 0 ? nf + HUD_ANIM_REST_FRAME : HUD_ANIM_REST_FRAME;
    if (fr < 0) fr = 0;
    if (fr > nf - 1) fr = nf - 1;
    return anim_show(aidx, fr);
}

static void anim_timer_cb(lv_timer_t *t)
{
    (void)t;
    int ai = g_anim_run;
    if (ai >= 0 && hud_anim_ready()) anim_step(ai, hud_now_ms());
}

static void hud_update_cb(lv_timer_t *t)
{
    (void)t;
    HudData d;
    hud_data_snapshot(&d);
    uint32_t now = hud_now_ms();
    nav_bridge_apply(&d, now);
    char buf[32];
    (void)now;
    uint16_t lim_kmh_for_speed = 0;

    /* --- бар ускорения по CAN: зелёный — разгон, красный — торможение ---
       ESP_02 (если есть на шине), иначе производная скорости Kombi_01 */
    {
        static const float amax = (HUD_ACCEL_REF_KMH / 3.6f) / HUD_ACCEL_REF_SEC;
        static const float bmax = (float)HUD_BRAKE_FULL_MS2;
        int lit = 0;
        uint32_t col = C_ACC_GO;
        bool have = true;
        float a = 0;
        if (d.valid & V_ACCEL)       a = d.accel_esp_x100 / 100.0f;
        else if (d.valid & V_SPDACC) a = d.accel_spd_x100 / 100.0f;
        else                         have = false;

        /* сглаживание (EMA, постоянная времени HUD_ACCEL_SMOOTH_MS) */
        static float af = 0;
        static int8_t dir = 0;                    /* 0 — пусто, +1 — разгон, -1 — торможение */
        const float k = 50.0f / (50.0f + HUD_ACCEL_SMOOTH_MS);
        bool moving = g_accel && have && (d.valid & V_SPEED) && d.speed_kmh > 0;
        af = moving ? af + (a - af) * k : 0.0f;

        /* гистерезис: включается выше HUD_ACCEL_ON, гаснет ниже HUD_ACCEL_OFF;
           смена разгон <-> торможение только через "пусто" */
        if (!moving)                                   dir = 0;
        else if (dir == 0 && af >  HUD_ACCEL_ON)       dir = +1;
        else if (dir == 0 && af < -HUD_ACCEL_ON)       dir = -1;
        else if (dir == +1 && af <  HUD_ACCEL_OFF)     dir = 0;
        else if (dir == -1 && af > -HUD_ACCEL_OFF)     dir = 0;

        if (dir != 0) {
            float ag = (dir > 0 ? af : -af) * HUD_ACCEL_GAIN;
            lit = (int)(ag / (dir > 0 ? amax : bmax) * ACC_SEG + 0.5f);
            if (lit < 1) lit = 1;
            if (lit > ACC_SEG) lit = ACC_SEG;
            col = dir > 0 ? C_ACC_GO : C_ACC_BRAKE;
        }
        for (int i = 0; i < ACC_SEG; i++)
            for (int sd = 0; sd < 2; sd++) {
                if (i < lit) set_bg_color(acc_sq[sd][i], col);
                vis(acc_sq[sd][i], i < lit);
            }
    }

    /* --- полоска расхода топлива: правый край, снизу вверх, 0..HUD_FUEL_FULL л/100 км --- */
#if HUD_FUEL_BAR
    {
        static bool fast = false;                        /* гистерезис по скорости */
        if (!(d.valid & V_SPEED))                    fast = false;
        else if (d.speed_kmh >= HUD_FUEL_ON_KMH)     fast = true;
        else if (d.speed_kmh <  HUD_FUEL_OFF_KMH)    fast = false;
        /* средний — «с момента запуска» бортового компьютера приборки (BAP_BC 0x18),
           если его нет — свой средний по счётчику топлива; показывается с любой скорости.
           мгновенный — по счётчику Motor_04, с HUD_FUEL_ON_KMH */
        uint16_t fv = 0; bool show = false;
        if (g_fmode == 1) {
            if ((d.valid & V_BC) && d.bc_avg_x10 != 0xFFFF)          { fv = d.bc_avg_x10;   show = true; }
            else if ((d.valid & V_FUEL) && d.fuel_avg_x10 != 0xFFFF) { fv = d.fuel_avg_x10; show = true; }
        } else if (g_fmode == 0) {
            fv = d.fuel_l100_x10; show = (d.valid & V_FUEL) && fast;
        }                                                         /* 2 — выкл: show остаётся false */
        if (show) {
            uint32_t full_x10 = HUD_FUEL_FULL * 10u;
            int h;
            if (fv > full_x10) {                                  /* больше максимума — мигает целиком */
                h = 172;
                show = (now % 500) < 250;
            } else {
                h = (int)(fv * 172u / full_x10);
                if (h < 1) h = 1;
            }
            if (lv_obj_get_height(fuel_bar) != h) {
                lv_obj_set_height(fuel_bar, h);
                lv_obj_set_y(fuel_bar, 172 - h);
            }
        }
        vis(fuel_bar, show);
    }
#endif

    /* --- связь, яркость --- */
    /* BLE-сопряжение не удаётся — значок источника не показываем */
    bool pf = !d.link_up && hud_src_pair_failed();
    link_pf = pf;      /* значок источника обновляется ниже, после TSR (они делят место в верхней строке) */
    update_brightness(&d, now);

    /* --- скорость --- */
    if (d.valid & V_SPEED) {
        snprintf(buf, sizeof buf, "%u", spd(d.speed_kmh));
        set_text(speed_lbl, buf);
        vis(speed_lbl, true);
    } else {
        if (HUD_LOG_HUD && !lv_obj_has_flag(speed_lbl, LV_OBJ_FLAG_HIDDEN))
            arduino_printf("[hud] скорость погасла: нет кадра 0x30B > таймаута (link=%d, потерь=%lu)\n",
                           d.link_up, (unsigned long)d.batches_lost);
        vis(speed_lbl, false);
    }

    /* --- ACC / лимитер: значок + заданная скорость ---
       Режимы не пересекаются: при лимитере ACC_Status_Anzeige = 0. */
    bool acc_v   = d.valid & V_ACC;
    bool acc_set = d.acc_set_raw != 0 && d.acc_set_raw < 0x3FF;      /* скорость ACC задана */
    /* ACC показываем, когда он регулирует (3) или водитель превышает (4),
       а в пассиве (2) — только если скорость уже задана. Пассив без скорости —
       ни значка, ни числа, ни машин на значке ACC/LKA. */
    bool acc_on  = acc_v && (d.acc_status == 3 || d.acc_status == 4 ||
                             (d.acc_status == 2 && acc_set));
    uint32_t acc_col = (d.acc_status == 3) ? C_GREEN : (d.acc_status == 4) ? 0xffffff : C_GRAY;
    bool lim_on  = (d.valid & V_LIM) && d.limiter_raw != 1022;   /* 1022 = выкл, 1023 = вкл без скорости */
    bool lim_set = lim_on && d.limiter_raw < 1022;

    if (lim_on) {
        set_img_color(lim_icon, lim_set ? 0xffffff : C_GRAY);
        if (lim_set) {
            snprintf(buf, sizeof buf, "%u", spd((d.limiter_raw * 32u + 50u) / 100u));
            set_text(acc_speed_lbl, buf);
            set_text_color(acc_speed_lbl, 0xffffff);
        }
        vis(lim_icon, true);
        vis(acc_dot, false);
        vis(acc_speed_lbl, lim_set);
    } else {
        vis(lim_icon, false);
        bool acc_num = acc_on && acc_set;
        if (acc_on) set_img_color(acc_dot, acc_col);
        vis(acc_dot, acc_on);
        if (acc_num) {
            snprintf(buf, sizeof buf, "%u", spd((d.acc_set_raw * 32u + 50u) / 100u));
            set_text(acc_speed_lbl, buf);
            /* пассив — приглушённо, активен — ярко */
            set_text_color(acc_speed_lbl, d.acc_status == 2 ? 0x8a8a8a : 0xe6e6e6);
        }
        vis(acc_speed_lbl, acc_num);
    }

    /* --- режим пробки: значок скрыт --- */
    vis(jam_icon, false);

    /* --- значок ACC / Lane Assist ---
       своя машина: есть, если включён ACC или LKA
       машина впереди: ACC включён; волны: ACC регулирует (3) / водитель превышает (4)
       
      линии:
         MLB-Evo — цвет каждой полосы по своему LDW_Lernmodus_* (2 зелёная, 1 жёлтая,
         3/предупреждение — мигающая оранжевая); ACA_Querfuehrung от ACC даёт зелёные
         полосы и без LKA;
         MQB (активное ведение по полосе) — обе полосы зелёные при LDW_02.LED_gruen = 1,
         иначе скрыты. Side Assist работает одинаково на всех платформах. */
    #if HUD_PLATFORM == HUD_PLATFORM_MQB
        /* MQB (активное ведение по полосе): авторитетный признак — LDW_02.LED_gruen (бит 62).
        LED_gruen = 1 → обе линии Lane Assist зелёные; иначе линий нет.
        Side Assist (см. цикл ниже) сохраняет свой приоритет цвета и может показать
        красную полоску даже без LED_gruen — эта логика одинакова для всех платформ. */

        bool lka_on = (d.valid & V_LKA) && d.lka_state != LKA_OFF; //проверить
        bool aca_on = acc_on && d.aca_lane == 2;          /* удержание в полосе в составе ACC *///проверить

        bool lines  = (d.valid & V_LKA) && d.lka_green;
    #else
        bool lka_on = (d.valid & V_LKA) && d.lka_state != LKA_OFF;
        bool aca_on = acc_on && d.aca_lane == 2;          /* удержание в полосе в составе ACC */
        bool lines  = lka_on || aca_on;
    #endif
    
    /* машина впереди (ACC_Relevantes_Objekt_02):
       1 — цель ACC: только при включённом ACC, цветом ACC;
       2 — предупреждение (опасная дистанция): ВСЕГДА, даже при выключенном ACC, красным */
    bool obj_warn = (d.valid & V_ACC) && d.acc_object == 2;

 #if HUD_PLATFORM == HUD_PLATFORM_MQB
    /* MQB: машина впереди определяется только по ACC_Abstandsindex:
       0 и 1022 = «серая дорога» (Sonderanzeige_graue_Fahrbahn) — цели нет,
       1023 — служебное значение, цели нет,
       1..1021 = реальный индекс дистанции — цель есть.
       Цель показывается независимо от статуса ACC — достаточно свежих данных V_ACC.
       ACC_Relevantes_Objekt_02 == 1 для наличия цели не используется: в логах
       он почти всегда 1 и не различает наличие машины.
       == 2 остаётся отдельным признаком предупреждения. */
    bool abstand_lead = (d.valid & V_ACC) && d.acc_abstand != 0 && d.acc_abstand != 1022 && d.acc_abstand != 1023;
    bool obj          = obj_warn || abstand_lead;
#else
    bool obj          = obj_warn || (acc_on && d.acc_object == 1);
#endif

#if HUD_PLATFORM == HUD_PLATFORM_MQB
    /* Машинку впереди двигаем по условному индексу ACC_Abstandsindex.
       Шкала выпуклая (степенная): 20 -> 0 px, 500 -> 15 px, 1021 -> ACC_PAD.
       Мелкий дребезг (±1 px) не отрабатываем, плавные изменения — по 1..4 px
       за тик; новая цель (скачок > 50 ед. за тик или появление/пропадание)
       ставится сразу. Без валидного индекса машинка не показывается
       (кроме предупреждения acc_object == 2). */
    {
        static int      lead_travel;   /* текущий подъём машинки, 0..ACC_PAD */
        static uint16_t lead_prev_idx; /* предыдущий ACC_Abstandsindex       */

        uint16_t dnow   = abstand_lead ? d.acc_abstand : 0;
        int      target = 0;

        if (abstand_lead) {
            int r = dnow;
            if (r < ACC_LEAD_MIN_IDX) r = ACC_LEAD_MIN_IDX;
            if (r > ACC_LEAD_MAX_IDX) r = ACC_LEAD_MAX_IDX;
            if (r > ACC_LEAD_MIN_IDX) {
                float x = (float)(r - ACC_LEAD_MIN_IDX) /
                          (ACC_LEAD_MAX_IDX - ACC_LEAD_MIN_IDX);
                /* x^P через уже используемые log10f/expf: ln(x) = log10(x)*ln(10) */
                float t = expf(ACC_LEAD_CURVE_P * 2.302585f * log10f(x));
                target = (int)(t * ACC_PAD + 0.5f);
            }
            if (target < 0)       target = 0;
            if (target > ACC_PAD) target = ACC_PAD;
        }

        int dd = (int)dnow - (int)lead_prev_idx;
        if (dd < 0) dd = -dd;
        bool jump = (dnow == 0) || (lead_prev_idx == 0) || (dd > ACC_LEAD_JUMP_IDX);

        if (jump) {
            lead_travel = target;                 /* новая цель — сразу */
        } else {
            int delta = target - lead_travel;
            if (delta > 1 || delta < -1) {        /* ±1 px — дребезг, не двигаем */
                int step = delta / 2;
                if (step >  ACC_LEAD_SLEW_PX) step =  ACC_LEAD_SLEW_PX;
                if (step < -ACC_LEAD_SLEW_PX) step = -ACC_LEAD_SLEW_PX;
                if (step == 0) step = delta > 0 ? 1 : -1;
                lead_travel += step;
            }
        }

        /* перспектива: плавное уменьшение с дистанцией (zoom 256 -> 135),
           без ступеней размеров; верх картинки держит pivot */
        uint16_t zoom = (uint16_t)(256 - 121 * lead_travel / ACC_PAD);
        if (lv_img_get_zoom(as_front) != zoom) lv_img_set_zoom(as_front, zoom);
        int y = ASSIST_FRONT_0_Y + (ACC_PAD - ACC_LEAD_LIFT) * (ACC_PAD - lead_travel) / ACC_PAD;
        if (lv_obj_get_y(as_front) != y) lv_obj_set_y(as_front, y);
        lead_prev_idx = dnow;
    }
#endif

    vis(as_front, obj);
    if (obj) {
        /* Активный ACC — фотография в исходных цветах; предупреждение, пассив
           и перехват педалью — цветной оттенок поверх. */
        bool plain = (d.acc_status == 3 && !obj_warn);
        lv_obj_set_style_img_recolor(as_front, lv_color_hex(obj_warn ? C_OBJ_WARN : acc_col), 0);
        lv_obj_set_style_img_recolor_opa(as_front, plain ? LV_OPA_TRANSP : LV_OPA_70, 0);
    }
    /* радар (волны): пока ACC регулирует (status 3, машинка зелёная) — всегда, даже без машины впереди;
       при status 4 (значок белый) — только когда впереди есть цель, как раньше */
    bool arcs = (acc_on && d.acc_status == 3) || (obj && d.acc_status == 4);
    vis(as_arcs, arcs);
    if (arcs) set_img_color(as_arcs, acc_col);

    /* Капот своей машины — всегда нейтральный серый (состояние показывают
       машина впереди, дуги и полосы), заливка с затемнением кпереди. */
    uint32_t own_col = C_HOOD;
    vis(as_own, acc_on || obj);             /* ACC, опасное сближение или цель впереди (MQB) */
    set_img_color(as_own, own_col);

    /* Side Assist: машина сбоку — полоска этой стороны красная (поверх цвета LKA),
       попытка перестроения — мигает красным + звук. Работает и без LKA / ACC. */
    uint8_t swa_i = 0, swa_w = 0;
#if HUD_SWA
    if (d.valid & V_SWA) { swa_i = d.swa_info; swa_w = d.swa_warn; }
#endif
    bool swa_any = (swa_i | swa_w) != 0;

    for (int side = 0; side < 2; side++) {
        lv_obj_t *ln = side ? as_line_r : as_line_l;
        uint8_t  bit = side ? 2 : 1;
        uint32_t col = 0;
        bool     show = false;

        /* Side Assist — одинаково на всех платформах, имеет приоритет цвета */
        if (swa_w & bit)      { col = ((now % 400) < 200) ? C_SWA : 0x000000; show = true; }
        else if (swa_i & bit) { col = C_SWA; show = true; }
        #if HUD_PLATFORM == HUD_PLATFORM_MQB
        /* MQB: линии Lane Assist — только по LED_gruen, всегда зелёные.
         *      Жёлтый индикатор, Lernmodus и предупреждение отдельных цветов не дают. */
        else if (lines)       { col = C_GREEN; show = true; }
        #else
        else {
            uint8_t lv = side ? d.lka_line_r : d.lka_line_l;
            bool    wr = d.lka_warn & bit;
            if (!lka_on)            col = C_GREEN;      /* только ACA */
                else if (wr || lv == 3) col = ((now % 500) < 250) ? C_ORANGE : 0x000000;
                else if (lv == 2)       col = C_GREEN;
                else                    col = C_YELLOW;
                show = lines;
        }
        #endif
        if (show) set_img_color(ln, col);
        vis(ln, show);
    }
    if (swa_any) vis(as_own, true);                       /* своя машина — для понятности, где «сбоку» */
    vis(assist_box, acc_on || lines || obj || swa_any);

#if HUD_SWA && HUD_SWA_BEEP
    {   /* звук: на появлении предупреждения и дальше раз в HUD_SWA_BEEP_REPEAT_MS */
        static uint32_t last_beep = 0;
        static uint8_t  prev_w = 0;
        if (swa_w && (!prev_w || now - last_beep >= HUD_SWA_BEEP_REPEAT_MS)) {
            hud_sound_play(hud_snd_swa_beep, hud_snd_swa_beep_len);
            last_beep = now;
        }
        prev_w = swa_w;
    }
#endif

    /* --- знаки ---
       Основной знак, по приоритету: PSD явный знак -> VZE_01 -> PSD по правилам.
       Смена PSD явный -> по правилам — с задержкой HUD_PSD_LEGAL_DELAY_MS (мерцание
       при перестройке дерева сегментов). Дополнительные знаки (VZE 2/3, запрет
       обгона) показываются по очереди с основным, каждый HUD_SIGN_CYCLE_MS. */
    SignItem items[4]; int n_items = 0;
    {
        static uint32_t pe_t = 0; static uint16_t pe_kmh = 0; static bool pe_novt = false;
        psd_limit_t P = { 0, PSD_LIM_NONE, false };
        if (g_psd) {
            P = psd_get(now, 3000);
            if (P.src == PSD_LIM_EXPLICIT) { pe_t = now ? now : 1; pe_kmh = P.kmh; pe_novt = P.no_overtake; }
        } else {
            pe_t = 0;
        }
        bool psd_expl = pe_t && (now - pe_t) < HUD_PSD_LEGAL_DELAY_MS;
        uint8_t tl = (d.valid & V_ACC) ? d.acc_tempolimit : 0;
        bool sv = g_vze && (d.valid & V_SIGN);              /* знаки VZE выключены в меню — не смотрим */

        SignItem main = { SIGN_HIDE, 0, 0 };
        uint16_t phone_kph = 0;
        bool phone_lim = nav_bridge_speed_limit(&phone_kph);
        if (phone_lim)                                       { main.mode = SIGN_LIMIT; main.val = phone_kph; main.src = 0; }
        else if (psd_expl)                                   { main.mode = SIGN_LIMIT; main.val = pe_kmh; main.src = 2; }
        else if (sv)                                         main = vze_eval(d.sign_raw, d.sign_suppress, tl, true);
        else if (P.src == PSD_LIM_LEGAL || P.src == PSD_LIM_ENDED)
                                                             { main.mode = SIGN_LIMIT; main.val = P.kmh; main.src = 2; }
        if (main.mode != SIGN_HIDE) items[n_items++] = main;

        if (sv) {
            SignItem x2 = vze_eval(d.sign_raw2, d.sign_sup2, 0, false);
            SignItem x3 = vze_eval(d.sign_raw3, d.sign_sup3, 0, false);
            if (x2.mode == SIGN_LIMIT && x2.val != main.val) items[n_items++] = x2;
            if (x3.mode == SIGN_LIMIT && x3.val != main.val && x3.val != x2.val) items[n_items++] = x3;
        }
        if (!phone_lim && ((psd_expl && pe_novt) || (sv && (vze_eval(d.sign_raw2, d.sign_sup2, 0, false).mode == SIGN_NOOVT ||
                                             vze_eval(d.sign_raw3, d.sign_sup3, 0, false).mode == SIGN_NOOVT))))
            if (n_items < 4) items[n_items++] = (SignItem){ SIGN_NOOVT, 0, (psd_expl && pe_novt) ? 2 : 1 };

        /* ограничение для контроля превышения — всегда основной знак */
        lim_kmh_for_speed = (main.mode == SIGN_LIMIT) ? main.val : 0;
    }

    int smode = SIGN_HIDE; uint16_t sval = 0;
#if HUD_PSD_DIAG
    uint8_t diag_src = 0;
#endif
    if (n_items) {
        SignItem it = items[(now / HUD_SIGN_CYCLE_MS) % n_items];
        smode = it.mode; sval = it.val;
#if HUD_PSD_DIAG
        diag_src = it.src;
#endif
    }
    if (smode != SIGN_HIDE) {
        /* Заливка: чёрная. На MQB — плавно краснеет по превышению (как обводка скорости),
           на 100 % допуска — мигает. На MLB — прежнее розовое мигание по VZE_Warnung. */
        uint32_t fill = 0x000000;
#if HUD_PLATFORM == HUD_PLATFORM_MQB
        if (smode == SIGN_LIMIT && lim_kmh_for_speed && (d.valid & V_SPEED)) {
            float k = overspeed_k((float)d.speed_kmh, (float)lim_kmh_for_speed, (float)g_tol);
            if (k >= 1.0f)          fill = ((now % 500) < 250) ? HUD_OVERSPEED_COLOR : 0x000000;
            else if (k > 0.0f)      fill = lerp_color(0x000000, HUD_OVERSPEED_COLOR, k);
        }
#else
        if (HUD_SIGN_WARN_FLASH && d.sign_warn && (now % 500) < 250) fill = C_SIGN_WARN;
#endif
        set_bg_color(sign_obj, fill);
        set_border_color(sign_obj, C_LABEL_GRAY);
        vis(sign_end_line, smode == SIGN_END);
        vis(sign_car_l, smode == SIGN_NOOVT);
        vis(sign_car_r, smode == SIGN_NOOVT);
        if (smode == SIGN_END || smode == SIGN_NOOVT) {
            set_text(sign_lbl, "");
        } else {
            snprintf(buf, sizeof buf, "%u", sval);
            set_text(sign_lbl, buf);
            /* Сырой (нераспознанный) код — тем же шрифтом знака, что и обычные
               ограничения (размер как у «70»), но серым: цвет помечает «нет в таблице». */
            set_font(sign_lbl, sval >= 100 ? &hud_font_sign3 : &hud_font_sign2);
            set_text_color(sign_lbl, smode == SIGN_RAW ? C_GRAY : 0xffffff);
            lv_obj_center(sign_lbl);
        }
    }
    vis(sign_obj, smode != SIGN_HIDE);
#if HUD_CAMS
    cams_update(now, &d, &lim_kmh_for_speed);
#endif
#if HUD_PSD_DIAG
    diag_update(now, diag_src);
#endif

    /* --- превышение: обводка цифр скорости (HUD_OVERSPEED_COLOR / _WIDTH_PX) ---
       превышение = скорость - ограничение; от HUD_OVERSPEED_START % допуска обводка
       проявляется, к 100 % допуска — полностью непрозрачная */
    {
        int opa = 0;
        if (lim_kmh_for_speed && (d.valid & V_SPEED) && !lv_obj_has_flag(speed_lbl, LV_OBJ_FLAG_HIDDEN)) {
            float k = overspeed_k((float)d.speed_kmh, (float)lim_kmh_for_speed, (float)g_tol);
            if (k > 1.0f) k = 1.0f;
            if (k > 0.0f) opa = (int)(k * 255.0f);
        }
        const char *txt_speed = lv_label_get_text(speed_lbl);
        for (int i = 0; i < 8; i++) {
            if (opa > 0) {
                set_text(spd_outline[i], txt_speed);
                if (lv_obj_get_style_text_opa(spd_outline[i], LV_PART_MAIN) != opa)
                    lv_obj_set_style_text_opa(spd_outline[i], (lv_opa_t)opa, 0);
            }
            vis(spd_outline[i], opa > 0);
        }
    }

#if HUD_TSR_STATE
    tsr_update(&d, g_vze);
#endif

    /* значок «нет связи» — в верхней строке между «сколько заправить» и передачей, на месте кружка TSR
       (кружок показан — значка нет). Серое «BT ...» показываем только когда связи нет;
       при связи (BLE или свой CAN) значок не показывается */
    {
        bool lshow = !d.link_up && !link_pf && !tsr_shown;
        if (lshow) {
            set_text(link_lbl, LV_SYMBOL_BLUETOOTH " ...");
            set_text_color(link_lbl, 0x666666);
            lv_obj_update_layout(link_lbl);
            int x = top_gap_cx() - lv_obj_get_width(link_lbl) / 2;
            if (lv_obj_get_x(link_lbl) != x) lv_obj_set_x(link_lbl, x);
        }
        vis(link_lbl, lshow);
    }

    /* --- мигалки + Side Assist --- */
    bool bv  = d.valid & V_BLINK;
    bool haz = bv && (d.blink & BLINK_HAZARD);

    /* «поворотник включён» независимо от фазы: метка ставится при появлении
     фазы и держится 800 мс — перекрывает паузу между тактами и рваный BLE */
    static uint32_t seen_l, seen_r;
    if (bv && (d.blink & BLINK_L_TAKT)) seen_l = now ? now : 1;
    if (bv && (d.blink & BLINK_R_TAKT)) seen_r = now ? now : 1;
    bool act_l = haz || (bv && seen_l && now - seen_l < 800);
    bool act_r = haz || (bv && seen_r && now - seen_r < 800);

    /* фаза поворотника/аварийки (для стрелок и для большого свечения
       от поворотника; при swa_warn больш. свечение использует свой 500 мс) */
#if HUD_BLINK_FROM_TAKT
    bool show_l = act_l && (d.blink & BLINK_L_TAKT);
    bool show_r = act_r && (d.blink & BLINK_R_TAKT);
#else
    bool phase  = (now % 1000) < 500;
    bool show_l = act_l && phase;
    bool show_r = act_r && phase;
#endif


    /* --- градиентное свечение и SWA --- */
    bool warn_l = (swa_w & 0x01) != 0;   /* swa_warn слева  */
    bool warn_r = (swa_w & 0x02) != 0;   /* swa_warn справа */
    bool info_l = (swa_i & 0x01) != 0;   /* swa_info слева  */
    bool info_r = (swa_i & 0x02) != 0;   /* swa_info справа */

    /* Большое свечение:
       - swa_warn на стороне → красный, мигание 500 мс (250/250, вдвое
         чаще поворотника), независимо от фазы поворотника; красный важнее
         аварийки (в машине при аварийке swa_warn обычно не приходит,
         но если пришёл — побеждает warn);
       - иначе поворотник/аварийка на стороне → зелёный/оранжевый,
         фаза — от такта приборки (HUD_BLINK_FROM_TAKT=1) или 1000 мс (0);
       - иначе → скрыто. */
    bool swa_phase = (now % 500) < 250;

    /* Side Assist на стороне → полоса шире и ярче (GLOW_SWA_*); поворотник — прежние GLOW_W/GLOW_OPA */
    {
        static bool l_swa, r_swa;
        if (l_swa != warn_l) {
            l_swa = warn_l;
            lv_obj_set_width(glow_left, l_swa ? GLOW_SWA_W : GLOW_W);
            lv_obj_set_style_bg_opa(glow_left, (lv_opa_t)(l_swa ? GLOW_SWA_OPA : GLOW_OPA), 0);
        }
        if (r_swa != warn_r) {
            r_swa = warn_r;
            int w = r_swa ? GLOW_SWA_W : GLOW_W;
            lv_obj_set_width(glow_right, w);
            lv_obj_set_x(glow_right, 640 - w);
            lv_obj_set_style_bg_opa(glow_right, (lv_opa_t)(r_swa ? GLOW_SWA_OPA : GLOW_OPA), 0);
        }
    }

    bool big_show_l, big_show_r;
    uint32_t big_col_l, big_col_r;

    if (warn_l) { big_show_l = swa_phase; big_col_l = C_BLINK_RED; }
    else        { big_show_l = show_l;    big_col_l = haz ? C_ORANGE : C_BLINK_GRN; }

    if (warn_r) { big_show_r = swa_phase; big_col_r = C_BLINK_RED; }
    else        { big_show_r = show_r;    big_col_r = haz ? C_ORANGE : C_BLINK_GRN; }

    if (big_show_l) set_bg_color(glow_left, big_col_l);
    if (big_show_r) lv_obj_set_style_bg_grad_color(glow_right, lv_color_hex(big_col_r), 0);
    vis(glow_left,  big_show_l);
    vis(glow_right, big_show_r);

    /* Маленькое ровное красное — swa_info на стороне:
       - swa_warn нет на этой стороне (иначе приоритет у большого красного);
       - большое свечение сейчас не горит (иначе оно перекрывает «на такт»:
         красное видно в фазе паузы, оранжевое/зелёное — в фазе такта). */
    vis(glow_left_small,  info_l && !warn_l && !big_show_l);
    vis(glow_right_small, info_r && !warn_r && !big_show_r);

    /* --- режим КП: код 0 (промежуточное) не показываем, держим прежний --- */
    static const char *gear_last = NULL;
    static uint8_t gear_code_last = 0;
    if (d.valid & V_GEAR) {
        const char *g = gear_text(d.gear);
        if (g) { gear_last = g; gear_code_last = d.gear; }
        else if (d.gear != 0) { gear_last = NULL; gear_code_last = 0; }
    } else {
        gear_last = NULL; gear_code_last = 0;
    }
    if (gear_last) {
        /* номер передачи — только в D / S / M */
        bool with_num = (d.valid & V_GNUM) && d.gear_num >= 1 && d.gear_num <= 9 &&
                        (gear_code_last == 4 || gear_code_last == 5 || gear_code_last == 6);
        if (with_num) snprintf(buf, sizeof buf, "%s%u", gear_last, d.gear_num);
        else          snprintf(buf, sizeof buf, "%s", gear_last);
        set_text(gear_lbl, buf);
    }
    vis(gear_lbl, gear_last != NULL);

    /* --- сколько заправить до полного бака: объём бака x (100 - % из BAP_BC fct 0x1C) --- */
    {
        bool ok = d.valid & V_BCFUEL;
        if (ok) {
            float l = g_tank * (100u - d.bc_fuel_pct) / 100.0f;
            if (g_gal) {
                unsigned g10 = (unsigned)(l / 3.78541f * 10.0f + 0.5f);       /* галлоны США */
                snprintf(buf, sizeof buf, "%u.%u gal", g10 / 10, g10 % 10);
            } else {
                snprintf(buf, sizeof buf, "%u %s", (unsigned)(l + 0.5f), g_lang == HUD_LANG_EN ? "L" : "л");
            }
            set_text(tank_lbl, buf);
        }
        vis(tank_icon, ok);
        vis(tank_lbl, ok);
    }

    /* --- pre sense: главный приоритет в области стрелки ---
       AWV_Warnung: 2 предупреждение — горит; 3 острое, 4 торможение,
       5 перехватите управление, 6 при повороте — мигает 4 раза в секунду */
    bool ps = (d.valid & V_AWV) && d.awv_warn >= 2 && d.awv_warn <= 6;
    if (ps) {
        bool hot = d.awv_warn >= 3 && (now % 250) < 125;
        set_img_color(ps_tri, hot ? 0x5a0000 : 0xe01414);
    }
    vis(ps_box, ps);

    /* --- двери: машинка на месте стрелки, приоритет над навигацией --- */
    uint8_t doors = 0;
    if (d.valid & V_DOORS) doors |= d.doors & (DOOR_FL | DOOR_FR | DOOR_RL | DOOR_RR | DOOR_TRUNK);
    if (d.valid & V_HOOD)  doors |= d.doors & DOOR_HOOD;
    for (int i = 0; i < 6; i++) {
        /* подложка нужна только капоту/багажнику; у дверей она давала
           чёрный прямоугольник поверх фото кузова */
        vis(car_under[i], i >= 4 && (doors & (1u << i)));
        vis(car_part[i],  doors & (1u << i));
    }
    vis(car_box, doors != 0 && !ps);

    /* --- навигация --- */
    bool nav = (d.valid & V_MAN) && d.rg_active == 1 && doors == 0 && !ps;

    const NavImg *ni = nav ? nav_pick(&nav_big, d.man_main, d.man_dir) : NULL;

    /* следующий манёвр (Maneuver_2) — маленькой серой стрелкой в правом верхнем углу */
    {
        uint8_t m2 = d.man2_main;
        bool show2 = nav && ni != NULL && m2 != 0x00 && m2 != 0x01 && m2 != 0x09 && m2 != 0x0A;
        const NavImg *n2 = show2 ? nav_pick(&nav_small, m2, d.man2_dir) : NULL;
        static const NavImg *n2_last = NULL;
        if (n2 && n2 != n2_last) {
            lv_img_set_src(next_img, n2->img);
            /* -10: оставляем 2 px до вертикальной шкалы прогресса у правого края */
            lv_obj_set_pos(next_img, NAV_AREA_W - NAV_SMALL_W - 10 + n2->x, NAV_TOP_Y + n2->y);
        }
        n2_last = n2;
        vis(next_img, n2 != NULL);
    }
    vis(arrow_ph, nav);
    bool anim_on = false;       /* true — показан кадр анимации из /arrows.bin (покой или игра) */
    bool anim_play = false;     /* true — кадры сменяются (игра); false — последний кадр неподвижно (покой) */
    if (nav && ni != NULL && g_anim_on && hud_anim_ready()) {
        static uint8_t am = 0xFF, ad = 0xFF; static int aidx = -1;
        if (d.man_main != am || d.man_dir != ad) {
            am = d.man_main; ad = d.man_dir;
            char nm[40];
            aidx = anim_name(nm, sizeof nm, am, ad) ? hud_anim_find(nm) : -1;
        }
        if (aidx >= 0) {
            /* Порог запуска зависит от скорости (60 км/ч -> 150 м, 90 км/ч -> 300 м);
               дистанция — в сырых метрах (G1 телефона / BAP 0x12). Вошла в порог — играем
               до конца манёвра; иначе — неподвижный последний кадр. */
            uint32_t thr = nav_anim_threshold_m((d.valid & V_SPEED) ? d.speed_kmh : 0);
            bool close = (d.valid & V_MDIST) && (d.man_dist_m <= thr);
            if (close) { anim_play = anim_step(aidx, now); anim_on = anim_play; }
            else       { anim_on = anim_rest(aidx); }
#if HUD_LOG_HUD
            /* Диагностика кадра покоя: печатает смену режима/манёвра, дистанцию и выбранный кадр. */
            {
                static int lg_st = -2, lg_idx = -2;
                int st = close ? 1 : 0;
                if (st != lg_st || aidx != lg_idx) {
                    lg_st = st; lg_idx = aidx;
                    int nf = hud_anim_frames(aidx);
                    int rf = HUD_ANIM_REST_FRAME < 0 ? nf + HUD_ANIM_REST_FRAME : HUD_ANIM_REST_FRAME;
                    arduino_printf("[anim] %s aidx=%d nf=%d rest=%d dist=%lu thr=%lu\n",
                                   close ? "play" : "rest", aidx, nf, rf,
                                   (unsigned long)d.man_dist_m, (unsigned long)thr);
                }
            }
#endif
        } else {
#if HUD_LOG_HUD
            static uint8_t lg_m = 0xFE, lg_d = 0xFE;
            if (d.man_main != lg_m || d.man_dir != lg_d) {
                lg_m = d.man_main; lg_d = d.man_dir;
                arduino_printf("[anim] no frame for main=0x%02X dir=0x%02X\n", d.man_main, d.man_dir);
            }
#endif
        }
        g_anim_run = anim_play ? aidx : -1;
    } else {
        g_anim_run = -1;
#if HUD_LOG_HUD
        /* Почему анимация не показывается: 0 нет навигации, 1 нет стрелки манёвра,
           2 выключена в меню (g_anim_on), 3 нет /arrows.bin. */
        {
            static int lg_why = -99;
            int why = !nav ? 0 : (ni == NULL) ? 1 : !g_anim_on ? 2 : !hud_anim_ready() ? 3 : 4;
            if (why != lg_why) {
                lg_why = why;
                arduino_printf("[anim] off why=%d nav=%d ni=%d on=%d ready=%d\n",
                               why, nav, ni != NULL, (int)g_anim_on, (int)hud_anim_ready());
            }
        }
#endif
    }
    if (!anim_play) an_play = -1;      /* вышли из игры — при следующем запуске цикл с кадра 0 */
    vis(anim_img, anim_on);
    if (nav) {
        static const NavImg *ni_last = NULL;
        if (ni && ni != ni_last) {
            lv_img_set_src(arrow_img, ni->img);
            lv_obj_set_pos(arrow_img, ni->x, ni->y + NAV_DY);
            if (ni->road) {
                lv_img_set_src(arrow_road, ni->road);
                lv_obj_set_pos(arrow_road, ni->rx, ni->ry + NAV_DY);
            }
        }
        ni_last = ni;
        bool calc = (d.man_main == 0x09 || d.man_main == 0x0A);
        vis(arrow_img, ni != NULL && !anim_on);
        vis(arrow_road, ni != NULL && ni->road != NULL && !anim_on);
        bool show_exit = ni != NULL && !anim_on && (d.valid & V_RABOUT_EXIT) &&
                         d.roundabout_exit >= 1 && (d.man_main == 0x15 || d.man_main == 0x16);
        if (show_exit) {
            char nb[4];
            snprintf(nb, sizeof nb, "%u", (unsigned)d.roundabout_exit);
            set_text(exit_lbl, nb);
        }
        vis(exit_lbl, show_exit);                        /* цифра в центре кольца */
        vis(arrow_lbl, ni == NULL && calc);             /* расчёт маршрута; 0x00/0x01 — пусто */

#if HUD_LOG_BAP
        /* журнал манёвров: каждая смена описания — строка в Serial (для таблицы кодов) */
        /* сравниваем всё сообщение 0x17 целиком: манёвров в нём до трёх */
        static uint8_t lg_raw[32], lg_len = 0xFF;
        if (d.man_raw_len != lg_len || memcmp(d.man_raw, lg_raw, sizeof lg_raw) != 0) {
            lg_len = d.man_raw_len;
            memcpy(lg_raw, d.man_raw, sizeof lg_raw);
            char hex[3 * 32 + 1] = ""; int o = 0;
            for (int k = 0; k < d.man_raw_len && k < 32; k++)
                o += snprintf(hex + o, sizeof hex - o, "%02X ", d.man_raw[k]);
            char dist[16] = "-";
            if (d.valid & V_MDIST) fmt_dist(dist, sizeof dist, d.man_dist_x10, d.man_unit);
            arduino_printf("[nav] манёвр main 0x%02X dir 0x%02X (%u°) z 0x%02X  дист %s  0x17[%u]: %s\n",
                           d.man_main, d.man_dir, (unsigned)(d.man_dir * 360u / 256u), d.man_z,
                           dist, d.man_raw_len, hex);
        }
#endif
        if (d.valid & V_MDIST) {
            char dist[16];
            fmt_dist(dist, sizeof dist, d.man_dist_x10, d.man_unit);
            set_text(nav_dist_lbl, dist);
        }
        vis(nav_dist_lbl, (d.valid & V_MDIST) && ni != NULL);
        (void)calc;
    }

#if HUD_NAV_BAR_TOP
    /* Вертикальная шкала у правого края: видна, когда есть навигация,
       дистанция до манёвра и bar-graph. С телефона прогресс не приходит —
       nav_bridge считает его из дистанции G1 (spec §10, п. 6); 0xFF значит
       «прогресса нет» (BAP без бар-графа, rerouting) — шкала скрыта. */
    bool bar_show = nav && (d.valid & V_MDIST) && d.bargraph != 0xFF;
    vis(top_bar, bar_show);
    if (bar_show) {
        int pct = HUD_ANIM_BAR_INVERT ? 100 - d.bargraph : d.bargraph;   /* растёт к манёвру */
        int h = pct * TOP_BAR_H / 100;
        if (h < 0) h = 0;
        if (h > TOP_BAR_H) h = TOP_BAR_H;
        if (pct > 0 && h < 1) h = 1;
        if (h > 0) {
            if (lv_obj_get_height(top_fill) != h) {
                lv_obj_set_height(top_fill, h);
                lv_obj_set_y(top_fill, TOP_BAR_H - h);          /* заливка снизу вверх */
            }
            vis(top_fill, true);
        } else {
            vis(top_fill, false);
        }
    } else {
        vis(top_fill, false);
    }
    for (int i = 0; i < 16; i++) vis(bar_seg[i], false);
#else
    int filled = -1;   /* -1 = бар скрыт */
    if (nav && !anim_on && (d.valid & V_MDIST) && d.bargraph != 0xFF)
        filled = d.bargraph * 16 / 100;
    for (int i = 0; i < 16; i++) {
        vis(bar_seg[i], filled >= 0);
        if (filled >= 0) set_bg_color(bar_seg[i], i < filled ? C_BAR_ON : C_BAR_OFF);
    }
#endif

    bool dv = nav && (d.valid & V_DEST);
    bool tv = nav && (d.valid & V_TTE);
    if (dv) {
        fmt_dist(buf, sizeof buf, d.dest_dist_x10, d.dest_unit);
        set_text(route_lbl, buf);
    }
    vis(route_lbl, dv);
    if (tv) {
        if (d.tte_type == 0) snprintf(buf, sizeof buf, "%u:%02u%s", d.tte_h, d.tte_min, txt()->h);
        else                 snprintf(buf, sizeof buf, "%02u:%02u", d.tte_h, d.tte_min);
        set_text(route_time_lbl, buf);
    }
    vis(route_time_lbl, tv);

#if HUD_LANES_PANEL
    /* Панель полос — последней в тике: пока она видима, cm_dist и бар ускорения
       скрыты (их видимость выставлена выше в этом же проходе). */
    lanes_update(now);
#endif
}

/* ============================================================================
   Построение экрана (координаты — v6)
   ========================================================================== */

/* Полоса-свечение: цвет у одного края, чёрный (фон HUD) у другого.
 *  w — ширина, opa — 0..255, color — что светится у «своего» края.
 *  color_at_right = false: светится левый край (левая полоса)
 *  color_at_right = true : светится правый край (правая полоса) */
static lv_obj_t *make_glow(lv_obj_t *scr, int x, int w, int opa, uint32_t color, bool color_at_right)
{
    lv_obj_t *g = lv_obj_create(scr);
    lv_obj_remove_style_all(g);
    lv_obj_set_size(g, w, 172);
    lv_obj_set_pos(g, x, 0);
    lv_obj_set_style_bg_opa(g, opa, 0);
    lv_obj_set_style_bg_color(g, lv_color_hex(color_at_right ? 0x000000 : color), 0);
    lv_obj_set_style_bg_grad_color(g, lv_color_hex(color_at_right ? color : 0x000000), 0);
    lv_obj_set_style_bg_grad_dir(g, LV_GRAD_DIR_HOR, 0);
    lv_obj_clear_flag(g, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(g, LV_OBJ_FLAG_HIDDEN);
    return g;
}

static lv_obj_t *car_img(lv_obj_t *parent, const lv_img_dsc_t *src, int x, int y, uint32_t col)
{
    lv_obj_t *i = lv_img_create(parent);
    lv_img_set_src(i, src);
    lv_obj_set_style_img_recolor(i, lv_color_hex(col), 0);
    lv_obj_set_style_img_recolor_opa(i, LV_OPA_COVER, 0);
    lv_obj_set_pos(i, x, y);
    return i;
}


/* ============================================================================
   Меню настроек (касание экрана)
   Выбор из вариантов: показаны все варианты, активный — зелёный, остальные серые;
   нажатие на серый переключает. Переключатели (VZE, PSD, Разгон): зелёный — вкл,
   красный — выкл. Звук и допуск превышения — кнопки с текущим значением, по нажатию
   поверх меню открывается панель с ползунком и кнопками - / +.
   Меняется сразу, сохраняется в NVS. Закрывается кнопкой ✕ или само через
   HUD_MENU_TIMEOUT_MS без касаний.
   ========================================================================== */
#if HUD_TOUCH_ENABLE
#define C_MENU_BG     0x101010
#define C_MENU_ON     0x2a8a2a
#define C_MENU_OFFR   0x9a2222
#define C_MENU_BTN    0x3a3a3a
#define C_MENU_DIM    0x9a9a9a

/* кнопки: основной экран (B_SND..B_MORE) и дополнительное меню «Ещё» (B_LANG_RU..B_BACK) */
enum { B_LANG_RU, B_LANG_EN, B_UNIT_KM, B_UNIT_MI, B_VOL_L, B_VOL_G, B_TANK, B_LDR, B_BACK,
       B_SND, B_TOL, B_VZE, B_PSD, B_ACCEL, B_CAM, B_CBEEP, B_FUEL, B_ANIM, B_MORE, B_COUNT };
enum { G_LANG, G_UNITS, G_VOL, G_TANK, G_LDR, G_COUNT };           /* заголовки колонок доп. меню */
static lv_obj_t *menu_box, *menu_pg[2], *menu_title[G_COUNT], *menu_btn[B_COUNT], *menu_btn_lbl[B_COUNT];
static uint32_t  menu_last_touch;

/* панель ползунка: 0 — громкость, 1 — допуск превышения, 2 — объём бака */
static lv_obj_t *ov_box, *ov_title, *ov_val, *ov_slider, *ov_ok_lbl;
static int       ov_kind;

/* панель калибровки датчика света: «темно» (закрыт) и «светло» (фонарик) */
static lv_obj_t *cal_box, *cal_title, *cal_live, *cal_msg, *cal_lbl_dark, *cal_lbl_bright,
                *cal_lbl_save, *cal_lbl_en, *cal_lbl_cancel;
static int       cal_dark, cal_bright;           /* захваченные, мВ; -1 — ещё нет */

static void menu_close(void);

static void menu_sel(int b, bool active)
{
    lv_obj_set_style_bg_color(menu_btn[b], lv_color_hex(active ? C_MENU_ON : C_MENU_BTN), 0);
    lv_obj_set_style_text_color(menu_btn_lbl[b], lv_color_hex(active ? 0xffffff : C_MENU_DIM), 0);
}

static void menu_sw(int b, bool on)
{
    lv_obj_set_style_bg_color(menu_btn[b], lv_color_hex(on ? C_MENU_ON : C_MENU_OFFR), 0);
    lv_obj_set_style_text_color(menu_btn_lbl[b], lv_color_white(), 0);
}

static void menu_page(int p)
{
    for (int i = 0; i < 2; i++) { if (i == p) lv_obj_clear_flag(menu_pg[i], LV_OBJ_FLAG_HIDDEN); else lv_obj_add_flag(menu_pg[i], LV_OBJ_FLAG_HIDDEN); }
}

static void menu_refresh(void)
{
    bool en = g_lang == HUD_LANG_EN, mi = g_units == HUD_UNITS_MI;
    static const char *t_ru[G_COUNT] = { "Язык", "Единицы", "Объём", "Бак", "Яркость" };
    static const char *t_en[G_COUNT] = { "Language", "Units", "Volume", "Tank", "Brightness" };
    for (int g = 0; g < G_COUNT; g++) lv_label_set_text(menu_title[g], en ? t_en[g] : t_ru[g]);
    char buf[40];

    /* основной экран */
    snprintf(buf, sizeof buf, "%s\n%u", en ? "Sound" : "Звук", (unsigned)hud_sound_get_volume());
    lv_label_set_text(menu_btn_lbl[B_SND], buf);
    snprintf(buf, sizeof buf, "%s\n%u %s", en ? "Margin" : "Допуск", (unsigned)g_tol, en ? "km/h" : "км/ч");
    lv_label_set_text(menu_btn_lbl[B_TOL], buf);
    lv_label_set_text(menu_btn_lbl[B_VZE], en ? "Road\nsigns" : "Знаки на\nдороге");
    lv_label_set_text(menu_btn_lbl[B_PSD], en ? "Speed limit\non the road" : "Ограничение\nна дороге");
    lv_label_set_text(menu_btn_lbl[B_ACCEL], en ? "Accel" : "Разгон");
    {
        const char *src = !g_cams_on ? (en ? "off" : "выкл") :
                          g_cam_src == 1 ? (en ? "phone" : "тел.") :
                          g_cam_src == 2 ? (en ? "both" : "оба") : (en ? "db" : "база");
        snprintf(buf, sizeof buf, "%s\n%s", en ? "Cameras" : "Камеры", src);
        lv_label_set_text(menu_btn_lbl[B_CAM], buf);
    }
    lv_label_set_text(menu_btn_lbl[B_CBEEP], en ? "Camera\nalert" : "Сигнал\nкамер");
    snprintf(buf, sizeof buf, "%s\n%s", en ? "Fuel" : "Расход",
             g_fmode == 0 ? (en ? "Instant" : "Мгнов.") : g_fmode == 1 ? (en ? "Average" : "Средний") : (en ? "Off" : "Выкл"));
    lv_label_set_text(menu_btn_lbl[B_FUEL], buf);
    lv_label_set_text(menu_btn_lbl[B_ANIM], en ? "Arrow\nanimation" : "Анимация\nстрелок");
    if (hud_anim_ready()) lv_obj_clear_flag(menu_btn[B_ANIM], LV_OBJ_FLAG_HIDDEN);       /* нет /arrows.bin — пункта нет */
    else                  lv_obj_add_flag(menu_btn[B_ANIM], LV_OBJ_FLAG_HIDDEN);
    lv_label_set_text(menu_btn_lbl[B_MORE], en ? "More >" : "Ещё >");
    menu_sel(B_SND, false);  menu_sel(B_TOL, false);  menu_sel(B_FUEL, false);  menu_sel(B_MORE, false);
    menu_sw(B_VZE, g_vze);   menu_sw(B_PSD, g_psd);   menu_sw(B_ACCEL, g_accel);
    menu_sw(B_CAM, g_cams_on);  menu_sw(B_CBEEP, g_cam_beep);  menu_sw(B_ANIM, g_anim_on);

    /* дополнительное меню */
    lv_label_set_text(menu_btn_lbl[B_LANG_RU], "Русский");
    lv_label_set_text(menu_btn_lbl[B_LANG_EN], "English");
    lv_label_set_text(menu_btn_lbl[B_UNIT_KM], en ? "km" : "км");
    lv_label_set_text(menu_btn_lbl[B_UNIT_MI], en ? "miles" : "мили");
    lv_label_set_text(menu_btn_lbl[B_VOL_L],   en ? "liters" : "литры");
    lv_label_set_text(menu_btn_lbl[B_VOL_G],   en ? "gallons" : "галлоны");
    if (g_gal) { unsigned g10 = (unsigned)(g_tank / 3.78541f * 10.0f + 0.5f); snprintf(buf, sizeof buf, "%u.%u gal", g10 / 10, g10 % 10); }
    else       snprintf(buf, sizeof buf, "%u %s", (unsigned)g_tank, en ? "L" : "л");
    lv_label_set_text(menu_btn_lbl[B_TANK], buf);
    lv_label_set_text(menu_btn_lbl[B_LDR],  en ? "Calibrate\nsensor" : "Калибровка\nдатчика");
    lv_label_set_text(menu_btn_lbl[B_BACK], en ? "< Back" : "< Назад");
    menu_sel(B_LANG_RU, !en);        menu_sel(B_LANG_EN, en);
    menu_sel(B_UNIT_KM, !mi);        menu_sel(B_UNIT_MI, mi);
    menu_sel(B_VOL_L,   !g_gal);     menu_sel(B_VOL_G,   g_gal);
    menu_sel(B_TANK, false);         menu_sel(B_BACK, false);
    menu_sel(B_LDR, hud_light_enabled());
    {   /* кнопки-действия и кнопки со значением: текст всегда белый (серым показывается только неактивный вариант) */
        static const int act[] = { B_SND, B_TOL, B_FUEL, B_MORE, B_TANK, B_LDR, B_BACK };
        for (unsigned i = 0; i < sizeof act / sizeof act[0]; i++)
            lv_obj_set_style_text_color(menu_btn_lbl[act[i]], lv_color_white(), 0);
    }
}

/* ---- панель ползунка ---- */
static int ov_lo(void)  { return ov_kind == 2 ? 30 : 0; }
static int ov_hi(void)  { return ov_kind == 0 ? 100 : ov_kind == 1 ? 30 : 90; }
static int ov_cur(void) { return ov_kind == 0 ? (int)hud_sound_get_volume() : ov_kind == 1 ? (int)g_tol : (int)g_tank; }

static void ov_labels(void)
{
    bool en = g_lang == HUD_LANG_EN;
    int  v  = ov_cur();
    char buf[48];
    lv_label_set_text(ov_title, ov_kind == 0 ? (en ? "Sound volume" : "Громкость звука")
                              : ov_kind == 1 ? (en ? "Overspeed margin, km/h" : "Допуск превышения, км/ч")
                                             : (en ? "Fuel tank volume, L" : "Объём бака, л"));
    snprintf(buf, sizeof buf, "%d", v);
    lv_label_set_text(ov_val, buf);
    lv_label_set_text(ov_ok_lbl, en ? "OK" : "Готово");
#if LV_USE_SLIDER
    lv_slider_set_value(ov_slider, v, LV_ANIM_OFF);
#endif
}

static void ov_set(int v)
{
    if (v < ov_lo()) v = ov_lo();
    if (v > ov_hi()) v = ov_hi();
    if (ov_kind == 0)      hud_sound_set_volume((uint8_t)v);
    else if (ov_kind == 1) hud_set_overspeed_tol((uint8_t)v);
    else                   hud_set_tank((uint8_t)v);
    ov_labels();
    menu_refresh();
}

static void ov_beep(void)
{
    if (ov_kind == 0) hud_sound_play(hud_snd_swa_beep, hud_snd_swa_beep_len);   /* на слух выбрать громкость */
}

static void ov_open(int kind)
{
    ov_kind = kind;
    ov_labels();
#if LV_USE_SLIDER
    lv_slider_set_range(ov_slider, ov_lo(), ov_hi());
    lv_slider_set_value(ov_slider, ov_cur(), LV_ANIM_OFF);
#endif
    lv_obj_clear_flag(ov_box, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(ov_box);
}

static void ov_close(void)
{
    if (lv_obj_has_flag(ov_box, LV_OBJ_FLAG_HIDDEN)) return;
    lv_obj_add_flag(ov_box, LV_OBJ_FLAG_HIDDEN);
    hud_settings_save();
}

static void menu_any_touch_cb(lv_event_t *e) { (void)e; menu_last_touch = hud_now_ms(); }

/* ---- панель калибровки датчика света ---- */
static void cal_text(void)
{
    bool en = g_lang == HUD_LANG_EN;
    char buf[96], a[16], b[16];
    int mv = hud_light_mv();
    if (cal_dark   >= 0) snprintf(a, sizeof a, "%d", cal_dark);   else snprintf(a, sizeof a, "-");
    if (cal_bright >= 0) snprintf(b, sizeof b, "%d", cal_bright); else snprintf(b, sizeof b, "-");
    snprintf(buf, sizeof buf, en ? "Now: %d mV   Dark: %s   Bright: %s" : "Сейчас: %d мВ   Темно: %s   Светло: %s",
             mv < 0 ? 0 : mv, a, b);
    lv_label_set_text(cal_live, buf);
}

static void cal_labels(void)
{
    bool en = g_lang == HUD_LANG_EN;
    lv_label_set_text(cal_title, en ? "Light sensor calibration" : "Калибровка датчика света");
    lv_label_set_text(cal_lbl_dark,   en ? "1. Cover the sensor\nand tap" : "1. Закройте датчик\nи нажмите");
    lv_label_set_text(cal_lbl_bright, en ? "2. Shine a torch\nand tap"    : "2. Посветите фонариком\nи нажмите");
    lv_label_set_text(cal_lbl_save,   en ? "Save" : "Сохранить");
    lv_label_set_text(cal_lbl_en,     hud_light_enabled() ? (en ? "Sensor: ON" : "Датчик: ВКЛ")
                                                          : (en ? "Sensor: OFF" : "Датчик: ВЫКЛ"));
    lv_label_set_text(cal_lbl_cancel, en ? "Cancel" : "Отмена");
    cal_text();
}

static void cal_open(void)
{
    cal_dark = cal_bright = -1;
    lv_label_set_text(cal_msg, "");
    hud_light_force(true);
    cal_labels();
    lv_obj_clear_flag(cal_box, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(cal_box);
}

static void cal_close(void)
{
    if (lv_obj_has_flag(cal_box, LV_OBJ_FLAG_HIDDEN)) return;
    lv_obj_add_flag(cal_box, LV_OBJ_FLAG_HIDDEN);
    hud_light_force(false);
}

static void cal_btn_cb(lv_event_t *e)
{
    bool en = g_lang == HUD_LANG_EN;
    int  k  = (int)(intptr_t)lv_event_get_user_data(e);
    int  mv = hud_light_mv();
    menu_last_touch = hud_now_ms();
    switch (k) {
    case 0: case 1:                                   /* захватить «темно» / «светло» */
        if (mv < 0) { lv_label_set_text(cal_msg, en ? "No reading yet" : "Нет измерения"); break; }
        if (k == 0) cal_dark = mv; else cal_bright = mv;
        lv_label_set_text(cal_msg, "");
        break;
    case 2:                                           /* сохранить */
        if (cal_dark < 0 || cal_bright < 0) {
            lv_label_set_text(cal_msg, en ? "Do both steps first" : "Сначала оба шага");
        } else if (!hud_light_cal_valid(cal_dark, cal_bright)) {
            lv_label_set_text(cal_msg, en ? "Too little difference - repeat" : "Слишком мала разница - повторите");
        } else {
            hud_light_set_cal(cal_dark, cal_bright);
            hud_light_set_enabled(true);
            hud_settings_save();
            cal_close();
            menu_refresh();
            return;
        }
        break;
    case 3:                                           /* датчик вкл / выкл */
        hud_light_set_enabled(!hud_light_enabled());
        hud_settings_save();
        menu_refresh();
        break;
    case 4:                                           /* отмена */
        cal_close();
        return;
    }
    cal_labels();
}

#if LV_USE_SLIDER
static void ov_slider_cb(lv_event_t *e)
{
    lv_event_code_t c = lv_event_get_code(e);
    if (c == LV_EVENT_VALUE_CHANGED) ov_set(lv_slider_get_value(ov_slider));
    else if (c == LV_EVENT_RELEASED) ov_beep();
    menu_last_touch = hud_now_ms();
}
#endif
static void ov_step_cb(lv_event_t *e)
{
    int dir = (int)(intptr_t)lv_event_get_user_data(e);
    int step = ov_kind == 0 ? 5 : 1;
    ov_set(ov_cur() + dir * step);
    ov_beep();
    menu_last_touch = hud_now_ms();
}
static void ov_ok_cb(lv_event_t *e) { (void)e; ov_close(); menu_last_touch = hud_now_ms(); }

static void menu_btn_cb(lv_event_t *e)
{
    switch ((int)(intptr_t)lv_event_get_user_data(e)) {
    case B_LANG_RU: hud_set_lang(HUD_LANG_RU); break;
    case B_LANG_EN: hud_set_lang(HUD_LANG_EN); break;
    case B_UNIT_KM: hud_set_units(HUD_UNITS_KM); break;
    case B_UNIT_MI: hud_set_units(HUD_UNITS_MI); break;
    case B_VOL_L:   hud_set_gallons(false); break;
    case B_VOL_G:   hud_set_gallons(true); break;
    case B_FUEL:    hud_set_fuel_mode((g_fmode + 1) % 3); break;           /* мгновенный -> средний -> выкл */
    case B_VZE:     hud_set_vze(!g_vze); break;
    case B_PSD:     hud_set_psd(!g_psd); break;
    case B_ACCEL:   hud_set_accel_bar(!g_accel); break;
    case B_CAM:
        if (!g_cams_on) { hud_set_cams(true); hud_set_cam_src(0); }   /* off -> база -> телефон -> оба -> off */
        else if (g_cam_src == 0) hud_set_cam_src(1);
        else if (g_cam_src == 1) hud_set_cam_src(2);
        else hud_set_cams(false);
        break;
    case B_CBEEP:   hud_set_cam_beep(!g_cam_beep); break;
    case B_ANIM:    hud_set_anim(!g_anim_on); break;
    case B_SND:     menu_last_touch = hud_now_ms(); ov_open(0); return;
    case B_TOL:     menu_last_touch = hud_now_ms(); ov_open(1); return;
    case B_TANK:    menu_last_touch = hud_now_ms(); ov_open(2); return;
    case B_LDR:     menu_last_touch = hud_now_ms(); cal_open(); return;
    case B_MORE:    menu_last_touch = hud_now_ms(); menu_page(1); return;
    case B_BACK:    menu_last_touch = hud_now_ms(); menu_page(0); return;
    }
    menu_last_touch = hud_now_ms();
    menu_refresh();
    hud_settings_save();
}

static void menu_close(void) { ov_close(); cal_close(); lv_obj_add_flag(menu_box, LV_OBJ_FLAG_HIDDEN); }

/* запрос меню от задачи тача (одиночное / двойное касание, HUD_MENU_DOUBLE_TAP) */
extern bool hud_touch_take_menu_request(void);

static void menu_open_cb(lv_event_t *e)
{
    (void)e;
    menu_refresh();
    menu_page(0);
    menu_last_touch = hud_now_ms();
    lv_obj_add_flag(ov_box, LV_OBJ_FLAG_HIDDEN);
    cal_close();
    lv_obj_clear_flag(menu_box, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(menu_box);
}

static void menu_timer_cb(lv_timer_t *t)
{
    (void)t;
    if (hud_ota_mode()) return;                            /* режим обновления: меню не нужно */
    bool req = hud_touch_take_menu_request();
    /* безопасность: меню только на стоящей машине (скорость по CAN <= HUD_MENU_MAX_KMH);
       нет скорости вовсе (стенд, нет связи) — тоже можно */
    bool allowed = true;
#if HUD_MENU_ONLY_STOPPED
    HudData d;
    hud_data_snapshot(&d);
    if ((d.valid & V_SPEED) && d.speed_kmh > HUD_MENU_MAX_KMH) allowed = false;
#endif
    if (lv_obj_has_flag(menu_box, LV_OBJ_FLAG_HIDDEN)) {
        if (req && allowed) menu_open_cb(NULL);            /* открыть по касанию */
    } else if (req && lv_obj_has_flag(ov_box, LV_OBJ_FLAG_HIDDEN) && lv_obj_has_flag(cal_box, LV_OBJ_FLAG_HIDDEN)) {
        menu_close();                                      /* двойное касание где угодно — закрыть */
    } else if (!allowed || hud_now_ms() - menu_last_touch >
               (lv_obj_has_flag(cal_box, LV_OBJ_FLAG_HIDDEN) ? HUD_MENU_TIMEOUT_MS : 60000)) {
        menu_close();                                      /* тронулись или нет касаний HUD_MENU_TIMEOUT_MS */
    }
    if (!lv_obj_has_flag(cal_box, LV_OBJ_FLAG_HIDDEN)) cal_text();      /* живое значение датчика */
}

static lv_obj_t *menu_mk_btn(lv_obj_t *parent, int x, int y, int w, int h, lv_obj_t **lbl_out)
{
    lv_obj_t *b = lv_btn_create(parent);
    lv_obj_set_size(b, w, h);
    lv_obj_set_pos(b, x, y);
    lv_obj_set_style_radius(b, 6, 0);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_set_style_bg_color(b, lv_color_hex(C_MENU_BTN), 0);
    lv_obj_add_event_cb(b, menu_any_touch_cb, LV_EVENT_PRESSED, NULL);
    lv_obj_t *l = lv_label_create(b);
    lv_obj_set_style_text_font(l, &hud_font_menu, 0);
    lv_obj_set_style_text_color(l, lv_color_white(), 0);
    lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_text(l, "");
    lv_obj_center(l);
    *lbl_out = l;
    return b;
}

static void build_ov(lv_obj_t *scr)
{
    ov_box = lv_obj_create(scr);
    lv_obj_remove_style_all(ov_box);
    lv_obj_set_size(ov_box, 640, 172);
    lv_obj_set_pos(ov_box, 0, 0);
    lv_obj_set_style_bg_color(ov_box, lv_color_hex(C_MENU_BG), 0);
    lv_obj_set_style_bg_opa(ov_box, LV_OPA_COVER, 0);
    lv_obj_add_flag(ov_box, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(ov_box, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(ov_box, menu_any_touch_cb, LV_EVENT_PRESSED, NULL);

    ov_title = lv_label_create(ov_box);
    lv_obj_set_style_text_font(ov_title, &hud_font_menu, 0);
    lv_obj_set_style_text_color(ov_title, lv_color_hex(C_MENU_DIM), 0);
    lv_obj_set_width(ov_title, 640);
    lv_obj_set_style_text_align(ov_title, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_pos(ov_title, 0, 8);
    ov_val = lv_label_create(ov_box);
    lv_obj_set_style_text_font(ov_val, &hud_font_menu, 0);
    lv_obj_set_style_text_color(ov_val, lv_color_white(), 0);
    lv_obj_set_width(ov_val, 640);
    lv_obj_set_style_text_align(ov_val, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_pos(ov_val, 0, 36);

    lv_obj_t *l;
    lv_obj_t *bm = menu_mk_btn(ov_box, 14, 68, 80, 56, &l);
    lv_label_set_text(l, "-");
    lv_obj_add_event_cb(bm, ov_step_cb, LV_EVENT_CLICKED, (void *)(intptr_t)-1);
    lv_obj_t *bp = menu_mk_btn(ov_box, 546, 68, 80, 56, &l);
    lv_label_set_text(l, "+");
    lv_obj_add_event_cb(bp, ov_step_cb, LV_EVENT_CLICKED, (void *)(intptr_t)1);
#if LV_USE_SLIDER
    ov_slider = lv_slider_create(ov_box);
    lv_obj_set_size(ov_slider, 410, 16);
    lv_obj_set_pos(ov_slider, 115, 88);
    lv_slider_set_range(ov_slider, 0, 100);
    lv_obj_set_style_bg_color(ov_slider, lv_color_hex(0x3a3a3a), LV_PART_MAIN);
    lv_obj_set_style_bg_color(ov_slider, lv_color_hex(C_MENU_ON), LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(ov_slider, lv_color_white(), LV_PART_KNOB);
    lv_obj_set_style_pad_all(ov_slider, 10, LV_PART_KNOB);                 /* ручка покрупнее под палец */
    lv_obj_add_event_cb(ov_slider, ov_slider_cb, LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_add_event_cb(ov_slider, ov_slider_cb, LV_EVENT_RELEASED, NULL);
    lv_obj_add_event_cb(ov_slider, menu_any_touch_cb, LV_EVENT_PRESSING, NULL);
#endif
    lv_obj_t *ok = menu_mk_btn(ov_box, 220, 130, 200, 36, &ov_ok_lbl);
    lv_obj_set_style_bg_color(ok, lv_color_hex(C_MENU_ON), 0);
    lv_obj_add_event_cb(ok, ov_ok_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_add_flag(ov_box, LV_OBJ_FLAG_HIDDEN);
}

static lv_obj_t *cal_mk_label(lv_obj_t *parent, int y, bool dim)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_set_style_text_font(l, &hud_font_menu, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(dim ? C_MENU_DIM : 0xffffff), 0);
    lv_obj_set_width(l, 640);
    lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_pos(l, 0, y);
    return l;
}

static void build_cal(lv_obj_t *scr)
{
    cal_box = lv_obj_create(scr);
    lv_obj_remove_style_all(cal_box);
    lv_obj_set_size(cal_box, 640, 172);
    lv_obj_set_pos(cal_box, 0, 0);
    lv_obj_set_style_bg_color(cal_box, lv_color_hex(C_MENU_BG), 0);
    lv_obj_set_style_bg_opa(cal_box, LV_OPA_COVER, 0);
    lv_obj_add_flag(cal_box, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(cal_box, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(cal_box, menu_any_touch_cb, LV_EVENT_PRESSED, NULL);

    cal_title = cal_mk_label(cal_box, 4, true);
    cal_live  = cal_mk_label(cal_box, 28, false);
    cal_msg   = cal_mk_label(cal_box, 108, false);
    lv_obj_set_style_text_color(cal_msg, lv_color_hex(0xe0a020), 0);

    lv_obj_t *b;
    b = menu_mk_btn(cal_box, 14, 54, 300, 52, &cal_lbl_dark);
    lv_obj_add_event_cb(b, cal_btn_cb, LV_EVENT_CLICKED, (void *)(intptr_t)0);
    b = menu_mk_btn(cal_box, 326, 54, 300, 52, &cal_lbl_bright);
    lv_obj_add_event_cb(b, cal_btn_cb, LV_EVENT_CLICKED, (void *)(intptr_t)1);
    b = menu_mk_btn(cal_box, 14, 132, 190, 34, &cal_lbl_save);
    lv_obj_set_style_bg_color(b, lv_color_hex(C_MENU_ON), 0);
    lv_obj_add_event_cb(b, cal_btn_cb, LV_EVENT_CLICKED, (void *)(intptr_t)2);
    b = menu_mk_btn(cal_box, 225, 132, 190, 34, &cal_lbl_en);
    lv_obj_add_event_cb(b, cal_btn_cb, LV_EVENT_CLICKED, (void *)(intptr_t)3);
    b = menu_mk_btn(cal_box, 436, 132, 190, 34, &cal_lbl_cancel);
    lv_obj_add_event_cb(b, cal_btn_cb, LV_EVENT_CLICKED, (void *)(intptr_t)4);
    lv_obj_add_flag(cal_box, LV_OBJ_FLAG_HIDDEN);
}

static void build_menu(lv_obj_t *scr)
{
    /* ловушка касаний поверх экрана HUD: короткое касание -> меню */
    lv_obj_t *catcher = lv_obj_create(scr);
    lv_obj_remove_style_all(catcher);
    lv_obj_set_size(catcher, 640, 172);
    lv_obj_set_pos(catcher, 0, 0);
    lv_obj_add_flag(catcher, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(catcher, LV_OBJ_FLAG_SCROLLABLE);
    /* касания для меню распознаются в задаче тача (lvgl_port.c), см. menu_timer_cb */

    menu_box = lv_obj_create(scr);
    lv_obj_remove_style_all(menu_box);
    lv_obj_set_size(menu_box, 640, 172);
    lv_obj_set_pos(menu_box, 0, 0);
    lv_obj_set_style_bg_color(menu_box, lv_color_hex(C_MENU_BG), 0);
    lv_obj_set_style_bg_opa(menu_box, LV_OPA_COVER, 0);
    lv_obj_add_flag(menu_box, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(menu_box, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(menu_box, menu_any_touch_cb, LV_EVENT_PRESSED, NULL);

    for (int pg = 0; pg < 2; pg++) {                       /* страницы: 0 — основной экран, 1 — «Ещё» */
        menu_pg[pg] = lv_obj_create(menu_box);
        lv_obj_remove_style_all(menu_pg[pg]);
        lv_obj_set_size(menu_pg[pg], 640, 172);
        lv_obj_set_pos(menu_pg[pg], 0, 0);
        lv_obj_clear_flag(menu_pg[pg], LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_event_cb(menu_pg[pg], menu_any_touch_cb, LV_EVENT_PRESSED, NULL);
    }
    #define MKB(id, pg, x, y, w, h) menu_btn[id] = menu_mk_btn(menu_pg[pg], x, y, w, h, &menu_btn_lbl[id])

    /* основной экран: 2 ряда по 80 px; ряд 1 — звук, допуск, знаки, ограничение, разгон;
       ряд 2 — камеры, сигнал камер, расход, анимация стрелок (только с /arrows.bin), «Ещё». Колонки ряда 2 — под колонками ряда 1 */
    {
        const int g = 3, x0 = 3, y1 = 4, y2 = 88, h = 80;
        const int w1[5] = { 100, 110, 125, 172, 113 };
        int x[5]; x[0] = x0; for (int i = 1; i < 5; i++) x[i] = x[i - 1] + w1[i - 1] + g;
        MKB(B_SND,   0, x[0], y1, w1[0], h);  MKB(B_TOL,  0, x[1], y1, w1[1], h);
        MKB(B_VZE,   0, x[2], y1, w1[2], h);  MKB(B_PSD,  0, x[3], y1, w1[3], h);
        MKB(B_ACCEL, 0, x[4], y1, w1[4], h);
        MKB(B_CAM,   0, x[0], y2, w1[0], h);  MKB(B_CBEEP, 0, x[1], y2, w1[1], h);
        MKB(B_FUEL,  0, x[2], y2, w1[2], h);  MKB(B_ANIM,  0, x[3], y2, w1[3], h);
        MKB(B_MORE,  0, x[4], y2, w1[4], h);
#if !HUD_CAMS
        lv_obj_add_flag(menu_btn[B_CAM], LV_OBJ_FLAG_HIDDEN);          /* камеры не скомпилированы */
        lv_obj_add_flag(menu_btn[B_CBEEP], LV_OBJ_FLAG_HIDDEN);
#endif
    }

    /* дополнительное меню «Ещё»: колонки заголовок + кнопки; редко меняемое */
    {
        const int g = 3, ytop = 36, hhalf = 61, hfull = 128;
        const int cx[6] = { 3, 102, 201, 300, 399, 537 };
        const int cw[6] = { 98, 98, 98, 98, 135, 100 };
        for (int k = 0; k < G_COUNT; k++) {
            menu_title[k] = lv_label_create(menu_pg[1]);
            lv_obj_set_style_text_font(menu_title[k], &hud_font_menu, 0);
            lv_obj_set_style_text_color(menu_title[k], lv_color_hex(C_MENU_DIM), 0);
            lv_obj_set_width(menu_title[k], cw[k] + 24);               /* шире колонки: «Единицы» не помещается в 98 px */
            lv_obj_set_style_text_align(menu_title[k], LV_TEXT_ALIGN_CENTER, 0);
            lv_obj_set_pos(menu_title[k], cx[k] - 12, 7);
        }
        MKB(B_LANG_RU, 1, cx[0], ytop, cw[0], hhalf);  MKB(B_LANG_EN, 1, cx[0], ytop + hhalf + 6, cw[0], hhalf);
        MKB(B_UNIT_KM, 1, cx[1], ytop, cw[1], hhalf);  MKB(B_UNIT_MI, 1, cx[1], ytop + hhalf + 6, cw[1], hhalf);
        MKB(B_VOL_L,   1, cx[2], ytop, cw[2], hhalf);  MKB(B_VOL_G,   1, cx[2], ytop + hhalf + 6, cw[2], hhalf);
        MKB(B_TANK,    1, cx[3], ytop, cw[3], hfull);
        MKB(B_LDR,     1, cx[4], ytop, cw[4], hfull);
        MKB(B_BACK,    1, cx[5], ytop, cw[5], hfull);
        (void)g;
    }
    #undef MKB
    for (int b = 0; b < B_COUNT; b++)
        lv_obj_add_event_cb(menu_btn[b], menu_btn_cb, LV_EVENT_CLICKED, (void *)(intptr_t)b);
    menu_page(0);

    build_ov(scr);                         /* панель ползунка — поверх меню */
    build_cal(scr);                        /* панель калибровки датчика света */
    menu_refresh();
    lv_obj_add_flag(menu_box, LV_OBJ_FLAG_HIDDEN);
    lv_timer_create(menu_timer_cb, 50, NULL);
}
#endif

/* ---------- экран режима обновления (OTA) ---------- */
static lv_obj_t *ota_box, *ota_l[5], *ota_fg;

static lv_obj_t *ota_label(lv_obj_t *p, int y, uint32_t col)
{
    lv_obj_t *l = lv_label_create(p);
    lv_obj_set_style_text_font(l, &hud_font_menu, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(col), 0);
    lv_obj_set_width(l, 640);
    lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_pos(l, 0, y);
    return l;
}

static void ota_timer_cb(lv_timer_t *t)
{
    (void)t;
    HudOtaInfo i;
    hud_ota_get(&i);
    bool en = g_lang == HUD_LANG_EN;
    char buf[96];
    lv_label_set_text(ota_l[0], en ? "Firmware update" : "Обновление прошивки");
    snprintf(buf, sizeof buf, en ? "Wi-Fi: %s    Password: %s" : "Wi-Fi: %s    Пароль: %s", i.ssid, i.pass);
    lv_label_set_text(ota_l[1], buf);
    snprintf(buf, sizeof buf, en ? "Open in a browser: http://%s" : "Откройте в браузере: http://%s", i.ip);
    lv_label_set_text(ota_l[2], buf);
    int pct = i.state == HUD_OTA_DONE ? 100 : (i.state == HUD_OTA_UPLOAD ? i.percent : 0);
    lv_obj_set_width(ota_fg, pct * 560 / 100);
    switch (i.state) {
    case HUD_OTA_UPLOAD: snprintf(buf, sizeof buf, en ? "Uploading: %d%%" : "Загрузка: %d%%", i.percent); break;
    case HUD_OTA_DONE:   snprintf(buf, sizeof buf, "%s", en ? "Done, rebooting..." : "Готово, перезагрузка..."); break;
    case HUD_OTA_ERROR:  snprintf(buf, sizeof buf, en ? "Error: %s" : "Ошибка: %s", i.msg); break;
    default:             snprintf(buf, sizeof buf, en ? "BOOT - exit, %d:%02d left" : "BOOT - выход, осталось %d:%02d",
                                  i.left_s / 60, i.left_s % 60);
    }
    lv_label_set_text(ota_l[3], buf);
    lv_obj_set_style_text_color(ota_l[3], lv_color_hex(i.state == HUD_OTA_ERROR ? 0xff5050 : 0xc0c0c0), 0);
}

static void build_ota(lv_obj_t *scr)
{
    ota_box = lv_obj_create(scr);
    lv_obj_remove_style_all(ota_box);
    lv_obj_set_size(ota_box, 640, 172);
    lv_obj_set_pos(ota_box, 0, 0);
    lv_obj_set_style_bg_color(ota_box, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(ota_box, LV_OPA_COVER, 0);
    lv_obj_add_flag(ota_box, LV_OBJ_FLAG_CLICKABLE);               /* глотает касания */
    lv_obj_clear_flag(ota_box, LV_OBJ_FLAG_SCROLLABLE);
    ota_l[0] = ota_label(ota_box, 8, 0xffffff);
    ota_l[1] = ota_label(ota_box, 44, 0x60c0ff);
    ota_l[2] = ota_label(ota_box, 74, 0xffffff);
    lv_obj_t *bg = lv_obj_create(ota_box);
    lv_obj_remove_style_all(bg);
    lv_obj_set_size(bg, 560, 14);
    lv_obj_set_pos(bg, 40, 108);
    lv_obj_set_style_bg_color(bg, lv_color_hex(0x3a3a3a), 0);
    lv_obj_set_style_bg_opa(bg, LV_OPA_COVER, 0);
    ota_fg = lv_obj_create(ota_box);
    lv_obj_remove_style_all(ota_fg);
    lv_obj_set_size(ota_fg, 0, 14);
    lv_obj_set_pos(ota_fg, 40, 108);
    lv_obj_set_style_bg_color(ota_fg, lv_color_hex(0x2a8a2a), 0);
    lv_obj_set_style_bg_opa(ota_fg, LV_OPA_COVER, 0);
    ota_l[3] = ota_label(ota_box, 136, 0xc0c0c0);
    lv_timer_create(ota_timer_cb, 100, NULL);
    ota_timer_cb(NULL);
}

void build_hud_mockup(void)
{
    if (HUD_LOG_HUD) arduino_printf("[hud] build_hud_mockup(), free heap=%u\n", (unsigned)esp_get_free_heap_size());

    lv_obj_t *scr = lv_scr_act();
    lv_obj_set_style_bg_color(scr, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_clear_flag(scr, LV_OBJ_FLAG_SCROLLABLE);

    int LX = 0;

    /* Фоновое свечение — под всем остальным содержимым.
     С начала маленькие (подсказка о помехе), затем большие (поворотник),                                 *
     чтобы в случае чего большое было сверху. */
    glow_left_small  = make_glow(scr, 0,                    GLOW_HINT_W, GLOW_HINT_OPA, C_BLINK_RED, false);
    glow_right_small = make_glow(scr, 640 - GLOW_HINT_W,    GLOW_HINT_W, GLOW_HINT_OPA, C_BLINK_RED, true);
    glow_left        = make_glow(scr, 0,                    GLOW_W,      GLOW_OPA,      C_BLINK_GRN, false);
    glow_right       = make_glow(scr, 640 - GLOW_W,         GLOW_W,      GLOW_OPA,      C_BLINK_GRN, true);

    /* Знак */
    sign_obj = lv_obj_create(scr);
    /* Знак — заезжает на блок скорости на SIGN_OVERLAP px, по вертикали — по центру цифр скорости */
    lv_obj_set_size(sign_obj, SIGN_D, SIGN_D);
    lv_obj_set_pos(sign_obj, SPEED_X - SIGN_D + SIGN_OVERLAP, SIGN_Y);
    lv_obj_set_style_radius(sign_obj, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(sign_obj, lv_color_black(), 0);
    lv_obj_set_style_border_color(sign_obj, lv_color_hex(C_LABEL_GRAY), 0);
    lv_obj_set_style_border_width(sign_obj, SIGN_RING, 0);
    lv_obj_clear_flag(sign_obj, LV_OBJ_FLAG_SCROLLABLE);
    sign_lbl = lv_label_create(sign_obj);
    lv_label_set_text(sign_lbl, "");
    lv_obj_set_style_text_color(sign_lbl, lv_color_white(), 0);
    lv_obj_center(sign_lbl);
    /* диагональ "конец ограничения" (координаты в круге 55x55, pad 0) */
    {
        static lv_point_t end_pts[2] = { {15, SIGN_D - 15}, {SIGN_D - 15, 15} };
        sign_end_line = lv_line_create(sign_obj);
        lv_line_set_points(sign_end_line, end_pts, 2);
        lv_obj_set_style_line_width(sign_end_line, 4, 0);
        lv_obj_set_style_line_color(sign_end_line, lv_color_white(), 0);
        lv_obj_set_pos(sign_end_line, 0, 0);
        lv_obj_add_flag(sign_end_line, LV_OBJ_FLAG_HIDDEN);
    }
    /* «обгон запрещён»: левая машина красная, правая белая (знак 3.20).
       Машины перекрываются, как на реальном знаке: ширина 18 px, смещение 14 px
       (перекрытие 4 px), пара центрирована в круге. */
    sign_car_l = car_img(sign_obj, &img_sign_car, (SIGN_D - 32) / 2,      (SIGN_D - 15) / 2, C_SIGN_RED);
    sign_car_r = car_img(sign_obj, &img_sign_car, (SIGN_D - 32) / 2 + 14, (SIGN_D - 15) / 2, 0xffffff);
    lv_obj_add_flag(sign_car_l, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(sign_car_r, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_style_pad_all(sign_obj, 0, 0);
    lv_obj_add_flag(sign_obj, LV_OBJ_FLAG_HIDDEN);
#if HUD_PSD_DIAG
    diag_build(scr);
#endif
#if HUD_CAMS
    cams_build(scr);
#endif

    /* ACC / LKA — левый край. Контейнер 96x125: видимый значок 96x65 прижат
       вниз, сверху оставлены 60 px — ход машинки впереди по ACC_Abstandsindex
       на MQB (as_front.y уменьшается на travel 0..ACC_PAD). Линии полос
       растянуты на всю высоту блока, поэтому их Y без ACC_PAD. */
    assist_box = lv_obj_create(scr);
    lv_obj_remove_style_all(assist_box);
    lv_obj_set_size(assist_box, 96, 65 + ACC_PAD);
    lv_obj_set_pos(assist_box, LX + 10, 172 - (65 + ACC_PAD));   /* низ по нижнему краю экрана */
    lv_obj_clear_flag(assist_box, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    as_line_l = car_img(assist_box, &img_assist_line_l, ASSIST_LINE_L_X, ASSIST_LINE_L_Y, C_GREEN);
    as_line_r = car_img(assist_box, &img_assist_line_r, ASSIST_LINE_R_X, ASSIST_LINE_R_Y, C_GREEN);
    as_arcs   = car_img(assist_box, &img_assist_arcs,   ASSIST_ARCS_X,   ASSIST_ARCS_Y   + ACC_PAD + 4, C_GREEN);
    as_front  = car_img(assist_box, &img_assist_front_0, ASSIST_FRONT_0_X, ASSIST_FRONT_0_Y + ACC_PAD - ACC_LEAD_LIFT, C_GREEN);
    /* Фото впереди идёт в своих цветах: перекраска только оттенком в
       нештатных состояниях (см. update), по умолчанию — без неё.
       Pivot — верх по центру: zoom уменьшает машину вверх/в стороны. */
    lv_obj_set_style_img_recolor_opa(as_front, LV_OPA_TRANSP, 0);
    lv_img_set_pivot(as_front, img_assist_front_0.header.w / 2, 0);
    as_own    = car_img(assist_box, &img_assist_own,    ASSIST_OWN_X,    ASSIST_OWN_Y    + ACC_PAD, C_GREEN);
    lv_obj_add_flag(assist_box, LV_OBJ_FLAG_HIDDEN);

    /* Стрелка (заглушка текстом) */
    /* Стрелка навигации: картинка (hud_nav_images, 4-бит маски) + дистанция
       до манёвра под ней. Область 192x140: стрелка 192x116, строка — ниже. */
    /* анимированная стрелка (если есть /arrows.bin): кадр 192x130 — область стрелки + место бара */
    anim_img = lv_img_create(scr);
    lv_obj_set_pos(anim_img, NAV_X + ANIM_DX, 5 + ANIM_DY);
    lv_obj_add_flag(anim_img, LV_OBJ_FLAG_HIDDEN);

    arrow_ph = lv_obj_create(scr);
    lv_obj_remove_style_all(arrow_ph);
    lv_obj_set_size(arrow_ph, 192, 167);
    lv_obj_set_pos(arrow_ph, NAV_X, 5);
    lv_obj_clear_flag(arrow_ph, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    arrow_road = car_img(arrow_ph, nav_big.turn[0].road, nav_big.turn[0].rx, nav_big.turn[0].ry, C_NAV_ROAD);   /* под стрелкой */
    lv_obj_add_flag(arrow_road, LV_OBJ_FLAG_HIDDEN);
    arrow_img = car_img(arrow_ph, nav_big.turn[0].img, nav_big.turn[0].x, nav_big.turn[0].y, C_NAV_ARROW);
    lv_obj_add_flag(arrow_img, LV_OBJ_FLAG_HIDDEN);
    next_img = car_img(arrow_ph, nav_small.turn[0].img, 0, 0, C_NAV_NEXT);   /* следующий манёвр */
    lv_obj_add_flag(next_img, LV_OBJ_FLAG_HIDDEN);
    arrow_lbl = lv_label_create(arrow_ph);
    lv_label_set_text(arrow_lbl, "...");
    lv_obj_set_style_text_font(arrow_lbl, &hud_font_route, 0);
    lv_obj_set_style_text_color(arrow_lbl, lv_color_hex(C_GRAY), 0);
    lv_obj_align(arrow_lbl, LV_ALIGN_CENTER, 0, -12);
    lv_obj_add_flag(arrow_lbl, LV_OBJ_FLAG_HIDDEN);
    nav_dist_lbl = lv_label_create(arrow_ph);
    lv_label_set_text(nav_dist_lbl, "");
    lv_obj_set_style_text_font(nav_dist_lbl, &hud_font_nav, 0);
    lv_obj_set_style_text_color(nav_dist_lbl, lv_color_white(), 0);
    lv_obj_set_style_text_align(nav_dist_lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_width(nav_dist_lbl, 192);
    lv_obj_set_pos(nav_dist_lbl, 0, NAV_TOP_Y);          /* сверху, над стрелкой */
    lv_obj_add_flag(nav_dist_lbl, LV_OBJ_FLAG_HIDDEN);
    exit_lbl = lv_label_create(arrow_ph);
    lv_label_set_text(exit_lbl, "");
    lv_obj_set_style_text_font(exit_lbl, &hud_font_gear, 0);   /* как у передачи КПП */
    lv_obj_set_style_text_color(exit_lbl, lv_color_hex(C_NAV_EXIT), 0);
    lv_obj_set_style_text_align(exit_lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_width(exit_lbl, 48);
    lv_obj_set_pos(exit_lbl, 72, 46 + NAV_DY - 8);       /* центр кольца */
    lv_obj_add_flag(exit_lbl, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(arrow_ph, LV_OBJ_FLAG_HIDDEN);

    /* Машинка с открытыми элементами — в области стрелки */
    car_box = lv_obj_create(scr);
    lv_obj_remove_style_all(car_box);
    lv_obj_set_size(car_box, 192, 142);      /* +2 px — открытая крышка багажника */
    lv_obj_set_pos(car_box, NAV_X, 5);
    lv_obj_clear_flag(car_box, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    {   /* кузов — фото в своих цветах, без перекраски */
        lv_obj_t *cb = car_img(car_box, &img_car_body, CAR_BODY_X, CAR_BODY_Y, C_CAR_BODY);
        lv_obj_set_style_img_recolor_opa(cb, LV_OPA_TRANSP, 0);
    }
    {
        static const lv_img_dsc_t *under[6] = { &img_car_fl_under, &img_car_fr_under, &img_car_rl_under,
                                                &img_car_rr_under, &img_car_hood_under, &img_car_trunk_under };
        static const lv_img_dsc_t *part[6]  = { &img_car_fl, &img_car_fr, &img_car_rl,
                                                &img_car_rr, &img_car_hood, &img_car_trunk };
        static const int16_t ux[6] = { CAR_FL_UNDER_X, CAR_FR_UNDER_X, CAR_RL_UNDER_X, CAR_RR_UNDER_X, CAR_HOOD_UNDER_X, CAR_TRUNK_UNDER_X };
        static const int16_t uy[6] = { CAR_FL_UNDER_Y, CAR_FR_UNDER_Y, CAR_RL_UNDER_Y, CAR_RR_UNDER_Y, CAR_HOOD_UNDER_Y, CAR_TRUNK_UNDER_Y };
        static const int16_t px[6] = { CAR_FL_X, CAR_FR_X, CAR_RL_X, CAR_RR_X, CAR_HOOD_X, CAR_TRUNK_X };
        static const int16_t py[6] = { CAR_FL_Y, CAR_FR_Y, CAR_RL_Y, CAR_RR_Y, CAR_HOOD_Y, CAR_TRUNK_Y };
        for (int i = 0; i < 6; i++) {
            car_under[i] = car_img(car_box, under[i], ux[i], uy[i], 0x000000);
            car_part[i]  = car_img(car_box, part[i],  px[i], py[i], C_CAR_OPEN);
            /* все элементы — цветные фото (hud_images.c), без перекраски */
            lv_obj_set_style_img_recolor_opa(car_part[i], LV_OPA_TRANSP, 0);
            lv_obj_add_flag(car_under[i], LV_OBJ_FLAG_HIDDEN);
        }
    }
    for (int i = 0; i < 6; i++) lv_obj_add_flag(car_part[i], LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(car_box, LV_OBJ_FLAG_HIDDEN);

    /* Бар ускорения — под цифрами скорости, из центра в обе стороны */
    {
        int cx = SPEED_X + SPEED_W / 2;
        for (int i = 0; i < ACC_SEG; i++)
            for (int sd = 0; sd < 2; sd++) {
                lv_obj_t *q = lv_obj_create(scr);
                lv_obj_remove_style_all(q);
                lv_obj_set_size(q, ACC_SQ, ACC_SQ);
                int x = sd ? cx + ACC_GAP_MID / 2 + 1 + i * ACC_PITCH
                           : cx - ACC_GAP_MID / 2 - 1 - ACC_SQ - i * ACC_PITCH;
                lv_obj_set_pos(q, x, ACC_Y);
                lv_obj_set_style_bg_color(q, lv_color_hex(0xe01414), 0);
                lv_obj_set_style_bg_opa(q, LV_OPA_COVER, 0);
                lv_obj_set_style_radius(q, 1, 0);
                lv_obj_clear_flag(q, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
                lv_obj_add_flag(q, LV_OBJ_FLAG_HIDDEN);
                lv_obj_move_background(q);      /* бар — нижний слой: текст маршрута поверх */
                acc_sq[sd][i] = q;
            }
    }

#if HUD_LANES_PANEL
    /* Панель полос — выше бара ускорения и дистанции камеры: в своей полосе
       экрана (y 140..172) она главнее, см. lanes_update(). */
    lanes_build(scr);
#endif

    /* Полоска расхода — правый край экрана, 5 px */
    fuel_bar = lv_obj_create(scr);
    lv_obj_remove_style_all(fuel_bar);
    lv_obj_set_size(fuel_bar, 5, 1);
    lv_obj_set_pos(fuel_bar, 640 - 5, 171);
    lv_obj_set_style_bg_color(fuel_bar, lv_color_hex(C_FUEL), 0);
    lv_obj_set_style_bg_opa(fuel_bar, LV_OPA_COVER, 0);
    lv_obj_clear_flag(fuel_bar, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(fuel_bar, LV_OBJ_FLAG_HIDDEN);

    /* Pre sense: красный треугольник + надпись, поверх стрелки и машинки */
    ps_box = lv_obj_create(scr);
    lv_obj_remove_style_all(ps_box);
    lv_obj_set_size(ps_box, 192, 140);
    lv_obj_set_pos(ps_box, NAV_X, 5);
    lv_obj_clear_flag(ps_box, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    ps_tri = car_img(ps_box, &img_presense_tri, (192 - 92) / 2, 6, 0xe01414);
    car_img(ps_box, &img_presense_txt, (192 - img_presense_txt.header.w) / 2, 98, 0xffffff);
    lv_obj_add_flag(ps_box, LV_OBJ_FLAG_HIDDEN);

    /* Бар дистанции */
    {
#if HUD_NAV_BAR_TOP
        top_bar = lv_obj_create(scr);
        lv_obj_remove_style_all(top_bar);
        lv_obj_set_size(top_bar, TOP_BAR_W, TOP_BAR_H);
        lv_obj_set_pos(top_bar, 640 - TOP_BAR_W, 0);       /* правый край, на всю высоту экрана */
        lv_obj_set_style_radius(top_bar, TOP_BAR_W / 2, 0);
        lv_obj_set_style_bg_color(top_bar, lv_color_hex(C_BAR_OFF), 0);
        lv_obj_set_style_bg_opa(top_bar, LV_OPA_COVER, 0);
        lv_obj_clear_flag(top_bar, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_flag(top_bar, LV_OBJ_FLAG_HIDDEN);
        top_fill = lv_obj_create(top_bar);
        lv_obj_remove_style_all(top_fill);
        lv_obj_set_size(top_fill, TOP_BAR_W, 1);
        lv_obj_set_pos(top_fill, 0, TOP_BAR_H - 1);
        lv_obj_set_style_radius(top_fill, TOP_BAR_W / 2, 0);
        lv_obj_set_style_bg_color(top_fill, lv_color_hex(C_BAR_ON), 0);
        lv_obj_set_style_bg_opa(top_fill, LV_OPA_COVER, 0);
        lv_obj_clear_flag(top_fill, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
#endif
        /* Запасной 16-сегментный бар (HUD_NAV_BAR_TOP=0): слева от стрелки,
           чтобы не вылезать за экран и не спорить с иконкой следующего манёвра. */
        int bar_x = NAV_X, bar_y_bottom = 5 + 140;
        int seg_w = 14, seg_h = 7, seg_gap = 2;
        for (int i = 0; i < 16; i++) {
            lv_obj_t *seg = lv_obj_create(scr);
            lv_obj_set_size(seg, seg_w, seg_h);
            lv_obj_set_pos(seg, bar_x, bar_y_bottom - (i + 1) * (seg_h + seg_gap));
            lv_obj_set_style_border_width(seg, 0, 0);
            lv_obj_set_style_radius(seg, 1, 0);
            lv_obj_set_style_bg_color(seg, lv_color_hex(C_BAR_OFF), 0);
            lv_obj_clear_flag(seg, LV_OBJ_FLAG_SCROLLABLE);
            lv_obj_add_flag(seg, LV_OBJ_FLAG_HIDDEN);
            bar_seg[i] = seg;
        }
    }

    /* Маршрут — две строки под цифрами скорости: длина и остаток времени.
       Текст начинается у правого края цифр скорости. */
    route_lbl = lv_label_create(scr);
    lv_label_set_text(route_lbl, "");
    lv_obj_set_style_text_font(route_lbl, &hud_font_fuel, 0);
    lv_obj_set_style_text_color(route_lbl, lv_color_hex(C_LABEL_GRAY), 0);
    lv_obj_set_style_text_align(route_lbl, LV_TEXT_ALIGN_LEFT, 0);
    lv_label_set_long_mode(route_lbl, LV_LABEL_LONG_CLIP);
    lv_obj_set_width(route_lbl, ROUTE_W);
    lv_obj_set_pos(route_lbl, ROUTE_X, ROUTE_Y);
    lv_obj_add_flag(route_lbl, LV_OBJ_FLAG_HIDDEN);

    route_time_lbl = lv_label_create(scr);
    lv_label_set_text(route_time_lbl, "");
    lv_obj_set_style_text_font(route_time_lbl, &hud_font_fuel, 0);
    lv_obj_set_style_text_color(route_time_lbl, lv_color_hex(C_LABEL_GRAY), 0);
    lv_obj_set_style_text_align(route_time_lbl, LV_TEXT_ALIGN_LEFT, 0);
    lv_label_set_long_mode(route_time_lbl, LV_LABEL_LONG_CLIP);
    lv_obj_set_width(route_time_lbl, ROUTE_W);
    lv_obj_set_pos(route_time_lbl, ROUTE_X, ROUTE_Y + ROUTE_LH);
    lv_obj_add_flag(route_time_lbl, LV_OBJ_FLAG_HIDDEN);

#if HUD_TSR_STATE
    tsr_build(scr);
#endif

    /* Индикатор источника данных — в верхней строке, между заправкой и передачей */
    link_lbl = lv_label_create(scr);
    lv_label_set_text(link_lbl, LV_SYMBOL_BLUETOOTH " ...");
    lv_obj_set_style_text_color(link_lbl, lv_color_hex(0x666666), 0);
    lv_obj_set_pos(link_lbl, SPEED_X + SPEED_W / 2, 4);        /* x уточняется в апдейте */

    /* ===== Центр: скорость; ACC-скорость прижата к ACC слева ===== */
    int RX = 64;

    /* Скорость: фиксированная ширина под 3 цифры, выравнивание вправо,
       правый край = 194 + 244 = 438. */
    /* обводка цифр скорости: 8 копий текста со сдвигом, под основной надписью
       (толщина — HUD_OVERSPEED_WIDTH_PX, по диагоналям ~2/3 от неё) */
    {
#if HUD_OVERSPEED_WIDTH_PX < 1 || HUD_OVERSPEED_WIDTH_PX > 6
#error "HUD_OVERSPEED_WIDTH_PX must be 1..6"
#endif
        enum { OV_W = HUD_OVERSPEED_WIDTH_PX, OV_D = (HUD_OVERSPEED_WIDTH_PX * 2 + 1) / 3 };
        static const int8_t off[8][2] = { {-OV_W,0},{OV_W,0},{0,-OV_W},{0,OV_W},{-OV_D,-OV_D},{OV_D,-OV_D},{-OV_D,OV_D},{OV_D,OV_D} };
        for (int i = 0; i < 8; i++) {
            lv_obj_t *o = lv_label_create(scr);
            lv_label_set_text(o, "");
            lv_obj_set_style_text_font(o, &hud_font_speed, 0);
            lv_obj_set_style_text_color(o, lv_color_hex(C_OVERSPEED), 0);
            lv_obj_set_style_text_align(o, LV_TEXT_ALIGN_RIGHT, 0);
            lv_label_set_long_mode(o, LV_LABEL_LONG_CLIP);
            lv_obj_set_width(o, SPEED_TXT_W);
            lv_obj_set_pos(o, SPEED_TXT_X + off[i][0], 28 + off[i][1]);
            lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
            spd_outline[i] = o;
        }
    }

    speed_lbl = lv_label_create(scr);
    lv_label_set_text(speed_lbl, "");
    lv_obj_set_style_text_font(speed_lbl, &hud_font_speed, 0);
    lv_obj_set_style_text_color(speed_lbl, lv_color_white(), 0);
    lv_obj_set_style_text_align(speed_lbl, LV_TEXT_ALIGN_RIGHT, 0);
    lv_label_set_long_mode(speed_lbl, LV_LABEL_LONG_CLIP);
    lv_obj_set_width(speed_lbl, SPEED_TXT_W);
    lv_obj_set_pos(speed_lbl, SPEED_TXT_X, 28);
    lv_obj_add_flag(speed_lbl, LV_OBJ_FLAG_HIDDEN);

    /* Режим КП — над скоростью, серым, правый край по цифрам скорости
       (у цифр скорости ~6 px правого поля внутри глифа) */
    gear_lbl = lv_label_create(scr);
    lv_label_set_text(gear_lbl, "");
    lv_obj_set_style_text_font(gear_lbl, &hud_font_gear, 0);
    lv_obj_set_style_text_color(gear_lbl, lv_color_hex(C_LABEL_GRAY), 0);
    lv_obj_set_style_text_align(gear_lbl, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_set_width(gear_lbl, 250);
    lv_obj_set_pos(gear_lbl, SPEED_X + 6, 1);
    lv_obj_add_flag(gear_lbl, LV_OBJ_FLAG_HIDDEN);

    /* Сколько заправить до полного — над зоной скорости слева, на одной линии
       с режимом КП: маленькая колонка АЗС + «13 л» / «3.4 gal», серым */
    tank_icon = car_img(scr, &img_fuel_icon, SPEED_X, 2, C_LABEL_GRAY);
    lv_obj_add_flag(tank_icon, LV_OBJ_FLAG_HIDDEN);
    tank_lbl = lv_label_create(scr);
    lv_label_set_text(tank_lbl, "");
    lv_obj_set_style_text_font(tank_lbl, &hud_font_fuel, 0);
    lv_obj_set_style_text_color(tank_lbl, lv_color_hex(C_LABEL_GRAY), 0);
    lv_obj_set_pos(tank_lbl, SPEED_X + 20, 1);                 /* базовая линия — как у режима КП */
    lv_obj_add_flag(tank_lbl, LV_OBJ_FLAG_HIDDEN);

    /* ACC set-speed: значок и число — справа, под лимитом камеры (cm_lim, центр x=186);
       acc_speed_lbl (ширина ~36) центрируется по нему: 186-18 = 168. */
    acc_dot = car_img(scr, &img_acc_set, RX + 70, 145, C_GREEN);
    lv_obj_add_flag(acc_dot, LV_OBJ_FLAG_HIDDEN);

    acc_speed_lbl = lv_label_create(scr);
    lv_label_set_text(acc_speed_lbl, "");
    lv_obj_set_style_text_font(acc_speed_lbl, &hud_font_small, 0);
    lv_obj_set_style_text_color(acc_speed_lbl, lv_color_hex(0xaaaaaa), 0);
    lv_obj_set_pos(acc_speed_lbl, RX + 104, 150);
    lv_obj_add_flag(acc_speed_lbl, LV_OBJ_FLAG_HIDDEN);

    /* Лимитер — надпись LIM под значком ACC (тот же столбец, по центру его высоты) */
    lim_icon = car_img(scr, &img_limiter, RX + 70, 152, 0xffffff);
    lv_obj_add_flag(lim_icon, LV_OBJ_FLAG_HIDDEN);

    /* Режим пробки — справа от скорости ACC */
    jam_icon = car_img(scr, &img_traffic_jam, RX + 82, 148, C_GREEN);
    lv_obj_add_flag(jam_icon, LV_OBJ_FLAG_HIDDEN);


#if HUD_TOUCH_ENABLE
    build_menu(scr);                       /* ловушка касаний и меню поверх всего */
#endif
    if (hud_ota_mode()) build_ota(scr);    /* режим обновления: свой экран поверх всего */
    lv_timer_create(hud_update_cb, 50, NULL);
    lv_timer_create(anim_timer_cb, 16, NULL);
    if (HUD_LOG_HUD) arduino_printf("[hud] экран построен, lv_timer 50 мс запущен\n");
}
