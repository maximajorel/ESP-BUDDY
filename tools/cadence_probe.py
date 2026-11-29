"""Measure the face cadence across the sleep ladder, console only.

The face is cost-bound against its 50 ms target, so the ladder is visible only
when the bridge clock and the IMU clock agree that nobody is around: link up, no
music, no shake. This opens the port once and waits for each stage to actually
report itself instead of assuming when the thresholds fire — a bump on the cable
restarts the local idle clock and an absolute schedule then measures the wrong
stage.

Expected on this board: ~9-11 fps awake (78 ms per frame), ~10 fps light (100 ms
gap, and a cheaper shut-eye pose), and 5-7 fps deep: the 250 ms gap is a floor,
but the bridge's `sleep_hint` changes every second and refreshes the snapshot, so
the deep face still redraws on that news. Measured 2026-11-29: 9.3 / 9.5 / 6.3. A `dance on=1` line
means music is playing and the face will never doze, so the ladder cannot be
observed.

    python tools\\cadence_probe.py [COM5]
"""

import re
import sys
import time

import serial

PORT = sys.argv[1] if len(sys.argv) > 1 else "COM5"
BAUD = 115200
STAGE_TIMEOUT_S = 360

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


FRAME_RE = re.compile(r"frame draw=[0-9.]+ms max=[0-9.]+ms push=[0-9.]+ms "
                      r"max=[0-9.]+ms n=(\d+)/(\d+)")
STAGE_RE = re.compile(r"sleep stage=(\w+) idle=(\d+)ms")


def sample(port, window=25):
    cmd(port, "buddydraw", 2.0)  # resets the counters
    t0 = time.time()
    time.sleep(window)
    out = cmd(port, "buddydraw", 2.0)
    elapsed = time.time() - t0
    m = FRAME_RE.search(out)
    fps = int(m.group(1)) / elapsed if m else 0.0
    dancing = "dance on=1" in out
    print(out.strip())
    return fps, dancing


def stage(port):
    out = cmd(port, "buddysleep", 1.0)
    m = STAGE_RE.search(out)
    return (m.group(1), int(m.group(2))) if m else ("?", 0)


def wait_for(port, wanted, deadline_s):
    """Poll buddysleep until the stage is at least `wanted`."""
    order = ["awake", "light", "deep"]
    end = time.time() + deadline_s
    while time.time() < end:
        name, idle = stage(port)
        if name in order and order.index(name) >= order.index(wanted):
            return name, idle
        time.sleep(10)
    return "timeout", 0


def main():
    port = serial.Serial(PORT, BAUD, timeout=0.2)
    pump(port, 6)

    awake, dancing = sample(port)
    check("music is not playing (the face can doze)", not dancing)
    if dancing:
        print("abortado: con musica la cara nunca dobla")
        port.close()
        return 1
    print("   despierta: %.1f fps" % awake)

    name, idle = wait_for(port, "light", STAGE_TIMEOUT_S)
    check("the ladder reaches the light stage", name == "light", "%s %dms" % (name, idle))
    if name == "light":
        light, _ = sample(port)
        print("   light: %.1f fps" % light)
        check("light draws at the 100 ms cadence", 8.5 <= light <= 11.5,
              "%.1f fps" % light)

    name, idle = wait_for(port, "deep", STAGE_TIMEOUT_S)
    check("the ladder reaches the deep stage", name == "deep", "%s %dms" % (name, idle))
    if name == "deep":
        deep, _ = sample(port)
        print("   deep: %.1f fps" % deep)
        # The gap is 250 ms, so 4 fps is the floor; the bridge's per-second hint
        # refresh adds draws on top. What matters is that it is clearly the
        # slowest stage and nowhere near the awake rate.
        check("deep draws at the slowest cadence", 4.5 <= deep <= 7.0,
              "%.1f fps" % deep)

    port.close()
    print("\n%s (%d fallas)" % ("PASSED" if not failures else "FAILED",
                                len(failures)))
    return 0 if not failures else 1


if __name__ == "__main__":
    sys.exit(main())
