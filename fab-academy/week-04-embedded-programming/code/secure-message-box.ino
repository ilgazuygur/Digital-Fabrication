#include <Wire.h>
#include <WiFi.h>
#include <WebServer.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include "psa/crypto.h"

const char* WIFI_NAME = "SecureBox";
const char* WIFI_PASSWORD = "change-me-123";

const int OLED_SDA_PIN = D0;
const int OLED_SCL_PIN = D1;
const int BUTTON_PIN = D7;
const int LED_PIN = D8;
const int TILT_PIN = D9;
const int BUZZER_PIN = D10;

const bool WIPE_WHEN_MOVED = true;

const int MAX_MESSAGE = 60;
const int NONCE_SIZE = 12;
const int TAG_SIZE = 16;

const unsigned long DEBOUNCE_MS = 30;
const unsigned long HOLD_MS = 3000;
const unsigned long TILT_MS = 100;
const unsigned long ARM_MS = 1000;
const unsigned long SERIAL_GAP_MS = 300;

enum BoxState
{
  LOCKED,
  UNLOCKED,
  ALARM
};

enum AlarmReason
{
  BOX_MOVED,
  DATA_CHANGED
};

Adafruit_SSD1306 display(128, 64, &Wire, -1);
WebServer server(80);

BoxState state = LOCKED;
AlarmReason alarmReason = BOX_MOVED;
bool oledFound = false;

psa_key_id_t aesKey = 0;
uint8_t nonce[NONCE_SIZE];
uint8_t sealedData[MAX_MESSAGE + TAG_SIZE];
size_t sealedLength = 0;
char plainText[MAX_MESSAGE + 1];

bool buttonReading = HIGH;
bool buttonStable = HIGH;
bool holdHandled = false;
unsigned long buttonChangedAt = 0;
unsigned long buttonPressedAt = 0;

bool tiltArmed = false;
bool tiltReading = HIGH;
unsigned long tiltChangedAt = 0;

char serialBuffer[MAX_MESSAGE + 2];
int serialLength = 0;
unsigned long serialLastAt = 0;

void wipe(void* data, size_t length)
{
  volatile uint8_t* bytes = (volatile uint8_t*)data;
  for (size_t i = 0; i < length; i++)
  {
    bytes[i] = 0;
  }
}

void stopIfFailed(psa_status_t status, const char* step)
{
  if (status == PSA_SUCCESS)
  {
    return;
  }
  while (true)
  {
    Serial.printf("Crypto error in %s: %d\n", step, (int)status);
    delay(2000);
  }
}

void setupCrypto()
{
  stopIfFailed(psa_crypto_init(), "init");

  psa_key_attributes_t attributes = PSA_KEY_ATTRIBUTES_INIT;
  psa_set_key_type(&attributes, PSA_KEY_TYPE_AES);
  psa_set_key_bits(&attributes, 256);
  psa_set_key_algorithm(&attributes, PSA_ALG_GCM);
  psa_set_key_usage_flags(&attributes, PSA_KEY_USAGE_ENCRYPT | PSA_KEY_USAGE_DECRYPT);
  stopIfFailed(psa_generate_key(&attributes, &aesKey), "key");
}

bool encryptMessage(const char* text)
{
  if (psa_generate_random(nonce, NONCE_SIZE) != PSA_SUCCESS)
  {
    return false;
  }
  psa_status_t status = psa_aead_encrypt(aesKey, PSA_ALG_GCM,
                                         nonce, NONCE_SIZE,
                                         NULL, 0,
                                         (const uint8_t*)text, strlen(text),
                                         sealedData, sizeof(sealedData), &sealedLength);
  if (status != PSA_SUCCESS)
  {
    sealedLength = 0;
    return false;
  }
  return true;
}

bool decryptMessage()
{
  size_t plainLength = 0;
  psa_status_t status = psa_aead_decrypt(aesKey, PSA_ALG_GCM,
                                         nonce, NONCE_SIZE,
                                         NULL, 0,
                                         sealedData, sealedLength,
                                         (uint8_t*)plainText, MAX_MESSAGE, &plainLength);
  if (status != PSA_SUCCESS)
  {
    wipe(plainText, sizeof(plainText));
    return false;
  }
  plainText[plainLength] = '\0';
  return true;
}

void deleteMessage()
{
  wipe(sealedData, sizeof(sealedData));
  wipe(nonce, sizeof(nonce));
  wipe(plainText, sizeof(plainText));
  sealedLength = 0;
}

