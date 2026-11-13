#!/usr/bin/env python3
"""
cut_car_photo.py — нарезка машины из фото приборки Audi (вид сверху)
----------------------------------------------------------------------------
Источник — три кадра виртуальной приборки (tools/icons/src):
  car_closed.jpg — капот и багажник закрыты, открыта передняя левая дверь;
  car_open.jpg   — капот и багажник открыты;
  car_doors.jpg  — открыты обе левые двери и передняя правая.

Из них собираются готовые RGBA-иконки для gen_hud_images.py (192x140, как
car_box в прошивке). Кузов восстанавливается зеркалом правой половины:
на фото всегда открыта хотя бы одна левая дверь, а верхняя проекция машины
симметрична, поэтому левая половина зеркалится с чистой правой.

Запуск из корня репозитория: python3 tools/cut_car_photo.py
С флагом --make-src — заново нарезать исходники из HUD_CAR_PHOTO_DIR.
"""
import os, sys
from PIL import Image, ImageChops, ImageDraw, ImageFilter

TOOLS = os.path.dirname(os.path.abspath(__file__))
ICONS = os.path.join(TOOLS, "icons")
SRC = os.path.join(ICONS, "src")
PHOTO_DIR = os.environ.get("HUD_CAR_PHOTO_DIR", "/tmp/opencode/hud_body_doors")

CW, CH = 192, 140          # контейнер car_box в прошивке (192x142)
BODY_H = 136               # кузов по высоте (4 px сверху — вылет открытого капота)
BODY_Y = 4

# ---- исходники: окна нарезки из 4K-фото (x0, y0, x1, y1) -------------------
SRC_FRAMES = {
    "car_closed": ("20261113_051619.jpg", (1100, 1000, 2650, 2750)),
    "car_open":   ("20261113_051644.jpg", (1650, 800, 2800, 2350)),
    "car_doors":  ("20261113_051709.jpg", (1200, 500, 3050, 2500)),
}

# ---- калибровка в координатах сохранённых исходников -----------------------
# bbox кузова (без открытых элементов и зеркал), (x0, y0, x1, y1)
CLOSED_BODY = (496, 82, 1420, 1662)     # car_closed.jpg: серебристый кузов
OPEN_BODY = (215, 105, 1040, 1440)      # car_open.jpg: по бортам, без красного
DOORS_BODY = (560, 520, 1300, 1720)     # car_doors.jpg: борта кузова

# окна поиска красных деталей в координатах исходников
DOOR_FL_BOX = (20, 170, 720, 800)       # car_closed.jpg, передняя левая
DOOR_RL_BOX = (180, 880, 660, 1240)     # car_doors.jpg, задняя левая
HOOD_BOX = (150, 30, 1150, 500)         # car_open.jpg, капот
TRUNK_BOX = (150, 750, 1150, 1450)      # car_open.jpg, крышка багажника

RED_MIN_R, RED_DG, RED_DB = 90, 45, 45  # критерий красного
BG_THR = 40                             # яркость фона


def load(name):
    return Image.open(os.path.join(SRC, name + ".jpg")).convert("RGB")


def red_mask(im):
    r, g, b = im.split()
    return ImageChops.multiply(
        ImageChops.multiply(r.point(lambda v: 255 if v > RED_MIN_R else 0),
                            ImageChops.subtract(r, g).point(lambda v: 255 if v > RED_DG else 0)),
        ImageChops.subtract(r, b).point(lambda v: 255 if v > RED_DB else 0))


