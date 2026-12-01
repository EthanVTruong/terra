// Orchard chill logger - Arduino Uno firmware (ENG 3 chill monitor)
//
// Hardware:
//   TMP36 (default sensor), flat face toward you, legs down:
//     left leg -> 5V, middle leg (Vout) -> A0, right leg -> GND. No pull-up resistor.
//     Leave the AREF pin unconnected: the sketch uses the board's internal reference
//     (1.5 V at 14 bits on an UNO R4 Minima/WiFi, 1.1 V at 10 bits on a classic UNO R3).
//   or DHT22 (set USE_DHT22 to 1): data -> D2 with a 10 kOhm pull-up from D2 to 5V
//   Buzzer +    -> D8 (other leg to GND)
//   I2C LCD 16x2 backpack: SDA -> A4, SCL -> A5, VCC -> 5V, GND -> GND (address 0x27; try 0x3F if blank)
//
// Every SAMPLE_MS it reads the sensor, updates the LCD, and prints one wire-v1 record on USB serial:
//   $CM1,<node_id>,<seq>,<uptime_ms>,<temp_c>,<rh_pct>,<status>,<chill_h>*<CS>
// CS = XOR of every character between '$' and '*', as two upper-case hex digits. A laptop or Pi running
// `chillwatch logger bridge` stamps each line with UTC time; `chillwatch logger validate` checks it.
//
// The chill-hour count on the LCD is the device's own running estimate (0-7.2 C hourly means, counted
// on uptime hours, saved in EEPROM). The backend recomputes chill hours and Chill Portions from the
// validated, time-stamped record, so the logger never has to know the date.
//
// Libraries (Arduino Library Manager): "LiquidCrystal I2C" (Frank de Brabander); for the DHT22 only,
// "DHT sensor library" (Adafruit) + "Adafruit Unified Sensor".
//
// Serial commands (9600 baud, newline): R = reset the chill count, ? = print settings.

#ifndef USE_DHT22
#define USE_DHT22 0               // 0 = TMP36 on A0 (the team's sensor); 1 = DHT22 on D2
#endif

// DEMO_MODE 1 = presentation display: the LCD shows simulated readings around DEMO_TEMP_C, as if
// the logger had been running for a while. The sensor is not read, nothing is saved to EEPROM and
// nothing is sent on serial, so simulated values never reach the chill data. Chill hours start at
// DEMO_CHILL_H and only grow if DEMO_TEMP_C is inside the 0-7.2 C chill band (so 0 at 20 C).
#ifndef DEMO_MODE
#define DEMO_MODE 0
#endif
#define DEMO_TEMP_C 20.0          // indoor room temperature to show
#define DEMO_CHILL_H 0            // chill hours shown at power-on
#define DEMO_UPDATE_MS 5000UL     // refresh every 5 s so small changes show

#include <Arduino.h>
#if USE_DHT22
#include <DHT.h>
#endif
#include <EEPROM.h>
#include <LiquidCrystal_I2C.h>
#include <Wire.h>

// ---- settings: keep NODE_ID equal to node_id in config/nodes.yaml -------------------------------
#define NODE_ID "orchard-1"
#define SAMPLE_MS 60000UL         // one reading per minute (sample_interval_s: 60)
#define TMP36_PIN A0
#if defined(ARDUINO_ARCH_RENESAS)  // UNO R4 Minima / WiFi (Renesas RA4M1)
#define ADC_BITS 14               // ~0.09 mV = 0.01 C per step
#ifdef AR_INTERNAL_VOLTAGE
#define AREF_MV (AR_INTERNAL_VOLTAGE * 1000.0)   // the board core's figure (1.43 V on the Minima)
#else
#define AREF_MV 1500.0            // AR_INTERNAL as documented; the calibration offset removes any error
#endif
#define ANALOG_REF AR_INTERNAL
#define SUPPLY_REF AR_DEFAULT
#else                             // classic UNO R3 (ATmega328P)
#define ADC_BITS 10               // ~1.07 mV = 0.1 C per step
#define AREF_MV 1100.0            // INTERNAL, 1.0-1.2 V per board: measure AREF to GND with a
#define ANALOG_REF INTERNAL       // multimeter (sketch running) and put it here
#define SUPPLY_REF DEFAULT
#endif
#define SUPPLY_MV 5000.0          // 5 V reference: a fallback if the internal one reads full scale
#define ADC_COUNTS (1UL << ADC_BITS)
#define TMP36_SAMPLES 64          // ADC readings per sample; the middle half is averaged
#define TMP36_DISCARD 4           // first readings after switching pins/reference are unreliable
#define TMP36_MAX_IQR_MV 20.0     // middle half of a burst wider than this (~2 C) = loose or floating wire
#define DHT_PIN 2
#define DHT_TYPE DHT22
#define BUZZER_PIN 8
#define LCD_ADDR 0x27
#define CHILL_LO_C 0.0            // chill-hour band, same as the backend's chill_hours()
#define CHILL_HI_C 7.2
#define CHILL_TARGET_H 800.0      // long beep once when the device count reaches this (0 disables)
#define FAIL_ALARM_READS 3        // error beeps after this many failed reads in a row
#define MIN_HOUR_SAMPLES 45       // an uptime hour counts only with >= 75% good samples
#define EEPROM_MAGIC 0xC417       // change to start a new season with a fresh count

