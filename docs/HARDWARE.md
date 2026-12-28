# Hardware

![Schematic](schematic.png)

Vector version: [schematic.svg](schematic.svg)

## Parts (per keychain)

| Ref | Part | Notes |
|---|---|---|
| U1 | ESP32-C3 SuperMini | |
| U2 | TP4056 USB-C charger module | The version with protection (B+ / B- / OUT+ / OUT-) |
| DS1 | 0.96" OLED, 128x64, SSD1306 | I2C, address 0x3C |
| BT1 | LiPo battery, 3.7 V, 250 mAh | 30 x 20 x 8 mm |
| SW1 | Slide switch | |
| S2, S3 | Push buttons | |
| R6, R7 | 10 k resistors | Battery divider |
| R8, R9 | Resistors | USB-detect divider, see below |

## Pinout

| ESP32-C3 pin | Connects to |
|---|---|
| 5V | TP4056 OUT+, through SW1 |
| GND | TP4056 OUT- |
| 3V3 | OLED VCC |
| GPIO8 | OLED SDA |
| GPIO9 | OLED SCL |
| GPIO0 | S2, right button (`BTN_R_PIN`), other side to GND |
| GPIO1 | S3, left button (`BTN_L_PIN`), other side to GND |
| GPIO3 | Middle of the battery divider R6 / R7 |
| GPIO4 | Middle of the USB-detect divider R8 / R9 |
| GPIO7 | Optional: extra button to GND that opens the hotspot when held for 1.5 s (not on the schematic) |

The buttons use the internal pull-ups. They are on GPIO0 and GPIO1 because only GPIO0 to GPIO5 can wake the ESP32-C3 from deep sleep.

## Battery sensing

R6 and R7 halve the battery voltage so GPIO3 can measure it. Real resistors are never exactly equal, so the firmware uses a measured ratio (`DIV_RATIO`, 2.128) plus a calibration value saved on the keychain. See [battery calibration](USER_GUIDE.md#battery-calibration).

The divider connects before SW1, so it draws a small current (about 0.2 mA) even when the switch is off.

## USB detection

R8 and R9 bring the 5 V on the TP4056 IN+ pad down to a safe level for GPIO4. Choose values that keep GPIO4 **below 3.3 V**, and above the firmware's 0.9 V detection threshold, when USB is plugged in.

## Safety

- Check the battery polarity before connecting it. Connectors are not standardised.
- The TP4056 module's charge current is set by a resistor on the module. Check that it suits your battery: many modules default to 1 A, which is too much for a 250 mAh cell.
