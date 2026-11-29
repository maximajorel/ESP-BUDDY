"""One command that checks the power work on the board and says PASS or FAIL.

It does not measure heat: the SoC's sensor hangs the board with the radio up, so
temperature is read from outside. What it does is pin the numbers the changes are
supposed to leave behind, so "verified" stops depending on someone rereading a
console dump:

  * `temp` answers with `loop=5ms` while the glass is lit and `ps=off` (the
    shipped modem-sleep default),
  * `imu` at rest still reads ~1 g (the register split: scale high, ODR low),
  * `buddydraw` reports a frame cost and a frame rate (the face is alive),
  * `wifips on|off` flips the modem sleep and `temp` follows.

The dark-glass half needs 30 minutes of inactivity and lives in
`tools/dark_path_probe.py`.

    python tools\\verify_power.py [COM5]
"""

import re
import sys
import time

import serial

PORT = sys.argv[1] if len(sys.argv) > 1 else "COM5"
BAUD = 115200

failures = []


def check(what, ok, detail=""):
    print(("ok   " if ok else "FAIL ") + what + (("  " + detail) if detail else ""))
    if not ok:
        failures.append(what)


def pump(port, seconds):
    end = time.time() + seconds
    out = ""
    while time.time() < end:
        chunk = port.read(4096)
        if chunk:
            out += chunk.decode("utf-8", "replace")
    return out


def cmd(port, line, wait=2.0):
    port.write((line + "\r\n").encode())
    port.flush()
    return pump(port, wait)


def main():
    port = serial.Serial(PORT, BAUD, timeout=0.2)
    pump(port, 6)  # banner: opening the port resets the board

    temp = cmd(port, "temp")
    print("--- temp ---\n" + temp.strip())
    check("temp reports the loop step", "loop=" in temp)
    loop = re.search(r"loop=(\d+)ms", temp)
    check("glass lit -> loop=5ms", bool(loop) and loop.group(1) == "5",
          loop.group(0) if loop else "sin campo")
    check("modem sleep off by default", "ps=off" in temp)

    imu = cmd(port, "imu")
    print("--- imu ---\n" + imu.strip())
    accel = re.search(r"accel x=([-+0-9.]+)g y=([-+0-9.]+)g z=([-+0-9.]+)g", imu)
    if accel:
        mag = sum(float(v) ** 2 for v in accel.groups()) ** 0.5
        check("accelerometer at rest reads ~1 g", 0.85 <= mag <= 1.15, "|a|=%.2fg" % mag)
    else:
        check("imu answers with an accelerometer vector", False)

    cmd(port, "buddydraw", 2.0)  # resets the frame counters
    t0 = time.time()
    time.sleep(25)
    draw = cmd(port, "buddydraw", 2.0)
    elapsed = time.time() - t0
    print("--- buddydraw ---\n" + draw.strip())
    frame = re.search(r"frame draw=([0-9.]+)ms max=[0-9.]+ms push=([0-9.]+)ms "
                      r"max=[0-9.]+ms n=(\d+)/(\d+)", draw)
    if frame:
        cost = float(frame.group(1)) + float(frame.group(2))
        frames = int(frame.group(3))
        fps = frames / elapsed
        check("the face draws frames", frames > 0, "%d cuadros" % frames)
        check("the face is not frozen", fps >= 5.0, "%.1f fps" % fps)
        check("a frame still costs less than 120 ms", cost < 120.0,
              "%.1f ms" % cost)
    else:
        check("buddydraw answers with frame counters", False)

    on = cmd(port, "wifips on")
    check("wifips on flips the field", "ps=on" in cmd(port, "temp"), on.strip())
    cmd(port, "wifips off")
    check("wifips off restores it", "ps=off" in cmd(port, "temp"))

    port.close()
    print("\n%s (%d fallas)" % ("PASSED" if not failures else "FAILED",
                                len(failures)))
    return 0 if not failures else 1


if __name__ == "__main__":
    sys.exit(main())