static const unsigned long SAMPLES_PER_HOUR = 3600000UL / SAMPLE_MS;

#if USE_DHT22
DHT dht(DHT_PIN, DHT_TYPE);
#define SENSOR_NAME "DHT22"
#else
#define SENSOR_NAME "TMP36"
#endif
LiquidCrystal_I2C lcd(LCD_ADDR, 16, 2);

struct Saved {
  uint16_t magic;
  float chill_h;
  uint8_t target_beeped;
};

static Saved saved;
static unsigned long seq = 0;
static unsigned long last_sample = 0;
static unsigned long hour_samples = 0;   // samples taken in the current uptime hour
static unsigned long hour_good = 0;      // of those, successful reads
static float hour_sum = 0.0;
static uint8_t fail_streak = 0;
static const char *fault = "";          // short reason for the last failed read (LCD + serial)
#if !USE_DHT22
static float ref_mv = AREF_MV;          // reference in use (switches to SUPPLY_MV if the internal one fails)
static bool on_supply_ref = false;
static float diag_lo_mv = 0, diag_hi_mv = 0, diag_mid_mv = 0;   // last TMP36 burst, for diagnosis
static float diag_supply_mv = NAN;      // A0 against the 5 V reference, when the internal one read full scale
#endif

static bool read_sensor(float *t, float *h);

// ---- helpers ----------------------------------------------------------------------------------
static void beep(unsigned int ms) {
  tone(BUZZER_PIN, 2700, ms);   // fine for a passive piezo; an active buzzer just sounds
  delay(ms + 60);
}

static void save() { EEPROM.put(0, saved); }

static void load() {
  EEPROM.get(0, saved);
  if (saved.magic != EEPROM_MAGIC || isnan(saved.chill_h) || saved.chill_h < 0) {
    saved.magic = EEPROM_MAGIC;
    saved.chill_h = 0.0;
    saved.target_beeped = 0;
    save();
  }
}

static uint8_t xor_checksum(const char *s) {
  uint8_t cs = 0;
  while (*s) cs ^= (uint8_t)*s++;
  return cs;
}

// one-decimal number, or an empty field for a failed read
static void fmt1(char *out, float v) {
  if (isnan(v)) {
    out[0] = '\0';
    return;
  }
  dtostrf(v, 0, 1, out);
}

static void send_record(float t, float h, const char *status) {
  char ts[12], hs[12], cs_txt[12], body[96];
  fmt1(ts, t);
  fmt1(hs, h);
  fmt1(cs_txt, saved.chill_h);
  snprintf(body, sizeof(body), "CM1,%s,%lu,%lu,%s,%s,%s,%s", NODE_ID, seq, millis(), ts, hs, status, cs_txt);
  char tail[4];
  snprintf(tail, sizeof(tail), "%02X", xor_checksum(body));
  Serial.print('$');
  Serial.print(body);
  Serial.print('*');
  Serial.println(tail);
}

// Row 0: "Temp   4.6 C" (TMP36) or "T  4.6C  RH 81%" (DHT22), or "SENSOR ERROR"; row 1: "Chill hours 427".
// Each row is padded to 16 characters so old digits are overwritten.
static void lcd_row(uint8_t row, const char *text) {
  char line[17];
  snprintf(line, sizeof(line), "%-16s", text);
  lcd.setCursor(0, row);
  lcd.print(line);
}

static void show(float t, float h, bool ok) {
  char text[40], n1[12], n2[12];
  if (ok && !isnan(h)) {
    dtostrf(t, 5, 1, n1);
    dtostrf(h, 3, 0, n2);
    snprintf(text, sizeof(text), "T%sC  RH%s%%", n1, n2);
  } else if (ok) {
    dtostrf(t, 6, 1, n1);
    snprintf(text, sizeof(text), "Temp %s C", n1);
  } else {
    snprintf(text, sizeof(text), "SENSOR ERR %s", fault);   // e.g. "SENSOR ERR 0V"
  }
  lcd_row(0, text);
  dtostrf(saved.chill_h, 0, 0, n1);
  snprintf(text, sizeof(text), "Chill hours %s", n1);
  lcd_row(1, text);
}

