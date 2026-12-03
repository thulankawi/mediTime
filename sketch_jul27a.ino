/*****************************************************
   ESP32 Medicine Reminder System
   WITH PERSISTENT RESET (Preferences NVS)
   7 Reminders: Morning/Noon/Night (Before/After) + Custom
   Green LEDs = Before, Red LEDs = After & Custom
   Next reminder indicator: Mo->B, Mo->A, No->B, No->A, Ni->B, Ni->A, Cu
   Blynk V0-V8
   Modified: Time range validation per reminder type + logical After>Before check
   LCD shows shortened names when setting time
*****************************************************/

#define BLYNK_TEMPLATE_ID "TMPL6sCbqEZZD"
#define BLYNK_TEMPLATE_NAME "nix"
#define BLYNK_AUTH_TOKEN "qnrhCqeKtJlACGNaSDN5RGGNIBdxQWLl"

#define BLYNK_PRINT Serial

#include <WiFi.h>
#include <WiFiClient.h>
#include <BlynkSimpleEsp32.h>
#include <Wire.h>
#include <RTClib.h>
#include <LiquidCrystal_I2C.h>
#include <Preferences.h>          // NVS storage for reset flag

char auth[] = BLYNK_AUTH_TOKEN;
char ssid[] = "iPhone";
char pass[] = "12345678";

RTC_DS3231 rtc;
LiquidCrystal_I2C lcd(0x27, 16, 2);
Preferences preferences;

// ========== PIN DEFINITIONS ==========
const int BUZZER = 25;

// Green LEDs (Before meal)
const int LED_MORNING_BEFORE  = 26;
const int LED_NOON_BEFORE     = 27;
const int LED_NIGHT_BEFORE    = 14;

// Red LEDs (After meal & Custom)
const int LED_MORNING_AFTER   = 16;   // Choose free GPIO
const int LED_NOON_AFTER      = 17;
const int LED_NIGHT_AFTER     = 18;
const int LED_CUSTOM          = 12;

// Blue Status LEDs - blinking to indicate system is powered
const int BLUE_LED1           = 4;
const int BLUE_LED2           = 19;
const int BLUE_LED3           = 23;
const int BLUE_LED4           = 32;

const int STOP_BUTTON  = 13;
const int RESET_BUTTON = 15;          // Button connected to EN pin

// ========== ENUM for Reminder Types ==========
enum ReminderType {
  TYPE_MORNING,
  TYPE_NOON,
  TYPE_NIGHT,
  TYPE_CUSTOM
};

// ========== REMINDER STRUCT ==========
struct Reminder {
  const char *name;
  const char *indicator;      // e.g., "Mo->B", "Mo->A", "Cu"
  int ledPin;
  ReminderType type;
  int hour;
  int minute;
  bool enabled;
  int lastDay;
  bool timeSet;
};

// ========== INSTANTIATE ALL 7 REMINDERS ==========
Reminder morningBefore = {"Morning Before", "Mo->B", LED_MORNING_BEFORE, TYPE_MORNING, -1, -1, false, -1, false};
Reminder morningAfter  = {"Morning After",  "Mo->A", LED_MORNING_AFTER,  TYPE_MORNING, -1, -1, false, -1, false};
Reminder noonBefore    = {"Noon Before",    "No->B", LED_NOON_BEFORE,    TYPE_NOON,    -1, -1, false, -1, false};
Reminder noonAfter     = {"Noon After",     "No->A", LED_NOON_AFTER,     TYPE_NOON,    -1, -1, false, -1, false};
Reminder nightBefore   = {"Night Before",   "Ni->B", LED_NIGHT_BEFORE,   TYPE_NIGHT,   -1, -1, false, -1, false};
Reminder nightAfter    = {"Night After",    "Ni->A", LED_NIGHT_AFTER,    TYPE_NIGHT,   -1, -1, false, -1, false};
Reminder customRem     = {"Custom",         "Cu",    LED_CUSTOM,          TYPE_CUSTOM,  -1, -1, false, -1, false};

