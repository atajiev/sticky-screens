# Sticky screens

Экраны и прошивка для reTerminal Sticky.

- `render/render.py` рисует экраны 800×480 (1 бит): главный, погода, курсы НБКР.
- `.github/workflows/render.yml` запускает рендер каждые 30 минут и кладёт результат в ветку `out`.
- Устройство скачивает файлы из `https://raw.githubusercontent.com/atajiev/sticky-screens/out/`.
- `firmware/sticky/sticky.ino` — прошивка (Arduino, плата XIAO_ESP32S3, PSRAM: OPI).
  Файл `screens.h` генерируется: `python render/embedded.py firmware/sticky/screens.h`.

В этом репозитории только публичные данные (погода, официальные курсы). Календарь, Trello и калории будут на отдельном закрытом сервере.

Формат `.bin`: 48 000 байт, строки по 100 байт, старший бит слева, 1 = чёрный.
