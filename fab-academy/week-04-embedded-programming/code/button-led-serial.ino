const int BUTTON_PIN = D1;
const int LED_PIN = LED_BUILTIN;

bool ledOn = false;
bool lastButtonState = HIGH;
unsigned long lastPressTime = 0;
const unsigned long DEBOUNCE_MS = 50;

void setLed(bool on) {
  ledOn = on;
  digitalWrite(LED_PIN, on ? LOW : HIGH);
  Serial.println(on ? "LED: ON" : "LED: OFF");
}

void setup() {
  Serial.begin(115200);
  delay(1000);

  pinMode(BUTTON_PIN, INPUT_PULLUP);
  pinMode(LED_PIN, OUTPUT);

  setLed(false);
  Serial.println("Ready. Press the button or type 'on' / 'off'.");
}

void loop() {
  bool buttonState = digitalRead(BUTTON_PIN);

  if (buttonState == LOW && lastButtonState == HIGH) {
    if (millis() - lastPressTime > DEBOUNCE_MS) {
      lastPressTime = millis();
      Serial.println("Button pressed");
      setLed(!ledOn);
    }
  }
  lastButtonState = buttonState;

  if (Serial.available()) {
    String command = Serial.readStringUntil('\n');
    command.trim();
    command.toLowerCase();

    if (command == "on") {
      setLed(true);
    } else if (command == "off") {
      setLed(false);
    } else {
      Serial.println("Unknown command: " + command);
    }
  }
}
