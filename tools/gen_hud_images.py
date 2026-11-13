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
# Вид сверху: кузов, двери, капот и багажник нарезаны из фото приборки
# (tools/cut_car_photo.py -> tools/icons/car.png, door_*.png, hood.png,
# trunk.png). Элементы уже стоят на канве 192x140 в своих местах, цвета — из
# фото, поэтому в прошивке они рисуются без img_recolor.
CW, CH = 192, 140

def rrect(d, box, r, **kw):
    d.rounded_rectangle([c * S for c in box], radius=r * S, **kw)

def car_icon(name):
    """Готовая RGBA-иконка машины из tools/icons (см. tools/cut_car_photo.py)."""
    return Image.open(os.path.join(ICONS, name + ".png")).convert("RGBA")

def car_under(img, grow=1):
    """Чёрная подложка под открытый элемент: его альфа, чуть расширенная,
    чтобы кузов не просвечивал по краю."""
    a = img.getchannel("A")
    return a.filter(ImageFilter.MaxFilter(grow * 2 + 1)) if grow else a

def door_under(img, side):
    """Тёмная щель в борту под петлёй открытой двери."""
    bb = img.getchannel("A").getbbox()
    m = Image.new("L", (CW, CH), 0)
    if bb:
        x = bb[2] - 4 if side == "L" else bb[0]
        ImageDraw.Draw(m).rectangle([x, bb[1] + 2, x + 4, bb[3] - 2], fill=255)
    return m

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
    m = ImageChops.multiply(m, grad.resize((AW * S, AH * S), Image.BILINEAR))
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

ICONS = os.environ.get("HUD_ICON_DIR", os.path.join(os.path.dirname(os.path.abspath(__file__)), "icons"))
ICON_SRC = ICONS
FRONT_PHOTO = os.path.join(ICON_SRC, "front_car.png")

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

    bimg = car_icon("car")
    bbb = bimg.getchannel("A").getbbox()
    bc, bx, by = (bimg.crop(bbb), bbb[0], bbb[1]) if bbb else (bimg, 0, 0)
    body = (bc, bx, by)
    items_color.append(("img_car_body", bc))
    offs.append(("CAR_BODY", bx, by))
    parts = []
    for k in ("FL", "FR", "RL", "RR"):
        d = car_icon("door_" + k.lower())
        cu = add(f"img_car_{k.lower()}_under", door_under(d, k[1]), f"CAR_{k}_UNDER")
        bb = d.getchannel("A").getbbox()
        dc, dx, dy = (d.crop(bb), bb[0], bb[1]) if bb else (d, 0, 0)
        items_color.append((f"img_car_{k.lower()}", dc))
        offs.append((f"CAR_{k}", dx, dy))
        parts.append((cu, (dc, dx, dy)))
    for k in ("HOOD", "TRUNK"):
        d = car_icon(k.lower())
        bb = d.getchannel("A").getbbox()
        dc, dx, dy = (d.crop(bb), bb[0], bb[1]) if bb else (d, 0, 0)
        cu = add(f"img_car_{k.lower()}_under", car_under(d), f"CAR_{k}_UNDER")
        items_color.append((f"img_car_{k.lower()}", dc))
        offs.append((f"CAR_{k}", dx, dy))
        parts.append((cu, (dc, dx, dy)))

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
                pv.paste(r, (rx, ry), r)          # элемент — цветное фото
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
    sh.resize((sh.width * 4, sh.height * 4), Image.BILINEAR).save(os.path.join(TOOLS, "preview_icons.png"))

    total = sum(im.size[0] * im.size[1] for _, im in items) + \
            3 * sum(im.size[0] * im.size[1] for _, im in items_color)
    print(f"картинок {len(items) + len(items_color)}, данных {total} байт")

if __name__ == "__main__":
    main()
