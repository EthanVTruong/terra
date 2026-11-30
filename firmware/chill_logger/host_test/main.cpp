// Host driver: compiles the real sketch, feeds it a temperature per sample from stdin
// (one number per line, "nan" = failed read) and prints its serial output plus a final state line.
// Build with -DUSE_DHT22=1 for the DHT22 variant; the default is the TMP36 on A0 of a classic UNO R3,
// and -DARDUINO_ARCH_RENESAS builds it as for an UNO R4 (14-bit ADC, 1.5 V reference).
#include <iostream>
#include <vector>
#include "Arduino.h"
#include "DHT.h"
#include "EEPROM.h"
#include "LiquidCrystal_I2C.h"

unsigned long sim_ms = 0;
unsigned long sim_tones = 0;
SerialStub Serial;
EEPROMStub EEPROM;
char sim_lcd[2][17] = {"                ", "                "};
static std::vector<float> temps;
static size_t next_i = 0;
float sim_next_temp() { return next_i < temps.size() ? temps[next_i++] : NAN; }

#include "../chill_logger.ino"

// Simulated TMP36: each sample's burst of analogRead calls sees one temperature from stdin.
// A failed read ("nan") reads 0 V, like a disconnected sensor.
int analogRead(uint8_t) {
  static int left = 0;
  static float t = NAN;
  if (left == 0) {
    t = sim_next_temp();
    left = TMP36_DISCARD + TMP36_SAMPLES;
  }
  left--;
  if (isnan(t)) return 0;
  long counts = std::lround((500.0 + 10.0 * t) / AREF_MV * ADC_COUNTS);
  long top = (long)ADC_COUNTS - 1;
  return (int)(counts < 0 ? 0 : (counts > top ? top : counts));
}

int main() {
  std::string tok;
  while (std::cin >> tok) temps.push_back(tok == "nan" ? NAN : std::stof(tok));
  setup();
  while (next_i < temps.size()) {
    sim_ms += 1000;
    loop();
  }
  std::printf("# STATE chill_h=%.1f tones=%lu eeprom_writes=%lu lcd0=[%s] lcd1=[%s]\n", saved.chill_h, sim_tones,
              EEPROM.writes, sim_lcd[0], sim_lcd[1]);
  return 0;
}
