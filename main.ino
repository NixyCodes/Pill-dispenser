/*
 ============================================================
   SMART PILL DISPENSER — ESP32 DevKit V1
   WiFi + Firebase Realtime Database Integration
 ============================================================
   DS3231 RTC      SDA=GPIO21  SCL=GPIO22
   SSD1306 OLED    SDA=GPIO21  SCL=GPIO22
   Servo 1         GPIO25
   Servo 2         GPIO26
   Servo 3         GPIO27
   Stepper IN1=16  IN2=17  IN3=18  IN4=19
   IR Sensor DO    GPIO34
   Buzzer(+)       GPIO33
   LED1            GPIO13
   LED2            GPIO14
   LED3            GPIO32
   Button1         GPIO4
   Button2         GPIO23
   Button3         GPIO5

   LIBRARIES (install via Arduino Library Manager):
   - RTClib by Adafruit
   - Adafruit SSD1306
   - Adafruit GFX Library
   - ESP32Servo by madhephaestus
   - AccelStepper by Mike McCauley
   - Firebase ESP Client by Mobizt  <-- new
 ============================================================
*/

// ============================================================
//  WIFI + FIREBASE CONFIG — fill these in before uploading
// ============================================================
#define WIFI_SSID        "YOUR_WIFI_SSID"
#define WIFI_PASSWORD    "YOUR_WIFI_PASSWORD"
#define FIREBASE_API_KEY "YOUR_FIREBASE_WEB_API_KEY"
#define FIREBASE_DB_URL  "https://YOUR-PROJECT-ID-default-rtdb.firebaseio.com"

// ─── HARDWARE INCLUDES ─────────────────────────────────────
#include <Wire.h>
#include <RTClib.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <ESP32Servo.h>
#include <AccelStepper.h>

// ─── WIFI + FIREBASE INCLUDES ──────────────────────────────
#include <WiFi.h>
#include <Firebase_ESP_Client.h>

// ── PINS ──────────────────────────────────────────────────
#define SERVO1_PIN  25
#define SERVO2_PIN  26
#define SERVO3_PIN  27
#define STEP_IN1    16
#define STEP_IN2    17
#define STEP_IN3    18
#define STEP_IN4    19
#define IR_PIN      34
#define BUZZER_PIN  33
#define LED1_PIN    13
#define LED2_PIN    14
#define LED3_PIN    32
#define BTN1_PIN     4
#define BTN2_PIN    23
#define BTN3_PIN     5

// ── OLED + RTC ────────────────────────────────────────────
#define SCREEN_W 128
#define SCREEN_H  64
Adafruit_SSD1306 display(SCREEN_W, SCREEN_H, &Wire, -1);
RTC_DS3231 rtc;
bool oledOK = false;

// ── SERVOS ────────────────────────────────────────────────
Servo sv1, sv2, sv3;
#define SV_CLOSE  0
#define SV_OPEN  90

// ── STEPPER ───────────────────────────────────────────────
AccelStepper stepper(AccelStepper::HALF4WIRE,
                     STEP_IN1, STEP_IN3,
                     STEP_IN2, STEP_IN4);
#define STEPS_90  1024

// ── PILL ALARMS ───────────────────────────────────────────
struct Alarm { uint8_t h, m, servo; bool fired; };
Alarm alarms[] = {
  {  8,  0, 1, false },
  { 17, 15, 2, false },
  { 20,  0, 3, false },
};
const uint8_t NALARMS = sizeof(alarms) / sizeof(alarms[0]);

// ── FIREBASE OBJECTS ──────────────────────────────────────
FirebaseData   fbdo;
FirebaseAuth   auth;
FirebaseConfig fbConfig;

// ── WIFI + FIREBASE STATE ─────────────────────────────────
bool          wifiOK         = false;
bool          fbOK           = false;
unsigned long fbStatusTimer  = 0;
unsigned long fbAlarmTimer   = 0;
unsigned long wifiRetryTimer = 0;

