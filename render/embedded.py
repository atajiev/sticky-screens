#!/usr/bin/env python3
"""Генерирует экраны, вшитые в прошивку (настройка Wi-Fi, загрузка), в firmware/sticky/screens.h."""
import os
import sys

from PIL import ImageDraw

sys.path.insert(0, os.path.dirname(__file__))
from render import W, H, font, new_canvas, to_bits  # noqa: E402


def setup_screen():
    img, d = new_canvas()
    d.text((28, 22), "Настройка Wi-Fi", font=font("x", 40), fill=0)
    d.line([28, 80, W - 28, 80], fill=0, width=2)
    steps = [
        "1.  На телефоне откройте Wi-Fi и подключитесь к сети",
        "      «Sticky-Setup» (без пароля)",
        "2.  Откроется страница настройки. Если не открылась,",
        "      зайдите в браузере на 192.168.4.1",
        "3.  Нажмите «Configure WiFi», выберите домашнюю сеть",
        "      2,4 ГГц и введите пароль",
        "4.  Sticky перезапустится и покажет главный экран",
    ]
    y = 100
    for s in steps:
        d.text((28, y), s, font=font("m", 22), fill=0)
        y += 40
    d.rectangle([0, H - 44, W, H], fill=0)
    d.text((28, H - 34), "Ещё сети (телефон, работа): держать ▼ 2 секунды → «Добавить сеть»", font=font("s", 18), fill=255)
    return img


def loading_screen():
    img, d = new_canvas()
    d.text((W / 2, 170), "Загружаю экраны…", font=font("x", 40), fill=0, anchor="ma")
    d.text((W / 2, 240), "Кнопки работают и во время загрузки:", font=font("m", 22), fill=0, anchor="ma")
    d.text((W / 2, 272), "▲▼ — экраны, держать ▼ 2 с — сети Wi-Fi, держать OK — голос", font=font("m", 22), fill=0, anchor="ma")
    d.text((W / 2, 330), "Если экран не меняется от кнопок — Sticky выключен: подключите USB", font=font("r", 18), fill=0, anchor="ma")
    return img


MENU_ROW_Y0, MENU_ROW_H = 76, 50


def wifi_menu():
    """Фон меню сетей: строка 0 — «Автовыбор», строки 1-5 — сети (их рисует прошивка), строка 6 — «Добавить сеть»."""
    img, d = new_canvas()
    d.text((28, 16), "Сети Wi-Fi", font=font("x", 34), fill=0)
    d.text((W - 28, 28), "● — подключено сейчас", font=font("m", 17), fill=0, anchor="ra")
    d.line([28, 66, W - 28, 66], fill=0, width=2)
    d.text((60, MENU_ROW_Y0 + 12), "Автовыбор: лучшая сеть с интернетом", font=font("s", 22), fill=0)
    d.text((60, MENU_ROW_Y0 + 6 * MENU_ROW_H + 12), "+ Добавить сеть", font=font("s", 22), fill=0)
    d.rectangle([0, H - 44, W, H], fill=0)
    d.text((28, H - 34), "▲▼ выбрать   ·   OK — подключиться   ·   держать ▼ — выход", font=font("s", 18), fill=255)
    return img


def no_internet():
    img, d = new_canvas()
    d.text((W / 2, 150), "Нет интернета", font=font("x", 40), fill=0, anchor="ma")
    d.text((W / 2, 220), "Ни одна сохранённая сеть Wi-Fi не дала интернет.", font=font("m", 22), fill=0, anchor="ma")
    d.text((W / 2, 252), "Sticky сам повторит попытку (от 1 до 15 минут).", font=font("m", 22), fill=0, anchor="ma")
    d.text((W / 2, 310), "Держать ▼ 2 секунды — меню сетей Wi-Fi", font=font("s", 22), fill=0, anchor="ma")
    return img


TIMER_BTNS = [("5 мин", 300), ("15 мин", 900), ("25 мин", 1500), ("Старт / пауза", -1), ("Стоп", -2)]
TIMER_BTN_Y, TIMER_BTN_H = 356, 64


def timer_btn_rects():
    xs = [22, 152, 282, 412, 632]
    ws = [118, 118, 118, 208, 146]
    return [(x, TIMER_BTN_Y, w, TIMER_BTN_H) for x, w in zip(xs, ws)]


def timer_screen():
    img, d = new_canvas()
    d.text((22, 14), "Таймер", font=font("x", 30), fill=0)
    d.text((W - 22, 22), "OK — старт / пауза", font=font("m", 17), fill=0, anchor="ra")
    d.line([22, 60, W - 22, 60], fill=0, width=2)
    for (label, _), (x, y, w, h) in zip(TIMER_BTNS, timer_btn_rects()):
        d.rounded_rectangle([x, y, x + w, y + h], radius=8, outline=0, width=3)
        d.text((x + w / 2, y + h / 2), label, font=font("x", 21), fill=0, anchor="mm")
    d.text((22, H - 30), "Голосом «таймер 10 минут» — в следующей версии   ·   ▲▼ экраны", font=font("m", 16), fill=0)
    return img


def min_label():
    from PIL import Image
    img = Image.new("L", (96, 48), 255)
    ImageDraw.Draw(img).text((0, 4), "мин", font=font("x", 34), fill=0)
    return img


def small_label(text, w=128, h=28):
    """Короткая надпись для главного экрана (прошивка сама кириллицу не рисует)."""
    from PIL import Image
    img = Image.new("L", (w, h), 255)
    ImageDraw.Draw(img).text((0, 3), text, font=font("s", 19), fill=0)
    return img


