/*
 * hood_ir — Electrolux/AEG hob2hood IR bridge for M5Nano H2 (ESP32-H2)
 *
 * Sends the raw IR codes (see README.md) through the M5Nano H2's onboard IR
 * LED (GPIO3) and an M5 IR unit on the Grove port (GPIO2). Controlled either
 * over USB serial or, when compiled with ENABLE_MATTER=1, as a Matter device
 * over Thread.
 *
 * Serial CLI (115200 baud, line based):
 *   help                 list commands
 *   off                  fan off
 *   speed1..speed4       fan speed (aliases: s1..s4)
 *   lighton / lightoff   hood light (aliases: lon / loff)
 *   send <cmd> [n] [gap] send command n times with gap ms between repeats
 *   raw t1 t2 t3 ...     send raw mark/space timings in microseconds (38 kHz)
 *   pin <n|both>         IR output: 3=onboard LED, 2=Grove IR unit, both (default)
 *   decommission         wipe Matter pairing and restart (Matter builds only)
 *   status               show IR pins, command table and Matter state
 *
 * Build (serial-only, default partition):
 *   arduino-cli compile --fqbn m5stack:esp32:m5stack_nano_h2 hood_ir
 * Build with Matter/Thread (needs the Huge APP partition):
 *   arduino-cli compile --fqbn m5stack:esp32:m5stack_nano_h2:PartitionScheme=huge_app \
 *     --build-property compiler.cpp.extra_flags=-DENABLE_MATTER=1 hood_ir
 */

#include <Arduino.h>
#include "soc/gpio_reg.h"
#include "soc/soc.h"

#ifndef ENABLE_MATTER
#define ENABLE_MATTER 0
#endif

#if ENABLE_MATTER
#include <Matter.h>
#endif

// ---------------------------------------------------------------------------
// Configuration
// ---------------------------------------------------------------------------

// IR emitters on the M5Nano H2:
//   GPIO3 - onboard IR LED
//   GPIO2 - M5 IR unit on the Grove port (SDA, white wire; GPIO1 is SCL)
// By default the carrier is driven on both at once, so whichever emitter
// faces the hood gets through. Switch at runtime with "pin <n>" / "pin both",
// or build with -DIR_TX_PIN=<n> to drive a single pin from boot.
#ifndef IR_PIN_ONBOARD
#define IR_PIN_ONBOARD 3
#endif
#ifndef IR_PIN_GROVE
#define IR_PIN_GROVE 2
#endif

#define IR_PIN_MASK(pin) (1UL << (pin))
#define IR_PINS_BOTH (IR_PIN_MASK(IR_PIN_ONBOARD) | IR_PIN_MASK(IR_PIN_GROVE))
#ifdef IR_TX_PIN
#define IR_DEFAULT_PINS IR_PIN_MASK(IR_TX_PIN)
#else
#define IR_DEFAULT_PINS IR_PINS_BOTH
#endif

#define IR_KHZ 38             // carrier frequency used by the Broadlink captures
#define IR_HALF_PERIOD_US 13  // 38 kHz carrier: 13 us high / 13 us low
#define SERIAL_BAUD 115200

// ---------------------------------------------------------------------------
// Raw IR codes (first captured variant of each command, timings in µs)
// Source: README.md (hob2hood raw codes, originally via Broadlink RM4 mini)
// ---------------------------------------------------------------------------

struct IrCommand {
  const char *name;
  uint32_t code;          // Broadlink-style command id from the capture
  uint16_t len;
  const uint16_t *timings;
};

static const uint16_t RAW_OFF[]      = {720,1468,722,1470,2114,1472,722,1470,1416,2218,724,1470,724,720,698};
static const uint16_t RAW_SPEED1[]   = {1416,1494,722,1570,1974,1510,722,1468,726,718,724,1468,724,2216,696};
static const uint16_t RAW_SPEED2[]   = {1440,1472,724,2936,752,2190,3530,2224,2114};
static const uint16_t RAW_SPEED3[]   = {696,2240,2784,2968,2116,750,724,2216,2114};
static const uint16_t RAW_SPEED4[]   = {1416,2244,1418,722,1418,2216,1418,1470,724,2216,722,722,1392};
static const uint16_t RAW_LIGHTON[]  = {718,1472,720,726,1388,752,718,1472,694,750,1390,2994,720,724,720,726,1386};
static const uint16_t RAW_LIGHTOFF[] = {684,1488,658,778,684,758,686,2278,660,788,628,1532,688,1504,686,786,658};

