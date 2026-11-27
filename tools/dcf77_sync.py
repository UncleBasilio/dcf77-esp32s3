#!/usr/bin/env python3
"""dcf77_sync.py — отправка времени на передатчик (ESP32-S3, DCF77/MSF).

Каждую минуту шлёт в порт:
    T<unix>\n — unix-время минуты, которая вот-вот начнётся;
    S         — ровно в начале этой минуты (синхробайт).

Запуск:
    python3 dcf77_sync.py COM5              # DCF77 (по умолчанию)
    python3 dcf77_sync.py COM5 msf          # британский MSF, 60 кГц
    python3 dcf77_sync.py                   # первый найденный порт, DCF77

Нужен pyserial: pip install pyserial
"""

import calendar
import sys
import time

import serial


def parse_args() -> tuple[str, bytes]:
    port = None
    fmt = b"D"  # DCF77 по умолчанию

    for arg in sys.argv[1:]:
        if arg.lower() in ("msf", "m"):
            fmt = b"M"
        elif arg.lower() in ("dcf77", "dcf", "d"):
            fmt = b"D"
        else:
            port = arg

    if port is None:
        from serial.tools import list_ports

        ports = list(list_ports.comports())
        if not ports:
            sys.exit("COM-порты не найдены — плата подключена к нативному USB?")
        port = ports[0].device
        print(f"Порт не задан, беру первый найденный: {port}")

    return port, fmt


VERSION = "1.1"  # 1.1: в кадр кладётся местное время (раньше уходило UTC)


def main() -> None:
    port, fmt = parse_args()
    ser = serial.Serial(port, 115200, timeout=0)
    ser.write(fmt)
    print(f"dcf77_sync.py v{VERSION} — местное время")
    print(f"Открыт {port}, формат {'MSF (60 кГц)' if fmt == b'M' else 'DCF77 (77,5 кГц)'}.")
    print("Синхронизация каждую минуту, Ctrl+C — выход.")

    while True:
        # ближайшая будущая минута (реальное время — для момента отправки S)
        real_next_min = (int(time.time()) // 60 + 1) * 60

        # а в кадр кладём МЕСТНОЕ время этой минуты, записанное «как UTC»:
        # прошивка раскладывает его gmtime() и станция покажет локальное
        lt = time.localtime(real_next_min)
        label = calendar.timegm((lt.tm_year, lt.tm_mon, lt.tm_mday,
                                 lt.tm_hour, lt.tm_min, 0, 0, 0, -1))

        # за полсекунды до неё — объявляем время
        time.sleep(max(0.0, real_next_min - 0.5 - time.time()))
        ser.write(f"T{label}\n".encode())

        # ровно в начале минуты — синхробайт
        time.sleep(max(0.0, real_next_min - time.time()))
        ser.write(b"S")
        ser.flush()
        print(time.strftime("%H:%M:%S"),
              "-> передано время минуты",
              time.strftime("%H:%M", time.localtime(real_next_min)))

        # отсыпаемся до середины минуты, чтобы не сработать дважды
        time.sleep(30)


if __name__ == "__main__":
    main()