void drawLocked()
{
  display.setTextSize(1);
  display.println("LOCKED");
  display.setCursor(0, 16);
  if (sealedLength == 0)
  {
    display.println("No message yet");
    display.println();
    display.print("WiFi: ");
    display.println(WIFI_NAME);
    display.println("http://192.168.4.1");
    return;
  }
  size_t cipherLength = sealedLength - TAG_SIZE;
  for (size_t i = 0; i < cipherLength; i++)
  {
    display.printf("%02x", sealedData[i]);
    if (i % 10 == 9)
    {
      display.println();
    }
  }
}

void drawUnlocked()
{
  display.setTextSize(1);
  display.println("UNLOCKED");
  display.setCursor(0, 16);
  display.setTextSize(strlen(plainText) <= 30 ? 2 : 1);
  display.print(plainText);
}

void drawAlarm()
{
  display.setTextSize(2);
  display.println("TAMPER");
  display.println("DETECTED");
  display.setTextSize(1);
  display.setCursor(0, 40);
  display.println(alarmReason == BOX_MOVED ? "Box was moved" : "Message was changed");
  display.println("Hold button 3 sec");
}

void drawScreen()
{
  if (!oledFound)
  {
    return;
  }
  display.clearDisplay();
  display.setTextColor(SSD1306_WHITE);
  display.setCursor(0, 0);
  if (state == LOCKED)
  {
    drawLocked();
  }
  else if (state == UNLOCKED)
  {
    drawUnlocked();
  }
  else
  {
    drawAlarm();
  }
  display.display();
}

void lockBox()
{
  wipe(plainText, sizeof(plainText));
  state = LOCKED;
  Serial.println("State: LOCKED");
  drawScreen();
}

void startAlarm(AlarmReason reason)
{
  wipe(plainText, sizeof(plainText));
  alarmReason = reason;
  state = ALARM;
  if (reason == BOX_MOVED && WIPE_WHEN_MOVED)
  {
    deleteMessage();
  }
  Serial.println(reason == BOX_MOVED ? "ALARM: box was moved" : "ALARM: message was changed");
  Serial.println("Hold the button for 3 seconds to stop it.");
  drawScreen();
}

void stopAlarm()
{
  if (alarmReason == DATA_CHANGED)
  {
    deleteMessage();
  }
  tiltArmed = false;
  tiltChangedAt = millis();
  Serial.println("Alarm stopped");
  lockBox();
}

void unlockBox()
{
  if (sealedLength == 0)
  {
    Serial.println("There is no message to open.");
    return;
  }
  if (!decryptMessage())
  {
    startAlarm(DATA_CHANGED);
    return;
  }
  state = UNLOCKED;
  Serial.println("Tag is correct. State: UNLOCKED");
  drawScreen();
}

const char* storeMessage(const char* text)
{
  if (state == ALARM)
  {
    return "The alarm is on. Stop it first.";
  }
  if (strlen(text) == 0)
  {
    return "The message is empty.";
  }
  if (strlen(text) > MAX_MESSAGE)
  {
    return "Too long. The limit is 60 characters.";
  }
  for (size_t i = 0; i < strlen(text); i++)
  {
    if (text[i] < 32 || text[i] > 126)
    {
      return "Use English letters, numbers and symbols only.";
    }
  }
  if (!encryptMessage(text))
  {
    return "Encryption failed.";
  }
  lockBox();
  return "Message encrypted and stored.";
}

void tamperWithMessage()
{
  if (sealedLength == 0)
  {
    Serial.println("Send a message first.");
    return;
  }
  if (state == ALARM)
  {
    Serial.println("The alarm is already on.");
    return;
  }
  sealedData[0] ^= 1;
  Serial.println("One bit was flipped. Now press the button.");
  lockBox();
}

void checkTilt()
{
  bool reading = digitalRead(TILT_PIN);
  if (reading != tiltReading)
  {
    tiltReading = reading;
    tiltChangedAt = millis();
  }
  unsigned long steadyFor = millis() - tiltChangedAt;
  if (!tiltArmed)
  {
    if (tiltReading == LOW && steadyFor >= ARM_MS)
    {
      tiltArmed = true;
      Serial.println("Tilt sensor armed");
    }
    return;
  }
  if (tiltReading == HIGH && steadyFor >= TILT_MS && state != ALARM)
  {
    startAlarm(BOX_MOVED);
  }
}

