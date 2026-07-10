import sys
import time
import serial

PORT = "COM6"
BAUD = 115200
OUT = r"C:\Users\picha\Projects\zb-web4switch\monitor_log.txt"

try:
    ser = serial.Serial(PORT, BAUD, timeout=0.2)
except Exception as e:
    with open(OUT, "w", encoding="utf-8") as f:
        f.write(f"OPEN_FAIL: {e}\n")
    sys.exit(1)

# Toggle DTR/RTS to reset board
ser.dtr = False
ser.rts = True
time.sleep(0.1)
ser.rts = False
time.sleep(0.3)

lines = []
end = time.time() + 20
while time.time() < end:
  data = ser.read(4096)
  if data:
    text = data.decode("utf-8", errors="replace")
    lines.append(text)
    sys.stdout.write(text)
    sys.stdout.flush()

ser.close()
with open(OUT, "w", encoding="utf-8") as f:
    f.write("".join(lines))
print(f"\n--- saved {len(''.join(lines))} bytes to {OUT} ---")