// ════════════════════════════════════════════════════════
//  BUTTON STRUCT
// ════════════════════════════════════════════════════════
struct Btn {
  uint8_t       pin;
  bool          prev, curr;
  unsigned long lastChange, holdStart, lastRepeat;
  bool          holdActive;

  void init(uint8_t p) {
    pin = p; prev = curr = holdActive = false;
    lastChange = holdStart = lastRepeat = 0;
    pinMode(p, INPUT_PULLUP);
  }

  bool tick() {
    bool raw = (digitalRead(pin) == LOW);
    if (raw != prev) { prev = raw; lastChange = millis(); }
    if ((millis() - lastChange) >= 20) {
      bool was = curr; curr = raw;
      if (curr && !was)  { holdActive = false; holdStart = lastRepeat = millis(); return true; }
      if (!curr && was)  { holdActive = false; }
      if (curr) {
        if (!holdActive && millis() - holdStart >= 500)  { holdActive = true; lastRepeat = millis(); return true; }
        if ( holdActive && millis() - lastRepeat >= 150) { lastRepeat = millis(); return true; }
      }
    }
    return false;
  }

  bool isDown() { return curr; }
};

Btn b1, b2, b3;

// ── STATES ────────────────────────────────────────────────
enum State { IDLE, DISPENSING, MISSED, SETTIME };
State state = IDLE;

// ── GLOBALS ───────────────────────────────────────────────
unsigned long irStart     = 0;
unsigned long missedTimer = 0;
unsigned long clockTimer  = 0;
unsigned long serialTimer = 0;
int           lastDay     = -1;
uint8_t       activeAlarm = 0;

int  setH = 0, setM = 0, setField = 0;
bool b3BlockSave = false;

// ════════════════════════════════════════════════════════
//  BUZZER
// ════════════════════════════════════════════════════════
void beep(int n = 1, int on = 200, int off = 150) {
  for (int i = 0; i < n; i++) {
    digitalWrite(BUZZER_PIN, HIGH); delay(on);
    digitalWrite(BUZZER_PIN, LOW);
    if (i < n - 1) delay(off);
  }
}

// ════════════════════════════════════════════════════════
//  LEDs
// ════════════════════════════════════════════════════════
void ledsOff() {
  digitalWrite(LED1_PIN, LOW);
  digitalWrite(LED2_PIN, LOW);
  digitalWrite(LED3_PIN, LOW);
}

void ledSet(uint8_t n, bool on) {
  uint8_t p = (n == 1) ? LED1_PIN : (n == 2) ? LED2_PIN : LED3_PIN;
  digitalWrite(p, on);
}

void ledsFlash(int n, int ms) {
  for (int i = 0; i < n; i++) {
    digitalWrite(LED1_PIN, HIGH);
    digitalWrite(LED2_PIN, HIGH);
    digitalWrite(LED3_PIN, HIGH);
    delay(ms / 2); ledsOff(); delay(ms / 2);
  }
}

// ════════════════════════════════════════════════════════
//  SERVOS
// ════════════════════════════════════════════════════════
Servo& sv(uint8_t n) { return (n == 1) ? sv1 : (n == 2) ? sv2 : sv3; }
void svOpen(uint8_t n)  { sv(n).write(SV_OPEN);  delay(500); }
void svClose(uint8_t n) { sv(n).write(SV_CLOSE); delay(500); }

// ════════════════════════════════════════════════════════
//  STEPPER
// ════════════════════════════════════════════════════════
void stepOff() {
  digitalWrite(STEP_IN1, LOW); digitalWrite(STEP_IN2, LOW);
  digitalWrite(STEP_IN3, LOW); digitalWrite(STEP_IN4, LOW);
}

void rotate90() {
  Serial.println("[STEP] Rotating 90deg...");
  stepper.moveTo(stepper.currentPosition() + STEPS_90);
  while (stepper.distanceToGo() != 0) { stepper.run(); yield(); }
  stepOff();
  Serial.println("[STEP] Done.");
}

// ════════════════════════════════════════════════════════
//  IR
// ════════════════════════════════════════════════════════
bool irDetect() { return digitalRead(IR_PIN) == LOW; }

