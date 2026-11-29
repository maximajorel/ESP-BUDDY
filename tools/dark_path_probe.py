"""Close the dark-glass verification from the console, in about a minute.

The auto-off timer is the real product path; `sleeptimer` is the console's way to
write the same stored number the panel writes, so the test does not need the web
panel nor the network. The port is opened once: opening it resets the board and
would restart the idle timer.

What it proves:

  * `pantalla apagada` reaches the console when the timer fires,
  * `temp` answers with `loop=50ms` while the glass is dark and `loop=5ms` again
    after one tap,
  * the board is still alive at the end (no reset, no lost port).

Do NOT expect a CPU clock change: reclocking the chip with the USB Serial/JTAG
live dropped the board off USB, so the dark state only changes the loop delay.
The 1800 s the owner has stored is restored at the end.

    python tools\\dark_path_probe.py [COM5]
"""

import re
import sys
import time

import serial

PORT = sys.argv[1] if len(sys.argv) > 1 else "COM5"
BAUD = 115200
SHORT_S = 15      # timer used for the test
WAIT_S = SHORT_S + 8
RESTORE_S = 1800  # the owner's stored value

failures = []


def check(what, ok, detail=""):
    print(("ok   " if ok else "FAIL ") + what + (("  " + detail) if detail else ""))
    if not ok:
        failures.append(what)


def pump(port, seconds, echo=True):
    end = time.time() + seconds
    out = ""
    while time.time() < end:
        chunk = port.read(4096)
        if chunk:
            text = chunk.decode("utf-8", "replace")
            out += text
            if echo:
                sys.stdout.write(text)
                sys.stdout.flush()
    return out


def cmd(port, line, wait=2.0):
    port.write((line + "\r\n").encode())
    port.flush()
    return pump(port, wait)


def loop_step(text):
    m = re.search(r"loop=(\d+)ms", text)
    return m.group(1) if m else None


def main():
    port = serial.Serial(PORT, BAUD, timeout=0.2)
    pump(port, 6)
    print(cmd(port, "screen 0"))          # RELOJ is in the stored mask
    check("glass lit -> loop=5ms", loop_step(cmd(port, "temp")) == "5")
    print(cmd(port, "sleeptimer %d" % SHORT_S))
    print("=== esperando %d s a que se apague ===" % WAIT_S)
    dark = pump(port, WAIT_S)
    check("the console announces 'pantalla apagada'", "pantalla apagada" in dark)
    check("glass dark -> loop=50ms", loop_step(cmd(port, "temp")) == "50")
    print(cmd(port, "press"))
    check("a tap wakes it back to loop=5ms", loop_step(cmd(port, "temp")) == "5")
    print(cmd(port, "sleeptimer %d" % RESTORE_S))
    port.close()
    print("\n%s (%d fallas)" % ("PASSED" if not failures else "FAILED",
                                len(failures)))
    return 0 if not failures else 1


if __name__ == "__main__":
    sys.exit(main())