// Pointer array for easy iteration
Reminder* reminders[7] = {
  &morningBefore,
  &morningAfter,
  &noonBefore,
  &noonAfter,
  &nightBefore,
  &nightAfter,
  &customRem
};

// ========== GLOBAL STATE ==========
bool alarmActive = false;
Reminder *activeReminder = NULL;
bool buzzerState = false;
unsigned long lastBuzz = 0;
int lastSecond = -1;

// Alarm blink variables
bool alarmDisplayState = true;
unsigned long lastAlarmBlink = 0;
const int ALARM_BLINK_INTERVAL = 500;

// LED blink variables
bool ledState = false;
unsigned long lastLedBlink = 0;
const int LED_BLINK_INTERVAL = 500;

// Blue LEDs blink state
bool blueLedState = false;

// Error handling
bool errorActive = false;
unsigned long errorStartTime = 0;
const int ERROR_BUZZER_DURATION = 3000;

// Reset button debounce
unsigned long lastResetDebounceTime = 0;
const unsigned long RESET_DEBOUNCE_DELAY = 50;
bool lastResetButtonState = HIGH;
bool resetButtonPressed = false;

// Reset flag for skipping Blynk sync after reset
bool skipSyncAfterReset = false;

BlynkTimer timer;

// ========== FUNCTION PROTOTYPES ==========
void triggerAlarm(Reminder &r);
void stopAlarm();
void checkReminders();
void updateLCD();
void serviceBuzzer();
void checkStopButton();
void checkResetButton();
void showNormalDisplay();
void showAlarmDisplay(Reminder &r);
void showMessage(String line1, String line2, int delayTime);
void showTemporaryError(String line1, String line2, int delayTime);
void showError(String line1, String line2);
String getNextReminderIndicator();
void sendNotification(const char* message);
bool isValidTime(int hour, int minute);
bool isTimeInAllowedRange(ReminderType type, int hour, int minute);
void triggerError(String errorMsg);
void performSoftReset();
void blinkBlueLEDs();  // new function for blue LEDs

// ========== NEW: PAIRING & TIME COMPARISON HELPERS ==========
Reminder* getPairedBefore(Reminder &r) {
  if (&r == &morningAfter) return &morningBefore;
  if (&r == &noonAfter)    return &noonBefore;
  if (&r == &nightAfter)   return &nightBefore;
  return NULL;
}

Reminder* getPairedAfter(Reminder &r) {
  if (&r == &morningBefore) return &morningAfter;
  if (&r == &noonBefore)    return &noonAfter;
  if (&r == &nightBefore)   return &nightAfter;
  return NULL;
}

bool isTimeAfter(int h1, int m1, int h2, int m2, ReminderType type) {
  int min1 = h1 * 60 + m1;
  int min2 = h2 * 60 + m2;
  if (type == TYPE_NIGHT) {
    // Times before 06:00 are considered "next day"
    if (h1 < 6) min1 += 1440;
    if (h2 < 6) min2 += 1440;
  }
  return min1 > min2;
}

// ========== SHORT NAME FOR LCD ==========
String getShortName(Reminder &r) {
  if (&r == &morningBefore) return "Mo Bef";
  if (&r == &morningAfter)  return "Mo Aft";
  if (&r == &noonBefore)    return "No Bef";
  if (&r == &noonAfter)     return "No Aft";
  if (&r == &nightBefore)   return "Ni Bef";
  if (&r == &nightAfter)    return "Ni Aft";
  if (&r == &customRem)     return "Custom";
  return "Unknown";
}

// ========== TIME VALIDATION ==========
bool isValidTime(int hour, int minute) {
  return (hour >= 0 && hour <= 23 && minute >= 0 && minute <= 59);
}

