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
    d.text((W / 2, 240), "Если надпись висит дольше минуты —", font=font("m", 22), fill=0, anchor="ma")
    d.text((W / 2, 272), "проверьте интернет. Sticky повторит сам.", font=font("m", 22), fill=0, anchor="ma")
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
    d.text((W / 2, 252), "Sticky пробует снова каждую минуту.", font=font("m", 22), fill=0, anchor="ma")
    d.text((W / 2, 310), "Держать ▼ 2 секунды — меню сетей Wi-Fi", font=font("s", 22), fill=0, anchor="ma")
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
        f.write("static const int MENU_ROW_Y0 = %d, MENU_ROW_H = %d;\n" % (MENU_ROW_Y0, MENU_ROW_H))
    setup_screen().convert("1").save("/tmp/out/setup.png")
    wifi_menu().convert("1").save("/tmp/out/wifi_menu.png")
    print("wrote", out)