def largest_box(mask, step=4):
    """bbox самой крупной связной области (по сетке step x step)."""
    w, h = mask.size
    sm = mask.resize((w // step, h // step), Image.BOX).point(lambda v: 255 if v >= 128 else 0)
    px = sm.load()
    seen = bytearray(sm.width * sm.height)
    best = (0, None)
    from collections import deque
    for yy in range(sm.height):
        for xx in range(sm.width):
            i = yy * sm.width + xx
            if seen[i] or px[xx, yy] < 128:
                continue
            q = deque([(xx, yy)]); seen[i] = 1
            n = 0; x0 = x1 = xx; y0 = y1 = yy
            while q:
                x, y = q.popleft(); n += 1
                if x < x0: x0 = x
                if x > x1: x1 = x
                if y < y0: y0 = y
                if y > y1: y1 = y
                for dx, dy in ((1, 0), (-1, 0), (0, 1), (0, -1)):
                    nx, ny = x + dx, y + dy
                    if 0 <= nx < sm.width and 0 <= ny < sm.height:
                        j = ny * sm.width + nx
                        if not seen[j] and px[nx, ny] >= 128:
                            seen[j] = 1; q.append((nx, ny))
            if n > best[0]:
                best = (n, (x0 * step, y0 * step, (x1 + 1) * step, (y1 + 1) * step))
    return best[1]


def fill_holes(mask, box):
    """Заменить дырки внутри силуэта (стёкла, тени) на непрозрачные."""
    c = mask.crop(box)
    w, h = c.size
    b = Image.new("L", (w + 2, h + 2), 255)      # рамка = фон
    b.paste(c.point(lambda v: 0 if v else 255), (1, 1))
    ImageDraw.floodfill(b, (0, 0), 128, thresh=0)
    out = b.point(lambda v: 0 if v == 128 else 255).crop((1, 1, w + 1, h + 1))
    return out


def cut_part(im, box, kind="red", smooth=2):
    """Вырезать красную деталь: alpha — силуэт с заполненными дырками, RGB — фото."""
    win = im.crop(box)
    if kind == "red":
        core = red_mask(win)
    else:
        core = win.convert("L").point(lambda v: 255 if v > BG_THR else 0)
    bb = largest_box(core)
    if not bb:
        return None
    m = fill_holes(core, bb)
    m = m.filter(ImageFilter.MaxFilter(smooth * 2 + 1)).filter(ImageFilter.MinFilter(smooth * 2 + 1))
    bb2 = m.getbbox()
    if not bb2:
        return None
    m = m.crop(bb2)
    rgb = win.crop((bb[0] + bb2[0], bb[1] + bb2[1], bb[0] + bb2[2], bb[1] + bb2[3]))
    out = rgb.convert("RGBA")
    out.putalpha(m)
    return out, (box[0] + bb[0] + bb2[0], box[1] + bb[1] + bb2[1])


def scale_alpha(im, size):
    """RGBA -> size с мягкой альфой без тёмной каймы (RGB и A отдельно)."""
    rgb = im.convert("RGB").resize(size, Image.LANCZOS, reducing_gap=4.0)
    a = im.getchannel("A").resize(size, Image.LANCZOS, reducing_gap=4.0)
    out = rgb.convert("RGBA"); out.putalpha(a)
    return out


def body_from_closed():
    """Кузов: правая половина car_closed + её зеркало вместо открытой двери."""
    im = load("car_closed")
    x0, y0, x1, y1 = CLOSED_BODY
    cx = (x0 + x1) // 2
    half = max(cx - x0, x1 - cx)
    right = im.crop((cx, y0, cx + half, y1))          # чистая половина
    L = right.convert("L")
    w, h = right.size
    px = L.load()
    solid = Image.new("L", (w, h), 0)
    sp = solid.load()
    for y in range(h):                                # заливка от центра до правого края
        xr = -1
        for x in range(w - 1, -1, -1):
            if px[x, y] > BG_THR:
                xr = x
                break
        if xr >= 0:
            for x in range(xr + 1):
                sp[x, y] = 255
    solid = solid.filter(ImageFilter.MaxFilter(5)).filter(ImageFilter.MinFilter(5))
    right_rgba = right.convert("RGBA"); right_rgba.putalpha(solid)
    left_rgba = right_rgba.transpose(Image.FLIP_LEFT_RIGHT)
    full = Image.new("RGBA", (half * 2, h), (200, 200, 200, 0))
    full.paste(left_rgba, (0, 0), left_rgba)
    full.paste(right_rgba, (half, 0), right_rgba)
    # обрезка по силуэту и масштаб до BODY_H
    bb = full.getchannel("A").getbbox()
    full = full.crop(bb)
    s = BODY_H / full.height
    size = (max(1, round(full.width * s)), BODY_H)
    body = scale_alpha(full, size)
    canvas = Image.new("RGBA", (CW, CH), (0, 0, 0, 0))
    bx = (CW - body.width) // 2
    canvas.paste(body, (bx, BODY_Y), body)
    return canvas, bx, s


def body_span(body, y):
    """Левая и правая границы силуэта кузова в строке y (контейнер 192x140)."""
    a = body.getchannel("A").load()
    xs = [x for x in range(CW) if a[x, max(0, min(CH - 1, y))] > 40]
    return (min(xs), max(xs)) if xs else (CW // 2, CW // 2)


def place(img, x, y, w=None):
    """Вписать RGBA в канву 192x140 (w — принудительная ширина, пропорции по вкусу)."""
    if w and w != img.width:
        h = max(1, round(img.height * w / img.width))
        img = scale_alpha(img, (w, h))
    c = Image.new("RGBA", (CW, CH), (0, 0, 0, 0))
    c.paste(img, (round(x), round(y)), img)
    return c


def main():
    if "--make-src" in sys.argv:
        os.makedirs(SRC, exist_ok=True)
        for name, (fn, box) in SRC_FRAMES.items():
            im = Image.open(os.path.join(PHOTO_DIR, fn)).convert("RGB")
            im.crop(box).save(os.path.join(SRC, name + ".jpg"), quality=92)
            print("src", name, im.crop(box).size)

    closed = load("car_closed")
    body, body_x, s = body_from_closed()
    print("body", body.getchannel("A").getbbox(), "x", body_x, "scale", round(s, 4))

    # ---- двери: размер и место — по фото, привязка к левому борту кузова ----
    fl, fl_pos = cut_part(closed, DOOR_FL_BOX)
    fl_s = scale_alpha(fl, (max(1, round(fl.width * s)), max(1, round(fl.height * s))))
    fl_y = BODY_Y + (fl_pos[1] - CLOSED_BODY[1]) * s
    edge = body_span(body, fl_y + fl_s.height / 2)[0]
    fl_x = edge - fl_s.width + 4                       # 4 px под напуск на петлю
    door_fl = place(fl_s, fl_x, fl_y)

    s2 = BODY_H / (DOORS_BODY[3] - DOORS_BODY[1])
    rl, rl_pos = cut_part(load("car_doors"), DOOR_RL_BOX)
    rl_s = scale_alpha(rl, (max(1, round(rl.width * s2)), max(1, round(rl.height * s2))))
    rl_y = BODY_Y + (rl_pos[1] - DOORS_BODY[1]) * s2
    edge = body_span(body, rl_y + rl_s.height / 2)[0]
    rl_x = edge - rl_s.width + 4
    door_rl = place(rl_s, rl_x, rl_y)

    # ---- капот: по ширине фото, центр по оси кузова -------------------------
    s3 = BODY_H / (OPEN_BODY[3] - OPEN_BODY[1])
    hood, hood_pos = cut_part(load("car_open"), HOOD_BOX)
    hood_img = place(hood, CW / 2 - hood.width * s3 / 2,
                     BODY_Y + (hood_pos[1] - OPEN_BODY[1]) * s3, round(hood.width * s3))

    # ---- багажник: низ по корме кузова -------------------------------------
    # Кадр с открытым багажником несимметричен: правый фонарь ярче левого.
    # Верхняя проекция машины симметрична, поэтому правая половина крышки
    # зеркалится на левую. Низ отдаём кузову — бампер и оба фонаря остаются
    # узнаваемыми, как на закрытой машине.
    trunk, trunk_pos = cut_part(load("car_open"), TRUNK_BOX)
    trunk_w = round(trunk.width * s3)
    trunk_img = place(trunk, CW / 2 - trunk_w / 2, CH - round(trunk.height * s3), trunk_w)
    half = trunk_img.crop((CW // 2, 0, CW, CH))
    trunk_img = place(half.transpose(Image.FLIP_LEFT_RIGHT), 0, 0)
    trunk_img.paste(half, (CW // 2, 0), half)
    keep = Image.new("L", (CW, CH), 255)
    ImageDraw.Draw(keep).rectangle([0, 129, CW, CH], fill=0)      # бампер — из кузова
    trunk_img.putalpha(ImageChops.multiply(trunk_img.getchannel("A"), keep))

    canvas = {
        "door_fl": door_fl,
        "door_fr": place(fl_s.transpose(Image.FLIP_LEFT_RIGHT),
                         CW - fl_x - fl_s.width, fl_y),
        "door_rl": door_rl,
        "door_rr": place(rl_s.transpose(Image.FLIP_LEFT_RIGHT),
                         CW - rl_x - rl_s.width, rl_y),
        "hood": hood_img,
        "trunk": trunk_img,
    }

    for name, img in (("car", body),) + tuple(canvas.items()):
        bb = img.getchannel("A").getbbox()
        print(name, "bbox", bb, "size", (bb[2] - bb[0], bb[3] - bb[1]) if bb else None)
        img.save(os.path.join(ICONS, name + ".png"))

    # ---- отладочная сборка: закрыто / все открыто / по одному --------------
    def render(open_set):
        pv = Image.new("RGB", (CW, CH), (0, 0, 0))
        pv.paste(body, (0, 0), body)
        for k in ("door_fl", "door_fr", "door_rl", "door_rr", "hood", "trunk"):
            if k in open_set:
                pv.paste(canvas[k], (0, 0), canvas[k])
        return pv
    sets = [set(), {"door_fl"}, {"door_fr"}, {"door_rl"}, {"door_rr"}, {"hood"}, {"trunk"},
            {"door_fl", "door_fr", "door_rl", "door_rr", "hood", "trunk"}]
    sheet = Image.new("RGB", (CW * 4 + 30, CH * 2 + 10), (40, 40, 40))
    for n, st in enumerate(sets):
        sheet.paste(render(st), ((n % 4) * (CW + 10), (n // 4) * (CH + 10)))
    sheet.resize((sheet.width * 2, sheet.height * 2), Image.LANCZOS).save(
        os.path.join(TOOLS, "_car_cut_preview.png"))


if __name__ == "__main__":
    main()
