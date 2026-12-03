# CommsBoard

Firmware for the Husky Robotics Communication Board: it records every CAN packet on the
rover bus to a microSD card as timestamped JSON Lines. It runs on an STM32G474RET6 and is
being built first on a Nucleo-G474RE dev board.

The design is described in *Comms Board Firmware Architecture v2*. This repository
implements chapters 0 to 5 of that document.

## Status

| Chapter | What | State |
|---|---|---|
| 0 | CubeMX project, main loop, debug UART, layout | Written |
| 1 | Microsecond clock and RTC | Written |
| 2 | CAN driver in loopback | Written |
| 3 | Binary record, RX ring, log ring | Written, tested on a PC |
| 4 | SD driver and FatFs at full SPI speed | Written, tested on a PC against a simulated card |
| 5 | JSON formatter, logger state machine, `logread.py` | Written, tested on a PC |
| 6 | Card detect, power-fail, recovery, LED codes | Card detect, power-fail shutdown, setting the RTC from the debug console: written, tested on a PC and on the Nucleo. Hung-card recovery (power-cycling the card) and LED blink codes: not started |
| 7 | CAN26 universal packets | Not started |
| 8 | USB log transfer | Not started |

**Tested on the Nucleo:** clocks, the RTC on the 32.768 kHz crystal, the watchdog, the
debug UART and console (setting the RTC, which survives a reset), CAN reception in
internal loopback (frames injected over SWD), and the no-card path. Power-fail and card
detect were tested in a build with both turned on, driving the pins over SWD instead of
wiring: PA1 as an output for the comparator (a real COMP1 interrupt starts the shutdown;
1 s of good power resumes), and PB0's pull resistor for the card switch (card out and in,
and a glitch shorter than the 200 ms debounce is ignored). **Not yet:** an SD card on
real hardware (so the flush-and-close and hold-up time were measured only with no file
open), a real divider on PA1, and CAN on a real bus.

## Debug console

Type commands into the ST-LINK virtual COM port (115200 8N1):

| Command | Does |
|---|---|
| `time` | Show the RTC time (UTC) |
| `time 2026-12-02 18:30:00` | Set the RTC (UTC). Also `time <unix seconds>`. Logged as a `tset` line. |
| `pf` | Act as if the power-fail comparator tripped: flush, close, resume shortly after |
| `help` | List the commands |

`python tools/settime.py COM6` sets the RTC from the PC's clock.

## Card and power

- **No card / card pulled:** the logger goes to `NO_CARD` (fault LED blinking) and waits.
  On the real board the socket's card-detect switch decides. On the Nucleo, which has no
  switch wired, a card that does not answer at all counts as no card. When a card comes
  back, logging carries on in a new part that starts with `recover`, `card_out`, `card_in`.
- **Power-fail:** COMP1 watches the input rail. When it drops below the trip point, the
  logger writes what it has staged plus a `powerfail` line, closes the file and leaves the
  card alone (`SHUTDOWN`, all LEDs off). The status UART prints how long that took: the
  hold-up time the capacitors must give. If power comes back for 1 s, logging resumes in
  a new part.

## How it works

```
CAN bus -> FDCAN2 interrupt -> RX ring -> can_task -> log ring -> logger -> microSD
           (timestamps)        512 rec               3072 rec    (JSON lines)
```

There is no RTOS. `main()` runs one loop forever, and each pass runs three jobs in turn:

- **`can_task_poll`** moves records from the RX ring into the log ring and sends queued
  frames. It never waits: if the log ring is full, records are dropped and counted.
- **`logger_poll`** is the only code that touches the card. It turns records into JSON
  lines, packs whole lines into 512-byte blocks, and writes them. It has two staging
  buffers: while one is being written, records that arrive are formatted into the other.
- **`status_poll`** blinks the heartbeat LED, prints a stats line every 5 s on the debug
  UART, and feeds the watchdog only while the loop is still making progress.

The **interrupt** timestamps each frame, copies it into a ring buffer as a 16-byte
record, and returns. It never waits.

A card write can take a long time. Whenever the SD driver has to wait on the card, it
calls `app_yield()`, which runs the CAN and status jobs. So a slow write does not stall
CAN handling, even without an RTOS.

The architecture document is written around FreeRTOS and names a main loop as its
fallback. This firmware uses the fallback.

Log files are `/LOG/B<boot ID>_<part>.jsonl`. Each file is preallocated when it is
opened, so writing data never changes the FAT, and a power cut can only damage the block
being written.

## Layout

| Folder | Contents |
|---|---|
| `App/board` | `board.h`: the pin map and interrupt priorities; LEDs |
| `App/drivers` | `can_drv`, `sd_spi`, `timebase`, `dbg_uart` |
| `App/services` | `ringbuf`, `logrec`, `jsonl`, `fmt`, `timekeeping`, `storage` (no hardware in the first five) |
| `App/app` | `can_task`, `logger`, `status`, `console`, and the main loop in `app_main` |
| `App/config` | `config.h`: every tunable number |
| `Core`, `Drivers`, `Middlewares`, `FATFS` | Generated by STM32CubeMX from `CommunicationBoard.ioc` |
| `tests` | PC tests |
| `tools` | `logread.py`, `settime.py`, `gen_version.sh` |
| `docs` | [Log file format](docs/log-format.md), [pin map](docs/pin-map.md) |

In CubeMX-generated files, our code lives only inside `USER CODE BEGIN/END` blocks, as
one-line calls into `App/`. Regenerating from the `.ioc` keeps it.

## Build and flash

Open the project in STM32CubeIDE, build the **Debug** configuration, and run it on the
Nucleo. Debug output is on the ST-LINK virtual COM port at 115200 baud.

The build is for the Nucleo unless the compiler is given `-DBOARD_COMMS_V1`. On the
Nucleo, CAN runs in **internal loopback** (no transceiver needed), and the log header
says `"loopback":true`. In loopback every frame the board sends also comes back as a
received frame.

## Tests

```
make -C tests
```

This runs on a PC (gcc or clang, plus Python 3):

- **`test_services`**: unit tests for the ring buffer, record packing, JSON formatter and
  time maths.
- **`test_logger`**: the real logger, storage, SD driver and FatFs code against a
  simulated SD card, through eight boots (normal, boot ID, file rollover, card fault,
  no card, card pulled, power fail, card full).
- **`test_logger_cd`**: the same, built with a card-detect switch: the card is pulled
  and put back.
- **`check_logs.py`**: parses every line the tests wrote with Python's `json` module and
  with `logread.py`.

## Reading a log

```
python3 tools/logread.py B00042_01.jsonl
python3 tools/logread.py B00042_01.jsonl --csv frames.csv
```

It prints a summary (boot, line counts by kind, frame rate, frames dropped) and says
where the valid data ends. The rest of a preallocated file is unused space.

The full format (blocks, header, every kind of line, and how to find where the valid
data ends) is in [docs/log-format.md](docs/log-format.md).