// ========== TIME RANGE VALIDATION PER TYPE ==========
bool isTimeInAllowedRange(ReminderType type, int hour, int minute) {
  switch (type) {
    case TYPE_MORNING:
      return (hour >= 6 && hour <= 11);  // 06:00 - 11:59
    case TYPE_NOON:
      return (hour >= 12 && hour <= 17); // 12:00 - 17:59
    case TYPE_NIGHT:
      return (hour >= 18 && hour <= 23) || (hour >= 0 && hour <= 5); // 18:00 - 05:59 (spans midnight)
    case TYPE_CUSTOM:
      return true; // any time
    default:
      return false;
  }
}

// ========== SETTER FUNCTIONS ==========
void setReminderTime(Reminder &r, int hour, int minute) {
  if (!isValidTime(hour, minute)) {
    Serial.printf("ERROR: Invalid time (out of 00:00-23:59) for %s\n", r.name);
    showTemporaryError("Invalid time", "Use 00:00-23:59", 2000);
    return;
  }

  // Check type-specific range
  if (!isTimeInAllowedRange(r.type, hour, minute)) {
    String rangeMsg;
    switch (r.type) {
      case TYPE_MORNING: rangeMsg = "Mo 06:00-11:59"; break;
      case TYPE_NOON:    rangeMsg = "No 12:00-17:59"; break;
      case TYPE_NIGHT:   rangeMsg = "Ni 18:00-05:59"; break;
      case TYPE_CUSTOM:  rangeMsg = "Cu 00:00-23:59"; break;
      default:           rangeMsg = "";
    }
    Serial.printf("ERROR: Time %02d:%02d out of allowed range for %s\n", hour, minute, r.name);
    showTemporaryError("Invalid time", rangeMsg, 2000);
    return;
  }

  // ---------- NEW: LOGICAL ORDER CHECK ----------
  // If this reminder is an "After", its paired "Before" must be earlier
  Reminder* beforePtr = getPairedBefore(r);
  if (beforePtr != NULL && beforePtr->enabled && beforePtr->timeSet) {
    if (!isTimeAfter(hour, minute, beforePtr->hour, beforePtr->minute, r.type)) {
      Serial.printf("ERROR: After time must be > Before time for %s\n", r.name);
      showTemporaryError("Invalid logic", "After > Before", 2000);
      return;
    }
  }

  // If this reminder is a "Before", its paired "After" (if set) must be later
  Reminder* afterPtr = getPairedAfter(r);
  if (afterPtr != NULL && afterPtr->enabled && afterPtr->timeSet) {
    if (!isTimeAfter(afterPtr->hour, afterPtr->minute, hour, minute, r.type)) {
      Serial.printf("ERROR: After time must be > Before time for %s\n", r.name);
      showTemporaryError("Invalid logic", "After > Before", 2000);
      return;
    }
  }
  // ---------- END NEW CHECK ----------

  // Valid time: save it
  r.hour = hour;
  r.minute = minute;
  r.enabled = true;
  r.lastDay = -1;
  r.timeSet = true;

  Serial.printf("%s time saved: %02d:%02d\n", r.name, hour, minute);
  char timeStr[6];
  sprintf(timeStr, "%02d:%02d", hour, minute);
  // Use short name on LCD
  showMessage(getShortName(r) + " SET", String(timeStr), 1500);
}

// ========== BLYNK WRITE HANDLERS ==========
BLYNK_WRITE(V0) { // Morning Before
  TimeInputParam t(param);
  if (t.hasStartTime()) setReminderTime(morningBefore, t.getStartHour(), t.getStartMinute());
  else { morningBefore.enabled = false; morningBefore.timeSet = false; morningBefore.hour = -1; morningBefore.minute = -1; }
}

BLYNK_WRITE(V1) { // Noon Before
  TimeInputParam t(param);
  if (t.hasStartTime()) setReminderTime(noonBefore, t.getStartHour(), t.getStartMinute());
  else { noonBefore.enabled = false; noonBefore.timeSet = false; noonBefore.hour = -1; noonBefore.minute = -1; }
}

