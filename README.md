# Часы-передатчик DCF77 / MSF на ESP32-S3

Погодные станции и радио-часы в России не ловят дальний сигнал точного
времени, а европейское летнее время у нас отменили. Этот проект решает обе
проблемы: маленький передатчик рядом со станцией вещает ей «правильный»
сигнал с твоим локальным временем.

Насколько нам известно — это первая опубликованная реализация, умеющая
**оба** европейских стандарта сразу: DCF77 (77,5 кГц, Германия) и MSF
(60 кГц, Великобритания), с переключением командой по UART.

Время приходит с компьютера по USB раз в минуту — никаких WiFi, NTP
и интернета.

## Железо

- ESP32-S3 (проект собран под `esp32s3_devkitc/esp32s3/procpu`, Zephyr 4.5);
- антенна: катушка 50–100 витков диаметром ~10 см, через резистор
  100–220 Ом между GPIO10 и землёй. Проводок 20–30 см тоже работает,
  но катушка лучше: станция принимает магнитное поле на ферритовую антенну;
- кабель в **нативный USB** (USB Serial/JTAG) — сюда скрипт шлёт время;
  лог и прошивка остаются на обычном USB-UART порту.

## Сборка

```
west build -b esp32s3_devkitc/esp32s3/procpu
west flash
```

## Запуск

```
pip install pyserial
python3 tools/dcf77_sync.py COM5        # DCF77 (по умолчанию)
python3 tools/dcf77_sync.py COM5 msf    # MSF, 60 кГц
```

На станции включить поиск радиосигнала (RCC).

## ВАЖНО: не перегрузите приёмник

Вплотную к передатчику станция показывает максимальный уровень сигнала,
но время НЕ корректирует: АРУ приёмника зажата, и декодер не отличает
провал 100 мс от 200 мс. Отодвигайте антенну, пока не останется
1–2 деления уровня — вот на таком «слабом» сигнале она и синхронизируется.
Классическая ошибка всех, кто повторяет DIY-передатчики.

## Как это устроено

- Скрипт за полсекунды до минуты шлёт `T<метка>`, ровно в начале минуты —
  байт `S`. Прошивка по `S` перезапускает секундную сетку.
- Кадр кодирует СЛЕДУЮЩУЮ минуту — так устроены оба стандарта.
- В DCF77 жёстко выставлено «CET, переходов на летнее время не будет»,
  в MSF биты летнего времени в нулях — а время кладётся локальное как есть
  (скрипт шлёт локальное время, записанное «как будто UTC»).
  Станция показывает ровно его. Отменённый перевод часов больше не мешает.
- Провалы несущей: DCF77 — 100/200 мс (полное гашение вместо штатных 25% —
  приёмники переваривают), MSF — 100–400 мс по битам A/B, маркер 500 мс.

## Проверено прибором

Несущая 77,519 кГц и провал 100,40 мс (бит «0») — см. `docs/`.

## Авторство

Идея, антенна, осциллограф, погодная станция и полевые испытания —
**@ТВОЙ_НИК** (ни одной строчки кода, только ценные указания и конструктивная
критика). Весь код написан нейросетью **Кими (Kimi K3, Moonshot AI)**
в диалоге с вышеуказанным лентяем.

## Лицензия

MIT

---

# DCF77 / MSF radio clock transmitter on ESP32-S3

Weather stations and radio-controlled clocks far from the DCF77/MSF
transmitters can barely receive the time signal, and if your country has
abolished daylight saving time, the European time signal sets your clock
wrong anyway. This project solves both problems: a small local transmitter
feeds the station a "proper" signal carrying your local time.

To our knowledge, this is the first published implementation supporting
**both** European standards: DCF77 (77.5 kHz, Germany) and MSF (60 kHz, UK),
switchable via a UART command.

Time is delivered from a PC over USB once a minute — no WiFi, no NTP,
no internet.

## Hardware

- ESP32-S3 (built for `esp32s3_devkitc/esp32s3/procpu`, Zephyr 4.5);
- antenna: a coil of 50–100 turns, ~10 cm diameter, via a 100–220 Ω
  resistor between GPIO10 and GND. A plain 20–30 cm wire also works,
  but a coil couples much better into the station's ferrite antenna;
- USB cable to the **native USB** port (USB Serial/JTAG) — the script
  sends time here; logs and flashing stay on the regular USB-UART port.

## Build

```
west build -b esp32s3_devkitc/esp32s3/procpu
west flash
```

## Run

```
pip install pyserial
python3 tools/dcf77_sync.py COM5        # DCF77 (default)
python3 tools/dcf77_sync.py COM5 msf    # MSF, 60 kHz
```

Put the station into RCC search mode.

## IMPORTANT: don't overload the receiver

Right next to the transmitter the station shows maximum signal strength
but does NOT correct the time: the receiver's AGC is saturated and the
decoder can't tell a 100 ms dip from a 200 ms one. Move the antenna away
until only 1–2 signal bars remain — that's the "weak" signal the station
will actually sync to. The classic mistake in DIY time-signal transmitters.

## How it works

- Half a second before a minute starts, the script sends `T<label>`;
  exactly at the minute boundary it sends an `S` byte, which restarts
  the firmware's second grid.
- The frame encodes the FOLLOWING minute — that's how both standards work.
- DCF77 frames are hard-set to "CET, no DST ever", MSF has its DST bits
  cleared, while the time itself is your local time as-is (the script
  sends local time written "as if it were UTC"). The station displays
  exactly that. Abolished daylight saving is no longer a problem.
- Carrier dips: DCF77 — 100/200 ms (full keying instead of the official
  25% amplitude reduction — receivers tolerate it), MSF — 100–400 ms
  via A/B bits, 500 ms minute marker.

## Verified on the bench

Carrier at 77.519 kHz and a 100.40 ms dip (bit "0") — see `docs/`.

## Credits

Idea, antenna, oscilloscope, weather station and field testing —
**@ТВОЙ_НИК** (not a single line of code, just valuable guidance and
constructive criticism). All code written by **Kimi (Kimi K3, Moonshot AI)**
in conversation with said lazybones.

## License

MIT
