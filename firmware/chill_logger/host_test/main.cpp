// Host driver: compiles the real sketch, feeds it a temperature per sample from stdin
// (one number per line, "nan" = failed read) and prints its serial output plus a final state line.
// Build with -DUSE_DHT22=1 for the DHT22 variant; the default is the TMP36 on A0 of a classic UNO R3,
// and -DARDUINO_ARCH_RENESAS builds it as for an UNO R4 (14-bit ADC).
// A TMP36 token may carry a prefix: "g21.0" = every 16th reading of the burst glitches to full
// scale; "b21.0" = the internal reference is broken (reads full scale) but the 5 V one works.
#include <iostream>
#include <vector>
#include "Arduino.h"
#include "DHT.h"
#include "EEPROM.h"
#include "LiquidCrystal_I2C.h"

unsigned long sim_ms = 0;
unsigned long sim_tones = 0;
int sim_ref = 0;
SerialStub Serial;
EEPROMStub EEPROM;
char sim_lcd[2][17] = {"                ", "                "};
static std::vector<float> temps;
static std::vector<char> modes;

#include "../chill_logger.ino"

// the temperature for the sample being taken (seq counts finished samples)
float sim_temp_now() { return seq < temps.size() ? temps[seq] : NAN; }

int analogRead(uint8_t) {
  static unsigned long n = 0;
  float t = sim_temp_now();
  char mode = seq < modes.size() ? modes[seq] : ' ';
  bool internal = sim_ref == INTERNAL || sim_ref == AR_INTERNAL;
  double ref = internal ? (sim_ref == INTERNAL ? 1100.0 : 1500.0) : 5000.0;
  long top = (long)ADC_COUNTS - 1;
  n++;
  if (isnan(t)) return 0;                                   // disconnected: 0 V
  if (mode == 'g' && n % 16 == 0) return (int)top;           // a stray full-scale reading
  if (mode == 'b' && internal) return (int)top;             // broken internal reference
  long counts = std::lround((500.0 + 10.0 * t) / ref * ADC_COUNTS);
  return (int)(counts < 0 ? 0 : (counts > top ? top : counts));
}

int main() {
  std::string tok;
  while (std::cin >> tok) {
    char mode = (tok[0] == 'g' || tok[0] == 'b') ? tok[0] : ' ';
    std::string v = mode == ' ' ? tok : tok.substr(1);
    temps.push_back(v == "nan" ? NAN : std::stof(v));
    modes.push_back(mode);
  }
  setup();
#if DEMO_MODE
  for (int i = 0; i < 3 * 3600; i++) {   // demo mode reads no sensor: run three simulated hours
    sim_ms += 1000;
    loop();
  }
#else
  while (seq < temps.size()) {
    sim_ms += 1000;
    loop();
  }
#endif
  std::printf("# STATE chill_h=%.1f tones=%lu eeprom_writes=%lu lcd0=[%s] lcd1=[%s]\n", saved.chill_h, sim_tones,
              EEPROM.writes, sim_lcd[0], sim_lcd[1]);
  return 0;
}