BLYNK_WRITE(V2) { // Night Before
  TimeInputParam t(param);
  if (t.hasStartTime()) setReminderTime(nightBefore, t.getStartHour(), t.getStartMinute());
  else { nightBefore.enabled = false; nightBefore.timeSet = false; nightBefore.hour = -1; nightBefore.minute = -1; }
}

BLYNK_WRITE(V3) { // Custom
  TimeInputParam t(param);
  if (t.hasStartTime()) setReminderTime(customRem, t.getStartHour(), t.getStartMinute());
  else { customRem.enabled = false; customRem.timeSet = false; customRem.hour = -1; customRem.minute = -1; }
}

BLYNK_WRITE(V4) { // Morning After
  TimeInputParam t(param);
  if (t.hasStartTime()) setReminderTime(morningAfter, t.getStartHour(), t.getStartMinute());
  else { morningAfter.enabled = false; morningAfter.timeSet = false; morningAfter.hour = -1; morningAfter.minute = -1; }
}

BLYNK_WRITE(V5) { // Noon After
  TimeInputParam t(param);
  if (t.hasStartTime()) setReminderTime(noonAfter, t.getStartHour(), t.getStartMinute());
  else { noonAfter.enabled = false; noonAfter.timeSet = false; noonAfter.hour = -1; noonAfter.minute = -1; }
}

BLYNK_WRITE(V7) { // Night After
  TimeInputParam t(param);
  if (t.hasStartTime()) setReminderTime(nightAfter, t.getStartHour(), t.getStartMinute());
  else { nightAfter.enabled = false; nightAfter.timeSet = false; nightAfter.hour = -1; nightAfter.minute = -1; }
}

BLYNK_WRITE(V6) { // Stop Alarm
  if (param.asInt() == 1) {
    stopAlarm();
    Blynk.virtualWrite(V6, 0);
  }
}

BLYNK_WRITE(V8) { // ESP Reset from Blynk
  if (param.asInt() == 1) {
    performSoftReset();   // sets flag and restarts
    Blynk.virtualWrite(V8, 0);
  }
}

BLYNK_CONNECTED() {
  // Only sync if we are not in reset-skip mode
  if (!skipSyncAfterReset) {
    Blynk.syncVirtual(V0, V1, V2, V3, V4, V5, V7);
  } else {
    // Optionally notify the app that reset happened
    Blynk.virtualWrite(V4, "Reset Done");
    Blynk.virtualWrite(V5, "Set New Times");
    // The flag will be cleared later in setup after connection
  }
}

// ========== NEXT REMINDER INDICATOR (with arrow) ==========
String getNextReminderIndicator() {
  DateTime now = rtc.now();
  int currentHour = now.hour();
  int currentMinute = now.minute();
  int currentDay = now.day();
  int currentTotal = currentHour * 60 + currentMinute;

  int bestIndex = -1;
  int smallestDiff = 9999;

  for (int i = 0; i < 7; i++) {
    Reminder *r = reminders[i];
    if (!r->enabled || !r->timeSet || r->lastDay == currentDay) continue;
    if (r->hour < 0 || r->minute < 0) continue;

    int reminderTotal = r->hour * 60 + r->minute;
    int diff = reminderTotal - currentTotal;

    // Special handling for Night type (spanning midnight)
    if (r->type == TYPE_NIGHT) {
      if (currentHour < 6 && r->hour < 6) {
        diff = reminderTotal - currentTotal;
        if (diff < 0) diff += 1440;
        if (diff == 0) diff = 1440;
      }
      else if (currentHour < 6 && r->hour >= 18) {
        diff = (reminderTotal + 1440) - currentTotal;
      }
      else if (currentHour >= 6 && currentHour < 18 && r->hour < 6) {
        diff = (reminderTotal + 1440) - currentTotal;
      }
      else if (currentHour >= 6 && currentHour < 18 && r->hour >= 18) {
        diff = reminderTotal - currentTotal;
        if (diff < 0) diff += 1440;
        if (diff == 0) diff = 1440;
      }
      else if (currentHour >= 18 && r->hour < 6) {
        diff = (reminderTotal + 1440) - currentTotal;
      }
      else if (currentHour >= 18 && r->hour >= 18) {
        diff = reminderTotal - currentTotal;
        if (diff < 0) diff += 1440;
        if (diff == 0) diff = 1440;
      }
      else {
        continue;
      }
    } else {
      // Normal (Morning, Noon, Custom)
      if (diff < 0) diff += 1440;
      if (diff == 0) diff = 1440;
    }

    if (diff < smallestDiff) {
      smallestDiff = diff;
      bestIndex = i;
    }
  }

  if (bestIndex == -1) return "     "; // five spaces to clear
  return String(reminders[bestIndex]->indicator);
}