// ════════════════════════════════════════════════════════
//  DISPLAY: CLOCK
// ════════════════════════════════════════════════════════
void showClock(const DateTime& now) {
  if (!oledOK) return;
  display.clearDisplay();
  display.setTextColor(SSD1306_WHITE);

  display.setTextSize(2);
  char t[9];
  sprintf(t, "%02d:%02d:%02d", now.hour(), now.minute(), now.second());
  display.setCursor(2, 0); display.print(t);

  display.setTextSize(1);
  char d[11];
  sprintf(d, "%02d/%02d/%04d", now.day(), now.month(), now.year());
  display.setCursor(20, 18); display.print(d);

  display.drawLine(0, 27, 127, 27, SSD1306_WHITE);

  display.setCursor(0, 30); display.print("Next: ");
  bool f = false;
  for (uint8_t i = 0; i < NALARMS; i++) {
    if (!alarms[i].fired) {
      char buf[12];
      sprintf(buf, "%02d:%02d [C%d]", alarms[i].h, alarms[i].m, alarms[i].servo);
      display.print(buf); f = true; break;
    }
  }
  if (!f) display.print("All done!");

  display.setCursor(0, 54);
  display.print("B3=Set ");
  display.print(wifiOK ? "[W+]" : "[W-]");
  display.display();
}

// ════════════════════════════════════════════════════════
//  DISPLAY: DISPENSING
// ════════════════════════════════════════════════════════
void showDispensing(uint8_t comp, unsigned long elapsed) {
  if (!oledOK) return;
  display.clearDisplay();
  display.setTextColor(SSD1306_WHITE);

  display.setTextSize(2);
  display.setCursor(0, 0); display.print("PILL TIME!");

  display.setTextSize(1);
  display.setCursor(0, 18); display.print("Compartment: "); display.print(comp);
  display.setCursor(0, 28); display.print("Take pill NOW!");

  long rem = 15000L - (long)elapsed;
  if (rem < 0) rem = 0;
  int bw = map((int)rem, 0, 15000, 0, 124);
  display.drawRect(2, 40, 124, 10, SSD1306_WHITE);
  display.fillRect(2, 40, bw,  10, SSD1306_WHITE);

  display.setCursor(0, 53);
  display.print("Time left: "); display.print(rem / 1000); display.print("s");
  display.display();
}

// ════════════════════════════════════════════════════════
//  DISPLAY: SET TIME
// ════════════════════════════════════════════════════════
void showSetTime() {
  if (!oledOK) return;
  display.clearDisplay();
  display.setTextColor(SSD1306_WHITE);

  display.setTextSize(1);
  display.setCursor(24, 0); display.print("-- SET TIME --");

  if (setField == 0) { display.fillRect(0, 13, 128, 13, SSD1306_WHITE); display.setTextColor(SSD1306_BLACK); }
  else                 display.setTextColor(SSD1306_WHITE);
  display.setCursor(4, 16); display.print("HOUR   : ");
  char hh[3]; sprintf(hh, "%02d", setH); display.print(hh);

  if (setField == 1) { display.fillRect(0, 27, 128, 13, SSD1306_WHITE); display.setTextColor(SSD1306_BLACK); }
  else                 display.setTextColor(SSD1306_WHITE);
  display.setCursor(4, 30); display.print("MINUTE : ");
  char mm[3]; sprintf(mm, "%02d", setM); display.print(mm);

  display.setTextColor(SSD1306_WHITE);
  display.drawLine(0, 43, 127, 43, SSD1306_WHITE);
  display.setCursor(0, 46); display.print("B1=+1  B2=Switch field");
  display.setCursor(0, 56); display.print("B3=Save & return");
  display.display();
}

// ════════════════════════════════════════════════════════
//  ALARM CHECK
// ════════════════════════════════════════════════════════
int checkAlarms(const DateTime& now) {
  if (now.day() != lastDay) {
    lastDay = now.day();
    for (uint8_t i = 0; i < NALARMS; i++) alarms[i].fired = false;
    Serial.println("[ALARM] New day — flags reset");
  }
  for (uint8_t i = 0; i < NALARMS; i++) {
    if (!alarms[i].fired
        && now.hour()   == alarms[i].h
        && now.minute() == alarms[i].m
        && now.second() <  5)
      return i;
  }
  return -1;
}

