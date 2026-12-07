#!/usr/bin/env python3
"""Рисует экраны для reTerminal Sticky (800x480, 1 бит) и сохраняет их в out/.

Файлы:
  main.bin, weather.bin, rates.bin  — экраны, 48 000 байт, 1 бит на пиксель,
                                      старший бит слева, 1 = чёрный
  digits.bin                         — цифры 0-9 и ':' для часов на устройстве
  manifest.json                      — время обновления и список экранов
  *.png                              — превью для проверки глазами
  state.json                         — вчерашние курсы (для стрелок ▲▼)

Запуск: python render.py --out out            (реальные данные)
        python render.py --out out --mock     (пример без интернета)
"""
import argparse
import datetime as dt
import json
import os
import urllib.request
import xml.etree.ElementTree as ET
from zoneinfo import ZoneInfo

from PIL import Image, ImageDraw, ImageFont, ImageOps

W, H = 800, 480
TZ = ZoneInfo("Asia/Bishkek")
LAT, LON = 42.8746, 74.5698  # Бишкек

# Часы рисует само устройство в этом прямоугольнике главного экрана.
CLOCK_X, CLOCK_Y, GLYPH_W, GLYPH_H = 16, 14, 48, 72

FONT_DIRS = ["/usr/share/fonts/opentype/inter", os.path.join(os.path.dirname(__file__), "fonts")]


def font(weight, size):
    names = {"r": "Inter-Regular.otf", "m": "Inter-Medium.otf", "s": "Inter-SemiBold.otf",
             "b": "Inter-Bold.otf", "x": "Inter-ExtraBold.otf"}
    for d in FONT_DIRS:
        p = os.path.join(d, names[weight])
        if os.path.exists(p):
            return ImageFont.truetype(p, size)
    return ImageFont.truetype("DejaVuSans-Bold.ttf" if weight in "bx" else "DejaVuSans.ttf", size)


DAYS = ["Понедельник", "Вторник", "Среда", "Четверг", "Пятница", "Суббота", "Воскресенье"]
DAYS_SHORT = ["Пн", "Вт", "Ср", "Чт", "Пт", "Сб", "Вс"]
MONTHS = ["января", "февраля", "марта", "апреля", "мая", "июня", "июля", "августа",
          "сентября", "октября", "ноября", "декабря"]

# ---------------------------------------------------------------- данные


def http_get(url, timeout=20):
    req = urllib.request.Request(url, headers={"User-Agent": "sticky-screens/0.1"})
    with urllib.request.urlopen(req, timeout=timeout) as r:
        return r.read()


def fetch_weather():
    url = ("https://api.open-meteo.com/v1/forecast?latitude=%s&longitude=%s"
           "&current=temperature_2m,apparent_temperature,weather_code,wind_speed_10m,relative_humidity_2m"
           "&daily=weather_code,temperature_2m_max,temperature_2m_min,precipitation_probability_max,wind_speed_10m_max"
           "&timezone=Asia%%2FBishkek&forecast_days=7&wind_speed_unit=ms" % (LAT, LON))
    return json.loads(http_get(url))


def parse_nbkr(xml_bytes):
    out = {}
    root = ET.fromstring(xml_bytes)
    for c in root.iter("Currency"):
        code = c.get("ISOCode")
        try:
            nominal = float((c.findtext("Nominal") or "1").replace(",", "."))
            value = float((c.findtext("Value") or "").replace(",", "."))
        except ValueError:
            continue
        if code:
            out[code] = value / nominal  # сом за 1 единицу
    return out, root.get("Date")


def fetch_rates():
    rates, date = {}, None
    for name in ("weekly.xml", "daily.xml"):  # daily перекрывает weekly
        try:
            r, d = parse_nbkr(http_get("https://www.nbkr.kg/XML/" + name))
            rates.update(r)
            if name == "daily.xml":
                date = d
        except Exception as e:  # noqa: BLE001
            print("NBKR", name, "error:", e)
    return rates, date


