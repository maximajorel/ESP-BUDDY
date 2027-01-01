"""A/B of modem sleep from the console only: does the station survive?

The earlier test was confounded (the PC changed subnet). This one needs no LAN:
with `wifips on`, the bridge long-poll is the round trip that proves the radio
still receives and the link stays associated. Checks `ps=`, `sta=ok` and that the
bridge cursor or sleep hint advances between two samples a minute apart.
"""
import sys
import time

import serial

PORT = sys.argv[1] if len(sys.argv) > 1 else "COM5"
p = serial.Serial(PORT, 115200, timeout=0.2)


def pump(seconds):
    end = time.time() + seconds
    out = ""
    while time.time() < end:
        chunk = p.read(4096)
        if chunk:
            out += chunk.decode("utf-8", "replace")
    return out


def cmd(line, wait=2.0):
    p.write((line + "\r\n").encode())
    p.flush()
    return pump(wait)


pump(6)
print("=== antes (ps=off) ===")
print(cmd("temp"))
print(cmd("buddysleep"))
print(cmd("wifips on"))
time.sleep(60)
print("=== con ps=on, 60 s despues ===")
print(cmd("temp"))
print(cmd("buddysleep"))
time.sleep(45)
print("=== con ps=on, 105 s despues ===")
print(cmd("temp"))
print(cmd("buddysleep"))
print(cmd("wifips off"))
print("=== restaurado ===")
print(cmd("temp"))
p.close()
print("--- fin ---")
