#!/usr/bin/env python3
"""Set the Comms Board's RTC from this PC's clock, over the debug UART.

    python tools/settime.py COM6            (Windows)
    python3 tools/settime.py /dev/ttyACM0   (Linux)

Sends "time <unix seconds>" at the start of a second, so the RTC lands within a few
milliseconds of the PC's clock, then prints the board's reply. The RTC keeps UTC.
Needs pyserial (pip install pyserial).
"""
import sys
import time

import serial


def main():
    if len(sys.argv) != 2:
        print(__doc__.strip())
        return 2
    with serial.Serial(sys.argv[1], 115200, timeout=0.2) as port:
        port.reset_input_buffer()
        port.write(b"\r")                     # end any half-typed line on the board
        time.sleep(1.0 - time.time() % 1.0)   # wait for the next whole second
        now = int(round(time.time()))
        port.write(f"time {now}\r".encode())
        deadline = time.time() + 2.0
        reply = b""
        while time.time() < deadline and b"time set" not in reply:
            reply += port.read(256)
        text = reply.decode("ascii", "replace")
        for line in text.splitlines():
            if line.startswith(("time", "unknown")):
                print(line.strip())
        if "time set" not in text:
            print("no 'time set' reply: is the firmware running and the port right?")
            return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