def mock_data():
    now = dt.datetime.now(TZ)
    days = [(now + dt.timedelta(days=i)).strftime("%Y-%m-%d") for i in range(7)]
    weather = {
        "current": {"temperature_2m": -3.2, "apparent_temperature": -7.1, "weather_code": 0,
                    "wind_speed_10m": 3.0, "relative_humidity_2m": 62},
        "daily": {"time": days, "weather_code": [0, 73, 3, 0, 1, 2, 71],
                  "temperature_2m_max": [-1, -1, 2, 4, 5, 1, -2],
                  "temperature_2m_min": [-9, -6, -4, -5, -3, -6, -8],
                  "precipitation_probability_max": [0, 70, 20, 0, 0, 30, 60],
                  "wind_speed_10m_max": [4, 6, 3, 2, 3, 5, 12]},
    }
    rates = {"USD": 87.45, "EUR": 96.2, "CNY": 12.09, "RUB": 1.05, "TRY": 2.03,
             "KZT": 0.174, "JPY": 0.579, "KRW": 0.0628}
    return weather, rates, now.strftime("%d.%m.%Y")


# ---------------------------------------------------------------- рисование

CURRENCIES = [("USD", 1), ("EUR", 1), ("CNY", 1), ("RUB", 1), ("TRY", 1),
              ("KZT", 100), ("JPY", 100), ("KRW", 100)]


def wmo_kind(code):
    if code is None:
        return "cloud"
    if code == 0:
        return "sun"
    if code in (1, 2):
        return "partly"
    if code == 3:
        return "cloud"
    if code in (45, 48):
        return "fog"
    if code in (71, 73, 75, 77, 85, 86):
        return "snow"
    if code >= 95:
        return "storm"
    return "rain"


WMO_TEXT = {0: "Ясно", 1: "Малооблачно", 2: "Переменная облачность", 3: "Пасмурно", 45: "Туман",
            48: "Изморозь", 51: "Морось", 53: "Морось", 55: "Морось", 61: "Небольшой дождь",
            63: "Дождь", 65: "Сильный дождь", 66: "Ледяной дождь", 67: "Ледяной дождь",
            71: "Небольшой снег", 73: "Снег", 75: "Сильный снег", 77: "Снежная крупа",
            80: "Ливень", 81: "Ливень", 82: "Сильный ливень", 85: "Снегопад", 86: "Сильный снегопад",
            95: "Гроза", 96: "Гроза с градом", 99: "Гроза с градом"}