// ════════════════════════════════════════════════════════
//  WIFI CONNECT — non-blocking, 8 second timeout
//  Returns true if connected, false if failed.
//  Device continues standalone if WiFi is unavailable.
// ════════════════════════════════════════════════════════
bool wifiConnect() {
  Serial.printf("[WiFi] Connecting to %s", WIFI_SSID);
  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  unsigned long start = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - start < 8000) {
    delay(250); Serial.print("."); yield();
  }
  if (WiFi.status() == WL_CONNECTED) {
    Serial.printf("\n[WiFi] IP: %s\n", WiFi.localIP().toString().c_str());
    return true;
  }
  WiFi.disconnect(true);
  Serial.println("\n[WiFi] Failed — standalone mode");
  return false;
}

// ════════════════════════════════════════════════════════
//  FIREBASE INIT — called once after WiFi connects
// ════════════════════════════════════════════════════════
void firebaseInit() {
  fbConfig.api_key     = FIREBASE_API_KEY;
  fbConfig.database_url = FIREBASE_DB_URL;

  // Anonymous sign-in (no account needed; enable in Firebase console)
  if (Firebase.signUp(&fbConfig, &auth, "", "")) {
    Serial.println("[FB] Anonymous sign-up OK");
    fbOK = true;
  } else {
    Serial.printf("[FB] Sign-up failed: %s\n",
                  fbConfig.signer.signupError.message.c_str());
  }

  Firebase.begin(&fbConfig, &auth);
  Firebase.reconnectWiFi(true);
  fbdo.setResponseSize(4096);
}

// ════════════════════════════════════════════════════════
//  PUSH STATUS TO FIREBASE — /status node
// ════════════════════════════════════════════════════════
void pushStatus(const DateTime& now) {
  if (!fbOK || WiFi.status() != WL_CONNECTED || !Firebase.ready()) return;

  const char* stateStr = "IDLE";
  if      (state == DISPENSING) stateStr = "DISPENSING";
  else if (state == MISSED)     stateStr = "MISSED";
  else if (state == SETTIME)    stateStr = "SETTIME";

  char nextBuf[16] = "None";
  for (uint8_t i = 0; i < NALARMS; i++) {
    if (!alarms[i].fired) {
      sprintf(nextBuf, "%02d:%02d C%d", alarms[i].h, alarms[i].m, alarms[i].servo);
      break;
    }
  }

  char timeBuf[9];
  sprintf(timeBuf, "%02d:%02d:%02d", now.hour(), now.minute(), now.second());

  int cd = 0;
  if (state == DISPENSING) {
    long rem = 15000L - (long)(millis() - irStart);
    cd = (rem > 0) ? (int)(rem / 1000) : 0;
  }

  FirebaseJson json;
  json.set("state",       stateStr);
  json.set("nextAlarm",   nextBuf);
  json.set("lastSeen",    timeBuf);
  json.set("alertActive", (state == DISPENSING || state == MISSED));
  json.set("countdown",   cd);
  json.set("compartment", (state == DISPENSING || state == MISSED)
                           ? (int)alarms[activeAlarm].servo : 0);

  if (!Firebase.RTDB.setJSON(&fbdo, "/status", &json)) {
    Serial.printf("[FB] pushStatus error: %s\n", fbdo.errorReason().c_str());
  }
}

