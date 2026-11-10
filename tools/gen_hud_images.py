#!/usr/bin/env python3
"""
gen_hud_images.py — генератор графики HUD (маски ALPHA_8BIT для LVGL 8)
------------------------------------------------------------------------------
Все картинки — одноцветные маски прозрачности (LV_IMG_CF_ALPHA_8BIT). Цвет
задаётся в прошивке стилем img_recolor, поэтому одна маска даёт и зелёную,
и красную мигалку, и серый/красный элемент машины.

Выход: waveshare_hud_mockup/hud_images.c / hud_images.h + tools/preview_*.png.
Запуск из корня репозитория: python3 tools/gen_hud_images.py   (нужен Pillow)
"""
import math, os
from PIL import Image, ImageDraw, ImageFilter, ImageChops

S = 8                      # суперсэмплинг
TOOLS = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.join(TOOLS, "..", "waveshare_hud_mockup")      # папка скетча

def canvas(w, h):
    return Image.new("L", (w * S, h * S), 0)

def down(img, w, h):
    return img.resize((w, h), Image.LANCZOS)

def P(pts):
    return [(x * S, y * S) for x, y in pts]

# ---------------------------------------------------------------- мигалки ----
BW = BH = 46

def arrow_shape(d, grow=0.0):
    """Стрелка влево в стиле контрольной лампы: треугольная голова + хвост."""
    g = grow
    cy = BH / 2
    tip, neck, tail = 4 - g, 22, 42 + g
    head_h, shaft_h = 19 + g, 7.5 + g
    pts = [(tip, cy), (neck + g * 0.4, cy - head_h), (neck + g * 0.4, cy - shaft_h),
           (tail, cy - shaft_h), (tail, cy + shaft_h), (neck + g * 0.4, cy + shaft_h),
           (neck + g * 0.4, cy + head_h)]
    d.polygon(P(pts), fill=255)

def blinker_masks():
    fill = canvas(BW, BH); arrow_shape(ImageDraw.Draw(fill))
    outl = canvas(BW, BH); arrow_shape(ImageDraw.Draw(outl), grow=2.6)
    # мягкий блик сверху на заливке (яркость через альфу: 1.0 -> 0.82 к низу)
    grad = Image.linear_gradient("L").resize((BW * S, BH * S)).point(lambda v: 255 - int(v * 0.18))
    fill = Image.composite(grad, Image.new("L", fill.size, 0), fill)
    return down(outl, BW, BH), down(fill, BW, BH)

# ---------------------------------------------------------------- машина -----
# Вид сверху в стиле приборки: светлый кузов с тенями, тёмные стёкла,
# красная полоса фонарей. Яркость = альфа маски (фон HUD чёрный, поэтому
# белая маска с альфой рисует оттенки серого). Каждый открываемый элемент —
# две маски: чёрная подложка (закрывает кузов/проём) + красная с тенями.
CW, CH = 192, 140
CX = CW / 2
TOP, BOT = 6, 134
HW = 29                      # полуширина кузова

def rrect(d, box, r, **kw):
    d.rounded_rectangle([c * S for c in box], radius=r * S, **kw)

def half_width(y):
    """Полуширина кузова на высоте y: закруглённый нос, прямые борта, скруглённая корма."""
    nose_r, tail_r = 20.0, 11.0
    if y < TOP + nose_r:                       # нос: эллиптическое скругление
        t = (TOP + nose_r - y) / nose_r
        return (HW - 2) * math.sqrt(max(0.0, 1 - t ** 2.4))
    if y > BOT - tail_r:                       # корма
        t = (y - (BOT - tail_r)) / tail_r
        return HW * math.sqrt(max(0.0, 1 - t ** 2.6))
    # лёгкое сужение к носу (капот уже салона на 2 px)
    k = min(1.0, (y - TOP - nose_r) / 25.0)
    return HW - 2 + 2 * k

def body_shape(inset=0.0):
    m = canvas(CW, CH); d = ImageDraw.Draw(m)
    ys = [TOP + inset + (BOT - TOP - 2 * inset) * i / 400 for i in range(401)]
    left = [(CX - max(0.0, half_width(y) - inset), y) for y in ys]
    right = [(CX + max(0.0, half_width(y) - inset), y) for y in reversed(ys)]
    d.polygon(P(left + right), fill=255)
    return m

def vgrad(y0, y1, a0, a1, h=CH):
    """Вертикальный градиент альфы на весь холст, между y0 и y1."""
    g = Image.new("L", (CW * S, h * S), 0); px = ImageDraw.Draw(g)
    for y in range(h * S):
        t = min(max((y / S - y0) / max(y1 - y0, 1e-6), 0), 1)
        px.line([(0, y), (CW * S, y)], fill=int(a0 + (a1 - a0) * t))
    return g

def paint(base, mask, value_img):
    return Image.composite(value_img, base, mask)

def region(y0, y1, inset=2.5):
    cut = canvas(CW, CH); ImageDraw.Draw(cut).rectangle([0, y0 * S, CW * S, y1 * S], fill=255)
    return ImageChops.multiply(body_shape(inset), cut)

_car_rgba = None