def icon(d, kind, cx, cy, s, ink=0):
    """Простые значки погоды, s — половина размера."""
    lw = max(2, s // 9)

    def sun(x, y, r):
        d.ellipse([x - r, y - r, x + r, y + r], outline=ink, width=lw)
        import math
        for i in range(8):
            a = i * math.pi / 4
            d.line([x + math.cos(a) * r * 1.45, y + math.sin(a) * r * 1.45,
                    x + math.cos(a) * r * 1.95, y + math.sin(a) * r * 1.95], fill=ink, width=lw)

    def cloud(x, y, k):
        r = s * 0.42 * k
        d.ellipse([x - r * 1.6, y - r * 0.2, x - r * 0.2, y + r * 1.0], outline=ink, width=lw)
        d.ellipse([x - r * 0.9, y - r * 1.0, x + r * 0.7, y + r * 0.6], outline=ink, width=lw)
        d.ellipse([x + r * 0.1, y - r * 0.4, x + r * 1.5, y + r * 1.0], outline=ink, width=lw)
        d.rectangle([x - r * 1.1, y + r * 0.1, x + r * 1.1, y + r * 0.95], fill=255)
        d.line([x - r * 1.0, y + r * 1.0, x + r * 1.0, y + r * 1.0], fill=ink, width=lw)

    if kind == "sun":
        sun(cx, cy, s * 0.42)
    elif kind == "partly":
        sun(cx - s * 0.3, cy - s * 0.3, s * 0.28)
        cloud(cx + s * 0.1, cy + s * 0.1, 0.85)
    elif kind == "fog":
        for i in range(4):
            yy = cy - s * 0.5 + i * s * 0.33
            d.line([cx - s * 0.8, yy, cx + s * 0.8, yy], fill=ink, width=lw)
    else:
        cloud(cx, cy - s * 0.2, 1.0)
        if kind in ("rain", "storm"):
            for i in (-1, 0, 1):
                x = cx + i * s * 0.4
                d.line([x, cy + s * 0.55, x - s * 0.12, cy + s * 0.85], fill=ink, width=lw)
        if kind == "snow":
            for i in (-1, 0, 1):
                x = cx + i * s * 0.4
                r = s * 0.07
                d.ellipse([x - r, cy + s * 0.7 - r, x + r, cy + s * 0.7 + r], fill=ink)
        if kind == "storm":
            d.line([cx, cy + s * 0.35, cx - s * 0.15, cy + s * 0.65, cx + s * 0.1, cy + s * 0.65,
                    cx - s * 0.05, cy + s * 0.95], fill=ink, width=lw)


def tstr(v):
    v = round(v)
    return ("−%d°" % -v) if v < 0 else ("%d°" % v)


def fmt_rate(v):
    if v >= 100:
        s = "%.1f" % v
    elif v >= 10:
        s = "%.2f" % v
    else:
        s = "%.2f" % v if v >= 1 else "%.3f" % v
    return s.replace(".", ",")


def arrow(cur, prev):
    if prev is None or cur is None:
        return ""
    diff = cur - prev
    if abs(diff) < max(1e-9, prev * 0.0005):
        return "—"
    return "▲" if diff > 0 else "▼"


def new_canvas():
    img = Image.new("L", (W, H), 255)
    return img, ImageDraw.Draw(img)


def header_sub(d, title, updated):
    d.text((22, 14), title, font=font("x", 30), fill=0)
    d.text((W - 22, 22), "обновлено " + updated, font=font("m", 17), fill=0, anchor="ra")
    d.line([22, 60, W - 22, 60], fill=0, width=2)


def footer(d, text):
    d.line([22, H - 40, W - 22, H - 40], fill=0, width=2)
    d.text((22, H - 30), text, font=font("m", 16), fill=0)


def draw_main(weather, rates, prev, now):
    img, d = new_canvas()
    # Верх: место под часы (рисует устройство) + дата
    date = "%s, %d %s" % (DAYS[now.weekday()], now.day, MONTHS[now.month - 1])
    d.text((22, CLOCK_Y + GLYPH_H + 8), date, font=font("s", 21), fill=0)

    cur = weather["current"]
    daily = weather["daily"]
    icon(d, wmo_kind(cur.get("weather_code")), 470, 58, 30)
    d.text((515, 18), tstr(cur["temperature_2m"]), font=font("x", 46), fill=0)
    d.text((515, 72), "%s · ощущ. %s" % (WMO_TEXT.get(cur.get("weather_code"), ""), tstr(cur["apparent_temperature"])),
           font=font("m", 17), fill=0)
    if len(daily["time"]) > 1:
        d.text((515, 94), "Завтра %s…%s, %s" % (tstr(daily["temperature_2m_min"][1]), tstr(daily["temperature_2m_max"][1]),
                                              WMO_TEXT.get(daily["weather_code"][1], "").lower()),
               font=font("r", 16), fill=0)
    d.line([22, 124, W - 22, 124], fill=0, width=2)

    # Левая колонка: погода на 3 дня
    x0, y0 = 22, 138
    d.text((x0, y0), "ПОГОДА", font=font("x", 15), fill=0)
    for i in range(3):
        idx = i + 1
        if idx >= len(daily["time"]):
            break
        day = dt.date.fromisoformat(daily["time"][idx])
        y = y0 + 32 + i * 86
        name = "Завтра" if i == 0 else DAYS[day.weekday()]
        d.text((x0, y), name, font=font("b", 20), fill=0)
        icon(d, wmo_kind(daily["weather_code"][idx]), x0 + 205, y + 22, 20)
        d.text((x0 + 245, y + 4), tstr(daily["temperature_2m_max"][idx]), font=font("x", 26), fill=0)
        d.text((x0 + 302, y + 10), tstr(daily["temperature_2m_min"][idx]), font=font("m", 19), fill=0)
        p = daily["precipitation_probability_max"][idx]
        d.text((x0, y + 30), "%s, %s%%" % (WMO_TEXT.get(daily["weather_code"][idx], ""), p if p is not None else "—"),
               font=font("r", 16), fill=0)

    # Правая колонка: курсы
    x1 = 400
    d.line([x1 - 18, 138, x1 - 18, H - 50], fill=0, width=2)
    d.text((x1, y0), "КУРС НБКР, СОМ", font=font("x", 15), fill=0)
    for i, (code, mult) in enumerate(CURRENCIES):
        y = y0 + 30 + i * 34
        v = rates.get(code)
        label = code if mult == 1 else "%d %s" % (mult, code)
        d.text((x1, y), label, font=font("b", 19), fill=0)
        d.text((x1 + 260, y - 2), fmt_rate(v * mult) if v else "—", font=font("s", 22), fill=0, anchor="ra")
        a = arrow(v, prev.get(code))
        if a:
            d.text((W - 22, y + 2), a, font=font("m", 16), fill=0, anchor="ra")

    footer(d, "▲▼ кнопками — погода и курсы   ·   данные: Open-Meteo, НБКР   ·   %s" % now.strftime("%H:%M"))
    return img


def draw_weather(weather, now):
    img, d = new_canvas()
    header_sub(d, "Погода · Бишкек", now.strftime("%H:%M"))
    cur = weather["current"]
    icon(d, wmo_kind(cur.get("weather_code")), 60, 112, 36)
    d.text((112, 72), tstr(cur["temperature_2m"]), font=font("x", 62), fill=0)
    d.text((250, 80), "%s, ощущается %s" % (WMO_TEXT.get(cur.get("weather_code"), ""), tstr(cur["apparent_temperature"])),
           font=font("s", 19), fill=0)
    d.text((250, 110), "Ветер %d м/с · влажность %d%%" % (round(cur["wind_speed_10m"]), cur["relative_humidity_2m"]),
           font=font("r", 18), fill=0)

    daily = weather["daily"]
    n = min(7, len(daily["time"]))
    top, colw = 160, (W - 44) / 7
    d.line([22, top, W - 22, top], fill=0, width=2)
    d.line([22, top + 190, W - 22, top + 190], fill=0, width=2)
    for i in range(n):
        day = dt.date.fromisoformat(daily["time"][i])
        cx = 22 + colw * i + colw / 2
        ink = 0
        if i == 0:
            d.rectangle([22 + colw * i, top, 22 + colw * (i + 1), top + 190], fill=0)
            ink = 255
        d.text((cx, top + 12), "Сегодня" if i == 0 else DAYS_SHORT[day.weekday()], font=font("b", 17), fill=ink, anchor="ma")
        if i == 0:
            # значок белым на чёрном: рисуем на отдельном слое
            layer = Image.new("L", (80, 80), 255)
            icon(ImageDraw.Draw(layer), wmo_kind(daily["weather_code"][i]), 40, 40, 22)
            img.paste(0, (int(cx - 40), top + 36), ImageOps.invert(layer).point(lambda p: 0))
            img.paste(255, (int(cx - 40), top + 36), ImageOps.invert(layer))
            d = ImageDraw.Draw(img)
        else:
            icon(d, wmo_kind(daily["weather_code"][i]), cx, top + 76, 22)
        d.text((cx, top + 112), tstr(daily["temperature_2m_max"][i]), font=font("x", 24), fill=ink, anchor="ma")
        d.text((cx, top + 140), tstr(daily["temperature_2m_min"][i]), font=font("m", 18), fill=ink, anchor="ma")
        p = daily["precipitation_probability_max"][i]
        d.text((cx, top + 164), "%s%%" % p if p is not None else "", font=font("r", 15), fill=ink, anchor="ma")

    # Предупреждения
    alerts = []
    for i in range(n):
        name = "Сегодня" if i == 0 else DAYS_SHORT[dt.date.fromisoformat(daily["time"][i]).weekday()]
        kind = wmo_kind(daily["weather_code"][i])
        if kind == "snow" and (daily["precipitation_probability_max"][i] or 0) >= 50:
            alerts.append("%s: снег, на дорогах может быть скользко" % name)
        if daily["temperature_2m_min"][i] <= -12:
            alerts.append("%s: сильный мороз ночью, до %s" % (name, tstr(daily["temperature_2m_min"][i])))
        if (daily.get("wind_speed_10m_max") or [0] * 7)[i] >= 12:
            alerts.append("%s: сильный ветер" % name)
    y = top + 206
    for a in list(dict.fromkeys(alerts))[:2]:
        d.rectangle([22, y + 2, 40, y + 22], fill=0)
        d.text((31, y + 4), "!", font=font("x", 15), fill=255, anchor="ma")
        d.text((52, y), a, font=font("m", 19), fill=0)
        y += 30
    if not alerts:
        d.text((22, y), "Без резких изменений погоды на неделю", font=font("m", 19), fill=0)
    footer(d, "Open-Meteo   ·   ▲ главный экран   ▼ курсы")
    return img


def draw_rates(rates, prev, nbkr_date, now):
    img, d = new_canvas()
    header_sub(d, "Курсы валют · НБКР", now.strftime("%H:%M"))
    cols = [22, 220, 420, 580]
    y = 76
    for x, t in zip(cols, ["ВАЛЮТА", "КУРС, СОМ", "ВЧЕРА", "ИЗМ."]):
        d.text((x, y), t, font=font("x", 14), fill=0)
    y += 26
    for code, mult in CURRENCIES:
        d.line([22, y, W - 22, y], fill=0, width=1)
        v, p = rates.get(code), prev.get(code)
        label = code if mult == 1 else "%d %s" % (mult, code)
        d.text((cols[0], y + 8), label, font=font("b", 22), fill=0)
        d.text((cols[1], y + 6), fmt_rate(v * mult) if v else "—", font=font("x", 24), fill=0)
        d.text((cols[2], y + 9), fmt_rate(p * mult) if p else "—", font=font("r", 20), fill=0)
        if v and p:
            ch = (v - p) / p * 100
            pct = ("%+.2f%%" % ch).replace(".", ",").replace("-", "−") if abs(ch) >= 0.005 else "0,00%"
            d.text((cols[3], y + 9), "%s %s" % (arrow(v, p), pct), font=font("m", 20), fill=0)
        y += 40
    d.line([22, y, W - 22, y], fill=0, width=1)
    footer(d, "Официальный курс НБКР на %s   ·   ▲ погода   ▼ главный" % (nbkr_date or "—"))
    return img


def fit(d, text, f, maxw):
    """Обрезает строку с «…», чтобы влезла в maxw пикселей."""
    if d.textlength(text, font=f) <= maxw:
        return text
    while text and d.textlength(text + "…", font=f) > maxw:
        text = text[:-1]
    return text.rstrip() + "…"


def wrap(d, text, f, maxw, max_lines):
    words, lines, cur = text.split(), [], ""
    for w in words:
        t = (cur + " " + w).strip()
        if d.textlength(t, font=f) <= maxw:
            cur = t
        else:
            if cur:
                lines.append(cur)
            cur = w
    if cur:
        lines.append(cur)
    if len(lines) > max_lines:
        lines = lines[:max_lines]
        lines[-1] = fit(d, lines[-1] + " …", f, maxw)
    return lines


def ev_time(ev):
    if ev["all_day"]:
        return "весь день"
    return dt.datetime.fromisoformat(ev["start"]).strftime("%H:%M")


def label_small(d, xy, text):
    d.text(xy, text, font=font("x", 15), fill=0)


def pill(d, x, y, text, f):
    w = d.textlength(text, font=f)
    d.rounded_rectangle([x, y, x + w + 16, y + 26], radius=4, fill=0)
    d.text((x + 8, y + 3), text, font=f, fill=255)
    return x + w + 16


def checkbox(d, x, y, size=18, done=False):
    d.rounded_rectangle([x, y, x + size, y + size], radius=3, outline=0, width=2)


def draw_main_a(weather, rates, prev, now, tasks, events):
    """Главный экран, вариант A: часы и погода, затем три колонки — сегодня, главное, курсы."""
    img, d = new_canvas()
    date = "%s, %d %s" % (DAYS[now.weekday()], now.day, MONTHS[now.month - 1])
    d.text((22, CLOCK_Y + GLYPH_H + 6), date, font=font("s", 20), fill=0)

    cur, daily = weather["current"], weather["daily"]
    icon(d, wmo_kind(cur.get("weather_code")), 488, 56, 28)
    d.text((530, 16), tstr(cur["temperature_2m"]), font=font("x", 44), fill=0)
    d.text((530, 68), "%s · ощущ. %s" % (WMO_TEXT.get(cur.get("weather_code"), ""), tstr(cur["apparent_temperature"])),
           font=font("m", 16), fill=0)
    if len(daily["time"]) > 1:
        d.text((530, 89), fit(d, "Завтра %s…%s, %s" % (tstr(daily["temperature_2m_min"][1]), tstr(daily["temperature_2m_max"][1]),
                                                       WMO_TEXT.get(daily["weather_code"][1], "").lower()), font("r", 16), 250),
               font=font("r", 16), fill=0)
    d.line([22, 118, W - 22, 118], fill=0, width=2)

    top, bottom = 130, H - 50
    c1, c2, c3 = 22, 278, 534
    d.line([c2 - 14, top, c2 - 14, bottom], fill=0, width=2)
    d.line([c3 - 14, top, c3 - 14, bottom], fill=0, width=2)

    # Колонка 1: сегодня (календарь)
    label_small(d, (c1, top), "СЕГОДНЯ")
    y = top + 28
    if events is None:
        d.text((c1, y), "Календарь", font=font("s", 18), fill=0)
        d.text((c1, y + 24), "подключается", font=font("r", 17), fill=0)
    else:
        today = [e for e in events if dt.datetime.fromisoformat(e["start"]).date() == now.date()
                 and (e["all_day"] or dt.datetime.fromisoformat(e["end"]) > now)]
        if not today:
            d.text((c1, y), "Встреч больше нет", font=font("m", 18), fill=0)
        for ev in today[:4]:
            d.text((c1, y), ev_time(ev), font=font("x", 19), fill=0)
            lines = wrap(d, ev["title"], font("r", 17), c2 - c1 - 26, 2)
            for i, ln in enumerate(lines):
                d.text((c1, y + 23 + i * 20), ln, font=font("r", 17), fill=0)
            y += 26 + 20 * len(lines) + 8
            if y > bottom - 50:
                break

    # Колонка 2: главное (Trello)
    label_small(d, (c2, top), "ГЛАВНОЕ")
    y = top + 28
    if tasks is None:
        d.text((c2, y), "Trello", font=font("s", 18), fill=0)
        d.text((c2, y + 24), "подключается", font=font("r", 17), fill=0)
    else:
        mt = tasks.get("main")
        if mt:
            lines = wrap(d, mt["title"], font("x", 18), c3 - c2 - 46, 3)
            box_h = 14 + 22 * len(lines) + (18 if mt["tag"] else 0)
            d.rounded_rectangle([c2, y, c3 - 26, y + box_h], radius=6, outline=0, width=2)
            yy = y + 7
            if mt["tag"]:
                d.text((c2 + 10, yy), mt["tag"], font=font("x", 13), fill=0)
                yy += 18
            for ln in lines:
                d.text((c2 + 10, yy), ln, font=font("x", 18), fill=0)
                yy += 22
            y += box_h + 10
        if tasks["overdue"]:
            x = pill(d, c2, y, "%d просрочено" % tasks["overdue"], font("x", 15))
            d.text((x + 8, y + 4), "в Trello", font=font("m", 15), fill=0)
            y += 36
        shown = 0
        for t in tasks["items"]:
            if mt and t["id"] == mt["id"]:
                continue
            if y > bottom - 26:
                break
            checkbox(d, c2, y + 2, 16)
            d.text((c2 + 26, y), fit(d, t["title"], font("m", 17), c3 - c2 - 56), font=font("m", 17), fill=0)
            y += 28
            shown += 1

    # Колонка 3: курсы
    d.text((c3, top), "КУРС НБКР, СОМ", font=font("x", 15), fill=0)
    y = top + 26
    for code, mult in CURRENCIES:
        v = rates.get(code)
        d.text((c3, y), code if mult == 1 else "%d %s" % (mult, code), font=font("b", 17), fill=0)
        d.text((W - 46, y - 1), fmt_rate(v * mult) if v else "—", font=font("s", 19), fill=0, anchor="ra")
        a = arrow(v, prev.get(code))
        if a:
            d.text((W - 22, y + 2), a, font=font("m", 13), fill=0, anchor="ra")
        y += 34

    footer(d, "▲▼ экраны  ·  держать ▼ — Wi-Fi  ·  ▲+▼ — читалка  ·  %s" % now.strftime("%H:%M"))
    return img


def draw_tasks(tasks, now):
    img, d = new_canvas()
    header_sub(d, "На этой неделе · Trello", now.strftime("%H:%M"))
    rows = []
    if tasks is None:
        d.text((22, 100), "Trello подключается…", font=font("s", 24), fill=0)
        footer(d, "▲▼ экраны")
        return img, rows
    y = 72
    for t in tasks["items"][:7]:
        checkbox(d, 26, y + 11, 22)
        tf = font("x" if t["rank"] <= 1 else "m", 20)
        x_tag = W - 22
        right = ""
        if t["overdue"] and t["due"]:
            days = (now.date() - dt.datetime.fromisoformat(t["due"]).date()).days
            right = "−%d дн." % days if days > 0 else "просрочено"
        elif t["due"]:
            due = dt.datetime.fromisoformat(t["due"])
            right = ("сегодня %s" % due.strftime("%H:%M")) if due.date() == now.date() else due.strftime("%d.%m")
        if right:
            if t["overdue"]:
                w = d.textlength(right, font=font("x", 15))
                d.rounded_rectangle([x_tag - w - 12, y + 9, x_tag, y + 33], radius=3, fill=0)
                d.text((x_tag - 6, y + 12), right, font=font("x", 15), fill=255, anchor="ra")
                x_tag -= w + 22
            else:
                d.text((x_tag, y + 12), right, font=font("m", 15), fill=0, anchor="ra")
                x_tag -= d.textlength(right, font=font("m", 15)) + 12
        if t["tag"]:
            w = d.textlength(t["tag"], font=font("x", 13))
            d.rounded_rectangle([x_tag - w - 12, y + 10, x_tag, y + 32], radius=3, outline=0, width=2)
            d.text((x_tag - 6, y + 13), t["tag"], font=font("x", 13), fill=0, anchor="ra")
            x_tag -= w + 22
        d.text((62, y + 9), fit(d, t["title"], tf, x_tag - 70), font=tf, fill=0)
        rows.append({"id": t["id"], "y": y, "h": 44})
        y += 46
        d.line([22, y, W - 22, y], fill=0, width=1)
    if not tasks["items"]:
        d.text((22, 100), "В «На этой неделе» пусто", font=font("s", 24), fill=0)
    footer(d, "Касание по квадрату — «Готово» в Trello   ·   %d в списке   ·   ▲▼ экраны" % len(tasks["items"]))
    return img, rows


def draw_calendar(events, now):
    img, d = new_canvas()
    header_sub(d, "Календарь", now.strftime("%H:%M"))
    if events is None:
        d.text((22, 100), "Календарь подключается…", font=font("s", 24), fill=0)
        footer(d, "▲▼ экраны")
        return img
    y = 74
    for day_off, title in ((0, "Сегодня"), (1, "Завтра")):
        day = (now + dt.timedelta(days=day_off)).date()
        d.text((22, y), "%s · %s, %d %s" % (title.upper(), DAYS_SHORT[day.weekday()], day.day, MONTHS[day.month - 1]),
               font=font("x", 15), fill=0)
        y += 26
        evs = [e for e in events if dt.datetime.fromisoformat(e["start"]).date() == day]
        if not evs:
            d.text((22, y), "Встреч нет", font=font("m", 19), fill=0)
            y += 32
        for ev in evs[:5]:
            past = (not ev["all_day"]) and dt.datetime.fromisoformat(ev["end"]) < now
            d.text((22, y), ev_time(ev), font=font("x" if not past else "m", 20), fill=0)
            t = ev["title"] + (" · " + ev["where"] if ev["where"] else "")
            d.text((140, y + 1), fit(d, t, font("m", 19), W - 170), font=font("m", 19), fill=0)
            if past:
                d.line([140, y + 13, 140 + min(d.textlength(fit(d, t, font("m", 19), W - 170), font=font("m", 19)), W - 170), y + 13], fill=0, width=2)
            y += 32
            if y > H - 80:
                break
        y += 10
        if y > H - 100:
            break
    footer(d, "Google Calendar   ·   ▲▼ экраны")
    return img


def draw_digits():
    """11 глифов (0-9 и ':') 48x72, 1 бит, подряд."""
    f = font("x", 84)
    out = bytearray()
    previews = Image.new("L", (GLYPH_W * 11, GLYPH_H), 255)
    for i, ch in enumerate("0123456789:"):
        g = Image.new("L", (GLYPH_W, GLYPH_H), 255)
        gd = ImageDraw.Draw(g)
        gd.text((GLYPH_W / 2, GLYPH_H / 2 + 2), ch, font=f, fill=0, anchor="mm")
        out += to_bits(g)
        previews.paste(g, (i * GLYPH_W, 0))
    return bytes(out), previews


def to_bits(img):
    return ImageOps.invert(img.convert("L")).point(lambda p: 255 if p > 127 else 0).convert("1").tobytes()


def compose_clock_preview(img, digits_img, now):
    s = now.strftime("%H:%M")
    for i, ch in enumerate(s):
        idx = 10 if ch == ":" else int(ch)
        g = digits_img.crop((idx * GLYPH_W, 0, (idx + 1) * GLYPH_W, GLYPH_H))
        img.paste(g, (CLOCK_X + i * GLYPH_W, CLOCK_Y))
    return img


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default="out")
    ap.add_argument("--state", default=None, help="путь к прошлому state.json")
    ap.add_argument("--mock", action="store_true")
    ap.add_argument("--preview", action="store_true", help="сохранять PNG личных экранов (только локально!)")
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)

    now = dt.datetime.now(TZ)
    import private
    diag = {}
    if a.mock:
        weather, rates, nbkr_date = mock_data()
        tasks, events = private.mock_tasks(now), private.mock_calendar(now)
    else:
        weather = fetch_weather()
        rates, nbkr_date = fetch_rates()
        tasks = events = None
        try:
            tasks = private.fetch_trello(now)
            if tasks is None:
                diag["trello_error"] = "нет секретов TRELLO_KEY / TRELLO_TOKEN"
        except Exception as e:  # noqa: BLE001
            diag["trello_error"] = "%s %s" % (type(e).__name__, getattr(e, "code", ""))
            print("Trello error:", diag["trello_error"])
        try:
            events = private.fetch_calendar(now)
        except Exception as e:  # noqa: BLE001
            diag["calendar_error"] = "%s %s" % (type(e).__name__, getattr(e, "code", ""))
            print("Calendar error:", diag["calendar_error"])

    state = {}
    if a.state and os.path.exists(a.state):
        try:
            state = json.load(open(a.state))
        except Exception:  # noqa: BLE001
            state = {}
    # «вчерашние» курсы: храним курс прошлой даты НБКР
    prev = state.get("prev", {})
    if state.get("date") and state.get("date") != nbkr_date:
        prev = state.get("rates", {})
    new_state = {"date": nbkr_date, "rates": {k: rates.get(k) for k, _ in CURRENCIES}, "prev": prev}
    if a.mock and not prev:
        prev = {k: v * (1 + ((i % 3) - 1) * 0.002) for i, (k, v) in enumerate(rates.items())}

    digits, digits_img = draw_digits()
    pub = os.path.join(a.out, "public")
    prv = os.path.join(a.out, "private")
    os.makedirs(pub, exist_ok=True)
    os.makedirs(prv, exist_ok=True)

    tasks_img, task_rows = draw_tasks(tasks, now)
    public = {
        "main_public": draw_main(weather, rates, prev, now),  # для прошивок v0.1–v0.2
        "weather": draw_weather(weather, now),
        "rates": draw_rates(rates, prev, nbkr_date, now),
    }
    personal = {
        "main": draw_main_a(weather, rates, prev, now, tasks, events),
        "tasks": tasks_img,
        "calendar": draw_calendar(events, now),
    }

    def save(folder, name, img, png):
        bits = to_bits(img)
        assert len(bits) == W * H // 8
        open(os.path.join(folder, name + ".bin"), "wb").write(bits)
        if png:
            p = compose_clock_preview(img.copy(), digits_img, now) if name.startswith("main") else img
            p.convert("1").save(os.path.join(folder, name + ".png"))

    for name, img in public.items():
        save(pub, name, img, True)
    for name, img in personal.items():
        save(prv, name, img, a.preview or a.mock)
    # старое имя для прошивок v0.1–v0.2
    os.replace(os.path.join(pub, "main_public.bin"), os.path.join(pub, "main.bin"))
    os.replace(os.path.join(pub, "main_public.png"), os.path.join(pub, "main.png"))
    open(os.path.join(pub, "digits.bin"), "wb").write(digits)
    for f in ("weather.bin", "rates.bin", "digits.bin"):
        open(os.path.join(prv, f), "wb").write(open(os.path.join(pub, f), "rb").read())
    json.dump({"rows": task_rows}, open(os.path.join(prv, "tasks.json"), "w"))
    order = ["main", "calendar", "tasks", "rates", "weather"]
    json.dump({"updated": now.isoformat(timespec="minutes"), "screens": order,
               "clock": {"x": CLOCK_X, "y": CLOCK_Y, "w": GLYPH_W, "h": GLYPH_H}},
              open(os.path.join(prv, "manifest.json"), "w"), ensure_ascii=False)
    json.dump({"updated": now.isoformat(timespec="minutes"), "screens": ["main", "weather", "rates"]},
              open(os.path.join(pub, "manifest.json"), "w"), ensure_ascii=False)
    json.dump(new_state, open(os.path.join(pub, "state.json"), "w"))
    # только флаги «подключено», без данных
    json.dump({"updated": now.isoformat(timespec="minutes"), "trello": tasks is not None, "calendar": events is not None,
               "tasks_count": len(tasks["items"]) if tasks else 0, "events_count": len(events) if events else 0, **diag},
              open(os.path.join(pub, "status.json"), "w"))
    print("OK", now.isoformat(timespec="minutes"), "trello:", tasks is not None, "calendar:", events is not None)

if __name__ == "__main__":
    main()
