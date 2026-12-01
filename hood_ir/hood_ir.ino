/*
 * hood_ir — Electrolux/AEG hob2hood IR bridge for M5Nano H2 (ESP32-H2)
 *
 * Sends the raw IR codes (see README.md) through an M5 IR unit connected
 * to the Grove port. Controlled either over USB serial or, when compiled
 * with ENABLE_MATTER=1, as a Matter device over Thread.
 *
 * Serial CLI (115200 baud, line based):
 *   help                 list commands
 *   off                  fan off
 *   speed1..speed4       fan speed (aliases: s1..s4)
 *   lighton / lightoff   hood light (aliases: lon / loff)
 *   send <cmd> [n] [gap] send command n times with gap ms between repeats
 *   raw t1 t2 t3 ...     send raw mark/space timings in microseconds (38 kHz)
 *   pin <n>              switch IR output pin at runtime (Grove: 1=SCL, 2=SDA)
 *   status               show pin, command table and Matter state
 *
 * Build (serial-only, default partition):
 *   arduino-cli compile --fqbn m5stack:esp32:m5stack_nano_h2 hood_ir
 * Build with Matter/Thread (needs the Huge APP partition):
 *   arduino-cli compile --fqbn m5stack:esp32:m5stack_nano_h2:PartitionScheme=huge_app \
 *     --build-property "build.extra_flags=-DENABLE_MATTER=1" hood_ir
 */

#include <Arduino.h>

#ifndef ENABLE_MATTER
#define ENABLE_MATTER 0
#endif

#if ENABLE_MATTER
#include <Matter.h>
#endif

// ---------------------------------------------------------------------------
// Configuration
// ---------------------------------------------------------------------------

// Grove port on M5Nano H2 exposes GPIO1 (SCL, yellow) and GPIO2 (SDA, white).
// The M5 IR unit signal line is expected on GPIO2 by default; override with
// -DIR_TX_PIN=1 if your unit is wired to the other Grove pin, or use the
// serial command "pin <n>" to switch at runtime.
#ifndef IR_TX_PIN
#define IR_TX_PIN 3
#endif

#define IR_KHZ 38          // carrier frequency used by the Broadlink captures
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

static uint8_t irPin = IR_TX_PIN;

static void irInit(uint8_t pin) {
  irPin = pin;
  pinMode(irPin, OUTPUT);
  digitalWrite(irPin, LOW);
}

// Bit-banged carrier: IRremote's LEDC PWM does not modulate on ESP32-H2,
// so generate the 38 kHz carrier manually (13 us high / 13 us low).
static void sendTimings(const uint16_t *timings, uint16_t len, uint16_t repeats = 0, uint16_t gapMs = 100) {
  for (uint16_t r = 0; r <= repeats; r++) {
    for (uint16_t i = 0; i < len; i++) {
      uint32_t duration = timings[i];
      if (i % 2 == 0) {
        // mark: modulate at ~38 kHz
        uint32_t end = micros() + duration;
        while (micros() < end) {
          digitalWrite(irPin, HIGH);
          delayMicroseconds(13);
          digitalWrite(irPin, LOW);
          delayMicroseconds(13);
        }
      } else {
        // space: carrier off
        digitalWrite(irPin, LOW);
        uint32_t end = micros() + duration;
        while (micros() < end) { }
      }
    }
    digitalWrite(irPin, LOW);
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

static void matterInit() {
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
    "  pin <n>              IR output pin (Grove: 1=SCL, 2=SDA)\r\n"
    "  status               show state"));
}

static void printStatus() {
  Serial.printf("IR pin: GPIO%u, carrier %d kHz\r\n", irPin, IR_KHZ);
  Serial.printf("Matter/Thread: %s\r\n", ENABLE_MATTER ? "enabled" : "disabled (build with -DENABLE_MATTER=1)");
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
    int pin = args.toInt();
    if (pin < 0 || pin > 30) {
      Serial.println("Usage: pin <0..30>");
    } else {
      irInit((uint8_t)pin);
      Serial.printf("IR pin set to GPIO%d\r\n", pin);
    }
  } else if (cmd == "raw") {
    handleRaw(args.c_str());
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

  irInit(IR_TX_PIN);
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
}