void checkButton()
{
  bool reading = digitalRead(BUTTON_PIN);
  if (reading != buttonReading)
  {
    buttonReading = reading;
    buttonChangedAt = millis();
  }
  if (buttonReading != buttonStable && millis() - buttonChangedAt >= DEBOUNCE_MS)
  {
    buttonStable = buttonReading;
    if (buttonStable == LOW)
    {
      buttonPressedAt = millis();
      holdHandled = false;
    }
    else if (!holdHandled && state == LOCKED)
    {
      unlockBox();
    }
    else if (!holdHandled && state == UNLOCKED)
    {
      lockBox();
    }
  }
  if (buttonStable == LOW && !holdHandled && state == ALARM && millis() - buttonPressedAt >= HOLD_MS)
  {
    holdHandled = true;
    stopAlarm();
  }
}

void handleSerialLine()
{
  serialBuffer[min(serialLength, MAX_MESSAGE + 1)] = '\0';
  if (strcmp(serialBuffer, "tamper") == 0)
  {
    tamperWithMessage();
  }
  else if (serialLength > 0)
  {
    Serial.println(storeMessage(serialBuffer));
  }
  wipe(serialBuffer, sizeof(serialBuffer));
  serialLength = 0;
}

void checkSerial()
{
  while (Serial.available())
  {
    char c = Serial.read();
    serialLastAt = millis();
    if (c == '\n' || c == '\r')
    {
      handleSerialLine();
    }
    else if (serialLength <= MAX_MESSAGE)
    {
      serialBuffer[serialLength] = c;
      serialLength++;
    }
  }
  if (serialLength > 0 && millis() - serialLastAt >= SERIAL_GAP_MS)
  {
    handleSerialLine();
  }
}

void sendPage(const char* note)
{
  String page = "<!DOCTYPE html><html><head><meta name='viewport' content='width=device-width,initial-scale=1'>";
  page += "<title>Secure Message Box</title><style>body{font-family:sans-serif;max-width:420px;margin:40px auto;padding:0 16px}";
  page += "input,button{font-size:18px;width:100%;padding:12px;margin:8px 0;box-sizing:border-box}</style></head><body>";
  page += "<h1>Secure Message Box</h1><p>";
  page += note;
  page += "</p><form method='POST' action='/send'><input name='message' maxlength='60' autocomplete='off' placeholder='Message'>";
  page += "<button>Send</button></form></body></html>";
  server.send(200, "text/html", page);
}

void handleHome()
{
  sendPage("Type a message. The box will encrypt it.");
}

void handleSend()
{
  sendPage(storeMessage(server.arg("message").c_str()));
}

void updateOutputs()
{
  bool ledOn = state == UNLOCKED;
  bool buzzerOn = false;
  if (state == ALARM)
  {
    ledOn = (millis() / 100) % 2 == 0;
    buzzerOn = millis() % 400 < 100;
  }
  digitalWrite(LED_PIN, ledOn ? HIGH : LOW);
  digitalWrite(LED_BUILTIN, ledOn ? LOW : HIGH);
  digitalWrite(BUZZER_PIN, buzzerOn ? HIGH : LOW);
}

void setupDisplay()
{
  Wire.begin(OLED_SDA_PIN, OLED_SCL_PIN);
  const uint8_t addresses[] = {0x3C, 0x3D};
  for (int i = 0; i < 2 && !oledFound; i++)
  {
    Wire.beginTransmission(addresses[i]);
    if (Wire.endTransmission() == 0)
    {
      oledFound = display.begin(SSD1306_SWITCHCAPVCC, addresses[i], true, false);
    }
  }
  Serial.println(oledFound ? "OLED found" : "OLED NOT found. Check VCC, GND, SDA and SCL.");
}

void setup()
{
  pinMode(BUZZER_PIN, OUTPUT);
  digitalWrite(BUZZER_PIN, LOW);
  pinMode(LED_PIN, OUTPUT);
  pinMode(LED_BUILTIN, OUTPUT);
  pinMode(BUTTON_PIN, INPUT_PULLUP);
  pinMode(TILT_PIN, INPUT_PULLUP);

  Serial.begin(115200);
  delay(1500);
  Serial.println("\nSecure Message Box");

  setupDisplay();

  bool wifiStarted = WiFi.softAP(WIFI_NAME, WIFI_PASSWORD);
  Serial.println(wifiStarted ? "WiFi started, open http://192.168.4.1" : "WiFi failed to start");

  setupCrypto();

  server.on("/", HTTP_GET, handleHome);
  server.on("/send", HTTP_POST, handleSend);
  server.begin();

  tiltChangedAt = millis();
  Serial.println("Type a message, or 'tamper' to damage the stored one.");
  lockBox();
}

void loop()
{
  checkTilt();
  checkSerial();
  server.handleClient();
  checkButton();
  updateOutputs();
}