static const IrCommand COMMANDS[] = {
  {"off",      0x055303A3, sizeof(RAW_OFF) / sizeof(uint16_t),      RAW_OFF},
  {"speed1",   0xE3C01BE2, sizeof(RAW_SPEED1) / sizeof(uint16_t),   RAW_SPEED1},
  {"speed2",   0xD051C301, sizeof(RAW_SPEED2) / sizeof(uint16_t),   RAW_SPEED2},
  {"speed3",   0xC22FFFD7, sizeof(RAW_SPEED3) / sizeof(uint16_t),   RAW_SPEED3},
  {"speed4",   0xB9121B29, sizeof(RAW_SPEED4) / sizeof(uint16_t),   RAW_SPEED4},
  {"lighton",  0xE208293C, sizeof(RAW_LIGHTON) / sizeof(uint16_t),  RAW_LIGHTON},
  {"lightoff", 0x24ACF947, sizeof(RAW_LIGHTOFF) / sizeof(uint16_t), RAW_LIGHTOFF},
};
static const size_t NUM_COMMANDS = sizeof(COMMANDS) / sizeof(COMMANDS[0]);

// ---------------------------------------------------------------------------
// IR output
// ---------------------------------------------------------------------------

static uint32_t irPins = 0;  // bit mask of the GPIOs carrying the IR signal

// Make the GPIOs in `pins` the IR outputs (idle LOW). Pins dropped from the
// previous set are driven LOW so their emitter stays dark.
static void irInit(uint32_t pins) {
  if (irPins) {
    REG_WRITE(GPIO_OUT_W1TC_REG, irPins);
  }
  irPins = pins;
  for (uint8_t pin = 0; pin < SOC_GPIO_PIN_COUNT; pin++) {
    if (irPins & IR_PIN_MASK(pin)) {
      pinMode(pin, OUTPUT);
      digitalWrite(pin, LOW);
    }
  }
}

static void printIrPins() {
  Serial.print("IR pins:");
  for (uint8_t pin = 0; pin < SOC_GPIO_PIN_COUNT; pin++) {
    if (irPins & IR_PIN_MASK(pin)) {
      Serial.printf(" GPIO%u%s", pin,
                    pin == IR_PIN_ONBOARD ? " (onboard)" : pin == IR_PIN_GROVE ? " (Grove)" : "");
    }
  }
  Serial.printf(", carrier %d kHz\r\n", IR_KHZ);
}

// Bit-banged carrier: IRremote's LEDC PWM does not modulate on ESP32-H2,
// so generate the 38 kHz carrier manually. All IR pins are switched in one
// write to the GPIO set/clear registers, so both emitters stay in phase.
// Durations are measured as `micros() - start`; unsigned subtraction stays
// correct when the 32-bit micros() counter wraps (every ~71.6 minutes).
static void sendTimings(const uint16_t *timings, uint16_t len, uint16_t repeats = 0, uint16_t gapMs = 100) {
  const uint32_t pins = irPins;
  for (uint16_t r = 0; r <= repeats; r++) {
    for (uint16_t i = 0; i < len; i++) {
      const uint32_t duration = timings[i];
      const uint32_t start = micros();
      if (i % 2 == 0) {
        // mark: modulate at ~38 kHz
        while ((uint32_t)(micros() - start) < duration) {
          REG_WRITE(GPIO_OUT_W1TS_REG, pins);
          delayMicroseconds(IR_HALF_PERIOD_US);
          REG_WRITE(GPIO_OUT_W1TC_REG, pins);
          delayMicroseconds(IR_HALF_PERIOD_US);
        }
      } else {
        // space: carrier off
        REG_WRITE(GPIO_OUT_W1TC_REG, pins);
        while ((uint32_t)(micros() - start) < duration) { }
      }
    }
    REG_WRITE(GPIO_OUT_W1TC_REG, pins);
    if (r < repeats) {
      delay(gapMs);
    }
  }
}