// ========== LCD UPDATE ==========
void showNormalDisplay() {
  DateTime now = rtc.now();
  char buffer[17];

  lcd.clear();

  // Line 1: Time HH:MM:SS
  lcd.setCursor(0, 0);
  sprintf(buffer, "%02d:%02d:%02d", now.hour(), now.minute(), now.second());
  lcd.print(buffer);

  // Line 2: Date DD/MM/YYYY + next reminder indicator (5 chars with arrow)
  lcd.setCursor(0, 1);
  sprintf(buffer, "%02d/%02d/%04d", now.day(), now.month(), now.year());
  lcd.print(buffer);

  // Print indicator starting at column 11 (leaving 5 chars for indicator)
  String indicator = getNextReminderIndicator();
  lcd.setCursor(11, 1);
  lcd.print(indicator);
  // Clear any leftover characters (if indicator shorter than 5)
  for (int i = 11 + indicator.length(); i < 16; i++) {
    lcd.setCursor(i, 1);
    lcd.print(" ");
  }
}

void showAlarmDisplay(Reminder &r) {
  if (millis() - lastAlarmBlink > ALARM_BLINK_INTERVAL) {
    alarmDisplayState = !alarmDisplayState;
    lastAlarmBlink = millis();

    lcd.clear();
    if (alarmDisplayState) {
      lcd.setCursor(0, 0);
      lcd.print(">TAKE MEDICINE<");
      lcd.setCursor(0, 1);
      String med = String(r.name);
      med.toUpperCase();
      String displayText = "[" + med + "]";
      int len = displayText.length();
      int start = (16 - len) / 2;
      if (len > 16) { displayText = displayText.substring(0, 16); start = 0; }
      for (int i = 0; i < start; i++) lcd.print(" ");
      lcd.print(displayText);
      for (int i = start + len; i < 16; i++) lcd.print(" ");
    } else {
      lcd.setCursor(0, 0); lcd.print("                ");
      lcd.setCursor(0, 1); lcd.print("                ");
    }
  }
}

void showMessage(String line1, String line2, int delayTime) {
  lcd.clear();
  lcd.setCursor(0, 0); lcd.print(line1.substring(0, 16));
  lcd.setCursor(0, 1); lcd.print(line2.substring(0, 16));
  delay(delayTime);
}

void showTemporaryError(String line1, String line2, int delayTime) {
  lcd.clear();
  lcd.setCursor(0, 0); lcd.print(line1.substring(0, 16));
  lcd.setCursor(0, 1); lcd.print(line2.substring(0, 16));
  delay(delayTime);
  // After delay, the next updateLCD will redraw normal display
}

void showError(String line1, String line2) {
  lcd.clear();
  lcd.setCursor(0, 0); lcd.print(line1.substring(0, 16));
  lcd.setCursor(0, 1); lcd.print(line2.substring(0, 16));
}