def car_photo_rgba():
    """Кузов из фото tools/icons/car.png: фон вырезается заливкой от края,
    масштаб до высоты контейнера, по центру. Возвращает RGBA 192x140."""
    global _car_rgba
    if _car_rgba is not None:
        return _car_rgba
    im = Image.open(CAR_PHOTO).convert("RGB")
    bgc = im.getpixel((0, 0))
    solid = Image.new("RGB", im.size, bgc)
    dr, dg, db = ImageChops.difference(im, solid).split()
    dm = ImageChops.lighter(ImageChops.lighter(dr, dg), db).point(lambda v: 255 if v < 55 else 0)
    ImageDraw.floodfill(dm, (0, 0), 128, thresh=0)
    mask = dm.point(lambda v: 0 if v == 128 else 255)
    bb = mask.getbbox()
    rgb = im.crop(bb)
    m = mask.crop(bb)
    h = CH
    w = max(1, round(rgb.size[0] * h / rgb.size[1]))
    rgb = rgb.resize((w, h), Image.LANCZOS)
    m = m.resize((w, h), Image.LANCZOS)
    rgba = rgb.convert("RGBA")
    rgba.putalpha(m)
    out = Image.new("RGBA", (CW, CH), (0, 0, 0, 0))
    out.paste(rgba, ((CW - w) // 2, 0), rgba)
    _car_rgba = out
    return out

def car_alpha():
    return car_photo_rgba().getchannel("A")

def photo_edge(y, side):
    """Край силуэта кузова на высоте y (1x-координаты контейнера)."""
    a = car_alpha().load()
    yy = int(max(0, min(CH - 1, y)))
    xs = [x for x in range(CW) if a[x, yy] > 40]
    if not xs:
        return CW / 2
    return min(xs) if side == "L" else max(xs)

def photo_region(y0, y1):
    """Полоса силуэта кузова между y0 и y1 (суперсэмплинг)."""
    band = Image.new("L", (CW * S, CH * S), 0)
    ImageDraw.Draw(band).rectangle([0, y0 * S, CW * S, y1 * S], fill=255)
    return ImageChops.multiply(car_alpha().resize((CW * S, CH * S), Image.LANCZOS), band)

def body_mask():
    """Кузов: фото car.png; если файла нет — прежняя рисованная схема."""
    if os.path.exists(CAR_PHOTO):
        return car_photo_rgba()
    l, r = CX - HW, CX + HW
    img = Image.composite(Image.new("L", (CW * S, CH * S), 70), canvas(CW, CH), body_shape())
    img = paint(img, region(TOP, 42), vgrad(TOP, 42, 235, 185))           # капот
    ws = canvas(CW, CH); ImageDraw.Draw(ws).polygon(P([(l + 5, 42), (r - 5, 42), (r - 9, 56), (l + 9, 56)]), fill=255)
    img = paint(img, ws, vgrad(42, 56, 60, 35))                          # лобовое
    roof = canvas(CW, CH); rrect(ImageDraw.Draw(roof), (l + 9, 56, r - 9, 100), 4, fill=255)
    img = paint(img, roof, vgrad(56, 100, 215, 175))                     # крыша
    rw = canvas(CW, CH); ImageDraw.Draw(rw).polygon(P([(l + 9, 100), (r - 9, 100), (r - 6, 112), (l + 6, 112)]), fill=255)
    img = paint(img, rw, vgrad(100, 112, 35, 55))                        # заднее стекло
    img = paint(img, region(112, 124, 3), vgrad(112, 124, 150, 120))     # крышка багажника
    img = paint(img, region(124, BOT, 2), Image.new("L", img.size, 85))  # бампер
    d = ImageDraw.Draw(img)
    for side in (-1, 1):                                                  # боковые стёкла
        x0 = CX + side * (HW - 4); x1 = CX + side * (HW - 8.5)
        d.polygon(P([(x0, 50), (x1, 57), (x1, 99), (x0, 104)]), fill=40)
        for y in (48, 76, 103):                                           # швы дверей
            d.line(P([(CX + side * HW, y), (CX + side * (HW - 4), y)]), fill=20, width=S)
    edge = ImageChops.subtract(body_shape(), body_shape(1.4))
    img = ImageChops.lighter(img, edge.point(lambda v: int(v * 0.95)))
    for side in (-1, 1):
        x = CX + side * HW
        d.polygon(P([(x, 44), (x + side * 7, 45.5), (x + side * 7.5, 49), (x, 50)]), fill=200)
    m = down(img, CW, CH)
    rgba = Image.new("RGBA", (CW, CH), (0, 0, 0, 0))
    rgba.paste(Image.new("RGBA", (CW, CH), (230, 230, 230, 255)), (0, 0), m)
    return rgba

def car_hood_mask(y_flat=28, y_top=8):
    """Капот: заполненный полукруг (верхняя половина эллипса), выпуклый вперёд."""
    xl = photo_edge(y_flat, "L")
    xr = photo_edge(y_flat, "R")
    cx, rx = (xl + xr) / 2, (xr - xl) / 2
    ry = y_flat - y_top
    m = canvas(CW, CH); d = ImageDraw.Draw(m)
    pts = [(xl, y_flat)]
    n = 32
    for k in range(1, n):
        a = math.pi * k / n
        pts.append((cx - rx * math.cos(a), y_flat - ry * math.sin(a)))
    pts.append((xr, y_flat))
    d.polygon(P(pts), fill=255)
    return m

TRUNK_EXTRA = 2

def trunk_mask(y0=114, y_split=126):
    """Багажник: прямые борта сверху и ровное скруглённое (эллипс) днище.
    На TRUNK_EXTRA пикселей длиннее холста — открытая крышка выступает назад."""
    h = CH + TRUNK_EXTRA
    xl = photo_edge(y_split, "L")
    xr = photo_edge(y_split, "R")
    cx, rx = (xl + xr) / 2, (xr - xl) / 2
    ry = (h - 1) - y_split
    m = Image.new("L", (CW * S, h * S), 0); d = ImageDraw.Draw(m)
    pts = [(xl, y0), (xr, y0), (xr, y_split)]
    n = 24
    for k in range(1, n):
        a = math.pi * k / n
        pts.append((cx + rx * math.cos(a), y_split + ry * math.sin(a)))
    pts.append((xl, y_split))
    d.polygon(P(pts), fill=255)
    return m

def elem_masks(kind):
    """-> (подложка, красная маска) для капота и багажника; геометрия — по фото."""
    under = canvas(CW, CH); red = canvas(CW, CH)
    if kind == "HOOD":
        reg = car_hood_mask(30, 2)                      # полукруг вверх, до передка
        u = down(reg, CW, CH)
        u = ImageChops.multiply(u, car_alpha())         # не выходить за кузов
        r = ImageChops.multiply(u, down(vgrad(2, 30, 190, 255), CW, CH))
        return u, r
    elif kind == "TRUNK":
        h = CH + TRUNK_EXTRA
        reg = trunk_mask()                              # ровное скругление снизу
        under = reg
        red = ImageChops.multiply(reg, vgrad(114, h, 205, 255, h))
        ImageDraw.Draw(red).line(P([(CW / 2 - 40, 120), (CW / 2 + 40, 120)]), fill=130, width=S)
        return down(under, CW, h), down(red, CW, h)
    return down(under, CW, CH), down(red, CW, CH)

_door_rgba = None

def door_photo():
    """Дверь из tools/icons/door_l.png: фон удаляется, остаётся красная панель."""
    global _door_rgba
    if _door_rgba is not None:
        return _door_rgba
    im = Image.open(DOOR_PHOTO).convert("RGB")
    bgc = im.getpixel((0, 0))
    solid = Image.new("RGB", im.size, bgc)
    dr, dg, db = ImageChops.difference(im, solid).split()
    dm = ImageChops.lighter(ImageChops.lighter(dr, dg), db).point(lambda v: 255 if v < 40 else 0)
    ImageDraw.floodfill(dm, (0, 0), 128, thresh=0)
    mask = dm.point(lambda v: 0 if v == 128 else 255)
    bb = mask.getbbox()
    out = im.crop(bb).convert("RGBA")
    out.putalpha(mask.crop(bb))
    _door_rgba = out
    return out

def door_under(kind):
    """Тёмный проём в борту под открытой дверью."""
    side = kind[1]
    y0, ln = (42, 30) if kind[0] == "F" else (72, 28)
    hx = photo_edge(y0 + ln / 2, side)
    m = Image.new("L", (CW, CH), 0)
    x = hx if side == "L" else hx - 4.0
    ImageDraw.Draw(m).rectangle([x, y0 + 1, x + 4.0, y0 + ln - 1], fill=255)
    return m

def door_rgba(kind):
    """Открытая дверь: door_l.png (повёрнута окном к кузову), для правых — зеркало."""
    side = kind[1]
    y0, ln = (42, 30) if kind[0] == "F" else (72, 28)
    th = ln + 8
    src = door_photo()                                 # без поворота
    tw = max(1, round(src.size[0] * th / src.size[1]))
    s = src.resize((tw, th), Image.LANCZOS)
    if side == "R":
        s = s.transpose(Image.FLIP_LEFT_RIGHT)
    hx = photo_edge(y0 + ln / 2, side)
    extra = 3 if kind[0] == "R" else 0                 # задние ещё ближе к кузову
    x = (hx - tw + 4 + extra) if side == "L" else (hx - 4 - extra)
    out = Image.new("RGBA", (CW, CH), (0, 0, 0, 0))
    out.paste(s, (x, y0 - 14), s)
    return out

def car_outline(d, cx, top, w, h, t, erase=False, taper=0.0):
    """Машина сзади контуром (стиль контрольных ламп): кабина-трапеция, пояс с
    зеркалами, кузов, фонари, бампер, колёса. erase=True — залить силуэт нулём
    (чтобы передняя машина закрывала задние). taper — сужение кузова кверху
    (0 — без перспективы; для машины впереди — лёгкая перспектива)."""
    cab_b = top + h * 0.40
    body_b = top + h * 0.82
    if erase:
        sil = [(cx - w * 0.24, top), (cx + w * 0.24, top), (cx + w * 0.34, cab_b),
               (cx + w * 0.50, cab_b), (cx + w * 0.50, top + h), (cx - w * 0.50, top + h),
               (cx - w * 0.50, cab_b), (cx - w * 0.34, cab_b)]
        d.polygon(P(sil), fill=0)
        return
    lw = max(1, int(t * S))
    # кабина
    d.line(P([(cx - w * 0.33, cab_b), (cx - w * 0.23, top + t / 2), (cx + w * 0.23, top + t / 2), (cx + w * 0.33, cab_b)]),
           fill=255, width=lw, joint="curve")
    # пояс с зеркалами
    d.line(P([(cx - w * 0.56, cab_b - t * 0.2), (cx + w * 0.56, cab_b - t * 0.2)]), fill=255, width=lw)
    # кузов: при taper — трапеция (низ шире верха), иначе скруглённый прямоугольник
    if taper > 0:
        bb, bt = w * 0.47, w * (0.47 - taper)
        d.line(P([(cx - bb, body_b), (cx - bt, cab_b), (cx + bt, cab_b), (cx + bb, body_b)]),
               fill=255, width=lw, joint="curve")
        d.line(P([(cx - bb, body_b), (cx + bb, body_b)]), fill=255, width=lw)
    else:
        rrect(d, (cx - w * 0.47, cab_b, cx + w * 0.47, body_b), h * 0.09, outline=255, width=lw)
    # фонари
    ly = top + h * 0.58
    for sx in (-1, 1):
        d.line(P([(cx + sx * w * 0.40, ly), (cx + sx * w * 0.20, ly)]), fill=255, width=max(1, int(t * 1.25 * S)))
    # бампер
    d.line(P([(cx - w * 0.14, top + h * 0.71), (cx + w * 0.14, top + h * 0.71)]), fill=255, width=max(1, int(t * 0.9 * S)))
    # колёса
    for sx in (-1, 1):
        x0, x1 = sorted((cx + sx * w * 0.45, cx + sx * w * 0.27))
        rrect(d, (x0, body_b - t / 2, x1, top + h), 0.8, fill=255)

# ---------------------------------------------------------------- значки -----
# Видимая иконка ACC / Lane Assist. TRAVEL — зона хода машины впереди над
# значком; должна совпадать с ACC_PAD в hud_mockup.c.
AW, AH = 96, 65
TRAVEL = 60
LEAD_LIFT = 30          # ближнее положение машины впереди (ACC_LEAD_LIFT в hud_mockup.c)
ARC_DY = 4              # сдвиг дуг вниз (в hud_mockup.c: ASSIST_ARCS_Y + ACC_PAD + 4)
BLOCK_H = AH + TRAVEL

# Машина впереди из фото (tools/icons/front_car.png) либо контуром, если файла нет.
# Ближняя ширина согласована с капотом (60 px), дальние убывают.
FRONT_W = 60
_front_rgba = None

def front_photo_rgba():
    """Цветная машина из фото: белый фон вырезается заливкой от краёв, тень и
    водяной знак не попадают. RGB сохраняется, альфа — по силуэту."""
    global _front_rgba
    if _front_rgba is not None:
        return _front_rgba
    im = Image.open(FRONT_PHOTO).convert("RGB")
    w, h = im.size
    # рабочая зона без водяного знака в правом нижнем углу
    x0, x1 = int(w * 0.10), int(w * 0.90)
    y0, y1 = int(h * 0.10), int(h * 0.90)
    sub = im.crop((x0, y0, x1, y1))
    L = sub.convert("L")
    # фон — светлые пиксели, связанные с краем
    bg = L.point(lambda v: 255 if v >= 236 else 0)
    ImageDraw.floodfill(bg, (0, 0), 128, thresh=0)
    mask = bg.point(lambda v: 0 if v == 128 else 255)
    bb = mask.getbbox()
    dark = L.point(lambda v: 255 if v < 120 else 0)
    bd = dark.getbbox()
    if bb and bd:                                   # отрезаем тень под колёсами
        bb = (bb[0], bb[1], bb[2], min(bb[3], bd[3] + 2))
    if not bb:
        bb = (0, 0, sub.size[0], sub.size[1])
    car_rgb = Image.composite(sub.crop(bb), Image.new("RGB", (bb[2] - bb[0], bb[3] - bb[1]), (0, 0, 0)),
                              mask.crop(bb))
    rgba = car_rgb.convert("RGBA")
    rgba.putalpha(mask.crop(bb))
    _front_rgba = rgba
    return rgba

def front_car(scale):
    """Машина впереди: цветное фото; без файла — контур."""
    if os.path.exists(FRONT_PHOTO):
        src = front_photo_rgba()
        tw = max(6, round(FRONT_W * scale))
        th = max(6, round(tw * src.size[1] / src.size[0]))
        s = src.resize((tw, th), Image.LANCZOS)
        m = Image.new("RGBA", (AW, AH), (0, 0, 0, 0))
        m.paste(s, ((AW - tw) // 2, 0), s)
        return m
    m = canvas(AW, AH)
    car_outline(ImageDraw.Draw(m), AW / 2, 1.5, 58.5 * 0.83 * scale, 37.3 * 0.83 * scale,
                max(1.0, 2.2 * scale), taper=0.12)
    mask = down(m, AW, AH)
    rgba = Image.new("RGBA", (AW, AH), (0, 0, 0, 0))
    rgba.paste(Image.new("RGBA", (AW, AH), (200, 200, 200, 255)), (0, 0), mask)
    return rgba

def hood_mask():
    """Свой автомобиль — только капот: светлая заливка с затемнением кпереди
    (вверх), низ шире верха и прижат к краю экрана."""
    m = canvas(AW, AH); d = ImageDraw.Draw(m)
    cx = AW / 2
    yb, yt = AH - 0.6, AH - 11.0
    hb_t, hb_b, rt, bump = 26.0, 29.0, 6.0, 2.0
    pts = [(cx - hb_b, yb), (cx - hb_t, yt + rt)]
    # левый скруглённый верхний угол (180° -> 270°)
    for k in range(1, 7):
        a = math.pi + (math.pi / 2) * k / 6
        pts.append((cx - hb_t + rt + rt * math.cos(a), yt + rt + rt * math.sin(a)))
    # верхняя плавная дуга
    for k in range(1, 25):
        t = k / 24
        pts.append((cx - hb_t + rt + (2 * hb_t - 2 * rt) * t, yt - bump * math.sin(math.pi * t)))
    # правый скруглённый верхний угол (270° -> 360°)
    for k in range(0, 7):
        a = -math.pi / 2 + (math.pi / 2) * k / 6
        pts.append((cx + hb_t - rt + rt * math.cos(a), yt + rt + rt * math.sin(a)))
    pts += [(cx + hb_t, yt + rt), (cx + hb_b, yb)]
    d.polygon(P(pts), fill=255)

    # градиент: у нижнего края светлее, кпереди (вверх) темнее
    grad = Image.new("L", (1, AH * S))
    gp = grad.load()
    n = AH * S
    for yy in range(n):
        gp[0, yy] = 120 + int(80 * yy / (n - 1))
    m = ImageChops.multiply(m, grad.resize((AW * S, AH * S), Image.NEAREST))
    return down(m, AW, AH)

def arcs_mask():
    """Волны радара ACC: три дуги, выпуклые вверх, по центру."""
    m = canvas(AW, AH); d = ImageDraw.Draw(m)
    for y, hw in ((26.0, 15.0), (30.5, 11.5), (35.0, 8.0)):
        R = 30.0
        a = math.degrees(math.asin(hw / R))
        d.arc([(AW / 2 - R) * S, y * S, (AW / 2 + R) * S, (y + 2 * R) * S],
              270 - a, 270 + a, fill=255, width=int(1.9 * S))
    return down(m, AW, AH)

def lane_line():
    """Линия полосы на всю высоту блока: тонкая, с заметной перспективой
    (сходится кверху), без уголков."""
    m = canvas(AW, BLOCK_H); d = ImageDraw.Draw(m)
    d.line(P([(2.0, BLOCK_H - 1), (17.0, 1)]), fill=255, width=int(2.2 * S))
    return down(m, AW, BLOCK_H)

def assist_masks():
    ll = lane_line()
    return {
        "own": hood_mask(),
        "arcs": arcs_mask(),
        "front": [front_car(1.0)],   # один размер: в прошивке масштабируется zoom
        "line_l": ll,
        "line_r": ll.transpose(Image.FLIP_LEFT_RIGHT),
    }

def jam_mask():
    """Режим пробки: три машины уступом, передняя закрывает задние."""
    W, H = 40, 22
    m = canvas(W, H); d = ImageDraw.Draw(m)
    for n, (cx, top) in enumerate(((11, 1), (18, 3.5), (26, 6))):
        if n: car_outline(d, cx, top, 20, 15.5, 1.6, erase=True)
        car_outline(d, cx, top, 20, 15.5, 1.6)
    return down(m, W, H)

def presense_tri():
    """Предупреждающий треугольник со скруглёнными углами и вырезанным '!'.
    Скругление: внутренний треугольник + обводка толщиной 2r (сумма Минковского)."""
    W, H = 92, 80
    r = 5.0
    m = canvas(W, H); d = ImageDraw.Draw(m)
    A, B, C = (W / 2, 1.5 + r * 1.9), (W - 1.5 - r * 1.1, H - 1.5 - r), (1.5 + r * 1.1, H - 1.5 - r)
    d.polygon(P([A, B, C]), fill=255)
    d.line(P([A, B, C, A]), fill=255, width=int(2 * r * S), joint="curve")
    for x, y in (A, B, C):
        d.ellipse([(x - r) * S, (y - r) * S, (x + r) * S, (y + r) * S], fill=255)
    cx = W / 2
    d.polygon(P([(cx - 5.2, 24), (cx + 5.2, 24), (cx + 3.4, 54), (cx - 3.4, 54)]), fill=0)
    d.ellipse([(cx - 5) * S, 59 * S, (cx + 5) * S, 69 * S], fill=0)
    return down(m, W, H)

def text_mask(text, px):
    from PIL import ImageFont
    fp = os.path.join(os.path.dirname(os.path.abspath(__file__)), "fonts", "Montserrat-Bold.ttf")
    f = ImageFont.truetype(fp, px * S)
    im = Image.new("L", (len(text) * px * S, px * 2 * S), 0)
    ImageDraw.Draw(im).text((2 * S, 2 * S), text, font=f, fill=255)
    im = im.crop(im.getbbox())
    return im.resize((round(im.width / S), round(im.height / S)), Image.LANCZOS)

def sign_car():
    """Машина сзади, залитая — для знака «обгон запрещён» (3.20)."""
    W, H = 18, 15
    m = canvas(W, H); d = ImageDraw.Draw(m)
    cx = W / 2
    d.polygon(P([(cx - 5.5, 6.5), (cx - 4, 1), (cx + 4, 1), (cx + 5.5, 6.5)]), fill=255)       # кабина
    d.polygon(P([(cx - 4.0, 5.8), (cx - 3, 2.2), (cx + 3, 2.2), (cx + 4.0, 5.8)]), fill=0)     # стекло
    rrect(d, (0.5, 6, W - 0.5, 12.5), 1.5, fill=255)                                          # кузов
    for sx in (-1, 1):
        x = cx + sx * 6
        d.rectangle([(x - 1.6) * S, 8 * S, (x + 1.6) * S, 9.6 * S], fill=0)                   # фонари
        rrect(d, (x - 1.8, 11.5, x + 1.8, 14.8), 0.6, fill=255)                                # колёса
    return down(m, W, H)

def fuel_icon():
    """Маленькая колонка АЗС для «сколько заправить» (свой рисунок, ISO-подобный)."""
    W, H = 15, 16
    m = canvas(W, H); d = ImageDraw.Draw(m)
    rrect(d, (0.8, 0.8, 9.2, 13.6), 1.2, fill=255)                 # корпус
    rrect(d, (2.4, 2.6, 7.6, 6.4), 0.6, fill=0)                    # окошко
    rrect(d, (0.0, 13.0, 10.0, 15.6), 0.8, fill=255)               # основание
    w = int(1.9 * S)
    d.line(P([(9.0, 6.8), (11.4, 6.8), (11.4, 12.4)]), fill=255, width=w, joint="curve")       # шланг вниз
    d.arc([10.5 * S, 10.6 * S, 14.4 * S, 14.6 * S], 0, 180, fill=255, width=w)                  # петля
    d.line(P([(13.9, 12.6), (13.9, 4.4), (11.4, 1.8)]), fill=255, width=w, joint="curve")      # пистолет
    return down(m, W, H)

def cam_icon():
    """Значок «фотовидеофиксация»: фотоаппарат с объективом из колец и вспышкой (свой рисунок, без рамки)."""
    W, H = 38, 29
    m = canvas(W, H); d = ImageDraw.Draw(m)
    def disc(cx, cy, r, v):
        d.ellipse([(cx - r) * S, (cy - r) * S, (cx + r) * S, (cy + r) * S], fill=v)
    rrect(d, (0.4, 9.0, 30.0, 27.8), 2.0, fill=255)                # корпус
    rrect(d, (14.6, 5.6, 19.0, 9.6), 0.5, fill=255)                # видоискатель
    d.ellipse([2.6 * S, 12.0 * S, 7.4 * S, 14.4 * S], fill=0)      # окошко слева
    cx, cy = 24.6, 18.6
    disc(cx, cy, 10.6, 0)                                          # светлый зазор вокруг объектива
    disc(cx, cy, 9.2, 255); disc(cx, cy, 7.0, 0)                   # внешнее кольцо
    disc(cx, cy, 5.6, 255); disc(cx, cy, 3.9, 0)                   # среднее кольцо
    disc(cx, cy, 2.7, 255)                                         # зрачок
    pts = []                                                       # вспышка — семилучевая звезда
    for k in range(14):
        r = 5.0 if k % 2 == 0 else 2.3
        a = math.radians(-100 + k * 360 / 14)
        pts.append((33.0 + r * math.cos(a), 5.2 + r * math.sin(a)))
    d.polygon(P(pts), fill=255)
    return down(m, W, H)

def lim_mask():
    """Лимитер: надпись LIM (Montserrat Bold, OFL)."""
    from PIL import ImageFont
    fp = os.path.join(os.path.dirname(os.path.abspath(__file__)), "fonts", "Montserrat-Bold.ttf")
    f = ImageFont.truetype(fp, 18 * S)
    im = Image.new("L", (60 * S, 30 * S), 0)
    ImageDraw.Draw(im).text((2 * S, 2 * S), "LIM", font=f, fill=255)
    im = im.crop(im.getbbox())
    return im.resize((round(im.width / S), round(im.height / S)), Image.LANCZOS)

def mask_from_file(path, invert, h_target, w_target=None, margin=0):
    """Значок из картинки: яркость (или инверсия) -> альфа, обрезка, масштаб.
    margin — сколько пикселей по краю исходника стереть (рамки/уголки)."""
    im = Image.open(path).convert("L")
    if invert: im = ImageChops.invert(im)
    im = im.point(lambda v: 0 if v < 70 else min(255, int((v - 70) * 255 / 150)))
    if margin:
        clean = Image.new("L", im.size, 0)
        clean.paste(im.crop((margin, margin, im.width - margin, im.height - margin)), (margin, margin))
        im = clean
    im = im.crop(im.getbbox())
    if w_target is None: w_target = max(1, round(im.width * h_target / im.height))
    return im.resize((w_target, h_target), Image.LANCZOS)

# ---------------------------------------------------------------- вывод ------
def crop(img):
    bb = img.getbbox()
    if not bb: return img, 0, 0
    return img.crop(bb), bb[0], bb[1]

def c_array(name, img):
    w, h = img.size
    data = list(img.tobytes())
    rows = []
    for i in range(0, len(data), 24):
        rows.append("    " + ",".join(f"0x{v:02x}" for v in data[i:i + 24]) + ",")
    return (f"static const uint8_t {name}_map[] = {{\n" + "\n".join(rows) + "\n};\n"
            f"const lv_img_dsc_t {name} = {{\n"
            f"    .header.cf = LV_IMG_CF_ALPHA_8BIT, .header.always_zero = 0, .header.reserved = 0,\n"
            f"    .header.w = {w}, .header.h = {h}, .data_size = {w * h}, .data = {name}_map,\n}};\n\n")

def c_array_color(name, img):
    """RGBA -> LV_IMG_CF_TRUE_COLOR_ALPHA (RGB565 + A). В проекте
    LV_COLOR_16_SWAP = 1, поэтому старший байт RGB565 идёт первым."""
    w, h = img.size
    raw = img.tobytes()
    data = bytearray()
    for i in range(0, len(raw), 4):
        r, g, b, a = raw[i], raw[i + 1], raw[i + 2], raw[i + 3]
        if a == 0:
            data += b"\x00\x00\x00"
            continue
        c = ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3)
        data += bytes(((c >> 8) & 0xFF, c & 0xFF, a))
    rows = []
    for i in range(0, len(data), 24):
        rows.append("    " + ",".join(f"0x{v:02x}" for v in data[i:i + 24]) + ",")
    return (f"static const uint8_t {name}_map[] = {{\n" + "\n".join(rows) + "\n};\n"
            f"const lv_img_dsc_t {name} = {{\n"
            f"    .header.cf = LV_IMG_CF_TRUE_COLOR_ALPHA, .header.always_zero = 0, .header.reserved = 0,\n"
            f"    .header.w = {w}, .header.h = {h}, .data_size = {w * h * 3}, .data = {name}_map,\n}};\n\n")

ICON_SRC = os.environ.get("HUD_ICON_DIR", os.path.join(os.path.dirname(os.path.abspath(__file__)), "icons"))
FRONT_PHOTO = os.path.join(ICON_SRC, "front_car.png")
CAR_PHOTO = os.path.join(ICON_SRC, "car.png")
DOOR_PHOTO = os.path.join(ICON_SRC, "door_l.png")

def main():
    items, items_color, offs = [], [], []
    outl, fill = blinker_masks()
    items += [("img_blink_l_outline", outl), ("img_blink_l_fill", fill),
              ("img_blink_r_outline", outl.transpose(Image.FLIP_LEFT_RIGHT)),
              ("img_blink_r_fill", fill.transpose(Image.FLIP_LEFT_RIGHT))]

    def add(name, im, off_name=None):
        c, x, y = crop(im)
        items.append((name, c))
        if off_name: offs.append((off_name, x, y))
        return c, x, y

    bimg = body_mask()
    bbb = bimg.getchannel("A").getbbox()
    bc, bx, by = (bimg.crop(bbb), bbb[0], bbb[1]) if bbb else (bimg, 0, 0)
    body = (bc, bx, by)
    items_color.append(("img_car_body", bc))
    offs.append(("CAR_BODY", bx, by))
    parts = []
    for k in ("FL", "FR", "RL", "RR"):
        cu = add(f"img_car_{k.lower()}_under", door_under(k), f"CAR_{k}_UNDER")
        d = door_rgba(k)
        bb = d.getchannel("A").getbbox()
        dc, dx, dy = (d.crop(bb), bb[0], bb[1]) if bb else (d, 0, 0)
        items_color.append((f"img_car_{k.lower()}", dc))
        offs.append((f"CAR_{k}", dx, dy))
        parts.append((cu, (dc, dx, dy)))
    for k in ("HOOD", "TRUNK"):
        u, r = elem_masks(k)
        cu = add(f"img_car_{k.lower()}_under", u, f"CAR_{k}_UNDER")
        cr = add(f"img_car_{k.lower()}", r, f"CAR_{k}")
        parts.append((cu, cr))

    am = assist_masks()
    assist = {}
    for k in ("own", "arcs", "line_l", "line_r"):
        assist[k] = add(f"img_assist_{k}", am[k], f"ASSIST_{k.upper()}")
    fronts = []
    for i, im in enumerate(am["front"]):
        bb = im.getchannel("A").getbbox()
        c, x, y = (im.crop(bb), bb[0], bb[1]) if bb else (im, 0, 0)
        fronts.append((c, x, y))
        items_color.append((f"img_assist_front_{i}", c))
        offs.append((f"ASSIST_FRONT_{i}", x, y))
    assist["front"] = fronts[0]          # для превью — ближний (самый крупный) размер

    acc_icon = mask_from_file(os.path.join(ICON_SRC, "acc_set.png"), True, 26, margin=12)
    items.append(("img_acc_set", acc_icon))
    jam_icon = jam_mask()
    items.append(("img_traffic_jam", jam_icon))
    lim_icon = lim_mask()
    items.append(("img_limiter", lim_icon))
    items.append(("img_presense_tri", presense_tri()))
    items.append(("img_sign_car", sign_car()))
    items.append(("img_fuel_icon", fuel_icon()))
    items.append(("img_cam_icon", cam_icon()))
    items.append(("img_presense_txt", text_mask("PreSense", 22)))

    with open(os.path.join(OUT, "hud_images.c"), "w") as f:
        f.write("/* Сгенерировано tools/gen_hud_images.py — не править вручную */\n")
        f.write("#define LV_LVGL_H_INCLUDE_SIMPLE\n#include \"lvgl.h\"\n\n")
        for n, im in items: f.write(c_array(n, im))
        for n, im in items_color: f.write(c_array_color(n, im))
    with open(os.path.join(OUT, "hud_images.h"), "w") as f:
        f.write("/* Сгенерировано tools/gen_hud_images.py — не править вручную */\n"
                "#ifndef HUD_IMAGES_H\n#define HUD_IMAGES_H\n#include \"lvgl.h\"\n\n")
        for n, _ in items: f.write(f"LV_IMG_DECLARE({n});\n")
        for n, _ in items_color: f.write(f"LV_IMG_DECLARE({n});\n")
        f.write(f"\n/* Смещения: CAR_* внутри {CW}x{CH}; ASSIST_* (own/front/arcs) внутри {AW}x{AH}, ASSIST_LINE_* внутри {AW}x{BLOCK_H} */\n")
        for n, x, y in offs: f.write(f"#define {n}_X {x}\n#define {n}_Y {y}\n")
        f.write("\n#endif\n")

    # ---- превью машины: все элементы открыты + по одному
    def render_car(open_set):
        pv = Image.new("RGB", (CW, CH), (0, 0, 0))
        b, bx, by = body
        pv.paste(b, (bx, by), b)          # цветное фото
        for k, ((u, ux, uy), (r, rx, ry)) in zip(("FL", "FR", "RL", "RR", "HOOD", "TRUNK"), parts):
            if k in open_set:
                if k in ("HOOD", "TRUNK"):        # у дверей подложки нет
                    pv.paste(Image.new("RGB", u.size, (0, 0, 0)), (ux, uy), u)
                if r.mode == "RGBA":
                    pv.paste(r, (rx, ry), r)          # дверь — цветное фото
                else:
                    pv.paste(Image.new("RGB", r.size, (235, 25, 25)), (rx, ry), r)
        return pv
    sets = [set(), {"FL"}, {"FR"}, {"RL"}, {"TRUNK"}, {"HOOD"}, {"FL", "FR", "RL", "RR", "HOOD", "TRUNK"}]
    sheet = Image.new("RGB", (CW * 4 + 30, CH * 2 + 10), (40, 40, 40))
    for n, st in enumerate(sets):
        sheet.paste(render_car(st), ((n % 4) * (CW + 10), (n // 4) * (CH + 10)))
    sheet.resize((sheet.width * 2, sheet.height * 2), Image.LANCZOS).save(os.path.join(TOOLS, "preview_car.png"))

    # ---- превью значков: ACC активен + LKA обе линии / LKA одна жёлтая / ACC пассив / пробка / ACC-скорость
    G, Y, W, GR = (40, 230, 40), (255, 200, 0), (235, 235, 235), (150, 150, 150)
    def render_assist(cols):
        pv = Image.new("RGB", (AW, BLOCK_H), (0, 0, 0))
        for k, col in cols.items():
            if col is None: continue
            im, x, y = assist[k]
            yy = y if k.startswith("line") else y + TRAVEL
            if k == "front": yy -= LEAD_LIFT          # ближнее положение, как в прошивке
            if k == "arcs": yy += ARC_DY              # дуги опущены, как в прошивке
            if im.mode == "RGBA":
                pv.paste(im, (x, yy), im)             # цветное фото
            else:
                pv.paste(Image.new("RGB", im.size, col), (x, yy), im)
        return pv
    variants = [
        {"own": GR, "front": G, "arcs": G, "line_l": G, "line_r": G},
        {"own": GR, "front": G, "arcs": G, "line_l": Y, "line_r": G},
        {"own": GR, "front": W, "arcs": None, "line_l": None, "line_r": None},
        {"own": GR, "front": None, "arcs": None, "line_l": G, "line_r": G},
    ]
    sh = Image.new("RGB", (AW * 4 + 50 + 110, BLOCK_H + 10), (40, 40, 40))
    for n, v in enumerate(variants):
        sh.paste(render_assist(v), (5 + n * (AW + 10), 5))
    x0 = 5 + 4 * (AW + 10)
    for im, x in ((acc_icon, x0), (jam_icon, x0 + 32), (lim_icon, x0 + 70)):
        tile = Image.new("RGB", im.size, (0, 0, 0)); tile.paste(Image.new("RGB", im.size, G), (0, 0), im)
        sh.paste(tile, (x, 40))
    sh.resize((sh.width * 4, sh.height * 4), Image.NEAREST).save(os.path.join(TOOLS, "preview_icons.png"))

    total = sum(im.size[0] * im.size[1] for _, im in items) + \
            3 * sum(im.size[0] * im.size[1] for _, im in items_color)
    print(f"картинок {len(items) + len(items_color)}, данных {total} байт")

if __name__ == "__main__":
    main()