static bool sendCommand(const char *name, uint16_t repeats = 0, uint16_t gapMs = 100) {
  for (size_t i = 0; i < NUM_COMMANDS; i++) {
    if (strcmp(name, COMMANDS[i].name) == 0) {
      sendTimings(COMMANDS[i].timings, COMMANDS[i].len, repeats, gapMs);
      Serial.printf("IR sent: %s (0x%08lX, %u timings)\r\n", COMMANDS[i].name,
                    (unsigned long)COMMANDS[i].code, COMMANDS[i].len);
      return true;
    }
  }
  // aliases
  if (strcmp(name, "s1") == 0) return sendCommand("speed1", repeats, gapMs);
  if (strcmp(name, "s2") == 0) return sendCommand("speed2", repeats, gapMs);
  if (strcmp(name, "s3") == 0) return sendCommand("speed3", repeats, gapMs);
  if (strcmp(name, "s4") == 0) return sendCommand("speed4", repeats, gapMs);
  if (strcmp(name, "lon") == 0) return sendCommand("lighton", repeats, gapMs);
  if (strcmp(name, "loff") == 0) return sendCommand("lightoff", repeats, gapMs);
  Serial.printf("Unknown command '%s'. Type 'help'.\r\n", name);
  return false;
}

// ---------------------------------------------------------------------------
// Matter / Thread endpoint (compiled in only with ENABLE_MATTER=1)
// ---------------------------------------------------------------------------

#if ENABLE_MATTER
MatterFan hoodFan;          // fan speed 0..100 % mapped to off/speed1..4
MatterOnOffLight hoodLight; // hood light on/off

static void hoodSetSpeed(uint8_t percent) {
  if (percent == 0) {
    sendCommand("off");
  } else if (percent <= 25) {
    sendCommand("speed1");
  } else if (percent <= 50) {
    sendCommand("speed2");
  } else if (percent <= 75) {
    sendCommand("speed3");
  } else {
    sendCommand("speed4");
  }
}

// The prebuilt ESP32-H2 Matter libraries only log errors, so successful
// commissioning steps are invisible. Print the milestones ourselves; the
// timestamps line up with the "E (<ms>) chip[...]" error lines.
static void onMatterEvent(matterEvent_t event, const chip::DeviceLayer::ChipDeviceEvent *info) {
  const char *what = nullptr;
  switch (event) {
    case MATTER_CHIPOBLE_CONNECTION_ESTABLISHED: what = "BLE connection established"; break;
    case MATTER_CHIPOBLE_CONNECTION_CLOSED:      what = "BLE connection closed"; break;
    case MATTER_COMMISSIONING_WINDOW_OPEN:       what = "commissioning window opened"; break;
    case MATTER_COMMISSIONING_WINDOW_CLOSED:     what = "commissioning window closed"; break;
    case MATTER_COMMISSIONING_SESSION_STARTED:   what = "commissioning session started (PASE)"; break;
    case MATTER_COMMISSIONING_SESSION_STOPPED:   what = "commissioning session stopped"; break;
    case MATTER_THREAD_CONNECTIVITY_CHANGE:      what = "Thread connectivity changed"; break;
    case MATTER_THREAD_STATE_CHANGE:
      if (!info->ThreadStateChange.RoleChanged) return;  // ignore address/netdata churn
      what = "Thread role changed";
      break;
    case MATTER_OPERATIONAL_NETWORK_ENABLED:     what = "operational network enabled"; break;
    case MATTER_DNSSD_INITIALIZED:               what = "DNS-SD (SRP) initialized"; break;
    case MATTER_DNSSD_RESTART_NEEDED:            what = "DNS-SD restart needed"; break;
    case MATTER_SERVER_READY:                    what = "server ready"; break;
    case MATTER_FAIL_SAFE_TIMER_EXPIRED:         what = "FAIL-SAFE EXPIRED, commissioning rolled back"; break;
    case MATTER_COMMISSIONING_COMPLETE:          what = "commissioning complete"; break;
    case MATTER_FABRIC_COMMITTED:                what = "fabric committed"; break;
    case MATTER_FABRIC_UPDATED:                  what = "fabric updated"; break;
    case MATTER_FABRIC_WILL_BE_REMOVED:          what = "fabric will be removed"; break;
    case MATTER_FABRIC_REMOVED:                  what = "fabric removed"; break;
    case MATTER_BLE_DEINITIALIZED:               what = "BLE deinitialized"; break;
    default: return;
  }
  Serial.printf("[%lu ms] Matter: %s\r\n", (unsigned long)millis(), what);
}