void updateLCD() {
  if (errorActive) {
    if (millis() - errorStartTime > ERROR_BUZZER_DURATION) {
      errorActive = false;
      digitalWrite(BUZZER, LOW);
      for (int i = 0; i < 7; i++) digitalWrite(reminders[i]->ledPin, LOW);
      lastSecond = -1;
    }
    return;
  }

  if (alarmActive && activeReminder != NULL) {
    showAlarmDisplay(*activeReminder);
    return;
  }

  DateTime now = rtc.now();
  if (now.second() != lastSecond) {
    lastSecond = now.second();
    showNormalDisplay();
  }
}

// ========== REMINDER CHECKING ==========
void checkReminders() {
  if (alarmActive || errorActive) return;

  DateTime now = rtc.now();
  int currentDay = now.day();
  int currentHour = now.hour();
  int currentMinute = now.minute();

  for (int i = 0; i < 7; i++) {
    Reminder *r = reminders[i];
    if (!r->enabled || !r->timeSet || r->lastDay == currentDay) continue;
    if (r->hour < 0 || r->minute < 0) continue;

    if (r->hour == currentHour && r->minute == currentMinute) {
      triggerAlarm(*r);
      break;
    }
  }
}

void triggerAlarm(Reminder &r) {
  alarmActive = true;
  activeReminder = &r;
  r.lastDay = rtc.now().day();

  alarmDisplayState = true;
  lastAlarmBlink = millis();

  ledState = true;
  lastLedBlink = millis();
  digitalWrite(r.ledPin, HIGH);

  buzzerState = true;
  lastBuzz = millis();
  digitalWrite(BUZZER, HIGH);

  showAlarmDisplay(r);

  String msg = "Time for " + String(r.name) + "!";
  sendNotification(msg.c_str());
  Blynk.virtualWrite(V4, "MEDICINE REMINDER!");
  Blynk.virtualWrite(V5, String(r.name) + " - Take Now!");

  Serial.print("ALARM: "); Serial.println(r.name);
}

// ========== LED BLINKING DURING ALARM ==========
void serviceLEDBlink() {
  if (!alarmActive || activeReminder == NULL) return;
  if (millis() - lastLedBlink > LED_BLINK_INTERVAL) {
    ledState = !ledState;
    lastLedBlink = millis();
    digitalWrite(activeReminder->ledPin, ledState ? HIGH : LOW);
  }
}

// ========== STOP ALARM ==========
void stopAlarm() {
  if (!alarmActive) return;

  for (int i = 0; i < 7; i++) digitalWrite(reminders[i]->ledPin, LOW);
  digitalWrite(BUZZER, LOW);

  alarmActive = false;
  buzzerState = false;
  ledState = false;

  String medName = (activeReminder != NULL) ? String(activeReminder->name) : "";
  activeReminder = NULL;

  lcd.clear();
  lcd.setCursor(1, 0); lcd.print("GOOD JOB! :)");
  lcd.setCursor(1, 1); lcd.print("GET WELL SOON");

  Blynk.virtualWrite(V4, "Medicine Taken!");
  Blynk.virtualWrite(V5, medName + " - Acknowledged");
  Serial.println("Alarm stopped");

  delay(3000);
  lastSecond = -1;
}

// ========== BUZZER SERVICE ==========
void serviceBuzzer() {
  if (errorActive) {
    digitalWrite(BUZZER, HIGH);
    return;
  }
  if (!buzzerState) {
    digitalWrite(BUZZER, LOW);
    return;
  }
  if (millis() - lastBuzz > 500) {
    digitalWrite(BUZZER, !digitalRead(BUZZER));
    lastBuzz = millis();
  }
}