// ════════════════════════════════════════════════════════
//  PULL ALARMS FROM FIREBASE — /alarms node
//  Reads every 30s; updates local schedule if changed.
// ════════════════════════════════════════════════════════
void pullAlarms() {
  if (!fbOK || WiFi.status() != WL_CONNECTED || !Firebase.ready()) return;

  if (!Firebase.RTDB.getJSON(&fbdo, "/alarms")) {
    Serial.printf("[FB] pullAlarms: %s\n", fbdo.errorReason().c_str());
    return;
  }

  FirebaseJson     json;
  FirebaseJsonData result;
  json.setJsonData(fbdo.jsonString());

  bool changed = false;
  for (uint8_t i = 0; i < NALARMS; i++) {
    char path[16];
    int  h    = alarms[i].h;
    int  m    = alarms[i].m;
    int  comp = alarms[i].servo;

    sprintf(path, "%d/h", i);
    if (json.get(result, path)) h = result.intValue;

    sprintf(path, "%d/m", i);
    if (json.get(result, path)) m = result.intValue;

    sprintf(path, "%d/comp", i);
    if (json.get(result, path)) comp = result.intValue;

    if (h != alarms[i].h || m != alarms[i].m || comp != alarms[i].servo) {
      Serial.printf("[FB] Alarm %d: %02d:%02d C%d -> %02d:%02d C%d\n",
                    i, alarms[i].h, alarms[i].m, alarms[i].servo, h, m, comp);
      alarms[i].h     = (uint8_t)constrain(h,    0, 23);
      alarms[i].m     = (uint8_t)constrain(m,    0, 59);
      alarms[i].servo = (uint8_t)constrain(comp, 1,  3);
      alarms[i].fired = false;
      changed = true;
    }
  }

  if (changed) {
    Serial.println("[FB] Alarms updated from Firebase");
    beep(1, 80);
  }
}

// ════════════════════════════════════════════════════════
//  SETUP
// ════════════════════════════════════════════════════════
void setup() {
  Serial.begin(115200);
  delay(500);
  Serial.println("===================================");
  Serial.println("  Pill Dispenser — WiFi+Firebase");
  Serial.println("===================================");

  pinMode(BUZZER_PIN, OUTPUT); digitalWrite(BUZZER_PIN, LOW);
  pinMode(LED1_PIN,   OUTPUT); digitalWrite(LED1_PIN,   LOW);
  pinMode(LED2_PIN,   OUTPUT); digitalWrite(LED2_PIN,   LOW);
  pinMode(LED3_PIN,   OUTPUT); digitalWrite(LED3_PIN,   LOW);
  pinMode(STEP_IN1,   OUTPUT); pinMode(STEP_IN2, OUTPUT);
  pinMode(STEP_IN3,   OUTPUT); pinMode(STEP_IN4, OUTPUT);
  stepOff();
  pinMode(IR_PIN, INPUT);
  Serial.println("[OK] GPIO");

  b1.init(BTN1_PIN);
  b2.init(BTN2_PIN);
  b3.init(BTN3_PIN);
  Serial.println("[OK] Buttons");

  stepper.setMaxSpeed(500);
  stepper.setAcceleration(200);
  stepper.setCurrentPosition(0);
  Serial.println("[OK] Stepper");

  Wire.begin(21, 22);

  Serial.print("[I2C] Scan: ");
  int cnt = 0;
  for (byte a = 8; a < 120; a++) {
    Wire.beginTransmission(a);
    if (Wire.endTransmission() == 0) { Serial.printf("0x%02X ", a); cnt++; }
  }
  Serial.printf("(%d found)\n", cnt);

  if (display.begin(SSD1306_SWITCHCAPVCC, 0x3C)) {
    oledOK = true; Serial.println("[OK] OLED at 0x3C");
  } else if (display.begin(SSD1306_SWITCHCAPVCC, 0x3D)) {
    oledOK = true; Serial.println("[OK] OLED at 0x3D");
  } else {
    Serial.println("[WARN] OLED not found — continuing");
  }

  if (oledOK) {
    display.clearDisplay();
    display.setTextColor(SSD1306_WHITE);
    display.setTextSize(2);
    display.setCursor(12, 8);  display.print("SMART");
    display.setCursor(12, 28); display.print("PILL BOX");
    display.setTextSize(1);
    display.setCursor(18, 50); display.print("Initializing...");
    display.display();
  }
  delay(1200);

  if (!rtc.begin()) {
    Serial.println("[ERROR] RTC not found! Check GPIO21/22 VCC GND");
    if (oledOK) {
      display.clearDisplay(); display.setTextSize(1);
      display.setTextColor(SSD1306_WHITE);
      display.setCursor(0, 10); display.print("RTC NOT FOUND!");
      display.setCursor(0, 24); display.print("Check GPIO21/22");
      display.setCursor(0, 36); display.print("and VCC/GND.");
      display.setCursor(0, 48); display.print("Restarting...");
      display.display();
    }
    for (int i = 0; i < 20; i++) {
      digitalWrite(LED2_PIN, HIGH); delay(300);
      digitalWrite(LED2_PIN, LOW);  delay(300); yield();
    }
    ESP.restart();
  }
  Serial.println("[OK] RTC");

  if (rtc.lostPower()) {
    Serial.println("[RTC] Lost power -> compile time");
    rtc.adjust(DateTime(F(__DATE__), F(__TIME__)));
  }

  DateTime now = rtc.now();
  Serial.printf("[RTC] %04d-%02d-%02d %02d:%02d:%02d\n",
    now.year(), now.month(), now.day(),
    now.hour(), now.minute(), now.second());

  ESP32PWM::allocateTimer(0);
  ESP32PWM::allocateTimer(1);
  ESP32PWM::allocateTimer(2);
  ESP32PWM::allocateTimer(3);
  sv1.setPeriodHertz(50); sv1.attach(SERVO1_PIN, 500, 2400); sv1.write(SV_CLOSE);
  sv2.setPeriodHertz(50); sv2.attach(SERVO2_PIN, 500, 2400); sv2.write(SV_CLOSE);
  sv3.setPeriodHertz(50); sv3.attach(SERVO3_PIN, 500, 2400); sv3.write(SV_CLOSE);
  delay(600);
  Serial.println("[OK] Servos");

  lastDay = now.day();

  // ── WiFi + Firebase (non-blocking — device works standalone if fails) ──
  if (oledOK) {
    display.clearDisplay(); display.setTextSize(1);
    display.setTextColor(SSD1306_WHITE);
    display.setCursor(10, 24); display.print("Connecting WiFi...");
    display.display();
  }
  wifiOK = wifiConnect();
  if (wifiOK) {
    if (oledOK) {
      display.clearDisplay(); display.setTextSize(1);
      display.setTextColor(SSD1306_WHITE);
      display.setCursor(10, 24); display.print("Firebase init...");
      display.display();
    }
    firebaseInit();
    delay(1500);
    pullAlarms();
  }

  beep(2, 150, 150);
  showClock(now);

  Serial.println("===================================");
  Serial.println("  SYSTEM READY");
  Serial.println("===================================");
}