static void matterInit() {
  Matter.onEvent(onMatterEvent);
  hoodFan.begin(0, MatterFan::FAN_MODE_OFF, MatterFan::FAN_MODE_SEQ_OFF_HIGH);
  hoodLight.begin(false);

  hoodFan.onChangeSpeedPercent([](uint8_t speedPercent) {
    if (speedPercent == 0 && hoodFan.getMode() != MatterFan::FAN_MODE_OFF) {
      return hoodFan.setOnOff(false, MatterFan::ATTR_SET);
    }
    if (speedPercent > 0 && hoodFan.getMode() == MatterFan::FAN_MODE_OFF) {
      return hoodFan.setOnOff(true, MatterFan::ATTR_SET);
    }
    return true;
  });

  hoodFan.onChange([](MatterFan::FanMode_t fanMode, uint8_t speedPercent) {
    Serial.printf("Matter fan: mode=%s speed=%u%%\r\n", hoodFan.getFanModeString(fanMode), speedPercent);
    if (fanMode == MatterFan::FAN_MODE_OFF || speedPercent == 0) {
      sendCommand("off");
    } else {
      hoodSetSpeed(speedPercent);
    }
    return true;
  });

  hoodLight.onChange([](bool state) {
    Serial.printf("Matter light: %s\r\n", state ? "ON" : "OFF");
    sendCommand(state ? "lighton" : "lightoff");
    return true;
  });

  Matter.begin();
  if (Matter.isDeviceCommissioned()) {
    Serial.println("Matter node already commissioned.");
  } else {
    Serial.println("Matter node NOT commissioned.");
    Serial.printf("Manual pairing code: %s\r\n", Matter.getManualPairingCode().c_str());
    Serial.printf("QR code URL: %s\r\n", Matter.getOnboardingQRCodeUrl().c_str());
  }
}

static void matterLoop() {
  static uint32_t lastPrint = 0;
  if (!Matter.isDeviceCommissioned() && millis() - lastPrint > 5000) {
    lastPrint = millis();
    Serial.println("Matter: waiting for commissioning over Thread...");
    Serial.printf("Manual pairing code: %s\r\n", Matter.getManualPairingCode().c_str());
  }
}
#else
static void matterInit() {}
static void matterLoop() {}
#endif

// ---------------------------------------------------------------------------
// Serial CLI
// ---------------------------------------------------------------------------

static void printHelp() {
  Serial.println(F(
    "Commands:\r\n"
    "  help                 this list\r\n"
    "  off                  fan off\r\n"
    "  speed1..speed4       fan speed (s1..s4)\r\n"
    "  lighton / lightoff   hood light (lon / loff)\r\n"
    "  send <cmd> [n] [gap] repeat command n times, gap ms apart\r\n"
    "  raw t1 t2 t3 ...     raw timings in us, comma or space separated\r\n"
    "  pin <n|both>         IR output: 3=onboard LED, 2=Grove IR unit, both\r\n"
#if ENABLE_MATTER
    "  decommission         wipe Matter pairing and restart commissioning\r\n"
#endif
    "  status               show state"));
}

