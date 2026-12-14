# Beer pour tracker

Reads the sensors on a beer keg: flow, gas pressure and temperature. The Arduino sends the values over USB to a Raspberry Pi 5. The Pi turns them into pours and shows them on a screen.

## How it works

- The sketch sends one JSON line every 250 ms, at 38400 baud:

  ```json
  {"p1_bar":0.801,"p2_bar":null,"p1_v":1.141,"p2_v":null,"t1_c":4.19,"t2_c":21.38,"pulses":69619,"ms":123456,"flow_hz":0.0,"glitches":0}
  ```

- A value is `null` when its sensor is missing or gives a value that cannot be correct.
- **Flow:** the sketch counts pulses, not litres. The Pi calculates the litres, so a calibration needs no new upload.
  - Datasheet: F (Hz) = 18 × Q (L/min) − 3.
  - Calibrated with beer and a measuring jug: F = 14.3 × Q − 3. Expect about ±5 % on a glass.
  - A pour ends after 1.5 s without pulses. A pour below 0.03 L is a drip.
- **Pressure:** the sensor gives 10 % of its supply at 0 bar and 90 % at full scale (2.068 bar). The sketch works in fractions of the supply, so the real USB voltage has no effect.
- **Temperature:** each probe has its own pin, so the pin gives the label. T1 reads 2 °C high: the Pi subtracts this.
- **Serial speed:** 38400 baud, not 115200. At 115200, the CH340 clone lost characters in 11 of 33 lines.

## Hardware

- Board: Arduino Uno R3 (compatible, CH340 USB chip)
- Components:
  - Flow sensor, hall effect, food grade
  - Pressure transducer, 0–30 PSI, 0.5–4.5 V output
  - 2 × DS18B20 waterproof probe with terminal board (the board has the 4.7 kΩ pull-up)
  - Raspberry Pi 5 with an HDMI screen
  - Recommended: 100 kΩ resistor from A0 to GND. Without it, an open A0 pin gives a random value that looks like a pressure

The sensors are not in [inventory.md](../../inventory.md).

## Wiring

| Component pin              | Arduino pin |
|----------------------------|-------------|
| Flow sensor signal         | D2          |
| DS18B20 T1 (beer) DATA     | D4          |
| DS18B20 T2 (room) DATA     | D5          |
| Pressure sensor signal     | A0          |
| All sensors, red (VCC)     | 5V          |
| All sensors, black (GND)   | GND         |
| Arduino USB                | Raspberry Pi USB |

- The flow sensor must be on D2 or D3: these are the interrupt pins.
- The flow sensor is in the beer line, between the keg and the tap. The pressure sensor is on the gas side, after the regulator.
- A second pressure sensor can go on A1: set `HAS_P2` to `true` in the sketch.

[Wokwi diagram](diagram.json)

Wokwi has no flow sensor and no pressure sensor. In the diagram, the button gives the flow pulses and the potentiometer gives the pressure signal.

## Libraries

- [OneWire](https://github.com/PaulStoffregen/OneWire) by Paul Stoffregen
- [DallasTemperature](https://github.com/milesburton/Arduino-Temperature-Control-Library) by Miles Burton

Install both from the Library Manager.

## Code

[beer-pour-tracker.ino](beer-pour-tracker.ino ':include :type=code')

## Troubleshooting

- **Beer comes out, but no pour is counted:** the flow is too slow. Below about 0.2 L/min, the sensor gives no pulses. This occurred when the gas pressure fell to 0.28 bar. Check the CO2 bottle and the regulator.
- **A large false pour:** gas or foam in the line counts as beer. Expect this when the keg becomes empty.
- **`p1_bar` is `null`:** the signal is out of the valid range. Check the wires and the 5 V supply of the sensor.
- **`t1_c` or `t2_c` is `null`:** no probe answers on that pin. The sketch looks for it again every 10 s.
- **Upload fails with `programmer is out of sync`:** do the upload again. The bootloader uses 115200 baud, and the clone loses bytes at that speed.

## Earlier versions

- [LCD version](https://github.com/JorgenJJ/arduino-projects/tree/bb688a6fe0b0c7b2a15a12f2bc50a6d4612e1f5b/projects/beer-pour-tracker) (16x2 LCD, a button starts and stops a simulated pour)
- [OLED version](https://github.com/JorgenJJ/arduino-projects/tree/beer-pour-tracker-oled/projects/beer-pour-tracker) (2.42" SSD1309, tag `beer-pour-tracker-oled`)
