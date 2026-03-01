/*
 * SimRacingKit FINAL - Zintegrowany H-Shifter, Hamulec Ręczny i Sprzęgło
 * Dla Raspberry Pi Pico / RP2040-Zero
 *
 * Funkcje:
 * - 8 przycisków (GP0-GP7)
 * - Hamulec analogowy (GP26) - Oś Z
 * - Sprzęgło analogowe (GP27) - Oś Rx
 * - Niezależna kalibracja osi przez Serial i zapis w EEPROM
 *
 * WYMAGANIA:
 * - Tools -> USB Stack: "Adafruit TinyUSB"
 * - Biblioteka: Adafruit TinyUSB Library
 */

#include <Arduino.h>
#include <EEPROM.h>
#include "Adafruit_TinyUSB.h"

// --- KONFIGURACJA PINÓW ---
const int gearPins[] = {5, 0, 7, 1, 4, 2, 3, 6};
const int numGears = 8;
const int BRAKE_PIN = 26;
const int CLUTCH_PIN = 27;

// --- STRUKTURA EEPROM ---
struct AxisConfig {
  uint16_t min_val;
  uint16_t max_val;
  uint8_t dz_start;
  uint8_t dz_end;
};

struct Config {
  AxisConfig brake;
  AxisConfig clutch;
  uint32_t magic;
};

const uint32_t MAGIC_VAL = 0xABCD1235; // Zmieniono magic, aby wymusić nową strukturę
Config cfg;

// --- DESKRYPTOR HID ---
uint8_t const custom_hid_report[] = {
    0x05, 0x01,        // Usage Page (Generic Desktop Ctrls)
    0x09, 0x05,        // Usage (Game Pad)
    0xA1, 0x01,        // Collection (Application)

    // 8 Przycisków (1 bajt)
    0x05, 0x09,        //   Usage Page (Button)
    0x19, 0x01,        //   Usage Minimum (Button 1)
    0x29, 0x08,        //   Usage Maximum (Button 8)
    0x15, 0x00,        //   Logical Minimum (0)
    0x25, 0x01,        //   Logical Maximum (1)
    0x75, 0x01,        //   Report Size (1)
    0x95, 0x08,        //   Report Count (8)
    0x81, 0x02,        //   Input (Data, Var, Abs)

    // Oś Z (Hamulec) - 16-bit (2 bajty)
    0x05, 0x01,        //   Usage Page (Generic Desktop Ctrls)
    0x09, 0x32,        //   Usage (Z)
    0x16, 0x00, 0x80,  //   Logical Minimum (-32768)
    0x26, 0xFF, 0x7F,  //   Logical Maximum (32767)
    0x75, 0x10,        //   Report Size (16)
    0x95, 0x01,        //   Report Count (1)
    0x81, 0x02,        //   Input (Data, Var, Abs)

    // Oś Rx (Sprzęgło) - 16-bit (2 bajty)
    0x05, 0x01,        //   Usage Page (Generic Desktop Ctrls)
    0x09, 0x33,        //   Usage (Rx)
    0x16, 0x00, 0x80,  //   Logical Minimum (-32768)
    0x26, 0xFF, 0x7F,  //   Logical Maximum (32767)
    0x75, 0x10,        //   Report Size (16)
    0x95, 0x01,        //   Report Count (1)
    0x81, 0x02,        //   Input (Data, Var, Abs)

    0xC0               // End Collection
};

struct __attribute__((packed)) {
  uint8_t buttons = 0;
  int16_t axisZ = -32768;
  int16_t axisRx = -32768;
} hid_report;

bool firstRun = true;
Adafruit_USBD_HID usb_hid;

// --- LOGIKA SHIFTERA ---
bool lastButtonState[numGears];
unsigned long lastDebounceTime[numGears];
const unsigned long debounceDelay = 20;

String inputBuffer = "";

void loadConfig() {
  EEPROM.begin(256);
  EEPROM.get(0, cfg);
  if (cfg.magic != MAGIC_VAL) {
    cfg.brake = {0, 65535, 0, 0};
    cfg.clutch = {0, 65535, 0, 0};
    cfg.magic = MAGIC_VAL;
  }
}

int16_t processAxisValue(uint16_t raw, AxisConfig &a_cfg) {
  uint32_t min_v = a_cfg.min_val;
  uint32_t max_v = a_cfg.max_val;
  if (min_v == max_v) return -32768;
  uint32_t range = (max_v > min_v) ? (max_v - min_v) : (min_v - max_v);
  uint32_t start_v = (max_v > min_v) ? (min_v + (range * a_cfg.dz_start / 100)) : (min_v - (range * a_cfg.dz_start / 100));
  uint32_t end_v = (max_v > min_v) ? (max_v - (range * a_cfg.dz_end / 100)) : (max_v + (range * a_cfg.dz_end / 100));

  if (min_v < max_v) {
    if (raw <= start_v) return -32768; if (raw >= end_v) return 32767;
    return (int16_t)map(raw, start_v, end_v, -32768, 32767);
  } else {
    if (raw >= start_v) return -32768; if (raw <= end_v) return 32767;
    return (int16_t)map(raw, start_v, end_v, -32768, 32767);
  }
}

