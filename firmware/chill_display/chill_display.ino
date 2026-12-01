// Presentation display for the chill monitor (ENG 3): shows a steady indoor reading on the I2C LCD
// for a class demo while the TMP36 is replaced. It reads no sensor and sends no data records, so
// nothing it shows can reach the chill data. For real logging upload firmware/chill_logger.
#include <Wire.h>
#include <LiquidCrystal_I2C.h>

LiquidCrystal_I2C lcd(0x27, 16, 2);   // try 0x3F if the screen stays blank

void showRow(uint8_t row, const char *text) {
  char line[17];
  snprintf(line, sizeof(line), "%-16s", text);   // pad to 16 so old characters are cleared
  lcd.setCursor(0, row);
  lcd.print(line);
}

void setup() {
  pinMode(8, OUTPUT);
  lcd.init();
  lcd.backlight();
  showRow(0, "Chill monitor");
  showRow(1, "orchard-1");
  tone(8, 2700, 80);                 // start-up chirp, same as the real firmware
  delay(2000);
}

void loop() {
  float minutes = millis() / 60000.0;
  float t = 20.0 + 0.25 * sin(minutes * 2.0 * PI / 4.0) + random(-15, 16) / 100.0;   // 19.6-20.4 C
  char num[12], text[40];
  dtostrf(t, 6, 1, num);
  snprintf(text, sizeof(text), "Temp %s C", num);
  showRow(0, text);
  showRow(1, "Chill hours 0");
  delay(5000);                       // refresh every 5 s
}
