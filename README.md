# improved-waddle

Arduino firmware for controlling an Electrolux/AEG hob2hood (fan + light)
from an **M5Nano H2 (ESP32-H2)**, using its onboard IR LED and/or an M5 IR
unit on the Grove port. Control via USB serial CLI, or as a Matter device
over Thread.

Raw IR codes: see the `hob2hood RAW IR Codes` GitHub repo: https://github.com/JameZUK/hob2hood-RAW-IR-Codes.
(originally captured with a Broadlink RM4 mini, 38 kHz carrier).

## Hardware

- Board: M5Nano H2 — FQBN `m5stack:esp32:m5stack_nano_h2` (m5stack core 3.3.10)
- IR emitters (check either with `ir_led_test` and a phone camera):
  - **GPIO3**: onboard IR LED
  - **GPIO2**: M5 IR unit on the Grove port (SDA, white wire; GPIO1 is SCL)

  By default every code is sent on **both** at once, in phase. Pick one at
  runtime with `pin 3` / `pin 2` (back with `pin both`), or build with
  `-DIR_TX_PIN=<n>` to drive a single pin from boot.
- The 38 kHz carrier is **bit-banged manually** — IRremote's LEDC PWM does
  not modulate on ESP32-H2, the hood ignored those bursts. Both pins are
  toggled through the GPIO set/clear registers in a single write.
- Serial: USB CDC, 115200 baud.

## Build & upload

`arduino-cli.yaml` adds the M5Stack board manager URL; install the core once:

```bash
arduino-cli --config-file arduino-cli.yaml core update-index
arduino-cli --config-file arduino-cli.yaml core install m5stack:esp32@3.3.10
```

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
pin <n|both>         IR output: 3=onboard LED, 2=Grove IR unit, both (default)
decommission         wipe Matter pairing + Thread credentials, reboot (Matter build)
status               IR pins, carrier, command table, Matter/Thread state
```

Example: `send speed3 3 300` sends speed 3 three times, 300 ms apart.

## Matter / Thread

Compiled in with `-DENABLE_MATTER=1` (see build command above). Exposes:

- a **Fan** endpoint: speed 0 % = off, 1–25 % = speed1, 26–50 % = speed2,
  51–75 % = speed3, 76–100 % = speed4 (each change sends the matching IR code)
- an **On/Off Light** endpoint for the hood light

On first boot it prints the manual pairing code and QR URL; commission it
from your Matter hub over Thread. Serial CLI keeps working in parallel.

The prebuilt ESP32-H2 Matter libraries only log errors, so the sketch prints
the commissioning milestones itself (`[<ms> ms] Matter: ...` — BLE
connection, PASE session, Thread role, DNS-SD ready, fail-safe expiry,
commissioning complete). The timestamps line up with the `E (<ms>) chip[...]`
error lines.

### Home Assistant: allow test certificates (required)

The firmware uses the Matter SDK's built-in **test** attestation certificate
(vendor ID `0xFFF1`, product ID `0x8000`). Apple Home accepts it after an
*Uncertified Accessory* prompt (*Add Anyway*). Home Assistant's Matter Server
(matter.js, app 9.0 and later) does **not** trust test certificates by
default, so both sharing from Apple Home and adding through the Home
Assistant app fail until you allow them:

1. *Settings → Apps* (formerly Add-ons) *→ Matter Server → Configuration*
2. Turn on **`enable_test_net_dcl`** (default off). It adds trust for
   certificates in the CSA test registry; existing devices are unaffected.
   While debugging, also set `log_level` to `debug`.
3. Save and **restart** the Matter Server, then pair again.

This can't be avoided in firmware: a controller in its default mode only
accepts devices whose certificate chain ends at a production root registered
with the CSA and that carry a CSA-signed certification declaration, which
only certified products have.

### Pairing with Home Assistant

1. **Apple Home first, then share (most reliable on an iPhone)**: add the
   device in the Home app, then *Accessory settings → Turn On Pairing Mode*
   to get a setup code. In the Home Assistant app go to *Settings →
   Connectivity → Matter → Add device → "Yes. It's already in use."*, choose
   Apple Home and enter that code. The device stays in Apple Home as well.
   Codes expire, so generate a fresh one for each attempt.
2. **Home Assistant app on iOS, fresh device**: *Settings → Connectivity →
   Matter → Add device → "No. It's new."*. The app commissions through
   Apple's MatterSupport framework, which Apple has acknowledged as
   unreliable for Thread devices
   ([Apple Developer Forums](https://developer.apple.com/forums/thread/793998)).
   If it fails: update iOS and the app, run *Settings → Companion App →
   Troubleshooting → Sync Thread credentials*, and before every attempt run
   `decommission` on the device and remove any leftover entry under iOS
   *Settings → General → Matter Accessories*.
3. **Android phone** with the Home Assistant app: commissions straight into
   Home Assistant.

All of these need the Home Assistant host to reach the Thread network over
IPv6 (it must accept the border routers' route advertisements; Home
Assistant OS does by default). If pairing still fails, the Matter Server log
(*Apps → Matter Server → Log*) says why: attestation / PAA / DAC errors mean
test certificates are still not trusted; PASE timeouts or "network
unreachable" point to IPv6 routing.

### Reading the device log

A failed attempt typically looks like this in the log: BLE pairing and the
Thread join succeed, the controller opens a CASE session over Thread
(`GetClock_RealTimeMS() ... Falling back`), then nothing until
`Failsafe timer expired` / `Commissioning failed (attempt 1): 32`, and the
device rolls back. That means the controller never sent the final
*CommissioningComplete*. The following errors are harmless and also appear
in successful pairings:

- `Failed to remove advertised services: 3` / `Failed to finalize service update: 3`
  — the device isn't on Thread yet when BLE pairing starts
- `Operational advertising failed: 3` — SRP/DNS-SD not ready right after the
  Thread join; it is published shortly after
- `Fail to retrieve data ... err = 586 / 5c3` — controller probing optional
  attributes or Apple's vendor cluster (`0x1349_FC00`)
- `Commissioning window is currently not open` — controller revoking a
  window that is already closed
- `Failed to advertise commissionable node: 3` at boot — same as above, the
  device isn't on Thread yet (it advertises over BLE instead)