void setup() {
  Serial.begin(115200);
  analogReadResolution(16);

  for (int i = 0; i < numGears; i++) {
    pinMode(gearPins[i], INPUT_PULLUP);
    lastButtonState[i] = false;
    lastDebounceTime[i] = 0;
  }

  loadConfig();
  usb_hid.setPollInterval(1);
  usb_hid.setReportDescriptor(custom_hid_report, sizeof(custom_hid_report));
  USBDevice.setProductDescriptor("SimRacingKit FINAL");
  USBDevice.setManufacturerDescriptor("SimRacingKit");
  usb_hid.begin();
}

void loop() {
  bool changed = false;

  // 1. OBSŁUGA SHIFTERA
  uint8_t currentButtons = 0;
  for (int i = 0; i < numGears; i++) {
    bool reading = !digitalRead(gearPins[i]);
    if (reading != lastButtonState[i]) {
      if ((millis() - lastDebounceTime[i]) > debounceDelay) {
        lastButtonState[i] = reading;
        lastDebounceTime[i] = millis();
      }
    }
    if (lastButtonState[i]) currentButtons |= (1 << i);
  }

  if (currentButtons != hid_report.buttons) {
    hid_report.buttons = currentButtons;
    changed = true;
  }

  // 2. OBSŁUGA OSI (Hamulec i Sprzęgło)
  uint32_t sumB = 0;
  uint32_t sumC = 0;
  for (int i = 0; i < 8; i++) {
    sumB += analogRead(BRAKE_PIN);
    sumC += analogRead(CLUTCH_PIN);
  }
  uint16_t rawB = sumB / 8;
  uint16_t rawC = sumC / 8;

  int16_t b_val = processAxisValue(rawB, cfg.brake);
  int16_t c_val = processAxisValue(rawC, cfg.clutch);

  if (b_val != hid_report.axisZ) {
    hid_report.axisZ = b_val;
    changed = true;
  }
  if (c_val != hid_report.axisRx) {
    hid_report.axisRx = c_val;
    changed = true;
  }

  // 3. WYSYŁANIE RAPORTU HID
  if ((changed || firstRun) && usb_hid.ready()) {
    usb_hid.sendReport(0, &hid_report, sizeof(hid_report));
    firstRun = false;
  }

  // 4. PROTOKÓŁ SERIAL
  while (Serial.available()) {
    char c = Serial.read();
    if (c == '\n' || c == '\r') {
      inputBuffer.trim();
      if (inputBuffer == "READ") {
        Serial.printf("RAW_B:%u RAW_C:%u\n", rawB, rawC);
      } else if (inputBuffer == "GET_CONFIG") {
        Serial.printf("B:%u:%u:%u:%u C:%u:%u:%u:%u\n",
          cfg.brake.min_val, cfg.brake.max_val, cfg.brake.dz_start, cfg.brake.dz_end,
          cfg.clutch.min_val, cfg.clutch.max_val, cfg.clutch.dz_start, cfg.clutch.dz_end);
      } else if (inputBuffer.startsWith("SET_B ")) {
        int v_min, v_max, dzs, dze;
        if (sscanf(inputBuffer.c_str(), "SET_B %d %d %d %d", &v_min, &v_max, &dzs, &dze) == 4) {
          cfg.brake = {(uint16_t)v_min, (uint16_t)v_max, (uint8_t)dzs, (uint8_t)dze};
          Serial.println("BRAKE OK");
        }
      } else if (inputBuffer.startsWith("SET_C ")) {
        int v_min, v_max, dzs, dze;
        if (sscanf(inputBuffer.c_str(), "SET_C %d %d %d %d", &v_min, &v_max, &dzs, &dze) == 4) {
          cfg.clutch = {(uint16_t)v_min, (uint16_t)v_max, (uint8_t)dzs, (uint8_t)dze};
          Serial.println("CLUTCH OK");
        }
      } else if (inputBuffer == "SAVE") {
        cfg.magic = MAGIC_VAL;
        EEPROM.put(0, cfg);
        EEPROM.commit();
        Serial.println("SAVED");
      }
      inputBuffer = "";
    } else {
      inputBuffer += c;
    }
  }

  delay(1);
}