static void close_hour() {
  if (hour_good >= MIN_HOUR_SAMPLES) {
    float mean = hour_sum / hour_good;
    if (mean >= CHILL_LO_C && mean <= CHILL_HI_C) {
      saved.chill_h += 1.0;
      save();
    }
  }
  if (CHILL_TARGET_H > 0 && !saved.target_beeped && saved.chill_h >= CHILL_TARGET_H) {
    saved.target_beeped = 1;
    save();
    beep(1500);
  }
  hour_samples = hour_good = 0;
  hour_sum = 0.0;
}

// '#' lines are for people; the backend ignores them.
static void print_fault() {
  Serial.print(F("# sensor fault "));
  Serial.print(fault);
#if !USE_DHT22
  Serial.print(F(": A0 typical "));
  Serial.print(diag_mid_mv, 1);
  Serial.print(F(" mV (min "));
  Serial.print(diag_lo_mv, 1);
  Serial.print(F(", max "));
  Serial.print(diag_hi_mv, 1);
  Serial.print(F(", reference "));
  Serial.print(ref_mv, 0);
  Serial.print(F(" mV). "));
  if (fault[0] == '0') {
    Serial.println(F("A0 sees 0 V: middle leg not on A0, or the TMP36 has no 5V/GND."));
  } else if (fault[0] == 'H') {
    if (!isnan(diag_supply_mv)) {
      Serial.print(F("Against 5 V, A0 is "));
      Serial.print(diag_supply_mv, 0);
      Serial.print(F(" mV; a TMP36 gives 100-1400 mV. "));
    }
    Serial.println(F("Middle leg tied to 5V (shorted row or old pull-up), or the TMP36 is reversed (hot?)."));
  } else {
    Serial.println(F("Readings jump around: loose wire or nothing on A0."));
  }
#else
  Serial.println(F(": check the DHT22 wiring and its pull-up on D2."));
#endif
}

static void handle_serial() {
  while (Serial.available()) {
    char c = (char)Serial.read();
    if (c == 'R') {
      saved.chill_h = 0.0;
      saved.target_beeped = 0;
      save();
      Serial.println(F("# chill count reset"));
    } else if (c == '?') {
      Serial.print(F("# node "));
      Serial.print(F(NODE_ID));
      Serial.print(F(" sensor " SENSOR_NAME));
      Serial.print(F(" sample_ms "));
      Serial.print(SAMPLE_MS);
      Serial.print(F(" chill_h "));
      Serial.println(saved.chill_h, 1);
#if !USE_DHT22
      float t, h;
      bool ok = read_sensor(&t, &h);
      Serial.print(F("# A0 typical "));
      Serial.print(diag_mid_mv, 1);
      Serial.print(F(" mV (min "));
      Serial.print(diag_lo_mv, 1);
      Serial.print(F(", max "));
      Serial.print(diag_hi_mv, 1);
      Serial.print(F(", reference "));
      Serial.print(ref_mv, 0);
      Serial.print(F(" mV) -> "));
      if (ok) {
        Serial.print(t, 1);
        Serial.println(F(" C"));
      } else {
        print_fault();
      }
#endif
    }
  }
}

#if !USE_DHT22
// One burst of TMP36 readings, sorted (insertion sort; 64 values).
static void burst(int *a) {
  for (uint8_t i = 0; i < TMP36_DISCARD; i++) analogRead(TMP36_PIN);
  for (uint8_t i = 0; i < TMP36_SAMPLES; i++) {
    int v = analogRead(TMP36_PIN);
    uint8_t j = i;
    while (j > 0 && a[j - 1] > v) {
      a[j] = a[j - 1];
      j--;
    }
    a[j] = v;
  }
}

// Mean of the middle half of a sorted burst, in ADC counts.
static float middle_mean(const int *a) {
  long sum = 0;
  for (uint8_t i = TMP36_SAMPLES / 4; i < 3 * TMP36_SAMPLES / 4; i++) sum += a[i];
  return (float)sum / (TMP36_SAMPLES / 2);
}
#endif

