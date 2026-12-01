# improved-waddle

Arduino firmware for controlling an Electrolux/AEG hob2hood (fan + light)
from an **M5Nano H2 (ESP32-H2)** with an M5 IR unit on the Grove port.
Control via USB serial CLI, or as a Matter device over Thread.

Raw IR codes: see the attached `hob2hood RAW IR Codes` document
(originally captured with a Broadlink RM4 mini, 38 kHz carrier).

## Hardware

- Board: M5Nano H2 — FQBN `m5stack:esp32:m5stack_nano_h2` (m5stack core 3.3.10)
- Grove port exposes GPIO1 (SCL) and GPIO2 (SDA); the IR unit signal is on
  **GPIO2** (verified with a phone camera). Switch at runtime with `pin 1`
  or rebuild with `-DIR_TX_PIN=1`.
- The 38 kHz carrier is **bit-banged manually** — IRremote's LEDC PWM does
  not modulate on ESP32-H2, the hood ignored those bursts.
- Serial: USB CDC, 115200 baud.

## Build & upload

```bash
# serial-only build (default partition)
arduino-cli compile --fqbn m5stack:esp32:m5stack_nano_h2 hood_ir
arduino-cli upload  -p /dev/cu.usbmodem1101 --fqbn m5stack:esp32:m5stack_nano_h2 hood_ir

# Matter/Thread build (needs the 3 MB Huge APP partition)
arduino-cli compile --fqbn m5stack:esp32:m5stack_nano_h2:PartitionScheme=huge_app \
  --build-property compiler.cpp.extra_flags=-DENABLE_MATTER=1 hood_ir
arduino-cli upload  -p /dev/cu.usbmodem1101 \
  --fqbn m5stack:esp32:m5stack_nano_h2:PartitionScheme=huge_app hood_ir
```

Note: after toggling the port's DTR/RTS lines the ESP32-H2 can drop into
download mode (`waiting for download`). If the board stops responding,
power-cycle it (unplug/replug USB) and re-upload.

## Serial CLI (115200 baud)

```
help                 list commands
off                  fan off
speed1..speed4       fan speed (aliases s1..s4)
lighton / lightoff   hood light (aliases lon / loff)
send <cmd> [n] [gap] repeat command n times, gap ms apart
raw t1 t2 t3 ...     raw mark/space timings in us (38 kHz)
pin <n>              switch IR output pin (Grove: 1=SCL, 2=SDA)
status               pin, carrier, command table, Matter state
```

Example: `send speed3 3 300` sends speed 3 three times, 300 ms apart.

## Matter / Thread

Compiled in with `-DENABLE_MATTER=1` (see build command above). Exposes:

- a **Fan** endpoint: speed 0 % = off, 1–25 % = speed1, 26–50 % = speed2,
  51–75 % = speed3, 76–100 % = speed4 (each change sends the matching IR code)
- an **On/Off Light** endpoint for the hood light

On first boot it prints the manual pairing code and QR URL; commission it
from your Matter hub over Thread. Serial CLI keeps working in parallel.