def touch_cal():
    img, d = new_canvas()
    d.text((W / 2, 190), "Настройка касаний", font=font("x", 36), fill=0, anchor="ma")
    d.text((W / 2, 248), "Коснитесь центра кружка", font=font("m", 24), fill=0, anchor="ma")
    return img


def voice_rec():
    img, d = new_canvas()
    d.ellipse([W / 2 - 34, 96, W / 2 + 34, 164], fill=0)
    d.text((W / 2, 196), "Говорите…", font=font("x", 44), fill=0, anchor="ma")
    d.text((W / 2, 266), "Держите OK, пока говорите, и отпустите в конце", font=font("m", 24), fill=0, anchor="ma")
    d.text((W / 2, 302), "Микрофон снизу · до 15 секунд", font=font("m", 22), fill=0, anchor="ma")
    return img


def voice_wait():
    img, d = new_canvas()
    d.text((W / 2, 180), "Распознаю…", font=font("x", 44), fill=0, anchor="ma")
    d.text((W / 2, 250), "Запись отправлена на сервер, это займёт несколько секунд", font=font("m", 22), fill=0, anchor="ma")
    return img


def voice_err():
    img, d = new_canvas()
    d.text((W / 2, 150), "Не получилось распознать", font=font("x", 40), fill=0, anchor="ma")
    d.text((W / 2, 220), "Нет связи с сервером или нет ключа устройства.", font=font("m", 22), fill=0, anchor="ma")
    d.text((W / 2, 252), "Проверьте Wi-Fi (держать ▼ 2 с) и попробуйте ещё раз.", font=font("m", 22), fill=0, anchor="ma")
    d.text((W / 2, 320), "Любая кнопка — назад", font=font("s", 22), fill=0, anchor="ma")
    return img


def reader_switch():
    img, d = new_canvas()
    d.text((W / 2, 170), "Открываю читалку…", font=font("x", 40), fill=0, anchor="ma")
    d.text((W / 2, 240), "Вернуться к экранам: в читалке Настройки →", font=font("m", 22), fill=0, anchor="ma")
    d.text((W / 2, 272), "«Вернуться к дашборду»", font=font("s", 22), fill=0, anchor="ma")
    return img


def emit(name, img):
    b = to_bits(img)
    rows = []
    for i in range(0, len(b), 32):
        rows.append("  " + ",".join("0x%02x" % x for x in b[i:i + 32]) + ",")
    return "static const uint8_t %s[%d] PROGMEM = {\n%s\n};\n" % (name, len(b), "\n".join(rows))


if __name__ == "__main__":
    out = sys.argv[1] if len(sys.argv) > 1 else "screens.h"
    with open(out, "w") as f:
        f.write("// Сгенерировано render/embedded.py — не редактировать вручную\n#pragma once\n#include <Arduino.h>\n\n")
        f.write(emit("SCREEN_SETUP", setup_screen()))
        f.write(emit("SCREEN_LOADING", loading_screen()))
        f.write(emit("SCREEN_WIFI_MENU", wifi_menu()))
        f.write(emit("SCREEN_NO_INTERNET", no_internet()))
        f.write(emit("SCREEN_TIMER", timer_screen()))
        f.write(emit("SCREEN_READER", reader_switch()))
        f.write(emit("SCREEN_TOUCH_CAL", touch_cal()))
        f.write(emit("SCREEN_VOICE_REC", voice_rec()))
        f.write(emit("SCREEN_VOICE_WAIT", voice_wait()))
        f.write(emit("SCREEN_VOICE_ERR", voice_err()))
        b = to_bits(min_label())
        f.write("static const uint8_t LABEL_MIN[%d] PROGMEM = {%s};\n" % (len(b), ",".join("0x%02x" % x for x in b)))
        f.write("static const int LABEL_MIN_W = 96, LABEL_MIN_H = 48;\n")
        for name, text in [("LABEL_OFFLINE", "нет сети"), ("LABEL_UPDATING", "обновляю…")]:
            b = to_bits(small_label(text))
            f.write("static const uint8_t %s[%d] PROGMEM = {%s};\n" % (name, len(b), ",".join("0x%02x" % x for x in b)))
        f.write("static const int LABEL_SMALL_W = 128, LABEL_SMALL_H = 28;\n")
        rects = timer_btn_rects()
        f.write("static const int TIMER_BTN_COUNT = %d;\n" % len(rects))
        f.write("static const int16_t TIMER_BTNS[][4] = {%s};\n" % ",".join("{%d,%d,%d,%d}" % r for r in rects))
        f.write("static const int32_t TIMER_BTN_SECS[] = {%s};\n" % ",".join(str(v) for _, v in TIMER_BTNS))
        f.write("static const int MENU_ROW_Y0 = %d, MENU_ROW_H = %d;\n" % (MENU_ROW_Y0, MENU_ROW_H))
    setup_screen().convert("1").save("/tmp/out/setup.png")
    wifi_menu().convert("1").save("/tmp/out/wifi_menu.png")
    timer_screen().convert("1").save("/tmp/out/timer.png")
    loading_screen().convert("1").save("/tmp/out/loading.png")
    voice_rec().convert("1").save("/tmp/out/voice_rec.png")
    voice_err().convert("1").save("/tmp/out/voice_err.png")
    print("wrote", out)