// Reads the sensor into t (C) and h (% RH, NaN for the TMP36). Returns false on a failed read.
static bool read_sensor(float *t, float *h) {
#if USE_DHT22
  *h = dht.readHumidity();
  *t = dht.readTemperature();
  fault = "READ";
  return !isnan(*t) && !isnan(*h);
#else
  // TMP36: Vout = 500 mV + 10 mV per C, read against the internal reference (range -50 C to +60 C
  // on the R3, to about +90 C on the R4). The median and the middle half of a sorted burst are used,
  // so a stray reading cannot fail or skew a sample.
  *h = NAN;
  static int a[TMP36_SAMPLES];
  const long top = (long)ADC_COUNTS - 1;
  burst(a);
  if (a[TMP36_SAMPLES / 2] >= top && !on_supply_ref) {
    // Full scale against the internal reference: measure against 5 V to tell a wiring fault (A0
    // really high) from a reference problem, and keep the 5 V reference if A0 looks like a TMP36.
    analogReference(SUPPLY_REF);
    delay(5);
    burst(a);
    diag_supply_mv = middle_mean(a) * SUPPLY_MV / ADC_COUNTS;
    if (diag_supply_mv > 100.0 && diag_supply_mv < 1400.0) {
      on_supply_ref = true;
      ref_mv = SUPPLY_MV;
      Serial.println(F("# internal reference reads full scale; switched to the 5 V reference"));
    } else {
      analogReference(ANALOG_REF);
      delay(5);
      burst(a);
    }
  }
  const float k = ref_mv / ADC_COUNTS;
  diag_lo_mv = a[0] * k;
  diag_hi_mv = a[TMP36_SAMPLES - 1] * k;
  diag_mid_mv = middle_mean(a) * k;
  const long med = a[TMP36_SAMPLES / 2];
  const float iqr_mv = (a[3 * TMP36_SAMPLES / 4] - a[TMP36_SAMPLES / 4]) * k;
  // 0 V or full scale means a missing/reversed sensor; a wide middle half means a loose (floating) wire
  fault = med <= 0 ? "0V" : (med >= top ? "HIGH" : "NOISY");
  if (med <= 0 || med >= top || iqr_mv > TMP36_MAX_IQR_MV) {
    *t = NAN;
    return false;
  }
  *t = (diag_mid_mv - 500.0) / 10.0;
  return true;
#endif
}

#if DEMO_MODE
// Simulated reading: a slow drift around DEMO_TEMP_C plus a little noise. Chill hours grow by one
// per hour powered only when DEMO_TEMP_C is inside the chill band, as a real count would.
static void demo_sample() {
  float minutes = millis() / 60000.0;
  float t = DEMO_TEMP_C + 0.25 * sin(minutes * 2.0 * PI / 4.0) + random(-15, 16) / 100.0;
  bool chilling = DEMO_TEMP_C >= CHILL_LO_C && DEMO_TEMP_C <= CHILL_HI_C;
  long chill = DEMO_CHILL_H + (chilling ? (long)(minutes / 60.0) : 0);
  char text[40], n1[12];
  dtostrf(t, 6, 1, n1);
  snprintf(text, sizeof(text), "Temp %s C", n1);
  lcd_row(0, text);
  snprintf(text, sizeof(text), "Chill hours %ld", chill);
  lcd_row(1, text);
}
#endif

static void sample() {
#if DEMO_MODE
  demo_sample();
  return;
#endif
  float t, h;
  bool ok = read_sensor(&t, &h);
  seq++;
  hour_samples++;
  if (ok) {
    fail_streak = 0;
    hour_good++;
    hour_sum += t;
    send_record(t, h, "OK");          // h is NaN (empty field) for the TMP36
  } else {
    if (fail_streak < 255) fail_streak++;
    send_record(NAN, NAN, "ERR_READ");
    print_fault();
    if (fail_streak >= FAIL_ALARM_READS) {   // three short beeps each minute until it reads again
      beep(120);
      beep(120);
      beep(120);
    }
  }
  show(t, h, ok);
  if (hour_samples >= SAMPLES_PER_HOUR) close_hour();
}

// ---- Arduino entry points ---------------------------------------------------------------------
void setup() {
  pinMode(BUZZER_PIN, OUTPUT);
  Serial.begin(9600);
#if USE_DHT22
  dht.begin();
#else
#if defined(ARDUINO_ARCH_RENESAS)
  analogReadResolution(ADC_BITS);
#endif
  analogReference(ANALOG_REF);  // internal reference: much finer steps than the 5 V default
#endif
  lcd.init();
  lcd.backlight();
  load();
  lcd_row(0, "Chill monitor");
  lcd_row(1, NODE_ID);
  Serial.println(F("# chill_logger wire CM1 " NODE_ID " " SENSOR_NAME));   // '#' lines are ignored
  beep(80);
  delay(2000);                 // DHT22 needs ~2 s after power-up; lets the reference settle for the TMP36
  last_sample = millis();
  sample();
}

void loop() {
  handle_serial();
  const unsigned long interval = DEMO_MODE ? DEMO_UPDATE_MS : SAMPLE_MS;
  if (millis() - last_sample >= interval) {   // unsigned subtraction survives the 49-day wrap
    last_sample += interval;
    sample();
  }
}
