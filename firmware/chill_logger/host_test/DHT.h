#pragma once
#include "Arduino.h"
#define DHT22 22
// Replays the temperature (C) for the current sample; "nan" simulates a failed read.
extern float sim_temp_now();
class DHT {
 public:
  DHT(int, int) {}
  void begin() {}
  float readHumidity() { pending_ = sim_temp_now(); return isnan(pending_) ? NAN : 80.0f; }
  float readTemperature() { return pending_; }
 private:
  float pending_ = NAN;
};