// ════════════════════════════════════════════════════════
//  LOOP
// ════════════════════════════════════════════════════════
void loop() {
  bool p1 = b1.tick();
  bool p2 = b2.tick();
  bool p3 = b3.tick();

  DateTime now = rtc.now();

  // ── Serial heartbeat + Firebase status push every 5s ──
  if (millis() - serialTimer >= 5000) {
    serialTimer = millis();
    Serial.printf("[TIME] %02d:%02d:%02d  State=%d  WiFi=%d  FB=%d\n",
      now.hour(), now.minute(), now.second(), (int)state, (int)wifiOK, (int)fbOK);
    Serial.printf("[PINS] IR=%d B1=%d B2=%d B3=%d\n",
      digitalRead(IR_PIN), digitalRead(BTN1_PIN),
      digitalRead(BTN2_PIN), digitalRead(BTN3_PIN));

    pushStatus(now);

    // Attempt WiFi reconnect every 60s if dropped
    if (!wifiOK || WiFi.status() != WL_CONNECTED) {
      if (millis() - wifiRetryTimer >= 60000) {
        wifiRetryTimer = millis();
        Serial.println("[WiFi] Attempting reconnect...");
        wifiOK = wifiConnect();
        if (wifiOK && !fbOK) firebaseInit();
      }
    }
  }

  // ── Firebase alarm sync every 30s ─────────────────────
  if (millis() - fbAlarmTimer >= 30000) {
    fbAlarmTimer = millis();
    pullAlarms();
  }

  // ── IDLE ────────────────────────────────────────────────
  if (state == IDLE) {
    if (millis() - clockTimer >= 1000) { clockTimer = millis(); showClock(now); }

    if (p3) {
      Serial.println("[BTN] B3 -> SetTime");
      setH = now.hour(); setM = now.minute(); setField = 0;
      b3BlockSave = true; state = SETTIME; showSetTime(); return;
    }

    int idx = checkAlarms(now);
    if (idx >= 0) {
      activeAlarm = idx; alarms[idx].fired = true;
      Serial.printf("[ALARM] Firing C%d!\n", alarms[idx].servo);
      rotate90(); delay(400);
      svOpen(alarms[activeAlarm].servo);
      ledSet(alarms[activeAlarm].servo, true);
      beep(3, 300, 200);
      irStart = millis(); state = DISPENSING;
      pushStatus(now);
    }
    return;
  }

  // ── DISPENSING ──────────────────────────────────────────
  if (state == DISPENSING) {
    unsigned long el = millis() - irStart;
    showDispensing(alarms[activeAlarm].servo, el);
    ledSet(alarms[activeAlarm].servo, (el / 400) % 2 == 0);

    if (irDetect()) {
      Serial.println("[IR] Hand detected!");
      beep(1, 150);
      svClose(alarms[activeAlarm].servo); ledsOff();
      if (oledOK) {
        display.clearDisplay(); display.setTextColor(SSD1306_WHITE);
        display.setTextSize(2);
        display.setCursor(20, 10); display.print("Great!");
        display.setCursor(4,  30); display.print("Pill taken");
        display.setTextSize(1);
        display.setCursor(16, 52); display.print("Stay healthy :)");
        display.display();
      }
      delay(2500); clockTimer = 0; state = IDLE;
      pushStatus(now);
      return;
    }

    if (el >= 15000UL) {
      Serial.println("[IR] Timeout — MISSED!");
      svClose(alarms[activeAlarm].servo); ledsOff();
      missedTimer = 0; state = MISSED;
      pushStatus(now);
    }
    return;
  }

  // ── MISSED ──────────────────────────────────────────────
  if (state == MISSED) {
    if (millis() - missedTimer >= 3000) {
      missedTimer = millis();
      if (oledOK) {
        display.clearDisplay(); display.setTextColor(SSD1306_WHITE);
        display.setTextSize(2);
        display.setCursor(0, 0);  display.print("!! MISSED");
        display.setCursor(0, 20); display.print("DOSE !!");
        display.setTextSize(1);
        display.setCursor(0, 42); display.print("Take medicine now.");
        display.setCursor(0, 54); display.print("Press any button...");
        display.display();
      }
      ledsFlash(4, 200);
      beep(5, 300, 100);
    }

    if (p1 || p2 || p3) {
      Serial.println("[BTN] Missed acknowledged");
      ledsOff(); beep(1, 80);
      clockTimer = 0; state = IDLE;
      pushStatus(now);
    }
    return;
  }

  // ── SET TIME ────────────────────────────────────────────
  if (state == SETTIME) {
    if (b3BlockSave) {
      if (!b3.isDown()) { b3BlockSave = false; Serial.println("[SET] B3 released — save enabled"); }
      showSetTime(); return;
    }

    if (p1) {
      if (setField == 0) setH = (setH + 1) % 24;
      else               setM = (setM + 1) % 60;
      Serial.printf("[SET] %02d:%02d\n", setH, setM);
      showSetTime();
    }

    if (p2) {
      setField = (setField + 1) % 2;
      Serial.printf("[SET] Field: %s\n", setField == 0 ? "HOUR" : "MINUTE");
      showSetTime();
    }

    if (p3) {
      rtc.adjust(DateTime(now.year(), now.month(), now.day(),
                          (uint8_t)setH, (uint8_t)setM, 0));
      Serial.printf("[SET] Saved %02d:%02d\n", setH, setM);
      beep(2, 100, 100); clockTimer = 0; state = IDLE; return;
    }
    return;
  }
}