static void printStatus() {
  printIrPins();
#if ENABLE_MATTER
  Serial.printf("Matter/Thread: enabled, %s, Thread %s\r\n",
                Matter.isDeviceCommissioned() ? "commissioned" : "not commissioned",
                Matter.isThreadConnected() ? "attached" : "not attached");
#else
  Serial.println("Matter/Thread: disabled (build with -DENABLE_MATTER=1)");
#endif
  Serial.println("Command table:");
  for (size_t i = 0; i < NUM_COMMANDS; i++) {
    Serial.printf("  %-8s 0x%08lX (%u timings)\r\n", COMMANDS[i].name,
                  (unsigned long)COMMANDS[i].code, COMMANDS[i].len);
  }
}

static void handleRaw(const char *args) {
  uint16_t timings[128];
  uint16_t len = 0;
  const char *p = args;
  while (*p && len < 128) {
    while (*p == ' ' || *p == ',' || *p == '\t') p++;
    if (!*p) break;
    char *end = nullptr;
    long v = strtol(p, &end, 10);
    if (end == p || v < 0 || v > 65535) {
      Serial.println("Bad timing value.");
      return;
    }
    timings[len++] = (uint16_t)v;
    p = end;
  }
  if (len == 0) {
    Serial.println("No timings given.");
    return;
  }
  sendTimings(timings, len);
  Serial.printf("IR sent: raw (%u timings)\r\n", len);
}

static void handleLine(String line) {
  line.trim();
  if (line.length() == 0) return;

  String cmd = line;
  String args = "";
  int sp = line.indexOf(' ');
  if (sp >= 0) {
    cmd = line.substring(0, sp);
    args = line.substring(sp + 1);
  }
  cmd.toLowerCase();

  if (cmd == "help") {
    printHelp();
  } else if (cmd == "status") {
    printStatus();
  } else if (cmd == "pin") {
    args.trim();
    args.toLowerCase();
    int pin = args.toInt();
    if (args == "both") {
      irInit(IR_PINS_BOTH);
    } else if (args.length() > 0 && isDigit(args[0]) && pin < SOC_GPIO_PIN_COUNT && digitalPinCanOutput(pin)) {
      irInit(IR_PIN_MASK(pin));
    } else {
      Serial.printf("Usage: pin <n|both>  (%d=onboard LED, %d=Grove IR unit)\r\n", IR_PIN_ONBOARD, IR_PIN_GROVE);
      return;
    }
    printIrPins();
  } else if (cmd == "raw") {
    handleRaw(args.c_str());
#if ENABLE_MATTER
  } else if (cmd == "decommission") {
    Serial.println(F("Decommissioning Matter node..."));
    Matter.decommission();
#endif
  } else if (cmd == "send") {
    // send <cmd> [n] [gap]
    char name[16] = {0};
    int n = 0, gap = 100;
    if (sscanf(args.c_str(), "%15s %d %d", name, &n, &gap) < 1) {
      Serial.println("Usage: send <cmd> [n] [gap_ms]");
      return;
    }
    sendCommand(name, (uint16_t)n, (uint16_t)gap);
  } else {
    sendCommand(cmd.c_str());
  }
}

// ---------------------------------------------------------------------------
// Arduino entry points
// ---------------------------------------------------------------------------

void setup() {
  Serial.begin(SERIAL_BAUD);
  while (!Serial && millis() < 2000) { /* wait briefly for USB CDC */ }
  delay(300);

  irInit(IR_DEFAULT_PINS);
  matterInit();

  Serial.println(F("\r\nhood_ir ready — M5Nano H2 (ESP32-H2) hob2hood IR bridge"));
  printStatus();
  Serial.println(F("Type 'help' for commands."));
}

void loop() {
  matterLoop();

  static String line;
  while (Serial.available()) {
    char c = (char)Serial.read();
    if (c == '\r') continue;
    if (c == '\n') {
      handleLine(line);
      line = "";
    } else if (line.length() < 256) {
      line += c;
    }
  }

  // Yield every pass. The prebuilt ESP32-H2 libraries run the Matter (CHIP)
  // task at priority 1, the same as loopTask; a loop that never blocks takes
  // half the CPU away from Matter on this single-core chip and starves the
  // idle task completely.
  delay(1);
}