// ========== STOP BUTTON ==========
void checkStopButton() {
  if (digitalRead(STOP_BUTTON) == LOW) {
    delay(50);
    if (digitalRead(STOP_BUTTON) == LOW) {
      if (errorActive) {
        errorActive = false;
        digitalWrite(BUZZER, LOW);
        for (int i = 0; i < 7; i++) digitalWrite(reminders[i]->ledPin, LOW);
        lastSecond = -1;
        Serial.println("Error cleared by STOP");
      } else {
        stopAlarm();
      }
      while (digitalRead(STOP_BUTTON) == LOW) delay(10);
    }
  }
}

// ========== RESET BUTTON ==========
void checkResetButton() {
  int reading = digitalRead(RESET_BUTTON);
  if (reading != lastResetButtonState) lastResetDebounceTime = millis();
  if ((millis() - lastResetDebounceTime) > RESET_DEBOUNCE_DELAY) {
    if (reading == LOW && !resetButtonPressed) {
      resetButtonPressed = true;
      Serial.println("Reset button pressed!");
      lcd.clear();
      lcd.setCursor(0, 0); lcd.print("SYSTEM RESET");
      lcd.setCursor(0, 1); lcd.print("RESTARTING...");
      delay(1000);
      performSoftReset();   // sets flag and restarts
    } else if (reading == HIGH) {
      resetButtonPressed = false;
    }
  }
  lastResetButtonState = reading;
}

// ========== SOFT RESET (with persistent flag) ==========
void performSoftReset() {
  // Clear all reminders in RAM
  digitalWrite(BUZZER, LOW);
  for (int i = 0; i < 7; i++) {
    digitalWrite(reminders[i]->ledPin, LOW);
    reminders[i]->enabled = false;
    reminders[i]->timeSet = false;
    reminders[i]->hour = -1;
    reminders[i]->minute = -1;
  }
  alarmActive = false;
  activeReminder = NULL;
  buzzerState = false;
  ledState = false;
  errorActive = false;
  resetButtonPressed = false;

  // Set the reset flag in NVS so that next boot skips sync
  preferences.begin("med", false);
  preferences.putBool("reset", true);
  preferences.end();

  // Optionally clear Blynk widgets (these will be restored if sync happens, but we'll skip sync)
  Blynk.virtualWrite(V0, 0); Blynk.virtualWrite(V1, 0); Blynk.virtualWrite(V2, 0);
  Blynk.virtualWrite(V3, 0); Blynk.virtualWrite(V4, 0); Blynk.virtualWrite(V5, 0);
  Blynk.virtualWrite(V7, 0); Blynk.virtualWrite(V6, 0); Blynk.virtualWrite(V8, 0);
  Blynk.virtualWrite(V4, "System Reset");
  Blynk.virtualWrite(V5, "Set new times");

  Serial.println("System reset performed, restarting...");
  delay(500);
  ESP.restart();
}

void triggerError(String errorMsg) {
  errorActive = true;
  errorStartTime = millis();
  for (int i = 0; i < 7; i++) digitalWrite(reminders[i]->ledPin, HIGH);
  digitalWrite(BUZZER, HIGH);
  Blynk.virtualWrite(V4, "ERROR!");
  Blynk.virtualWrite(V5, errorMsg);
  sendNotification(("ERROR: " + errorMsg).c_str());
  Serial.println("ERROR: " + errorMsg);
}

void sendNotification(const char* message) {
  Blynk.logEvent("medicine_reminder", message);
  Serial.print("Notification: "); Serial.println(message);
}

// ========== BLUE LED BLINK FUNCTION ==========
void blinkBlueLEDs() {
  blueLedState = !blueLedState;
  digitalWrite(BLUE_LED1, blueLedState ? HIGH : LOW);
  digitalWrite(BLUE_LED2, blueLedState ? HIGH : LOW);
  digitalWrite(BLUE_LED3, blueLedState ? HIGH : LOW);
  digitalWrite(BLUE_LED4, blueLedState ? HIGH : LOW);
}

