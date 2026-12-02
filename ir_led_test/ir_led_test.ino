/*
 * ir_led_test — minimal sketch to verify the M5 IR unit actually emits light.
 *
 * Drives the IR LED steady ON at boot (visible as a constant glow through a
 * phone camera). Serial commands (115200 baud):
 *   1 / 2 / 3   drive GPIO1 (Grove SCL) / GPIO2 (Grove SDA, M5 IR unit) /
 *               GPIO3 (onboard IR LED) steady on
 *   b           blink the current pin at 2 Hz (visible blink on camera)
 *   x           IR off
 */

#ifndef IR_PIN
#define IR_PIN 2   // Grove SDA (white) = M5 IR unit. 3 = onboard IR LED, 1 = Grove SCL.
#endif

static uint8_t irPin = IR_PIN;
static bool blinkMode = false;
static bool on = true;

void setup() {
  Serial.begin(115200);
  pinMode(irPin, OUTPUT);
  digitalWrite(irPin, HIGH);
  Serial.printf("IR LED steady ON, pin GPIO%d. Commands: 1, 2, 3, b (blink), x (off)\r\n", irPin);
}

void loop() {
  if (blinkMode) {
    digitalWrite(irPin, on ? HIGH : LOW);
    on = !on;
    delay(250);
  }
  while (Serial.available()) {
    char c = (char)Serial.read();
    if (c == '1' || c == '2' || c == '3') {
      digitalWrite(irPin, LOW);  // previous pin dark
      irPin = c - '0';
      blinkMode = false;
      on = true;
      pinMode(irPin, OUTPUT);
      digitalWrite(irPin, HIGH);
      Serial.printf("IR ON, pin GPIO%d\r\n", irPin);
    } else if (c == 'b') {
      blinkMode = true;
      on = true;
      Serial.println("IR blinking");
    } else if (c == 'x') {
      blinkMode = false;
      digitalWrite(irPin, LOW);
      Serial.println("IR off");
    }
  }
}
