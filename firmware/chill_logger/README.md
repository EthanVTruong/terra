# chill_logger: Arduino Uno firmware

Reads the temperature sensor once a minute, shows the temperature and a running chill-hour count on
the I2C LCD, beeps on trouble, and prints one checksummed record per reading on USB serial for the
validation layer ([docs/INTEROP.md](../../docs/INTEROP.md)).

The default sensor is the **TMP36** (analog). A DHT22 also works: set `#define USE_DHT22 1`.
The sketch builds for the **UNO R4** (Minima or WiFi) and the classic **UNO R3**; it picks the right
analog settings for the board selected in the IDE.

## Wiring (TMP36)

Hold the TMP36 with the flat face toward you and the legs pointing down.

| Part | Uno |
| --- | --- |
| TMP36 left leg (+Vs) | 5V |
| TMP36 middle leg (Vout) | A0 |
| TMP36 right leg (GND) | GND |
| AREF pin | nothing (the sketch uses the internal reference; never feed it a voltage) |
| Buzzer + / - | D8 / GND |
| LCD backpack GND / VCC / SDA / SCL | GND / 5V / A4 / A5 |

No pull-up resistor: that was only for the DHT22. If the TMP36 gets hot, unplug at once, because
5V and GND are swapped. On long sensor wires, a 0.1 uF capacitor from Vout to GND at the sensor
steadies the reading.

DHT22 instead: pin 1 to 5V, pin 2 (data) to D2 with a 10 kOhm resistor from D2 to 5V, pin 4 to GND.

## Upload

1. Arduino IDE -> Library Manager: install **LiquidCrystal I2C** (Frank de Brabander). For a DHT22
   also install **DHT sensor library** (Adafruit) and **Adafruit Unified Sensor**.
2. Open `chill_logger.ino`. Set `NODE_ID` to the logger's `node_id` in `config/nodes.yaml`.
3. Board: your board (Arduino UNO R4 Minima / WiFi, or Arduino Uno); Port: the one that appears
   when you plug it in. Upload. The Serial Monitor at
   9600 baud shows a line a minute, such as `$CM1,orchard-1,42,2520000,4.6,,OK,12.0*..`. The humidity
   field is empty with a TMP36.

If the LCD is lit but blank, turn the backpack's contrast screw; if it is still blank, set
`LCD_ADDR` to `0x3F`.

## Accuracy (TMP36)

The TMP36 outputs 500 mV + 10 mV per degree C. The sketch averages 64 readings against the
board's internal reference:

| Board | Reference | Resolution | Range |
| --- | --- | --- | --- |
| UNO R4 Minima / WiFi | `AR_INTERNAL`, 14-bit (1.43 V per the Minima's board core; documented as 1.5 V) | about 0.01 C per step | -50 to about +90 C |
| UNO R3 (classic) | 1.1 V (`INTERNAL`), 10-bit | about 0.1 C per step | -50 to +60 C |

Resolution is not accuracy. Two things limit accuracy:

* **The reference voltage.** A 1 % error in it is about 0.5 C at orchard temperatures, nearly the
  same across 0-10 C, so the calibration offset below removes it. On an R3 you can also measure
  between the **AREF** pin and **GND** with a multimeter (sketch running) and put the value in
  millivolts in `AREF_MV`.
* **The sensor itself**: +-1 C typical, mostly a fixed offset. Run the calibration test next to a
  reference thermometer (`chillwatch logger calibrate`) and put its `suggested_calibration_offset_c`
  in `config/nodes.yaml`. The +-0.3 C target is not reachable without these two steps.

## Behaviour

| Event | LCD | Buzzer |
| --- | --- | --- |
| Power on | `Chill monitor` / node id | one short chirp |
| Normal reading | `Temp    4.6 C` / `Chill hours 12` | - |
| Sensor read fails | `SENSOR ERROR` | after 3 failures in a row: three short beeps each minute until it reads again |
| Device count reaches `CHILL_TARGET_H` | - | one long beep (once; remembered in EEPROM) |

Each sample sorts 64 readings and averages the middle half, so a stray reading cannot fail or skew
it. A read fails when the median sits at 0 V (`SENSOR ERR 0V`: sensor missing or not on A0) or at
full scale (`SENSOR ERR HIGH`), or when the middle half spreads over more than about 2 C
(`SENSOR ERR NOISY`: loose wire, nothing on A0). On `HIGH` the sketch measures A0 against the 5 V
supply and prints the voltage: 100-1400 mV is a working TMP36, so the internal reference is the
problem and the sketch switches to the 5 V reference for the rest of the session (less accurate:
it follows the USB supply, so calibrate with the same power source); more than that means the middle
leg is tied to 5V or the sensor is reversed. Every failed read prints a `# sensor fault` line
with the numbers, and `?` prints a live A0 reading.

The on-device count adds one hour when the mean of an uptime hour (60 readings, at least 45 good)
is between 0 and 7.2 C. It survives power loss (EEPROM, written at most once an hour) and is
advisory: the backend recomputes chill hours and Chill Portions from the time-stamped, validated
record. Send `R` over serial to reset the count for a new season, `?` to print the settings.

## Settings (top of the sketch)

| Name | Default | Note |
| --- | --- | --- |
| `USE_DHT22` | 0 | 0 = TMP36 on A0, 1 = DHT22 on D2 |
| `NODE_ID` | `orchard-1` | must match `config/nodes.yaml` |
| `TEMP_CORRECTION_C` | -8.0 (TMP36), 0 (DHT22) | added to every reading; our UNO R4 + TMP36 read ~8 C high without a 0.1 uF capacitor on Vout. Set 0 once the capacitor is fitted; keep `calibration_offset_c` at 0 while this is set |
| `SAMPLE_MS` | 60000 | keep `sample_interval_s` in the registry equal; 5000 is handy on the bench |
| `AREF_MV` | 1100 | measured AREF voltage (TMP36) |
| `CHILL_TARGET_H` | 800 | long-beep threshold; a placeholder until the crop is chosen; 0 disables |
| `FAIL_ALARM_READS` | 3 | failed reads before the error beeps |
| `EEPROM_MAGIC` | `0xC417` | change it to start from zero after an upload |

## Host test

`host_test/` holds tiny stand-ins for the Arduino core, sensors, LCD and EEPROM, so the real sketch
compiles with g++ and can be driven from a list of temperatures:

```sh
g++ -std=c++17 -I host_test host_test/main.cpp -o /tmp/chill_host            # TMP36 build
g++ -std=c++17 -DUSE_DHT22=1 -I host_test host_test/main.cpp -o /tmp/chill_dht
printf '3.0\n%.0s' {1..120} | /tmp/chill_host
```

`tests/test_interop_tools.py` builds both variants and decodes every line with the backend's
decoder, so the firmware and the validation layer cannot drift apart.