// ========== SETUP ==========
void setup() {
  Serial.begin(115200);

  // Initialize Preferences
  preferences.begin("med", false);
  // Check if reset flag is set
  if (preferences.getBool("reset", false)) {
    // We have performed a reset, so skip Blynk sync
    skipSyncAfterReset = true;
    // Clear the flag so next normal boot will sync
    preferences.putBool("reset", false);
    Serial.println("Reset flag detected, skipping Blynk sync.");
  } else {
    skipSyncAfterReset = false;
  }
  preferences.end();

  pinMode(BUZZER, OUTPUT);
  pinMode(LED_MORNING_BEFORE, OUTPUT);
  pinMode(LED_NOON_BEFORE, OUTPUT);
  pinMode(LED_NIGHT_BEFORE, OUTPUT);
  pinMode(LED_MORNING_AFTER, OUTPUT);
  pinMode(LED_NOON_AFTER, OUTPUT);
  pinMode(LED_NIGHT_AFTER, OUTPUT);
  pinMode(LED_CUSTOM, OUTPUT);
  pinMode(STOP_BUTTON, INPUT_PULLUP);
  pinMode(RESET_BUTTON, INPUT_PULLUP);

  // Initialize Blue Status LEDs
  pinMode(BLUE_LED1, OUTPUT);
  pinMode(BLUE_LED2, OUTPUT);
  pinMode(BLUE_LED3, OUTPUT);
  pinMode(BLUE_LED4, OUTPUT);
  // Start them ON (first toggle will turn OFF if we start with true, so we set them high initially)
  digitalWrite(BLUE_LED1, HIGH);
  digitalWrite(BLUE_LED2, HIGH);
  digitalWrite(BLUE_LED3, HIGH);
  digitalWrite(BLUE_LED4, HIGH);
  blueLedState = true;  // match initial state

  digitalWrite(BUZZER, LOW);
  for (int i = 0; i < 7; i++) digitalWrite(reminders[i]->ledPin, LOW);

  Wire.begin(21, 22);

  lcd.init();
  lcd.backlight();
  lcd.clear();
  lcd.setCursor(0, 0); lcd.print("SMART MEDICINE");
  lcd.setCursor(0, 1); lcd.print("REMINDER BOT ^_^");
  delay(2000);

  if (!rtc.begin()) {
    lcd.clear();
    lcd.setCursor(2, 0); lcd.print("RTC ERROR!");
    lcd.setCursor(1, 1); lcd.print("CHECK WIRING");
    Serial.println("RTC init failed!");
    while (1) delay(1000);
  }

  // Uncomment to set RTC time once
  // rtc.adjust(DateTime(2026, 7, 26, 15, 00, 0));

  lcd.clear();
  lcd.setCursor(3, 0); lcd.print("MEDITIME");
  lcd.setCursor(0, 1); lcd.print("Connecting.....");

  Blynk.begin(auth, ssid, pass);

  // If we skipped sync, we can show a message on LCD
  if (skipSyncAfterReset) {
    lcd.clear();
    lcd.setCursor(0, 0); lcd.print("RESET DONE");
    lcd.setCursor(0, 1); lcd.print("Set New Times");
    delay(2000);
  }

  timer.setInterval(1000L, checkReminders);
  timer.setInterval(100L, serviceBuzzer);
  timer.setInterval(50L, checkStopButton);
  timer.setInterval(500L, serviceLEDBlink);
  timer.setInterval(50L, checkResetButton);
  timer.setInterval(500L, blinkBlueLEDs);  // Blink blue LEDs every 500 ms

  lcd.clear();
  lcd.setCursor(4, 0); lcd.print("READY!");
  lcd.setCursor(1, 1); lcd.print("SYSTEM ONLINE");
  delay(1500);

  Serial.println("System Ready!");
}

void loop() {
  Blynk.run();
  timer.run();
  serviceBuzzer();
  serviceLEDBlink();
  checkStopButton();
  checkResetButton();
  updateLCD();
}