"""Close the dark-glass verification from the console, without the web panel.

The auto-off timer is the real product path: the owner's saved mask includes
RELOJ, so switching to that screen and leaving the board alone for the configured
1800 s is enough for `displaySetAwake(false)` to fire. The port is opened once
(open resets the board and would restart the idle timer) and read continuously
through the wait, so the host never suspends the CDC handle.

What it proves:

  * `pantalla apagada` reaches the console at the timeout,
  * `temp` answers with `loop=50ms` while the glass is dark and `loop=5ms` again
    after one tap,
  * the board is still alive at the end (no reset, no lost port).

Do NOT expect a CPU clock change: reclocking the chip with the USB Serial/JTAG
live dropped the board off USB, so the dark state only changes the loop delay.

    python tools\\dark_path_probe.py [COM5]
"""

import sys
import time

import serial

PORT = sys.argv[1] if len(sys.argv) > 1 else "COM5"
BAUD = 115200
WAIT_S = 1830  # the stored timeout (1800 s) plus a margin
LOG = "tools/dark_path.log"


def pump(port, seconds, log, echo=True):
    end = time.time() + seconds
    out = ""
    while time.time() < end:
        chunk = port.read(4096)
        if chunk:
            text = chunk.decode("utf-8", "replace")
            out += text
            log.write(text)
            log.flush()
            if echo:
                sys.stdout.write(text)
                sys.stdout.flush()
    return out


def cmd(port, line, log, wait=2.0):
    port.write((line + "\r\n").encode())
    port.flush()
    return pump(port, wait, log)


def main():
    port = serial.Serial(PORT, BAUD, timeout=0.2)
    with open(LOG, "w", encoding="utf-8") as log:
        pump(port, 6, log)  # banner after the open resets the board
        print(cmd(port, "screen 0", log))  # RELOJ is in the default mask
        print(cmd(port, "temp", log, 1.0))
        print("=== %d s de inactividad (timeout 1800 s) ===" % WAIT_S)
        pump(port, WAIT_S, log, echo=False)
        print("=== despues del timeout ===")
        print(cmd(port, "temp", log, 2.0))
        print(cmd(port, "press", log))
        print(cmd(port, "temp", log, 2.0))
    port.close()
    print("--- fin: revisar que haya 'pantalla apagada', loop=50ms y loop=5ms ---")


if __name__ == "__main__":
    main()
